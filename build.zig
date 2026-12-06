// SPDX-License-Identifier: CC0-1.0

const std = @import("std");

pub fn build(b: *std.Build) void {
    const target = b.standardTargetOptions(.{});
    const optimize = b.standardOptimizeOption(.{});

    const id = b.dependency("fluxion_id", .{ .target = target, .optimize = optimize });

    // The importable module. Consumers do:
    //   const audio = @import("fluxion_audio");
    const mod = b.addModule("fluxion_audio", .{
        .root_source_file = b.path("src/root.zig"),
        .target = target,
        .optimize = optimize,
        .link_libc = true,
        .imports = &.{
            .{ .name = "fluxion_id", .module = id.module("fluxion_id") },
        },
    });

    // The page's half of the `web` backend: `src/backend/web.js`, which a
    // program that runs in a browser installs beside its module as
    // `fluxion-audio.js`. Taken by name: dep.namedLazyPath("fluxion-audio.js").
    b.addNamedLazyPath("fluxion-audio.js", b.path("src/backend/web.js"));

    // stb_vorbis's licence, the Unlicense, for a program that lists what is
    // built into it: dep.namedLazyPath("stb_vorbis.txt").
    b.addNamedLazyPath("stb_vorbis.txt", b.path("src/native/third_party/stb_vorbis-UNLICENSE.txt"));

    addNative(b, mod, target, optimize);
    const is_windows = target.result.os.tag == .windows;

    // zig build test
    const tests = b.addTest(.{
        .name = "fluxion-audio-tests",
        .root_module = mod,
    });
    const run_tests = b.addRunArtifact(tests);
    const test_step = b.step("test", "Run the library test suite");
    test_step.dependOn(&run_tests.step);

    // zig build docs -> zig-out/docs
    const docs_lib = b.addLibrary(.{
        .name = "fluxion-audio",
        .root_module = mod,
    });
    const install_docs = b.addInstallDirectory(.{
        .source_dir = docs_lib.getEmittedDocs(),
        .install_dir = .prefix,
        .install_subdir = "docs",
    });
    const docs_step = b.step("docs", "Generate API documentation into zig-out/docs");
    docs_step.dependOn(&install_docs.step);

    // zig build bench [-- --out audio.json]: the mixer at several voice
    // counts and the decoders, timed, on sound made here and the clips in
    // `src/testdata`. Always optimised, the library too: a debug build's
    // timings say nothing.
    {
        const bench_optimize: std.lang.Optimize = if (optimize == .debug) .fast else optimize;
        const bench_id = b.dependency("fluxion_id", .{ .target = target, .optimize = bench_optimize });
        const bench_lib = b.createModule(.{
            .root_source_file = b.path("src/root.zig"),
            .target = target,
            .optimize = bench_optimize,
            .link_libc = true,
            .imports = &.{.{ .name = "fluxion_id", .module = bench_id.module("fluxion_id") }},
        });
        addNative(b, bench_lib, target, bench_optimize);
        const bench_mod = b.createModule(.{
            .root_source_file = b.path("bench/bench.zig"),
            .target = target,
            .optimize = bench_optimize,
            .link_libc = true,
            .imports = &.{
                .{ .name = "fluxion_audio", .module = bench_lib },
                // The library's own: one module, as one file must be.
                .{ .name = "decoders_c", .module = bench_lib.import_table.get("decoders_c").? },
            },
        });
        const bench = b.addExecutable(.{ .name = "fluxion-audio-bench", .root_module = bench_mod });
        const run_bench = b.addRunArtifact(bench);
        run_bench.addArg("--testdata");
        run_bench.addDirectoryArg(b.path("src"));
        run_bench.addPassthruArgs();
        b.step("bench", "Time the mixer at several voice counts, and the decoders").dependOn(&run_bench.step);
    }

    // zig build example-tone - makes actual sound, so it is not part of
    // `zig build test`.
    if (is_windows) {
        const tone = b.addExecutable(.{
            .name = "fluxion-audio-tone",
            .root_module = b.createModule(.{
                .root_source_file = b.path("examples/tone.zig"),
                .target = target,
                .optimize = optimize,
                .imports = &.{.{ .name = "fluxion_audio", .module = mod }},
            }),
        });
        b.installArtifact(tone);
        const run_tone = b.addRunArtifact(tone);
        run_tone.step.dependOn(b.getInstallStep());
        b.step("example-tone", "Play a one-second tone through WASAPI").dependOn(&run_tone.step);
    }
}

