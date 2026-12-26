/* The reader, after crates/yomi/src/model.rs of chibi-runtime (Apache-2.0):
 * 1. A character Transformer gives each character a vector.
 * 2. Each character is spread over `k` slots, and a slot Transformer and an output layer read the kana as CTC does.
 * 3. A decoder over the morae, attending to the characters, gives the falls of the pitch, the boundaries and the long
 *    vowels.
 * Without the reference's words with given readings: its own dictionary has English words alone, which text_replace()
 * reads. */
#include "chibi_yomi.h"

#include <stdio.h>
#include <string.h>

#include "chibi_debug.h"
#include "chibi_nn.h"
#include "chibi_text.h"

#define LAYERS_MAX 8
#define READ_MAX 96             /* characters read together: the slots' attention grows with the square */
#define PIECE_MIN 16            /* symbols of an utterance, about a second, unless the sentence is shorter */
#define PIECE_REST 8            /* fewer than this left stay with the piece before */
#define MARGIN 64               /* English words get longer in kana */

typedef struct {
    uint32_t d, emb, layers, slot_layers, heads, ff, k, max_chars, accent_layers, accent_ff, max_moras,
        longest_phrase;
} config_yomi_t;

typedef struct {
    norm_t norm1, cross_norm, ff_norm;
    attention_t self, cross;            /* cross: the decoder's only */
    matrix_t ff1, ff2;
} layer_t;

struct chibi_yomi {
    const config_yomi_t *c;
    const chibi_port_t *port;
    nn_t nn;
    matrix_t embed, widen, position, expand, slot, out, mora_embed, mora_position, fall, boundary, long_;
    norm_t norm, accent_norm;
    layer_t encoder[LAYERS_MAX], slots[LAYERS_MAX], decoder[LAYERS_MAX];
    text_tables_t text;
    const uint32_t *char_codes;         /* sorted, without <pad> and <unk> */
    const uint16_t *char_ids;
    const uint16_t *token_kana;         /* 0 for the blank */
    const mora_t *moras;                /* by id; the first two are <pad> and <unk> */
    int chars, tokens, n_moras;
    /* The text, and where the next sentence starts */
    uint32_t *source;
    int source_length, at;
    /* The sentence being given out */
    uint8_t *ids, *pitch;
    int symbols, given, capacity;
    chibi_yomi_profile_t profile;
    chibi_yomi_debug_t *debug;
};

/* ---- The file ---- */

static layer_t layer(reader_t *r, const char *stack, int i, const config_yomi_t *c, int ff, bool decoder)
{
    layer_t l = { 0 };
    char at[40];
#define PART(part) (snprintf(at, sizeof at, "%s.%d.%s", stack, i, part), at)
    int d = c->d;
    l.norm1 = nn_norm(r, PART("norm1"), d);
    l.self.qkv = nn_matrix(r, PART("attn.qkv"), d, 3 * d, true);
    l.self.out = nn_matrix(r, PART("attn.out"), d, d, true);
    if (decoder) {
        l.cross_norm = nn_norm(r, PART("cross_norm"), d);
        l.cross.qkv = nn_matrix(r, PART("cross.qkv"), d, 3 * d, true);
        l.cross.out = nn_matrix(r, PART("cross.out"), d, d, true);
    }
    l.ff_norm = nn_norm(r, PART("ff_norm"), d);
    l.ff1 = nn_matrix(r, PART("ff1"), d, ff, true);
    l.ff2 = nn_matrix(r, PART("ff2"), ff, d, true);
#undef PART
    return l;
}

/* The rows of a table of bytes with `width` bytes a row */
static const void *table(reader_t *r, const char *name, int width, int rows, int *count)
{
    const file_tensor_t *e = NULL;
    const void *data = nn_find(r, name, TENSOR_BYTES, rows, width, &e);
    if (count) {
        *count = e ? (int)e->rows : 0;
    }
    return data;
}

static bool config_ok(const config_yomi_t *c)
{
    return c->d && c->d <= 512 && c->heads && c->heads <= NN_HEADS_MAX && c->d % (c->heads * 16) == 0 && c->emb &&
           c->emb <= c->d && c->ff && c->ff <= 2000 && c->accent_ff && c->accent_ff <= 2000 && c->k && c->k <= 8 &&
           c->layers <= LAYERS_MAX && c->slot_layers <= LAYERS_MAX && c->accent_layers <= LAYERS_MAX &&
           c->max_chars && c->max_chars * c->k <= 4096 && c->max_moras && c->max_moras <= 4096;
}

