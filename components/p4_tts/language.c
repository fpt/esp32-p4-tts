#include "language.h"

#include <stdbool.h>
#include <stdint.h>

/* The next code point; damaged bytes count as U+FFFD, one each. */
static uint32_t next_code(const uint8_t **p)
{
    const uint8_t *s = *p;
    int more = s[0] < 0x80 ? 0 : s[0] >= 0xf0 ? 3 : s[0] >= 0xe0 ? 2 : s[0] >= 0xc0 ? 1 : -1;
    uint32_t code = more <= 0 ? s[0] : s[0] & (0x3f >> more);
    for (int i = 1; i <= more; i++) {
        if ((s[i] & 0xc0) != 0x80) {
            more = -1;
            break;
        }
        code = code << 6 | (s[i] & 0x3f);
    }
    *p = s + 1 + (more > 0 ? more : 0);
    return more < 0 ? 0xfffd : code;
}

static bool between(uint32_t c, uint32_t first, uint32_t last)
{
    return c >= first && c <= last;
}

static bool is_japanese(uint32_t c)
{
    return between(c, 0x3001, 0x30ff) || between(c, 0x31f0, 0x31ff) ||      /* punctuation, kana */
           between(c, 0x3220, 0x325f) || between(c, 0x3280, 0x9fff) ||      /* ㈱, ㌔, kanji */
           between(c, 0xf900, 0xfaff) || between(c, 0xff01, 0xff9f) ||      /* full and half width */
           between(c, 0x20000, 0x3ffff);
}

static bool is_latin(uint32_t c)
{
    return between(c | 0x20, 'a', 'z') || (between(c, 0xc0, 0x24f) && c != 0xd7 && c != 0xf7);
}

static bool is_space(uint32_t c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == 0xa0 || c == 0x3000;
}

/* Closing quotes and brackets stay with the sentence they end. */
static bool is_closing(uint32_t c)
{
    return c == '"' || c == '\'' || c == ')' || c == ']' || c == 0x2019 || c == 0x201d || c == 0x300d || c == 0x300f ||
           c == 0xff09;
}

/* The end of the sentence at `p`; what it is by itself, or -1 if it can be either */
static const uint8_t *sentence(const uint8_t *p, int *language)
{
    bool japanese = false, in_word = false, ended = false;
    int words = 0;
    while (*p) {
        const uint8_t *at = p;
        uint32_t c = next_code(&p);
        if (c == '\n') {
            break;
        }
        if (ended && !is_closing(c)) {
            p = at;
            break;
        }
        japanese = japanese || is_japanese(c);
        if (is_latin(c)) {
            words += !in_word;
            in_word = true;
        } else if (c != '\'' && c != 0x2019 && c != '-') {      /* "don't", "Wi-Fi" */
            in_word = false;
        }
        if (c == 0x3002 || c == 0xff01 || c == 0xff1f || c == 0xff61) {
            ended = true;
        } else if (c == '.' || c == '!' || c == '?' || c == 0x2026) {
            /* Not in 3.5, node.js or Yahoo!ニュース */
            const uint8_t *after = p;
            uint32_t next;
            do {
                next = *after ? next_code(&after) : ' ';
            } while (is_closing(next));
            ended = is_space(next);
        }
    }
    *language = japanese ? LANGUAGE_JAPANESE : words >= 2 ? LANGUAGE_ENGLISH : -1;
    return p;
}

size_t language_run(const char *text, language_t *language)
{
    const uint8_t *start = (const uint8_t *)text, *p = start;
    int run = -1;
    while (*p) {
        int this;
        const uint8_t *end = sentence(p, &this);
        if (this >= 0 && run >= 0 && this != run) {
            break;
        }
        run = this >= 0 ? this : run;
        p = end;
    }
    *language = run >= 0 ? (language_t)run : LANGUAGE_ENGLISH;
    return p - start;
}
