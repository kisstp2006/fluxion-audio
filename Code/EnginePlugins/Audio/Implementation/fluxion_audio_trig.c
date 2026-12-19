/* SPDX-License-Identifier: (MIT OR Apache-2.0) AND MIT */
/* Sine, cosine and arc tangent of a float, the core's own, so an oscillator
 * and the pitch shift give the same samples on every machine and every C
 * library: musl's sinf, cosf and atan2f, as Zig's compiler-rt and standard
 * library carry them, which is what the Zig version of this library ran -
 * a phase past 2^28 pi/2, which a voice shifted for most of an hour reaches,
 * included.
 *
 * Ported from musl, https://git.musl-libc.org/cgit/musl/tree/src/math/
 * Copyright © 2005-2020 Rich Felker, et al.
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to
 * deal in the Software without restriction, including without limitation the
 * rights to use, copy, modify, merge, publish, distribute, sublicense, and/or
 * sell copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions: The above copyright
 * notice and this permission notice shall be included in all copies or
 * substantial portions of the Software. THE SOFTWARE IS PROVIDED "AS IS",
 * WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED.
 *
 * musl's float kernels come from FreeBSD's msun: Copyright (C) 1993 by Sun
 * Microsystems, Inc. All rights reserved. Developed at SunPro, a Sun
 * Microsystems, Inc. business. Permission to use, copy, modify, and distribute
 * this software is freely granted, provided that this notice is preserved. */

#include "fluxion_audio_internal.h"

static uint32_t bits_of(float x) {
    uint32_t u;
    memcpy(&u, &x, 4);
    return u;
}

static float sin_kernel(double x) {
    const double S1 = -0x15555554cbac77.0p-55, S2 = 0x111110896efbb2.0p-59;
    const double S3 = -0x1a00f9e2cae774.0p-65, S4 = 0x16cd878c3b46a7.0p-71;
    double z = x * x, w = z * z, r = S3 + z * S4, s = z * x;
    return (float)((x + s * (S1 + z * S2)) + s * w * r);
}

static float cos_kernel(double x) {
    const double C0 = -0x1ffffffd0c5e81.0p-54, C1 = 0x155553e1053a42.0p-57;
    const double C2 = -0x16c087e80f1e27.0p-62, C3 = 0x199342e0ee5069.0p-68;
    double z = x * x, w = z * z, r = C2 + z * C3;
    return (float)(((1.0 + z * C0) + w * C1) + (w * z) * r);
}

/* __rem_pio2_large for one float of 24 bits: the integer and fraction parts
 * of x * 2/pi without the full product. x is the float scaled into
 * [2^23, 2^24), e0 its exponent past that. */
