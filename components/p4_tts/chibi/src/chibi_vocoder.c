#include "chibi_vocoder.h"

#include <math.h>
#include <string.h>

#include "chibi_math.h"

#define PI 3.14159265358979323846
#define TWO_PI 6.28318531f
#define SMOOTH_MAX 5            /* rows of phase noise a frame is smoothed over */

typedef struct {
    int size;
    bool odd;                   /* an odd number of radix-2 stages */
    float *cos, *sin;           /* size / 2 twiddles, read with a stride by the shorter stages */
    float *window;              /* periodic Hann */
    uint16_t *reversed;
} fft_t;

/* A filter's running overlap-add: what the frames so far add to the samples from the next output on, [size + 2 hop] */
typedef struct {
    const fft_t *fft;
    int hop;
    int next;                   /* the next frame, centred on sample next * hop */
    float *re, *im, *cr, *ci;   /* [size] */
    float *sum, *weight;
} filter_t;

struct vocoder {
    const config_t *c;
    const chibi_port_t *port;
    fft_t synth_fft, noise_fft;
    filter_t voiced, unvoiced;
    float *pulses, *hiss;       /* rings of the last samples of each source, [RING] */
    float *rows, *field;        /* phase noise: [SMOOTH_MAX, bins] and two frames' [2, bins] */
    float *ramp;                /* [bins] */
    float smooth[SMOOTH_MAX];
    vocoder_input_t in;
    int frame;                  /* the next one put out */
    uint32_t phase;             /* the pulse train's, in 2^-32 cycles */
    int rows_made;
};

/* The filters read frames t to t + 2 of the sources for frame t of the output, while frame t + AHEAD is made. */
#define AHEAD 3
#define RING 2048

static bool fft_init(fft_t *f, int size, const chibi_port_t *port)
{
    f->size = size;
    f->cos = port->alloc(size / 2 * sizeof(float), true);
    f->sin = port->alloc(size / 2 * sizeof(float), true);
    f->window = port->alloc(size * sizeof(float), true);
    f->reversed = port->alloc(size * sizeof(uint16_t), true);
    if (!f->cos || !f->sin || !f->window || !f->reversed) {
        return false;
    }
    int bits = 0;
    while (1 << bits < size) {
        bits++;
    }
    f->odd = bits % 2;
    for (int k = 0; k < size / 2; k++) {
        f->cos[k] = (float)cos(-2 * PI * k / size);
        f->sin[k] = (float)sin(-2 * PI * k / size);
    }
    for (int i = 0; i < size; i++) {
        int r = 0;
        for (int b = 0; b < bits; b++) {
            r |= (i >> b & 1) << (bits - 1 - b);
        }
        f->reversed[i] = r;
        f->window[i] = (float)(0.5 - 0.5 * cos(2 * PI * i / size));
    }
    return true;
}

static void fft_free(fft_t *f, const chibi_port_t *port)
{
    port->free(f->cos);
    port->free(f->sin);
    port->free(f->window);
    port->free(f->reversed);
}

/* In-place forward transform: two radix-2 stages at a time, after a single one if their number is odd */
static void fft_run(const fft_t *f, float *restrict re, float *restrict im)
{
    int n = f->size, half = 1;
    for (int i = 0; i < n; i++) {
        int j = f->reversed[i];
        if (i < j) {
            float t = re[i];
            re[i] = re[j];
            re[j] = t;
            t = im[i];
            im[i] = im[j];
            im[j] = t;
        }
    }
    if (f->odd) {
        for (int a = 0; a < n; a += 2) {
            float x = re[a + 1], y = im[a + 1];
            re[a + 1] = re[a] - x;
            im[a + 1] = im[a] - y;
            re[a] += x;
            im[a] += y;
        }
        half = 2;
    }
    for (; half < n; half *= 4) {
        int stride = n / (4 * half);
        for (int k = 0; k < half; k++) {
            /* The first stage's twiddle is the square of the second's. */
            float c1 = f->cos[2 * k * stride], s1 = f->sin[2 * k * stride];
            float c2 = f->cos[k * stride], s2 = f->sin[k * stride];
            for (int a = k; a < n; a += 4 * half) {
                int b = a + half, c = b + half, d = c + half;
                float bx = re[b], by = im[b], dx = re[d], dy = im[d];
                if (k) {
                    float x = bx * c1 - by * s1;
                    by = bx * s1 + by * c1;
                    bx = x;
                    x = dx * c1 - dy * s1;
                    dy = dx * s1 + dy * c1;
                    dx = x;
                }
                float px = re[a] + bx, py = im[a] + by, qx = re[a] - bx, qy = im[a] - by;
                float rx = re[c] + dx, ry = im[c] + dy, tx = re[c] - dx, ty = im[c] - dy;
                if (k) {
                    float x = rx * c2 - ry * s2;
                    ry = rx * s2 + ry * c2;
                    rx = x;
                    x = tx * c2 - ty * s2;
                    ty = tx * s2 + ty * c2;
                    tx = x;
                }
                re[a] = px + rx;
                im[a] = py + ry;
                re[c] = px - rx;
                im[c] = py - ry;
                /* times -i */
                re[b] = qx + ty;
                im[b] = qy - tx;
                re[d] = qx - ty;
                im[d] = qy + tx;
            }
        }
    }
}

