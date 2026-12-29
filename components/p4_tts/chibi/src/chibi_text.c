#include "chibi_text.h"

#include <string.h>

/* ---- Characters ---- */

int text_decode_some(const char *utf8, uint32_t *out, int max, size_t *bytes)
{
    const uint8_t *p = (const uint8_t *)utf8;
    int n = 0;
    while (*p && n < max) {
        int more = *p < 0x80 ? 0 : *p >= 0xf0 && *p < 0xf8 ? 3 : *p >= 0xe0 ? 2 : *p >= 0xc0 ? 1 : -1;
        uint32_t c = more <= 0 ? *p : *p & (0x3f >> more);
        p++;
        if (more < 0) {
            continue;                   /* not UTF-8: left out */
        }
        for (; more && (*p & 0xc0) == 0x80; more--) {
            c = c << 6 | (*p++ & 0x3f);
        }
        if (!more) {
            out[n++] = c;
        }
    }
    *bytes = (const char *)p - utf8;
    return n;
}

int text_decode(const char *utf8, uint32_t *out, int max)
{
    size_t bytes;
    int n = text_decode_some(utf8, out, max, &bytes);
    return utf8[bytes] ? -1 : n;
}

static bool is_space(uint32_t c)
{
    return c == ' ' || (c >= '\t' && c <= '\r') || c == 0x85 || c == 0xa0 || c == 0x3000 || c == 0xfeff ||
           (c >= 0x2000 && c <= 0x200a) || c == 0x2028 || c == 0x2029 || c == 0x202f || c == 0x205f || c == 0x1680;
}

static bool is_digit(uint32_t c)
{
    return c >= '0' && c <= '9';
}

static bool is_ascii_letter(uint32_t c)
{
    return (c | 0x20) >= 'a' && (c | 0x20) <= 'z';
}

/* A Latin letter other than an ASCII one, or a combining mark */
static bool is_other_latin(uint32_t c)
{
    return (c >= 0xc0 && c <= 0x24f && c != 0xd7 && c != 0xf7) || (c >= 0x1e00 && c <= 0x1eff) ||
           (c >= 0x300 && c <= 0x36f);
}

/* Unicode's letters and numbers, by blocks: exact for what Japanese text has, close for the rest */
static bool is_word(uint32_t c)
{
    if (c < 0x80) {
        return is_digit(c) || is_ascii_letter(c);
    }
    if (c < 0x2000) {
        return (c >= 0xc0 && c != 0xd7 && c != 0xf7 && c != 0x1680 && !(c >= 0x2c2 && c <= 0x2df) &&
                !(c >= 0x300 && c <= 0x36f)) ||
               c == 0xaa || c == 0xb2 || c == 0xb3 || c == 0xb5 || c == 0xb9 || c == 0xba || (c >= 0xbc && c <= 0xbe);
    }
    if (c < 0x3000) {
        return (c >= 0x2070 && c <= 0x209c && !(c >= 0x207a && c <= 0x207e) && !(c >= 0x208a && c <= 0x208e)) ||
               (c >= 0x2150 && c <= 0x2189) || (c >= 0x2460 && c <= 0x249b) || (c >= 0x24ea && c <= 0x24ff) ||
               (c >= 0x2776 && c <= 0x2793) || (c >= 0x2c00 && c <= 0x2dff);
    }
    if (c < 0x3100) {
        return (c >= 0x3005 && c <= 0x3007) || (c >= 0x3021 && c <= 0x3029) || (c >= 0x3031 && c <= 0x3035) ||
               (c >= 0x3038 && c <= 0x303c) || (c >= 0x3041 && c <= 0x3096) || (c >= 0x309d && c <= 0x309f) ||
               (c >= 0x30a1 && c <= 0x30fa) || c >= 0x30fc;
    }
    if (c >= 0xff00 && c < 0xfff0) {
        return (c >= 0xff10 && c <= 0xff19) || (c >= 0xff21 && c <= 0xff3a) || (c >= 0xff41 && c <= 0xff5a) ||
               (c >= 0xff66 && c <= 0xffdc);
    }
    return (c >= 0x3105 && c <= 0x318e) || (c >= 0x31a0 && c <= 0x31bf) || (c >= 0x31f0 && c <= 0x31ff) ||
           (c >= 0x3400 && c <= 0x4dbf) || (c >= 0x4e00 && c <= 0xd7ff) || (c >= 0xf900 && c <= 0xfb06) ||
           (c >= 0x20000 && c <= 0x3ffff);
}

