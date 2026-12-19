/* SPDX-License-Identifier: MIT OR Apache-2.0 */
/* The scenes the Zig library traced, played again through the C API and held
 * to its trace word for word: sine, cosine and arc tangent over the whole
 * range, then voices, pitch shifts, submixes, oscillators, every channel
 * layout, both decoders and every WAVE encoding. The PRNG is the trace's. */

#include <math.h>
#include <string.h>
#include "audio_scenes.h"
#include "fluxion_audio_internal.h"
#include "fluxion_test.h"

typedef struct trace { uint32_t *words; size_t count, capacity; } trace;
static trace out;

static void word(uint32_t w) {
    if (out.count == out.capacity) {
        out.capacity = out.capacity ? out.capacity * 2 : 1 << 16;
        FX_REQUIRE((out.words = realloc(out.words, out.capacity * sizeof *out.words)));
    }
    out.words[out.count++] = w;
}
static void floats(const float *data, size_t n) {
    word(1);
    word((uint32_t)n);
    for (size_t i = 0; i < n; i++) {
        uint32_t bits;
        memcpy(&bits, data + i, 4);
        word(bits);
    }
}
static void status(fx_audio_device *d, fx_audio_voice v) {
    fx_audio_voice_status s;
    fx_audio_voice_get_status(d, v, &s);
    uint64_t bits;
    memcpy(&bits, &s.position, 8);
    word(2), word(s.playing), word((uint32_t)bits), word((uint32_t)(bits >> 32)), word(s.ends);
}
static fx_audio_clip_info info(fx_audio_device *d, fx_audio_clip c) {
    fx_audio_clip_info i;
    FX_REQUIRE(fx_audio_clip_get_info(d, c, &i));
    word(3), word(i.channels), word(i.sample_rate), word((uint32_t)i.frames);
    return i;
}

static uint64_t state;
static uint32_t next(void) {
    state = state * 6364136223846793005ull + 1442695040888963407ull;
    return (uint32_t)(state >> 32);
}
static float unit(void) { return (float)(next() >> 8) * (1.0f / 16777216.0f); }

/* Planar sound: a sawtooth a channel, and noise over it. Freed by the caller. */
static float *sound(size_t frames, uint32_t channels, uint32_t rate, float freq) {
    float *s = malloc(frames * channels * sizeof *s);
    FX_REQUIRE(s);
    for (uint32_t c = 0; c < channels; c++)
        for (size_t f = 0; f < frames; f++) {
            float x = (float)f * freq * (float)(c + 1) / (float)rate;
            s[c * frames + f] = (x - floorf(x)) * 0.6f - 0.3f + (unit() - 0.5f) * 0.2f;
        }
    return s;
}

static fx_audio_device *mixer(void) {
    fx_audio_device_desc desc;
    fx_audio_device_desc_init(&desc);
    desc.backend = FX_AUDIO_MIXER;
    fx_audio_device *d;
    FX_REQUIRE(fx_audio_device_create(&desc, &d) == FX_AUDIO_OK);
    return d;
}
static fx_audio_clip pcm(fx_audio_device *d, float *samples, size_t frames, uint32_t channels, uint32_t rate) {
    fx_audio_clip_desc desc;
    fx_audio_clip_desc_init(&desc, FX_AUDIO_PCM_F32);
    desc.samples = samples, desc.count = frames * channels, desc.channels = channels, desc.sample_rate = rate;
    fx_audio_clip clip;
    FX_REQUIRE(fx_audio_clip_load(d, &desc, &clip) == FX_AUDIO_OK);
    free(samples);
    return clip;
}
static fx_audio_clip bytes(fx_audio_device *d, fx_audio_clip_format format, const void *data, size_t size) {
    fx_audio_clip_desc desc;
    fx_audio_clip_desc_init(&desc, format);
    desc.bytes = data, desc.size = size;
    fx_audio_clip clip;
    FX_REQUIRE(fx_audio_clip_load(d, &desc, &clip) == FX_AUDIO_OK);
    return clip;
}
static fx_audio_voice play(fx_audio_device *d, fx_audio_clip clip, fx_audio_play_desc p) {
    fx_audio_voice v;
    FX_REQUIRE(fx_audio_play(d, clip, &p, &v) == FX_AUDIO_OK);
    return v;
}
/* fx_audio_play_desc_init's, then what the scene sets. */
/* Defaults first, then what the case sets, over them. */
#pragma clang diagnostic ignored "-Winitializer-overrides"
#define PLAY(...) ((fx_audio_play_desc){ .volume = 1, .pitch = 1, .speed = 1, __VA_ARGS__ })
#define OK(call) FX_REQUIRE((call) == FX_AUDIO_OK)

