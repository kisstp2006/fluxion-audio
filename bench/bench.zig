// SPDX-License-Identifier: CC0-1.0

//! The mixer at several voice counts, and the decoders, timed.
//!
//!   zig build bench                              timings, printed
//!   zig build bench -- --out audio.json          and written as fluxion-bench-v1
//!   zig build bench -- --only mix                the cases whose name has "mix" in it
//!
//! The mixer cases pull blocks of 1024 stereo frames at 48 kHz from a device
//! on the `mixer` backend - the graph every output backend sits behind, with
//! no sound card - while N voices play: a block is 21.3 ms of sound, and
//! `cpu_pct` is how much of that the mixing took. The sound is made here from
//! a fixed seed; the Ogg and MP3 clips are the ones in `src/testdata` and
//! `src/mixer/testdata`, short tones, so the decoder figures are of small
//! files read whole again and again.

const std = @import("std");
const builtin = @import("builtin");
const audio = @import("fluxion_audio");
const c = @import("decoders_c");

const Allocator = std.mem.Allocator;
const Io = std.Io;

/// Each round runs an operation enough times to take at least this long.
const min_round_ns = 30 * std.time.ns_per_ms;
const max_rounds = 64;

const mix_rate = 48000;
const mix_frames = 1024;
const block_ns: f64 = @as(f64, mix_frames) * std.time.ns_per_s / mix_rate;

