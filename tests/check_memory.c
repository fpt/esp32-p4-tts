/* Built and run by check_memory.py, with the address and undefined behaviour sanitizers: odd texts through what turns text into
 * phonemes, and every allocation failing in turn. A text comes from outside, so nothing in it may lead out of a buffer. */
#include "chibi_text.h"
#include "chibi_yomi.h"
#include "kitten_text.h"
#include "lk_text.h"
#include "memory.h"

/* ---- The readers, and the voices of two. They return the phonemes that came, or a negative error. ---- */

static int s_ids;

static int count_ids(void *unused, const int16_t *ids, int n)
{
    (void)unused;
    for (int i = 0; i < n; i++) {
        s_ids += ids[i] >= 0;           /* reads them all */
    }
    return 0;
}

static int read_english(void *t, const char *text)
{
    s_ids = 0;
    int result = lk_text_run(t, text, count_ids, NULL);
    return result < 0 ? result : s_ids;
}

static int read_japanese(void *y, const char *text)
{
    uint8_t ids[CHIBI_YOMI_MAX], pitch[CHIBI_YOMI_MAX];
    int n = chibi_yomi_start(y, text), all = 0;
    while (n == CHIBI_OK && (n = chibi_yomi_next(y, ids, pitch)) > 0) {
        all += n;
        n = CHIBI_OK;
    }
    return n < 0 ? n : all;
}

typedef struct { chibi_yomi_t *reader; chibi_tts_t *voice; } japanese_t;

static int speak_japanese(void *arg, const char *text)
{
    const japanese_t *j = arg;
    uint8_t ids[CHIBI_YOMI_MAX], pitch[CHIBI_YOMI_MAX];
    int16_t pcm[8 * CHIBI_TTS_HOP];
    chibi_tts_options_t options = CHIBI_TTS_DEFAULTS;
    int n = chibi_yomi_start(j->reader, text), samples = 0;
    while (n == CHIBI_OK && (n = chibi_yomi_next(j->reader, ids, pitch)) > 0) {
        if ((n = chibi_tts_begin(j->voice, ids, pitch, n, &options)) < 0) {
            return n;
        }
        while ((n = chibi_tts_step(j->voice, pcm, 8)) > 0) {
            samples += n;
        }
    }
    return n < 0 ? n : samples;
}

static bool echo(const char *text, char *ipa, size_t size, void *unused)
{
    (void)unused;
    snprintf(ipa, size, "%s", text);
    return true;
}

/* As kitten_engine.c does */
static int each_utterance(kitten_tts_t *t, const char *text, bool speak)
{
    uint8_t *symbols = malloc(KITTEN_TEXT_SYMBOLS);
    int16_t pcm[KITTEN_STEP];
    int all = 0, n = 0;
    while (*text && n >= 0) {
        kitten_text_complete(text, false);
        size_t size = kitten_text_complete(text, true);
        size = size ? size : strlen(text);
        int count = n = kitten_text_symbols(t, &s_port, text, size, echo, NULL, symbols);
        for (int at = 0; at < count && n >= 0;) {
            uint8_t ids[KITTEN_MAX_TOKENS] = { 0 };
            kitten_options_t options = KITTEN_DEFAULTS;
            int cut = kitten_text_cut(t, symbols + at, count - at);
            CHECK(cut > 0 && cut <= KITTEN_UTTERANCE && at + cut <= count, "%d of %d symbols", cut, count - at);
            memcpy(ids + 1, symbols + at, cut);
            ids[cut + 1] = 10;
            at += cut;
            all += speak ? 0 : cut;
            if (speak && (n = kitten_tts_begin(t, ids, cut + 3, &options)) >= 0) {
                while ((n = kitten_tts_step(t, pcm)) > 0) {
                    all += n;
                }
            }
        }
        text += size;
    }
    free(symbols);
    return n < 0 ? n : all;
}

static int read_kitten(void *t, const char *text) { return each_utterance(t, text, false); }
static int speak_kitten(void *t, const char *text) { return each_utterance(t, text, true); }

typedef int (*reader_t)(void *, const char *);

/* An exact copy, so that reading past its end shows */
static int read_copy(reader_t read, void *with, const char *text, size_t size)
{
    char *copy = malloc(size + 1);
    memcpy(copy, text, size);
    copy[size] = 0;
    int n = read(with, copy);
    free(copy);
    return n;
}

/* same: whether a result that isn't an error must be the usual one */
static void run_out(const char *name, reader_t read, void *with, const char *text, bool same)
{
    s_fail_at = -1;
    s_count = 0;
    int want = read(with, text);
    long all = s_count;
    CHECK(want > 0, "%s: %d for %s", name, want, text);
    for (int go_on = 0; go_on < 2; go_on++) {
        s_go_on = go_on;
        for (s_fail_at = 0; s_fail_at < all; s_fail_at++) {
            s_count = 0;
            int got = read(with, text);
            CHECK(got < 0 || !same || got == want, "%s: %d instead of %d without allocation %ld of %ld", name, got, want, s_fail_at, all);
        }
    }
    s_fail_at = -1;
    CHECK(read(with, text) == want, "%s: not the same after running out of memory", name);
    printf("%s: each of %ld allocations may fail\n", name, all);
}