static int reduce_large(double x, int e0, double *y) {
    static const int32_t ipio2[] = { 0xA2F983, 0x6E4E44, 0x1529FC, 0x2757D1, 0xF534DD, 0xC0DB62, 0x95993C, 0x439041,
                                     0xFE5163, 0xABDEBB, 0xC561B7, 0x246E3A, 0x424DD2, 0xE00649, 0x2EEA09, 0xD1921C,
                                     0xFE1DEB, 0x1CB129, 0xA73EE8, 0x8235F5, 0x2EBB44, 0x84E99C, 0x7026B4, 0x5F7E41,
                                     0x3991D6, 0x398353, 0x39F49C, 0x845F8B, 0xBDF928, 0x3B1FF8 };
    static const double PIo2[] = { 1.57079625129699707031e+00, 7.54978941586159635335e-08, 5.39030252995776476554e-15,
                                   3.28200341580791294123e-22 };
    const int jk = 3;
    int32_t iq[20];
    double f[20], fq[20], q[20], z, fw;
    int jv = (e0 - 3) / 24, q0, jz = jk, n, ih, i, j, k;
    if (jv < 0) jv = 0;
    q0 = e0 - 24 * (jv + 1);
    for (i = 0, j = jv; i <= jk; i++, j++) f[i] = j < 0 ? 0.0 : (double)ipio2[j];
    for (i = 0; i <= jk; i++) q[i] = 0 + x * f[i];
recompute:
    for (i = 0, j = jz, z = q[jz]; j > 0; i++, j--) {
        fw = (double)(int32_t)(0x1p-24 * z);
        iq[i] = (int32_t)(z - 0x1p24 * fw);
        z = q[j - 1] + fw;
    }
    z = __builtin_scalbn(z, q0);
    z -= 8.0 * __builtin_floor(z * 0.125);
    n = (int32_t)z;
    z -= (double)n;
    ih = 0;
    if (q0 > 0) {
        i = iq[jz - 1] >> (24 - q0);
        n += i;
        iq[jz - 1] -= i << (24 - q0);
        ih = iq[jz - 1] >> (23 - q0);
    } else if (q0 == 0) {
        ih = iq[jz - 1] >> 23;
    } else if (z >= 0.5) {
        ih = 2;
    }
    if (ih > 0) {
        int carry = 0;
        n += 1;
        for (i = 0; i < jz; i++) {
            j = iq[i];
            if (carry == 0) {
                if (j != 0) carry = 1, iq[i] = 0x1000000 - j;
            } else {
                iq[i] = 0xffffff - j;
            }
        }
        if (q0 == 1) iq[jz - 1] &= 0x7fffff;
        else if (q0 == 2) iq[jz - 1] &= 0x3fffff;
        if (ih == 2) {
            z = 1.0 - z;
            if (carry != 0) z -= __builtin_scalbn(1.0, q0);
        }
    }
    if (z == 0.0) {
        for (j = 0, i = jz - 1; i >= jk; i--) j |= iq[i];
        if (j == 0) {
            for (k = 1; iq[jk - k] == 0; k++) {}
            for (i = jz + 1; i <= jz + k; i++) {
                f[i] = (double)ipio2[jv + i];
                q[i] = 0 + x * f[i];
            }
            jz += k;
            goto recompute;
        }
    }
    if (z == 0.0) {
        jz -= 1;
        q0 -= 24;
        while (iq[jz] == 0) jz--, q0 -= 24;
    } else {
        z = __builtin_scalbn(z, -q0);
        if (z >= 0x1p24) {
            fw = (double)(int32_t)(0x1p-24 * z);
            iq[jz] = (int32_t)(z - 0x1p24 * fw);
            jz += 1;
            q0 += 24;
            iq[jz] = (int32_t)fw;
        } else {
            iq[jz] = (int32_t)z;
        }
    }
    fw = __builtin_scalbn(1.0, q0);
    for (i = jz; i >= 0; i--) {
        q[i] = fw * (double)iq[i];
        fw *= 0x1p-24;
    }
    for (i = jz; i >= 0; i--) {
        for (fw = 0, k = 0; k <= jk && k <= jz - i; k++) fw += PIo2[k] * q[i + k];
        fq[jz - i] = fw;
    }
    for (fw = 0.0, i = jz; i >= 0; i--) fw += fq[i];
    *y = ih == 0 ? fw : -fw;
    return n & 7;
}

/* x less a multiple n of pi/2, into [-pi/4, pi/4]; n back. */
static int reduce(float x, double *y) {
    const double toint = 1.5 / 2.220446049250313e-16, pio4 = 0x1.921fb6p-1;
    const double invpio2 = 6.36619772367581382433e-01;
    const double pio2_1 = 1.57079631090164184570e+00, pio2_1t = 1.58932547735281966916e-08;
    uint32_t ui = bits_of(x), ix = ui & 0x7fffffff;
    if (ix < 0x4dc90fdb) {
        double fn = (double)x * invpio2 + toint - toint;
        int n = (int32_t)fn;
        *y = x - fn * pio2_1 - fn * pio2_1t;
        if (*y < -pio4) {
            n--, fn--;
            *y = x - fn * pio2_1 - fn * pio2_1t;
        } else if (*y > pio4) {
            n++, fn++;
            *y = x - fn * pio2_1 - fn * pio2_1t;
        }
        return n;
    }
    uint32_t e0 = (ix >> 23) - (0x7f + 23), scaled = ix - (e0 << 23);
    float tx;
    double ty;
    memcpy(&tx, &scaled, 4);
    int n = reduce_large(tx, (int)e0, &ty);
    if (ui >> 31) {
        *y = -ty;
        return -n;
    }
    *y = ty;
    return n;
}

static const double pio2[5] = { 0, 1 * 1.5707963267948966, 2 * 1.5707963267948966, 3 * 1.5707963267948966,
                                 4 * 1.5707963267948966 };

AU_FN float au_sinf(float x) {
    uint32_t ix = bits_of(x);
    bool sign = ix >> 31;
    ix &= 0x7fffffff;
    if (ix <= 0x3f490fda) return ix < 0x39800000 ? x : sin_kernel(x);
    if (ix <= 0x407b53d1) {
        if (ix <= 0x4016cbe3) return sign ? -cos_kernel(x + pio2[1]) : cos_kernel(x - pio2[1]);
        return sin_kernel(sign ? -(x + pio2[2]) : -(x - pio2[2]));
    }
    if (ix <= 0x40e231d5) {
        if (ix <= 0x40afeddf) return sign ? cos_kernel(x + pio2[3]) : -cos_kernel(x - pio2[3]);
        return sin_kernel(sign ? x + pio2[4] : x - pio2[4]);
    }
    if (ix >= 0x7f800000) return x - x;
    double y;
    switch (reduce(x, &y) & 3) {
    case 0: return sin_kernel(y);
    case 1: return cos_kernel(y);
    case 2: return sin_kernel(-y);
    default: return -cos_kernel(y);
    }
}

