// SPDX-License-Identifier: CC0-1.0

//! What a bus does to what it mixed: a `Processor` - a linear gain, a stereo
//! pan, or a pitch shift that keeps the length - each a voice's or a
//! submix's, on its bus.

const std = @import("std");
const Allocator = std.mem.Allocator;

const Bus = @import("Bus.zig");

pub const Processor = struct {
    /// The bus it is on, which it takes itself off as it goes.
    bus: ?*Bus = null,
    enabled: bool = true,
    kind: Kind,

    pub const Kind = union(enum) {
        /// A multiplier: `Device.setVolume`'s.
        gain: f32,
        /// -1 fully left, 0 the middle, 1 fully right. Nothing on anything but
        /// two channels, which is what a pan means at all.
        pan: f32,
        pitch: Pitch,
    };

    pub fn create(gpa: Allocator, kind: Kind) Allocator.Error!*Processor {
        const self = try gpa.create(Processor);
        self.* = .{ .kind = kind };
        return self;
    }

    pub fn destroy(self: *Processor, gpa: Allocator) void {
        if (self.bus) |bus| bus.removeProcessor(self);
        if (self.kind == .pitch) self.kind.pitch.deinit(gpa);
        gpa.destroy(self);
    }

    /// `samples` is `frames` of each of `channels`, planar.
    pub fn process(self: *Processor, gpa: Allocator, frames: u32, channels: u32, sample_rate: u32, samples: []f32) void {
        switch (self.kind) {
            .gain => |gain| for (samples) |*sample| {
                sample.* *= gain;
            },
            .pan => |pan| {
                if (channels != 2) return;
                const left: f32 = if (pan <= 0) 1 else 1 - pan;
                const right: f32 = if (pan >= 0) 1 else 1 + pan;
                for (samples[0..frames]) |*sample| sample.* *= left;
                for (samples[frames..][0..frames]) |*sample| sample.* *= right;
            },
            .pitch => |*pitch| pitch.process(gpa, frames, channels, sample_rate, samples),
        }
    }
};

/// A phase-vocoder pitch shift, an octave down to an octave up, and at 1 a
/// straight pass that skips the transform. One shifter per channel: each
/// keeps its own overlap-add history.
pub const Pitch = struct {
    pitch: f32 = 1,
    shifters: std.ArrayList(*Shifter) = .empty,
    /// One per shifter: whether it is the first's twin - fed exactly what
    /// the first was, every sample of every mix, so its state would be the
    /// first's to the bit. A twin is not run: its channel takes the first's
    /// output, and only when its samples part from the first's is the
    /// first's state copied into it and it runs on its own. A mono sound on
    /// two channels, unpanned, costs one shifter, not two.
    twins: std.ArrayList(bool) = .empty,
    /// Whether the first shifter has run, which a shifter made since then
    /// cannot be the twin of.
    ran: bool = false,
    twiddles: ?*Twiddles = null,
    scratch: std.ArrayList(f32) = .empty,

    pub fn deinit(self: *Pitch, gpa: Allocator) void {
        for (self.shifters.items) |shifter| gpa.destroy(shifter);
        self.shifters.deinit(gpa);
        self.twins.deinit(gpa);
        if (self.twiddles) |twiddles| gpa.destroy(twiddles);
        self.scratch.deinit(gpa);
    }

    fn process(self: *Pitch, gpa: Allocator, frames: u32, channels: u32, sample_rate: u32, samples: []f32) void {
        if (self.pitch == 1) return;
        if (self.twiddles == null) {
            const twiddles = gpa.create(Twiddles) catch return;
            twiddles.init();
            self.twiddles = twiddles;
        }
        while (self.shifters.items.len < channels) {
            self.shifters.ensureUnusedCapacity(gpa, 1) catch return;
            self.twins.ensureUnusedCapacity(gpa, 1) catch return;
            const shifter = gpa.create(Shifter) catch return;
            shifter.* = .init;
            self.shifters.appendAssumeCapacity(shifter);
            self.twins.appendAssumeCapacity(self.shifters.items.len > 1 and !self.ran);
        }
        self.scratch.resize(gpa, frames) catch return;
        const twiddles = self.twiddles.?;
        const shifters = self.shifters.items;
        const twins = self.twins.items;

        // A twin whose samples part from the first's now takes the first's
        // state as it is before this mix, and runs on its own from here.
        const first = samples[0..frames];
        for (1..channels) |channel| {
            if (!twins[channel]) continue;
            const channel_samples = samples[channel * frames ..][0..frames];
            if (std.mem.eql(u8, std.mem.sliceAsBytes(channel_samples), std.mem.sliceAsBytes(first))) continue;
            shifters[channel].* = shifters[0].*;
            twins[channel] = false;
        }
        for (0..channels) |channel| {
            const channel_samples = samples[channel * frames ..][0..frames];
            if (channel > 0 and twins[channel]) {
                @memcpy(channel_samples, first);
                continue;
            }
            shifters[channel].process(twiddles, self.pitch, frames, sample_rate, channel_samples, self.scratch.items);
            @memcpy(channel_samples, self.scratch.items);
        }
        self.ran = true;
    }
};

