/* SPDX-License-Identifier: (MIT OR Apache-2.0) AND WOL */
/* The pitch shift: a phase vocoder, an octave down to an octave up, one
 * shifter a channel, and at 1 nothing at all.
 *
 * The shifter is Stephan M. Bernsee's smbPitchShift 1.2, as the Zig library
 * carried it over: a short-time Fourier transform of 1024 samples with
 * four-fold overlap, its bins moved by the factor and put back together. Its
 * notice, as the licence asks of every copy of the source:
 *
 *     COPYRIGHT 1999-2015 Stephan M. Bernsee <s.bernsee [AT] zynaptiq [DOT] com>
 *
 *                         The Wide Open License (WOL)
 *
 *     Permission to use, copy, modify, distribute and sell this software and its
 *     documentation for any purpose is hereby granted without fee, provided that
 *     the above copyright notice and this license appear in all source copies.
 *     THIS SOFTWARE IS PROVIDED "AS IS" WITHOUT EXPRESS OR IMPLIED WARRANTY OF
 *     ANY KIND. See http://www.dspguru.com/wol.htm for more information.
 *
 * The arithmetic is the original's, operation for operation: its radix-2 FFT
 * runs the same butterflies on the same factors, only with the real and the
 * imaginary parts apart and eight at a time, and the arc tangent, sine and
 * cosine are musl's, eight lanes at once, to the bit. */

#include "fluxion_audio_internal.h"

#define SIZE 1024
#define OVERSAMPLING 4
#define HALF (SIZE / 2)
#define STEP (SIZE / OVERSAMPLING)
#define LATENCY (SIZE - STEP)
/* A bin a place, HALF + 1 of them, and a few past the last nothing reads, so
 * the bins go eight at a time. */
#define BINS ((HALF + 1 + 7) / 8 * 8)

#define PI 3.14159265358979323846f
#define EXPECTED (2 * PI * (float)STEP / (float)SIZE)

typedef float v8f __attribute__((vector_size(32)));
typedef int32_t v8i __attribute__((vector_size(32)));
typedef uint32_t v8u __attribute__((vector_size(32)));
typedef double v8d __attribute__((vector_size(64)));
typedef int64_t v8l __attribute__((vector_size(64)));

static inline v8f ld(const float *p) {
    v8f v;
    memcpy(&v, p, sizeof v);
    return v;
}
static inline void st(float *p, v8f v) { memcpy(p, &v, sizeof v); }
static inline v8f sel(v8i m, v8f a, v8f b) { return (v8f)(((v8i)a & m) | ((v8i)b & ~m)); }
static inline v8d seld(v8l m, v8d a, v8d b) { return (v8d)(((v8l)a & m) | ((v8l)b & ~m)); }
static inline v8i seli(v8i m, v8i a, v8i b) { return (a & m) | (b & ~m); }
static inline v8f sp(float x) { return (v8f){ x, x, x, x, x, x, x, x }; }
static inline v8u bits(v8f x) { return (v8u)x; }
static inline bool any(v8i m) { return __builtin_reduce_or(m) != 0; }
static inline bool all(v8i m) { return __builtin_reduce_and(m) != 0; }

struct au_twiddles {
    /* The FFT's factors stage by stage: the stage spanning 2h takes [h + j],
     * worked out as the textbook loop works them out as it goes. */
    float re[SIZE], forward_im[SIZE], inverse_im[SIZE];
    float window[SIZE];
    /* Where the bit-reversed reordering puts each place, and the pairs it
     * swaps, each once. */
    uint16_t bit_reverse[SIZE], swaps[SIZE][2];
    uint32_t swap_count;
};

