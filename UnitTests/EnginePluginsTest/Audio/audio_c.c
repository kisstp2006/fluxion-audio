/* SPDX-License-Identifier: MIT OR Apache-2.0 */
/* The C API from C: devices and openers, handles, the mixer's voices, submixes,
 * oscillators and decoders, and WAVE files, as the Zig library's tests asked
 * them; then the scenes, to the bit against the Zig library's trace.
 *
 *     fluxion-audio-c-tests <Data/UnitTests/Audio> */

#include <math.h>
#include <stdio.h>
#include <string.h>
#include "audio_scenes.h"
#include "fluxion_test.h"

static bool near(double a, double b, double tolerance) { return fabs(a - b) <= tolerance; }
#define OK(call) FX_REQUIRE((call) == FX_AUDIO_OK)

static fx_audio_device *open_on(fx_audio_backend backend) {
    fx_audio_device_desc desc;
    fx_audio_device_desc_init(&desc);
    desc.backend = backend;
    fx_audio_device *d;
    OK(fx_audio_device_create(&desc, &d));
    return d;
}
/* A mono clip of `n` 16-bit samples at 44100. */
static fx_audio_clip mono(fx_audio_device *d, const int16_t *samples, size_t n) {
    fx_audio_clip_desc desc;
    fx_audio_clip_desc_init(&desc, FX_AUDIO_PCM_S16);
    desc.bytes = samples, desc.size = n * 2, desc.channels = 1;
    fx_audio_clip clip;
    OK(fx_audio_clip_load(d, &desc, &clip));
    return clip;
}
static fx_audio_voice play(fx_audio_device *d, fx_audio_clip clip, fx_audio_play_desc p) {
    fx_audio_voice v;
    OK(fx_audio_play(d, clip, &p, &v));
    return v;
}
/* Defaults first, then what the case sets, over them. */
#pragma clang diagnostic ignored "-Winitializer-overrides"
#define PLAY(...) ((fx_audio_play_desc){ .volume = 1, .pitch = 1, .speed = 1, __VA_ARGS__ })
static void mix(fx_audio_device *d, float *out, size_t n) { fx_audio_device_mix(d, 1, 44100, out, n); }
static fx_audio_voice_status status(fx_audio_device *d, fx_audio_voice v) {
    fx_audio_voice_status s;
    fx_audio_voice_get_status(d, v, &s);
    return s;
}
static fx_audio_submix submix(fx_audio_device *d, float volume, fx_audio_submix output) {
    fx_audio_submix s;
    OK(fx_audio_submix_create(d, volume, output, &s));
    return s;
}

/* ---- Devices and handles ----------------------------------------------------- */

static fx_audio_status refuses(const fx_audio_device_desc *desc, void **impl, const fx_audio_backend_vtable **vt) {
    (void)desc, (void)impl, (void)vt;
    return FX_AUDIO_NO_DEVICE;
}

