// SPDX-License-Identifier: CC0-1.0

//! Where streams and other buses mix together, through its processors, into
//! another bus or as the master. A stream at another rate or speed is
//! resampled to the output's, and one with other channels mixed up or down
//! to them.

const std = @import("std");
const Allocator = std.mem.Allocator;

const Stream = @import("Stream.zig");
const Processor = @import("effects.zig").Processor;

const Bus = @This();

output: ?*Bus = null,
input_buses: std.ArrayList(*Bus) = .empty,
input_streams: std.ArrayList(*Stream) = .empty,
processors: std.ArrayList(*Processor) = .empty,

resample_buffer: std.ArrayList(f32) = .empty,
mix_buffer: std.ArrayList(f32) = .empty,
buffer: std.ArrayList(f32) = .empty,

pub fn create(gpa: Allocator) Allocator.Error!*Bus {
    const self = try gpa.create(Bus);
    self.* = .{};
    return self;
}

/// Taken out of what it feeds, and let go of by what feeds it.
pub fn destroy(self: *Bus, gpa: Allocator) void {
    if (self.output) |output| output.removeInputBus(self);
    for (self.input_buses.items) |bus| bus.output = null;
    for (self.input_streams.items) |stream| stream.output = null;
    for (self.processors.items) |processor| processor.bus = null;
    self.input_buses.deinit(gpa);
    self.input_streams.deinit(gpa);
    self.processors.deinit(gpa);
    self.resample_buffer.deinit(gpa);
    self.mix_buffer.deinit(gpa);
    self.buffer.deinit(gpa);
    gpa.destroy(self);
}

pub fn setOutput(self: *Bus, gpa: Allocator, output: ?*Bus) Allocator.Error!void {
    if (self.output) |old| old.removeInputBus(self);
    self.output = output;
    if (output) |new| try addUnique(*Bus, gpa, &new.input_buses, self);
}

pub fn addProcessor(self: *Bus, gpa: Allocator, processor: *Processor) Allocator.Error!void {
    if (std.mem.findScalar(*Processor, self.processors.items, processor) != null) return;
    try self.processors.ensureUnusedCapacity(gpa, 1);
    if (processor.bus) |old| old.removeProcessor(processor);
    processor.bus = self;
    self.processors.appendAssumeCapacity(processor);
}

pub fn removeProcessor(self: *Bus, processor: *Processor) void {
    const at = std.mem.findScalar(*Processor, self.processors.items, processor) orelse return;
    processor.bus = null;
    _ = self.processors.orderedRemove(at);
}

pub fn addInputStream(self: *Bus, gpa: Allocator, stream: *Stream) Allocator.Error!void {
    try addUnique(*Stream, gpa, &self.input_streams, stream);
}

pub fn removeInputStream(self: *Bus, stream: *Stream) void {
    const at = std.mem.findScalar(*Stream, self.input_streams.items, stream) orelse return;
    _ = self.input_streams.orderedRemove(at);
}

fn removeInputBus(self: *Bus, bus: *Bus) void {
    const at = std.mem.findScalar(*Bus, self.input_buses.items, bus) orelse return;
    _ = self.input_buses.orderedRemove(at);
}

fn addUnique(comptime T: type, gpa: Allocator, list: *std.ArrayList(T), item: T) Allocator.Error!void {
    if (std.mem.findScalar(T, list.items, item) == null) try list.append(gpa, item);
}