pub fn main(init: std.process.Init) !void {
    const gpa = init.gpa;
    const io = init.io;
    const arena = init.arena.allocator();
    const args = try init.minimal.args.toSlice(arena);

    var src_dir: []const u8 = "src";
    var out_path: ?[]const u8 = null;
    var rounds: usize = 9;
    var only: ?[]const u8 = null;
    var i: usize = 1;
    while (i < args.len) : (i += 1) {
        const a = args[i];
        const value = if (i + 1 < args.len) args[i + 1] else "";
        if (std.mem.eql(u8, a, "--out")) {
            out_path = value;
            i += 1;
        } else if (std.mem.eql(u8, a, "--testdata")) {
            src_dir = value;
            i += 1;
        } else if (std.mem.eql(u8, a, "--only")) {
            only = value;
            i += 1;
        } else if (std.mem.eql(u8, a, "--rounds")) {
            rounds = std.math.clamp(try std.fmt.parseInt(usize, value, 10), 1, max_rounds);
            i += 1;
        } else if (std.mem.eql(u8, a, "--quick")) {
            rounds = 5;
        } else {
            std.debug.print("unknown argument: {s}\n", .{a});
            return error.BadArgument;
        }
    }

    var stdout_buffer: [4096]u8 = undefined;
    var stdout: Io.File.Writer = .init(.stdout(), io, &stdout_buffer);
    const out = &stdout.interface;
    defer out.flush() catch {};

    var bench: Bench = .{ .arena = arena, .io = io, .rounds = rounds, .only = only, .out = out };
    try bench.header();

    // ------------------------------------------------------------- sound
    var prng = std.Random.DefaultPrng.init(0xA0D1_05EED);
    const random = prng.random();
    // Two seconds of stereo, planar: a chord with noise over it.
    const clip_frames = 2 * mix_rate;
    const planar = try arena.alloc(f32, clip_frames * 2);
    for (0..clip_frames) |f| {
        const t = @as(f32, @floatFromInt(f)) / mix_rate;
        const tone = 0.2 * @sin(t * 2 * std.math.pi * 220) + 0.15 * @sin(t * 2 * std.math.pi * 330);
        planar[f] = tone + (random.float(f32) - 0.5) * 0.1;
        planar[clip_frames + f] = tone + (random.float(f32) - 0.5) * 0.1;
    }
    const ogg = try Io.Dir.cwd().readFileAlloc(io, try std.fmt.allocPrint(arena, "{s}/mixer/testdata/tone.ogg", .{src_dir}), arena, .limited(16 << 20));
    const mp3 = try Io.Dir.cwd().readFileAlloc(io, try std.fmt.allocPrint(arena, "{s}/testdata/tone.mp3", .{src_dir}), arena, .limited(16 << 20));

    // ------------------------------------------------------------- mixing
    const counts = [_]u32{ 1, 8, 32, 128 };
    for (counts) |n| {
        const name = try std.fmt.allocPrint(arena, "mix-pcm-voices-{d}", .{n});
        try mixCase(&bench, gpa, name, .{ .format = .pcm_f32, .samples = planar, .channels = 2, .sample_rate = mix_rate }, n, .plain, random);
    }
    // Each voice a little faster or slower, as a game varies a sound: the
    // resampler on every voice.
    try mixCase(&bench, gpa, "mix-pcm-voices-32-speed-varied", .{ .format = .pcm_f32, .samples = planar, .channels = 2, .sample_rate = mix_rate }, 32, .speed, random);
    // Pitch away from 1: the phase vocoder on every voice.
    try mixCase(&bench, gpa, "mix-pcm-voices-8-pitch-shifted", .{ .format = .pcm_f32, .samples = planar, .channels = 2, .sample_rate = mix_rate }, 8, .pitch, random);
    // Compressed clips, decoded as they play.
    try mixCase(&bench, gpa, "mix-vorbis-voices-8", .{ .format = .vorbis, .bytes = ogg }, 8, .plain, random);
    try mixCase(&bench, gpa, "mix-vorbis-voices-32", .{ .format = .vorbis, .bytes = ogg }, 32, .plain, random);
    try mixCase(&bench, gpa, "mix-mp3-voices-8", .{ .format = .mp3, .bytes = mp3 }, 8, .plain, random);
    try mixCase(&bench, gpa, "mix-mp3-voices-32", .{ .format = .mp3, .bytes = mp3 }, 32, .plain, random);

    // ------------------------------------------------------------- playing
    // What one `play` costs, the voice made in the graph and let go of
    // again: a reader opened on the clip - for an Ogg, a stream set up - and
    // closed. A block of 64 frames mixed after each, which is what makes
    // the graph do it.
    {
        var device = try audio.Device.init(gpa, .{ .backend = .mixer });
        defer device.deinit();
        const cases = [_]struct { name: []const u8, desc: audio.ClipDesc }{
            .{ .name = "play-stop-pcm-voice", .desc = .{ .format = .pcm_f32, .samples = planar, .channels = 2, .sample_rate = mix_rate } },
            .{ .name = "play-stop-vorbis-voice", .desc = .{ .format = .vorbis, .bytes = ogg } },
            .{ .name = "play-stop-mp3-voice", .desc = .{ .format = .mp3, .bytes = mp3 } },
        };
        for (cases) |case| {
            if (!bench.wants(case.name)) continue;
            var op: PlayStop = .{ .device = &device, .clip = try device.loadClip(case.desc) };
            if (try bench.measure(case.name, &op)) |t| try bench.add(case.name, t, 0, "\"frames\": {d}", .{PlayStop.frames});
        }
    }

    // ------------------------------------------------------------- decoding
    {
        // Ten seconds of 16-bit stereo, interleaved, as a WAVE file.
        const frames = 10 * mix_rate;
        const samples = try arena.alloc(i16, frames * 2);
        for (samples, 0..) |*s, k| s.* = @intFromFloat(std.math.clamp(planar[(k / 2) % clip_frames + (k % 2) * clip_frames], -1, 1) * 32767);
        const wav16 = try audio.wav.write(arena, i16, 2, mix_rate, samples);
        var op: DecodeWav = .{ .gpa = gpa, .bytes = wav16 };
        if (try bench.measure("decode-wav-s16-stereo-10s", &op)) |t| try addDecode(&bench, "decode-wav-s16-stereo-10s", t, wav16.len, op.decoded);

        const floats = try arena.alloc(f32, frames * 2);
        for (floats, samples) |*f, s| f.* = @as(f32, @floatFromInt(s)) / 32768;
        const wav32 = try audio.wav.write(arena, f32, 2, mix_rate, floats);
        var op32: DecodeWav = .{ .gpa = gpa, .bytes = wav32 };
        if (try bench.measure("decode-wav-f32-stereo-10s", &op32)) |t| try addDecode(&bench, "decode-wav-f32-stereo-10s", t, wav32.len, op32.decoded);
    }
    {
        var op: DecodeVorbis = .{ .bytes = ogg };
        // A 50 ms mono tone: opening the stream - stb_vorbis setting up its
        // codebooks - is most of it, and is what every voice of it pays.
        if (try bench.measure("decode-vorbis-tone", &op)) |t| try addDecode(&bench, "decode-vorbis-tone", t, ogg.len, op.decoded);
    }
    {
        var op: DecodeMp3 = .{ .bytes = mp3 };
        if (try bench.measure("decode-mp3-tone", &op)) |t| try addDecode(&bench, "decode-mp3-tone", t, mp3.len, op.decoded);
    }
    // What `loadClip` does before a clip can play: an MP3's frames indexed,
    // an Ogg's header read - and a WAVE file converted in whole.
    {
        var device = try audio.Device.init(gpa, .{ .backend = .mixer });
        defer device.deinit();
        var op: LoadClip = .{ .device = &device, .desc = .{ .format = .mp3, .bytes = mp3 } };
        if (try bench.measure("load-clip-mp3-tone", &op)) |t| try bench.add("load-clip-mp3-tone", t, mp3.len, "\"file_bytes\": {d}", .{mp3.len});
        var vorbis: LoadClip = .{ .device = &device, .desc = .{ .format = .vorbis, .bytes = ogg } };
        if (try bench.measure("load-clip-vorbis-tone", &vorbis)) |t| try bench.add("load-clip-vorbis-tone", t, ogg.len, "\"file_bytes\": {d}", .{ogg.len});
    }

    if (out_path) |path| try bench.writeJson(gpa, path, "audio");
}