/* Standard normal noise by its index: values 2k and 2k + 1 come from uniform values 2k and 2k + 1 (Box and Muller). */
static float uniform(uint32_t seed, uint32_t k)
{
    uint32_t state = seed + 0x9E3779B9u + 0x6D2B79F5u * (k + 1);
    uint32_t z = (state ^ (state >> 15)) * (state | 1);
    z ^= z + (z ^ (z >> 7)) * (z | 61);
    return ((z ^ (z >> 14)) >> 8) * (1.f / 16777216.f);
}

static void gaussian(uint32_t seed, uint32_t first, int count, float *out)
{
    for (uint32_t k = first & ~1u; k < first + count; k += 2) {
        float radius = sqrtf(-2.f * fast_log(1.f - uniform(seed, k))), sin, cos;
        fast_sincos(TWO_PI * uniform(seed, k + 1), &sin, &cos);
        if (k >= first) {
            out[k - first] = radius * cos;
        }
        if (k + 1 < first + count) {
            out[k + 1 - first] = radius * sin;
        }
    }
}

/* A frame of a band-limited pulse train of unit power. The frequency is interpolated between frames in the log domain.
 * The phase is an integer, as a float sum drifts audibly (signal.rs). */
static void pulse_frame(vocoder_t *v, int t, float *out)
{
    const config_t *c = v->c;
    int hop = c->hop, last = v->in.frames - 1;
    float from = logf(fmaxf(v->in.f0[t], 1.f)), to = logf(fmaxf(v->in.f0[t < last ? t + 1 : last], 1.f));
    float top = c->harmonic_limit * c->sample_rate, step = 4294967296.f / c->sample_rate;
    uint32_t phase = v->phase;
    for (int j = 0; j < hop; j++) {
        float ramp = (float)j / hop;
        float f = fast_exp(from * (1.f - ramp) + to * ramp);
        phase += (uint32_t)(f * step);
        float half = phase * (TWO_PI / 2 / 4294967296.f);
        float harmonics = fmaxf(top / f, 1.f);
        float whole = (float)(int32_t)harmonics;
        float s, c, a, b;
        fast_sincos(half, &s, &c);
        fast_sincos((2.f * whole + 1.f) * half, &a, &b);
        float core = s >= 5e-7f ? a / (2.f * s) - 0.5f : whole;
        /* b * c - a * s: the cosine of (whole + 1) times the angle */
        out[j] = (core + (harmonics - whole) * (b * c - a * s)) * sqrtf(2.f / harmonics);
    }
    v->phase = phase;
}

/* The sources of frame t, silence past the utterance */
static void make_pulses(vocoder_t *v, int t)
{
    float *out = v->pulses + t * v->c->hop % RING;
    if (t >= v->in.frames) {
        memset(out, 0, v->c->hop * sizeof *out);
    } else {
        pulse_frame(v, t, out);
    }
}

static void make_hiss(vocoder_t *v, int t)
{
    int hop = v->c->hop;
    float *out = v->hiss + t * hop % RING;
    if (t >= v->in.frames) {
        memset(out, 0, hop * sizeof *out);
    } else if (v->in.white) {
        memcpy(out, v->in.white + t * hop, hop * sizeof *out);
    } else {
        gaussian(v->in.seed, t * hop, hop, out);
    }
}