/// `frames` of `channels` at `sample_rate` into `samples`, planar by
/// channel: every bus feeding this one, every stream that plays, then the
/// processors.
pub fn generate(self: *Bus, gpa: Allocator, frames: u32, channels: u32, sample_rate: u32, samples: *std.ArrayList(f32)) Allocator.Error!void {
    try samples.resize(gpa, @as(usize, frames) * channels);
    @memset(samples.items, 0);

    for (self.input_buses.items) |bus| {
        // A voice's bus - one stream, and a gain and a pan - straight into
        // this one's samples, in one pass rather than five.
        if (try bus.addSimple(gpa, frames, channels, sample_rate, samples.items, &self.buffer)) continue;
        try bus.generate(gpa, frames, channels, sample_rate, &self.buffer);
        add(samples.items, self.buffer.items);
    }

    for (self.input_streams.items) |stream| {
        if (!stream.playing) continue;
        const mixed = try self.streamSamples(gpa, stream, sourceFrames(stream, frames, sample_rate), frames, channels, &self.buffer);
        add(samples.items, mixed);
    }

    for (self.processors.items) |processor| {
        if (processor.enabled) processor.process(gpa, frames, channels, sample_rate, samples.items);
    }
}

/// What `stream` plays over `frames` of the output - `source_frames` of
/// its own - in `channels`: resampled and mixed up or down as need be, in
/// one of this bus's buffers or `converted`.
fn streamSamples(self: *Bus, gpa: Allocator, stream: *Stream, source_frames: u32, frames: u32, channels: u32, converted: *std.ArrayList(f32)) Allocator.Error![]const f32 {
    const source_channels = stream.data.channels;
    if (source_frames != frames) {
        try stream.generate(gpa, source_frames, &self.resample_buffer);
        try resample(gpa, source_channels, source_frames, self.resample_buffer.items, frames, &self.mix_buffer);
    } else try stream.generate(gpa, frames, &self.mix_buffer);

    if (source_channels == channels) return self.mix_buffer.items;
    try convert(gpa, frames, source_channels, self.mix_buffer.items, channels, converted);
    return converted.items;
}

/// How many of the clip's frames these are: its rate against the output's,
/// times the voice's speed, and what the last mix owed carried over, so a
/// rate that is no whole number of frames a mix keeps its time.
fn sourceFrames(stream: *Stream, frames: u32, sample_rate: u32) u32 {
    const exact = @as(f64, @floatFromInt(frames)) * @as(f64, @floatFromInt(stream.data.sample_rate)) * @as(f64, stream.speed) / @as(f64, @floatFromInt(sample_rate)) + stream.carry;
    const source_frames: u32 = @intFromFloat(@max(exact, 1));
    stream.carry = std.math.clamp(exact - @as(f64, @floatFromInt(source_frames)), -1, 1);
    return source_frames;
}

fn add(samples: []f32, added: []const f32) void {
    for (samples, added) |*sample, a| sample.* += a;
}

/// The most processors `addSimple` takes on a bus.
const simple_factors = 4;