static void twiddles_init(au_twiddles *t) {
    t->re[0] = t->forward_im[0] = t->inverse_im[0] = 0;
    for (uint32_t h = 1; h < SIZE; h <<= 1) {
        float arg = PI / (float)h, cos = au_cosf(arg), sin = au_sinf(arg);
        for (int sign = -1; sign <= 1; sign += 2) {
            float wr = cos, wi = sin * (float)sign, ur = 1, ui = 0;
            for (uint32_t j = 0; j < h; j++) {
                t->re[h + j] = ur;
                (sign < 0 ? t->forward_im : t->inverse_im)[h + j] = ui;
                float r = ur * wr - ui * wi;
                ui = ur * wi + ui * wr;
                ur = r;
            }
        }
    }
    t->swap_count = 0;
    for (uint32_t k = 0; k < SIZE; k++) {
        t->window[k] = 0.5f * (1 + au_cosf(2 * PI * (float)k / (float)SIZE));
        uint32_t r = 0;
        for (uint32_t b = 0; b < 10; b++) r |= (k >> b & 1) << (9 - b);
        t->bit_reverse[k] = (uint16_t)r;
        if (k < r) t->swaps[t->swap_count][0] = (uint16_t)k, t->swaps[t->swap_count++][1] = (uint16_t)r;
    }
}

/* ---- musl's atan, atan2, sin and cos, eight at a time ----------------------- */

static v8f atan8(v8f x) {
    static const float atanhi[] = { 4.6364760399e-01f, 7.8539812565e-01f, 9.8279368877e-01f, 1.5707962513e+00f };
    static const float atanlo[] = { 5.0121582440e-09f, 3.7748947079e-08f, 3.4473217170e-08f, 7.5497894159e-08f };
    static const float aT[] = { 3.3333328366e-01f, -1.9999158382e-01f, 1.4253635705e-01f, -1.0648017377e-01f,
                                6.1687607318e-02f };
    v8u hx = bits(x), ix = hx & 0x7fffffff;
    v8i negative = (hx >> 31) != 0, huge = ix >= 0x4c800000, tiny = ix < 0x39800000, reduced = ix >= 0x3ee00000;
    v8i id0 = ix < 0x3f300000, id1 = ix < 0x3f980000, id2 = ix < 0x401c0000;
    v8f ax = (v8f)ix;
    v8f num = sel(id0, 2.0f * ax - 1.0f, sel(id1, ax - 1.0f, sel(id2, ax - 1.5f, sp(-1.0f))));
    v8f den = sel(id0, 2.0f + ax, sel(id1, ax + 1.0f, sel(id2, 1.0f + 1.5f * ax, ax)));
    v8f x_ = sel(reduced, num / den, x);
    v8f hi = sel(id0, sp(atanhi[0]), sel(id1, sp(atanhi[1]), sel(id2, sp(atanhi[2]), sp(atanhi[3]))));
    v8f lo = sel(id0, sp(atanlo[0]), sel(id1, sp(atanlo[1]), sel(id2, sp(atanlo[2]), sp(atanlo[3]))));
    v8f z = x_ * x_, w = z * z;
    v8f s1 = z * (aT[0] + w * (aT[2] + w * aT[4])), s2 = w * (aT[1] + w * aT[3]);
    v8f r = hi - ((x_ * (s1 + s2) - lo) - x_);
    v8f result = sel(reduced, sel(negative, -r, r), x_ - x_ * (s1 + s2));
    result = sel(tiny, x, result);
    const float far = atanhi[3] + 0x1p-120f;
    return sel(huge, sel(negative, sp(-far), sp(far)), result);
}

/* atan2 for lanes whose x and y are finite and not zero. */
static v8f atan2_finite(v8f y, v8f x) {
    const float pi = 3.1415927410e+00f, pi_lo = -8.7422776573e-08f;
    v8u ix = bits(x), iy = bits(y);
    v8i x_is_one = ix == 0x3F800000;
    v8u m = ((iy >> 31) & 1) | ((ix >> 30) & 2);
    ix &= 0x7FFFFFFF;
    iy &= 0x7FFFFFFF;
    const uint32_t big = 26u << 23;
    v8i steep = ix + big < iy, m1 = (m & 1) != 0, m2 = (m & 2) != 0;
    v8i flat = m2 & (iy + big < ix);
    v8f z = sel(flat, sp(0), atan8((v8f)(bits(y / x) & 0x7fffffff)));
    v8f result = sel(m2, sel(m1, (z - pi_lo) - pi, pi - (z - pi_lo)), sel(m1, -z, z));
    result = sel(steep, sel(m1, sp(-pi / 2), sp(pi / 2)), result);
    return any(x_is_one) ? sel(x_is_one, atan8(y), result) : result;
}