/* The phase noise of harmonic frames f and f + 1, smoothed over time and growing with the frequency */
static void make_field(vocoder_t *v, int f)
{
    int bins = v->c->synth_fft / 2 + 1, width = 2 * v->c->phase_smooth + 1;
    for (int j = 0; j < 2; j++) {
        for (; v->rows_made < f + j + width; v->rows_made++) {
            float *row = v->rows + v->rows_made % width * bins;
            if (v->in.phase_white) {
                memcpy(row, v->in.phase_white + v->rows_made * bins, bins * sizeof *row);
            } else {
                gaussian(v->in.seed + 104729, v->rows_made * bins, bins, row);
            }
        }
        float *field = v->field + j * bins;
        memset(field, 0, bins * sizeof *field);
        for (int i = 0; i < width; i++) {
            const float *row = v->rows + (f + j + i) % width * bins;
            for (int k = 0; k < bins; k++) {
                field[k] += v->smooth[i] * row[k];
            }
        }
        for (int k = 0; k < bins; k++) {
            field[k] *= v->in.phase_depth * v->ramp[k];
        }
    }
}

static inline float lifter(int i)
{
    return i == 0 ? 2.f : 1.f / (1.f + i / 4.f);
}

static void harmonic_cepstrum(const vocoder_t *v, int f, float *out)
{
    const config_t *c = v->c;
    int steps = c->hop / c->synth_hop, split = c->cep_causal + c->cep_anti, width = split + steps;
    int last = steps * v->in.frames - 1, sub = f < last ? f : last;
    int here = sub / steps, next = (sub + 1) / steps < v->in.frames ? (sub + 1) / steps : v->in.frames - 1;
    const float *a = v->in.harmonic + here * width, *b = v->in.harmonic + next * width;
    for (int i = 0; i < (int)c->cep_causal; i++) {
        out[i] = 0.5f * (a[i] + b[i]) * lifter(i);
    }
    for (int i = 0; i < (int)c->cep_anti; i++) {
        out[c->synth_fft - 1 - i] = 0.5f * (a[c->cep_causal + i] + b[c->cep_causal + i]) * lifter(i + 1);
    }
    out[0] += a[split + sub % steps];
}

static void noise_cepstrum(const vocoder_t *v, int f, float *out)
{
    const config_t *c = v->c;
    int steps = c->hop / c->noise_hop, last = steps * v->in.frames - 1, sub = f < last ? f : last;
    const float *a = v->in.noise + sub / steps * (c->noise_cep + steps);
    for (int i = 0; i < (int)c->noise_cep; i++) {
        out[i] = a[i] * lifter(i);
    }
    out[0] += a[c->noise_cep + sub % steps];
}

/* Filters the next two frames, one in the real and one in the imaginary part of each transform, and adds the 2 * hop
 * samples that are complete then to `out` (or drops them if NULL). */