/* The index of `c` in a sorted list, or -1 */
static int search(const uint32_t *list, int n, uint32_t c)
{
    int low = 0, high = n;
    while (low < high) {
        int mid = (low + high) / 2;
        if (list[mid] < c) {
            low = mid + 1;
        } else {
            high = mid;
        }
    }
    return low < n && list[low] == c ? low : -1;
}

static uint32_t composed(const text_tables_t *t, uint32_t first, uint32_t second)
{
    int low = 0, high = t->composed;
    while (low < high) {
        int mid = (low + high) / 2;
        const uint32_t *m = t->compose[mid];
        if (m[0] < first || (m[0] == first && m[1] < second)) {
            low = mid + 1;
        } else {
            high = mid;
        }
    }
    const uint32_t *m = t->compose[low < t->composed ? low : 0];
    return m[0] == first && m[1] == second ? m[2] : 0;
}

/* Each character's own NFKC, then a letter and the mark right after it as one (half-width ｶﾞ becomes ガ). Doesn't reorder
 * several marks on a letter. */
int text_nfkc(const text_tables_t *t, const uint32_t *in, int n, uint32_t *out, int max)
{
    int m = 0;
    for (int i = 0; i < n; i++) {
        int k = in[i] < 0xa0 ? -1 : search(t->nfkc_codes, t->nfkc, in[i]);
        const uint32_t *from = k < 0 ? &in[i] : t->nfkc_text + t->nfkc_at[k];
        int count = k < 0 ? 1 : t->nfkc_at[k + 1] - t->nfkc_at[k];
        for (int j = 0; j < count; j++) {
            uint32_t both = m && from[j] >= 0x300 ? composed(t, out[m - 1], from[j]) : 0;
            if (both) {
                out[m - 1] = both;
            } else if (m == max) {
                return -1;
            } else {
                out[m++] = from[j];
            }
        }
    }
    return m;
}

/* ---- English words and units ---- */

/* Units read in place of the letters right after a number: those the model misreads (chibi-yomi's text.UNITS) */
static const char *const UNITS[][2] = {
    { "ft", "フィート" }, { "yd", "ヤード" }, { "oz", "オンス" }, { "lb", "ポンド" }, { "lbs", "ポンド" },
    { "kL", "キロリットル" }, { "ms", "ミリ秒" }, { "sec", "秒" }, { "min", "分" }, { "mph", "マイル毎時" },
    { "kV", "キロボルト" }, { "mA", "ミリアンペア" }, { "Wh", "ワットアワー" }, { "mAh", "ミリアンペアアワー" },
    { "mH", "ミリヘンリー" }, { "kPa", "キロパスカル" }, { "MPa", "メガパスカル" }, { "GPa", "ギガパスカル" },
    { "atm", "気圧" }, { "bar", "バール" }, { "kB", "キロバイト" }, { "bps", "ビーピーエス" },
    { "kbps", "キロビーピーエス" }, { "Mbps", "メガビーピーエス" }, { "Gbps", "ギガビーピーエス" },
    { "kJ", "キロジュール" }, { "MJ", "メガジュール" }, { "cal", "カロリー" }, { "eV", "エレクトロンボルト" },
    { "keV", "キロエレクトロンボルト" }, { "MeV", "メガエレクトロンボルト" }, { "GeV", "ギガエレクトロンボルト" },
    { "TeV", "テラエレクトロンボルト" }, { "Da", "ダルトン" }, { "kDa", "キロダルトン" }, { "lx", "ルクス" },
    { "lm", "ルーメン" }, { "px", "ピクセル" }, { "pt", "ポイント" }, { "Gy", "グレイ" }, { "mGy", "ミリグレイ" },
    { "Sv", "シーベルト" }, { "mSv", "ミリシーベルト" }, { "Bq", "ベクレル" }, { "kBq", "キロベクレル" },
    { "kN", "キロニュートン" },
};

#define KEY_MAX 64

/* The kana of an English word or phrase, or NULL */
static const uint8_t *look_up(const text_tables_t *t, const char *key, int *count)
{
    int low = 0, high = t->words;
    while (low < high) {
        int mid = (low + high) / 2;
        const char *word = (const char *)t->words_text + t->words_at[mid];
        int order = strcmp(word, key);
        if (order == 0) {
            int skip = (int)strlen(word) + 1;
            *count = (int)(t->words_at[mid + 1] - t->words_at[mid]) - skip;
            return (const uint8_t *)word + skip;
        }
        if (order < 0) {
            low = mid + 1;
        } else {
            high = mid;
        }
    }
    return NULL;
}