static void test_devices(void) {
    FX_CHECK(fx_audio_abi_version() == FX_AUDIO_ABI_VERSION);
    fx_audio_backend tags[8];
    size_t count = fx_audio_available(tags, 8);
    FX_CHECK(count == 3 && tags[0] == FX_AUDIO_NONE && tags[1] == FX_AUDIO_MIXER);
    static const char *const names[] = { "none", "mixer", "wasapi", "alsa", "opensl", "web" };
    for (size_t i = 0; i < count; i++) {
        fx_audio_opener opener;
        FX_CHECK(fx_audio_opener_of(tags[i], &opener) && opener.tag == tags[i] && !strcmp(opener.name, names[tags[i]]));
    }
    fx_audio_opener opener;
    FX_CHECK(!fx_audio_opener_of(FX_AUDIO_OTHER, &opener));
    fx_audio_device_desc desc;
    fx_audio_device_desc_init(&desc);
    desc.backend = FX_AUDIO_OTHER;
    fx_audio_device *d;
    FX_CHECK(fx_audio_device_create(&desc, &d) == FX_AUDIO_UNSUPPORTED);

    /* A caller's own opener, under its own name, makes a working device. */
    FX_REQUIRE(fx_audio_opener_of(FX_AUDIO_NONE, &opener));
    fx_audio_opener mine = { "mine", FX_AUDIO_OTHER, opener.open };
    OK(fx_audio_device_create_with(&desc, &mine, &d));
    fx_audio_info info;
    fx_audio_device_info(d, &info);
    FX_CHECK(info.backend == FX_AUDIO_OTHER && !strcmp(info.name, "mine") && !strcmp(info.device_name, "nothing at all"));
    fx_audio_clip_desc clip_desc;
    fx_audio_clip_desc_init(&clip_desc, FX_AUDIO_PCM_S16);
    fx_audio_clip clip;
    OK(fx_audio_clip_load(d, &clip_desc, &clip));
    fx_audio_voice voice = play(d, clip, PLAY());
    FX_CHECK(!status(d, voice).playing);
    fx_audio_stop(d, voice);
    fx_audio_clip_unload(d, clip);
    FX_CHECK(fx_audio_voice_set_volume(d, voice, 0.5f) == FX_AUDIO_INVALID_HANDLE);
    FX_CHECK(!status(d, voice).playing);
    fx_audio_device_destroy(d);

    /* One that refuses leaves nothing behind. */
    fx_audio_opener absent = { "absent", FX_AUDIO_OTHER, refuses };
    FX_CHECK(fx_audio_device_create_with(&desc, &absent, &d) == FX_AUDIO_NO_DEVICE);

    /* The mixer, by its opener as by its tag. */
    d = open_on(FX_AUDIO_MIXER);
    fx_audio_device_info(d, &info);
    FX_CHECK(info.backend == FX_AUDIO_MIXER && !strcmp(info.name, "mixer") && !strcmp(info.device_name, "mixer graph, no sound device"));
    fx_audio_device_destroy(d);

    /* What is left playing, loaded or made is let go of with the device. */
    d = open_on(FX_AUDIO_NONE);
    fx_audio_clip_desc_init(&clip_desc, FX_AUDIO_VORBIS);
    OK(fx_audio_clip_load(d, &clip_desc, &clip));
    play(d, clip, PLAY());
    submix(d, 1, 0);
    fx_audio_device_destroy(d);
    fx_audio_device_destroy(NULL);
}

static void test_submix_handles(void) {
    fx_audio_device *d = open_on(FX_AUDIO_NONE);
    fx_audio_submix group = submix(d, 1, 0), music = submix(d, 1, group);
    OK(fx_audio_submix_set_output(d, music, group));
    fx_audio_submix_destroy(d, group);
    FX_CHECK(fx_audio_submix_set_volume(d, group, 1) == FX_AUDIO_INVALID_HANDLE);
    FX_CHECK(fx_audio_submix_set_output(d, music, group) == FX_AUDIO_INVALID_HANDLE);
    OK(fx_audio_submix_set_volume(d, music, 1));
    fx_audio_submix spare;
    FX_CHECK(fx_audio_submix_create(d, 1, group, &spare) == FX_AUDIO_INVALID_HANDLE);
    int16_t silence[2] = { 0 };
    FX_CHECK(fx_audio_play(d, mono(d, silence, 2), &PLAY(.output = group), &(fx_audio_voice){ 0 }) == FX_AUDIO_INVALID_HANDLE);
    fx_audio_device_destroy(d);
}

/* ---- The mixer ------------------------------------------------------------------- */

