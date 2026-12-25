/* Leokani engine. MIT, Milliwatt Labs. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lk_internal.h"

typedef struct {
    const char *name;
    int nlen, dtype, ndim;
    uint32_t dims[4];
    const void *data;
    uint32_t bytes;
} tensor;

typedef struct {
    tensor *t;
    int n;
    char *err;
    size_t errlen;
    int bad;
} index_t;

static uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

static void fail(index_t *ix, const char *what, const char *name)
{
    if (!ix->bad && ix->err)
        snprintf(ix->err, ix->errlen, "%s: %s", what, name);
    ix->bad = 1;
}

static const tensor *find(index_t *ix, const char *name, int dtype)
{
    size_t L = strlen(name);
    for (int i = 0; i < ix->n; i++) {
        const tensor *t = &ix->t[i];
        if ((size_t)t->nlen == L && memcmp(t->name, name, L) == 0) {
            if (dtype && t->dtype != dtype) {
                fail(ix, "wrong type", name);
                return NULL;
            }
            return t;
        }
    }
    fail(ix, "missing tensor", name);
    return NULL;
}

enum { I8 = 1, I16 = 2, I32 = 3, I64 = 4, U8 = 5, U16 = 6 };

static const void *get(index_t *ix, const char *name, int dtype)
{
    const tensor *t = find(ix, name, dtype);
    return t ? t->data : NULL;
}

static int64_t scalar(index_t *ix, const char *name)
{
    const tensor *t = find(ix, name, 0);
    if (!t)
        return 0;
    switch (t->dtype) {
    case I32: return *(const int32_t *)t->data;
    case I64: return *(const int64_t *)t->data;
    default: fail(ix, "not a scalar", name); return 0;
    }
}

static const tensor *peek(index_t *ix, const char *name)
{
    size_t L = strlen(name);
    for (int i = 0; i < ix->n; i++)
        if ((size_t)ix->t[i].nlen == L && memcmp(ix->t[i].name, name, L) == 0)
            return &ix->t[i];
    return NULL;
}

static void lin(index_t *ix, lk_lin *L, const char *name)
{
    char k[64];
    snprintf(k, sizeof k, "%s.w4dims", name);
    const tensor *d4 = peek(ix, k);
    if (d4) {
        if (d4->dtype != I32 || d4->dims[0] != 2) {
            fail(ix, "bad 4-bit dims", k);
            return;
        }
        L->O = ((const int32_t *)d4->data)[0];
        L->I = ((const int32_t *)d4->data)[1];
        snprintf(k, sizeof k, "%s.w4", name);
        const tensor *w4 = find(ix, k, U8);
        snprintf(k, sizeof k, "%s.wm", name);
        const tensor *wm = find(ix, k, U16);
        if (!w4 || !wm)
            return;
        if (w4->bytes != (uint32_t)L->O * ((L->I + 1) / 2) ||
            wm->bytes != 2u * L->O * ((L->I + LK_G4 - 1) / LK_G4))
            fail(ix, "4-bit sizes", name);
        L->w4 = w4->data;
        L->wm = wm->data;
    } else {
        snprintf(k, sizeof k, "%s.w", name);
        const tensor *w = find(ix, k, 0);
        if (!w)
            return;
        L->O = (int)w->dims[0];
        L->I = (int)w->dims[1];
        L->w8 = w->dtype == I8 ? w->data : NULL;
        L->w16 = w->dtype == I16 ? w->data : NULL;
        if (!L->w8 && !L->w16)
            fail(ix, "weights not 8-bit/int16", k);
    }
    snprintf(k, sizeof k, "%s.b", name);
    L->b = get(ix, k, I32);
    snprintf(k, sizeof k, "%s.shift", name);
    L->shift = get(ix, k, I8);
    snprintf(k, sizeof k, "%s.bits", name);
    const tensor *bits = find(ix, k, I32);
    if (bits && (((const int32_t *)bits->data)[0] != 16 || ((const int32_t *)bits->data)[1] != 16))
        fail(ix, "this engine takes int16 activations only", name);
}

static void ln(index_t *ix, lk_ln *L, const char *name)
{
    char k[64];
    snprintf(k, sizeof k, "%s.g", name);
    const tensor *g = find(ix, k, I32);
    if (!g)
        return;
    L->C = (int)g->dims[0];
    if (L->C > 384)
        fail(ix, "LayerNorm wider than 384", name);
    L->g = g->data;
    snprintf(k, sizeof k, "%s.beta", name);
    L->beta = get(ix, k, I32);
    snprintf(k, sizeof k, "%s.eps", name);
    L->eps = scalar(ix, k);
    snprintf(k, sizeof k, "%s.k", name);
    L->k = (int)scalar(ix, k);
}

static void mlgru(index_t *ix, lk_mlgru *M, const char *name)
{
    char k[64];
    snprintf(k, sizeof k, "%s.fcg", name);
    lin(ix, &M->fcg, k);
    snprintf(k, sizeof k, "%s.wo", name);
    lin(ix, &M->wo, k);
    snprintf(k, sizeof k, "%s.sig_f", name);
    M->sig_f = get(ix, k, I16);
    snprintf(k, sizeof k, "%s.silu", name);
    M->silu = get(ix, k, I16);
    snprintf(k, sizeof k, "%s.sig_g", name);
    M->sig_g = get(ix, k, I16);
    snprintf(k, sizeof k, "%s.oshift", name);
    M->oshift = (int)scalar(ix, k);
    snprintf(k, sizeof k, "%s.obits", name);
    if (scalar(ix, k) != 16)
        fail(ix, "this engine takes int16 activations only", k);
}

int lk_model_open(lk_model **out, const uint8_t *blob, size_t len, char *err, size_t errlen)
{
    *out = NULL;
    if (len < 16 || memcmp(blob, "LKQ8", 4) != 0) {
        if (err)
            snprintf(err, errlen, "not an LKQ8 file");
        return -1;
    }
    if ((uintptr_t)blob & 15) {
        if (err)
            snprintf(err, errlen, "blob must be 16-byte aligned");
        return -1;
    }
    uint32_t ver = rd32(blob + 4), n = rd32(blob + 8), ml = rd32(blob + 12);
    if (ver != 1) {
        if (err)
            snprintf(err, errlen, "LKQ8 version %u, engine reads 1", (unsigned)ver);
        return -1;
    }
    index_t ix = {calloc(n, sizeof(tensor)), 0, err, errlen, 0};
    lk_model *m = calloc(1, sizeof *m);
    if (!ix.t || !m) {
        free(ix.t);
        free(m);
        return -2;
    }
    m->meta = (const char *)blob + 16;
    m->meta_len = ml;
    size_t p = 16 + ml;
    for (uint32_t i = 0; i < n; i++) {
        tensor *t = &ix.t[ix.n++];
        if (p + 2 > len)
            goto truncated;
        t->nlen = rd16(blob + p);
        t->name = (const char *)blob + p + 2;
        p += 2 + t->nlen;
        if (p + 2 > len)
            goto truncated;
        t->dtype = blob[p];
        t->ndim = blob[p + 1];
        p += 2;
        if (t->ndim > 4 || p + 4u * t->ndim + 4 > len)
            goto truncated;
        for (int d = 0; d < t->ndim; d++)
            t->dims[d] = rd32(blob + p + 4 * d);
        p += 4u * t->ndim;
        t->bytes = rd32(blob + p);
        p += 4;
        p += (16 - p % 16) % 16;
        if (p + t->bytes > len)
            goto truncated;
        t->data = blob + p;
        p += t->bytes;
    }

    const tensor *e = find(&ix, "a.embed", I16);
    if (e) {
        m->embed = e->data;
        m->n_vocab = (int)e->dims[0];
        m->emb = (int)e->dims[1];
    }
    char k[64];
    for (int i = 0; i < 3; i++) {
        snprintf(k, sizeof k, "a.conv%d", i);
        lin(&ix, &m->conv[i], k);
        snprintf(k, sizeof k, "a.gelu%d", i);
        m->gelu[i] = get(&ix, k, I16);
        snprintf(k, sizeof k, "a.ln%d", i);
        ln(&ix, &m->ln[i], k);
    }
    mlgru(&ix, &m->fwd, "a.fwd");
    mlgru(&ix, &m->bwd, "a.bwd");
    lin(&ix, &m->enc_out, "a.enc_out");
    ln(&ix, &m->enc_norm, "a.enc_norm");
    lin(&ix, &m->dur, "a.dur");
    const tensor *thr = find(&ix, "a.dur_thr", I32);
    if (thr && thr->dims[0] != LK_DUR_THR)
        fail(&ix, "duration table length", "a.dur_thr");
    m->dur_thr = thr ? thr->data : NULL;
    lin(&ix, &m->dec_in, "a.dec_in");
    for (int j = 0; j < 2; j++) {
        snprintf(k, sizeof k, "a.dec%d.ln", j);
        ln(&ix, &m->dec_ln[j], k);
        snprintf(k, sizeof k, "a.dec%d", j);
        mlgru(&ix, &m->dec[j], k);
    }
    m->frac_z = (int)scalar(&ix, "frac.enc.z");
    m->post_in_shift = (int)scalar(&ix, "a.post_in_shift");
    lin(&ix, &m->post, "a.post");
    m->post_gelu = get(&ix, "a.post_gelu", I16);
    lin(&ix, &m->head, "a.head");

    lin(&ix, &m->v_embed, "v.embed");
    ln(&ix, &m->v_norm, "v.norm");
    for (int b = 0; b < 8; b++) {
        snprintf(k, sizeof k, "v.b%d.dw", b);
        lin(&ix, &m->blk[b].dw, k);
        snprintf(k, sizeof k, "v.b%d.ln", b);
        ln(&ix, &m->blk[b].ln, k);
        snprintf(k, sizeof k, "v.b%d.pw1", b);
        lin(&ix, &m->blk[b].pw1, k);
        snprintf(k, sizeof k, "v.b%d.gelu", b);
        m->blk[b].gelu = get(&ix, k, I16);
        snprintf(k, sizeof k, "v.b%d.pw2", b);
        lin(&ix, &m->blk[b].pw2, k);
    }
    for (int b = 0; b < 8; b++)
        if (!m->blk[b].dw.w8)
            fail(&ix, "depthwise convs must be 8-bit", "v.b*.dw");
    ln(&ix, &m->v_final, "v.final");
    lin(&ix, &m->v_head, "v.head");
    m->v_exp = get(&ix, "v.exp", I32);
    m->v_sin = get(&ix, "v.sin", I16);
    m->turn_k = scalar(&ix, "v.turn_k");

    for (int i = 0; i < ix.n; i++) {
        const tensor *t = &ix.t[i];
        if (t->nlen > 5 && memcmp(t->name, "bits.", 5) == 0 && *(const int32_t *)t->data != 16)
            fail(&ix, "this engine takes int16 activations only", "bits.*");
    }

    if (!ix.bad && (m->emb != 192 || m->conv[0].I != 5 * 192 || m->fwd.wo.O != 256 || m->dec_in.I != 257 ||
                    m->dec_in.O != 384 || m->post.I != 5 * 384 || m->head.O != LK_MELS || m->v_embed.I != 7 * LK_MELS ||
                    m->blk[0].dw.I != 7 || m->blk[0].pw1.O != 768 || m->v_head.O != 2 * LK_BINS || !m->dec_in.w16))
        fail(&ix, "unexpected shapes", "model");
    free(ix.t);
    if (ix.bad) {
        free(m);
        return -3;
    }
    *out = m;
    return 0;
truncated:
    free(ix.t);
    free(m);
    if (err)
        snprintf(err, errlen, "truncated blob");
    return -1;
}

void lk_model_close(lk_model *m)
{
    free(m);
}

const char *lk_model_meta(const lk_model *m, size_t *len)
{
    if (len)
        *len = m->meta_len;
    return m->meta;
}
