/* SPDX-License-Identifier: MIT OR Apache-2.0 */
/* The mixer, timed: a block of 1024 stereo frames at 48 kHz with 1 to 128
 * voices of samples in memory, with their speeds varied, pitch-shifted, and of
 * Ogg Vorbis and MP3 decoded as they play; a voice played and stopped; WAVE
 * files read; the two decoders alone; a clip loaded.
 *
 *   zig build bench                              timings, printed
 *   zig build bench -- --out audio.json          and written as fluxion-bench-v1
 *   zig build bench -- --only mix --rounds 5     some of them, fewer times
 *
 * Every voice is placed from a fixed seed through the generator the Zig
 * library's bench used (Xoshiro256++ seeded by SplitMix64, and Zig's floats),
 * so both mix the same scenes. Each round repeats until it has taken at least
 * 30 ms; median and 95th percentile of the rounds. */
#include "fluxion_audio.h"
/* The decoders, timed on their own. */
#include "Implementation/fluxion_audio_decoders.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
# define WIN32_LEAN_AND_MEAN
# include <windows.h>
static uint64_t now_ns(void) {
    static LARGE_INTEGER f;
    LARGE_INTEGER t;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return (uint64_t)((double)t.QuadPart * 1e9 / (double)f.QuadPart);
}
#else
# include <time.h>
static uint64_t now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}
#endif

enum { MAX_ROUNDS = 64, MAX_RESULTS = 32, MIX_RATE = 48000, MIX_FRAMES = 1024, CLIP_FRAMES = 2 * MIX_RATE };
#define ROUND_NS 30000000ull
#define BLOCK_NS ((double)MIX_FRAMES * 1e9 / MIX_RATE)
#define FAIL(what) (fprintf(stderr, "%s failed at %s:%d\n", what, __FILE__, __LINE__), exit(1))
#define TRY(call) do { if ((call) != FX_AUDIO_OK) FAIL(#call); } while (0)

static volatile float sink;

/* ---- Zig's DefaultPrng and its floats ----------------------------------------- */

typedef struct prng { uint64_t s[4]; } prng;

static uint64_t rotl(uint64_t x, int k) { return x << k | x >> (64 - k); }

static prng prng_init(uint64_t seed) {
    prng r;
    for (int i = 0; i < 4; i++) {
        uint64_t z = (seed += 0x9e3779b97f4a7c15ull);
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
        r.s[i] = z ^ (z >> 31);
    }
    return r;
}

static uint64_t next(prng *r) {
    uint64_t *s = r->s, result = rotl(s[0] + s[3], 23) + s[0], t = s[1] << 17;
    s[2] ^= s[0], s[3] ^= s[1], s[1] ^= s[2], s[0] ^= s[3], s[2] ^= t, s[3] = rotl(s[3], 45);
    return result;
}

static int clz64(uint64_t x) { return x ? __builtin_clzll(x) : 64; }

/* std.Random.float(f32): 23 bits of mantissa, the exponent from the rest. */
static float rnd(prng *r) {
    uint64_t bits = next(r);
    int lz = clz64(bits);
    if (lz >= 41) {
        lz = 41 + clz64(next(r));
        if (lz == 41 + 64) lz += __builtin_clz((uint32_t)next(r) | 0x7FF);
    }
    uint32_t word = (uint32_t)(126 - lz) << 23 | (uint32_t)(bits & 0x7FFFFF);
    float f;
    memcpy(&f, &word, sizeof f);
    return f;
}

/* std.Random.float(f64): 52 bits of mantissa, likewise. */
static double rnd64(prng *r) {
    uint64_t bits = next(r);
    int lz = clz64(bits);
    if (lz >= 12) {
        lz = 12;
        for (;;) {
            int more = clz64(next(r));
            lz += more;
            if (more != 64 || lz >= 1022) break;
        }
    }
    uint64_t word = (uint64_t)(1022 - lz) << 52 | (bits & 0xFFFFFFFFFFFFFull);
    double d;
    memcpy(&d, &word, sizeof d);
    return d;
}

/* ---- Timing and the fluxion-bench-v1 file ------------------------------------- */

typedef struct result {
    char name[48];
    uint64_t median, p95, iters, bytes;
    char extra[240];
} result;

static result results[MAX_RESULTS];
static int result_count, rounds = 9;
static const char *only;

static bool wants(const char *name) { return !only || strstr(name, only); }