const pi: f32 = 3.14159265358979323846;

const Complex = struct {
    re: f32 = 0,
    im: f32 = 0,

    fn mul(a: Complex, b: Complex) Complex {
        return .{ .re = a.re * b.re - a.im * b.im, .im = a.re * b.im + a.im * b.re };
    }
};

const fft_size = Shifter.size;

/// The FFT's factors, stage by stage: the stage whose butterflies span
/// `2h` takes `[h + j]` for its `j`th, `j < h`. Worked out as the
/// textbook loop works them out as it goes - `u = u.mul(w)` from 1, `w`
/// from `@cos` and `@sin` at run time - so each product is that loop's,
/// to the bit, only not again on every transform.
const Twiddles = struct {
    re: [fft_size]f32,
    forward_im: [fft_size]f32,
    inverse_im: [fft_size]f32,
    /// Whether `sinCos`'s own sine and cosine are this target's `@sin` and
    /// `@cos` - they are where those are compiler-rt's, musl's - so the
    /// synthesis may take them eight at a time. Where the C library brings
    /// others, it calls those, as it always has.
    exact_trig: bool,

    fn init(self: *Twiddles) void {
        self.exact_trig = trigMatches();
        self.re[0] = 0;
        self.forward_im[0] = 0;
        self.inverse_im[0] = 0;
        var h: usize = 1;
        while (h < fft_size) : (h <<= 1) {
            // Through memory, so the argument is a run-time one and the
            // sine and cosine the target's own, as the loop had them -
            // never one the compiler folded on the machine it ran on.
            var arg_slot: f32 = pi / @as(f32, @floatFromInt(h));
            const arg = @as(*volatile f32, &arg_slot).*;
            const cos = @cos(arg);
            const sin = @sin(arg);
            inline for (.{ -1.0, 1.0 }) |sign| {
                const w: Complex = .{ .re = cos, .im = sin * sign };
                var u: Complex = .{ .re = 1 };
                for (0..h) |j| {
                    self.re[h + j] = u.re;
                    if (sign < 0) self.forward_im[h + j] = u.im else self.inverse_im[h + j] = u.im;
                    u = u.mul(w);
                }
            }
        }
    }
};

/// `std.math.atan2(y, x)`, eight at a time, to the bit: its musl-derived
/// steps, each lane taking the branch the scalar one would. A lane with a
/// zero, an infinity or a NaN in it - the transform's first and middle bins
/// have no imaginary part - is worked out by `std.math.atan2` itself.
fn atan2(y: @Vector(8, f32), x: @Vector(8, f32)) @Vector(8, f32) {
    const V = @Vector(8, f32);
    const U = @Vector(8, u32);
    const ix = @as(U, @bitCast(x)) & @as(U, @splat(0x7FFFFFFF));
    const iy = @as(U, @bitCast(y)) & @as(U, @splat(0x7FFFFFFF));
    const inf: U = @splat(0x7F800000);
    const zero: U = @splat(0);
    const special = (ix >= inf) | (iy >= inf) | (ix == zero) | (iy == zero);
    if (!@reduce(.Or, special)) return atan2Finite(y, x);
    const two: V = @splat(2);
    var out: [8]f32 = atan2Finite(@select(f32, special, two, y), @select(f32, special, two, x));
    const ya: [8]f32 = y;
    const xa: [8]f32 = x;
    const sa: [8]bool = special;
    for (&out, ya, xa, sa) |*o, yy, xx, is_special| {
        if (is_special) o.* = std.math.atan2(yy, xx);
    }
    return out;
}

/// `atan2` for lanes whose `x` and `y` are finite and not zero.
fn atan2Finite(y: @Vector(8, f32), x: @Vector(8, f32)) @Vector(8, f32) {
    const V = @Vector(8, f32);
    const U = @Vector(8, u32);
    const B = @Vector(8, bool);
    const atan2_pi: f32 = 3.1415927410e+00;
    const pi_lo: f32 = -8.7422776573e-08;

    var ix: U = @bitCast(x);
    var iy: U = @bitCast(y);
    const x_is_one = ix == @as(U, @splat(0x3F800000));
    const m = ((iy >> @splat(31)) & @as(U, @splat(1))) | ((ix >> @splat(30)) & @as(U, @splat(2)));
    ix &= @splat(0x7FFFFFFF);
    iy &= @splat(0x7FFFFFFF);
    const zero: U = @splat(0);

    const big: U = @splat(26 << 23);
    const steep = ix + big < iy;
    const m1 = (m & @as(U, @splat(1))) != zero;
    const m2 = (m & @as(U, @splat(2))) != zero;
    const flat: B = @select(bool, m2, iy + big < ix, @as(B, @splat(false)));
    const z = @select(f32, flat, @as(V, @splat(0)), atan(@abs(y / x)));
    var result = @select(f32, m2, @select(f32, m1, (z - @as(V, @splat(pi_lo))) - @as(V, @splat(atan2_pi)), @as(V, @splat(atan2_pi)) - (z - @as(V, @splat(pi_lo)))), @select(f32, m1, -z, z));
    result = @select(f32, steep, @select(f32, m1, @as(V, @splat(-atan2_pi / 2)), @as(V, @splat(atan2_pi / 2))), result);
    return @select(f32, x_is_one, atan(y), result);
}

