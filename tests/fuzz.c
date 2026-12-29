/* libFuzzer's inputs through what turns text into phonemes: fuzz.py builds and runs it, for one TARGET at a time.
 *
 * An input is a text. It is spoken whole, then without one of the allocations that this took, then as p4_tts.c hands out one that
 * comes in fragments, which may end within a character. The text itself decides which allocation and which fragments. */
#include "chibi_debug.h"
#include "chibi_text.h"
#include "chibi_yomi.h"
#include "english_text.h"
#include "kitten_text.h"
#include "lk_text.h"
#include "memory.h"

/* fuzz.py's TARGETS */
#define ENGLISH 1
#define JAPANESE 2
#define JAPANESE_RULES 3
#define KITTEN 4

static void *load(const char *path, size_t *size)
{
    FILE *f = fopen(path, "rb");
    CHECK(f, "no %s", path);
    fseek(f, 0, SEEK_END);
    *size = ftell(f);
    rewind(f);
    void *data = NULL;
    CHECK(posix_memalign(&data, 16, *size) == 0 && fread(data, 1, *size, f) == *size, "%s", path);
    fclose(f);
    return data;
}

static uint32_t s_seed;

static uint32_t choose(uint32_t n)
{
    s_seed = s_seed * 1664525u + 1013904223u;
    return (uint32_t)(((uint64_t)s_seed * n) >> 32);
}

/* ---- One piece of text, as the engine's speak() gets it. Negative: an error ---- */

#if TARGET == ENGLISH
static lk_text *s_text;
#define MEMORY 400000               /* the most it may take, */
#define MEMORY_EACH 300             /* and more for each byte of the text */

static void open_model(const char *path)
{
    size_t size;
    uint8_t *data = load(path, &size);
    size_t head = memcmp(data, "LKT1", 4) == 0 ? 16 : 0;
    CHECK(lk_text_open(&s_text, data + head, size - head) == 0, "%s", path);
}

static int take_ids(void *sum, const int16_t *ids, int n)
{
    for (int i = 0; i < n; i++) {
        CHECK(ids[i] >= 0, "phoneme %d", ids[i]);
        *(int *)sum += ids[i];
    }
    return choose(64) == 0;             /* a cancelled request */
}

static int speak(const char *text)
{
    size_t before = s_most = s_held, size = strlen(text);
    int sum = 0, result = lk_text_run(s_text, text, take_ids, &sum);
    CHECK(s_held == before, "%zu bytes left behind", s_held - before);
    CHECK(s_most - before < MEMORY + size * MEMORY_EACH, "%zu bytes for a text of %zu", s_most - before, size);
    return result;
}

static size_t complete(const char *text, bool first, bool settled) { return english_complete(text, first, settled); }
static void expect(const char *text) { (void)text; }

#elif TARGET == JAPANESE || TARGET == JAPANESE_RULES
static chibi_yomi_t *s_yomi;

static void open_model(const char *path)
{
    size_t size;
    void *data = load(path, &size);
    CHECK(chibi_yomi_open(&s_yomi, data, size, &s_port) == CHIBI_OK, "%s", path);
}

static size_t complete(const char *text, bool first, bool settled)
{
    (void)first;
    return chibi_yomi_complete(s_yomi, text, settled);
}

static void expect(const char *text)
{
    chibi_yomi_ahead_t ahead[8];
    int n = chibi_yomi_guess(s_yomi, text, ahead, 8);
    for (int i = 0; i < n; i++) {
        CHECK(ahead[i].symbols > 0 && ahead[i].characters >= 0, "%d symbols foretold", ahead[i].symbols);
    }
}

