/* chibi_port_t for the host, and entry points for ctypes. Jobs run backwards and on alternating workers, so that one
 * that relies on the order or on another's scratch shows. */
#include <stdlib.h>

#include <string.h>

#include "chibi_text.h"
#include "chibi_tts.h"
#include "chibi_yomi.h"
#include "chibi_debug.h"

static void *host_alloc(size_t size, bool fast)
{
    (void)fast;
    void *p = NULL;
    return posix_memalign(&p, 16, size ? size : 1) ? NULL : p;
}

static void host_parallel(void (*job)(void *, int, int), void *arg, int n)
{
    for (int i = n - 1; i >= 0; i--) {
        job(arg, i % CHIBI_WORKERS, i);
    }
}

static const chibi_port_t s_port = { .alloc = host_alloc, .free = free, .parallel = host_parallel };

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