static uint32_t s_seed = 1;

static uint32_t choose(uint32_t n)
{
    s_seed = s_seed * 1664525u + 1013904223u;
    return (uint32_t)(((uint64_t)s_seed * n) >> 32);
}

static void odd_texts(const char *name, reader_t read, void *with, int texts, int longest)
{
    static const char *const PARTS[] = {
        "a", "I", "the ", "Dr. ", "e.g. ", "3.50", "$", "1,250", "7:45", "!", "?", ".", "...", ",", ";", ":", "\"", "'", "(", ")", "-", " ", "  ",
        "\n", "\r\n", "\t", "*", "|", "#", "\xe1\x9a\x80", "\xc2\xa0", "\xe3\x80\x80", "\xe2\x80\x83", "\xef\xbb\xbf", "\xcc\x81", "\xc3\xa9", "\xe2\x80\x94",
        "\xe2\x80\xa6", "\xf0\x9f\x98\x80", "\xff", "\xe3\x81", "\xf0\x9f", "\x80", "\xe3\x81\x82", "\xe6\x9d\xb1\xe4\xba\xac", "\xe3\x80\x82", "\xe3\x80\x81",
        "\xe3\x83\xbc", "\xe3\x80\x8c", "\xe3\x80\x8d", "\xef\xbc\x81", "\xe3\x8d\xbb", "\xef\xbd\xb6\xef\xbe\x9e",
    };
    enum { COUNT = sizeof PARTS / sizeof PARTS[0] };
    char *text = malloc(longest * 64 + 1);
    for (int i = 0; i < texts; i++) {
        size_t size = 0;
        int parts = 1 + choose(choose(2) ? 12 : longest), few = 1 + choose(COUNT), first = choose(COUNT);
        for (int k = 0; k < parts; k++) {
            const char *part = PARTS[(first + choose(few)) % COUNT];
            for (int times = choose(8) ? 1 : 1 + choose(8); times; times--) {
                memcpy(text + size, part, strlen(part));
                size += strlen(part);
            }
        }
        int n = read_copy(read, with, text, size);
        CHECK(n >= 0, "%s: %d for a text of %zu bytes", name, n, size);
    }
    free(text);
    printf("%s: %d odd texts\n", name, texts);
}

/* ---- */

static void sentences(void)
{
    static const uint32_t A = 0x3042, STOP = 0x3002;        /* あ and 。 */
    for (uint32_t c = 1; c < 0x110000; c++) {
        const uint32_t texts[][3] = { { c }, { c, c }, { A, c }, { c, A }, { c, STOP }, { c, c, STOP }, { A, c, STOP }, { A, STOP, c } };
        static const int lengths[] = { 1, 2, 2, 2, 2, 3, 3, 3 };
        for (int i = 0; i < 8; i++) {
            int n = lengths[i], at = 0, start, end, last = 0;
            uint32_t *text = malloc(n * sizeof *text);
            memcpy(text, texts[i], n * sizeof *text);
            while (text_sentence(text, n, &at, &start, &end)) {
                CHECK(last <= start && start < end && end <= n && at <= n, "U+%04X: %d to %d of %d", (unsigned)c, start, end, n);
                last = end;
                text_final_mark(text + start, end - start);
            }
            text_complete(text, n, true);
            free(text);
        }
    }
    printf("Japanese: sentences with each character of Unicode\n");
}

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

static int english(const char *model)
{
    size_t size;
    uint8_t *data = load(model, &size);
    size_t head = memcmp(data, "LKT1", 4) == 0 ? 16 : 0;
    lk_text *t;
    CHECK(lk_text_open(&t, data + head, size - head) == 0, "%s", model);

    /* The marks after a word took memory with the square of their number, and running out of it read a wild pointer. */
    static const char *const MARKS[] = { "!", "?", ".", ",", "\"", ")", "-", "?!" };
    for (int i = 0; i < 8; i++) {
        enum { TIMES = 20000 };
        size_t each = strlen(MARKS[i]);
        char *text = malloc(TIMES * each + 2);
        text[0] = 'a';
        for (int k = 0; k < TIMES; k++) {
            memcpy(text + 1 + k * each, MARKS[i], each + 1);
        }
        CHECK(read_english(t, text) > 0, "a and many %s", MARKS[i]);
        CHECK(lk_text_ram_bytes(t) < 3000000, "a and many %s: %zu bytes", MARKS[i], lk_text_ram_bytes(t));
        text[1 + 1000 * each] = 0;
        for (int go_on = 0; go_on < 2; go_on++) {
            s_go_on = go_on;
            for (s_fail_at = 0; s_fail_at < 60; s_fail_at++) {
                s_count = 0;
                read_english(t, text);
            }
        }
        s_fail_at = -1;
        free(text);
    }
    printf("English: thousands of marks after a word\n");
    run_out("English", read_english, t, "Dr. Okafor (e.g.) paid $3.50 on 3/14 at 7:45 AM... \"Really?!\" she - the CEO's wife - asked. Go!!!!!!!!!!!!", true);
    odd_texts("English", read_english, t, 3000, 300);
    lk_text_close(t);
    free(data);
    return 0;
}