/// `std.math.atan` of f32, eight at a time, to the bit, for anything but
/// a NaN.
fn atan(x: @Vector(8, f32)) @Vector(8, f32) {
    const V = @Vector(8, f32);
    const U = @Vector(8, u32);
    const atanhi = [4]f32{ 4.6364760399e-01, 7.8539812565e-01, 9.8279368877e-01, 1.5707962513e+00 };
    const atanlo = [4]f32{ 5.0121582440e-09, 3.7748947079e-08, 3.4473217170e-08, 7.5497894159e-08 };
    const aT = [5]f32{ 3.3333328366e-01, -1.9999158382e-01, 1.4253635705e-01, -1.0648017377e-01, 6.1687607318e-02 };

    const hx: U = @bitCast(x);
    const ix = hx & @as(U, @splat(0x7fffffff));
    const negative = (hx >> @splat(31)) != @as(U, @splat(0));
    const huge = ix >= @as(U, @splat(0x4c80_0000));
    const tiny = ix < @as(U, @splat(0x39800000));
    const reduced = ix >= @as(U, @splat(0x3ee00000));
    const id0 = ix < @as(U, @splat(0x3f30_0000));
    const id1 = ix < @as(U, @splat(0x3f98_0000));
    const id2 = ix < @as(U, @splat(0x401c_0000));

    const ax = @abs(x);
    const num = @select(f32, id0, @as(V, @splat(2.0)) * ax - @as(V, @splat(1.0)), @select(f32, id1, ax - @as(V, @splat(1.0)), @select(f32, id2, ax - @as(V, @splat(1.5)), @as(V, @splat(-1.0)))));
    const den = @select(f32, id0, @as(V, @splat(2.0)) + ax, @select(f32, id1, ax + @as(V, @splat(1.0)), @select(f32, id2, @as(V, @splat(1.0)) + @as(V, @splat(1.5)) * ax, ax)));
    const x_ = @select(f32, reduced, num / den, x);
    const hi = @select(f32, id0, @as(V, @splat(atanhi[0])), @select(f32, id1, @as(V, @splat(atanhi[1])), @select(f32, id2, @as(V, @splat(atanhi[2])), @as(V, @splat(atanhi[3])))));
    const lo = @select(f32, id0, @as(V, @splat(atanlo[0])), @select(f32, id1, @as(V, @splat(atanlo[1])), @select(f32, id2, @as(V, @splat(atanlo[2])), @as(V, @splat(atanlo[3])))));

    const z = x_ * x_;
    const w = z * z;
    const s1 = z * (@as(V, @splat(aT[0])) + w * (@as(V, @splat(aT[2])) + w * @as(V, @splat(aT[4]))));
    const s2 = w * (@as(V, @splat(aT[1])) + w * @as(V, @splat(aT[3])));
    const r_reduced = hi - ((x_ * (s1 + s2) - lo) - x_);
    var result = @select(f32, reduced, @select(f32, negative, -r_reduced, r_reduced), x_ - x_ * (s1 + s2));
    result = @select(f32, tiny, x, result);
    const far: f32 = atanhi[3] + 0x1p-120;
    return @select(f32, huge, @select(f32, negative, @as(V, @splat(-far)), @as(V, @splat(far))), result);
}

/// The cosine and the sine of `x`, eight at a time. With `exact`, for
/// arguments past 9/4 pi and under 2^28 pi/2 - what a running phase sum
/// soon is - the steps of compiler-rt's `cosf` and `sinf` (musl's), to the
/// bit: the one reduction by pi/2, in f64, and the two kernels. Anything
/// else is `@cos` and `@sin`, a lane at a time.
fn sinCos(exact: bool, x: @Vector(8, f32)) [2]@Vector(8, f32) {
    const V = @Vector(8, f32);
    const U = @Vector(8, u32);
    const ix = @as(U, @bitCast(x)) & @as(U, @splat(0x7fffffff));
    const medium = (ix > @as(U, @splat(0x40e231d5))) & (ix < @as(U, @splat(0x4dc90fdb)));
    if (!exact or !@reduce(.Or, medium)) {
        var c: [8]f32 = undefined;
        var s: [8]f32 = undefined;
        const xa: [8]f32 = x;
        for (xa, &c, &s) |v, *co, *si| {
            co.* = @cos(v);
            si.* = @sin(v);
        }
        return .{ c, s };
    }
    const result = sinCosMedium(@select(f32, medium, x, @as(V, @splat(8))));
    if (@reduce(.And, medium)) return result;
    // The few lanes that are not - a phase near nothing, a bin past the
    // last - one at a time.
    var c: [8]f32 = result[0];
    var s: [8]f32 = result[1];
    const xa: [8]f32 = x;
    const ma: [8]bool = medium;
    for (xa, ma, &c, &s) |v, m, *co, *si| {
        if (m) continue;
        co.* = @cos(v);
        si.* = @sin(v);
    }
    return .{ c, s };
}