static void test_mixing(void) {
    fx_audio_device *d = open_on(FX_AUDIO_MIXER);
    const int16_t tone[] = { 16384, -16384, 16384, -16384 };
    float out[4];
    /* Unity gain passes it straight through; at pitch 1 too. */
    for (int pitched = 0; pitched < 2; pitched++) {
        fx_audio_voice v = play(d, mono(d, tone, 4), PLAY(.pitch = 1));
        mix(d, out, 4);
        FX_CHECK(near(out[0], 0.5, 1e-3) && near(out[1], -0.5, 1e-3) && near(out[2], 0.5, 1e-3) && near(out[3], -0.5, 1e-3));
        fx_audio_stop(d, v);
    }
    /* Gain scales it, and stopping silences it. */
    fx_audio_voice v = play(d, mono(d, tone, 1), PLAY(.volume = 0.5f));
    mix(d, out, 1);
    FX_CHECK(near(out[0], 0.25, 1e-3));
    fx_audio_stop(d, v);
    mix(d, out, 1);
    FX_CHECK(out[0] == 0);
    /* A clip played out says so. */
    v = play(d, mono(d, (const int16_t[]){ 100, 200 }, 2), PLAY());
    mix(d, out, 1);
    FX_CHECK(status(d, v).playing);
    mix(d, out, 1);
    FX_CHECK(!status(d, v).playing);
    fx_audio_stop(d, v);
    /* What is not Vorbis or MP3 is refused. */
    fx_audio_clip_desc desc;
    fx_audio_clip clip;
    fx_audio_clip_desc_init(&desc, FX_AUDIO_VORBIS);
    desc.bytes = "not an ogg vorbis file", desc.size = 22;
    FX_CHECK(fx_audio_clip_load(d, &desc, &clip) == FX_AUDIO_DECODE_FAILED);
    desc.format = FX_AUDIO_MP3;
    FX_CHECK(fx_audio_clip_load(d, &desc, &clip) == FX_AUDIO_DECODE_FAILED);
    fx_audio_device_destroy(d);
}

static void test_pitch(void) {
    fx_audio_device *d = open_on(FX_AUDIO_MIXER);
    /* Shifted, past the FFT's own latency: finite, within -1 and 1, not silent. */
    static int16_t tone[4096];
    float t = 0;
    for (size_t i = 0; i < 4096; i++, t += 2.0f * 3.14159265f * 220.0f / 44100.0f) tone[i] = (int16_t)(sinf(t) * 16384.0f);
    fx_audio_voice v = play(d, mono(d, tone, 4096), PLAY(.pitch = 1.5f));
    static float out[4096];
    mix(d, out, 4096);
    bool heard = false, finite = true;
    for (size_t i = 0; i < 4096; i++) {
        finite = finite && isfinite(out[i]) && out[i] >= -1 && out[i] <= 1;
        heard = heard || out[i] != 0;
    }
    FX_CHECK(finite && heard);
    fx_audio_stop(d, v);
    /* Set on a voice already playing. */
    v = play(d, mono(d, tone, 64), PLAY());
    OK(fx_audio_voice_set_pitch(d, v, 0.5f));
    mix(d, out, 64);
    for (size_t i = 0; i < 64; i++) FX_CHECK(isfinite(out[i]));
    fx_audio_device_destroy(d);
}

static void test_oscillators(void) {
    fx_audio_device *d = open_on(FX_AUDIO_MIXER);
    fx_audio_oscillator_desc desc;
    fx_audio_oscillator_desc_init(&desc);
    desc.amplitude = 0.8f;
    fx_audio_clip clip;
    OK(fx_audio_oscillator_load(d, &desc, &clip));
    fx_audio_voice v = play(d, clip, PLAY());
    float out[256];
    mix(d, out, 256);
    bool heard = false;
    for (size_t i = 0; i < 256; i++) {
        FX_CHECK(out[i] >= -0.8001f && out[i] <= 0.8001f);
        heard = heard || out[i] != 0;
    }
    FX_CHECK(heard && status(d, v).playing);
    fx_audio_stop(d, v);
    /* One frame long, it ends with the mix that played it. */
    desc = (fx_audio_oscillator_desc){ FX_AUDIO_SQUARE, 100, 0.5f, 1.0f / 44100.0f, 44100 };
    FX_CHECK(fx_audio_oscillator_frames(&desc) == 1);
    OK(fx_audio_oscillator_load(d, &desc, &clip));
    fx_audio_clip_info info;
    FX_CHECK(fx_audio_clip_get_info(d, clip, &info) && info.frames == 1);
    v = play(d, clip, PLAY());
    mix(d, out, 1);
    FX_CHECK(near(fabsf(out[0]), 0.5, 1e-3) && !status(d, v).playing && status(d, v).ends == 1);
    fx_audio_device_destroy(d);
}