// -------------------------------------------------------------------------
// The operations
// -------------------------------------------------------------------------

const Variation = enum { plain, speed, pitch };

/// A device with `voices` voices of one clip looping - each at its own
/// place, volume and pan - timed pulling one block.
fn mixCase(bench: *Bench, gpa: Allocator, name: []const u8, desc: audio.ClipDesc, voices: u32, variation: Variation, random: std.Random) !void {
    if (!bench.wants(name)) return;
    var device = try audio.Device.init(gpa, .{ .backend = .mixer });
    defer device.deinit();
    const clip = try device.loadClip(desc);
    const clip_info = device.clipInfo(clip).?;
    for (0..voices) |_| {
        _ = try device.play(clip, .{
            .loop = true,
            .volume = 0.2 + random.float(f32) * 0.6,
            .pan = random.float(f32) * 2 - 1,
            .start = random.float(f64) * @max(clip_info.seconds() - 0.05, 0),
            .speed = if (variation == .speed) 0.85 + random.float(f32) * 0.3 else 1,
            .pitch = if (variation == .pitch) 1.25 else 1,
        });
    }
    const buffer = try gpa.alloc(f32, mix_frames * 2);
    defer gpa.free(buffer);
    var op: Mix = .{ .device = &device, .out = buffer };
    const t = (try bench.measure(name, &op)).?;
    const ms_of_output = block_ns / std.time.ns_per_ms;
    try bench.add(name, t, mix_frames * 2 * @sizeOf(f32), "\"voices\": {d}, \"frames\": {d}, \"rate\": {d}, \"clip_rate\": {d}, \"ns_per_voice_per_ms\": {d:.1}, \"cpu_pct\": {d:.3}", .{
        voices,                                  mix_frames,                                            mix_rate, clip_info.sample_rate,
        per(t.ns_median, voices) / ms_of_output, 100 * @as(f64, @floatFromInt(t.ns_median)) / block_ns,
    });
}

const Mix = struct {
    device: *audio.Device,
    out: []f32,

    fn run(self: *Mix) !void {
        self.device.mix(2, mix_rate, self.out);
        std.mem.doNotOptimizeAway(self.out.ptr);
    }
};

/// Bytes of 32-bit float output, for MB/s of what the mixer reads.
fn addDecode(bench: *Bench, name: []const u8, t: Timing, file_bytes: usize, decoded: u64) !void {
    const out_bytes = decoded * @sizeOf(f32);
    const seconds = @as(f64, @floatFromInt(t.ns_median)) / std.time.ns_per_s;
    try bench.add(name, t, file_bytes, "\"samples_out\": {d}, \"mb_s_out\": {d:.1}, \"mb_s_in\": {d:.1}", .{
        decoded, @as(f64, @floatFromInt(out_bytes)) / seconds / 1e6, @as(f64, @floatFromInt(file_bytes)) / seconds / 1e6,
    });
}