/// `sinCos` for lanes all past 9/4 pi and under 2^28 pi/2.
fn sinCosMedium(x: @Vector(8, f32)) [2]@Vector(8, f32) {
    const D = @Vector(8, f64);
    const I = @Vector(8, i32);
    const toint: D = @splat(1.5 / std.math.floatEps(f64));
    const pio4: D = @splat(0x1.921fb6p-1);
    const invpio2: D = @splat(6.36619772367581382433e-01);
    const pio2_1: D = @splat(1.57079631090164184570e+00);
    const pio2_1t: D = @splat(1.58932547735281966916e-08);
    const xd: D = @floatCast(x);
    var f = xd * invpio2 + toint - toint;
    var n: I = @intFromFloat(f);
    var y = xd - f * pio2_1 - f * pio2_1t;
    const under = y < -pio4;
    const over = y > pio4;
    const ones: D = @splat(1);
    f = @select(f64, under, f - ones, @select(f64, over, f + ones, f));
    n = @select(i32, under, n - @as(I, @splat(1)), @select(i32, over, n + @as(I, @splat(1)), n));
    y = @select(f64, under | over, xd - f * pio2_1 - f * pio2_1t, y);

    const s = sindf(y);
    const c = cosdf(y);
    const q = n & @as(I, @splat(3));
    const q0 = q == @as(I, @splat(0));
    const q1 = q == @as(I, @splat(1));
    const q2 = q == @as(I, @splat(2));
    const sin = @select(f32, q0, s, @select(f32, q1, c, @select(f32, q2, -s, -c)));
    const cos = @select(f32, q0, c, @select(f32, q1, -s, @select(f32, q2, -c, s)));
    return .{ cos, sin };
}

/// compiler-rt's `__sindf`, eight at a time.
fn sindf(x: @Vector(8, f64)) @Vector(8, f32) {
    const D = @Vector(8, f64);
    const S1: D = @splat(-0x15555554cbac77.0p-55);
    const S2: D = @splat(0x111110896efbb2.0p-59);
    const S3: D = @splat(-0x1a00f9e2cae774.0p-65);
    const S4: D = @splat(0x16cd878c3b46a7.0p-71);
    const z = x * x;
    const w = z * z;
    const r = S3 + z * S4;
    const s = z * x;
    return @floatCast((x + s * (S1 + z * S2)) + s * w * r);
}

/// compiler-rt's `__cosdf`, eight at a time.
fn cosdf(x: @Vector(8, f64)) @Vector(8, f32) {
    const D = @Vector(8, f64);
    const C0: D = @splat(-0x1ffffffd0c5e81.0p-54);
    const C1: D = @splat(0x155553e1053a42.0p-57);
    const C2: D = @splat(-0x16c087e80f1e27.0p-62);
    const C3: D = @splat(0x199342e0ee5069.0p-68);
    const z = x * x;
    const w = z * z;
    const r = C2 + z * C3;
    return @floatCast(((@as(D, @splat(1.0)) + z * C0) + w * C1) + (w * z) * r);
}

/// Whether `sinCos` gives what `@cos` and `@sin` give here, on a spread of
/// running phases: the same steps give the same bits on every one, other
/// steps soon part from them on a few.
fn trigMatches() bool {
    var state: u32 = 0x9E3779B9;
    for (0..64) |_| {
        var lanes: [8]f32 = undefined;
        for (&lanes) |*lane| {
            state = state *% 1664525 +% 1013904223;
            // 2^3 to 2^26: past 9/4 pi, and well under 2^28 pi/2.
            const exponent: u32 = 130 + (state >> 8) % 24;
            lane.* = @bitCast((exponent << 23) | (state & 0x7fffff) ^ (state << 31));
        }
        // Through memory, so the reference is the run-time `@sin`.
        var slot = lanes;
        const probe = @as(*volatile [8]f32, &slot).*;
        const got = sinCos(true, probe);
        const cos: [8]f32 = got[0];
        const sin: [8]f32 = got[1];
        for (probe, cos, sin) |v, co, si| {
            if (@as(u32, @bitCast(co)) != @as(u32, @bitCast(@cos(v))) or @as(u32, @bitCast(si)) != @as(u32, @bitCast(@sin(v)))) return false;
        }
    }
    return true;
}

/// Where the FFT's first step, the bit-reversed reordering, puts each of
/// its 1024 places.
const bit_reverse: [fft_size]u16 = blk: {
    @setEvalBranchQuota(4 * fft_size);
    var table: [fft_size]u16 = undefined;
    for (&table, 0..) |*entry, i| entry.* = @bitReverse(@as(u10, @intCast(i)));
    break :blk table;
};

/// The pairs of places the reordering swaps, each once.
const bit_reverse_swaps = blk: {
    @setEvalBranchQuota(8 * fft_size);
    var count: usize = 0;
    for (0..fft_size) |i| {
        if (i < bit_reverse[i]) count += 1;
    }
    var pairs: [count][2]u16 = undefined;
    var at: usize = 0;
    for (0..fft_size) |i| {
        if (i < bit_reverse[i]) {
            pairs[at] = .{ @intCast(i), bit_reverse[i] };
            at += 1;
        }
    }
    break :blk pairs;
};