chibi_err_t chibi_yomi_open(chibi_yomi_t **out, const void *file, size_t size, const chibi_port_t *port)
{
    *out = NULL;
    const file_head_t *head = file;
    const config_yomi_t *c = (const config_yomi_t *)(head + 1);
    if (size < sizeof *head + sizeof *c || memcmp(head->magic, "CHY1", 4) != 0 || head->version != 1 ||
        head->tensors > (size - sizeof *head - sizeof *c) / sizeof(file_tensor_t) || !config_ok(c)) {
        return CHIBI_BAD_FILE;
    }
    chibi_yomi_t *y = port->alloc(sizeof *y, false);
    if (!y) {
        return CHIBI_NO_MEMORY;
    }
    memset(y, 0, sizeof *y);
    y->c = c;
    y->port = port;
    reader_t r = { .file = file, .size = size, .table = (const file_tensor_t *)(c + 1), .tensors = head->tensors };
    int d = c->d;
    y->char_codes = table(&r, "char_codes", 4, 0, &y->chars);
    y->char_ids = table(&r, "char_ids", 2, y->chars, NULL);
    y->token_kana = table(&r, "token_kana", 2, 0, &y->tokens);
    y->moras = table(&r, "mora_kana", 4, 0, &y->n_moras);
    text_tables_t *t = &y->text;
    t->nfkc_codes = table(&r, "nfkc_codes", 4, 0, &t->nfkc);
    t->nfkc_at = table(&r, "nfkc_at", 2, t->nfkc + 1, NULL);
    t->nfkc_text = table(&r, "nfkc_text", 4, 0, NULL);
    t->compose = table(&r, "compose", 12, 0, &t->composed);
    t->words_at = table(&r, "words_at", 4, 0, &t->words);
    t->words--;                         /* the last row is the end */
    t->words_text = table(&r, "words_text", 1, 0, NULL);
    t->longest_phrase = c->longest_phrase;
    y->embed = nn_matrix(&r, "embed", c->emb, y->chars + 2, false);
    y->widen = nn_matrix(&r, "widen", c->emb, d, false);
    y->position = nn_matrix(&r, "position", d, c->max_chars, false);
    y->expand = nn_matrix(&r, "expand", d, c->k * d, true);
    y->slot = nn_matrix(&r, "slot", d, c->k, false);
    y->out = nn_matrix(&r, "out", d, y->tokens, true);
    y->norm = nn_norm(&r, "norm", d);
    y->mora_embed = nn_matrix(&r, "mora_embed", d, y->n_moras, false);
    y->mora_position = nn_matrix(&r, "mora_position", d, c->max_moras, false);
    y->accent_norm = nn_norm(&r, "accent_norm", d);
    y->fall = nn_matrix(&r, "fall", d, 2, true);
    y->boundary = nn_matrix(&r, "boundary", d, 3, true);
    y->long_ = nn_matrix(&r, "long", d, 2, true);
    for (int i = 0; i < (int)c->layers; i++) {
        y->encoder[i] = layer(&r, "encoder", i, c, c->ff, false);
    }
    for (int i = 0; i < (int)c->slot_layers; i++) {
        y->slots[i] = layer(&r, "slots", i, c, c->ff, false);
    }
    for (int i = 0; i < (int)c->accent_layers; i++) {
        y->decoder[i] = layer(&r, "decoder", i, c, c->accent_ff, true);
    }
    if (r.bad) {
        port->free(y);
        return CHIBI_BAD_FILE;
    }
    *out = y;
    return CHIBI_OK;
}

static void drop_text(chibi_yomi_t *y)
{
    y->port->free(y->source);
    y->port->free(y->ids);
    y->port->free(y->pitch);
    y->source = NULL;
    y->ids = y->pitch = NULL;
    y->source_length = y->at = y->symbols = y->given = y->capacity = 0;
}

void chibi_yomi_close(chibi_yomi_t *y)
{
    if (y) {
        drop_text(y);
        y->port->free(y);
    }
}

void chibi_yomi_set_debug(chibi_yomi_t *y, chibi_yomi_debug_t *debug)
{
    y->debug = debug;
}

const text_tables_t *chibi_yomi_tables(const chibi_yomi_t *y)
{
    return &y->text;
}

const chibi_yomi_profile_t *chibi_yomi_profile(const chibi_yomi_t *y)
{
    return &y->profile;
}

/* ---- The network ---- */