const DecodeWav = struct {
    gpa: Allocator,
    bytes: []const u8,
    decoded: u64 = 0,

    fn run(self: *DecodeWav) !void {
        const wave = try audio.wav.read(self.gpa, self.bytes);
        defer wave.deinit(self.gpa);
        self.decoded = wave.samples.len;
        std.mem.doNotOptimizeAway(wave.samples.ptr);
    }
};

/// The whole file through stb_vorbis, as the mixer's reader drives it.
const DecodeVorbis = struct {
    bytes: []const u8,
    decoded: u64 = 0,
    buffer: [4096]f32 = undefined,

    fn run(self: *DecodeVorbis) !void {
        var err: c_int = 0;
        const v = c.stb_vorbis_open_memory(self.bytes.ptr, @intCast(self.bytes.len), &err, null) orelse return error.DecodeFailed;
        defer c.stb_vorbis_close(v);
        const channels = c.stb_vorbis_get_info(v).channels;
        var total: u64 = 0;
        var sum: f32 = 0;
        while (true) {
            const got = c.stb_vorbis_get_samples_float_interleaved(v, channels, &self.buffer, self.buffer.len);
            if (got <= 0) break;
            const n: usize = @intCast(got * channels);
            total += n;
            sum += self.buffer[n - 1];
        }
        self.decoded = total;
        std.mem.doNotOptimizeAway(sum);
    }
};

/// The whole file through minimp3, a frame at a time.
const DecodeMp3 = struct {
    bytes: []const u8,
    decoded: u64 = 0,
    pcm: [1152 * 2]f32 = undefined,

    fn run(self: *DecodeMp3) !void {
        var decoder: c.mp3dec_t = undefined;
        c.mp3dec_init(&decoder);
        var at: usize = 0;
        var total: u64 = 0;
        var sum: f32 = 0;
        while (at < self.bytes.len) {
            var info: c.mp3dec_frame_info_t = std.mem.zeroes(c.mp3dec_frame_info_t);
            const count = c.mp3dec_decode_frame(&decoder, self.bytes.ptr + at, @intCast(self.bytes.len - at), &self.pcm, &info);
            if (info.frame_bytes == 0) break;
            if (count > 0) {
                const n: usize = @intCast(count * info.channels);
                total += n;
                sum += self.pcm[n - 1];
            }
            at += @intCast(info.frame_bytes);
        }
        self.decoded = total;
        std.mem.doNotOptimizeAway(sum);
    }
};

/// A voice played, a short block mixed, and the voice stopped and mixed
/// away again.
const PlayStop = struct {
    device: *audio.Device,
    clip: audio.Clip,
    out: [frames * 2]f32 = undefined,

    const frames = 64;

    fn run(self: *PlayStop) !void {
        const voice = try self.device.play(self.clip, .{});
        self.device.mix(2, mix_rate, &self.out);
        self.device.stop(voice);
        self.device.mix(2, mix_rate, &self.out);
        std.mem.doNotOptimizeAway(&self.out);
    }
};

/// A clip loaded and let go again.
const LoadClip = struct {
    device: *audio.Device,
    desc: audio.ClipDesc,

    fn run(self: *LoadClip) !void {
        const clip = try self.device.loadClip(self.desc);
        std.mem.doNotOptimizeAway(&clip);
        self.device.unloadClip(clip);
    }
};

// -------------------------------------------------------------------------
// Timing and the fluxion-bench-v1 file
// -------------------------------------------------------------------------

const Timing = struct { ns_median: u64, ns_p95: u64, iters: u64 };

const Result = struct {
    case: []const u8,
    timing: Timing,
    bytes: u64,
    /// More figures, as JSON members without the braces.
    extra: []const u8,
};

fn per(ns: u64, n: u64) f64 {
    return @as(f64, @floatFromInt(ns)) / @as(f64, @floatFromInt(@max(n, 1)));
}

fn spreadPct(t: Timing) f64 {
    if (t.ns_median == 0) return 0;
    return 100 * (@as(f64, @floatFromInt(t.ns_p95)) - @as(f64, @floatFromInt(t.ns_median))) / @as(f64, @floatFromInt(t.ns_median));
}

fn nanosSince(io: Io, start: Io.Timestamp) u64 {
    const elapsed = start.durationTo(Io.Timestamp.now(io, .awake));
    return @intCast(elapsed.nanoseconds);
}