/// Stephan M. Bernsee's `smbPitchShift` 1.2, carried over to Zig, for one
/// channel: a short-time Fourier transform of 1024 samples with four-fold
/// overlap, its bins moved up or down by the factor, and put back together.
/// Its notice, as the licence asks of every copy of the source:
///
///     COPYRIGHT 1999-2015 Stephan M. Bernsee <s.bernsee [AT] zynaptiq [DOT] com>
///
///                         The Wide Open License (WOL)
///
///     Permission to use, copy, modify, distribute and sell this software and its
///     documentation for any purpose is hereby granted without fee, provided that
///     the above copyright notice and this license appear in all source copies.
///     THIS SOFTWARE IS PROVIDED "AS IS" WITHOUT EXPRESS OR IMPLIED WARRANTY OF
///     ANY KIND. See http://www.dspguru.com/wol.htm for more information.
///
/// The arithmetic is the original's, operation for operation: its FFT, a
/// radix-2 one, runs the same butterflies on the same factors, only with
/// the real and the imaginary parts apart and eight butterflies at a time,
/// so what comes out is what the original gives, to the bit.
const Shifter = struct {
    const size = 1024;
    const oversampling = 4;
    const half = size / 2;
    const step = size / oversampling;
    const latency = size - step;
    const expected: f32 = 2 * pi * @as(f32, step) / @as(f32, size);
    const lanes = 8;
    const bins = (half + 1 + lanes - 1) / lanes * lanes;

    window: [size]f32,
    in_fifo: [size]f32 = @splat(0),
    out_fifo: [size]f32 = @splat(0),
    /// The transform's buffer, real and imaginary parts apart.
    work_re: [size]f32 = @splat(0),
    work_im: [size]f32 = @splat(0),
    // A bin a place, `half + 1` of them, and a few more past the last that
    // nothing reads, so the bins go eight at a time.
    last_phase: [bins]f32 = @splat(0),
    sum_phase: [bins]f32 = @splat(0),
    output: [2 * size]f32 = @splat(0),
    analysis_frequency: [bins]f32 = @splat(0),
    analysis_magnitude: [bins]f32 = @splat(0),
    synthesis_frequency: [bins]f32 = @splat(0),
    synthesis_magnitude: [bins]f32 = @splat(0),
    rover: u32 = 0,

    const init: Shifter = .{ .window = blk: {
        @setEvalBranchQuota(20000);
        var window: [size]f32 = undefined;
        for (&window, 0..) |*w, k| w.* = 0.5 * (1 + @cos(2 * pi * @as(f32, @floatFromInt(k)) / @as(f32, size)));
        break :blk window;
    } };

    fn process(self: *Shifter, twiddles: *const Twiddles, shift: f32, count: u32, sample_rate: u32, in: []const f32, out: []f32) void {
        const per_bin = @as(f32, @floatFromInt(sample_rate)) / @as(f32, size);
        if (self.rover == 0) self.rover = latency;
        for (0..count) |i| {
            self.in_fifo[self.rover] = in[i];
            out[i] = self.out_fifo[self.rover - latency];
            self.rover += 1;
            if (self.rover < size) continue;
            self.rover = latency;
            self.hop(twiddles, shift, per_bin);
        }
    }

    /// One frame of the transform: analysis, the bins moved, synthesis.
    fn hop(self: *Shifter, twiddles: *const Twiddles, shift: f32, per_bin: f32) void {
        const V = @Vector(lanes, f32);
        const I = @Vector(lanes, i32);
        const pi_v: V = @splat(pi);
        const expected_v: V = @splat(expected);
        const per_bin_v: V = @splat(per_bin);
        const zero: V = @splat(0);

        // Analysis: windowed, straight into the bit-reversed order the
        // transform starts from.
        for (0..size) |k| self.work_re[bit_reverse[k]] = self.in_fifo[k] * self.window[k];
        @memset(&self.work_im, 0);
        butterflies(false, &self.work_re, &self.work_im, twiddles);
        var k: usize = 0;
        while (k < bins) : (k += lanes) {
            const re: V = self.work_re[k..][0..lanes].*;
            const im: V = self.work_im[k..][0..lanes].*;
            const kf: V = binIndices(k);
            const magnitude = @as(V, @splat(2)) * @sqrt(re * re + im * im);
            const sign = @select(f32, im > zero, @as(V, @splat(1)), @as(V, @splat(-1)));
            const phase = @select(f32, im == zero, zero, @select(f32, re == zero, sign * pi_v / @as(V, @splat(2)), atan2(im, re)));
            var tmp = phase - self.last_phase[k..][0..lanes].*;
            self.last_phase[k..][0..lanes].* = phase;
            tmp -= kf * expected_v;
            var qpd: I = @intFromFloat(tmp / pi_v);
            const odd = qpd & @as(I, @splat(1));
            qpd = @select(i32, qpd >= @as(I, @splat(0)), qpd + odd, qpd - odd);
            tmp -= pi_v * @as(V, @floatFromInt(qpd));
            tmp = @as(V, @splat(oversampling)) * tmp / @as(V, @splat(2 * pi));
            tmp = kf * per_bin_v + tmp * per_bin_v;
            self.analysis_magnitude[k..][0..lanes].* = magnitude;
            self.analysis_frequency[k..][0..lanes].* = tmp;
        }

        // The bins moved: in order, one at a time, as several may land on
        // one and their magnitudes add up in that order.
        @memset(&self.synthesis_magnitude, 0);
        for (0..half + 1) |bin| {
            const index: u32 = @intFromFloat(@as(f32, @floatFromInt(bin)) * shift);
            if (index > half) break;
            self.synthesis_magnitude[index] += self.analysis_magnitude[bin];
            self.synthesis_frequency[index] = self.analysis_frequency[bin] * shift;
        }

        // Synthesis. The bins past the middle are left as the analysis left
        // them, as the original leaves them: only `half + 1` are written.
        k = 0;
        while (k < bins) : (k += lanes) {
            const kf: V = binIndices(k);
            var tmp: V = self.synthesis_frequency[k..][0..lanes].*;
            tmp -= kf * per_bin_v;
            tmp /= per_bin_v;
            tmp = @as(V, @splat(2 * pi)) * tmp / @as(V, @splat(oversampling));
            tmp += kf * expected_v;
            const phase = self.sum_phase[k..][0..lanes].* + tmp;
            self.sum_phase[k..][0..lanes].* = phase;
            const magnitude: V = self.synthesis_magnitude[k..][0..lanes].*;
            const cos_sin = sinCos(twiddles.exact_trig, phase);
            const re = magnitude * cos_sin[0];
            const im = magnitude * cos_sin[1];
            const take = @min(lanes, half + 1 - k);
            const re_a: [lanes]f32 = re;
            const im_a: [lanes]f32 = im;
            @memcpy(self.work_re[k..][0..take], re_a[0..take]);
            @memcpy(self.work_im[k..][0..take], im_a[0..take]);
        }
        for (bit_reverse_swaps) |pair| {
            std.mem.swap(f32, &self.work_re[pair[0]], &self.work_re[pair[1]]);
            std.mem.swap(f32, &self.work_im[pair[0]], &self.work_im[pair[1]]);
        }
        butterflies(true, &self.work_re, &self.work_im, twiddles);
        const scale: V = @splat(half * oversampling);
        const two: V = @splat(2);
        k = 0;
        while (k < size) : (k += lanes) {
            const w: V = self.window[k..][0..lanes].*;
            const re: V = self.work_re[k..][0..lanes].*;
            const sum: V = self.output[k..][0..lanes].*;
            self.output[k..][0..lanes].* = sum + two * w * re / scale;
        }
        @memcpy(self.out_fifo[0..step], self.output[0..step]);
        @memmove(self.output[0 .. 2 * size - step], self.output[step .. 2 * size]);
        @memset(self.output[size..], 0);
        @memmove(self.in_fifo[0..latency], self.in_fifo[step..size]);
    }

    /// `k, k + 1, ...` as floats.
    fn binIndices(k: usize) @Vector(lanes, f32) {
        const base: @Vector(lanes, u32) = @splat(@intCast(k));
        return @floatFromInt(base + std.simd.iota(u32, lanes));
    }

    /// The transform's butterflies on data already in bit-reversed order,
    /// forward or back: the original's radix-2 stages, each butterfly
    /// `a + b*u`, `a - b*u`, with `b*u` worked out as `Complex.mul` works it
    /// out. Where `u` is 1, `b*u` is `b` itself - the same number, at most
    /// a zero of the other sign, which nothing after tells apart.
    fn butterflies(comptime inverse: bool, re: *[size]f32, im: *[size]f32, twiddles: *const Twiddles) void {
        const tw_re = &twiddles.re;
        const tw_im = if (inverse) &twiddles.inverse_im else &twiddles.forward_im;

        // Span 2, then 4: their factors are 1 and one other.
        var g: usize = 0;
        while (g < size) : (g += 2) {
            const ar = re[g];
            const ai = im[g];
            const br = re[g + 1];
            const bi = im[g + 1];
            re[g + 1] = ar - br;
            im[g + 1] = ai - bi;
            re[g] = ar + br;
            im[g] = ai + bi;
        }
        const ur = tw_re[3];
        const ui = tw_im[3];
        g = 0;
        while (g < size) : (g += 4) {
            {
                const ar = re[g];
                const ai = im[g];
                const br = re[g + 2];
                const bi = im[g + 2];
                re[g + 2] = ar - br;
                im[g + 2] = ai - bi;
                re[g] = ar + br;
                im[g] = ai + bi;
            }
            {
                const ar = re[g + 1];
                const ai = im[g + 1];
                const br = re[g + 3];
                const bi = im[g + 3];
                const tr = br * ur - bi * ui;
                const ti = br * ui + bi * ur;
                re[g + 3] = ar - tr;
                im[g + 3] = ai - ti;
                re[g + 1] = ar + tr;
                im[g + 1] = ai + ti;
            }
        }
        // Span 8 four at a time, and the rest eight at a time.
        stage(4, 4, re, im, tw_re, tw_im);
        inline for (.{ 8, 16, 32, 64, 128, 256, 512 }) |h| stage(8, h, re, im, tw_re, tw_im);
    }

    inline fn stage(comptime width: usize, comptime h: usize, re: *[size]f32, im: *[size]f32, tw_re: *const [size]f32, tw_im: *const [size]f32) void {
        const V = @Vector(width, f32);
        var g: usize = 0;
        while (g < size) : (g += 2 * h) {
            var j: usize = 0;
            while (j < h) : (j += width) {
                const a = g + j;
                const b = a + h;
                const ur: V = tw_re[h + j ..][0..width].*;
                const ui: V = tw_im[h + j ..][0..width].*;
                const ar: V = re[a..][0..width].*;
                const ai: V = im[a..][0..width].*;
                const br: V = re[b..][0..width].*;
                const bi: V = im[b..][0..width].*;
                const tr = br * ur - bi * ui;
                const ti = br * ui + bi * ur;
                re[b..][0..width].* = ar - tr;
                im[b..][0..width].* = ai - ti;
                re[a..][0..width].* = ar + tr;
                im[a..][0..width].* = ai + ti;
            }
        }
    }
};