/* The end of the run of Latin letters at `at`; *ascii: it has no others. */
static int run_end(const uint32_t *in, int n, int at, bool *ascii)
{
    *ascii = true;
    for (; at < n && (is_ascii_letter(in[at]) || is_other_latin(in[at])); at++) {
        *ascii = *ascii && is_ascii_letter(in[at]);
    }
    return at;
}

/* The longest phrase or word of the dictionary that starts with the run at `at`: whole runs, joined by spaces alone */
static const uint8_t *english_at(const text_tables_t *t, const uint32_t *in, int n, int at, int *end, int *count)
{
    char key[KEY_MAX];
    int length = 0;
    const uint8_t *best = NULL;
    for (int words = 1; words <= t->longest_phrase; words++) {
        bool ascii;
        int stop = run_end(in, n, at, &ascii);
        if (!ascii || stop == at || length + (stop - at) + 2 > KEY_MAX) {
            break;
        }
        for (; at < stop; at++) {
            key[length++] = (char)(in[at] | 0x20);
        }
        key[length] = 0;
        int found;
        const uint8_t *kana = look_up(t, key, &found);
        if (kana) {
            best = kana;
            *count = found;
            *end = stop;
        }
        while (at < n && in[at] == ' ') {
            at++;
        }
        if (at == stop) {
            break;
        }
        key[length++] = ' ';
    }
    return best;
}

int text_replace(const text_tables_t *t, const uint32_t *in, int n, uint32_t *out, int max)
{
    int m = 0;
    for (int at = 0; at < n;) {
        bool ascii;
        int end = run_end(in, n, at, &ascii);
        if (end == at || !ascii) {
            for (end = end == at ? at + 1 : end; at < end; at++) {
                if (m == max) {
                    return -1;
                }
                out[m++] = in[at];
            }
            continue;
        }
        const char *unit = NULL;
        bool spaced = at >= 2 && in[at - 1] == ' ' && is_digit(in[at - 2]);
        if ((spaced || (at >= 1 && is_digit(in[at - 1]))) && !(end < n && is_digit(in[end]))) {
            for (size_t u = 0; u < sizeof UNITS / sizeof UNITS[0] && !unit; u++) {
                const char *name = UNITS[u][0];
                int i = 0;
                while (at + i < end && name[i] && in[at + i] == (uint32_t)name[i]) {
                    i++;
                }
                unit = at + i == end && !name[i] ? UNITS[u][1] : NULL;
            }
        }
        if (unit) {
            m -= spaced;
            int count = text_decode(unit, out + m, max - m);
            if (count < 0) {
                return -1;
            }
            m += count;
            at = end;
            continue;
        }
        int count = 0;
        const uint8_t *kana = english_at(t, in, n, at, &end, &count);
        if (m + (kana ? count : end - at) > max) {
            return -1;
        }
        for (int i = 0; i < count; i++) {
            out[m++] = 0x3000 + kana[i];
        }
        for (; !kana && at < end; at++) {
            out[m++] = in[at];
        }
        at = end;
    }
    return m;
}

/* ---- Sentences ---- */

static bool any_of(uint32_t c, const uint16_t *list)
{
    for (; *list; list++) {
        if (*list == c) {
            return true;
        }
    }
    return false;
}

static const uint16_t ENDS[] = u"。．！？!?…";
static const uint16_t OPENING[] = u"「『（(【〈《“‘";
static const uint16_t CLOSING[] = u"」』）)】〉》\"'”’";

static bool is_newline(uint32_t c)
{
    return c == '\n' || c == '\r';
}

static bool any_digit(uint32_t c)
{
    return is_digit(c) || (c >= 0xff10 && c <= 0xff19);
}

/* The end of the part that starts at `at`: after 。 and the like outside brackets, with the closing brackets and marks
 * right after it, or before a line break. *marked: whether there was a mark */
static int part_end(const uint32_t *text, int n, int at, bool *marked)
{
    int depth = 0;
    *marked = false;
    for (; at < n && !is_newline(text[at]); at++) {
        uint32_t c = text[at];
        if (any_of(c, OPENING)) {
            depth++;
        } else if (any_of(c, CLOSING)) {
            depth -= depth > 0;
        } else if (any_of(c, ENDS) && !depth &&
                   !(c == 0xff0e && at && at + 1 < n && any_digit(text[at - 1]) && any_digit(text[at + 1]))) {
            at++;
            *marked = true;
            while (at < n && (any_of(text[at], CLOSING) || any_of(text[at], ENDS))) {
                at++;
            }
            return at;
        }
    }
    return at;
}