/// This bus's samples added to `into` with nothing in between, when all it
/// is is one stream through processors that only scale each channel - a
/// gain, a pan, a pitch left at 1 - which is a voice's bus: each sample
/// times each factor in the processors' order, then added, exactly as
/// `generate` and the adding after it would have it, without the five
/// passes over a buffer of its own. False, and nothing done, for any other
/// bus. `scratch` is the caller's, for mixing the stream's channels up or
/// down.
fn addSimple(self: *Bus, gpa: Allocator, frames: u32, channels: u32, sample_rate: u32, into: []f32, scratch: *std.ArrayList(f32)) Allocator.Error!bool {
    if (self.input_buses.items.len != 0 or self.input_streams.items.len != 1) return false;
    if (channels > 8 or self.processors.items.len > simple_factors) return false;
    // Each channel's factors, in order.
    var factors: [8][simple_factors]f32 = undefined;
    var count: usize = 0;
    for (self.processors.items) |processor| {
        if (!processor.enabled) continue;
        switch (processor.kind) {
            .gain => |gain| {
                for (0..channels) |channel| factors[channel][count] = gain;
                count += 1;
            },
            .pan => |pan| {
                if (channels != 2) continue;
                factors[0][count] = if (pan <= 0) 1 else 1 - pan;
                factors[1][count] = if (pan >= 0) 1 else 1 + pan;
                count += 1;
            },
            .pitch => |pitch| if (pitch.pitch != 1) return false,
        }
    }
    // A factor that is no number, or none that is finite, would make
    // something of the silence a stopped stream leaves.
    for (factors[0..channels]) |channel_factors| {
        for (channel_factors[0..count]) |factor| if (!std.math.isFinite(factor)) return false;
    }

    const stream = self.input_streams.items[0];
    // Silence, which scaled and added changes nothing.
    if (!stream.playing) return true;

    const source_channels = stream.data.channels;
    const n: usize = frames;
    const source_frames = sourceFrames(stream, frames, sample_rate);
    const mono_on_two = source_channels == 1 and channels == 2;
    // Samples in memory in the output's channels or mono on two: read where
    // they are, not copied first - and resampled from there, at another
    // rate or speed.
    if (source_channels == channels or mono_on_two) {
        if (stream.takeInPlace(source_frames)) |in_place| {
            const read_channels = if (mono_on_two) 1 else channels;
            var source = in_place.samples;
            var stride = in_place.stride;
            if (source_frames != frames) {
                try resampleStrided(gpa, read_channels, source_frames, source, stride, frames, &self.mix_buffer);
                source = self.mix_buffer.items;
                stride = n;
            }
            for (0..channels) |channel| {
                const from = if (mono_on_two) 0 else channel;
                scaleAdd(into[channel * n ..][0..n], source[from * stride ..][0..n], factors[channel][0..count]);
            }
            return true;
        }
    }
    // Mono on two channels: the one channel read twice, not copied to two.
    const mixed = try self.streamSamples(gpa, stream, source_frames, frames, if (mono_on_two) 1 else channels, scratch);
    for (0..channels) |channel| {
        const from = if (mono_on_two) 0 else channel;
        scaleAdd(into[channel * n ..][0..n], mixed[from * n ..][0..n], factors[channel][0..count]);
    }
    return true;
}

/// `into[i] += source[i] * factors[0] * factors[1] ...`, multiplied in that
/// order.
fn scaleAdd(into: []f32, source: []const f32, factors: []const f32) void {
    switch (factors.len) {
        inline 0...simple_factors => |count| {
            const lanes = 8;
            const V = @Vector(lanes, f32);
            var splats: [count]V = undefined;
            inline for (&splats, 0..) |*splat, k| splat.* = @splat(factors[k]);
            var i: usize = 0;
            while (i + lanes <= into.len) : (i += lanes) {
                var v: V = source[i..][0..lanes].*;
                inline for (splats) |factor| v *= factor;
                const sum: V = into[i..][0..lanes].*;
                into[i..][0..lanes].* = sum + v;
            }
            while (i < into.len) : (i += 1) {
                var v = source[i];
                inline for (0..count) |k| v *= factors[k];
                into[i] += v;
            }
        },
        else => unreachable,
    }
}

/// `source_frames` of each channel laid over `frames`, by straight lines
/// between neighbours, the last frame on the last.
fn resample(gpa: Allocator, channels: u32, source_frames: u32, source: []const f32, frames: u32, samples: *std.ArrayList(f32)) Allocator.Error!void {
    try samples.resize(gpa, @as(usize, frames) * channels);
    if (source_frames == frames) return @memcpy(samples.items, source);
    return resampleStrided(gpa, channels, source_frames, source, source_frames, frames, samples);
}