/* std.math.atan2: a lane with a zero, an infinity or a NaN - the first and
 * middle bins have no imaginary part - is worked out on its own. */
static v8f atan2_8(v8f y, v8f x) {
    v8u ix = bits(x) & 0x7FFFFFFF, iy = bits(y) & 0x7FFFFFFF;
    v8i special = (ix >= 0x7F800000) | (iy >= 0x7F800000) | (ix == 0) | (iy == 0);
    if (!any(special)) return atan2_finite(y, x);
    v8f out = atan2_finite(sel(special, sp(2), y), sel(special, sp(2), x));
    for (int l = 0; l < 8; l++)
        if (special[l]) out[l] = au_atan2f(y[l], x[l]);
    return out;
}

static v8f sindf8(v8d x) {
    const double S1 = -0x15555554cbac77.0p-55, S2 = 0x111110896efbb2.0p-59;
    const double S3 = -0x1a00f9e2cae774.0p-65, S4 = 0x16cd878c3b46a7.0p-71;
    v8d z = x * x, w = z * z, r = S3 + z * S4, s = z * x;
    return __builtin_convertvector((x + s * (S1 + z * S2)) + s * w * r, v8f);
}

static v8f cosdf8(v8d x) {
    const double C0 = -0x1ffffffd0c5e81.0p-54, C1 = 0x155553e1053a42.0p-57;
    const double C2 = -0x16c087e80f1e27.0p-62, C3 = 0x199342e0ee5069.0p-68;
    v8d z = x * x, w = z * z, r = C2 + z * C3;
    return __builtin_convertvector(((1.0 + z * C0) + w * C1) + (w * z) * r, v8f);
}

/* Cosine and sine of lanes past 9/4 pi and under 2^28 pi/2: musl's one
 * reduction by pi/2 in doubles, and its two kernels. */
static void sincos_medium(v8f x, v8f *cos, v8f *sin) {
    const double toint = 1.5 / 2.220446049250313e-16, pio4 = 0x1.921fb6p-1, invpio2 = 6.36619772367581382433e-01;
    const double pio2_1 = 1.57079631090164184570e+00, pio2_1t = 1.58932547735281966916e-08;
    v8d xd = __builtin_convertvector(x, v8d);
    v8d f = xd * invpio2 + toint - toint;
    v8i n = __builtin_convertvector(f, v8i);
    v8d y = xd - f * pio2_1 - f * pio2_1t;
    v8l under = y < -pio4, over = y > pio4;
    f = seld(under, f - 1.0, seld(over, f + 1.0, f));
    v8i under32 = __builtin_convertvector(under, v8i), over32 = __builtin_convertvector(over, v8i);
    n = seli(under32, n - 1, seli(over32, n + 1, n));
    y = seld(under | over, xd - f * pio2_1 - f * pio2_1t, y);
    v8f s = sindf8(y), c = cosdf8(y);
    v8i q = n & 3, q0 = q == 0, q1 = q == 1, q2 = q == 2;
    *sin = sel(q0, s, sel(q1, c, sel(q2, -s, -c)));
    *cos = sel(q0, c, sel(q1, -s, sel(q2, -c, s)));
}

/* What a running phase sum soon is takes the eight-lane path; anything else,
 * a lane at a time. */
static void sincos8(v8f x, v8f *cos, v8f *sin) {
    v8u ix = bits(x) & 0x7fffffff;
    v8i medium = (ix > 0x40e231d5) & (ix < 0x4dc90fdb);
    if (any(medium)) {
        sincos_medium(sel(medium, x, sp(8)), cos, sin);
        if (all(medium)) return;
    }
    for (int l = 0; l < 8; l++)
        if (!medium[l]) (*cos)[l] = au_cosf(x[l]), (*sin)[l] = au_sinf(x[l]);
}

/* ---- The shifter ------------------------------------------------------------ */