/* The voices refuse phonemes that don't exist, and too few or too many. Each array has its exact size. */
static void bad_phonemes(kitten_tts_t *kitten, chibi_tts_t *chibi)
{
    static const int LENGTHS[] = { -1, 0, 1, 2, 3, KITTEN_MAX_TOKENS + 1, 1000, 100000 };
    kitten_options_t of_kitten = KITTEN_DEFAULTS;
    chibi_tts_options_t of_chibi = CHIBI_TTS_DEFAULTS;
    for (int i = 0; i < 8; i++) {
        int n = LENGTHS[i], size = n > 0 ? n : 1;
        uint8_t *ids = malloc(size), *pitch = malloc(size);
        memset(ids, 200, size);
        memset(pitch, 1, size);
        CHECK(!kitten || kitten_tts_begin(kitten, ids, n, &of_kitten) == CHIBI_BAD_INPUT, "%d phonemes", n);
        CHECK(!chibi || chibi_tts_begin(chibi, ids, pitch, n, &of_chibi) == CHIBI_BAD_INPUT, "%d phonemes", n);
        free(ids);
        free(pitch);
    }
    for (int bad = kitten ? 178 : S_COUNT; bad < 256; bad++) {
        for (int at = 0; at < 6; at++) {
            uint8_t *ids = calloc(6, 1), *pitch = calloc(6, 1);
            memset(ids, S_a, 6);
            ids[0] = S_BOS;
            ids[5] = S_EOS;
            ids[at] = bad;
            CHECK(!kitten || kitten_tts_begin(kitten, ids, 6, &of_kitten) == CHIBI_BAD_INPUT, "phoneme %d", bad);
            CHECK(!chibi || chibi_tts_begin(chibi, ids, pitch, 6, &of_chibi) == CHIBI_BAD_INPUT, "phoneme %d", bad);
            free(ids);
            free(pitch);
        }
    }
    printf("%s refuses phonemes that don't exist\n", kitten ? "Kitten TTS" : "Japanese");
}

static int japanese(const char *model, const char *voice)
{
    sentences();
    size_t size;
    void *data = load(model, &size);
    chibi_yomi_t *y;
    CHECK(chibi_yomi_open(&y, data, size, &s_port) == CHIBI_OK, "%s", model);
    CHECK(read_japanese(y, "\xe1\x9a\x80") == 0, "U+1680 is a space");
    /* A sentence may be cut in two if there is no memory for all of it. */
    run_out("Japanese", read_japanese, y, "Wi-Fi\xe3\x81\xaf\xe3\x80\x81""3kg\xe3\x80\x82\xe3\x81\x82\xef\xbc\x81", false);
    japanese_t both = { .reader = y };
    void *voice_data = load(voice, &size);
    CHECK(chibi_tts_open(&both.voice, voice_data, size, &s_port) == CHIBI_OK, "%s", voice);
    run_out("Japanese with the voice", speak_japanese, &both, "\xe3\x81\xaf\xe3\x81\x84", false);
    bad_phonemes(NULL, both.voice);
    chibi_tts_close(both.voice);
    free(voice_data);
    odd_texts("Japanese", read_japanese, y, 150, 60);
    chibi_yomi_close(y);
    free(data);
    return 0;
}

static int german(const char *model)
{
    size_t size;
    void *data = load(model, &size);
    kitten_tts_t *t;
    CHECK(kitten_tts_open(&t, data, size, &s_port) == CHIBI_OK, "%s", model);
    bad_phonemes(t, NULL);
    odd_texts("Kitten TTS", read_kitten, t, 20000, 400);
    run_out("Kitten TTS with the voice", speak_kitten, t, "ja.", true);
    kitten_tts_close(t);
    free(data);
    return 0;
}

int main(int argc, char **argv)
{
    CHECK(argc >= 3, "english|japanese|german MODEL...");
    return strcmp(argv[1], "english") == 0 ? english(argv[2]) : strcmp(argv[1], "german") == 0 ? german(argv[2])
                                                                                      : japanese(argv[2], argv[3]);
}
