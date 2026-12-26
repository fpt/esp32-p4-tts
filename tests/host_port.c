/* chibi_port_t for the host, and entry points for ctypes. Jobs run backwards and on alternating workers, so that one
 * that relies on the order or on another's scratch shows. */
#include <stdlib.h>

#include <string.h>

#include "chibi_text.h"
#include "chibi_tts.h"
#include "chibi_yomi.h"
#include "chibi_debug.h"
#include "kitten_internal.h"
#include "kitten_text.h"

static size_t s_held, s_peak;

static void *host_alloc(size_t size, bool fast)
{
    (void)fast;
    char *p = NULL;
    if (posix_memalign((void **)&p, 16, size + 16)) {
        return NULL;
    }
    *(size_t *)p = size;
    s_held += size;
    s_peak = s_held > s_peak ? s_held : s_peak;
    return p + 16;
}

static void host_free(void *p)
{
    if (p) {
        s_held -= *(size_t *)((char *)p - 16);
        free((char *)p - 16);
    }
}

/* The most bytes held since the last call */
size_t host_peak(void)
{
    size_t peak = s_peak;
    s_peak = s_held;
    return peak;
}

static void host_parallel(void (*job)(void *, int, int), void *arg, int n)
{
    for (int i = n - 1; i >= 0; i--) {
        job(arg, i % CHIBI_WORKERS, i);
    }
}

static const chibi_port_t s_port = { .alloc = host_alloc, .free = host_free, .parallel = host_parallel };

chibi_tts_t *host_open_tts(const void *file, size_t size)
{
    chibi_tts_t *t;
    return chibi_tts_open(&t, file, size, &s_port) == CHIBI_OK ? t : NULL;
}

chibi_yomi_t *host_open_yomi(const void *file, size_t size)
{
    chibi_yomi_t *y;
    return chibi_yomi_open(&y, file, size, &s_port) == CHIBI_OK ? y : NULL;
}

int host_normalize(const chibi_yomi_t *y, const char *text, uint32_t *out, int max)
{
    uint32_t in[4096];
    return text_nfkc(chibi_yomi_tables(y), in, text_decode(text, in, 4096), out, max);
}

/* [start, end] of each sentence */
int host_sentences(const char *text, uint32_t *out, int max)
{
    uint32_t in[4096];
    int n = text_decode(text, in, 4096), at = 0, count = 0, start, end;
    while (count < max && text_sentence(in, n, &at, &start, &end)) {
        out[2 * count] = start;
        out[2 * count++ + 1] = end;
    }
    return count;
}

kitten_tts_t *host_open_kitten(const void *file, size_t size)
{
    kitten_tts_t *t;
    return kitten_tts_open(&t, file, size, &s_port) == CHIBI_OK ? t : NULL;
}

void host_debug_kitten(kitten_tts_t *t, const kitten_debug_t *debug)
{
    t->debug = *debug;
}

int host_kitten_symbols(const kitten_tts_t *t, const char *text, kitten_phonemizer_t phonemizer, uint8_t *symbols)
{
    return kitten_text_symbols(t, &s_port, text, strlen(text), phonemizer, NULL, symbols);
}