struct au_shifter {
    float in_fifo[SIZE], out_fifo[SIZE];
    /* The transform's buffer, real and imaginary parts apart. */
    float work_re[SIZE], work_im[SIZE];
    float last_phase[BINS], sum_phase[BINS];
    float output[2 * SIZE];
    float analysis_frequency[BINS], analysis_magnitude[BINS];
    float synthesis_frequency[BINS], synthesis_magnitude[BINS];
    uint32_t rover;
};

/* The butterflies a + b*u and a - b*u, for `w` = b*u's parts. */
#define BUTTERFLY(V, ar, ai, br, bi, ur, ui)                                                                               do {                                                                                                                       V tr_ = br * ur - bi * ui, ti_ = br * ui + bi * ur;                                                                    br = ar - tr_, bi = ai - ti_, ar = ar + tr_, ai = ai + ti_;                                                        } while (0)

/* Two stages in one pass: the pairs `h` apart, then those `2h` apart, of each
 * four places `h` apart, `width` at a time - every butterfly the one the two
 * stages make, on the same numbers, with half the loads and stores. */
#define STAGES(V, width, h)                                                                                                for (uint32_t g = 0; g < SIZE; g += 4 * (h))                                                                               for (uint32_t j = 0; j < (h); j += (width)) {                                                                              float *r0 = re + g + j, *i0 = im + g + j;                                                                              V u1r, u1i, u2r, u2i, u3r, u3i, r[4], i[4];                                                                            memcpy(&u1r, tw_re + (h) + j, sizeof(V)), memcpy(&u1i, tw_im + (h) + j, sizeof(V));                                    memcpy(&u2r, tw_re + 2 * (h) + j, sizeof(V)), memcpy(&u2i, tw_im + 2 * (h) + j, sizeof(V));                            memcpy(&u3r, tw_re + 3 * (h) + j, sizeof(V)), memcpy(&u3i, tw_im + 3 * (h) + j, sizeof(V));                            for (int q = 0; q < 4; q++) memcpy(&r[q], r0 + q * (h), sizeof(V)), memcpy(&i[q], i0 + q * (h), sizeof(V));             BUTTERFLY(V, r[0], i[0], r[1], i[1], u1r, u1i);                                                                        BUTTERFLY(V, r[2], i[2], r[3], i[3], u1r, u1i);                                                                        BUTTERFLY(V, r[0], i[0], r[2], i[2], u2r, u2i);                                                                        BUTTERFLY(V, r[1], i[1], r[3], i[3], u3r, u3i);                                                                        for (int q = 0; q < 4; q++) memcpy(r0 + q * (h), &r[q], sizeof(V)), memcpy(i0 + q * (h), &i[q], sizeof(V));         }

typedef float v4f __attribute__((vector_size(16)));

/* The transform's stages on data in bit-reversed order, forward or back. Where
 * the factor is 1, b*u is b itself. Backward, only the real parts of the last
 * stage are wanted. */
static void butterflies(float *re, float *im, const float *tw_re, const float *tw_im, bool real_out) {
    const float ur = tw_re[3], ui = tw_im[3];
    for (uint32_t g = 0; g < SIZE; g += 4) {
        float a0r = re[g], a0i = im[g], a1r = re[g + 1], a1i = im[g + 1];
        float a2r = re[g + 2], a2i = im[g + 2], a3r = re[g + 3], a3i = im[g + 3];
        float b0r = a0r + a1r, b0i = a0i + a1i, b1r = a0r - a1r, b1i = a0i - a1i;
        float b2r = a2r + a3r, b2i = a2i + a3i, b3r = a2r - a3r, b3i = a2i - a3i;
        float tr = b3r * ur - b3i * ui, ti = b3r * ui + b3i * ur;
        re[g + 2] = b0r - b2r, im[g + 2] = b0i - b2i;
        re[g] = b0r + b2r, im[g] = b0i + b2i;
        re[g + 3] = b1r - tr, im[g + 3] = b1i - ti;
        re[g + 1] = b1r + tr, im[g + 1] = b1i + ti;
    }
    STAGES(v4f, 4, 4)
    STAGES(v8f, 8, 16)
    STAGES(v8f, 8, 64)
    if (!real_out) {
        STAGES(v8f, 8, 256)
        return;
    }
    /* The stage of 256, then the real halves of the stage of 512. */
    for (uint32_t g = 0; g < SIZE; g += 512)
        for (uint32_t j = 0; j < 256; j += 8) {
            float *r0 = re + g + j, *i0 = im + g + j;
            v8f ur1 = ld(tw_re + 256 + j), ui1 = ld(tw_im + 256 + j), ar = ld(r0), ai = ld(i0), br = ld(r0 + 256), bi = ld(i0 + 256);
            BUTTERFLY(v8f, ar, ai, br, bi, ur1, ui1);
            st(r0, ar), st(i0, ai), st(r0 + 256, br), st(i0 + 256, bi);
        }
    for (uint32_t j = 0; j < 512; j += 8) {
        v8f ur2 = ld(tw_re + 512 + j), ui2 = ld(tw_im + 512 + j), ar = ld(re + j), br = ld(re + 512 + j), bi = ld(im + 512 + j);
        v8f tr = br * ur2 - bi * ui2;
        st(re + 512 + j, ar - tr), st(re + j, ar + tr);
    }
}

