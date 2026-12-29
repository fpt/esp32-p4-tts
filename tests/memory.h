/* For check_memory.c and fuzz.c: memory that runs out when it is told to. lk_text.c is compiled with test_malloc() and the others as
 * its malloc() (sanitized.py), chibi/ and kitten/ get them through their port. */
#pragma once

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "chibi_tts.h"

#define CHECK(ok, ...) do { if (!(ok)) { fprintf(stderr, "%s:%d: ", __FILE__, __LINE__); fprintf(stderr, __VA_ARGS__); \
                                         fputc('\n', stderr); exit(1); } } while (0)

static long s_count, s_fail_at = -1;    /* allocations so far; the one that fails */
static bool s_go_on;                    /* whether all after it do, too */

static bool fails(void)
{
    long n = s_count++;
    return s_fail_at >= 0 && (n == s_fail_at || (s_go_on && n > s_fail_at));
}

/* Bytes held by lk_text.c, and the most since somebody reset it */
static size_t s_held, s_most;
size_t __sanitizer_get_allocated_size(const volatile void *p);

static void *hold(void *p)
{
    s_held += p ? __sanitizer_get_allocated_size(p) : 0;
    s_most = s_held > s_most ? s_held : s_most;
    return p;
}

void *test_malloc(size_t size)
{
    void *p = fails() ? NULL : malloc(size);
    return hold(p ? memset(p, 0xa5, size) : NULL);      /* not zeros by chance */
}

void test_free(void *p)
{
    s_held -= p ? __sanitizer_get_allocated_size(p) : 0;
    free(p);
}

void *test_calloc(size_t n, size_t size)
{
    return hold(fails() ? NULL : calloc(n, size));
}

void *test_realloc(void *p, size_t size)
{
    if (fails()) {
        return NULL;
    }
    s_held -= p ? __sanitizer_get_allocated_size(p) : 0;
    return hold(realloc(p, size));
}

static void *port_alloc(size_t size, bool fast)
{
    (void)fast;
    void *p = NULL;
    return fails() || posix_memalign(&p, 16, size) ? NULL : memset(p, 0xa5, size);
}

static void port_parallel(void (*job)(void *, int, int), void *arg, int n)
{
    for (int i = n - 1; i >= 0; i--) {
        job(arg, i % CHIBI_WORKERS, i);
    }
}

static const chibi_port_t s_port = { .alloc = port_alloc, .free = free, .parallel = port_parallel };
