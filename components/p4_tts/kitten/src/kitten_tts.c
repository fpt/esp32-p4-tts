#include "kitten_tts.h"

#include <string.h>

#include "kitten_internal.h"

enum { DECODED = 128 };             /* values of the decoder a half frame; also of each half of a style */

chibi_err_t kitten_tts_open(kitten_tts_t **out, const void *file, size_t size, const chibi_port_t *port)
{
    const file_head_t *head = file;
    *out = NULL;
    if (size < sizeof *head + sizeof(kitten_config_t) || memcmp(head->magic, "KTP1", 4) != 0 || head->version != 1) {
        return CHIBI_BAD_FILE;
    }
    kitten_tts_t *t = port->alloc(sizeof *t, false);
    if (!t) {
        return CHIBI_NO_MEMORY;
    }
    memset(t, 0, sizeof *t);
    t->file = file;
    t->head = head;
    memcpy(&t->config, head + 1, sizeof t->config);
    t->tensors = (const file_tensor_t *)(t->file + sizeof *head + sizeof t->config);
    t->port = *port;
    int rows = 0, columns = 0;
    const void *tables = kt_data(t, "bert.tables", &rows, &columns);
    chibi_err_t err = tables && columns == sizeof(bert_tables_t) && t->config.max_tokens == KITTEN_MAX_TOKENS
                          ? kt_vocoder_open(t) : CHIBI_BAD_FILE;
    if (err != CHIBI_OK) {
        kitten_tts_close(t);
        return err;
    }
    *out = t;
    return CHIBI_OK;
}

void kitten_tts_close(kitten_tts_t *t)
{
    if (t) {
        kt_vocoder_close(t);
        t->port.free(t);
    }
}

int kitten_tts_voices(const kitten_tts_t *t)
{
    return t->config.voices;
}

int kitten_tts_symbol(const kitten_tts_t *t, uint32_t codepoint)
{
    int rows, columns;
    const uint32_t (*symbols)[2] = kt_data(t, "symbols", &rows, &columns);
    for (int low = 0, high = rows; low < high;) {
        int middle = (low + high) / 2;
        if (symbols[middle][0] == codepoint) {
            return symbols[middle][1];
        }
        if (symbols[middle][0] < codepoint) {
            low = middle + 1;
        } else {
            high = middle;
        }
    }
    return -1;
}

const kitten_profile_t *kitten_tts_profile(const kitten_tts_t *t)
{
    return &t->profile;
}

int kitten_tts_begin(kitten_tts_t *t, const uint8_t *ids, int n, const kitten_options_t *options)
{
    if (n < 4 || n > KITTEN_MAX_TOKENS || options->voice < 0 || options->voice >= (int)t->config.voices ||
        !(options->speed >= .5f && options->speed <= 2.f)) {
        return CHIBI_BAD_INPUT;
    }
    for (int i = 0; i < n; i++) {
        if (ids[i] >= 178) {
            return CHIBI_BAD_INPUT;
        }
    }
    kt_vocoder_end(t);
    memset(&t->profile, 0, sizeof t->profile);
    /* The style belongs to the voice and the length. */
    const int16_t *styles = kt_data(t, "styles", NULL, NULL);
    float style[2 * DECODED];
    for (int i = 0; i < 2 * DECODED; i++) {
        style[i] = styles[(options->voice * KITTEN_MAX_TOKENS + n - 1) * 2 * DECODED + i] * t->config.style;
    }
    const float scale = ((const bert_tables_t *)kt_data(t, "bert.tables", NULL, NULL))->scale;
    int32_t durations[KITTEN_MAX_TOKENS];
    float *f0 = NULL, *energy = NULL, *decoded = NULL, *text = NULL;
    int frames = 0, result = CHIBI_NO_MEMORY;
    int64_t start = kt_now(t), now;
#define LAP(what) (now = kt_now(t), t->profile.what += now - start, start = now)
    int16_t *hidden = t->port.alloc(n * BERT_WIDTH * sizeof *hidden + 32, true);
    if (hidden) {
        result = kt_bert(t, ids, n, hidden);
        LAP(bert);
    }
    if (result == CHIBI_OK) {
        for (int i = 0; t->debug.hidden && i < n * BERT_WIDTH; i++) {
            t->debug.hidden[i] = hidden[i] * scale;
        }
        result = kt_prosody(t, hidden, scale, n, style + DECODED, options->speed, durations, &frames, &f0, &energy);
        LAP(prosody);
    }
    t->port.free(hidden);
    if (result == CHIBI_OK) {
        text = t->port.alloc(n * 192 * sizeof *text, false);
        result = text ? kt_text(t, ids, n, text) : CHIBI_NO_MEMORY;
        LAP(text);
    }
    if (result == CHIBI_OK) {
        result = kt_decode(t, text, durations, n, frames, f0, energy, style, &decoded);
        LAP(decoder);
    }
    if (result == CHIBI_OK) {
        const kitten_debug_t *debug = &t->debug;
        if (debug->durations) {
            memcpy(debug->durations, durations, n * sizeof *durations);
        }
        if (debug->f0) {
            memcpy(debug->f0, f0, 2 * frames * sizeof *f0);
        }
        if (debug->decoded) {
            memcpy(debug->decoded, decoded, 2 * frames * DECODED * sizeof *decoded);
        }
        /* The first and the last token are mostly silence: a frame of each is enough. */
        int first = 2 * (durations[0] - 1), halves = 2 * (frames - durations[n - 1] + 1) - first;
        result = kt_vocoder_begin(t, (debug->use_decoded ? debug->use_decoded : decoded) + first * DECODED,
                               (debug->use_f0 ? debug->use_f0 : f0) + first, halves, style, n, options);
        result = result == CHIBI_OK ? halves * (KITTEN_FRAME / 2) : result;
        LAP(vocoder);
    }
    t->port.free(text);
    t->port.free(f0);
    t->port.free(energy);
    t->port.free(decoded);
    return result;
}

int kitten_tts_step(kitten_tts_t *t, int16_t *pcm)
{
    int64_t start = kt_now(t);
    int n = kt_vocoder_step(t, pcm);
    t->profile.vocoder += kt_now(t) - start;
    if (n <= 0) {
        kt_vocoder_end(t);
    }
    return n;
}