static inline v8f bin_indices(uint32_t k) {
    return __builtin_convertvector((v8u){ 0, 1, 2, 3, 4, 5, 6, 7 } + k, v8f);
}

/* One frame of the transform: analysis, the bins moved, synthesis. */
static void hop(au_shifter *s, const au_twiddles *t, float shift, float per_bin) {
    for (uint32_t k = 0; k < SIZE; k++) s->work_re[t->bit_reverse[k]] = s->in_fifo[k] * t->window[k];
    memset(s->work_im, 0, sizeof s->work_im);
    butterflies(s->work_re, s->work_im, t->re, t->forward_im, false);
    for (uint32_t k = 0; k < BINS; k += 8) {
        v8f re = ld(s->work_re + k), im = ld(s->work_im + k), kf = bin_indices(k);
        v8f magnitude = 2 * __builtin_elementwise_sqrt(re * re + im * im);
        v8f sign = sel(im > 0, sp(1), sp(-1));
        v8f phase = sel(im == 0, sp(0), sel(re == 0, sign * PI / 2, atan2_8(im, re)));
        v8f tmp = phase - ld(s->last_phase + k);
        st(s->last_phase + k, phase);
        tmp -= kf * EXPECTED;
        v8i qpd = __builtin_convertvector(tmp / PI, v8i), odd = qpd & 1;
        qpd = seli(qpd >= 0, qpd + odd, qpd - odd);
        tmp -= PI * __builtin_convertvector(qpd, v8f);
        tmp = (float)OVERSAMPLING * tmp / (2 * PI);
        tmp = kf * per_bin + tmp * per_bin;
        st(s->analysis_magnitude + k, magnitude);
        st(s->analysis_frequency + k, tmp);
    }
    /* In order, one at a time: several may land on one bin, and their
     * magnitudes add up in that order. */
    memset(s->synthesis_magnitude, 0, sizeof s->synthesis_magnitude);
    for (uint32_t bin = 0; bin <= HALF; bin++) {
        uint32_t index = (uint32_t)((float)bin * shift);
        if (index > HALF) break;
        s->synthesis_magnitude[index] += s->analysis_magnitude[bin];
        s->synthesis_frequency[index] = s->analysis_frequency[bin] * shift;
    }
    /* The bins past the middle are left as the analysis left them, as the
     * original leaves them. */
    for (uint32_t k = 0; k < BINS; k += 8) {
        v8f kf = bin_indices(k), tmp = ld(s->synthesis_frequency + k);
        tmp -= kf * per_bin;
        tmp /= per_bin;
        tmp = 2 * PI * tmp / (float)OVERSAMPLING;
        tmp += kf * EXPECTED;
        v8f phase = ld(s->sum_phase + k) + tmp, magnitude = ld(s->synthesis_magnitude + k), cos, sin;
        st(s->sum_phase + k, phase);
        sincos8(phase, &cos, &sin);
        v8f re = magnitude * cos, im = magnitude * sin;
        uint32_t take = HALF + 1 - k < 8 ? HALF + 1 - k : 8;
        memcpy(s->work_re + k, &re, take * sizeof(float));
        memcpy(s->work_im + k, &im, take * sizeof(float));
    }
    for (uint32_t p = 0; p < t->swap_count; p++) {
        uint32_t a = t->swaps[p][0], b = t->swaps[p][1];
        float r = s->work_re[a], i = s->work_im[a];
        s->work_re[a] = s->work_re[b], s->work_im[a] = s->work_im[b];
        s->work_re[b] = r, s->work_im[b] = i;
    }
    butterflies(s->work_re, s->work_im, t->re, t->inverse_im, true);
    for (uint32_t k = 0; k < SIZE; k += 8)
        st(s->output + k, ld(s->output + k) + 2.0f * ld(t->window + k) * ld(s->work_re + k) / (float)(HALF * OVERSAMPLING));
    memcpy(s->out_fifo, s->output, STEP * sizeof(float));
    memmove(s->output, s->output + STEP, (2 * SIZE - STEP) * sizeof(float));
    memset(s->output + SIZE, 0, SIZE * sizeof(float));
    memmove(s->in_fifo, s->in_fifo + STEP, LATENCY * sizeof(float));
}