static bool has_words(const uint32_t *text, int at, int end)
{
    while (at < end && !is_word(text[at])) {
        at++;
    }
    return at < end;
}

int text_complete(const uint32_t *text, int n, bool settled)
{
    for (int at = 0; at < n;) {
        bool marked;
        int stop = part_end(text, n, at, &marked);
        bool words = has_words(text, at, stop);
        if (stop == n) {
            return words && marked && settled ? n : 0;
        }
        if (words) {
            return stop;
        }
        at = stop > at ? stop : at + 1;         /* a line break */
    }
    return 0;
}

bool text_sentence(const uint32_t *text, int n, int *at, int *start, int *end)
{
    bool found = false;
    while (*at < n) {
        bool marked;
        int stop = part_end(text, n, *at, &marked);
        bool words = has_words(text, *at, stop);
        if (words && found) {
            break;
        }
        if (words) {
            *start = *at;
            found = true;
        }
        /* A part with no words belongs to the sentence before it. */
        if (found && stop > *at) {
            *end = stop;
        }
        while (stop < n && is_newline(text[stop])) {
            stop++;
        }
        *at = stop;
    }
    while (found && *start < *end && is_space(text[*start])) {
        ++*start;
    }
    while (found && *end > *start && is_space(text[*end - 1])) {
        --*end;
    }
    return found;
}

int text_final_mark(const uint32_t *text, int n)
{
    bool question = false, exclamation = false, other = false;
    while (n && is_space(text[n - 1])) {
        n--;
    }
    for (; n && !is_word(text[n - 1]) && text[n - 1] != '_'; n--) {
        question = question || text[n - 1] == '?';
        exclamation = exclamation || text[n - 1] == '!';
        other = other || !is_space(text[n - 1]);
    }
    return question ? S_QUESTION : exclamation ? S_EXCLAMATION : other ? S_PAUSE : 0;
}

/* ---- Kana ---- */

/* The consonant and vowel of ァ (U+30A1) to ヺ; the consonant is 0 for a vowel, and ン and ッ are alone in the second. */
static const uint8_t KANA[][2] = {
    { 0, S_a }, { 0, S_a }, { 0, S_i }, { 0, S_i }, { 0, S_u }, { 0, S_u }, { 0, S_e }, { 0, S_e }, { 0, S_o }, { 0, S_o },
    { S_k, S_a }, { S_g, S_a }, { S_k, S_i }, { S_g, S_i }, { S_k, S_u }, { S_g, S_u }, { S_k, S_e }, { S_g, S_e },
    { S_k, S_o }, { S_g, S_o },
    { S_s, S_a }, { S_z, S_a }, { S_sh, S_i }, { S_j, S_i }, { S_s, S_u }, { S_z, S_u }, { S_s, S_e }, { S_z, S_e },
    { S_s, S_o }, { S_z, S_o },
    { S_t, S_a }, { S_d, S_a }, { S_ch, S_i }, { S_j, S_i }, { 0, S_cl }, { S_ts, S_u }, { S_z, S_u }, { S_t, S_e },
    { S_d, S_e }, { S_t, S_o }, { S_d, S_o },
    { S_n, S_a }, { S_n, S_i }, { S_n, S_u }, { S_n, S_e }, { S_n, S_o },
    { S_h, S_a }, { S_b, S_a }, { S_p, S_a }, { S_h, S_i }, { S_b, S_i }, { S_p, S_i }, { S_f, S_u }, { S_b, S_u },
    { S_p, S_u }, { S_h, S_e }, { S_b, S_e }, { S_p, S_e }, { S_h, S_o }, { S_b, S_o }, { S_p, S_o },
    { S_m, S_a }, { S_m, S_i }, { S_m, S_u }, { S_m, S_e }, { S_m, S_o },
    { S_y, S_a }, { S_y, S_a }, { S_y, S_u }, { S_y, S_u }, { S_y, S_o }, { S_y, S_o },
    { S_r, S_a }, { S_r, S_i }, { S_r, S_u }, { S_r, S_e }, { S_r, S_o },
    { S_w, S_a }, { S_w, S_a }, { 0, S_i }, { 0, S_e }, { 0, S_o }, { 0, S_N }, { S_v, S_u },
    { S_k, S_a }, { S_k, S_e },                                         /* ヵ and ヶ, which the reference refuses */
    { S_v, S_a }, { S_v, S_i }, { S_v, S_e }, { S_v, S_o },
};
#define KANA_FIRST 0x30a1
#define KANA_COUNT (sizeof KANA / sizeof KANA[0])
_Static_assert(KANA_COUNT == 0x30fa - KANA_FIRST + 1, "a row for each kana");

