/* Leokani text front end. MIT, Milliwatt Labs. */
#include "lk_text.h"

#include <stdlib.h>
#include <string.h>

#define MAX_IDS 400
#define A_MAX 16383
#define D 128
#define NFEAT 14
#define NFORM 52
#define NEDGE 4
#define NSTRESS 7
#define NVAR 6
#define R_LIM 32767
#define TILE 24
#define HALO 8

typedef struct blk {
    struct blk *next;
    size_t cap, used;
} blk;

typedef struct {
    const uint8_t *p;
    uint32_t n;
} kvt;

typedef struct {
    uint16_t rows, cols;
    const int8_t *w;
} emb_t;

typedef struct {
    uint32_t dil;
    const int8_t *w3;
    const uint8_t *b3, *m3, *s3;
    const int8_t *w1;
    const uint8_t *b1, *m1, *s1;
} cblk;

struct lk_text {
    kvt vocab, atom, cased, symw, vars;
    const uint8_t *ctxw;
    uint32_t ctxw_n, ctxw_nb, ctxw_B;
    const uint8_t *syms;
    uint32_t nsyms;
    const uint8_t *psym;
    uint32_t K;
    uint32_t nwords, nblocks, B;
    const uint8_t *bitoff, *keyoff, *lexk, *lexh, *lexd;
    uint32_t lexd_len, ntables;
    emb_t emb[NFEAT];
    int emb_dim;
    const int8_t *inpW;
    const uint8_t *inpB, *inpM, *inpS;
    uint32_t nblk;
    cblk cb[8];
    const int8_t *formW, *joinW;
    const uint8_t *formB, *joinB;
    int id_comma, id_space;

    uint32_t *ph;
    int phn, phcap;
    blk *arena;
    size_t now, peak;
    int oom;
};

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static int32_t rdi32(const uint8_t *p, int i) { return (int32_t)rd32(p + 4 * i); }

static void *ar_alloc(lk_text *t, size_t n)
{
    n = (n + 7) & ~(size_t)7;
    blk *b = t->arena;
    if (!b || b->used + n > b->cap) {
        size_t cap = n > 8192 ? n : 8192;
        blk *nb = (blk *)malloc(sizeof(blk) + cap);
        if (!nb) {
            t->oom = 1;
            return NULL;
        }
        nb->next = b;
        nb->cap = cap;
        nb->used = 0;
        t->arena = nb;
        t->now += sizeof(blk) + cap;
        if (t->now > t->peak)
            t->peak = t->now;
        b = nb;
    }
    void *p = (uint8_t *)(b + 1) + b->used;
    b->used += n;
    return p;
}

typedef struct {
    blk *b;
    size_t used;
} amark;

static amark ar_mark(lk_text *t)
{
    amark m = {t->arena, t->arena ? t->arena->used : 0};
    return m;
}

static void ar_release(lk_text *t, amark m)
{
    while (t->arena && t->arena != m.b) {
        blk *n = t->arena->next;
        t->now -= sizeof(blk) + t->arena->cap;
        free(t->arena);
        t->arena = n;
    }
    if (t->arena)
        t->arena->used = m.used;
}

static void ar_reset(lk_text *t)
{
    while (t->arena) {
        blk *n = t->arena->next;
        t->now -= sizeof(blk) + t->arena->cap;
        free(t->arena);
        t->arena = n;
    }
}

static void ph_cat(lk_text *t, const uint32_t *c, int n)
{
    if (n <= 0 || t->oom)
        return;
    if (t->phn + n > t->phcap) {
        int cap = t->phcap ? t->phcap : 256;
        while (cap < t->phn + n)
            cap *= 2;
        uint32_t *p = (uint32_t *)realloc(t->ph, sizeof(uint32_t) * (size_t)cap);
        if (!p) {
            t->oom = 1;
            return;
        }
        t->now += sizeof(uint32_t) * (size_t)(cap - t->phcap);
        if (t->now > t->peak)
            t->peak = t->now;
        t->ph = p;
        t->phcap = cap;
    }
    memcpy(t->ph + t->phn, c, sizeof(uint32_t) * (size_t)n);
    t->phn += n;
}

typedef struct {
    uint32_t *c;
    int n, cap;
} us;

static void us_reserve(lk_text *t, us *s, int n)
{
    if (n <= s->cap)
        return;
    int cap = s->cap ? s->cap * 2 : 8;
    while (cap < n)
        cap *= 2;
    uint32_t *c = (uint32_t *)ar_alloc(t, sizeof(uint32_t) * cap);
    if (!c) {
        s->n = 0;
        return;
    }
    if (s->n)
        memcpy(c, s->c, sizeof(uint32_t) * s->n);
    s->c = c;
    s->cap = cap;
}

static void us_push(lk_text *t, us *s, uint32_t c)
{
    us_reserve(t, s, s->n + 1);
    if (s->cap > s->n)
        s->c[s->n++] = c;
}

static void us_cat(lk_text *t, us *s, const uint32_t *c, int n)
{
    if (n <= 0)
        return;
    us_reserve(t, s, s->n + n);
    if (s->cap >= s->n + n) {
        memcpy(s->c + s->n, c, sizeof(uint32_t) * n);
        s->n += n;
    }
}

static void us_cats(lk_text *t, us *s, const us *a) { us_cat(t, s, a->c, a->n); }

static us us_sub(lk_text *t, const uint32_t *c, int n)
{
    us s = {0, 0, 0};
    us_cat(t, &s, c, n);
    return s;
}

static uint32_t utf8_dec(const uint8_t *s, size_t n, size_t *i)
{
    uint32_t c = s[*i];
    int k = c < 0x80 ? 0 : (c >> 5) == 6 ? 1 : (c >> 4) == 14 ? 2 : (c >> 3) == 30 ? 3 : -1;
    if (k <= 0 || *i + (size_t)k >= n) {
        (*i)++;
        return c;
    }
    uint32_t v = c & (0x3Fu >> k);
    for (int j = 1; j <= k; j++) {
        if ((s[*i + j] & 0xC0) != 0x80) {
            (*i)++;
            return c;
        }
        v = v << 6 | (s[*i + j] & 0x3F);
    }
    *i += (size_t)k + 1;
    return v;
}

static us us_from(lk_text *t, const uint8_t *s, size_t n)
{
    us o = {0, 0, 0};
    us_reserve(t, &o, (int)n + 1);
    size_t i = 0;
    while (i < n)
        us_push(t, &o, utf8_dec(s, n, &i));
    return o;
}

static int utf8_enc(uint32_t c, uint8_t *o)
{
    if (c < 0x80) {
        o[0] = (uint8_t)c;
        return 1;
    }
    if (c < 0x800) {
        o[0] = (uint8_t)(0xC0 | c >> 6);
        o[1] = (uint8_t)(0x80 | (c & 0x3F));
        return 2;
    }
    if (c < 0x10000) {
        o[0] = (uint8_t)(0xE0 | c >> 12);
        o[1] = (uint8_t)(0x80 | (c >> 6 & 0x3F));
        o[2] = (uint8_t)(0x80 | (c & 0x3F));
        return 3;
    }
    o[0] = (uint8_t)(0xF0 | c >> 18);
    o[1] = (uint8_t)(0x80 | (c >> 12 & 0x3F));
    o[2] = (uint8_t)(0x80 | (c >> 6 & 0x3F));
    o[3] = (uint8_t)(0x80 | (c & 0x3F));
    return 4;
}

static int enc(const uint32_t *c, int n, uint8_t *buf, int cap)
{
    int k = 0;
    for (int i = 0; i < n; i++) {
        if (k + 4 > cap)
            return -1;
        k += utf8_enc(c[i], buf + k);
    }
    return k;
}

static int eqa(const uint32_t *c, int n, const char *a)
{
    int i = 0;
    for (; i < n && a[i]; i++)
        if (c[i] != (uint8_t)a[i])
            return 0;
    return i == n && !a[i];
}

static const uint32_t MARKS[][2] = {{0x300, 0x36F},   {0x483, 0x489},   {0x591, 0x5BD},   {0x610, 0x61A},
                                    {0x64B, 0x65F},   {0x1AB0, 0x1AFF}, {0x1DC0, 0x1DFF}, {0x200D, 0x200D},
                                    {0x20D0, 0x20FF}, {0xFE00, 0xFE0F}, {0xFE20, 0xFE2F}, {0xE0100, 0xE01EF}};
static const uint32_t ALPHA[][2] = {
    {0x41, 0x5A},     {0x61, 0x7A},     {0xAA, 0xAA},     {0xB5, 0xB5},     {0xBA, 0xBA},     {0xC0, 0xD6},
    {0xD8, 0xF6},     {0xF8, 0x2C1},    {0x370, 0x373},   {0x386, 0x386},   {0x388, 0x3FF},   {0x400, 0x481},
    {0x48A, 0x52F},   {0x5D0, 0x5EA},   {0x620, 0x64A},   {0x1D00, 0x1DBF}, {0x1E00, 0x1FBC}, {0x3041, 0x30FF},
    {0x4E00, 0x9FFF}, {0xAC00, 0xD7A3}};
static const uint32_t SILENT[][2] = {{0x2160, 0x2182}, {0x2185, 0x2188}, {0x24B6, 0x24E9}};

static int in_r(uint32_t o, const uint32_t (*r)[2], int n)
{
    for (int i = 0; i < n; i++) {
        if (o < r[i][0])
            return 0;
        if (o <= r[i][1])
            return 1;
    }
    return 0;
}
#define NR(a) ((int)(sizeof(a) / sizeof(a[0])))

static int is_space(uint32_t o)
{
    return (o >= 9 && o <= 13) || (o >= 28 && o <= 32) || o == 0x85 || o == 0xA0 || o == 0x1680 ||
           (o >= 0x2000 && o <= 0x200A) || o == 0x2028 || o == 0x2029 || o == 0x202F || o == 0x205F || o == 0x3000;
}
static int is_mark(uint32_t o) { return in_r(o, MARKS, NR(MARKS)); }
static int is_digit(uint32_t o) { return o >= '0' && o <= '9'; }
static int is_alpha(uint32_t o) { return in_r(o, ALPHA, NR(ALPHA)); }
static int is_alnum(uint32_t o) { return is_digit(o) || is_alpha(o); }
static int is_asc_alpha(uint32_t o) { return (o >= 'A' && o <= 'Z') || (o >= 'a' && o <= 'z'); }