static void test_submixes(void) {
    fx_audio_device *d = open_on(FX_AUDIO_MIXER);
    float out[1];
    const int16_t loud[] = { 16384, 16384, 16384, 16384 };
    /* A submix's volume reaches what plays through it. */
    fx_audio_submix music = submix(d, 0.5f, 0);
    fx_audio_voice v = play(d, mono(d, loud, 2), PLAY(.output = music));
    mix(d, out, 1);
    FX_CHECK(near(out[0], 0.25, 1e-3));
    OK(fx_audio_submix_set_volume(d, music, 1));
    mix(d, out, 1);
    FX_CHECK(near(out[0], 0.5, 1e-3));
    fx_audio_stop(d, v);
    /* Chained, before the master. */
    fx_audio_submix group = submix(d, 0.5f, 0), inner = submix(d, 0.5f, group);
    v = play(d, mono(d, loud, 1), PLAY(.output = inner));
    mix(d, out, 1);
    FX_CHECK(near(out[0], 0.125, 1e-3));
    fx_audio_stop(d, v);
    /* Moved into one as it plays, and out again. */
    fx_audio_submix quiet = submix(d, 0.5f, 0);
    v = play(d, mono(d, loud, 4), PLAY());
    mix(d, out, 1);
    FX_CHECK(near(out[0], 0.5, 1e-3));
    OK(fx_audio_voice_set_output(d, v, quiet));
    mix(d, out, 1);
    FX_CHECK(near(out[0], 0.25, 1e-3));
    OK(fx_audio_voice_set_output(d, v, 0));
    mix(d, out, 1);
    FX_CHECK(near(out[0], 0.5, 1e-3));
    fx_audio_device_destroy(d);
}

