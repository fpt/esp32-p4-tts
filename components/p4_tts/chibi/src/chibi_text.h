/* The rules around the reader's network, on arrays of code points. After crates/yomi/src/{words,layer1}.rs and
 * js/frontend.js of chibi-runtime (Apache-2.0). */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Layout ja-l1-1: chibi-tts's symbols in id order */
enum {
    S_PAD, S_BOS, S_EOS, S_SP, S_UNK, S_PAUSE, S_QUESTION, S_EXCLAMATION,
    S_a, S_i, S_u, S_e, S_o, S_A, S_I, S_U, S_E, S_O,
    S_k, S_g, S_s, S_z, S_t, S_d, S_n, S_h, S_b, S_p, S_m, S_y, S_r, S_w, S_f, S_j, S_v,
    S_N, S_cl, S_sh, S_ch, S_ts, S_ky, S_gy, S_hy, S_by, S_py, S_my, S_ny, S_ry, S_fy, S_ty, S_dy, S_kw, S_gw,
    S_COUNT
};

/* Tables of the model file (tools/convert_chibi_yomi.py) */
typedef struct {
    const uint32_t *nfkc_codes;         /* sorted */
    const uint16_t *nfkc_at;            /* [nfkc + 1], into nfkc_text */
    const uint32_t *nfkc_text;
    const uint32_t (*compose)[3];       /* first, second, both; sorted */
    const uint32_t *words_at;           /* [words + 1], into words_text; sorted by the word */
    const uint8_t *words_text;          /* the word in lower case, 0, its kana - U+3000 */
    int nfkc, composed, words, longest_phrase;
} text_tables_t;

typedef struct {
    uint16_t kana, small;               /* small: 0, or the small kana that belongs to it */
} mora_t;

enum { BOUND_NONE, BOUND_PHRASE, BOUND_PAUSE };

/* As much as `max` code points hold; *bytes: how much of the text that was */
int text_decode_some(const char *utf8, uint32_t *out, int max, size_t *bytes);
/* These return the length, or -1 if it is more than `max`. */
int text_decode(const char *utf8, uint32_t *out, int max);
int text_nfkc(const text_tables_t *t, const uint32_t *in, int n, uint32_t *out, int max);
/* English words and units in kana */
int text_replace(const text_tables_t *t, const uint32_t *in, int n, uint32_t *out, int max);

/* The next sentence at or after *at: its start and end. False at the end of the text. */
bool text_sentence(const uint32_t *text, int n, int *at, int *start, int *end);

/* The end of the first sentence in a text that may go on, or 0 if it isn't complete yet. It is once something follows its
 * mark, or, with `settled`, at the mark. */
int text_complete(const uint32_t *text, int n, bool settled);

int text_moras(const uint16_t *kana, int n, mora_t *out);

/* The symbol for the mark after the text's last word: S_PAUSE, S_QUESTION, S_EXCLAMATION, or 0 for none */
int text_final_mark(const uint32_t *text, int n);

/* The symbols from <bos> to <eos>, devoiced, and their pitch: 0 for no phoneme, 1 low, 2 high, 3 high before a fall.
 * For each mora: whether the pitch falls after it, the boundary after it, whether it is long. Returns their number, 0 with
 * nothing to pronounce, or -1 if it is more than `max`. */
int text_symbols(const mora_t *moras, int n, const uint8_t *falls, const uint8_t *bounds, const uint8_t *longs,
                 int final, uint8_t *ids, uint8_t *pitch, int max);