static uint32_t lower_cp(uint32_t o)
{
    if ((o >= 0x41 && o <= 0x5A) || (o >= 0xC0 && o <= 0xDE && o != 0xD7))
        return o + 0x20;
    if ((o >= 0x100 && o <= 0x137) || (o >= 0x14A && o <= 0x177))
        return o | 1;
    if ((o >= 0x139 && o <= 0x148) || (o >= 0x179 && o <= 0x17E))
        return (o & 1) ? o + 1 : o;
    if (o == 0x130)
        return 0x69;
    if (o == 0x178)
        return 0xFF;
    if (o >= 0x391 && o <= 0x3A9 && o != 0x3A2)
        return o + 0x20;
    if (o >= 0x410 && o <= 0x42F)
        return o + 0x20;
    if (o >= 0x400 && o <= 0x40F)
        return o + 0x50;
    return o;
}

static int is_lower_cp(uint32_t o)
{
    if ((o >= 0x61 && o <= 0x7A) || (o >= 0xDF && o <= 0xFF && o != 0xF7))
        return 1;
    if ((o >= 0x100 && o <= 0x137) || (o >= 0x14A && o <= 0x177))
        return (int)(o & 1);
    if ((o >= 0x139 && o <= 0x148) || (o >= 0x179 && o <= 0x17E))
        return !(o & 1);
    if (o == 0x131 || o == 0x138 || o == 0x149 || o == 0x17F)
        return 1;
    return (o >= 0x250 && o <= 0x2AF) || (o >= 0x3AC && o <= 0x3CE) || (o >= 0x430 && o <= 0x45F);
}
static int is_upper_cp(uint32_t o) { return lower_cp(o) != o; }

#define LW_MAX 48
typedef struct {
    uint32_t c[LW_MAX];
    int n;
} lw_t;

static void lw_set(lw_t *l, const uint32_t *c, int n)
{
    if (n > LW_MAX) {
        l->n = -1;
        return;
    }
    for (int i = 0; i < n; i++)
        l->c[i] = lower_cp(c[i]);
    l->n = n;
}

static int is_lower_eq(const uint32_t *c, int n)
{
    for (int i = 0; i < n; i++)
        if (lower_cp(c[i]) != c[i])
            return 0;
    return 1;
}

static int isupper_s(const uint32_t *c, int n)
{
    int up = 0;
    for (int i = 0; i < n; i++) {
        if (is_lower_cp(c[i]))
            return 0;
        up |= is_upper_cp(c[i]);
    }
    return up;
}

static int islower_s(const uint32_t *c, int n)
{
    int lo = 0;
    for (int i = 0; i < n; i++) {
        if (is_upper_cp(c[i]))
            return 0;
        lo |= is_lower_cp(c[i]);
    }
    return lo;
}

static int all_digits(const uint32_t *c, int n)
{
    if (!n)
        return 0;
    for (int i = 0; i < n; i++)
        if (!is_digit(c[i]))
            return 0;
    return 1;
}

static int all_alpha(const uint32_t *c, int n)
{
    if (!n)
        return 0;
    for (int i = 0; i < n; i++)
        if (!is_alpha(c[i]))
            return 0;
    return 1;
}

static int any_digit(const uint32_t *c, int n)
{
    for (int i = 0; i < n; i++)
        if (is_digit(c[i]))
            return 1;
    return 0;
}

static int any_alpha(const uint32_t *c, int n)
{
    for (int i = 0; i < n; i++)
        if (is_alpha(c[i]))
            return 1;
    return 0;
}

#define PRIMARY 0x2C8
#define SECONDARY 0x2CC
static int is_vowel(uint32_t c)
{
    static const uint32_t V[] = {'a', 'e', 'i', 'o', 'u', 0xE6, 0x251, 0x250, 0x252, 0x254, 0x259, 0x25B, 0x25C,
                                 0x26A, 0x28A, 0x28C, 'A', 'E', 'I', 'O', 'U', 'W', 'Y', 0x1D4A, 0x1D7B, 0x25A, 0x25D};
    for (unsigned i = 0; i < sizeof(V) / sizeof(V[0]); i++)
        if (V[i] == c)
            return 1;
    return 0;
}

static int is_punct(uint32_t c)
{
    return c == ',' || c == '.' || c == '!' || c == '?' || c == ';' || c == ':' || c == 0x2014 || c == 0x2026;
}
static int is_dropped(uint32_t c)
{
    return c == '"' || c == '\'' || c == 0x201C || c == 0x201D || c == 0x2018 || c == 0x2019 || c == '(' || c == ')' ||
           c == '[' || c == ']' || c == '*' || c == '_' || c == '`' || c == '#';
}

static int kv_cmp(const uint8_t *a, int an, const uint8_t *b, int bn)
{
    int n = an < bn ? an : bn;
    int r = memcmp(a, b, (size_t)n);
    return r ? r : an - bn;
}