static void test_voices(void) {
    fx_audio_device *d = open_on(FX_AUDIO_MIXER);
    const int16_t ramp[] = { 8192, 16384, 24576, 32767 };
    float out[16];
    /* Looping goes round without a gap and never ends. */
    fx_audio_voice v = play(d, mono(d, ramp, 3), PLAY(.loop = true));
    mix(d, out, 7);
    const float want[] = { 0.25f, 0.5f, 0.75f, 0.25f, 0.5f, 0.75f, 0.25f };
    for (int i = 0; i < 7; i++) FX_CHECK(near(out[i], want[i], 1e-3));
    fx_audio_voice_status s = status(d, v);
    FX_CHECK(s.playing && s.ends == 0 && near(s.position, 1.0 / 44100.0, 1e-9));
    fx_audio_stop(d, v);
    /* Played out, it says it ended, and where it is is said at once. */
    const int16_t flat[] = { 16384, 16384, 16384 };
    v = play(d, mono(d, flat, 3), PLAY());
    FX_CHECK(status(d, v).playing);
    mix(d, out, 2);
    FX_CHECK(near(status(d, v).position, 2.0 / 44100.0, 1e-9));
    mix(d, out, 2);
    s = status(d, v);
    FX_CHECK(!s.playing && s.ends == 1 && near(out[1], 0, 1e-3));
    fx_audio_stop(d, v);
    /* Paused, it holds its place and goes on from it. */
    v = play(d, mono(d, ramp, 4), PLAY());
    mix(d, out, 1);
    FX_CHECK(near(out[0], 0.25, 1e-3));
    OK(fx_audio_voice_set_paused(d, v, true));
    FX_CHECK(!status(d, v).playing);
    mix(d, out, 1);
    FX_CHECK(out[0] == 0);
    OK(fx_audio_voice_set_paused(d, v, false));
    mix(d, out, 1);
    FX_CHECK(near(out[0], 0.5, 1e-3));
    fx_audio_stop(d, v);
    /* Started where asked, held there, and sought. */
    v = play(d, mono(d, ramp, 4), PLAY(.start = 2.0 / 44100.0, .paused = true));
    FX_CHECK(!status(d, v).playing && near(status(d, v).position, 2.0 / 44100.0, 1e-9));
    OK(fx_audio_voice_set_paused(d, v, false));
    mix(d, out, 1);
    FX_CHECK(near(out[0], 0.75, 1e-3));
    OK(fx_audio_voice_seek(d, v, 1.0 / 44100.0));
    mix(d, out, 1);
    FX_CHECK(near(out[0], 0.5, 1e-3));
    fx_audio_stop(d, v);
    /* Twice the speed, half the time. */
    int16_t quarter[64];
    for (int i = 0; i < 64; i++) quarter[i] = 8192;
    v = play(d, mono(d, quarter, 64), PLAY(.speed = 2));
    mix(d, out, 16);
    FX_CHECK(near(status(d, v).position, 32.0 / 44100.0, 1e-9));
    for (int i = 0; i < 16; i++) FX_CHECK(near(out[i], 0.25, 1e-3));
    OK(fx_audio_voice_set_speed(d, v, 0.5f));
    mix(d, out, 16);
    FX_CHECK(near(status(d, v).position, 40.0 / 44100.0, 1e-9));
    /* A clip let go of stops what plays it first. */
    fx_audio_clip clip = mono(d, quarter, 8);
    v = play(d, clip, PLAY());
    fx_audio_clip_unload(d, clip);
    FX_CHECK(fx_audio_voice_set_volume(d, v, 0.5f) == FX_AUDIO_INVALID_HANDLE);
    fx_audio_device_destroy(d);
}

static void test_mp3(const audio_file *mp3) {
    fx_audio_device *d = open_on(FX_AUDIO_MIXER);
    fx_audio_clip_desc desc;
    fx_audio_clip_desc_init(&desc, FX_AUDIO_MP3);
    desc.bytes = mp3->bytes, desc.size = mp3->size;
    fx_audio_clip clip;
    OK(fx_audio_clip_load(d, &desc, &clip));
    fx_audio_clip_info info;
    FX_REQUIRE(fx_audio_clip_get_info(d, clip, &info));
    FX_CHECK(info.channels == 1 && info.sample_rate == 22050 && near(fx_audio_clip_seconds(info), 0.25, 0.01));
    fx_audio_voice v = play(d, clip, PLAY());
    /* The encoder's delay left out, the tone starts at once. */
    static float out[8192];
    fx_audio_device_mix(d, 1, 22050, out, 64);
    float loudest = 0;
    for (int i = 32; i < 64; i++) loudest = fmaxf(loudest, fabsf(out[i]));
    FX_CHECK(loudest > 0.05f);
    fx_audio_device_mix(d, 1, 22050, out, 8192);
    FX_CHECK(status(d, v).ends == 1);
    OK(fx_audio_voice_set_looping(d, v, true));
    OK(fx_audio_voice_seek(d, v, 0.2));
    OK(fx_audio_voice_set_paused(d, v, false));
    fx_audio_device_mix(d, 1, 22050, out, 8192);
    FX_CHECK(status(d, v).playing && status(d, v).ends == 1);
    fx_audio_device_destroy(d);
}

/* ---- WAVE files -------------------------------------------------------------- */

static fx_audio_wave wave_of(const void *samples, size_t n, fx_audio_wav_encoding encoding, uint16_t channels, uint32_t rate) {
    void *file;
    size_t size;
    OK(fx_audio_wav_write(samples, n, encoding, channels, rate, &file, &size));
    fx_audio_wave wave;
    OK(fx_audio_wav_read(file, size, &wave));
    fx_audio_free(file);
    return wave;
}

