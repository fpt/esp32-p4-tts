#include "english_text.h"

#include <string.h>

/* After chunks() in Leokani's lk_text.c (MIT, Milliwatt Labs): a chunk ends with a word that ends with one of these
 * marks, or with a comma after 12 words. The first one has at least three words. */
static const char *const TITLES[] = { 
    "dr", "mr", "mrs", "ms", "st", "vs", "etc", "e.g", "i.e", "no", "jr", "sr", "mt",
 };

#define WORDS_MAX 80            /* without a mark: Leokani takes 400 phonemes at once */

static bool is_space(char c)
{
    return c == ' ' || (c >= '\t' && c <= '\r') || (c && strchr("*_`#>|", c));      /* Markdown: spaces to Leokani */
}

static char lower(char c)
{
    return c >= 'A' && c <= 'Z' ? c + 32 : c;
}

static bool is_title(const char *word, size_t n)
{
    while (n && strchr("(\"'", word[0])) {
        word++;
        n--;
    }
    while (n && word[n - 1] == '.') {
        n--;
    }
    for (size_t t = 0; t < sizeof TITLES / sizeof TITLES[0]; t++) {
        size_t i = 0;
        while (i < n && TITLES[t][i] && lower(word[i]) == TITLES[t][i]) {
            i++;
        }
        if (i == n && !TITLES[t][i]) {
            return true;
        }
    }
    return false;
}

size_t english_complete(const char *text, bool first, bool settled)
{
    int words = 0;
    for (const char *p = text; *p;) {
        if (is_space(*p)) {
            p++;
            continue;
        }
        const char *word = p;
        while (*p && !is_space(*p)) {
            p++;
        }
        size_t n = p - word;
        char last = p[-1];
        words++;
        bool ends = strchr("!?;:", last) || (last == ',' && words >= 12) || (last == '.' && !is_title(word, n));
        /* The word may go on, unless the text has paused. "3." may still become 3.5. */
        if (!*p && !(settled && !(n >= 2 && word[n - 2] >= '0' && word[n - 2] <= '9'))) {
            return 0;
        }
        if ((ends && words >= (first ? 3 : 1)) || words >= WORDS_MAX) {
            return p - text;
        }
    }
    return 0;
}