static void filter_pair(vocoder_t *v, filter_t *filter, const float *ring, float *out,
                        void (*cepstrum)(const vocoder_t *, int, float *), const float *field)
{
    const fft_t *fft = filter->fft;
    int size = fft->size, half = size / 2, hop = filter->hop, f = filter->next;
    float *re = filter->re, *im = filter->im, *cr = filter->cr, *ci = filter->ci;
    for (int n = 0; n < size; n++) {
        int at = f * hop + n - half;
        re[n] = at >= 0 ? ring[at % RING] * fft->window[n] : 0;
        im[n] = at + hop >= 0 ? ring[(at + hop) % RING] * fft->window[n] : 0;
    }
    fft_run(fft, re, im);
    memset(cr, 0, size * sizeof *cr);
    memset(ci, 0, size * sizeof *ci);
    cepstrum(v, f, cr);
    cepstrum(v, f + 1, ci);
    fft_run(fft, cr, ci);
    for (int k = 0; k <= half; k++) {
        int m = (size - k) % size;
        /* Bin k of the two frames, from bins k and size - k of the transform of both */
        float source[2][2] = { { (re[k] + re[m]) * 0.5f, (im[k] - im[m]) * 0.5f },
                               { (im[k] + im[m]) * 0.5f, (re[m] - re[k]) * 0.5f } };
        float response[2][2] = { { (cr[k] + cr[m]) * 0.5f, (ci[k] - ci[m]) * 0.5f },
                                 { (ci[k] + ci[m]) * 0.5f, (cr[m] - cr[k]) * 0.5f } };
        float made[2][2];
        for (int j = 0; j < 2; j++) {
            float s, c;
            fast_sincos(response[j][1] + (field ? field[j * (half + 1) + k] : 0), &s, &c);
            float gain = fast_exp(clampf(response[j][0], -14.f, 6.f));
            c *= gain;
            s *= gain;
            made[j][0] = source[j][0] * c - source[j][1] * s;
            made[j][1] = k == 0 || k == half ? 0 : source[j][0] * s + source[j][1] * c;
        }
        /* Conjugated, so that the forward transform gives the inverse one's conjugate */
        re[k] = made[0][0] - made[1][1];
        im[k] = -made[0][1] - made[1][0];
        if (m != k) {
            re[m] = made[0][0] + made[1][1];
            im[m] = made[0][1] - made[1][0];
        }
    }
    fft_run(fft, re, im);
    /* The windows' squares add up to 1.5 once four frames overlap, which the first samples lack. */
    bool full = f >= 6;
    float scale = 1.f / size / (full ? 1.5f : 1.f), *sum = filter->sum, *weight = filter->weight;
    for (int n = 0; n < size; n++) {
        float w = fft->window[n] * scale;
        sum[n] += re[n] * w;
        sum[n + hop] -= im[n] * w;
    }
    if (!full) {
        for (int n = 0; n < size; n++) {
            float w = fft->window[n] * fft->window[n];
            weight[n] += w;
            weight[n + hop] += w;
        }
    }
    for (int n = 0; out && n < 2 * hop; n++) {
        out[n] += full ? sum[n] : sum[n] / weight[n];
    }
    memmove(sum, sum + 2 * hop, size * sizeof *sum);
    memset(sum + size, 0, 2 * hop * sizeof *sum);
    memmove(weight, weight + 2 * hop, size * sizeof *weight);
    memset(weight + size, 0, 2 * hop * sizeof *weight);
    if (f == 4) {               /* what is pending leaves out the 1.5 from here on */
        for (int n = 0; n < size; n++) {
            sum[n] *= 1.f / 1.5f;
        }
    }
    filter->next += 2;
}

static void voiced_pair(vocoder_t *v, float *out)
{
    if (v->in.phase_depth > 0) {
        make_field(v, v->voiced.next);
    }
    filter_pair(v, &v->voiced, v->pulses, out, harmonic_cepstrum, v->in.phase_depth > 0 ? v->field : NULL);
}

bool vocoder_config_ok(const config_t *c)
{
    /* The streaming relies on hops of a quarter window and on whole frames of samples a pair or two of them. */
    return c->hop == CHIBI_TTS_HOP && c->synth_hop == c->hop / 2 && c->synth_fft == c->synth_hop * 4 &&
           c->noise_hop == c->hop / 4 && c->noise_fft == c->noise_hop * 4 && c->phase_smooth <= (SMOOTH_MAX - 1) / 2 &&
           c->cep_causal <= c->synth_fft / 2 && c->cep_anti <= c->synth_fft / 2 && c->noise_cep <= c->noise_fft;
}

vocoder_t *vocoder_new(const config_t *c, const chibi_port_t *port)
{
    int size = c->synth_fft, bins = size / 2 + 1, width = 2 * c->phase_smooth + 1;
    vocoder_t *v = port->alloc(sizeof *v, true);
    if (!v) {
        return NULL;
    }
    memset(v, 0, sizeof *v);
    v->c = c;
    v->port = port;
    bool ok = fft_init(&v->synth_fft, size, port) && fft_init(&v->noise_fft, c->noise_fft, port);
    v->voiced = (filter_t){ .fft = &v->synth_fft, .hop = c->synth_hop };
    v->unvoiced = (filter_t){ .fft = &v->noise_fft, .hop = c->noise_hop };
    struct { float **p; int n; } wanted[] = {
        { &v->pulses, RING },
        { &v->hiss, RING }, { &v->rows, width * bins }, { &v->field, 2 * bins }, { &v->ramp, bins },
    };
    for (int i = 0; i < 2; i++) {
        filter_t *f = i ? &v->unvoiced : &v->voiced;
        float **p[] = { &f->re, &f->im, &f->cr, &f->ci, &f->sum, &f->weight };
        for (int k = 0; k < 6; k++) {
            ok = ok && (*p[k] = port->alloc((f->fft->size + (k < 4 ? 0 : 2 * f->hop)) * sizeof(float), true));
        }
    }
    for (size_t i = 0; i < sizeof wanted / sizeof wanted[0]; i++) {
        ok = ok && (*wanted[i].p = port->alloc(wanted[i].n * sizeof(float), true));
    }
    if (!ok) {
        vocoder_free(v);
        return NULL;
    }
    double norm = 0;
    for (int i = 0; i < width; i++) {
        double k = 0.5 - 0.5 * cos(2 * PI * (i + 1) / (width + 2));
        v->smooth[i] = (float)k;
        norm += k * k;
    }
    for (int i = 0; i < width; i++) {
        v->smooth[i] = (float)(v->smooth[i] / sqrt(norm));
    }
    for (int k = 0; k < bins; k++) {
        float hz = k * ((float)c->sample_rate / size);
        v->ramp[k] = clampf((hz - c->phase_start) / (c->phase_full - c->phase_start), 0, 1);
    }
    return v;
}