static void block(fx_audio_device *d, size_t frames, uint32_t channels, uint32_t rate) {
    float *buf = malloc(frames * channels * sizeof *buf);
    FX_REQUIRE(buf);
    fx_audio_device_mix(d, channels, rate, buf, frames * channels);
    floats(buf, frames * channels);
    free(buf);
}

static void voices_scene(void) {
    fx_audio_device *d = mixer();
    fx_audio_clip clips[3];
    clips[0] = pcm(d, sound(96000, 2, 48000, 220), 96000, 2, 48000);
    clips[1] = pcm(d, sound(50000, 1, 44100, 330), 50000, 1, 44100);
    int16_t *raw = malloc(60000 * sizeof *raw);
    FX_REQUIRE(raw);
    for (size_t i = 0; i < 60000; i++) raw[i] = (int16_t)(uint16_t)next();
    fx_audio_clip_desc desc;
    fx_audio_clip_desc_init(&desc, FX_AUDIO_PCM_S16);
    desc.bytes = raw, desc.size = 60000 * sizeof *raw, desc.sample_rate = 22050;
    OK(fx_audio_clip_load(d, &desc, &clips[2]));
    free(raw);
    double seconds[3];
    for (int i = 0; i < 3; i++) seconds[i] = fx_audio_clip_seconds(info(d, clips[i]));
    fx_audio_voice v[20];
    for (int i = 0; i < 20; i++) {
        float volume = 0.2f + unit() * 0.6f, pan = unit() * 2 - 1, speed = i % 4 == 0 ? 1 : 0.85f + unit() * 0.3f;
        double start = (double)unit() * seconds[i % 3] * 0.9;
        v[i] = play(d, clips[i % 3], PLAY(.volume = volume, .pan = pan, .speed = speed, .loop = i % 5 != 0, .start = start, .paused = i == 7));
    }
    for (int k = 0; k < 30; k++) {
        if (k == 5) {
            fx_audio_stop(d, v[3]);
            OK(fx_audio_voice_set_paused(d, v[7], false));
        }
        if (k == 8) {
            OK(fx_audio_voice_seek(d, v[1], 0.5));
            OK(fx_audio_voice_set_volume(d, v[2], 0.1f));
            OK(fx_audio_voice_set_pan(d, v[4], -0.7f));
        }
        if (k == 12) {
            OK(fx_audio_voice_set_speed(d, v[5], 1.5f));
            OK(fx_audio_voice_set_looping(d, v[6], false));
        }
        if (k == 15) OK(fx_audio_voice_set_paused(d, v[8], true));
        if (k == 20) OK(fx_audio_voice_set_paused(d, v[8], false));
        block(d, k % 7 == 3 ? 333 : 1024, 2, 48000);
        for (int i = 0; i < 20; i++) status(d, v[i]);
    }
    fx_audio_device_destroy(d);
}

static void pitch_scene(void) {
    fx_audio_device *d = mixer();
    fx_audio_clip m = pcm(d, sound(60000, 1, 48000, 440), 60000, 1, 48000);
    fx_audio_clip s = pcm(d, sound(60000, 2, 44100, 180), 60000, 2, 44100);
    fx_audio_voice v[] = {
        play(d, m, PLAY(.pitch = 0.5f, .loop = true)),
        play(d, m, PLAY(.pitch = 1.25f, .pan = 0.4f, .loop = true)),
        play(d, s, PLAY(.pitch = 2.0f, .loop = true, .volume = 0.7f)),
        play(d, s, PLAY(.pitch = 0.8f, .speed = 1.1f, .loop = true)),
        play(d, m, PLAY(.pitch = 1.5f, .loop = true, .start = 0.3)),
    };
    for (int k = 0; k < 80; k++) {
        if (k == 10) OK(fx_audio_voice_set_pan(d, v[0], 0.5f));
        if (k == 20) OK(fx_audio_voice_set_pitch(d, v[1], 1));
        if (k == 30) OK(fx_audio_voice_set_pitch(d, v[1], 0.7f));
        if (k == 40) OK(fx_audio_voice_set_pitch(d, v[2], 1));
        if (k == 50) OK(fx_audio_voice_set_pitch(d, v[2], 1.6f));
        block(d, k == 33 ? 1000 : 512, 2, 48000);
    }
    fx_audio_device_destroy(d);

    d = mixer();
    play(d, pcm(d, sound(20000, 2, 44100, 250), 20000, 2, 44100), PLAY(.pitch = 1.3f, .loop = true));
    for (int k = 0; k < 20; k++) block(d, 700, 1, 22050);
    fx_audio_device_destroy(d);
}