#if TARGET == JAPANESE
static int speak(const char *text)
{
    uint8_t ids[CHIBI_YOMI_MAX], pitch[CHIBI_YOMI_MAX];
    int n = chibi_yomi_start(s_yomi, text);
    while (n == CHIBI_OK && (n = chibi_yomi_next(s_yomi, ids, pitch)) > 0) {
        for (int i = 0; i < n; i++) {
            CHECK(ids[i] < S_COUNT && pitch[i] <= 3, "symbol %d, pitch %d", ids[i], pitch[i]);
        }
        chibi_yomi_ahead_t ahead[8];
        chibi_yomi_ahead(s_yomi, ahead, 8);
        if (choose(16) == 0) {
            break;                      /* cancelled: the next text drops the rest */
        }
        n = CHIBI_OK;
    }
    return n < 0 ? n : 0;
}
#else
/* All but the network, which is most of the time: each step into buffers that are often too small, and any kana as the network's answer */
static int speak(const char *text)
{
    const text_tables_t *tables = chibi_yomi_tables(s_yomi);
    int room = strlen(text) + 1, at = 0, start, end, last = 0;
    uint32_t *codes = malloc(room * sizeof *codes);
    int n = text_decode(text, codes, room);
    CHECK(n >= 0 && n < room, "%d characters", n);
    codes = realloc(codes, (n ? n : 1) * sizeof *codes);
    while (text_sentence(codes, n, &at, &start, &end)) {
        CHECK(last <= start && start < end && end <= n && at <= n, "%d to %d of %d", start, end, n);
        last = end;
        int length = end - start, max = 1 + choose(2 * length + 8);
        uint32_t *plain = malloc(max * sizeof *plain), *kana = malloc(max * sizeof *kana);
        int count = text_nfkc(tables, codes + start, length, plain, max);
        CHECK(count <= max, "%d of %d", count, max);
        count = count < 0 ? count : text_replace(tables, plain, count, kana, max);
        CHECK(count <= max, "%d of %d", count, max);
        if (count > 0) {
            int final = text_final_mark(kana, count);
            uint16_t *answer = malloc(count * sizeof *answer);
            mora_t *moras = malloc(count * sizeof *moras);
            for (int i = 0; i < count; i++) {
                answer[i] = choose(4) ? 0x30a1 + kana[i] % 0x5a : 0x30fc;
            }
            int m = text_moras(answer, count, moras);
            CHECK(m >= 0 && m <= count, "%d morae of %d", m, count);
            uint8_t *marks = malloc(3 * count);
            for (int i = 0; i < 3 * count; i++) {
                marks[i] = choose(i / count == 1 ? 3 : 2);
            }
            int most = 1 + choose(3 * m + 8);
            uint8_t *ids = malloc(most), *pitch = malloc(most);
            int symbols = text_symbols(moras, m, marks, marks + count, marks + 2 * count, final, ids, pitch, most);
            CHECK(symbols <= most, "%d symbols of %d", symbols, most);
            free(answer);
            free(moras);
            free(marks);
            free(ids);
            free(pitch);
        }
        free(plain);
        free(kana);
    }
    free(codes);
    return 0;
}
#endif

#else
static kitten_tts_t *s_kitten;
static const char *s_ipa;               /* what the phonemizer says: the input's second half */

static void open_model(const char *path)
{
    size_t size;
    void *data = load(path, &size);
    CHECK(kitten_tts_open(&s_kitten, data, size, &s_port) == CHIBI_OK, "%s", path);
}

static size_t complete(const char *text, bool first, bool settled)
{
    (void)first;
    return kitten_text_complete(text, settled);
}

static void expect(const char *text) { (void)text; }

static bool phonemizer(const char *text, char *ipa, size_t size, void *unused)
{
    (void)unused;
    const char *say = choose(2) ? s_ipa : text;
    size_t n = strlen(say);
    memcpy(ipa, say, n < size ? n + 1 : size);          /* without an end if it doesn't fit, as strncpy() does */
    return choose(32) != 0;
}

static int speak(const char *text)
{
    uint8_t *symbols = malloc(KITTEN_TEXT_SYMBOLS);
    while (*text) {
        size_t size = kitten_text_complete(text, true);
        size = size ? size : strlen(text);
        CHECK(size <= KITTEN_TEXT_PIECE, "a piece of %zu bytes", size);
        int count = kitten_text_symbols(s_kitten, &s_port, text, size, phonemizer, NULL, symbols);
        CHECK(count <= KITTEN_TEXT_SYMBOLS, "%d symbols", count);
        for (int at = 0; at < count;) {
            uint8_t *rest = malloc(count - at);         /* exact */
            memcpy(rest, symbols + at, count - at);
            int cut = kitten_text_cut(s_kitten, rest, count - at);
            free(rest);
            CHECK(cut > 0 && cut <= KITTEN_UTTERANCE && at + cut <= count, "%d of %d symbols", cut, count - at);
            at += cut;
        }
        text += size;
    }
    free(symbols);
    return 0;
}
#endif

/* ---- */

static char *copy(const char *text, size_t size)
{
    char *p = malloc(size + 1);
    memcpy(p, text, size);
    p[size] = 0;
    return p;
}

/* As p4_tts.c hands out a text that comes in fragments */
static void stream(const char *text)
{
    size_t size = strlen(text), given = 0, spoken = 0;
    bool first = true;
    while (spoken < size) {
        size_t left = size - given;
        given += left ? 1 + choose(left < 40 ? left : 40) : 0;
        for (;;) {
            char *pending = copy(text + spoken, given - spoken);
            size_t n = complete(pending, first, choose(4) == 0);
            CHECK(n <= given - spoken, "%zu of %zu bytes are complete", n, given - spoken);
            n = n ? n : given == size ? size - spoken : 0;
            expect(pending);
            free(pending);
            if (!n) {
                break;
            }
            char *piece = copy(text + spoken, n);
            speak(piece);
            free(piece);
            spoken += n;
            first = false;
            if (spoken == size) {
                break;
            }
        }
    }
}

