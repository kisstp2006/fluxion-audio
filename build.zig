// SPDX-License-Identifier: MIT OR Apache-2.0

const std = @import("std");

// -ffp-contract=off: no multiply and add is fused, so every sample is the one
// the arithmetic as written gives, on every machine and every core.
// -fno-math-errno: a square root is the instruction, with no errno check.
const c_flags: []const []const u8 = &.{ "-std=c11", "-Wall", "-Wextra", "-Werror", "-ffp-contract=off", "-fno-math-errno" };
const core_dir = "Code/EnginePlugins/Audio/";
const impl_dir = core_dir ++ "Implementation/";
const test_dir = "UnitTests/EnginePluginsTest/Audio/";
const data_dir = "Data/UnitTests/Audio";
const trace = data_dir ++ "/zig_trace.bin";

pub fn build(b: *std.Build) void {
    const target = b.standardTargetOptions(.{ .default_target = oldestProcessor(b) });
    const optimize = b.standardOptimizeOption(.{});
    // The core is always optimised: a Debug build of it says nothing, and a
    // debug build of a game still plays its sounds on the sound thread.
    const core_optimize: std.lang.Optimize = if (optimize == .debug) .fast else optimize;
    const wasm = target.result.cpu.arch.isWasm();

    const static = coreLibrary(b, target, core_optimize, "fluxion_audio_static", .static);
    const shared = coreLibrary(b, target, core_optimize, "fluxion_audio", .dynamic);
    const native = b.step("native", "Build the C core as a static and a shared library, with its header");
    native.dependOn(&b.addInstallArtifact(static, .{}).step);
    if (!wasm) native.dependOn(&b.addInstallArtifact(shared, .{}).step);
    b.getInstallStep().dependOn(native);

    // The page's half of the `web` backend, which a program in a browser
    // installs beside its module: dep.namedLazyPath("fluxion-audio.js").
    b.addNamedLazyPath("fluxion-audio.js", b.path(impl_dir ++ "Web/fluxion-audio.js"));
    // stb_vorbis's licence, the Unlicense, for a program that lists what is
    // built into it: dep.namedLazyPath("stb_vorbis.txt").
    b.addNamedLazyPath("stb_vorbis.txt", b.path("Code/ThirdParty/stb_vorbis/UNLICENSE.txt"));

    // zig build test: the C API from C, against what the Zig library did. The
    // test builds the trigonometry from its source, to hold it to the trace.
    const c_test_mod = b.createModule(.{ .target = target, .optimize = optimize, .link_libc = true });
    includes(b, c_test_mod);
    c_test_mod.addCSourceFiles(.{ .root = b.path(test_dir), .files = &.{ "audio_c.c", "audio_scenes.c" }, .flags = c_flags });
    c_test_mod.addCSourceFile(.{ .file = b.path(impl_dir ++ "fluxion_audio_trig.c"), .flags = c_flags });
    c_test_mod.linkLibrary(static);
    const c_test = b.addExecutable(.{ .name = "fluxion-audio-c-tests", .root_module = c_test_mod });
    const run_c_test = b.addRunArtifact(c_test);
    run_c_test.addDirectoryArg(b.path(data_dir));
    run_c_test.expectExitCode(0);
    const test_step = b.step("test", "Run the C API tests, and build the core for a browser");
    test_step.dependOn(&run_c_test.step);
    const page = b.resolveTargetQuery(.{ .cpu_arch = .wasm32, .os_tag = .wasi });
    test_step.dependOn(&coreLibrary(b, page, .small, "fluxion_audio_page", .static).step);

    // zig build bench [-- --out audio.json]: the mixer at 1 to 128 voices,
    // pitch-shifted and decoding, and the decoders and WAVE reading alone.
    const bench_mod = b.createModule(.{ .target = target, .optimize = core_optimize, .link_libc = true });
    includes(b, bench_mod);
    bench_mod.addCSourceFile(.{ .file = b.path("Tools/Bench/bench.c"), .flags = c_flags });
    bench_mod.linkLibrary(static);
    const bench = b.addExecutable(.{ .name = "fluxion-audio-bench", .root_module = bench_mod });
    const run_bench = b.addRunArtifact(bench);
    run_bench.addArg("--data");
    run_bench.addDirectoryArg(b.path(data_dir));
    run_bench.addPassthruArgs();
    b.step("bench", "Time the mixer at several voice counts, and the decoders").dependOn(&run_bench.step);

    // zig build example-tone: a second of 440 Hz through WASAPI. It makes
    // sound, so it is no test.
    if (target.result.os.tag == .windows) {
        const tone_mod = b.createModule(.{ .target = target, .optimize = optimize, .link_libc = true });
        includes(b, tone_mod);
        tone_mod.addCSourceFile(.{ .file = b.path("Tools/Examples/tone.c"), .flags = c_flags });
        tone_mod.linkLibrary(static);
        const tone = b.addExecutable(.{ .name = "fluxion-audio-tone", .root_module = tone_mod });
        b.step("example-tone", "Play a one-second tone through WASAPI").dependOn(&b.addRunArtifact(tone).step);
    }

    // zig build test-c3: the C3 module's tests, against the static library.
    const c3c = b.option([]const u8, "c3c", "Path to the C3 compiler (c3c)") orelse "c3c";
    const c3 = b.addSystemCommand(&.{ c3c, "compile-test", "--test-quiet" });
    c3.addFileArg2(b.path(core_dir ++ "C3/fluxion_audio.c3"), .{ .make_absolute = true });
    c3.addFileArg2(b.path(test_dir ++ "fluxion_audio_test.c3"), .{ .make_absolute = true });
    c3.addArg("-l");
    c3.addFileArg2(static.getEmittedBin(), .{ .make_absolute = true });
    if (target.result.os.tag == .windows) c3.addArgs(&.{ "-l", "kernel32", "-l", "ole32" });
    c3.addArg("--obj-out");
    _ = c3.addOutputDirectoryArg2("c3-obj", .{ .make_absolute = true });
    c3.addArg("-o");
    _ = c3.addOutputFileArg2("fluxion-audio-c3-tests", .{ .make_absolute = true });
    const c3_scratch = b.addWriteFiles();
    _ = c3_scratch.add("README", "c3c working directory");
    c3.setCwd(c3_scratch.getDirectory());
    b.step("test-c3", "Run the C3 module's tests").dependOn(&c3.step);

    // zig build test-managed: the C# layer against the shared library.
    const dotnet = b.option([]const u8, "dotnet", "Path to the .NET SDK's dotnet") orelse "dotnet";
    const managed = b.addSystemCommand(&.{ dotnet, "run", "--project" });
    managed.addFileArg(b.path(test_dir ++ "Fluxion.Audio.Tests/Fluxion.Audio.Tests.csproj"));
    managed.addArgs(&.{ "--configuration", "Release" });
    managed.addDirectoryArg2(shared.getEmittedBin().dirname(), .{ .prefix = "--property:FluxionAudioNativeDir=", .make_absolute = true });
    managed.addArg("--");
    managed.addDirectoryArg2(b.path(data_dir), .{ .make_absolute = true });
    b.step("test-managed", "Run the C# layer's tests (.NET 10)").dependOn(&managed.step);
}

