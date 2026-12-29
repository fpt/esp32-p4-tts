#include "kitten_text.h"

#include <string.h>

#define IPA_BYTES 4096              /* for a piece */
#define SENTENCE_BYTES 400          /* without a mark, a sentence is cut at the next space */

/* A character of valid UTF-8, or the byte itself */
static uint32_t next(const char **p)
{
    const uint8_t *s = (const uint8_t *)*p;
    int more = s[0] >= 0xf0 ? 3 : s[0] >= 0xe0 ? 2 : s[0] >= 0xc0 ? 1 : 0;
    uint32_t c = more ? s[0] & (0x3f >> more) : s[0];
    for (int i = 1; i <= more; i++) {
        if ((s[i] & 0xc0) != 0x80) {
            *p += 1;
            return s[0];
        }
        c = c << 6 | (s[i] & 0x3f);
    }
    *p += more + 1;
    return c;
}

/* The next character, or 0 if it isn't there yet, or not all of it */
static uint32_t ahead(const char **p)
{
    const uint8_t *s = (const uint8_t *)*p;
    for (int i = 1; s[0] >= 0xc0 && i <= (s[0] >= 0xf0 ? 3 : s[0] >= 0xe0 ? 2 : 1); i++) {
        if (!s[i]) {
            return 0;
        }
    }
    return s[0] ? next(p) : 0;
}

static bool is_space(uint32_t c)
{
    return c == ' ' || (c >= '\t' && c <= '\r') || c == 0xa0 || c == 0x202f || (c && c < 128 && strchr("*_`#>|", c));    /* and Markdown */
}

static bool is_digit(uint32_t c)
{
    return c >= '0' && c <= '9';
}

static bool is_letter(uint32_t c)
{
    return (c | 32) >= 'a' ? (c | 32) <= 'z' || (c >= 0xc0 && c < 0x250) : false;
}

/* What the phonemizer doesn't see: these are symbols of the model, or dropped */
static bool is_mark(uint32_t c)
{
    return c < 128 ? c && strchr(";:,.!?\"(){}[]", c) : c == 0xa1 || c == 0xbf || c == 0xab || c == 0xbb || c == 0x2014 ||
                                                       c == 0x201c || c == 0x201d || c == 0x2026;
}

static bool is_closing(uint32_t c)
{
    return c == '"' || c == ')' || c == ']' || c == '\'' || c == 0xab || c == 0xbb || c == 0x201c || c == 0x201d || c == 0x2019;
}

/* ---- Sentences ---- */

/* Whether a full stop after this word doesn't end a sentence: a number ("am 3. Mai"), an initial, an abbreviation */
static bool goes_on(const char *word, size_t n)
{
    static const char *const SHORT[] = { "dr", "prof", "hr", "fr", "nr", "st", "str", "bzw", "vgl", "ca", "sr", "sra", "srta", "ud",
                                         "uds", "dra", "mr", "mm", "av", "sig", "dott", "ing", "avv", "pag", "tel" };
    while (n && (uint8_t)word[0] < 128 && !is_letter(word[0]) && !is_digit(word[0])) {
        word++;
        n--;
    }
    if (n == 0) {
        return false;
    }
    if (is_digit(word[n - 1]) || (n == 1 && is_letter(word[0])) || (n > 2 && word[n - 2] == '.')) {
        return true;
    }
    for (size_t i = 0; i < sizeof SHORT / sizeof SHORT[0]; i++) {
        size_t k = 0;
        while (k < n && SHORT[i][k] && (word[k] | 32) == SHORT[i][k]) {
            k++;
        }
        if (k == n && !SHORT[i][k]) {
            return true;
        }
    }
    return false;
}

size_t kitten_text_complete(const char *text, bool settled)
{
    const char *word = text;
    bool spoken = false;                /* something besides spaces and marks */
    for (const char *p = text; *p;) {
        if (p - text > KITTEN_TEXT_PIECE - 4) {     /* no room for any character. Also of spaces: a reply may have hundreds in a row */
            return p - text;
        }
        const char *at = p;
        uint32_t c = next(&p);
        if (c == '\n' && spoken) {
            return p - text;
        }
        if (is_space(c)) {
            word = p;
            if (spoken && p - text > SENTENCE_BYTES) {
                return p - text;
            }
            continue;
        }
        spoken = spoken || !is_mark(c);
        if (!spoken || !(c == '.' || c == '!' || c == '?' || c == 0x2026)) {
            continue;
        }
        bool stop = c == '.' && !goes_on(word, at - word);
        for (const char *q = p; *q && p - text < KITTEN_TEXT_PIECE - 4; p = q) {        /* the marks after it belong to it */
            uint32_t d = next(&q);
            if (d == '!' || d == '?' || d == '.' || d == 0x2026) {
                stop = true;
            } else if (!is_closing(d)) {
                break;
            }
        }
        if (c == '.' && !stop) {
            continue;
        }
        const char *q = p;
        uint32_t after = ahead(&q);
        if (after && !is_space(after)) {
            continue;
        }
        while (after && is_space(after) && after != '\n') {
            after = ahead(&q);
        }
        if (after == 0xbb) {            /* French has a space before the closing quote, too. One before a word opens. */
            const char *quote = q;
            after = ahead(&q);
            if ((after == 0 || is_space(after)) && quote - text <= KITTEN_TEXT_PIECE) {
                p = quote;
            }
        }
        return after || settled ? (size_t)(p - text) : 0;
    }
    return 0;
}

/* ---- Symbols ---- */

typedef struct {
    const kitten_tts_t *t;
    uint8_t *to;
    int n;
    uint8_t space;
    bool spoken;
} out_t;