static void test_wav(void) {
    fx_audio_wave wave = wave_of((const int16_t[]){ 16384, -16384, 8192, 0 }, 4, FX_AUDIO_WAV_S16, 2, 22050);
    FX_CHECK(wave.channels == 2 && wave.sample_rate == 22050 && wave.frames == 2);
    FX_CHECK(wave.samples[0] == 0.5f && wave.samples[1] == 0.25f && wave.samples[2] == -0.5f && wave.samples[3] == 0);
    fx_audio_wave_free(&wave);
    /* Every size reads to the same values. */
    const uint8_t u8[] = { 192, 64 };
    const int32_t s24[] = { 4194304, -4194304 }, s32[] = { 1073741824, -1073741824 };
    const float f32[] = { 0.5f, -0.5f };
    const double f64[] = { 0.5, -0.5 };
    const void *cases[] = { u8, s24, s32, f32, f64 };
    const fx_audio_wav_encoding encodings[] = { FX_AUDIO_WAV_U8, FX_AUDIO_WAV_S24, FX_AUDIO_WAV_S32, FX_AUDIO_WAV_F32, FX_AUDIO_WAV_F64 };
    for (int i = 0; i < 5; i++) {
        wave = wave_of(cases[i], 2, encodings[i], 1, 44100);
        FX_CHECK(near(wave.samples[0], 0.5, 1e-3) && near(wave.samples[1], -0.5, 1e-3));
        fx_audio_wave_free(&wave);
    }
    /* What is no WAVE file, or one compressed, says so. */
    FX_CHECK(fx_audio_wav_read("OggS nothing like it", 20, &wave) == FX_AUDIO_DECODE_FAILED);
    void *file;
    size_t size;
    OK(fx_audio_wav_write((const int16_t[]){ 0 }, 1, FX_AUDIO_WAV_S16, 1, 8000, &file, &size));
    ((uint8_t *)file)[20] = 0x11;
    FX_CHECK(fx_audio_wav_read(file, size, &wave) == FX_AUDIO_UNSUPPORTED);
    fx_audio_free(file);
    /* Any backend reads one, and says what it is. */
    fx_audio_device *d = open_on(FX_AUDIO_NONE);
    static int16_t silence[44100];
    OK(fx_audio_wav_write(silence, 44100, FX_AUDIO_WAV_S16, 2, 22050, &file, &size));
    fx_audio_clip_desc desc;
    fx_audio_clip_desc_init(&desc, FX_AUDIO_WAV);
    desc.bytes = file, desc.size = size;
    fx_audio_clip clip;
    OK(fx_audio_clip_load(d, &desc, &clip));
    fx_audio_free(file);
    fx_audio_clip_info info;
    FX_CHECK(fx_audio_clip_get_info(d, clip, &info) && info.channels == 2 && info.frames == 22050);
    FX_CHECK(near(fx_audio_clip_seconds(info), 1, 1e-4));
    desc.bytes = "not a wave", desc.size = 10;
    FX_CHECK(fx_audio_clip_load(d, &desc, &clip) == FX_AUDIO_DECODE_FAILED);
    fx_audio_device_destroy(d);
}

/* ---- Running them ---------------------------------------------------------------- */

static audio_file load(const char *dir, const char *name) {
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    FILE *file = fopen(path, "rb");
    FX_REQUIRE(file);
    fseek(file, 0, SEEK_END);
    audio_file f = { NULL, (size_t)ftell(file) };
    fseek(file, 0, SEEK_SET);
    FX_REQUIRE((f.bytes = malloc(f.size)) && fread(f.bytes, 1, f.size, file) == f.size);
    fclose(file);
    return f;
}

/* ---- Speakers ----------------------------------------------------------------- */

enum { SPEAKER_FRAMES = 64, SPEAKER_RATE = 44100, MOST_SPEAKERS = 8 };