const testing = std.testing;

test "the vocoder's atan2 is std.math.atan2, to the bit" {
    var prng = std.Random.DefaultPrng.init(0x5eed);
    const random = prng.random();
    const edges = [_]f32{ 0, -0.0, 1, -1, std.math.inf(f32), -std.math.inf(f32), 1e-30, -3e38, std.math.floatMin(f32), 1.0e-45 };
    for (0..1 << 15) |_| {
        var y: [8]f32 = undefined;
        var x: [8]f32 = undefined;
        for (&y, &x) |*a, *b| {
            // Every exponent a running transform gives, and far past them.
            a.* = @bitCast(@as(u32, 60 + random.uintLessThan(u32, 140)) << 23 | (random.int(u32) & 0x807fffff));
            b.* = @bitCast(@as(u32, 60 + random.uintLessThan(u32, 140)) << 23 | (random.int(u32) & 0x807fffff));
            if (random.uintLessThan(u32, 16) == 0) a.* = edges[random.uintLessThan(usize, edges.len)];
            if (random.uintLessThan(u32, 16) == 0) b.* = edges[random.uintLessThan(usize, edges.len)];
        }
        const got: [8]f32 = atan2(y, x);
        for (got, y, x) |g, a, b| try testing.expectEqual(@as(u32, @bitCast(std.math.atan2(a, b))), @as(u32, @bitCast(g)));
    }
}