const Bench = struct {
    arena: Allocator,
    io: Io,
    rounds: usize,
    only: ?[]const u8,
    out: *Io.Writer,
    results: std.ArrayList(Result) = .empty,

    fn header(self: *Bench) !void {
        try self.out.print("{s:<46}{s:>12}{s:>12}{s:>8}\n", .{ "case", "median", "p95", "spread" });
        try self.out.flush();
    }

    /// Whether `--only` leaves the case in.
    fn wants(self: *const Bench, name: []const u8) bool {
        const o = self.only orelse return true;
        return std.mem.indexOf(u8, name, o) != null;
    }

    /// Times `op.run()`: once to warm up, once to see how many make a round
    /// of `min_round_ns`, then `rounds` rounds of that many. Null when
    /// `--only` leaves the case out.
    fn measure(self: *Bench, name: []const u8, op: anytype) !?Timing {
        if (!self.wants(name)) return null;
        try op.run();
        const start = Io.Timestamp.now(self.io, .awake);
        try op.run();
        const once = @max(nanosSince(self.io, start), 1);
        const reps: u64 = @max(1, (min_round_ns + once - 1) / once);

        var samples: [max_rounds]u64 = undefined;
        for (samples[0..self.rounds]) |*sample| {
            const t = Io.Timestamp.now(self.io, .awake);
            for (0..reps) |_| try op.run();
            sample.* = nanosSince(self.io, t) / reps;
        }
        const s = samples[0..self.rounds];
        std.mem.sort(u64, s, {}, std.sort.asc(u64));
        const p95_index = @min(s.len - 1, (s.len * 95 + 99) / 100 - 1);
        return .{ .ns_median = s[s.len / 2], .ns_p95 = s[p95_index], .iters = reps * self.rounds };
    }

    fn add(self: *Bench, name: []const u8, t: Timing, bytes: u64, comptime extra_fmt: []const u8, extra_args: anytype) !void {
        const extra = try std.fmt.allocPrint(self.arena, extra_fmt, extra_args);
        try self.results.append(self.arena, .{ .case = name, .timing = t, .bytes = bytes, .extra = extra });
        try self.out.print("{s:<46}{d:>9.3} ms{d:>9.3} ms{d:>7.1}%  {s}\n", .{
            name, @as(f64, @floatFromInt(t.ns_median)) / 1e6, @as(f64, @floatFromInt(t.ns_p95)) / 1e6, spreadPct(t), extra,
        });
        try self.out.flush();
    }

    fn skip(self: *Bench, name: []const u8, why: []const u8) !void {
        try self.out.print("{s:<46} skipped: {s}\n", .{ name, why });
    }

    fn writeJson(self: *Bench, gpa: Allocator, path: []const u8, lib: []const u8) !void {
        var j: Io.Writer.Allocating = .init(gpa);
        defer j.deinit();
        const w = &j.writer;
        try w.print("{{\"schema\": \"fluxion-bench-v1\", \"lib\": \"{s}\", \"machine\": {{\"cpu\": \"{s}\", \"arch\": \"{s}\", \"os\": \"{s}\"}}, \"optimize\": \"{s}\", \"rounds\": {d},\n \"results\": [\n", .{
            lib, builtin.cpu.model.name, @tagName(builtin.cpu.arch), @tagName(builtin.os.tag), @tagName(builtin.mode), self.rounds,
        });
        for (self.results.items, 0..) |r, k| {
            try w.print("  {{\"lib\": \"{s}\", \"case\": \"{s}\", \"better\": \"lower\", \"ns_median\": {d}, \"ns_p95\": {d}, \"bytes\": {d}, \"iters\": {d}, \"extra\": {{\"spread_pct\": {d:.2}{s}{s}}}}}{s}\n", .{
                lib,                               r.case,  r.timing.ns_median,                              r.timing.ns_p95, r.bytes, r.timing.iters, spreadPct(r.timing),
                if (r.extra.len > 0) ", " else "", r.extra, if (k + 1 < self.results.items.len) "," else "",
            });
        }
        try w.writeAll(" ]}\n");
        try Io.Dir.cwd().writeFile(self.io, .{ .sub_path = path, .data = j.written() });
        try self.out.print("wrote {s}\n", .{path});
    }
};