/* How loud each of `speakers` is, from a clip of `channels` that is all ones, panned to `pan`. */
static void speakers_hear(uint32_t channels, uint32_t speakers, float pan, float *loudness) {
    fx_audio_device *d = open_on(FX_AUDIO_MIXER);
    float ones[SPEAKER_FRAMES * MOST_SPEAKERS], out[SPEAKER_FRAMES * MOST_SPEAKERS];
    for (size_t i = 0; i < sizeof ones / sizeof *ones; i++) ones[i] = 1;
    fx_audio_clip_desc desc;
    fx_audio_clip_desc_init(&desc, FX_AUDIO_PCM_F32);
    desc.samples = ones, desc.count = SPEAKER_FRAMES * channels, desc.channels = channels, desc.sample_rate = SPEAKER_RATE;
    fx_audio_clip clip;
    OK(fx_audio_clip_load(d, &desc, &clip));
    play(d, clip, PLAY(.pan = pan, .loop = true));
    fx_audio_device_mix(d, speakers, SPEAKER_RATE, out, SPEAKER_FRAMES * speakers);
    for (uint32_t c = 0; c < speakers; c++) loudness[c] = out[c * SPEAKER_FRAMES + SPEAKER_FRAMES / 2];
    fx_audio_device_destroy(d);
}

static void test_speakers(void) {
    static const uint32_t counts[] = { 1, 2, 3, 4, 5, 6, 7, 8 };
    enum { COUNTS = sizeof counts / sizeof *counts };
    float heard[MOST_SPEAKERS];
    /* No clip is silent on any speakers. */
    for (size_t i = 0; i < COUNTS; i++)
        for (size_t k = 0; k < COUNTS; k++) {
            speakers_hear(counts[i], counts[k], 0, heard);
            float loudest = 0;
            for (uint32_t c = 0; c < counts[k]; c++) loudest = fmaxf(loudest, heard[c]);
            FX_CHECK(loudest >= 1);
        }
    /* One channel and two are heard from the front pair of eight, and from nowhere else. */
    for (uint32_t channels = 1; channels <= 2; channels++) {
        speakers_hear(channels, 8, 0, heard);
        FX_CHECK(heard[0] == 1 && heard[1] == 1);
        for (uint32_t c = 2; c < 8; c++) FX_CHECK(heard[c] == 0);
    }
    /* Four are the front and the back pair of eight. */
    speakers_hear(4, 8, 0, heard);
    FX_CHECK(heard[0] == 1 && heard[1] == 1 && heard[2] == 0 && heard[3] == 0 && heard[4] == 1 && heard[5] == 1 && heard[6] == 0);
    /* A pan goes to its side on two speakers and on eight, and leaves the centre and the low one. */
    for (uint32_t speakers = 2; speakers <= 8; speakers += 6) {
        speakers_hear(2, speakers, -1, heard);
        FX_CHECK(heard[0] == 1 && heard[1] == 0);
        speakers_hear(1, speakers, -1, heard);
        FX_CHECK(heard[0] == 1 && heard[1] == 0);
        speakers_hear(2, speakers, 0.25f, heard);
        FX_CHECK(heard[0] == 0.75f && heard[1] == 1);
    }
    speakers_hear(8, 8, 1, heard);
    for (uint32_t c = 0; c < 8; c++) FX_CHECK(heard[c] == (c == 0 || c == 4 || c == 6 ? 0 : 1));
}

int main(int argc, char **argv) {
    FX_REQUIRE(argc == 2);
    audio_file trace = load(argv[1], "zig_trace.bin"), ogg = load(argv[1], "tone.ogg"), mp3 = load(argv[1], "tone.mp3");
    test_devices();
    test_submix_handles();
    test_mixing();
    test_pitch();
    test_oscillators();
    test_submixes();
    test_voices();
    test_speakers();
    test_mp3(&mp3);
    test_wav();
    FX_CHECK(audio_scenes_match(&trace, &ogg, &mp3));
    free(trace.bytes), free(ogg.bytes), free(mp3.bytes);
    return fx_test_result("fluxion-audio C API");
}