AU_FN float au_cosf(float x) {
    uint32_t ix = bits_of(x);
    bool sign = ix >> 31;
    ix &= 0x7fffffff;
    if (ix <= 0x3f490fda) return ix < 0x39800000 ? 1.0f : cos_kernel(x);
    if (ix <= 0x407b53d1) {
        if (ix > 0x4016cbe3) return -cos_kernel(sign ? x + pio2[2] : x - pio2[2]);
        return sign ? sin_kernel(x + pio2[1]) : sin_kernel(pio2[1] - x);
    }
    if (ix <= 0x40e231d5) {
        if (ix > 0x40afeddf) return cos_kernel(sign ? x + pio2[4] : x - pio2[4]);
        return sign ? sin_kernel(-x - pio2[3]) : sin_kernel(x - pio2[3]);
    }
    if (ix >= 0x7f800000) return x - x;
    double y;
    switch (reduce(x, &y) & 3) {
    case 0: return cos_kernel(y);
    case 1: return sin_kernel(-y);
    case 2: return -cos_kernel(y);
    default: return sin_kernel(y);
    }
}

static float atan_of(float x) {
    static const float atanhi[] = { 4.6364760399e-01f, 7.8539812565e-01f, 9.8279368877e-01f, 1.5707962513e+00f };
    static const float atanlo[] = { 5.0121582440e-09f, 3.7748947079e-08f, 3.4473217170e-08f, 7.5497894159e-08f };
    static const float aT[] = { 3.3333328366e-01f, -1.9999158382e-01f, 1.4253635705e-01f, -1.0648017377e-01f,
                                6.1687607318e-02f };
    uint32_t hx = bits_of(x), ix = hx & 0x7fffffff;
    bool sign = hx >> 31;
    if (ix >= 0x4c800000) {
        if (x != x) return x;
        float z = atanhi[3] + 0x1p-120f;
        return sign ? -z : z;
    }
    int id = -1;
    if (ix < 0x3ee00000) {
        if (ix < 0x39800000) return x;
    } else {
        x = __builtin_fabsf(x);
        if (ix < 0x3f980000) {
            if (ix < 0x3f300000) id = 0, x = (2.0f * x - 1.0f) / (2.0f + x);
            else id = 1, x = (x - 1.0f) / (x + 1.0f);
        } else if (ix < 0x401c0000) {
            id = 2, x = (x - 1.5f) / (1.0f + 1.5f * x);
        } else {
            id = 3, x = -1.0f / x;
        }
    }
    float z = x * x, w = z * z;
    float s1 = z * (aT[0] + w * (aT[2] + w * aT[4]));
    float s2 = w * (aT[1] + w * aT[3]);
    if (id < 0) return x - x * (s1 + s2);
    z = atanhi[id] - ((x * (s1 + s2) - atanlo[id]) - x);
    return sign ? -z : z;
}

AU_FN float au_atan2f(float y, float x) {
    const float pi = 3.1415927410e+00f, pi_lo = -8.7422776573e-08f;
    if (x != x || y != y) return x + y;
    uint32_t ix = bits_of(x), iy = bits_of(y);
    if (ix == 0x3f800000) return atan_of(y);
    uint32_t m = ((iy >> 31) & 1) | ((ix >> 30) & 2);
    ix &= 0x7fffffff;
    iy &= 0x7fffffff;
    if (iy == 0) return m < 2 ? y : (m == 2 ? pi : -pi);
    if (ix == 0) return m & 1 ? -pi / 2 : pi / 2;
    if (ix == 0x7f800000) {
        static const float both[] = { 3.1415927410e+00f / 4, -3.1415927410e+00f / 4, 3 * 3.1415927410e+00f / 4,
                                      -3 * 3.1415927410e+00f / 4 };
        static const float along[] = { 0.0f, -0.0f, 3.1415927410e+00f, -3.1415927410e+00f };
        return iy == 0x7f800000 ? both[m] : along[m];
    }
    if (ix + (26u << 23) < iy || iy == 0x7f800000) return m & 1 ? -pi / 2 : pi / 2;
    float z = (m & 2) && iy + (26u << 23) < ix ? 0.0f : atan_of(__builtin_fabsf(y / x));
    switch (m) {
    case 0: return z;
    case 1: return -z;
    case 2: return pi - (z - pi_lo);
    default: return (z - pi_lo) - pi;
    }
}