/// `resample`, channel `c` of the source at `source[c * stride ..]`.
fn resampleStrided(gpa: Allocator, channels: u32, source_frames: u32, source: []const f32, stride: usize, frames: u32, samples: *std.ArrayList(f32)) Allocator.Error!void {
    try samples.resize(gpa, @as(usize, frames) * channels);
    if (source_frames < 2 or frames < 2) {
        // Too few on either side to lay one across the other: the last of
        // the source held.
        @memset(samples.items, 0);
        if (source_frames == 0) return;
        for (0..channels) |channel| @memset(samples.items[channel * frames ..][0..frames], source[channel * stride + source_frames - 1]);
        return;
    }
    // Each frame's place worked out on its own, not added up: a sum drifts,
    // and past the source's last pair.
    const scale = @as(f64, @floatFromInt(source_frames - 1)) / @as(f64, @floatFromInt(frames - 1));
    // A run of frames at a time: where each falls in the source worked out
    // once, then each channel laid over them.
    const run = 64;
    const lanes = 8;
    const D = @Vector(lanes, f64);
    const U = @Vector(lanes, u32);
    const V = @Vector(lanes, f32);
    const last_pair: U = @splat(source_frames - 2);
    var currents: [run]u32 = undefined;
    var fractions: [run]f32 = undefined;
    var start: u32 = 0;
    while (start < frames - 1) : (start += run) {
        const count = @min(run, frames - 1 - start);
        var at: u32 = 0;
        while (at < count) : (at += lanes) {
            const frame = @as(U, @splat(start + at)) + std.simd.iota(u32, lanes);
            const position = @as(D, @floatFromInt(frame)) * @as(D, @splat(scale));
            // Lanes past the run's end are worked out and not used: kept
            // in range, so the conversion has a number to convert.
            const current: U = @min(@as(U, @intFromFloat(@min(position, @as(D, @splat(@floatFromInt(source_frames)))))), last_pair);
            currents[at..][0..lanes].* = current;
            fractions[at..][0..lanes].* = @as(V, @floatCast(position - @as(D, @floatFromInt(current))));
        }
        for (0..channels) |channel| {
            const from = source[channel * stride ..];
            const to = samples.items[channel * frames + start ..][0..count];
            for (to, currents[0..count], fractions[0..count]) |*sample, current, fraction| {
                sample.* = from[current] + (from[current + 1] - from[current]) * fraction;
            }
        }
    }
    // The last frame takes the source's last directly: the loop above
    // only ever comes up to it.
    for (0..channels) |channel| samples.items[channel * frames + frames - 1] = source[channel * stride + source_frames - 1];
}

/// `source_channels` mixed up or down to `channels`: mono, stereo,
/// quadraphonic and 5.1, the centre and the surrounds a little under the
/// fronts.
fn convert(gpa: Allocator, frames: u32, source_channels: u32, source: []const f32, channels: u32, samples: *std.ArrayList(f32)) Allocator.Error!void {
    try samples.resize(gpa, @as(usize, frames) * channels);
    if (source_channels == channels) return @memcpy(samples.items, source);
    @memset(samples.items, 0);
    const n = frames;
    const s = source;
    const out = samples.items;
    for (0..n) |f| {
        switch (source_channels) {
            1 => switch (channels) {
                2, 4 => {
                    out[0 * n + f] = s[f];
                    out[1 * n + f] = s[f];
                },
                6 => out[2 * n + f] = s[f],
                else => {},
            },
            2 => switch (channels) {
                1 => out[f] = (s[0 * n + f] + s[1 * n + f]) * 0.5,
                4, 6 => {
                    out[0 * n + f] = s[0 * n + f];
                    out[1 * n + f] = s[1 * n + f];
                },
                else => {},
            },
            4 => switch (channels) {
                1 => out[f] = (s[0 * n + f] + s[1 * n + f] + s[2 * n + f] + s[3 * n + f]) * 0.25,
                2 => {
                    out[0 * n + f] = (s[0 * n + f] + s[2 * n + f]) * 0.5;
                    out[1 * n + f] = (s[1 * n + f] + s[3 * n + f]) * 0.5;
                },
                6 => {
                    out[0 * n + f] = s[0 * n + f];
                    out[1 * n + f] = s[1 * n + f];
                    out[4 * n + f] = s[2 * n + f];
                    out[5 * n + f] = s[3 * n + f];
                },
                else => {},
            },
            6 => switch (channels) {
                1 => out[f] = (s[0 * n + f] + s[1 * n + f]) * 0.7071 + s[2 * n + f] + (s[4 * n + f] + s[5 * n + f]) * 0.5,
                2 => {
                    out[0 * n + f] = s[0 * n + f] + (s[2 * n + f] + s[4 * n + f]) * 0.7071;
                    out[1 * n + f] = s[1 * n + f] + (s[2 * n + f] + s[5 * n + f]) * 0.7071;
                },
                4 => {
                    out[0 * n + f] = s[0 * n + f] + s[2 * n + f] * 0.7071;
                    out[1 * n + f] = s[1 * n + f] + s[2 * n + f] * 0.7071;
                    out[2 * n + f] = s[4 * n + f];
                    out[3 * n + f] = s[5 * n + f];
                },
                else => {},
            },
            else => {},
        }
    }
}