static int64_t now(const chibi_yomi_t *y)
{
    return y->port->now_us ? y->port->now_us() : 0;
}

/* x += row `index` of a table of vectors */
static void add_row(const matrix_t *table, int index, float *x)
{
    int width = table->inputs;
    if (table->f32) {
        for (int i = 0; i < width; i++) {
            x[i] += table->f32[index * width + i];
        }
        return;
    }
    const int8_t *row = table->q8 + index * table->stride;
    float scale = table->scale[index];
    for (int i = 0; i < width; i++) {
        x[i] += row[i] * scale;
    }
}

typedef struct {
    nn_t *nn;
    const layer_t *l;
    float *x;
    int rows;
} feed_t;

static void feed_job(void *arg, int worker, int i)
{
    const feed_t *f = arg;
    scratch_t *s = &f->nn->scratch[worker];
    int d = f->nn->channels, rows = nn_chunk_rows(f->rows, i);
    float *x = f->x + i * NN_CHUNK * d;
    for (int r = 0; r < rows; r++) {
        nn_normalize(&f->l->ff_norm, x + r * d, s->narrow + r * d);
    }
    matrix_apply(&f->l->ff1, s->narrow, rows, s->wide, s->q, s->scales);
    for (int j = 0; j < rows * f->l->ff1.outputs; j++) {
        s->wide[j] = s->wide[j] > 0 ? s->wide[j] : 0;
    }
    matrix_apply(&f->l->ff2, s->wide, rows, s->narrow, s->q, s->scales);
    for (int j = 0; j < rows * d; j++) {
        x[j] += s->narrow[j];
    }
}

/* Runs layers on x[rows, d] in place; a decoder's attend to memory[m, d] too. */
static bool run_layers(chibi_yomi_t *y, const layer_t *layers, int count, float *x, int rows, const float *memory, int m)
{
    for (int i = 0; i < count; i++) {
        const layer_t *l = &layers[i];
        if (!nn_attention(&y->nn, &l->self, &l->norm1, x, rows, NULL, 0, NULL, NULL, NULL) ||
            (memory && !nn_attention(&y->nn, &l->cross, &l->cross_norm, x, rows, memory, m, NULL, NULL, NULL))) {
            return false;
        }
        feed_t f = { &y->nn, l, x, rows };
        y->port->parallel(feed_job, &f, nn_chunks(rows));
    }
    return true;
}

static int argmax(const float *x, int n)
{
    int best = 0;
    for (int i = 1; i < n; i++) {
        best = x[i] > x[best] ? i : best;
    }
    return best;
}

static int find_char(const chibi_yomi_t *y, uint32_t c)
{
    int low = 0, high = y->chars;
    while (low < high) {
        int mid = (low + high) / 2;
        if (y->char_codes[mid] < c) {
            low = mid + 1;
        } else {
            high = mid;
        }
    }
    return low < y->chars && y->char_codes[low] == c ? y->char_ids[low] : 1;    /* <unk> */
}

typedef struct {
    float *x;                   /* [characters, d], what the characters mean */
    float *work, *logits;
    uint16_t *kana;
    mora_t *moras;
    uint8_t *marks;             /* [3, moras]: falls, boundaries, long vowels */
} work_t;

static void copy(float *to, const float *from, int n)
{
    if (to) {
        memcpy(to, from, n * sizeof *to);
    }
}