/// The headers the core and everything over it include: its own, Fluxion
/// Id's and the Foundation's.
fn includes(b: *std.Build, m: *std.Build.Module) void {
    m.addIncludePath(b.path(core_dir));
    m.addIncludePath(b.path(impl_dir));
    m.addIncludePath(b.path("Code/ThirdParty"));
    const foundation = b.dependency("fluxion_foundation", .{});
    m.addIncludePath(foundation.path("Code/Foundation/Basics"));
    m.addIncludePath(foundation.path("Code/Foundation/Testing"));
    m.addIncludePath(b.dependency("fluxion_id", .{}).path("Code/Foundation/Ids"));
}

fn coreLibrary(
    b: *std.Build,
    target: std.Build.ResolvedTarget,
    optimize: std.lang.Optimize,
    name: []const u8,
    linkage: std.builtin.LinkMode,
) *std.Build.Step.Compile {
    const shared = linkage == .dynamic;
    const os = target.result.os.tag;
    const android = target.result.abi == .android;
    const m = b.createModule(.{ .target = target, .optimize = optimize, .link_libc = true, .pic = true });
    includes(b, m);
    // A fast build of the core is -O3, what Zig's ReleaseFast gives Zig code
    // (Zig gives C -O2).
    const fast: []const []const u8 = if (optimize == .fast) &.{"-O3"} else &.{};
    const exported: []const []const u8 = if (shared) &.{ "-DFX_AUDIO_SHARED", "-DFX_AUDIO_BUILD" } else &.{};
    const flags = std.mem.concat(b.allocator, []const u8, &.{ c_flags, fast, exported }) catch @panic("out of memory");
    // One translation unit, which includes the others and the platform's
    // backend: see fluxion_audio_unit.c.
    m.addCSourceFiles(.{ .root = b.path(impl_dir), .files = &.{"fluxion_audio_unit.c"}, .flags = flags });
    // The two decoders, without the checks a safe build puts into C: both
    // shift a byte into the sign of an int, which is right on every target and
    // stops such a build. Their contraction stays clang's own, what the
    // reference decodes were made with; a fast build of them is -O3 too.
    const decoder_flags: []const []const u8 = switch (optimize) {
        .debug => &.{ "-fno-sanitize=undefined", "-O2", "-DNDEBUG", "-fno-stack-protector" },
        .fast => &.{ "-fno-sanitize=undefined", "-O3" },
        else => &.{"-fno-sanitize=undefined"},
    };
    m.addCSourceFiles(.{ .root = b.path(impl_dir), .files = &.{ "fluxion_audio_vorbis.c", "fluxion_audio_mp3.c" }, .flags = decoder_flags });
    // WASAPI's COM is in every Windows; ALSA is opened as the program runs,
    // and `dl` is glibc's home for dlopen before 2.34; OpenSL ES is Android's.
    if (os == .windows) m.linkSystemLibrary("ole32", .{});
    if (os == .linux and !android) {
        m.linkSystemLibrary("dl", .{});
        m.linkSystemLibrary("pthread", .{});
    }
    if (android) m.linkSystemLibrary("OpenSLES", .{});
    const lib = b.addLibrary(.{ .name = name, .linkage = linkage, .root_module = m });
    // Its stack probes (__chkstk_ms on Windows) come from compiler-rt, which a
    // C3 or C program linking the static library would not otherwise have.
    if (!shared) lib.bundle_compiler_rt = true;
    lib.installHeader(b.path(core_dir ++ "fluxion_audio.h"), "fluxion_audio.h");
    lib.installHeader(b.dependency("fluxion_foundation", .{}).path("Code/Foundation/Basics/fluxion_basics.h"), "fluxion_basics.h");
    return lib;
}

/// The oldest processor the library runs on, stated so that it does not depend
/// on the building computer's own: x86-64-v3 (AVX2 and FMA), as the games
/// compiled ahead of time are for. `-Dcpu` names another. A computer of another
/// kind builds for itself.
fn oldestProcessor(b: *std.Build) std.Target.Query {
    if (b.graph.host.result.cpu.arch != .x86_64) return .{};
    return .{ .cpu_model = .{ .explicit = &std.Target.x86.cpu.x86_64_v3 } };
}