const testing = std.testing;
const clips = @import("clips.zig");

test "a voice's bus added in one pass gives what generating it and adding does, to the bit" {
    const gpa = testing.allocator;
    var prng = std.Random.DefaultPrng.init(0xb05);
    const random = prng.random();
    const frames = 1024;
    // A second and a bit of mono and of stereo.
    var mono_samples: [50000]f32 = undefined;
    var stereo_samples: [100000]f32 = undefined;
    for (&mono_samples) |*s| s.* = random.float(f32) - 0.5;
    for (&stereo_samples) |*s| s.* = random.float(f32) - 0.5;
    const mono = try clips.Data.initPcm(gpa, 1, 44100, &mono_samples);
    defer mono.destroy(gpa);
    const stereo = try clips.Data.initPcm(gpa, 2, 48000, &stereo_samples);
    defer stereo.destroy(gpa);

    for ([_]*clips.Data{ mono, stereo }) |data| {
        for ([_]f32{ 1, 0.93, 1.21 }) |speed| {
            for ([_]bool{ false, true }) |looping| {
                // The same voice twice: one bus added the long way, one the short.
                var buses: [2]*Bus = undefined;
                var streams: [2]*Stream = undefined;
                var processors: [2][2]*Processor = undefined;
                const gain = random.float(f32) * 1.5;
                const pan = random.float(f32) * 2 - 1;
                for (&buses, &streams, &processors) |*bus, *stream, *pair| {
                    bus.* = try Bus.create(gpa);
                    stream.* = try Stream.create(gpa, data, null);
                    try stream.*.setOutput(gpa, bus.*);
                    stream.*.looping = looping;
                    stream.*.setSpeed(speed);
                    stream.*.seek(data.frames() - 3000);
                    stream.*.play();
                    pair[0] = try Processor.create(gpa, .{ .gain = gain });
                    pair[1] = try Processor.create(gpa, .{ .pan = pan });
                    for (pair) |processor| try bus.*.addProcessor(gpa, processor);
                }
                defer for (buses, streams, processors) |bus, stream, pair| {
                    for (pair) |processor| processor.destroy(gpa);
                    stream.destroy(gpa);
                    bus.destroy(gpa);
                };
                var scratch: std.ArrayList(f32) = .empty;
                defer scratch.deinit(gpa);
                var generated: std.ArrayList(f32) = .empty;
                defer generated.deinit(gpa);
                // Past the end, round again or stopped.
                for (0..6) |_| {
                    var want: [2 * frames]f32 = @splat(0.25);
                    var got: [2 * frames]f32 = @splat(0.25);
                    try buses[0].generate(gpa, frames, 2, 48000, &generated);
                    add(&want, generated.items);
                    try testing.expect(try buses[1].addSimple(gpa, frames, 2, 48000, &got, &scratch));
                    try testing.expectEqualSlices(u32, @ptrCast(&want), @ptrCast(&got));
                    try testing.expectEqual(streams[0].position, streams[1].position);
                    try testing.expectEqual(streams[0].playing, streams[1].playing);
                }
            }
        }
    }
}