/* Changes characters, not only bytes, and repeats parts: random bytes are hardly ever a rare space, or a thousand marks. */
size_t LLVMFuzzerMutate(uint8_t *data, size_t size, size_t max);

static size_t put_character(uint32_t c, uint8_t *out)
{
    if (c < 0x80) {
        out[0] = c;
        return 1;
    }
    int more = c < 0x800 ? 1 : c < 0x10000 ? 2 : 3;
    static const uint8_t HEAD[] = { 0, 0xc0, 0xe0, 0xf0 };
    out[0] = HEAD[more] | c >> (6 * more);
    for (int i = 1; i <= more; i++) {
        out[i] = 0x80 | (c >> (6 * (more - i)) & 0x3f);
    }
    return more + 1;
}

static uint32_t any_character(void)
{
    /* Unicode's White_Space, and characters that are invisible or join others */
    static const uint16_t SPACES[] = { 9, 10, 11, 12, 13, 32, 0x85, 0xa0, 0x1680, 0x2000, 0x2001, 0x2002, 0x2003, 0x2004, 0x2005, 0x2006,
        0x2007, 0x2008, 0x2009, 0x200a, 0x2028, 0x2029, 0x202f, 0x205f, 0x3000, 0x200b, 0x200d, 0x2060, 0xfeff, 0xfe0f, 0x301, 0x361, 0x3099 };
    switch (choose(4)) {
    case 0:
        return SPACES[choose(sizeof SPACES / sizeof SPACES[0])];
    case 1:
        return 33 + choose(94);
    case 2:
        return 0x3000 + choose(0x100);
    }
    return 1 + choose(choose(8) ? 0xffff : 0x10ffff);
}

size_t LLVMFuzzerCustomMutator(uint8_t *data, size_t size, size_t max, unsigned int seed)
{
    uint32_t kind = seed % 4;
    if (kind < 2 || max < 16) {
        return LLVMFuzzerMutate(data, size, max);
    }
    s_seed = seed;
    uint8_t part[16];
    size_t part_size = 0, at = choose(size + 1), times = 1;
    if (kind == 2 || at == size) {          /* a character or three */
        for (int n = 1 + choose(3); n; n--) {
            part_size += put_character(any_character(), part + part_size);
        }
    } else {                                /* what is there, many times */
        part_size = 1 + choose(4);
        part_size = part_size < size - at ? part_size : size - at;
        memcpy(part, data + at, part_size);
        times = 1 + choose(choose(2) ? 16 : max);
    }
    if (choose(4) == 0) {                   /* and nothing else, */
        size = at = 0;
    } else if (choose(4) == 0) {            /* or nothing after it */
        size = at;
    }
    size_t room = (max > size ? max - size : 0) / part_size;
    times = times < room ? times : room;
    memmove(data + at + times * part_size, data + at, size - at);
    for (size_t i = 0; i < times; i++) {
        memcpy(data + at + i * part_size, part, part_size);
    }
    return size + times * part_size;
}

int LLVMFuzzerInitialize(int *argc, char ***argv)
{
    (void)argc;
    (void)argv;
    const char *path = getenv("FUZZ_MODEL");
    CHECK(path, "FUZZ_MODEL is the model file");
    open_model(path);
    return 0;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    char *text = copy((const char *)data, size);
    uint32_t hash = 2166136261u;
    for (const char *p = text; *p; p++) {
        hash = (hash ^ (uint8_t)*p) * 16777619u;
    }
#if TARGET == KITTEN
    size_t half = strlen(text) / 2;
    char *ipa = copy(text + half, strlen(text) - half);
    s_ipa = ipa;
    text[half] = 0;
#endif
    s_seed = hash;
    s_fail_at = -1;
    s_count = 0;
    CHECK(speak(text) >= 0 || TARGET == KITTEN, "an error with enough memory");
    s_seed = hash ^ hash >> 15;
    s_go_on = choose(2);
    s_fail_at = choose(s_count + 1);    /* the last of these: none */
    s_count = 0;
    speak(text);
    s_fail_at = choose(2) ? s_fail_at : -1;
    s_count = 0;
    stream(text);
    s_fail_at = -1;
#if TARGET == KITTEN
    free(ipa);
#endif
    free(text);
    return 0;
}