static void submix_scene(void) {
    fx_audio_device *d = mixer();
    fx_audio_clip clip = pcm(d, sound(20000, 1, 44100, 300), 20000, 1, 44100);
    fx_audio_submix music, group, sfx;
    OK(fx_audio_submix_create(d, 0.5f, 0, &music));
    OK(fx_audio_submix_create(d, 0.8f, 0, &group));
    OK(fx_audio_submix_create(d, 1.2f, group, &sfx));
    OK(fx_audio_submix_set_output(d, music, group));
    fx_audio_voice v[] = {
        play(d, clip, PLAY(.output = music, .loop = true)),
        play(d, clip, PLAY(.output = sfx, .loop = true, .pan = -0.3f)),
        play(d, clip, PLAY(.loop = true, .start = 0.1)),
        play(d, clip, PLAY(.output = group, .loop = true, .pitch = 0.9f)),
    };
    static const size_t sizes[] = { 1, 7, 64, 333, 1024 };
    for (int k = 0; k < 25; k++) {
        if (k == 5) OK(fx_audio_submix_set_volume(d, music, 0.25f));
        if (k == 8) OK(fx_audio_voice_set_output(d, v[2], music));
        if (k == 12) OK(fx_audio_voice_set_output(d, v[0], 0));
        if (k == 15) fx_audio_submix_destroy(d, sfx);
        if (k == 18) OK(fx_audio_submix_set_output(d, music, 0));
        if (k == 20) fx_audio_stop(d, v[3]);
        block(d, sizes[k % 5], 2, 44100);
        for (int i = 0; i < 4; i++)
            if (k < 20 || i != 3) status(d, v[i]);
    }
    fx_audio_device_destroy(d);
}

static void oscillator_scene(void) {
    for (uint32_t channels = 1; channels <= 2; channels++) {
        fx_audio_device *d = mixer();
        for (int i = 0; i < 4; i++)
            for (int l = 0; l < 2; l++) {
                float fi = (float)i;
                fx_audio_oscillator_desc desc = { (fx_audio_oscillator_type)i, 220 + fi * 110, 0.1f + fi * 0.05f,
                                                  l ? 0.03f : 0, i == 3 ? 22050 : 44100 };
                fx_audio_clip clip;
                OK(fx_audio_oscillator_load(d, &desc, &clip));
                info(d, clip);
                play(d, clip, PLAY(.pan = fi * 0.4f - 0.6f));
            }
        for (int k = 0; k < 10; k++) block(d, 512, channels, channels == 1 ? 44100 : 48000);
        fx_audio_device_destroy(d);
    }
}

static void channel_scene(void) {
    static const uint32_t layouts[] = { 1, 2, 4, 6 };
    for (int s = 0; s < 4; s++)
        for (int t = 0; t < 4; t++) {
            fx_audio_device *d = mixer();
            fx_audio_clip clip = pcm(d, sound(8000, layouts[s], 32000, 150), 8000, layouts[s], 32000);
            play(d, clip, PLAY(.volume = 0.7f, .pan = 0.3f, .loop = true));
            play(d, clip, PLAY(.pitch = 1.2f, .loop = true, .start = 0.05));
            for (int k = 0; k < 6; k++) block(d, 256, layouts[t], 48000);
            fx_audio_device_destroy(d);
        }
}

static void decoder_scene(const audio_file *ogg, const audio_file *mp3) {
    fx_audio_device *d = mixer();
    fx_audio_clip vorbis = bytes(d, FX_AUDIO_VORBIS, ogg->bytes, ogg->size), mpeg = bytes(d, FX_AUDIO_MP3, mp3->bytes, mp3->size);
    info(d, vorbis);
    info(d, mpeg);
    fx_audio_voice v[] = {
        play(d, vorbis, PLAY(.loop = true, .start = 0.01)),
        play(d, vorbis, PLAY(.volume = 0.5f)),
        play(d, mpeg, PLAY(.loop = true, .start = 0.1, .pan = 0.2f)),
        play(d, mpeg, PLAY(.speed = 1.3f, .loop = true)),
    };
    for (int k = 0; k < 20; k++) {
        if (k == 6) {
            OK(fx_audio_voice_seek(d, v[0], 0.02));
            OK(fx_audio_voice_seek(d, v[2], 0.05));
        }
        block(d, 1024, 2, 44100);
        for (int i = 0; i < 4; i++) status(d, v[i]);
    }
    for (int k = 0; k < 5; k++) {
        fx_audio_voice p = play(d, vorbis, PLAY());
        block(d, 64, 2, 44100);
        fx_audio_stop(d, p);
        p = play(d, mpeg, PLAY());
        block(d, 64, 1, 22050);
        fx_audio_stop(d, p);
    }
    fx_audio_device_destroy(d);
}