/* The symbols of n characters as the model reads them; their number or a chibi_err_t */
static int read_sentence(chibi_yomi_t *y, work_t *w, const uint32_t *text, int n, uint8_t *ids, uint8_t *pitch, int max)
{
    const config_yomi_t *c = y->c;
    const chibi_port_t *port = y->port;
    int d = c->d, k = c->k;
    int64_t start = now(y);
    y->profile.characters += n;
    w->x = port->alloc(n * d * sizeof(float), false);
    w->work = port->alloc(n * k * d * sizeof(float), false);
    w->logits = port->alloc(n * k * y->tokens * sizeof(float), false);
    w->kana = port->alloc(n * k * sizeof(uint16_t), false);
    w->moras = port->alloc(n * k * sizeof(mora_t), false);
    if (!w->x || !w->work || !w->logits || !w->kana || !w->moras) {
        return CHIBI_NO_MEMORY;
    }
    memset(w->work, 0, n * c->emb * sizeof(float));
    for (int i = 0; i < n; i++) {
        add_row(&y->embed, find_char(y, text[i]), w->work + i * c->emb);
    }
    nn_apply(&y->nn, &y->widen, w->work, n, w->x);
    for (int i = 0; i < n; i++) {
        add_row(&y->position, i, w->x + i * d);
    }
    if (!run_layers(y, y->encoder, c->layers, w->x, n, NULL, 0)) {
        return CHIBI_NO_MEMORY;
    }
    int64_t t = now(y);
    y->profile.encoder += t - start;

    float *slots = w->work;
    int rows = n * k;
    nn_apply(&y->nn, &y->expand, w->x, n, slots);
    for (int r = 0; r < rows; r++) {
        add_row(&y->slot, r % k, slots + r * d);
    }
    if (!run_layers(y, y->slots, c->slot_layers, slots, rows, NULL, 0)) {
        return CHIBI_NO_MEMORY;
    }
    for (int r = 0; r < rows; r++) {
        nn_normalize(&y->norm, slots + r * d, slots + r * d);
    }
    nn_apply(&y->nn, &y->out, slots, rows, w->logits);
    int kana = 0, previous = 0;
    for (int r = 0; r < rows; r++) {
        int best = argmax(w->logits + r * y->tokens, y->tokens);
        if (best != previous && y->token_kana[best]) {
            w->kana[kana++] = y->token_kana[best];
        }
        previous = best;
    }
    int u = text_moras(w->kana, kana, w->moras);
    start = now(y);
    y->profile.slots += start - t;
    if (y->debug) {
        copy(y->debug->encoded, w->x, n * d);
        copy(y->debug->logits, w->logits, rows * y->tokens);
        memcpy(y->debug->kana, w->kana, kana * sizeof *w->kana);
        y->debug->characters = n;
        y->debug->kanas = kana;
        y->debug->moras = u;
    }
    if (u == 0) {
        return 0;
    }
    if (u > (int)c->max_moras) {
        return CHIBI_BAD_INPUT;
    }

    float *z = w->work;                 /* [u, d], and u is at most n * k */
    float *answers = w->logits;         /* 3 of at most 3 a mora */
    w->marks = port->alloc(3 * u, false);
    if (!w->marks) {
        return CHIBI_NO_MEMORY;
    }
    memset(z, 0, u * d * sizeof *z);
    for (int j = 0; j < u; j++) {
        int id = 2;
        while (id < y->n_moras && (y->moras[id].kana != w->moras[j].kana || y->moras[id].small != w->moras[j].small)) {
            id++;
        }
        add_row(&y->mora_embed, id < y->n_moras ? id : 1, z + j * d);
        add_row(&y->mora_position, j, z + j * d);
    }
    if (!run_layers(y, y->decoder, c->accent_layers, z, u, w->x, n)) {
        return CHIBI_NO_MEMORY;
    }
    for (int j = 0; j < u; j++) {
        nn_normalize(&y->accent_norm, z + j * d, z + j * d);
    }
    const matrix_t *heads[] = { &y->fall, &y->boundary, &y->long_ };
    for (int h = 0; h < 3; h++) {
        nn_apply(&y->nn, heads[h], z, u, answers);
        for (int j = 0; j < u; j++) {
            w->marks[h * u + j] = argmax(answers + j * heads[h]->outputs, heads[h]->outputs);
        }
        if (y->debug) {
            copy(h == 0 ? y->debug->fall : h == 1 ? y->debug->boundary : y->debug->long_, answers, u * heads[h]->outputs);
        }
    }
    int count = text_symbols(w->moras, u, w->marks, w->marks + u, w->marks + 2 * u, text_final_mark(text, n), ids,
                             pitch, max);
    y->profile.accent += now(y) - start;
    return count < 0 ? CHIBI_BAD_INPUT : count;
}

/* The same with its buffers */
static int read_prepared(chibi_yomi_t *y, const uint32_t *text, int n, uint8_t *ids, uint8_t *pitch, int max)
{
    const config_yomi_t *c = y->c;
    if (n == 0) {
        return 0;
    }
    if (n > (int)c->max_chars) {
        return CHIBI_BAD_INPUT;
    }
    int widest = c->ff > c->accent_ff ? c->ff : c->accent_ff;
    widest = widest > 3 * (int)c->d ? widest : 3 * (int)c->d;
    int64_t start = now(y);
    work_t w = { 0 };
    int count = CHIBI_NO_MEMORY;
    if (nn_begin(&y->nn, y->port, c->d, c->heads, widest)) {
        count = read_sentence(y, &w, text, n, ids, pitch, max);
        y->profile.attention += y->nn.attention_us;
    }
    nn_end(&y->nn);
    void *all[] = { w.x, w.work, w.logits, w.kana, w.moras, w.marks };
    for (int i = 0; i < 6; i++) {
        y->port->free(all[i]);
    }
    y->profile.total += now(y) - start;
    return count == CHIBI_NO_MEMORY ? nn_failure(y->port) : count;
}

