/* chibi_port_t for the host, and an entry point for ctypes. Jobs run backwards and on alternating workers, so that one
 * that relies on the order or on another's scratch shows. */
#include <stdlib.h>

#include "chibi_tts.h"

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

chibi_tts_t *host_open(const void *file, size_t size)
{
    chibi_tts_t *t;
    return chibi_tts_open(&t, file, size, &s_port) == CHIBI_OK ? t : NULL;
}