static void wav_scene(void) {
    fx_audio_device *d = mixer();
    enum { N = 4000 };
    static double storage[N];
    void *samples = storage;
    for (int e = FX_AUDIO_WAV_U8; e <= FX_AUDIO_WAV_F64; e++) {
        for (size_t i = 0; i < N; i++) {
            uint32_t r = next();
            switch (e) {
            case FX_AUDIO_WAV_U8: ((uint8_t *)samples)[i] = (uint8_t)r; break;
            case FX_AUDIO_WAV_S16: ((int16_t *)samples)[i] = (int16_t)(uint16_t)r; break;
            case FX_AUDIO_WAV_S24: ((int32_t *)samples)[i] = (int32_t)(r << 8) >> 8; break;
            case FX_AUDIO_WAV_S32: ((int32_t *)samples)[i] = (int32_t)r; break;
            case FX_AUDIO_WAV_F32: ((float *)samples)[i] = unit() * 1.8f - 0.9f; break;
            default: ((double *)samples)[i] = (double)(unit() * 1.8f - 0.9f); break;
            }
        }
        void *file;
        size_t size;
        OK(fx_audio_wav_write(samples, N, (fx_audio_wav_encoding)e, 2, 11025, &file, &size));
        fx_audio_wave wave;
        OK(fx_audio_wav_read(file, size, &wave));
        floats(wave.samples, wave.frames * wave.channels);
        fx_audio_wave_free(&wave);
        fx_audio_clip clip = bytes(d, FX_AUDIO_WAV, file, size);
        fx_audio_free(file);
        info(d, clip);
        fx_audio_voice v = play(d, clip, PLAY(.volume = 0.5f));
        for (int k = 0; k < 3; k++) block(d, 300, 2, 44100);
        fx_audio_stop(d, v);
    }
    fx_audio_device_destroy(d);
}

/* The library's own trigonometry, which the test builds from its source. */
static void trig_table(void) {
    enum { N = 20000 };
    static float x[N], y[N], r[N];
    static const float xs[] = { 0, -0.0f, INFINITY, -INFINITY, NAN, 1e-30f, 3e38f }, ys[] = { 0, -0.0f, 1, -1, INFINITY, -INFINITY };
    for (size_t i = 0; i < N; i++) {
        uint32_t a = (100 + next() % 100) << 23, b;
        a |= next() & 0x807fffff;
        b = (60 + next() % 140) << 23;
        b |= next() & 0x807fffff;
        memcpy(&x[i], &a, 4);
        memcpy(&y[i], &b, 4);
        if (i % 97 == 0) x[i] = xs[(i / 97) % 7];
        if (i % 89 == 0) y[i] = ys[(i / 89) % 6];
    }
    for (size_t i = 0; i < N; i++) r[i] = au_sinf(x[i]);
    floats(r, N);
    for (size_t i = 0; i < N; i++) r[i] = au_cosf(x[i]);
    floats(r, N);
    for (size_t i = 0; i < N; i++) r[i] = au_atan2f(x[i], y[i]);
    floats(r, N);
}

bool audio_scenes_match(const audio_file *want, const audio_file *ogg, const audio_file *mp3) {
    state = 0xF1A0A0D100000001ull;
    out.count = 0;
    word(0x54415846u); /* "FXAT" */
    static const char *const names[] = { "trig", "voices", "pitch", "submix", "oscillator", "channel", "decoder", "wav" };
    size_t starts[9];
    starts[0] = out.count;
    trig_table(), starts[1] = out.count;
    voices_scene(), starts[2] = out.count;
    pitch_scene(), starts[3] = out.count;
    submix_scene(), starts[4] = out.count;
    oscillator_scene(), starts[5] = out.count;
    channel_scene(), starts[6] = out.count;
    decoder_scene(ogg, mp3), starts[7] = out.count;
    wav_scene(), starts[8] = out.count;

    const uint32_t *w = (const uint32_t *)want->bytes;
    size_t n = want->size / 4, at = 0;
    while (at < n && at < out.count && w[at] == out.words[at]) at++;
    if (at == n && at == out.count) return true;
    int scene = 0;
    while (scene < 7 && starts[scene + 1] <= at) scene++;
    fprintf(stderr, "trace: %zu words, the Zig library's %zu; the first difference is word %zu, in the %s scene (%zu in): 0x%08x, not 0x%08x\n",
            out.count, n, at, names[scene], at - starts[scene], at < out.count ? out.words[at] : 0, at < n ? w[at] : 0);
    return false;
}