void vocoder_free(vocoder_t *v)
{
    if (!v) {
        return;
    }
    const chibi_port_t *port = v->port;
    fft_free(&v->synth_fft, port);
    fft_free(&v->noise_fft, port);
    filter_t *a = &v->voiced, *b = &v->unvoiced;
    float *all[] = { v->pulses, v->hiss, v->rows, v->field, v->ramp, a->re, a->im, a->cr, a->ci, a->sum, a->weight,
                     b->re, b->im, b->cr, b->ci, b->sum, b->weight };
    for (size_t i = 0; i < sizeof all / sizeof all[0]; i++) {
        port->free(all[i]);
    }
    port->free(v);
}

void vocoder_begin(vocoder_t *v, const vocoder_input_t *in)
{
    v->in = *in;
    v->frame = v->rows_made = 0;
    v->phase = 0;
    v->voiced.next = v->unvoiced.next = 0;
    for (int i = 0; i < 2; i++) {
        filter_t *f = i ? &v->unvoiced : &v->voiced;
        memset(f->sum, 0, (f->fft->size + 2 * f->hop) * sizeof *f->sum);
        memset(f->weight, 0, (f->fft->size + 2 * f->hop) * sizeof *f->weight);
    }
    for (int t = 0; t < AHEAD; t++) {
        make_pulses(v, t);
        make_hiss(v, t);
    }
    /* The first frames are centred on sample 0: what lies before it is dropped. */
    voiced_pair(v, NULL);
    filter_pair(v, &v->unvoiced, v->hiss, NULL, noise_cepstrum, NULL);
}

static float rise(float x)
{
    return 0.5f - 0.5f * cosf((float)PI * clampf(x, 0, 1));
}

typedef struct {
    vocoder_t *v;
    float *voiced, *unvoiced;
} frame_t;

/* The parts of a frame, which don't share anything they write; the longest first */
static void frame_job(void *arg, int worker, int i)
{
    (void)worker;
    frame_t *f = arg;
    vocoder_t *v = f->v;
    switch (i) {
    case 0:
        voiced_pair(v, f->voiced);
        break;
    case 1:
        filter_pair(v, &v->unvoiced, v->hiss, f->unvoiced, noise_cepstrum, NULL);
        filter_pair(v, &v->unvoiced, v->hiss, f->unvoiced + v->c->hop / 2, noise_cepstrum, NULL);
        break;
    case 2:
        make_pulses(v, v->frame + AHEAD);
        break;
    default:
        make_hiss(v, v->frame + AHEAD);
    }
}

void vocoder_frame(vocoder_t *v, float *out)
{
    int hop = v->c->hop;
    float other[CHIBI_TTS_HOP] = { 0 };
    memset(out, 0, hop * sizeof *out);
    frame_t f = { v, out, other };
    v->port->parallel(frame_job, &f, 4);
    for (int n = 0; n < hop; n++) {
        out[n] += other[n];
    }

    /* Silence in the first quarter of the leading edge token and a rise in its second, mirrored at the end */
    float lead = v->in.lead * hop / 4.f, trail = v->in.trail * hop / 4.f, end = (float)v->in.frames * hop;
    for (int n = 0; n < hop; n++) {
        float at = (float)v->frame * hop + n;
        float up = lead > 0 ? (at - lead) / fmaxf(lead, 1) : 1;
        float down = trail > 0 ? (end - trail - at) / fmaxf(trail, 1) : end - at;
        if (up < 1 || down < 1) {
            out[n] *= rise(up) * rise(down);
        }
    }
    v->frame++;
}