static const uint16_t SMALL[] = u"ァィゥェォャュョヮ";

/* Kana whose consonant changes before a small kana, with the small ones it takes */
static const struct { uint16_t kana; uint8_t consonant; const uint16_t *small; } PAIRS[] = {
    { u'キ', S_ky, u"ャュョェ" }, { u'ギ', S_gy, u"ャュョェ" }, { u'シ', S_sh, u"ャュョェ" }, { u'ジ', S_j, u"ャュョェ" },
    { u'チ', S_ch, u"ャュョェ" }, { u'ニ', S_ny, u"ャュョェ" }, { u'ヒ', S_hy, u"ャュョェ" }, { u'ビ', S_by, u"ャュョェ" },
    { u'ピ', S_py, u"ャュョェ" }, { u'ミ', S_my, u"ャュョェ" }, { u'リ', S_ry, u"ャュョェ" }, { u'ヂ', S_j, u"ャュョェ" },
    { u'フ', S_f, u"ァィェォ" }, { u'フ', S_fy, u"ャュョ" }, { u'テ', S_t, u"ィ" }, { u'テ', S_ty, u"ャュョ" },
    { u'デ', S_d, u"ィ" }, { u'デ', S_dy, u"ャュョ" }, { u'ト', S_t, u"ゥ" }, { u'ド', S_d, u"ゥ" }, { u'ウ', S_w, u"ィェォ" },
    { u'ヴ', S_v, u"ァィェォ" }, { u'ツ', S_ts, u"ァィェォ" }, { u'ス', S_s, u"ィ" }, { u'ズ', S_z, u"ィ" }, { u'イ', S_y, u"ェ" },
    { u'ク', S_kw, u"ァィェォヮ" }, { u'グ', S_gw, u"ァィェォヮ" },
};

/* The consonant of a kana with a small one after it, or 0 if they are not one mora */
static int pair_consonant(uint16_t kana, uint16_t small)
{
    for (size_t i = 0; i < sizeof PAIRS / sizeof PAIRS[0]; i++) {
        if (PAIRS[i].kana == kana && any_of(small, PAIRS[i].small)) {
            return PAIRS[i].consonant;
        }
    }
    return 0;
}

int text_moras(const uint16_t *kana, int n, mora_t *out)
{
    int m = 0;
    for (int i = 0; i < n; i++) {
        uint16_t next = i + 1 < n && any_of(kana[i + 1], SMALL) ? kana[i + 1] : 0;
        bool pair = next && pair_consonant(kana[i], next);
        out[m++] = (mora_t){ kana[i], pair ? next : 0 };
        i += pair;
    }
    return m;
}

static bool is_vowel(int s)
{
    return s >= S_a && s <= S_o;
}

/* ---- Symbols ---- */

static bool is_voiceless(int s)
{
    switch (s) {
    case S_k: case S_s: case S_t: case S_h: case S_p: case S_f: case S_sh: case S_ch: case S_ts: case S_ky: case S_hy:
    case S_py: case S_fy: case S_ty: case S_kw:
        return true;
    }
    return false;
}

static bool is_fricative(int s)
{
    return s == S_s || s == S_sh || s == S_h || s == S_f || s == S_hy || s == S_fy;
}

/* A mora of the symbols: where it ends and what is after it */
typedef struct {
    int end;                    /* the index of its last symbol, or -1 past the last mora */
    int onset;                  /* its consonant, or 0 */
    int after;                  /* a mark or S_SP or S_EOS after it, or 0 */
} spoken_t;

static spoken_t spoken_from(const uint8_t *ids, int n, int at)
{
    spoken_t m = { .end = -1 };
    for (; at < n; at++) {
        int s = ids[at];
        if (is_vowel(s) || (s >= S_A && s <= S_O) || s == S_N || s == S_cl) {
            m.end = at;
            break;
        }
        m.onset = s >= S_k ? s : 0;
    }
    for (at++; m.end >= 0 && at < n && ids[at] < S_a; at++) {
        m.after = m.after == 0 || m.after == S_SP ? ids[at] : m.after;
    }
    return m;
}