static void shifter_process(au_shifter *s, const au_twiddles *t, float shift, uint32_t count, uint32_t sample_rate,
                            const float *in, float *out) {
    float per_bin = (float)sample_rate / (float)SIZE;
    if (s->rover == 0) s->rover = LATENCY;
    for (uint32_t i = 0; i < count; i++) {
        s->in_fifo[s->rover] = in[i];
        out[i] = s->out_fifo[s->rover - LATENCY];
        if (++s->rover < SIZE) continue;
        s->rover = LATENCY;
        hop(s, t, shift, per_bin);
    }
}

/* ---- The processor ---------------------------------------------------------- */

AU_FN void au_pitch_process(au_pitch *p, uint32_t frames, uint32_t channels, uint32_t sample_rate, float *samples) {
    if (p->pitch == 1) return;
    if (!p->twiddles) {
        if (!(p->twiddles = malloc(sizeof *p->twiddles))) return;
        twiddles_init(p->twiddles);
    }
    if (p->count < channels) {
        au_shifter **shifters = realloc(p->shifters, channels * sizeof *shifters);
        if (shifters) p->shifters = shifters;
        bool *twins = realloc(p->twins, channels * sizeof *twins);
        if (twins) p->twins = twins;
        if (!shifters || !twins) return;
        for (; p->count < channels; p->count++) {
            if (!(p->shifters[p->count] = calloc(1, sizeof(au_shifter)))) return;
            /* A shifter made after the first ran cannot be its twin. */
            p->twins[p->count] = p->count > 0 && !p->ran;
        }
    }
    if (!au_resize(&p->scratch, frames)) return;
    const size_t bytes = frames * sizeof(float);
    float *first = samples;
    /* A twin whose samples part from the first's takes the first's state as it
     * is before this mix, and runs on its own from here. */
    for (uint32_t c = 1; c < channels; c++) {
        if (!p->twins[c] || !memcmp(samples + (size_t)c * frames, first, bytes)) continue;
        memcpy(p->shifters[c], p->shifters[0], sizeof(au_shifter));
        p->twins[c] = false;
    }
    for (uint32_t c = 0; c < channels; c++) {
        float *channel = samples + (size_t)c * frames;
        if (c > 0 && p->twins[c]) {
            memcpy(channel, first, bytes);
            continue;
        }
        shifter_process(p->shifters[c], p->twiddles, p->pitch, frames, sample_rate, channel, p->scratch.items);
        memcpy(channel, p->scratch.items, bytes);
    }
    p->ran = true;
}

AU_FN void au_pitch_deinit(au_pitch *p) {
    for (uint32_t c = 0; c < p->count; c++) free(p->shifters[c]);
    free(p->shifters);
    free(p->twins);
    free(p->twiddles);
    free(p->scratch.items);
}

/* Nothing of the above is anyone else's: the unity build goes on past here. */
#undef SIZE
#undef OVERSAMPLING
#undef HALF
#undef STEP
#undef LATENCY
#undef BINS
#undef PI
#undef EXPECTED
#undef BUTTERFLY
#undef STAGES