test "the vocoder's sine and cosine are @sin and @cos, to the bit" {
    const exact = trigMatches();
    var prng = std.Random.DefaultPrng.init(0x7215);
    const random = prng.random();
    for (0..1 << 15) |round| {
        var x: [8]f32 = undefined;
        for (&x) |*a| {
            // Mostly the running phases it takes eight at a time, and now
            // and then one that is not.
            const exponent: u32 = if (round % 4 == 0) 100 + random.uintLessThan(u32, 60) else 130 + random.uintLessThan(u32, 25);
            a.* = @bitCast(exponent << 23 | (random.int(u32) & 0x807fffff));
        }
        const got = sinCos(exact, x);
        const cos: [8]f32 = got[0];
        const sin: [8]f32 = got[1];
        for (x, cos, sin) |v, c, s| {
            try testing.expectEqual(@as(u32, @bitCast(@cos(v))), @as(u32, @bitCast(c)));
            try testing.expectEqual(@as(u32, @bitCast(@sin(v))), @as(u32, @bitCast(s)));
        }
    }
}

/// The shifter as Bernsee's code has it, for the test below: one complex
/// buffer, the textbook FFT with its factors worked out as it goes, and
/// every bin on its own.
const ReferenceShifter = struct {
    const size = Shifter.size;
    const half = Shifter.half;
    const step = Shifter.step;
    const latency = Shifter.latency;
    const oversampling = Shifter.oversampling;
    const expected = Shifter.expected;

    in_fifo: [size]f32 = @splat(0),
    out_fifo: [size]f32 = @splat(0),
    work: [size]Complex = @splat(.{}),
    last_phase: [half + 1]f32 = @splat(0),
    sum_phase: [half + 1]f32 = @splat(0),
    output: [2 * size]f32 = @splat(0),
    analysis_frequency: [half + 1]f32 = @splat(0),
    analysis_magnitude: [half + 1]f32 = @splat(0),
    synthesis_frequency: [half + 1]f32 = @splat(0),
    synthesis_magnitude: [half + 1]f32 = @splat(0),
    rover: u32 = 0,

    fn process(self: *ReferenceShifter, shift: f32, sample_rate: u32, in: []const f32, out: []f32) void {
        const window = Shifter.init.window;
        const per_bin = @as(f32, @floatFromInt(sample_rate)) / @as(f32, size);
        if (self.rover == 0) self.rover = latency;
        for (in, out) |sample, *result| {
            self.in_fifo[self.rover] = sample;
            result.* = self.out_fifo[self.rover - latency];
            self.rover += 1;
            if (self.rover < size) continue;
            self.rover = latency;
            for (&self.work, self.in_fifo, window) |*bin, s, w| bin.* = .{ .re = s * w };
            fft(-1, &self.work);
            for (0..half + 1) |k| {
                const current = self.work[k];
                const magnitude = 2 * @sqrt(current.re * current.re + current.im * current.im);
                const sign: f32 = if (current.im > 0) 1 else -1;
                const phase: f32 = if (current.im == 0) 0 else if (current.re == 0) sign * pi / 2 else std.math.atan2(current.im, current.re);
                var tmp = phase - self.last_phase[k];
                self.last_phase[k] = phase;
                tmp -= @as(f32, @floatFromInt(k)) * expected;
                var qpd: i32 = @intFromFloat(tmp / pi);
                if (qpd >= 0) qpd += qpd & 1 else qpd -= qpd & 1;
                tmp -= pi * @as(f32, @floatFromInt(qpd));
                tmp = oversampling * tmp / (2 * pi);
                tmp = @as(f32, @floatFromInt(k)) * per_bin + tmp * per_bin;
                self.analysis_magnitude[k] = magnitude;
                self.analysis_frequency[k] = tmp;
            }
            @memset(&self.synthesis_magnitude, 0);
            for (0..half + 1) |k| {
                const index: u32 = @intFromFloat(@as(f32, @floatFromInt(k)) * shift);
                if (index > half) break;
                self.synthesis_magnitude[index] += self.analysis_magnitude[k];
                self.synthesis_frequency[index] = self.analysis_frequency[k] * shift;
            }
            for (0..half + 1) |k| {
                var tmp = self.synthesis_frequency[k];
                tmp -= @as(f32, @floatFromInt(k)) * per_bin;
                tmp /= per_bin;
                tmp = 2 * pi * tmp / oversampling;
                tmp += @as(f32, @floatFromInt(k)) * expected;
                self.sum_phase[k] += tmp;
                const phase = self.sum_phase[k];
                const magnitude = self.synthesis_magnitude[k];
                self.work[k] = .{ .re = magnitude * @cos(phase), .im = magnitude * @sin(phase) };
            }
            fft(1, &self.work);
            for (0..size) |k| self.output[k] += 2 * window[k] * self.work[k].re / (half * oversampling);
            @memcpy(self.out_fifo[0..step], self.output[0..step]);
            @memmove(self.output[0 .. 2 * size - step], self.output[step .. 2 * size]);
            @memset(self.output[size..], 0);
            @memmove(self.in_fifo[0..latency], self.in_fifo[step..size]);
        }
    }

    fn fft(comptime sign: f32, buffer: *[size]Complex) void {
        for (1..size - 1) |i| {
            var j: usize = 0;
            var bit: usize = 1;
            while (bit < size) : (bit <<= 1) {
                if (i & bit != 0) j += 1;
                j <<= 1;
            }
            j >>= 1;
            if (i < j) std.mem.swap(Complex, &buffer[i], &buffer[j]);
        }
        var stride: usize = 2;
        var i: usize = 1;
        while (i < size) : ({
            i <<= 1;
            stride <<= 1;
        }) {
            const stride2 = stride >> 1;
            // Through memory, as `Twiddles.init` does: the run-time sine.
            var arg_slot: f32 = pi / @as(f32, @floatFromInt(stride2));
            const arg = @as(*volatile f32, &arg_slot).*;
            const w: Complex = .{ .re = @cos(arg), .im = @sin(arg) * sign };
            var u: Complex = .{ .re = 1 };
            for (0..stride2) |j| {
                var k = j;
                while (k < size) : (k += stride) {
                    const temp = buffer[k + stride2].mul(u);
                    buffer[k + stride2] = .{ .re = buffer[k].re - temp.re, .im = buffer[k].im - temp.im };
                    buffer[k] = .{ .re = buffer[k].re + temp.re, .im = buffer[k].im + temp.im };
                }
                u = u.mul(w);
            }
        }
    }
};