static bool can_devoice(const uint8_t *ids, const uint8_t *pitch, const spoken_t *m, const spoken_t *next)
{
    if ((m->after && m->after != S_SP) || next->end < 0) {
        return m->onset == S_s && ids[m->end] == S_u;
    }
    return pitch[m->end] != 3 && ids[next->end] != S_cl && is_voiceless(next->onset);
}

/* Rule devoice-v2 of chibi_tts.text: `i` and `u` between voiceless consonants, and `su` at the end */
static void devoice(uint8_t *ids, const uint8_t *pitch, int n)
{
    bool before = false;        /* the mora before was devoiced */
    spoken_t m = spoken_from(ids, n, 0);
    while (m.end >= 0) {
        spoken_t next = spoken_from(ids, n, m.end + 1);
        bool candidate = (ids[m.end] == S_i || ids[m.end] == S_u) && is_voiceless(m.onset);
        if (!candidate || before || !can_devoice(ids, pitch, &m, &next)) {
            before = false;
            m = next;
            continue;
        }
        if (next.end >= 0 && (!m.after || m.after == S_SP) && is_fricative(next.onset) &&
            (ids[next.end] == S_i || ids[next.end] == S_u)) {
            /* Of two in a row before a fricative the second one is devoiced. */
            spoken_t third = spoken_from(ids, n, next.end + 1);
            if (can_devoice(ids, pitch, &next, &third)) {
                ids[next.end] += S_A - S_a;
                before = true;
                m = third;
                continue;
            }
        }
        ids[m.end] += S_A - S_a;
        before = true;
        m = next;
    }
}

int text_symbols(const mora_t *moras, int n, const uint8_t *falls, const uint8_t *bounds, const uint8_t *longs,
                 int final, uint8_t *ids, uint8_t *pitch, int max)
{
    int m = 0, before = 0;      /* before: the last symbol of the mora before if it is a vowel */
    int vowel = 0;              /* the last vowel, for ー */
    if (max < 4) {
        return -1;
    }
    ids[m] = S_BOS;
    pitch[m++] = 0;
    for (int first = 0; first < n;) {
        /* A phrase: the first mora is low and the rest high up to the fall, or only the first high. */
        int last = first, fall = -1;
        while (last < n - 1 && bounds[last] == BOUND_NONE) {
            last++;
        }
        for (int j = first; j <= last && fall < 0; j++) {
            fall = falls[j] ? j : -1;
        }
        fall = fall == last ? -1 : fall;
        bool any = false;
        for (int j = first; j <= last; j++) {
            int two[2] = { 0, 0 };
            unsigned row = moras[j].kana - KANA_FIRST;
            if (moras[j].kana == 0x30fc) {
                two[1] = j > first && ids[m - 1] == S_N ? S_N : vowel;
            } else if (row < KANA_COUNT) {
                two[0] = KANA[row][0];
                two[1] = KANA[row][1];
                if (moras[j].small) {
                    two[0] = pair_consonant(moras[j].kana, moras[j].small);
                    two[1] = KANA[moras[j].small - KANA_FIRST][1];
                }
            }
            if (!two[1]) {
                before = 0;
                continue;               /* a ー with no vowel before it */
            }
            vowel = is_vowel(two[1]) ? two[1] : vowel;
            if (longs[j] && !two[0] && ((before == S_o && two[1] == S_u) || (before == S_e && two[1] == S_i))) {
                two[1] = before;
            }
            before = is_vowel(two[1]) ? two[1] : 0;
            bool high = fall == first ? j == first : j > first && (fall < 0 || j <= fall);
            int value = !high ? 1 : j == fall ? 3 : 2;
            value = j == last && falls[j] ? 3 : value;
            for (int k = 0; k < 2; k++) {
                if (two[k]) {
                    if (m + 3 > max) {
                        return -1;
                    }
                    ids[m] = two[k];
                    pitch[m++] = value;
                }
            }
            any = true;
        }
        first = last + 1;
        if (any && first < n) {
            ids[m] = bounds[last] == BOUND_PAUSE ? S_PAUSE : S_SP;
            pitch[m++] = 0;
        }
    }
    if (m == 1) {
        return 0;
    }
    if (m + 2 > max) {
        return -1;
    }
    if (final) {
        ids[m] = final;
        pitch[m++] = 0;
    }
    ids[m] = S_EOS;
    pitch[m++] = 0;
    devoice(ids, pitch, m);
    return m;
}