/// The module's C - the two decoders and the backends' output - and what
/// Zig sees of it, for the library's module and for the benchmark's copy of
/// it, which is built optimised whatever the rest is.
fn addNative(b: *std.Build, mod: *std.Build.Module, target: std.Build.ResolvedTarget, optimize: std.lang.Optimize) void {
    // The two decoders the mixer reads compressed clips with, as C - the
    // mixer itself is Zig (`src/mixer`), on every target, the browser too.
    //
    // Built without the checks a safe build puts into C: both decoders put
    // numbers together a byte at a time, shifting a byte into the sign of an
    // int, which is right on every target and stops such a build - an Ogg
    // page whose checksum has its top bit set, half of all there are.
    mod.addIncludePath(b.path("src/native"));
    // What Zig sees of the C: the two decoders' declarations, and the backends' output.
    mod.addImport("decoders_c", translateHeader(b, target, optimize, "src/native/decoders.h"));
    mod.addImport("output_c", translateHeader(b, target, optimize, "src/native/output.h"));
    //
    // And built optimised whatever the rest is: a debug build of a game, an
    // editor's, still plays its sounds, and decoding at -O0 costs several
    // times what it does at -O2 - on the thread that makes the sound. The
    // flags are a release build's own (what Zig gives C at ReleaseFast) and
    // come after Zig's, so they win; the samples are the same either way.
    const decoder_flags: []const []const u8 = if (optimize == .debug)
        &.{ "-fno-sanitize=undefined", "-O2", "-DNDEBUG", "-fno-stack-protector" }
    else
        &.{"-fno-sanitize=undefined"};
    mod.addCSourceFiles(.{ .files = &.{ "src/native/vorbis.c", "src/native/mp3.c" }, .flags = decoder_flags });

    // The `wasapi` backend's COM calls - a base OS component on every
    // Windows install, so this is a plain link rather than the dynamic
    // loading `fluxion-platform` uses for backends a machine might lack.
    const is_windows = target.result.os.tag == .windows;
    if (is_windows) mod.linkSystemLibrary("ole32", .{});

    // The `alsa` and `opensl` backends: one per target, never both. ALSA is
    // opened as the program runs, not linked - see `backends/alsa.cpp` - so a
    // Linux build needs nothing of it, and runs silent on a machine without
    // it; `dl` is glibc's home for `dlopen` before 2.34.
    const is_android = target.result.abi == .android;
    const is_linux_desktop = target.result.os.tag == .linux and !is_android;
    if (is_linux_desktop) {
        mod.link_libcpp = true;
        mod.addCSourceFiles(.{ .files = &.{"src/native/backends/alsa.cpp"}, .flags = &.{"-std=c++17"} });
        mod.linkSystemLibrary("dl", .{});
    }
    if (is_android) {
        mod.link_libcpp = true;
        mod.addCSourceFiles(.{ .files = &.{"src/native/backends/opensl.cpp"}, .flags = &.{"-std=c++17"} });
        mod.linkSystemLibrary("OpenSLES", .{});
    }
}

/// A header of this package's C as Zig sees it: translated, which is what
/// `@cImport` of it was before Zig took that builtin away.
fn translateHeader(b: *std.Build, target: std.Build.ResolvedTarget, optimize: std.lang.Optimize, header: []const u8) *std.Build.Module {
    const translate = b.addTranslateC(.{
        .root_source_file = b.path(header),
        .target = target,
        .optimize = optimize,
        .link_libc = true,
    });
    translate.addIncludePath(b.path("src/native"));
    return translate.createModule();
}