test "the shifter is Bernsee's, to the bit: pitches down and up, a tone and noise, a long run" {
    var twiddles: Twiddles = undefined;
    twiddles.init();
    var prng = std.Random.DefaultPrng.init(0xb0c0de);
    const random = prng.random();
    for ([_]f32{ 0.5, 0.8, 1.25, 2.0 }) |shift| {
        const shifter = try testing.allocator.create(Shifter);
        defer testing.allocator.destroy(shifter);
        shifter.* = .init;
        const reference = try testing.allocator.create(ReferenceShifter);
        defer testing.allocator.destroy(reference);
        reference.* = .{};
        var in: [1000]f32 = undefined;
        var got: [1000]f32 = undefined;
        var want: [1000]f32 = undefined;
        var t: f32 = 0;
        // 48 blocks: past a hundred and eighty hops, phases well past the
        // range the sine takes eight at a time.
        for (0..48) |_| {
            for (&in) |*sample| {
                sample.* = 0.4 * @sin(t) + 0.2 * @sin(t * 13.7) + (random.float(f32) - 0.5) * 0.1;
                t += 0.0577;
            }
            shifter.process(&twiddles, shift, in.len, 48000, &in, &got);
            reference.process(shift, 48000, &in, &want);
            try testing.expectEqualSlices(u32, @ptrCast(&want), @ptrCast(&got));
        }
    }
}