/* ---- Text to utterances ---- */

/* A stretch of the text in NFKC with English words in kana; its length, or -1 if it has more than `max` */
static int prepare(const chibi_yomi_t *y, const uint32_t *in, int n, uint32_t *out, int max)
{
    uint32_t *between = y->port->alloc(max * sizeof *between, false);
    int count = between ? text_nfkc(&y->text, in, n, between, max) : -1;
    if (count >= 0) {
        count = text_replace(&y->text, between, count, out, max);
    }
    y->port->free(between);
    return count;
}

int chibi_yomi_read(chibi_yomi_t *y, const char *sentence, uint8_t *ids, uint8_t *pitch, int max)
{
    int room = (int)strlen(sentence) + 1, limit = y->c->max_chars;
    uint32_t *in = y->port->alloc(room * sizeof *in, false);
    uint32_t *text = y->port->alloc(limit * sizeof *text, false);
    int count = CHIBI_NO_MEMORY;
    if (in && text) {
        int n = prepare(y, in, text_decode(sentence, in, room), text, limit);
        count = n < 0 ? CHIBI_BAD_INPUT : read_prepared(y, text, n, ids, pitch, max);
    }
    y->port->free(in);
    y->port->free(text);
    return count;
}

chibi_err_t chibi_yomi_start(chibi_yomi_t *y, const char *text)
{
    drop_text(y);
    memset(&y->profile, 0, sizeof y->profile);
    int room = (int)strlen(text) + 1;
    /* Symbols of a stretch: two and a boundary a mora, and at most k morae a character */
    y->capacity = 3 * (READ_MAX + MARGIN) * y->c->k + 3;
    y->source = y->port->alloc(room * sizeof *y->source, false);
    y->ids = y->port->alloc(y->capacity, false);
    y->pitch = y->port->alloc(y->capacity, false);
    if (!y->source || !y->ids || !y->pitch) {
        drop_text(y);
        return CHIBI_NO_MEMORY;
    }
    y->source_length = text_decode(text, y->source, room);
    return CHIBI_OK;
}

static bool is_comma(uint32_t c)
{
    return c == 0x3001 || c == 0xff0c || c == ',' || c == 0xff1b || c == ';' || c == 0xff1a || c == ':';
}

/* Reads the next sentence, or its next part if it is long. False at the end of the text; *err if it fails. */
static bool read_next(chibi_yomi_t *y, chibi_err_t *err)
{
    uint32_t text[READ_MAX + MARGIN];
    int at = y->at, start, end;
    if (!text_sentence(y->source, y->source_length, &at, &start, &end)) {
        y->at = y->source_length;
        return false;
    }
    int n = end - start > READ_MAX ? -1 : prepare(y, y->source + start, end - start, text, READ_MAX + MARGIN - 1);
    if (n < 0) {
        /* Up to the last comma that fits, or as much as does */
        int most = end - start < READ_MAX ? end - start : READ_MAX;
        do {
            int cut = most;
            while (cut > 0 && !is_comma(y->source[start + cut - 1])) {
                cut--;
            }
            at = start + (cut ? cut : most);
            n = prepare(y, y->source + start, at - start, text, READ_MAX + MARGIN - 1);
            most = (at - start) / 2;
        } while (n < 0 && most > 0);
        if (n < 0) {
            *err = CHIBI_NO_MEMORY;
            return false;
        }
    }
    y->at = at;
    if (at >= end || n == 0) {
        if (n && !text_final_mark(text, n)) {
            text[n++] = 0x3002;         /* a sentence without a mark ends like one with */
        }
    }
    int count = read_prepared(y, text, n, y->ids, y->pitch, y->capacity);
    if (count < 0) {
        *err = count;
        return false;
    }
    y->symbols = count;
    y->given = 1;                       /* after <bos> */
    return true;
}

/* The end of the utterance that starts at symbol `first`: the first pause after PIECE_MIN symbols, or a phrase's end if
 * there is none for long */