static void put(out_t *o, uint32_t c)
{
    static const uint16_t FOLD[][2] = { { 0x26d, 'l' }, { 0x26b, 'l' }, { 0x275, 0xf8 }, { 0x3b5, 0x25b }, { 0xab, 0x201c }, { 0xbb, 0x201d } };
    for (size_t i = 0; i < sizeof FOLD / sizeof FOLD[0]; i++) {
        c = c == FOLD[i][0] ? FOLD[i][1] : c;
    }
    int id = kitten_tts_symbol(o->t, c);
    if (id < 0 || o->n >= KITTEN_TEXT_SYMBOLS || (id == o->space && (o->n == 0 || o->to[o->n - 1] == o->space))) {
        return;                         /* what the model doesn't know is left out */
    }
    o->to[o->n++] = (uint8_t)id;
}

/* eSpeak's IPA, with a tie between the characters of one sound: some pairs are one symbol. */
static void put_ipa(out_t *o, const char *ipa)
{
    static const uint16_t PAIRS[][3] = {
        { 'a', 0x26a, 'I' }, { 'a', 0x28a, 'W' }, { 'd', 'z', 0x2a3 }, { 'd', 0x292, 0x2a4 }, { 'e', 0x26a, 'A' }, { 'o', 0x28a, 'O' },
        { 0x259, 0x28a, 'Q' }, { 's', 's', 'S' }, { 't', 's', 0x2a6 }, { 't', 0x283, 0x2a7 }, { 0x254, 0x26a, 'Y' },
    };
    uint32_t waiting = 0;               /* a tie may follow */
    while (*ipa) {
        uint32_t c = next(&ipa);
        if (c == '(') {                 /* "(en)": eSpeak changes the language */
            const char *end = strchr(ipa, ')');
            ipa = end ? end + 1 : ipa;
            continue;
        }
        if (c == '^' || c == 0x361 || c == 0x200d) {
            const char *after = ipa;
            uint32_t second = *ipa ? next(&after) : 0;
            for (size_t i = 0; waiting && i < sizeof PAIRS / sizeof PAIRS[0]; i++) {
                if (waiting == PAIRS[i][0] && second == PAIRS[i][1]) {
                    waiting = PAIRS[i][2];
                    ipa = after;
                    break;
                }
            }
            continue;
        }
        if (c == '-' || c == '_') {
            continue;
        }
        if (waiting) {
            put(o, waiting);
        }
        waiting = is_space(c) ? ' ' : c;
        o->spoken = o->spoken || waiting != ' ';
    }
    if (waiting && waiting != ' ') {
        put(o, waiting);
    }
}

int kitten_text_symbols(const kitten_tts_t *t, const chibi_port_t *port, const char *text, size_t size,
                        kitten_phonemizer_t phonemizer, void *arg, uint8_t *symbols)
{
    if (size > KITTEN_TEXT_PIECE) {
        return CHIBI_BAD_INPUT;
    }
    char *words = port->alloc(KITTEN_TEXT_PIECE + 1 + IPA_BYTES, false);
    if (!words) {
        return CHIBI_NO_MEMORY;
    }
    char *ipa = words + KITTEN_TEXT_PIECE + 1;
    out_t o = { .t = t, .to = symbols, .space = (uint8_t)kitten_tts_symbol(t, ' ') };
    uint32_t before = ' ';
    int n = 0, result = CHIBI_OK;
    for (const char *p = text, *end = text + size; result == CHIBI_OK;) {
        const char *at = p;
        uint32_t c = p < end ? next(&p) : 0;
        const char *q = p;
        uint32_t after = c && p < end ? next(&q) : ' ';
        /* 3.5, 10:30 and z.B. are words. */
        bool inside = (is_digit(before) && is_digit(after) && (c == '.' || c == ',' || c == ':')) ||
                      (is_letter(before) && is_letter(after) && c == '.');
        before = c;
        if (c && (!is_mark(c) || inside)) {
            if (c == 0x201e || c == 0x201a) {       /* the opening quotes of German */
                continue;
            }
            if (!is_space(c)) {
                memcpy(words + n, at, p - at);
                n += p - at;
            } else if (n && words[n - 1] != ' ') {
                words[n++] = ' ';
            } else if (!n) {
                put(&o, ' ');
            }
            continue;
        }
        bool space = n && words[n - 1] == ' ';
        n -= space;
        if (n) {
            words[n] = 0;
            ipa[0] = 0;
            result = phonemizer(words, ipa, IPA_BYTES, arg) ? CHIBI_OK : CHIBI_BAD_INPUT;
            ipa[IPA_BYTES - 1] = 0;
            put_ipa(&o, ipa);
            n = 0;
        }
        if (space) {
            put(&o, ' ');
        }
        if (!c) {
            break;
        }
        put(&o, c);
    }
    port->free(words);
    while (o.n && symbols[o.n - 1] == o.space) {
        o.n--;
    }
    return result != CHIBI_OK ? result : o.spoken ? o.n : 0;
}

int kitten_text_cut(const kitten_tts_t *t, const uint8_t *symbols, int n)
{
    if (n <= KITTEN_UTTERANCE) {
        return n;
    }
    int space = kitten_tts_symbol(t, ' '), best = KITTEN_UTTERANCE;
    bool mark = false;
    for (int i = KITTEN_UTTERANCE; i > KITTEN_UTTERANCE / 4 && !mark; i--) {      /* at the last mark, or the last space */
        for (const char *m = ",;:"; symbols[i] == space && *m; m++) {
            mark = mark || symbols[i - 1] == kitten_tts_symbol(t, *m);
        }
        if (mark || (symbols[i] == space && best == KITTEN_UTTERANCE)) {
            best = i;
        }
    }
    return best;
}