static int compare(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

static double spread(const result *r) { return 100.0 * ((double)r->p95 - (double)r->median) / (double)(r->median ? r->median : 1); }

/* op back to back: enough times a round to take 30 ms, twice first to warm up
 * and to find how many that is. */
static result *measure(const char *name, void (*op)(void *), void *context, uint64_t bytes) {
    op(context);
    uint64_t start = now_ns();
    op(context);
    uint64_t once = now_ns() - start, reps, samples[MAX_ROUNDS];
    once = once ? once : 1;
    reps = (ROUND_NS + once - 1) / once;
    for (int round = 0; round < rounds; round++) {
        uint64_t t = now_ns();
        for (uint64_t i = 0; i < reps; i++) op(context);
        samples[round] = (now_ns() - t) / reps;
    }
    qsort(samples, (size_t)rounds, sizeof *samples, compare);
    int p95 = (rounds * 95 + 99) / 100 - 1;
    if (p95 > rounds - 1) p95 = rounds - 1;
    result *r = &results[result_count++];
    snprintf(r->name, sizeof r->name, "%s", name);
    r->median = samples[rounds / 2], r->p95 = samples[p95], r->iters = reps * (uint64_t)rounds, r->bytes = bytes;
    return r;
}

static void report(result *r) {
    printf("%-46s%9.3f ms%9.3f ms%7.1f%%  %s\n", r->name, (double)r->median / 1e6, (double)r->p95 / 1e6, spread(r), r->extra);
    fflush(stdout);
}

static bool write_json(const char *path) {
    FILE *f = fopen(path, "wb");
    if (!f) return false;
#if defined(__x86_64__) || defined(_M_X64)
    const char *arch = "x86_64";
#elif defined(__aarch64__)
    const char *arch = "aarch64";
#else
    const char *arch = "other";
#endif
    fprintf(f, "{\"schema\": \"fluxion-bench-v1\", \"lib\": \"audio\", \"machine\": {\"cpu\": \"native\", \"arch\": \"%s\"}, \"optimize\": \"ReleaseFast\", \"rounds\": %d,\n \"results\": [\n",
            arch, rounds);
    for (int i = 0; i < result_count; i++) {
        const result *r = &results[i];
        fprintf(f, "  {\"lib\": \"audio\", \"case\": \"%s\", \"better\": \"lower\", \"ns_median\": %llu, \"ns_p95\": %llu, \"bytes\": %llu, \"iters\": %llu, \"extra\": {\"spread_pct\": %.2f%s%s}}%s\n",
                r->name, (unsigned long long)r->median, (unsigned long long)r->p95, (unsigned long long)r->bytes,
                (unsigned long long)r->iters, spread(r), r->extra[0] ? ", " : "", r->extra, i + 1 < result_count ? "," : "");
    }
    fputs(" ]}\n", f);
    fclose(f);
    printf("wrote %s\n", path);
    return true;
}

/* ---- Cases ------------------------------------------------------------------- */

static fx_audio_device *mixer(void) {
    fx_audio_device_desc desc;
    fx_audio_device_desc_init(&desc);
    desc.backend = FX_AUDIO_MIXER;
    fx_audio_device *d;
    TRY(fx_audio_device_create(&desc, &d));
    return d;
}

typedef struct context {
    fx_audio_device *device;
    fx_audio_clip clip;
    fx_audio_clip_desc desc;
    float out[MIX_FRAMES * 2];
    uint64_t decoded;
} context;

static void mix(void *c_) {
    context *c = c_;
    fx_audio_device_mix(c->device, 2, MIX_RATE, c->out, MIX_FRAMES * 2);
    sink = c->out[0];
}

enum variation { PLAIN, SPEED, PITCH };

static void mix_case(const char *name, const fx_audio_clip_desc *desc, uint32_t voices, enum variation variation, prng *random) {
    if (!wants(name)) return;
    static context c;
    c.device = mixer();
    TRY(fx_audio_clip_load(c.device, desc, &c.clip));
    fx_audio_clip_info info;
    fx_audio_clip_get_info(c.device, c.clip, &info);
    double seconds = fx_audio_clip_seconds(info) - 0.05;
    for (uint32_t i = 0; i < voices; i++) {
        fx_audio_play_desc p;
        fx_audio_play_desc_init(&p);
        p.loop = true;
        p.volume = 0.2f + rnd(random) * 0.6f;
        p.pan = rnd(random) * 2 - 1;
        p.start = rnd64(random) * (seconds > 0 ? seconds : 0);
        if (variation == SPEED) p.speed = 0.85f + rnd(random) * 0.3f;
        if (variation == PITCH) p.pitch = 1.25f;
        fx_audio_voice v;
        TRY(fx_audio_play(c.device, c.clip, &p, &v));
    }
    result *r = measure(name, mix, &c, MIX_FRAMES * 2 * sizeof(float));
    snprintf(r->extra, sizeof r->extra,
             "\"voices\": %u, \"frames\": %d, \"rate\": %d, \"clip_rate\": %u, \"ns_per_voice_per_ms\": %.1f, \"cpu_pct\": %.3f",
             voices, MIX_FRAMES, MIX_RATE, info.sample_rate, (double)r->median / voices / (BLOCK_NS / 1e6),
             100 * (double)r->median / BLOCK_NS);
    report(r);
    fx_audio_device_destroy(c.device);
}

static void play_stop(void *c_) {
    context *c = c_;
    fx_audio_voice v;
    TRY(fx_audio_play(c->device, c->clip, NULL, &v));
    fx_audio_device_mix(c->device, 2, MIX_RATE, c->out, 64 * 2);
    fx_audio_stop(c->device, v);
    fx_audio_device_mix(c->device, 2, MIX_RATE, c->out, 64 * 2);
    sink = c->out[0];
}

static void load_clip(void *c_) {
    context *c = c_;
    fx_audio_clip clip;
    TRY(fx_audio_clip_load(c->device, &c->desc, &clip));
    fx_audio_clip_unload(c->device, clip);
}

static void decode_wav(void *c_) {
    context *c = c_;
    fx_audio_wave wave;
    TRY(fx_audio_wav_read(c->desc.bytes, c->desc.size, &wave));
    c->decoded = wave.frames * wave.channels;
    sink = wave.samples[0];
    fx_audio_wave_free(&wave);
}

static void decode_vorbis(void *c_) {
    context *c = c_;
    int error = 0;
    stb_vorbis *v = stb_vorbis_open_memory(c->desc.bytes, (int)c->desc.size, &error, NULL);
    if (!v) FAIL("stb_vorbis_open_memory");
    int channels = stb_vorbis_get_info(v).channels, got;
    uint64_t total = 0;
    float sum = 0;
    while ((got = stb_vorbis_get_samples_float_interleaved(v, channels, c->out, 4096)) > 0) {
        total += (uint64_t)got * channels;
        sum += c->out[got * channels - 1];
    }
    stb_vorbis_close(v);
    c->decoded = total;
    sink = sum;
}

static void decode_mp3(void *c_) {
    context *c = c_;
    static mp3dec_t decoder;
    static float pcm[1152 * 2];
    mp3dec_init(&decoder);
    const uint8_t *bytes = c->desc.bytes;
    uint64_t total = 0;
    float sum = 0;
    for (size_t at = 0; at < c->desc.size;) {
        mp3dec_frame_info_t info = { 0 };
        int count = mp3dec_decode_frame(&decoder, bytes + at, (int)(c->desc.size - at), pcm, &info);
        if (!info.frame_bytes) break;
        if (count > 0) total += (uint64_t)count * info.channels, sum += pcm[count * info.channels - 1];
        at += (size_t)info.frame_bytes;
    }
    c->decoded = total;
    sink = sum;
}

static void decode_case(const char *name, void (*op)(void *), const void *bytes, size_t size) {
    if (!wants(name)) return;
    static context c;
    c.desc.bytes = bytes, c.desc.size = size;
    result *r = measure(name, op, &c, size);
    double seconds = (double)r->median / 1e9;
    snprintf(r->extra, sizeof r->extra, "\"samples_out\": %llu, \"mb_s_out\": %.1f, \"mb_s_in\": %.1f", (unsigned long long)c.decoded,
             (double)c.decoded * sizeof(float) / seconds / 1e6, (double)size / seconds / 1e6);
    report(r);
}

static void *read_file(const char *dir, const char *name, size_t *size) {
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    FILE *f = fopen(path, "rb");
    if (!f) FAIL(path);
    fseek(f, 0, SEEK_END);
    *size = (size_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    void *bytes = malloc(*size);
    if (!bytes || fread(bytes, 1, *size, f) != *size) FAIL(path);
    fclose(f);
    return bytes;
}

int main(int argc, char **argv) {
    const char *out_path = NULL, *data = "Data/UnitTests/Audio";
    for (int i = 1; i < argc; i++) {
        const char *value = i + 1 < argc ? argv[i + 1] : "";
        if (!strcmp(argv[i], "--out")) out_path = value, i++;
        else if (!strcmp(argv[i], "--data")) data = value, i++;
        else if (!strcmp(argv[i], "--only")) only = value, i++;
        else if (!strcmp(argv[i], "--rounds")) rounds = atoi(value), i++;
        else if (!strcmp(argv[i], "--quick")) rounds = 5;
        else return fprintf(stderr, "unknown argument: %s\n", argv[i]), 1;
    }
    rounds = rounds < 1 ? 1 : rounds > MAX_ROUNDS ? MAX_ROUNDS : rounds;
    printf("%-46s%12s%12s%8s\n", "case", "median", "p95", "spread");

    prng random = prng_init(0xA0D105EEDull);
    static float planar[CLIP_FRAMES * 2];
    for (size_t f = 0; f < CLIP_FRAMES; f++) {
        float t = (float)f / MIX_RATE;
        float tone = 0.2f * sinf(t * 2 * 3.14159265358979323846f * 220) + 0.15f * sinf(t * 2 * 3.14159265358979323846f * 330);
        planar[f] = tone + (rnd(&random) - 0.5f) * 0.1f;
        planar[CLIP_FRAMES + f] = tone + (rnd(&random) - 0.5f) * 0.1f;
    }
    size_t ogg_size, mp3_size;
    void *ogg = read_file(data, "tone.ogg", &ogg_size), *mp3 = read_file(data, "tone.mp3", &mp3_size);

    fx_audio_clip_desc pcm, vorbis, mpeg;
    fx_audio_clip_desc_init(&pcm, FX_AUDIO_PCM_F32);
    pcm.samples = planar, pcm.count = CLIP_FRAMES * 2, pcm.sample_rate = MIX_RATE;
    fx_audio_clip_desc_init(&vorbis, FX_AUDIO_VORBIS);
    vorbis.bytes = ogg, vorbis.size = ogg_size;
    fx_audio_clip_desc_init(&mpeg, FX_AUDIO_MP3);
    mpeg.bytes = mp3, mpeg.size = mp3_size;

    static const uint32_t counts[] = { 1, 8, 32, 128 };
    for (int i = 0; i < 4; i++) {
        char name[48];
        snprintf(name, sizeof name, "mix-pcm-voices-%u", counts[i]);
        mix_case(name, &pcm, counts[i], PLAIN, &random);
    }
    mix_case("mix-pcm-voices-32-speed-varied", &pcm, 32, SPEED, &random);
    mix_case("mix-pcm-voices-8-pitch-shifted", &pcm, 8, PITCH, &random);
    mix_case("mix-vorbis-voices-8", &vorbis, 8, PLAIN, &random);
    mix_case("mix-vorbis-voices-32", &vorbis, 32, PLAIN, &random);
    mix_case("mix-mp3-voices-8", &mpeg, 8, PLAIN, &random);
    mix_case("mix-mp3-voices-32", &mpeg, 32, PLAIN, &random);

    {
        static context c;
        c.device = mixer();
        const struct { const char *name; const fx_audio_clip_desc *desc; } cases[] = {
            { "play-stop-pcm-voice", &pcm }, { "play-stop-vorbis-voice", &vorbis }, { "play-stop-mp3-voice", &mpeg } };
        for (int i = 0; i < 3; i++) {
            if (!wants(cases[i].name)) continue;
            TRY(fx_audio_clip_load(c.device, cases[i].desc, &c.clip));
            result *r = measure(cases[i].name, play_stop, &c, 0);
            snprintf(r->extra, sizeof r->extra, "\"frames\": 64");
            report(r);
        }
        fx_audio_device_destroy(c.device);
    }
    {
        enum { FRAMES = 10 * MIX_RATE };
        static int16_t samples[FRAMES * 2];
        static float floats[FRAMES * 2];
        for (size_t k = 0; k < FRAMES * 2; k++) {
            float x = planar[(k / 2) % CLIP_FRAMES + (k % 2) * CLIP_FRAMES];
            samples[k] = (int16_t)((x < -1 ? -1 : x > 1 ? 1 : x) * 32767);
            floats[k] = (float)samples[k] / 32768;
        }
        void *file;
        size_t size;
        TRY(fx_audio_wav_write(samples, FRAMES * 2, FX_AUDIO_WAV_S16, 2, MIX_RATE, &file, &size));
        decode_case("decode-wav-s16-stereo-10s", decode_wav, file, size);
        fx_audio_free(file);
        TRY(fx_audio_wav_write(floats, FRAMES * 2, FX_AUDIO_WAV_F32, 2, MIX_RATE, &file, &size));
        decode_case("decode-wav-f32-stereo-10s", decode_wav, file, size);
        fx_audio_free(file);
    }
    decode_case("decode-vorbis-tone", decode_vorbis, ogg, ogg_size);
    decode_case("decode-mp3-tone", decode_mp3, mp3, mp3_size);
    {
        static context c;
        c.device = mixer();
        const struct { const char *name; const fx_audio_clip_desc *desc; size_t size; } cases[] = {
            { "load-clip-mp3-tone", &mpeg, mp3_size }, { "load-clip-vorbis-tone", &vorbis, ogg_size } };
        for (int i = 0; i < 2; i++) {
            if (!wants(cases[i].name)) continue;
            c.desc = *cases[i].desc;
            result *r = measure(cases[i].name, load_clip, &c, cases[i].size);
            snprintf(r->extra, sizeof r->extra, "\"file_bytes\": %zu", cases[i].size);
            report(r);
        }
        fx_audio_device_destroy(c.device);
    }

    free(ogg), free(mp3);
    if (out_path && !write_json(out_path)) return fprintf(stderr, "%s could not be written\n", out_path), 1;
    return 0;
}