static int piece_end(const chibi_yomi_t *y, int first)
{
    int last = y->symbols - 1, phrase = 0;
    for (int i = first; i < last; i++) {
        phrase = y->ids[i] == S_SP ? i : phrase;
        if (y->ids[i] == S_PAUSE && i + 1 - first >= PIECE_MIN && last - (i + 1) >= PIECE_REST) {
            return i + 1;
        }
        if (i - first >= CHIBI_YOMI_MAX - 3) {
            return phrase > first ? phrase : i;
        }
    }
    return last;
}

/* Where the utterance after one that ends at `stop` starts */
static int piece_after(const chibi_yomi_t *y, int stop)
{
    return stop < y->symbols - 1 && y->ids[stop] == S_SP ? stop + 1 : stop;
}

int chibi_yomi_next(chibi_yomi_t *y, uint8_t ids[CHIBI_YOMI_MAX], uint8_t pitch[CHIBI_YOMI_MAX])
{
    chibi_err_t err = CHIBI_OK;
    while (y->given >= y->symbols - 1) {        /* all but <eos> */
        if (!y->source || !read_next(y, &err)) {
            return err;
        }
    }
    int first = y->given, stop = piece_end(y, first), n = 0;
    ids[n] = S_BOS;
    pitch[n++] = 0;
    memcpy(ids + n, y->ids + first, stop - first);
    memcpy(pitch + n, y->pitch + first, stop - first);
    n += stop - first;
    ids[n] = S_EOS;
    pitch[n++] = 0;
    y->given = piece_after(y, stop);
    return n;
}

/* About how many tenths of a symbol a character of unread text becomes, fitted to tests/sentences.txt and some sentences
 * with numbers, which are longer than they look. */
static int symbols_tenths(uint32_t c)
{
    bool kanji = (c >= 0x4e00 && c <= 0x9fff) || c == 0x3005, digit = (c >= '0' && c <= '9') || (c >= 0xff10 && c <= 0xff19);
    return digit ? 40 : kanji ? 33 : 18;
}

/* Appends the utterances of unread text to out[count]. Nearly every comma becomes a pause there. */
static int guess(const uint32_t *text, int length, int at, chibi_yomi_ahead_t *out, int count, int max)
{
    int start, end;
    while (count < max && text_sentence(text, length, &at, &start, &end)) {
        int characters = end - start < READ_MAX ? end - start : READ_MAX;
        for (int i = start; count < max && i < end; characters = 0) {
            int tenths = 0;
            for (bool cut = false; !cut && i < end; i++) {
                tenths += symbols_tenths(text[i]);
                cut = is_comma(text[i]) && tenths >= PIECE_MIN * 10 && (end - i - 1) * 9 / 4 >= PIECE_REST;
            }
            out[count++] = (chibi_yomi_ahead_t){ characters, tenths / 10 + 2 };
        }
    }
    return count;
}

int chibi_yomi_ahead(const chibi_yomi_t *y, chibi_yomi_ahead_t *out, int max)
{
    int count = 0;
    for (int first = y->given; count < max && first < y->symbols - 1;) {
        int stop = piece_end(y, first);
        out[count++] = (chibi_yomi_ahead_t){ 0, stop - first + 2 };
        first = piece_after(y, stop);
    }
    return y->source ? guess(y->source, y->source_length, y->at, out, count, max) : count;
}

#define WINDOW 1024             /* characters: enough for guesses, and more than are read together */

int chibi_yomi_guess(const chibi_yomi_t *y, const char *text, chibi_yomi_ahead_t *out, int max)
{
    uint32_t *codes = *text ? y->port->alloc(WINDOW * sizeof *codes, false) : NULL;
    size_t bytes;
    int count = codes ? guess(codes, text_decode_some(text, codes, WINDOW, &bytes), 0, out, 0, max) : 0;
    y->port->free(codes);
    return count;
}

size_t chibi_yomi_complete(const chibi_yomi_t *y, const char *text, bool settled)
{
    uint32_t *codes = *text ? y->port->alloc(WINDOW * sizeof *codes, false) : NULL;
    size_t bytes = 0;
    if (codes) {
        int n = text_decode_some(text, codes, WINDOW, &bytes);
        int end = text_complete(codes, n, settled);
        if (!end && n > READ_MAX) {     /* where read_next() cuts it */
            for (end = READ_MAX; end > 0 && !is_comma(codes[end - 1]); end--) {
            }
            end = end ? end : READ_MAX;
        }
        bytes = 0;
        if (end) {
            text_decode_some(text, codes, end, &bytes);
        }
    }
    y->port->free(codes);
    return bytes;
}