static const uint8_t *kv_get(const kvt *k, const uint8_t *key, int kn, int *vn)
{
    uint32_t lo = 0, hi = k->n;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        const uint8_t *e = k->p + rd32(k->p + 4 + 4 * mid);
        int c = kv_cmp(e + 1, e[0], key, kn);
        if (c == 0) {
            *vn = rd16(e + 1 + e[0]);
            return e + 3 + e[0];
        }
        if (c < 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    return NULL;
}

static const uint8_t *kv_us(const kvt *k, const uint32_t *c, int n, int *vn)
{
    uint8_t buf[256];
    int kn = enc(c, n, buf, 255);
    if (kn < 0)
        return NULL;
    return kv_get(k, buf, kn, vn);
}

static int enc_lower(const uint32_t *c, int n, uint8_t *buf, int cap)
{
    int k = 0;
    for (int i = 0; i < n; i++) {
        if (k + 4 > cap)
            return -1;
        k += utf8_enc(lower_cp(c[i]), buf + k);
    }
    return k;
}

static const uint8_t *kv_a(const kvt *k, const char *key, int *vn)
{
    return kv_get(k, (const uint8_t *)key, (int)strlen(key), vn);
}

static int kv_str(lk_text *t, const kvt *k, const uint32_t *c, int n, us *out)
{
    int vn;
    const uint8_t *v = kv_us(k, c, n, &vn);
    if (!v)
        return 0;
    *out = us_from(t, v, (size_t)vn);
    return 1;
}

static int ctx_id(lk_text *t, const uint32_t *c, int n)
{
    uint8_t key[256], w[256];
    int kn = enc_lower(c, n, key, 255);
    if (kn < 0 || !t->ctxw_nb)
        return 1;
    uint32_t lo = 0, hi = t->ctxw_nb;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        const uint8_t *e = t->ctxw + rd32(t->ctxw + 12 + 4 * mid);
        if (kv_cmp(e + 2, e[1], key, kn) <= 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (!lo)
        return 1;
    uint32_t b = lo - 1, cnt = t->ctxw_n - b * t->ctxw_B;
    if (cnt > t->ctxw_B)
        cnt = t->ctxw_B;
    const uint8_t *e = t->ctxw + rd32(t->ctxw + 12 + 4 * b);
    int wn = 0;
    for (uint32_t i = 0; i < cnt; i++) {
        int a = e[0], sl = e[1];
        if (a > wn)
            return 1;
        memcpy(w + a, e + 2, (size_t)sl);
        wn = a + sl;
        int r = kv_cmp(w, wn, key, kn);
        if (!r)
            return rd16(e + 2 + sl);
        if (r > 0)
            return 1;
        e += 4 + sl;
    }
    return 1;
}

typedef struct {
    const uint8_t *d;
    uint32_t p, end;
} bitr;

static int bit(bitr *r)
{
    if (r->p >= r->end)
        return -1;
    int b = (r->d[r->p >> 3] >> (7 - (r->p & 7))) & 1;
    r->p++;
    return b;
}

static int hsym(lk_text *t, bitr *r, uint32_t table)
{
    if (table >= t->ntables)
        return -1;
    const uint8_t *h = t->lexh + rd32(t->lexh + 4 + 4 * table);
    const uint8_t *syms = h + 36;
    int code = 0, first = 0, index = 0;
    for (int len = 1; len <= 16; len++) {
        int b = bit(r);
        if (b < 0)
            return -1;
        code |= b;
        int count = rd16(h + 2 * len);
        if (code - count < first)
            return rd16(syms + 2 * (index + code - first));
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }
    return -1;
}

static int lex_find(lk_text *t, const uint8_t *key, int kn, us *out)
{
    if (!t->nblocks)
        return 0;
    uint32_t lo = 0, hi = t->nblocks;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        const uint8_t *f = t->lexk + rd32(t->keyoff + 4 * mid);
        if (kv_cmp(f + 1, f[0], key, kn) <= 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (lo == 0)
        return 0;
    uint32_t b = lo - 1;
    bitr r = {t->lexd, rd32(t->bitoff + 4 * b), t->lexd_len * 8};
    uint8_t w[256];
    uint8_t q[512];
    int wn = 0, qn = 0;
    uint32_t cnt = t->nwords - b * t->B;
    if (cnt > t->B)
        cnt = t->B;
    for (uint32_t e = 0; e < cnt; e++) {
        int a = hsym(t, &r, 0);
        if (a < 0 || a > wn)
            return -1;
        wn = a;
        int ctx = a ? w[a - 1] : 0;
        for (;;) {
            int x = hsym(t, &r, 2 + (uint32_t)ctx);
            if (x < 0 || wn >= 255)
                return -1;
            if (x == 0)
                break;
            w[wn++] = (uint8_t)x;
            ctx = x;
        }
        int c = kv_cmp(w, wn, key, kn);
        int pa = hsym(t, &r, 1);
        if (pa < 0 || pa > qn)
            return -1;
        qn = pa;
        ctx = pa ? q[pa - 1] : 0;
        for (;;) {
            int x = hsym(t, &r, 258 + (uint32_t)ctx);
            if (x < 0 || qn >= 511 || (uint32_t)x > t->K)
                return -1;
            if (x == 0)
                break;
            q[qn++] = (uint8_t)x;
            ctx = x;
        }
        if (c == 0) {
            out->n = 0;
            for (int i = 0; i < qn; i++)
                us_push(t, out, rd32(t->psym + 4 + 4 * (q[i] - 1)));
            return 1;
        }
        if (c > 0)
            return 0;
    }
    return 0;
}

static int lex_us(lk_text *t, const uint32_t *c, int n, us *out)
{
    uint8_t buf[256];
    int kn = enc_lower(c, n, buf, 255);
    if (kn < 0)
        return 0;
    return lex_find(t, buf, kn, out) > 0;
}

typedef struct {
    us *v;
    int n, cap;
} ul;

static void ul_push(lk_text *t, ul *l, us s)
{
    if (l->n == l->cap) {
        int cap = l->cap ? l->cap * 2 : 8;
        us *v = (us *)ar_alloc(t, sizeof(us) * cap);
        if (!v)
            return;
        if (l->n)
            memcpy(v, l->v, sizeof(us) * l->n);
        l->v = v;
        l->cap = cap;
    }
    l->v[l->n++] = s;
}

typedef struct {
    lk_text *t;
    int fail;
} nr;

static us atom(nr *R, const char *key)
{
    us o = {0, 0, 0};
    int vn;
    const uint8_t *v = kv_a(&R->t->atom, key, &vn);
    if (!v) {
        R->fail = 1;
        return o;
    }
    return us_from(R->t, v, (size_t)vn);
}

static int has_atom(nr *R, const char *key)
{
    int vn;
    return kv_a(&R->t->atom, key, &vn) != NULL;
}

static us atom_n(nr *R, const char *pre, unsigned v)
{
    char k[24];
    int i = 0;
    while (*pre)
        k[i++] = *pre++;
    char d[12];
    int n = 0;
    do {
        d[n++] = (char)('0' + v % 10);
        v /= 10;
    } while (v);
    while (n)
        k[i++] = d[--n];
    k[i] = 0;
    return atom(R, k);
}

static us atom_c(nr *R, uint32_t c)
{
    char k[5];
    uint8_t b[4];
    int n = utf8_enc(c, b);
    memcpy(k, b, (size_t)n);
    k[n] = 0;
    return atom(R, k);
}

static us cat2(lk_text *t, us a, us b)
{
    us o = {0, 0, 0};
    us_cats(t, &o, &a);
    us_cats(t, &o, &b);
    return o;
}

static void group(nr *R, ul *out, unsigned n, int pre)
{
    unsigned h = n / 100, r = n % 100;
    if (h)
        ul_push(R->t, out, cat2(R->t, atom_n(R, "", h), atom(R, "hundred")));
    if (r) {
        char k[12] = "pre:";
        int i = 4;
        if (r >= 10)
            k[i++] = (char)('0' + r / 10);
        k[i++] = (char)('0' + r % 10);
        k[i] = 0;
        ul_push(R->t, out, pre && has_atom(R, k) ? atom(R, k) : atom_n(R, "", r));
    }
}

static int integer(nr *R, ul *out, const uint32_t *d, int n)
{
    int z = 0;
    while (z < n && d[z] == '0')
        z++;
    if (n - z > 12)
        return 0;
    unsigned long long v = 0;
    for (int i = z; i < n; i++)
        v = v * 10 + (d[i] - '0');
    if (v >= 1000000000000ULL)
        return 0;
    if (v == 0) {
        ul_push(R->t, out, atom(R, "0"));
        return 1;
    }
    if (v >= 1900 && v <= 1999 && n == 4) {
        ul_push(R->t, out, cat2(R->t, atom(R, "19"), atom(R, "hundred")));
        if (v % 100)
            ul_push(R->t, out, atom_n(R, "", (unsigned)(v % 100)));
        return 1;
    }
    static const unsigned long long SC[3] = {1000000000ULL, 1000000ULL, 1000ULL};
    static const char *const NM[3] = {"billion", "million", "thousand"};
    for (int k = 0; k < 3; k++) {
        unsigned long long q = v / SC[k];
        v %= SC[k];
        if (q) {
            group(R, out, (unsigned)q, 1);
            ul_push(R->t, out, atom(R, NM[k]));
        }
    }
    if (v)
        group(R, out, (unsigned)v, 0);
    return 1;
}

static int integer_u(nr *R, ul *out, unsigned long long v)
{
    uint32_t d[24];
    int n = 0;
    char tmp[24];
    int k = 0;
    do {
        tmp[k++] = (char)('0' + v % 10);
        v /= 10;
    } while (v);
    while (k)
        d[n++] = (uint32_t)tmp[--k];
    return integer(R, out, d, n);
}

static void digits(nr *R, ul *out, const uint32_t *d, int n)
{
    lk_text *t = R->t;
    if (n <= 3) {
        int z = 0;
        while (z < n && d[z] == '0')
            z++;
        if (z > n - 1)
            z = n - 1;
        us zs = {0, 0, 0};
        for (int i = 0; i < z; i++) {
            us a = atom(R, "0");
            us_cats(t, &zs, &a);
        }
        ul_push(t, out, zs);
        integer(R, out, d + z, n - z);
        return;
    }
    if (n == 4) {
        us s = {0, 0, 0};
        for (int i = 0; i < 4; i++) {
            us a = atom_c(R, d[i]);
            us_cats(t, &s, &a);
        }
        ul_push(t, out, s);
        return;
    }
    int first = n % 3 ? n % 3 : 3;
    for (int i = 0; i < n;) {
        int g = i == 0 ? first : 3;
        us s = {0, 0, 0};
        for (int j = 0; j < g; j++) {
            us a = atom_c(R, d[i + j]);
            us_cats(t, &s, &a);
        }
        ul_push(t, out, s);
        i += g;
    }
}

static int number(nr *R, ul *out, const uint32_t *s, int n)
{
    lk_text *t = R->t;
    int dot = -1;
    for (int i = 0; i < n; i++)
        if (s[i] == '.') {
            dot = i;
            break;
        }
    int wn = dot < 0 ? n : dot;
    us dg = {0, 0, 0};
    int comma = 0;
    for (int i = 0; i < wn; i++) {
        if (s[i] == ',')
            comma = 1;
        else
            us_push(t, &dg, s[i]);
    }
    if (dg.n > 1 && dg.c[0] == '0' && !comma)
        digits(R, out, dg.c, dg.n);
    else if (!integer(R, out, dg.c, dg.n))
        return 0;
    if (dot >= 0 && dot + 1 < n) {
        ul_push(t, out, atom(R, "."));
        for (int i = dot + 1; i < n; i++)
            ul_push(t, out, atom_c(R, s[i]));
    }
    return 1;
}

static int ends_with(const us *s, const uint32_t *x, int n)
{
    if (s->n < n)
        return 0;
    for (int i = 0; i < n; i++)
        if (s->c[s->n - n + i] != x[i])
            return 0;
    return 1;
}

static const uint32_t SS_ST[] = {'s', 't'}, SS_ND[] = {0x259, 'n', 'd'}, SS_RD[] = {'d'}, SS_TH[] = {0x3B8};

static void suffix_sound(int which, const uint32_t **p, int *n)
{
    switch (which) {
    case 0: *p = SS_ST; *n = 2; break;
    case 1: *p = SS_ND; *n = 3; break;
    case 2: *p = SS_RD; *n = 1; break;
    default: *p = SS_TH; *n = 1; break;
    }
}

static void ordinal(nr *R, ul *out, unsigned long long v, int suffix)
{
    lk_text *t = R->t;
    unsigned r = (unsigned)(v % 100);
    if (!r) {
        ul tmp = {0, 0, 0};
        if (integer_u(R, &tmp, v))
            for (int i = 0; i < tmp.n; i++)
                ul_push(t, out, tmp.v[i]);
        ul_push(t, out, atom(R, "ord:th"));
        return;
    }
    ul head = {0, 0, 0};
    if (v - r) {
        if (!integer_u(R, &head, v - r))
            head.n = 0;
    }
    us whole = atom_n(R, "ord:", r);
    int rs = (r % 100 >= 10 && r % 100 <= 20) ? 3 : r % 10 == 1 ? 0 : r % 10 == 2 ? 1 : r % 10 == 3 ? 2 : 3;
    const uint32_t *rp;
    int rn;
    suffix_sound(rs, &rp, &rn);
    for (int i = 0; i < head.n; i++)
        ul_push(t, out, head.v[i]);
    if (!ends_with(&whole, rp, rn)) {
        ul_push(t, out, whole);
        return;
    }
    const uint32_t *sp;
    int sn;
    suffix_sound(suffix, &sp, &sn);
    us w = us_sub(t, whole.c, whole.n - rn);
    us_cat(t, &w, sp, sn);
    ul_push(t, out, w);
}

static void demote(us *s)
{
    for (int i = 0; i < s->n; i++)
        if (s->c[i] == PRIMARY)
            s->c[i] = SECONDARY;
}

static int letters(nr *R, ul *out, const uint32_t *g, int n, int first)
{
    lk_text *t = R->t;
    us o = {0, 0, 0};
    for (int i = 0; i < n; i++) {
        uint32_t lc = lower_cp(g[i]);
        char k[16] = "letter:";
        uint8_t b[4];
        int bn = utf8_enc(lc, b);
        memcpy(k + 7, b, (size_t)bn);
        k[7 + bn] = 0;
        if (!has_atom(R, k))
            return 0;
        us a = atom(R, k);
        if (i < n - 1 || (first && n == 1 && lc == 'a'))
            demote(&a);
        us_cats(t, &o, &a);
    }
    ul_push(t, out, o);
    return 1;
}

typedef struct {
    int s, n;
} seg;

static int nword(lk_text *t, const uint32_t *c, int n, us *out)
{
    if (kv_str(t, &t->cased, c, n, out) && out->n)
        return 1;
    us o = {0, 0, 0};
    if (lex_us(t, c, n, &o)) {
        *out = o;
        return 1;
    }
    return 0;
}

static int seq(const uint32_t *w, seg g, const char *a) { return eqa(w + g.s, g.n, a); }

static int say(lk_text *t, const uint32_t *w0, int wn, us *res)
{
    nr R = {t, 0};
    us w = us_sub(t, w0, wn);
    for (int i = 0; i < w.n; i++)
        if (w.c[i] == 0x2212)
            w.c[i] = '-';

    seg *sg = (seg *)ar_alloc(t, sizeof(seg) * (size_t)(w.n + 1));
    if (!sg)
        return 0;
    int ns = 0;
    for (int i = 0; i < w.n;) {
        int j = i;
        if (is_digit(w.c[i])) {
            while (j < w.n && is_digit(w.c[j]))
                j++;
            while (j + 3 < w.n && w.c[j] == ',' && is_digit(w.c[j + 1]) && is_digit(w.c[j + 2]) && is_digit(w.c[j + 3]))
                j += 4;
            if (j + 1 < w.n && w.c[j] == '.' && is_digit(w.c[j + 1])) {
                j++;
                while (j < w.n && is_digit(w.c[j]))
                    j++;
            }
        } else if (is_asc_alpha(w.c[i])) {
            while (j < w.n && is_asc_alpha(w.c[j]))
                j++;
        } else
            j = i + 1;
        sg[ns].s = i;
        sg[ns].n = j - i;
        ns++;
        i = j;
    }
    ul toks = {0, 0, 0};
    int glue = 0;
    const seg none = {0, 0};
    for (int i = 0; i < ns; i++) {
        seg g = sg[i], nx = i + 1 < ns ? sg[i + 1] : none, pv = i ? sg[i - 1] : none;
        const uint32_t *gc = w.c + g.s;
        ul part = {0, 0, 0};
        if (is_digit(gc[0])) {
            int hasdot = 0;
            for (int k = 0; k < g.n; k++)
                hasdot |= gc[k] == '.';
            int ord = -1;
            if (nx.n == 2) {
                static const char *const O[4] = {"st", "nd", "rd", "th"};
                for (int k = 0; k < 4; k++)
                    if (seq(w.c, nx, O[k]))
                        ord = k;
            }
            if (seq(w.c, pv, ":") && g.n == 2 && gc[0] == '0') {
                ul_push(t, &part, atom_c(&R, gc[0]));
                ul_push(t, &part, atom_c(&R, gc[1]));
            } else if (seq(w.c, nx, ":") && all_digits(gc, g.n)) {
                if (!integer(&R, &part, gc, g.n))
                    return 0;
            } else if (ord >= 0 && !hasdot) {
                unsigned long long v = 0;
                int sig = 0;
                for (int k = 0; k < g.n; k++) {
                    if (gc[k] == ',')
                        continue;
                    if (sig || gc[k] != '0')
                        sig++;
                    v = v * 10 + (gc[k] - '0');
                }
                if (sig > 15)
                    return 0;
                ordinal(&R, &part, v, ord);
                i++;
            } else if (seq(w.c, nx, "s") && !hasdot) {
                if (!number(&R, &part, gc, g.n))
                    return 0;
                ul_push(t, &part, atom(&R, "suffix:s"));
                i++;
            } else if (!number(&R, &part, gc, g.n))
                return 0;
            if (R.fail)
                return 0;
            int k0 = 0;
            if (glue && toks.n && part.n) {
                us_cats(t, &toks.v[toks.n - 1], &part.v[0]);
                k0 = 1;
            }
            for (int k = k0; k < part.n; k++)
                ul_push(t, &toks, part.v[k]);
            glue = 0;
        } else if (all_alpha(gc, g.n)) {
            us y = {0, 0, 0};
            int ok;
            if (seq(w.c, pv, "-") && g.n > 1) {
                ok = nword(t, gc, g.n, &y);
                if (ok)
                    ul_push(t, &part, y);
            } else if (g.n > 1 && islower_s(gc, g.n) && nword(t, gc, g.n, &y) && (seq(w.c, nx, "-") || !pv.n)) {
                ul_push(t, &part, y);
                ok = 1;
            } else if (g.n > 3 && nword(t, gc, g.n, &y)) {
                ul_push(t, &part, y);
                ok = 1;
            } else if (g.n <= 3 || isupper_s(gc, g.n)) {
                ok = letters(&R, &part, gc, g.n, toks.n == 0);
            } else
                ok = 0;
            if (!ok || R.fail)
                return 0;
            int k0 = 0;
            if (glue && toks.n && part.n) {
                us_cats(t, &toks.v[toks.n - 1], &part.v[0]);
                k0 = 1;
            }
            for (int k = k0; k < part.n; k++)
                ul_push(t, &toks, part.v[k]);
            glue = 0;
        } else if (g.n == 1 && (gc[0] == '\'' || gc[0] == 0x2019) && seq(w.c, nx, "s") && toks.n) {
            ul_push(t, &toks, atom(&R, "suffix:s"));
            i++;
        } else if (g.n == 1 && (gc[0] == '$' || gc[0] == 0xA3 || gc[0] == 0x20AC) && !toks.n) {
            ul_push(t, &toks, atom_c(&R, gc[0]));
        } else if (g.n == 1 && gc[0] == '-') {
            int nd = nx.n && is_digit(w.c[nx.s]);
            if (!toks.n && nd)
                ul_push(t, &toks, atom(&R, "minus"));
            else if (toks.n && nd && all_alpha(w.c + pv.s, pv.n))
                ul_push(t, &toks, (us){0, 0, 0});
            else if (toks.n && nd)
                ul_push(t, &toks, atom(&R, "-"));
            else if (toks.n && all_alpha(w.c + nx.s, nx.n))
                glue = 1;
            else if (!nx.n) {
            } else
                return 0;
        } else if (g.n == 1 && (gc[0] == '%' || gc[0] == 0xB0 || gc[0] == '/')) {
            ul_push(t, &toks, atom_c(&R, gc[0]));
        } else if (g.n == 1 && gc[0] == ':') {
            if (!(nx.n == 2 && all_digits(w.c + nx.s, 2)))
                ul_push(t, &toks, atom(&R, ":"));
        } else if (g.n == 1 && gc[0] == 0x2013) {
        } else
            return 0;
        if (R.fail)
            return 0;
    }
    if (!toks.n)
        return 0;

    us o = {0, 0, 0};
    for (int i = 0; i < toks.n; i++) {
        us tk = toks.v[i];
        if (i)
            us_push(t, &o, ' ');
        us_cats(t, &o, &tk);
        if (tk.n >= 2 && tk.c[tk.n - 2] == 0x259 && tk.c[tk.n - 1] == 0x279 && i + 1 < toks.n) {
            const us *nb = &toks.v[i + 1];
            for (int k = 0; k < nb->n; k++) {
                if (nb->c[k] == PRIMARY || nb->c[k] == SECONDARY)
                    continue;
                if (is_vowel(nb->c[k]))
                    us_push(t, &o, 0x279);
                break;
            }
        }
    }
    *res = o;
    return 1;
}

enum { SRC_LEX, SRC_OOV, SRC_NUM, SRC_SYM, SRC_EMPTY };

static void spell(lk_text *t, const uint32_t *w, int n, us *out)
{
    nr R = {t, 0};
    us o = {0, 0, 0};
    for (int i = 0; i < n; i++) {
        uint32_t lc = lower_cp(w[i]);
        char k[16] = "letter:";
        uint8_t b[4];
        int bn = utf8_enc(lc, b);
        memcpy(k + 7, b, (size_t)bn);
        k[7 + bn] = 0;
        if (!has_atom(&R, k))
            continue;
        us a = atom(&R, k);
        if (!a.n)
            continue;
        if (o.n)
            us_push(t, &o, ' ');
        us_cats(t, &o, &a);
    }
    *out = o;
}

static int base(lk_text *t, const uint32_t *w, int n, us *out)
{
    out->c = NULL;
    out->n = out->cap = 0;
    if (kv_str(t, &t->cased, w, n, out))
        return SRC_LEX;
    if (lex_us(t, w, n, out))
        return SRC_LEX;
    if (any_digit(w, n)) {
        if (say(t, w, n, out))
            return SRC_NUM;

        seg runs[64];
        int nr_ = 0, kind = 0, s = 0, cur = 0;
        for (int i = 0; i <= n; i++) {
            int k = i == n ? 0 : is_digit(w[i]) ? 1 : is_alpha(w[i]) ? 2 : 0;
            if (k != kind && cur) {
                if (nr_ < 64) {
                    runs[nr_].s = s;
                    runs[nr_].n = cur;
                }
                nr_++;
                cur = 0;
            }
            kind = k;
            if (k) {
                if (!cur)
                    s = i;
                cur++;
            }
        }
        if (nr_ > 64)
            nr_ = 64;
        if (nr_ && !(nr_ == 1 && runs[0].n == n)) {
            us o = {0, 0, 0};
            for (int r = 0; r < nr_; r++) {
                us b;
                base(t, w + runs[r].s, runs[r].n, &b);
                if (!b.n)
                    continue;
                if (o.n)
                    us_push(t, &o, ' ');
                us_cats(t, &o, &b);
            }
            *out = o;
            return SRC_NUM;
        }
    }
    if (kv_str(t, &t->symw, w, n, out))
        return SRC_SYM;
    if (!any_alpha(w, n)) {
        out->n = 0;
        return SRC_EMPTY;
    }
    if (n && w[n - 1] == '.') {
        int m = n;
        while (m && w[m - 1] == '.')
            m--;
        int dot = 0;
        for (int i = 0; i < m; i++)
            dot |= w[i] == '.';
        if (m && !dot)
            return base(t, w, m, out);
    }
    spell(t, w, n, out);
    return SRC_OOV;
}

static int32_t rq(int64_t acc, int32_t M, int32_t S, int64_t lo, int64_t hi)
{
    int64_t y = (acc * M + ((int64_t)1 << (S - 1))) >> S;
    return (int32_t)(y < lo ? lo : y > hi ? hi : y);
}

static int sym_id(lk_text *t, uint32_t c)
{
    for (uint32_t i = 0; i < t->nsyms; i++)
        if (rd32(t->syms + 4 + 4 * i) == c)
            return (int)i + 2;
    return 1;
}

static int shape(const uint32_t *w, int n)
{
    if (any_digit(w, n))
        return 4;
    if (!any_alpha(w, n))
        return 5;
    if (is_lower_eq(w, n))
        return 0;
    if (isupper_s(w, n))
        return 2;
    if (is_upper_cp(w[0]) && is_lower_eq(w + 1, n - 1))
        return 1;
    return 3;
}

static int mn(int a, int b) { return a < b ? a : b; }

static void features(lk_text *t, const us *words, const us *bases, const int *srcs, int n, int32_t *F)
{
    for (int i = 0; i < n; i++) {
        const us *w = &words[i], *b = &bases[i];
        int32_t *f = F + NFEAT * i;
        f[0] = ctx_id(t, w->c, w->n);
        f[1] = shape(w->c, w->n);
        uint32_t *bb = (uint32_t *)ar_alloc(t, sizeof(uint32_t) * (size_t)(b->n + 1));
        int bn = 0, np = 0, nsec = 0, sp = 0, nv = 0;
        if (!bb)
            return;
        for (int k = 0; k < b->n; k++) {
            uint32_t c = b->c[k];
            if (c == PRIMARY)
                np++;
            else if (c == SECONDARY)
                nsec++;
            else if (c == ' ')
                sp++;
            else
                bb[bn++] = c;
        }
        for (int k = 0; k < bn; k++)
            nv += is_vowel(bb[k]);
        f[2] = bn ? sym_id(t, bb[0]) : 0;
        f[3] = bn ? sym_id(t, bb[bn - 1]) : 0;
        f[4] = bn > 1 ? sym_id(t, bb[bn - 2]) : 0;
        f[5] = mn(np, 3);
        f[6] = mn(nsec, 3);
        f[7] = mn(nv, 7);
        f[8] = mn(b->n ? sp + 1 : 0, 3);
        f[9] = srcs[i];
        f[10] = i == 0;
        f[11] = i == n - 1;
        f[12] = mn(i, 7);
        f[13] = mn(n - 1 - i, 7);
    }
}

static void context_rows(lk_text *t, const int32_t *F, int lo, int hi, int o0, int o1, int16_t *r, int16_t *a,
                         int16_t *u, const uint8_t *nvar, uint8_t *best, uint8_t *join)
{
    int n = hi - lo;
    int8_t x[256];
    for (int i = 0; i < n; i++) {
        int k = 0;
        for (int e = 0; e < NFEAT; e++) {
            int row = F[NFEAT * (lo + i) + e];
            if (row < 0)
                row = 0;
            if (row >= t->emb[e].rows)
                row = t->emb[e].rows - 1;
            memcpy(x + k, t->emb[e].w + (size_t)row * t->emb[e].cols, t->emb[e].cols);
            k += t->emb[e].cols;
        }
        for (int o = 0; o < D; o++) {
            const int8_t *w = t->inpW + (size_t)o * t->emb_dim;
            int32_t acc = rdi32(t->inpB, o);
            for (int j = 0; j < t->emb_dim; j++)
                acc += (int32_t)x[j] * w[j];
            r[i * D + o] = (int16_t)rq(acc, rdi32(t->inpM, o), rdi32(t->inpS, o), -R_LIM - 1, R_LIM);
        }
    }
    for (uint32_t b = 0; b < t->nblk; b++) {
        const cblk *c = &t->cb[b];
        int d = (int)c->dil;
        for (int i = 0; i < n * D; i++)
            a[i] = (int16_t)(r[i] < 0 ? 0 : r[i] > A_MAX ? A_MAX : r[i]);
        for (int i = 0; i < n; i++)
            for (int o = 0; o < D; o++) {
                int32_t acc = rdi32(c->b3, o);
                const int8_t *w = c->w3 + (size_t)o * D * 3;
                for (int k = 0; k < 3; k++) {
                    int ti = i + (k - 1) * d;
                    if (ti < 0 || ti >= n)
                        continue;
                    const int16_t *in = a + ti * D;
                    for (int j = 0; j < D; j++)
                        acc += (int32_t)in[j] * w[j * 3 + k];
                }
                u[i * D + o] = (int16_t)rq(acc, rdi32(c->m3, o), rdi32(c->s3, o), 0, A_MAX);
            }
        for (int i = 0; i < n; i++)
            for (int o = 0; o < D; o++) {
                int32_t acc = rdi32(c->b1, o);
                const int8_t *w = c->w1 + (size_t)o * D;
                const int16_t *in = u + i * D;
                for (int j = 0; j < D; j++)
                    acc += (int32_t)in[j] * w[j];
                int32_t v = (int32_t)r[i * D + o] + rq(acc, rdi32(c->m1, o), rdi32(c->s1, o), -R_LIM - 1, R_LIM);
                r[i * D + o] = (int16_t)(v < -R_LIM - 1 ? -R_LIM - 1 : v > R_LIM ? R_LIM : v);
            }
    }
    for (int g = o0; g < o1; g++) {
        const int16_t *rr = r + (g - lo) * D;
        int16_t h[D];
        for (int j = 0; j < D; j++)
            h[j] = (int16_t)(rr[j] < 0 ? 0 : rr[j] > A_MAX ? A_MAX : rr[j]);

        int bj = -1;
        int32_t bv = 0;
        for (int o = 0; o < NFORM; o++) {
            if (o / NEDGE >= NSTRESS + nvar[g])
                continue;
            int32_t acc = rdi32(t->formB, o);
            const int8_t *w = t->formW + o * D;
            for (int j = 0; j < D; j++)
                acc += (int32_t)h[j] * w[j];
            if (bj < 0 || acc > bv) {
                bj = o;
                bv = acc;
            }
        }
        best[g] = (uint8_t)bj;
        int32_t jv[2];
        for (int o = 0; o < 2; o++) {
            int32_t acc = rdi32(t->joinB, o);
            const int8_t *w = t->joinW + o * D;
            for (int j = 0; j < D; j++)
                acc += (int32_t)h[j] * w[j];
            jv[o] = acc;
        }
        join[g] = jv[1] > jv[0];
    }
}

static int context(lk_text *t, const int32_t *F, int n, const uint8_t *nvar, uint8_t *best, uint8_t *join)
{
    int rows = n <= TILE + 2 * HALO ? n : TILE + 2 * HALO;
    int16_t *r = (int16_t *)ar_alloc(t, sizeof(int16_t) * (size_t)rows * D);
    int16_t *a = (int16_t *)ar_alloc(t, sizeof(int16_t) * (size_t)rows * D);
    int16_t *u = (int16_t *)ar_alloc(t, sizeof(int16_t) * (size_t)rows * D);
    if (!r || !a || !u || t->emb_dim > 256)
        return 0;
    if (n <= TILE + 2 * HALO) {
        context_rows(t, F, 0, n, 0, n, r, a, u, nvar, best, join);
        return 1;
    }
    for (int o0 = 0; o0 < n; o0 += TILE) {
        int o1 = o0 + TILE < n ? o0 + TILE : n;
        int lo = o0 - HALO > 0 ? o0 - HALO : 0, hi = o1 + HALO < n ? o1 + HALO : n;
        context_rows(t, F, lo, hi, o0, o1, r, a, u, nvar, best, join);
    }
    return 1;
}

static void stress_op(lk_text *t, const us *b, int op, us *o)
{
    *o = us_sub(t, b->c, b->n);
    int i;
    switch (op) {
    case 0: break;
    case 1: demote(o); break;
    case 2: {
        int k = 0;
        for (i = 0; i < o->n; i++)
            if (o->c[i] != PRIMARY && o->c[i] != SECONDARY)
                o->c[k++] = o->c[i];
        o->n = k;
        break;
    }
    case 3:
        for (i = 0; i < o->n; i++)
            if (o->c[i] == SECONDARY) {
                o->c[i] = PRIMARY;
                break;
            }
        break;
    case 4:
        for (i = 0; i < o->n; i++)
            if (o->c[i] == PRIMARY) {
                o->c[i] = SECONDARY;
                break;
            }
        break;
    case 5:
        for (i = o->n - 1; i >= 0; i--)
            if (o->c[i] == PRIMARY) {
                o->c[i] = SECONDARY;
                break;
            }
        break;
    default:
        for (i = 0; i < o->n; i++)
            if (o->c[i] == SECONDARY)
                o->c[i] = PRIMARY;
        break;
    }
}

static void edge_op(lk_text *t, us *s, int op)
{
    if (op == 0 || !s->n)
        return;
    if (op == 1) {
        if (s->c[s->n - 1] == 't')
            s->c[s->n - 1] = 0x27E;
    } else if (op == 2)
        us_push(t, s, 0x279);
    else if (s->c[s->n - 1] == 0x27E)
        s->c[s->n - 1] = 't';
}

static int variants(lk_text *t, const us *w, us *v)
{
    uint8_t buf[256];
    int kn = enc_lower(w->c, w->n, buf, 255), vn;
    const uint8_t *val = kn < 0 ? NULL : kv_get(&t->vars, buf, kn, &vn);
    if (!val)
        return 0;
    us all = us_from(t, val, (size_t)vn);
    int nv = 0, s = 0;
    for (int i = 0; i <= all.n && nv < NVAR; i++)
        if (i == all.n || all.c[i] == '\n') {
            v[nv++] = us_sub(t, all.c + s, i - s);
            s = i + 1;
        }
    return nv;
}

static int piece(lk_text *t, const uint32_t *pc, int pn)
{
    us p = us_sub(t, pc, pn);
    for (int i = 0; i < p.n; i++)
        if (in_r(p.c[i], SILENT, NR(SILENT)))
            p.c[i] = ' ';
    int n = 0;
    for (int i = 0; i < p.n; i++)
        if (p.c[i] != ' ' && (i == 0 || p.c[i - 1] == ' '))
            n++;
    if (!n)
        return 1;
    us *words = (us *)ar_alloc(t, sizeof(us) * (size_t)n);
    us *bases = (us *)ar_alloc(t, sizeof(us) * (size_t)n);
    us *forms = (us *)ar_alloc(t, sizeof(us) * (size_t)n);
    int *srcs = (int *)ar_alloc(t, sizeof(int) * (size_t)n);
    int32_t *F = (int32_t *)ar_alloc(t, sizeof(int32_t) * NFEAT * (size_t)n);
    uint8_t *nvar = (uint8_t *)ar_alloc(t, (size_t)n * 3);
    if (!words || !bases || !forms || !srcs || !F || !nvar)
        return 0;
    uint8_t *best = nvar + n, *join = nvar + 2 * n;
    int k = 0;
    for (int i = 0; i < p.n;) {
        if (p.c[i] == ' ') {
            i++;
            continue;
        }
        int j = i;
        while (j < p.n && p.c[j] != ' ')
            j++;
        words[k++] = us_sub(t, p.c + i, j - i);
        i = j;
    }
    for (int i = 0; i < n; i++)
        srcs[i] = base(t, words[i].c, words[i].n, &bases[i]);
    features(t, words, bases, srcs, n, F);
    for (int i = 0; i < n; i++) {
        us var[NVAR];
        nvar[i] = (uint8_t)variants(t, &words[i], var);
    }
    if (t->oom) /* p4_tts: features() may have left F unset */
        return 0;
    if (!context(t, F, n, nvar, best, join))
        return 0;
    for (int i = 0; i < n; i++) {
        us var[NVAR];
        int nv = variants(t, &words[i], var);
        int slot = best[i] / NEDGE, e = best[i] % NEDGE;
        if (t->oom || slot - NSTRESS >= nv) /* p4_tts: without memory there are fewer than the first time, and var[] is unset */
            return 0;
        us c;
        if (slot < NSTRESS)
            stress_op(t, &bases[i], slot, &c);
        else
            c = us_sub(t, var[slot - NSTRESS].c, var[slot - NSTRESS].n);
        edge_op(t, &c, e);
        forms[i] = c.n ? c : bases[i];
    }

    static const uint32_t sp = ' ';
    int base0 = t->phn;
    for (int i = 0; i < n; i++) {
        if (!forms[i].n)
            continue;
        int joined = i > 0 && join[i - 1] && forms[i - 1].n;
        if (t->phn > base0 && t->ph[t->phn - 1] != ' ' && !joined)
            ph_cat(t, &sp, 1);
        ph_cat(t, forms[i].c, forms[i].n);
    }
    if (t->oom)
        return 0;
    int s = base0, e = t->phn;
    while (s < e && is_space(t->ph[s]))
        s++;
    while (e > s && is_space(t->ph[e - 1]))
        e--;
    int sep = e > s && base0 && t->ph[base0 - 1] != ' ';
    if (e > s && s != base0 + sep) {
        if (sep && s == base0) {
            ph_cat(t, &sp, 1);
            if (t->oom)
                return 0;
        }
        memmove(t->ph + base0 + sep, t->ph + s, sizeof(uint32_t) * (size_t)(e - s));
    }
    if (sep)
        t->ph[base0] = ' ';
    t->phn = e > s ? base0 + sep + (e - s) : base0;
    return 1;
}

static int in_list(const uint32_t *c, int n, const char *const *L)
{
    uint8_t buf[128];
    int k = enc(c, n, buf, 127);
    if (k < 0)
        return 0;
    buf[k] = 0;
    for (; *L; L++)
        if (!strcmp((const char *)buf, *L))
            return 1;
    return 0;
}

static const char *const TITLES[] = {"dr", "mr", "mrs", "ms", "st", "vs", "etc", "e.g", "i.e", "no", "jr", "sr", "mt", 0};
static const char *const ABBREV[] = {"dr.", "mr.", "mrs.", "ms.", "st.", "jr.", "sr.", "vs.", "etc.", "e.g.", "i.e.",
                                     "prof.", "mt.", "no.", "a.m.", "p.m.", "u.s.", "approx.", 0};
static const char *const READ_PAST_BEFORE[] = {"already", "just", "was", "were", "been", "i've", "we've", "you've",
                                               "they've", "had", "has", "have", "never", "once", "recently", 0};
static const char *const READ_PAST_AFTER[] = {"yesterday", "last", "earlier", "ago", "already", "before", 0};
static const char *const LEAD_METAL[] = {"pipe", "pipes", "paint", "poisoning", "pencil", "pencils", "weight",
                                         "weights", "shot", "bullet", "bullets", "balloon", "acid", "crystal",
                                         "apron", "sinker", "solder", 0};
static const char *const WIND_VERB_BEFORE[] = {"to", "will", "would", "can", "could", "must", "should", "please", "i",
                                               "we", "you", "they", "and", "don't", "didn't", 0};
static const char *const WIND_OBJECT[] = {"the", "it", "up", "down", "back", "your", "my", "our", "his", "her", "them",
                                          "this", "that", "a", 0};
static const char *const LIVES_SUBJECT[] = {"he", "she", "it", "who", "that", "which", "everyone", "someone",
                                            "nobody", "one", "anyone", "everybody", "somebody", 0};
static const char *const LIVES_OWNER[] = {"our", "their", "my", "your", "his", "her", "its", "the", "many", "all",
                                          "these", "those", "whose", "two", "nine", "save", "both", 0};
static const char *const YEAR_BEFORE[] = {"in", "since", "by", "of", "from", "until", "till", "year", "circa",
                                          "around", "before", "after", "during", "summer", "winter", "spring",
                                          "fall", "autumn", 0};
static const char *const NAMES[][2] = {{"tchaikovsky", "chykoffsky"}, {"chopin", "showpan"}, {"goethe", "gerta"}};
static const char *const PRONOUN[][2] = {{"i", "eye"}, {"i'm", "eim"}, {"i'll", "isle"}, {"i've", "ive"}, {"i'd", "eyed"}};
static const char *const PRONOUN_AFTER[] = {
    "am", "are", "is", "was", "were", "do", "does", "did", "have", "has", "had", "can", "could", "will", "would",
    "shall", "should", "may", "might", "must", "aren't", "isn't", "wasn't", "weren't", "don't", "doesn't",
    "didn't", "haven't", "hasn't", "hadn't", "can't", "couldn't", "won't", "wouldn't", "shouldn't", "mustn't", 0};

static us ascii_us(lk_text *t, const char *a)
{
    us o = {0, 0, 0};
    while (*a)
        us_push(t, &o, (uint8_t)*a++);
    return o;
}

static void apos_c(uint32_t *c, int n)
{
    for (int i = 0; i < n; i++)
        if (c[i] == 0x2019)
            c[i] = '\'';
}

static int respell(lk_text *t, const us *word, const us *prev, const us *nxt, int nn, us *out)
{
    lw_t w, p, n0;
    lw_set(&w, word->c, word->n);
    if (w.n < 0)
        return 0;
    if (prev)
        lw_set(&p, prev->c, prev->n);
    else
        p.n = -1;
    if (word->n && word->c[0] == 'I') {
        lw_t wa = w;
        apos_c(wa.c, wa.n);
        for (int k = 0; k < 5; k++)
            if (eqa(wa.c, wa.n, PRONOUN[k][0])) {
                if (prev && p.n >= 0) {
                    lw_t pa = p;
                    apos_c(pa.c, pa.n);
                    if (in_list(pa.c, pa.n, PRONOUN_AFTER))
                        return 0;
                }
                *out = ascii_us(t, PRONOUN[k][1]);
                return 1;
            }
    }
    for (int k = 0; k < 3; k++)
        if (eqa(w.c, w.n, NAMES[k][0])) {
            *out = ascii_us(t, NAMES[k][1]);
            return 1;
        }
    if (nn)
        lw_set(&n0, nxt[0].c, nxt[0].n);
    else
        n0.n = -1;
    int hp = prev && p.n >= 0, h0 = nn && n0.n >= 0;
    if (eqa(w.c, w.n, "read")) {
        int r = hp && in_list(p.c, p.n, READ_PAST_BEFORE);
        for (int k = 0; k < nn && !r; k++) {
            lw_t x;
            lw_set(&x, nxt[k].c, nxt[k].n);
            r = x.n >= 0 && in_list(x.c, x.n, READ_PAST_AFTER);
        }
        if (r) {
            *out = ascii_us(t, "red");
            return 1;
        }
    } else if (eqa(w.c, w.n, "lead")) {
        if ((h0 && in_list(n0.c, n0.n, LEAD_METAL)) || (hp && eqa(p.c, p.n, "of"))) {
            *out = ascii_us(t, "led");
            return 1;
        }
    } else if (eqa(w.c, w.n, "wind") || eqa(w.c, w.n, "winds")) {
        const char *r = w.n == 5 ? "wineds" : "wined";
        if (h0 && (eqa(n0.c, n0.n, "up") || eqa(n0.c, n0.n, "down"))) {
            *out = ascii_us(t, r);
            return 1;
        }
        if (h0 && in_list(n0.c, n0.n, WIND_OBJECT) && (!prev || (hp && in_list(p.c, p.n, WIND_VERB_BEFORE)))) {
            *out = ascii_us(t, r);
            return 1;
        }
    } else if (eqa(w.c, w.n, "lives")) {
        if (hp && in_list(p.c, p.n, LIVES_SUBJECT)) {
            *out = ascii_us(t, "livs");
            return 1;
        }
        if (prev && prev->n && is_upper_cp(prev->c[0]) && !(hp && in_list(p.c, p.n, LIVES_OWNER))) {
            *out = ascii_us(t, "livs");
            return 1;
        }
    }
    if (hp && in_list(p.c, p.n, YEAR_BEFORE) && w.n == 4 && all_digits(w.c, 4)) {
        int y = (int)((w.c[0] - '0') * 1000 + (w.c[1] - '0') * 100 + (w.c[2] - '0') * 10 + (w.c[3] - '0'));
        if ((y >= 1100 && y <= 1999) || (y >= 2010 && y <= 2099)) {
            int hi = y / 100, lo = y % 100;
            char b[24];
            int k = 0;
            b[k++] = (char)('0' + hi / 10);
            b[k++] = (char)('0' + hi % 10);
            if (lo == 0) {
                memcpy(b + k, " hundred", 9);
            } else if (lo < 10) {
                memcpy(b + k, " oh ", 4);
                k += 4;
                b[k++] = (char)('0' + lo);
                b[k] = 0;
            } else {
                b[k++] = ' ';
                b[k++] = (char)('0' + lo / 10);
                b[k++] = (char)('0' + lo % 10);
                b[k] = 0;
            }
            *out = ascii_us(t, b);
            return 1;
        }
    }
    return 0;
}

static int clusters(lk_text *t, const uint32_t *c, int n, int **cs)
{
    int *o = (int *)ar_alloc(t, sizeof(int) * (size_t)(n + 1));
    if (!o) {
        static int none[1]; /* p4_tts: callers read cs[0] */
        *cs = none;
        return 0;
    }
    int k = 0;
    for (int i = 0; i < n; i++)
        if (!(k && is_mark(c[i])))
            o[k++] = i;
        else if (!k)
            o[k++] = i;
    o[k] = n;
    *cs = o;
    return k;
}

#define CL1(c, cs, i) ((cs)[(i) + 1] - (cs)[i] == 1 ? (int)(c)[(cs)[i]] : -1)

static int all_punct(lk_text *t, const us *s)
{
    int *cs;
    int k = clusters(t, s->c, s->n, &cs);
    for (int i = 0; i < k; i++) {
        int c = CL1(s->c, cs, i);
        if (c < 0 || !is_punct((uint32_t)c))
            return 0;
    }
    return 1;
}

typedef struct {
    us word, trail;
} wt;

static int piece_r(lk_text *t, const us *p)
{
    amark m = ar_mark(t);
    int ok = piece(t, p->c, p->n);
    ar_release(t, m);
    return ok;
}

static int phonemize(lk_text *t, const uint32_t *text, int tn)
{

    int ntok = 0;
    for (int i = 0; i < tn; i++)
        if (!is_space(text[i]) && (i == 0 || is_space(text[i - 1])))
            ntok++;
    wt *W = (wt *)ar_alloc(t, sizeof(wt) * (size_t)(ntok + 1));
    if (!W)
        return 0;
    int nw = 0;
    for (int i = 0; i < tn;) {
        if (is_space(text[i])) {
            i++;
            continue;
        }
        int j = i;
        while (j < tn && !is_space(text[j]))
            j++;
        const uint32_t *tok = text + i;
        int *cs;
        int k = clusters(t, tok, j - i, &cs);
        int a = 0, b = k;
        while (a < b && CL1(tok, cs, a) >= 0 && is_dropped((uint32_t)CL1(tok, cs, a)))
            a++;
        us trail = {0, 0, 0};
        while (a < b) {
            int c = CL1(tok, cs, b - 1);
            if (c < 0 || !(is_dropped((uint32_t)c) || is_punct((uint32_t)c)))
                break;
            if (is_punct((uint32_t)c)) {
                if (c == '.') {
                    lw_t l;
                    lw_set(&l, tok + cs[a], cs[b] - cs[a]);
                    if (l.n >= 0 && in_list(l.c, l.n, ABBREV))
                        break;
                }
                us_push(t, &trail, (uint32_t)c); /* p4_tts: collected backwards. A copy for each mark took memory with their square. */
            }
            b--;
        }
        for (int q = 0; q < trail.n / 2; q++) {
            uint32_t c = trail.c[q];
            trail.c[q] = trail.c[trail.n - 1 - q];
            trail.c[trail.n - 1 - q] = c;
        }
        int dash = a < b;
        for (int q = a; q < b && dash; q++)
            dash = CL1(tok, cs, q) == '-';
        if (dash) {
            W[nw].word = (us){0, 0, 0};
            W[nw].trail = (us){0, 0, 0};
            us_push(t, &W[nw].trail, 0x2014);
        } else {
            W[nw].word = a < b ? us_sub(t, tok + cs[a], cs[b] - cs[a]) : (us){0, 0, 0};
            W[nw].trail = trail;
        }
        nw++;
        i = j;
    }

    us clause = {0, 0, 0};
    int inclause = 0;
    for (int i = 0; i <= nw; i++) {
        int flush = i == nw || W[i].trail.n;
        if (i < nw && W[i].word.n) {
            const us *prev = i > 0 && !W[i - 1].trail.n ? &W[i - 1].word : NULL;
            us nxt[4];
            int nn = 0;
            if (!W[i].trail.n)
                for (int j = i + 1; j < nw && j < i + 5; j++) {
                    nxt[nn++] = W[j].word;
                    if (W[j].trail.n)
                        break;
                }
            us r;
            if (inclause)
                us_push(t, &clause, ' ');
            if (respell(t, &W[i].word, prev, nxt, nn, &r))
                us_cats(t, &clause, &r);
            else
                us_cats(t, &clause, &W[i].word);
            inclause = 1;
        }
        if (!flush)
            continue;
        if (inclause) {
            if (all_punct(t, &clause))
                ph_cat(t, clause.c, clause.n);
            else if (!piece_r(t, &clause))
                return 0;
        }
        clause = (us){0, 0, 0};
        inclause = 0;
        if (i < nw) {
            const us *pu = &W[i].trail;
            us pp = {0, 0, 0};
            int dd = 0;
            for (int k = 0; k + 1 < pu->n; k++)
                dd |= pu->c[k] == '.' && pu->c[k + 1] == '.';
            if (dd)
                us_push(t, &pp, 0x2026);
            else {
                int *cs;
                int k = clusters(t, pu->c, pu->n, &cs);
                us_cat(t, &pp, pu->c, cs[k < 2 ? k : 2]);
            }
            if (all_punct(t, &pp))
                ph_cat(t, pp.c, pp.n);
            else if (!piece_r(t, &pp))
                return 0;
        }
    }
    int s = 0, e = t->phn;
    while (s < e && is_space(t->ph[s]))
        s++;
    while (e > s && is_space(t->ph[e - 1]))
        e--;
    if (s)
        memmove(t->ph, t->ph + s, sizeof(uint32_t) * (size_t)(e - s));
    t->phn = e - s;
    return !t->oom;
}

static int to_ids(lk_text *t, const us *ph, int16_t **ids)
{
    int *cs;
    int k = clusters(t, ph->c, ph->n, &cs);
    int16_t *o = (int16_t *)ar_alloc(t, sizeof(int16_t) * (size_t)(k + 1));
    if (!o || t->oom) /* p4_tts: also when clusters() had no memory, instead of leaving the sentence out */
        return -1;
    int n = 0;
    for (int i = 0; i < k; i++) {
        int vn;
        const uint8_t *v = kv_us(&t->vocab, ph->c + cs[i], cs[i + 1] - cs[i], &vn);
        if (v && vn == 1)
            o[n++] = v[0];
    }
    *ids = o;
    return n;
}

typedef struct {
    lk_text_chunk_fn fn;
    void *ctx;
    int16_t *buf;
    int count, stop;
} emit_t;

static void emit_split(emit_t *E, const int16_t *ids, int n, int comma, int space)
{
    if (E->stop || n <= 0)
        return;
    if (n <= MAX_IDS) {
        E->buf[0] = 0;
        memcpy(E->buf + 1, ids, sizeof(int16_t) * (size_t)n);
        E->buf[n + 1] = 0;
        E->count++;
        if (E->fn && E->fn(E->ctx, E->buf, n + 2))
            E->stop = 1;
        return;
    }
    int mid = n / 2;
    int marks[2] = {comma, space};
    for (int m = 0; m < 2; m++) {
        int best = -1;
        for (int i = 0; i < n; i++)
            if (ids[i] == marks[m] && (best < 0 || abs(i - mid) < abs(best - mid)))
                best = i;
        if (best >= 0) {
            int k = best + 1;
            if (k > 0 && k < n) {
                emit_split(E, ids, k, comma, space);
                emit_split(E, ids + k, n - k, comma, space);
                return;
            }
        }
    }
    emit_split(E, ids, mid, comma, space);
    emit_split(E, ids + mid, n - mid, comma, space);
}

static int chunks(lk_text *t, const us *c, int **out)
{
    int nw = 0;
    for (int i = 0; i < c->n; i++)
        if (c->c[i] != ' ' && (i == 0 || c->c[i - 1] == ' '))
            nw++;
    int *o = (int *)ar_alloc(t, sizeof(int) * 2 * (size_t)(nw + 1));
    if (!o)
        return -1;
    int nc = 0, cs = -1, cur = 0;
    for (int i = 0; i < c->n;) {
        if (c->c[i] == ' ') {
            i++;
            continue;
        }
        int j = i;
        while (j < c->n && c->c[j] != ' ')
            j++;
        if (cs < 0)
            cs = i;
        cur++;
        uint32_t end = c->c[j - 1];
        int brk = end == '!' || end == '?' || end == ';' || end == ':' || (end == ',' && cur >= 12);
        if (end == '.') {
            lw_t l;
            lw_set(&l, c->c + i, j - i);
            int a = 0, b = l.n < 0 ? 0 : l.n;
            while (a < b && (l.c[a] == '(' || l.c[a] == '"' || l.c[a] == '\''))
                a++;
            while (b > a && (l.c[b - 1] == '(' || l.c[b - 1] == '"' || l.c[b - 1] == '\''))
                b--;
            while (b > a && l.c[b - 1] == '.')
                b--;
            if (l.n < 0 || !in_list(l.c + a, b - a, TITLES))
                brk = 1;
        }
        if (brk && cur >= (nc ? 1 : 3)) {
            o[2 * nc] = cs;
            o[2 * nc + 1] = j - cs;
            nc++;
            cs = -1;
            cur = 0;
        }
        i = j;
    }
    if (cs >= 0) {
        o[2 * nc] = cs;
        o[2 * nc + 1] = c->n - cs;
        nc++;
    }
    int k = 0;
    for (int i = 0; i < nc; i++) {
        int alnum = 0;
        for (int q = 0; q < o[2 * i + 1] && !alnum; q++)
            alnum = is_alnum(c->c[o[2 * i] + q]);
        if (alnum) {
            o[2 * k] = o[2 * i];
            o[2 * k + 1] = o[2 * i + 1];
            k++;
        }
    }
    *out = o;
    return k;
}

static us clean(lk_text *t, const us *in)
{
    us o = {0, 0, 0};
    us_reserve(t, &o, in->n);
    int sp = 0;
    for (int i = 0; i < in->n; i++) {
        uint32_t c = in->c[i];
        if (c == '*' || c == '_' || c == '`' || c == '#' || c == '>' || c == '|' || is_space(c)) {
            sp = 1;
            continue;
        }
        if (sp && o.n)
            us_push(t, &o, ' ');
        sp = 0;
        us_push(t, &o, c);
    }
    return o;
}

static int run(lk_text *t, const char *utf8, lk_text_chunk_fn fn, void *ctx, char *pout, size_t pcap)
{
    if (!t || !utf8)
        return -1;
    t->oom = 0;
    size_t len = strlen(utf8);
    us text = us_from(t, (const uint8_t *)utf8, len);
    us c = clean(t, &text);
    int *ch;
    int nc = chunks(t, &c, &ch);
    if (nc < 0 || t->oom) {
        ar_reset(t);
        return -1;
    }

    size_t keep = sizeof(uint32_t) * (size_t)c.n + sizeof(int) * 2 * (size_t)nc;
    uint8_t *save = (uint8_t *)malloc(keep + 1);
    if (!save) {
        ar_reset(t);
        return -1;
    }
    t->now += keep + 1;
    if (t->now > t->peak)
        t->peak = t->now;
    memcpy(save, c.c, sizeof(uint32_t) * (size_t)c.n);
    memcpy(save + sizeof(uint32_t) * (size_t)c.n, ch, sizeof(int) * 2 * (size_t)nc);
    const uint32_t *line = (const uint32_t *)save;
    const int *chunk = (const int *)(save + sizeof(uint32_t) * (size_t)c.n);
    ar_reset(t);
    emit_t E = {fn, ctx, NULL, 0, 0};
    size_t used = 0;
    int rc = 0;
    if (pout && pcap)
        pout[0] = 0;
    for (int i = 0; i < nc && !E.stop; i++) {
        t->phn = 0;
        if (!phonemize(t, line + chunk[2 * i], chunk[2 * i + 1])) {
            rc = -1;
            break;
        }
        if (pout) {
            uint8_t *b = (uint8_t *)ar_alloc(t, (size_t)t->phn * 4 + 2);
            int bn = b ? enc(t->ph, t->phn, b, t->phn * 4 + 1) : -1;
            if (bn < 0 || used + (size_t)bn + 2 > pcap) {
                rc = -2;
                break;
            }
            if (used)
                pout[used++] = ' ';
            memcpy(pout + used, b, (size_t)bn);
            used += (size_t)bn;
            pout[used] = 0;
        } else {
            int16_t *ids;
            us ph = {t->ph, t->phn, t->phcap};
            int n = to_ids(t, &ph, &ids);
            E.buf = n >= 0 ? (int16_t *)ar_alloc(t, sizeof(int16_t) * (size_t)(n + 2)) : NULL;
            if (n < 0 || !E.buf) {
                rc = -1;
                break;
            }
            emit_split(&E, ids, n, t->id_comma, t->id_space);
        }
        ar_reset(t);
    }
    ar_reset(t);
    free(save);
    t->now -= keep + 1;
    free(t->ph);
    t->now -= sizeof(uint32_t) * (size_t)t->phcap;
    t->ph = NULL;
    t->phn = t->phcap = 0;
    if (rc < 0)
        return rc;
    return pout ? (int)used : E.count;
}

int lk_text_run(lk_text *t, const char *utf8, lk_text_chunk_fn fn, void *ctx) { return run(t, utf8, fn, ctx, NULL, 0); }

int lk_text_phonemes(lk_text *t, const char *utf8, char *out, size_t cap)
{
    if (!out || !cap)
        return -1;
    return run(t, utf8, NULL, NULL, out, cap);
}

size_t lk_text_ram_bytes(const lk_text *t) { return t ? sizeof(*t) + t->peak : 0; }

static const uint8_t *section(const uint8_t *d, size_t len, const char *tag, uint32_t *n)
{
    uint32_t ns = rd32(d + 4);
    if (8 + 12 * (size_t)ns > len)
        return NULL;
    for (uint32_t i = 0; i < ns; i++) {
        const uint8_t *e = d + 8 + 12 * i;
        if (!memcmp(e, tag, 4)) {
            uint32_t o = rd32(e + 4), l = rd32(e + 8);
            if ((size_t)o + l > len)
                return NULL;
            *n = l;
            return d + o;
        }
    }
    return NULL;
}

int lk_text_open(lk_text **out, const uint8_t *d, size_t len)
{
    *out = NULL;
    if (!d || len < 8 || memcmp(d, "LKX1", 4))
        return -1;
    lk_text *t = (lk_text *)calloc(1, sizeof(lk_text));
    if (!t)
        return -2;
    uint32_t n;
    const uint8_t *s;
    kvt *kvs[5] = {&t->vocab, &t->atom, &t->cased, &t->symw, &t->vars};
    const char *kt[5] = {"VOCB", "ATOM", "CASE", "SYMW", "VARS"};
    for (int i = 0; i < 5; i++) {
        if (!(s = section(d, len, kt[i], &n)) || n < 4)
            goto bad;
        kvs[i]->p = s;
        kvs[i]->n = rd32(s);
    }
    if (!(s = section(d, len, "CTXW", &n)) || n < 12)
        goto bad;
    t->ctxw = s;
    t->ctxw_n = rd32(s);
    t->ctxw_nb = rd32(s + 4);
    t->ctxw_B = rd32(s + 8);
    if (12 + 4 * (size_t)t->ctxw_nb > n || t->ctxw_B == 0)
        goto bad;
    if (!(s = section(d, len, "SYMS", &n)))
        goto bad;
    t->syms = s;
    t->nsyms = rd32(s);
    if (!(s = section(d, len, "PSYM", &n)))
        goto bad;
    t->psym = s;
    t->K = rd32(s);
    if (!(s = section(d, len, "LEXI", &n)) || n < 12)
        goto bad;
    t->nwords = rd32(s);
    t->nblocks = rd32(s + 4);
    t->B = rd32(s + 8);
    t->bitoff = s + 12;
    t->keyoff = s + 12 + 4 * t->nblocks;
    if (!(t->lexk = section(d, len, "LEXK", &n)) || !(t->lexh = section(d, len, "LEXH", &n)))
        goto bad;
    t->ntables = rd32(t->lexh);
    if (t->ntables < 258 + t->K + 1)
        goto bad;
    if (!(t->lexd = section(d, len, "LEXD", &t->lexd_len)))
        goto bad;
    if (!(s = section(d, len, "CTXM", &n)))
        goto bad;
    {
        const uint8_t *p = s, *end = s + n;
#define TAKE(dst, type, bytes)                                                                                         \
    do {                                                                                                               \
        if (p + (bytes) > end)                                                                                         \
            goto bad;                                                                                                  \
        dst = (type)p;                                                                                                 \
        p += ((bytes) + 3) & ~3u;                                                                                      \
    } while (0)
        t->emb_dim = 0;
        for (int e = 0; e < NFEAT; e++) {
            if (p + 4 > end)
                goto bad;
            t->emb[e].rows = rd16(p);
            t->emb[e].cols = rd16(p + 2);
            p += 4;
            TAKE(t->emb[e].w, const int8_t *, (size_t)t->emb[e].rows * t->emb[e].cols);
            t->emb_dim += t->emb[e].cols;
        }
        TAKE(t->inpW, const int8_t *, (size_t)D * t->emb_dim);
        TAKE(t->inpB, const uint8_t *, 4 * D);
        TAKE(t->inpM, const uint8_t *, 4 * D);
        TAKE(t->inpS, const uint8_t *, 4 * D);
        if (p + 4 > end)
            goto bad;
        t->nblk = rd32(p);
        p += 4;
        if (t->nblk > 8)
            goto bad;
        for (uint32_t b = 0; b < t->nblk; b++) {
            cblk *c = &t->cb[b];
            if (p + 4 > end)
                goto bad;
            c->dil = rd32(p);
            p += 4;
            TAKE(c->w3, const int8_t *, (size_t)D * D * 3);
            TAKE(c->b3, const uint8_t *, 4 * D);
            TAKE(c->m3, const uint8_t *, 4 * D);
            TAKE(c->s3, const uint8_t *, 4 * D);
            TAKE(c->w1, const int8_t *, (size_t)D * D);
            TAKE(c->b1, const uint8_t *, 4 * D);
            TAKE(c->m1, const uint8_t *, 4 * D);
            TAKE(c->s1, const uint8_t *, 4 * D);
        }
        TAKE(t->formW, const int8_t *, (size_t)NFORM * D);
        TAKE(t->formB, const uint8_t *, 4 * NFORM);
        TAKE(t->joinW, const int8_t *, (size_t)2 * D);
        TAKE(t->joinB, const uint8_t *, 4 * 2);
#undef TAKE
    }
    {
        int vn;
        const uint8_t *v = kv_a(&t->vocab, ",", &vn);
        t->id_comma = v ? v[0] : -1;
        v = kv_a(&t->vocab, " ", &vn);
        t->id_space = v ? v[0] : -1;
    }
    *out = t;
    return 0;
bad:
    free(t);
    return -1;
}

void lk_text_close(lk_text *t)
{
    if (!t)
        return;
    ar_reset(t);
    free(t);
}
