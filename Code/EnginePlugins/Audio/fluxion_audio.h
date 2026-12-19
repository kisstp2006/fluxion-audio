/* SPDX-License-Identifier: MIT OR Apache-2.0 */
/*
 * Fluxion Audio - clips, voices, and one mixer graph underneath, on whichever
 * sound API the machine has.
 *
 *     fx_audio_device_desc desc;
 *     fx_audio_device_desc_init(&desc);
 *     desc.backend = FX_AUDIO_WASAPI;
 *     fx_audio_device *device;
 *     fx_audio_device_create(&desc, &device);
 *
 *     fx_audio_clip_desc clip_desc;
 *     fx_audio_clip_desc_init(&clip_desc, FX_AUDIO_VORBIS);
 *     clip_desc.bytes = ogg_bytes;
 *     clip_desc.size = ogg_size;
 *     fx_audio_clip clip;
 *     fx_audio_clip_load(device, &clip_desc, &clip);
 *
 *     fx_audio_play_desc play;
 *     fx_audio_play_desc_init(&play);
 *     play.volume = 0.8f;
 *     fx_audio_voice voice;
 *     fx_audio_play(device, clip, &play, &voice);
 *
 * A clip, a voice and a submix are generational handles (zero is none): one
 * that was let go of finds nothing for ever, and a call on it is
 * FX_AUDIO_INVALID_HANDLE. A device is used from the thread that made it; the
 * sound is mixed on a thread of the backend's own, or by fx_audio_device_mix
 * on the `mixer` backend, which a test or a program with its own output pulls.
 *
 * The mixer, every backend's graph, gives the same samples to the bit on every
 * machine: its sine, cosine and arc tangent are its own (musl's).
 */
#ifndef FLUXION_AUDIO_H
#define FLUXION_AUDIO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "fluxion_basics.h"

#if !defined(FX_AUDIO_SHARED)
# define FX_AUDIO_API
#elif defined(FX_AUDIO_BUILD)
# define FX_AUDIO_API FX_EXPORT
#else
# define FX_AUDIO_API FX_IMPORT
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define FX_AUDIO_ABI_VERSION 1u

typedef enum fx_audio_status {
    FX_AUDIO_OK = 0,
    /* This build or this machine has no such backend, or a WAVE file of an
     * encoding not read here. */
    FX_AUDIO_UNSUPPORTED = 1,
    /* The backend is there and refused to make a device. */
    FX_AUDIO_NO_DEVICE = 2,
    /* The driver stopped answering. */
    FX_AUDIO_DEVICE_LOST = 3,
    /* The bytes do not decode as the format asked for. */
    FX_AUDIO_DECODE_FAILED = 4,
    /* A handle that was let go of, or never made by this device. */
    FX_AUDIO_INVALID_HANDLE = 5,
    FX_AUDIO_FAILED = 6,
    FX_AUDIO_OUT_OF_MEMORY = 7,
} fx_audio_status;

FX_AUDIO_API uint32_t fx_audio_abi_version(void);

typedef enum fx_audio_backend {
    /* Opens everywhere and plays nothing: for tests and servers. */
    FX_AUDIO_NONE = 0,
    /* The graph, mixing into what fx_audio_device_mix is handed. */
    FX_AUDIO_MIXER = 1,
    /* WASAPI in shared mode, on its own thread. Windows. */
    FX_AUDIO_WASAPI = 2,
    /* ALSA's default device, opened as the program runs. Linux. */
    FX_AUDIO_ALSA = 3,
    /* An OpenSL ES output mix. Android. */
    FX_AUDIO_OPENSL = 4,
    /* Web Audio, fed between the page's frames. The browser. */
    FX_AUDIO_WEB = 5,
    /* A backend the caller supplied to fx_audio_device_create_with. */
    FX_AUDIO_OTHER = 6,
} fx_audio_backend;

typedef uint64_t fx_audio_clip;
typedef uint64_t fx_audio_voice;
/* A bus a voice or another submix feeds instead of the master: a "music"
 * bus, an "sfx" bus. Zero is the master. */
typedef uint64_t fx_audio_submix;
typedef struct fx_audio_device fx_audio_device;

typedef struct fx_audio_device_desc {
    fx_audio_backend backend;
    /* What an output backend opens the sound device at. */
    uint32_t sample_rate, channels;
} fx_audio_device_desc;

/* The none backend, 44100 Hz, two channels. */
FX_AUDIO_API void fx_audio_device_desc_init(fx_audio_device_desc *desc);

typedef struct fx_audio_info {
    fx_audio_backend backend;
    const char *device_name;
    /* The backend's: "mixer", "wasapi", or a caller's own opener's name. */
    const char *name;
} fx_audio_info;

typedef enum fx_audio_clip_format {
    /* bytes: interleaved signed 16-bit samples of `channels` at `sample_rate`. */
    FX_AUDIO_PCM_S16 = 0,
    /* samples: floats, one channel's in full then the next's. */
    FX_AUDIO_PCM_F32 = 1,
    /* bytes: a RIFF WAVE file - 8, 16, 24 or 32-bit integers, 32 or 64-bit
     * floats - read in whole. */
    FX_AUDIO_WAV = 2,
    /* bytes: Ogg Vorbis, decoded as it plays. */
    FX_AUDIO_VORBIS = 3,
    /* bytes: MP3, decoded as it plays, the encoder's silence left out. */
    FX_AUDIO_MP3 = 4,
} fx_audio_clip_format;

typedef struct fx_audio_clip_desc {
    fx_audio_clip_format format;
    /* For the raw formats: a file says its own. */
    uint32_t channels, sample_rate;
    const void *bytes;
    size_t size;
    /* For FX_AUDIO_PCM_F32: `count` floats. */
    const float *samples;
    size_t count;
} fx_audio_clip_desc;

/* Of `format`, two channels at 44100 Hz, nothing in it. */
FX_AUDIO_API void fx_audio_clip_desc_init(fx_audio_clip_desc *desc, fx_audio_clip_format format);

typedef struct fx_audio_clip_info {
    uint32_t channels, sample_rate;
    /* 0 for a clip with no end, and one the backend does not decode. */
    uint64_t frames;
} fx_audio_clip_info;

static inline double fx_audio_clip_seconds(fx_audio_clip_info info) {
    return info.sample_rate ? (double)info.frames / (double)info.sample_rate : 0;
}

typedef enum fx_audio_oscillator_type {
    FX_AUDIO_SINE = 0,
    FX_AUDIO_SQUARE = 1,
    FX_AUDIO_SAWTOOTH = 2,
    FX_AUDIO_TRIANGLE = 3,
} fx_audio_oscillator_type;

/* A clip with no bytes behind it: a waveform made as it plays. */
typedef struct fx_audio_oscillator_desc {
    fx_audio_oscillator_type type;
    float frequency, amplitude;
    /* Seconds before it ends on its own; 0 plays for ever. */
    float length;
    uint32_t sample_rate;
} fx_audio_oscillator_desc;

/* A sine of 440 Hz at half, for ever, at 44100 Hz. */
FX_AUDIO_API void fx_audio_oscillator_desc_init(fx_audio_oscillator_desc *desc);
/* Its length in frames, to the nearest; 0 for ever. */
FX_AUDIO_API uint64_t fx_audio_oscillator_frames(const fx_audio_oscillator_desc *desc);

typedef struct fx_audio_play_desc {
    float volume;
    /* -1 left, 0 the middle, 1 right. */
    float pan;
    /* 1 unchanged, 2 an octave up, keeping the time: a phase vocoder, which is
     * not cheap. At 1 it costs nothing. */
    float pitch;
    /* 1 as recorded, 2 twice as fast and an octave up: resampled, cheap. */
    float speed;
    /* Seconds into the clip. */
    double start;
    fx_audio_submix output;
    bool loop;
    /* Made, and held until fx_audio_voice_set_paused(voice, false). */
    bool paused;
} fx_audio_play_desc;

/* Volume 1, centred, pitch and speed 1, from the start into the master. */
FX_AUDIO_API void fx_audio_play_desc_init(fx_audio_play_desc *desc);

typedef struct fx_audio_voice_status {
    /* Seconds into its clip. */
    double position;
    /* How many times it came to its end and stopped. */
    uint32_t ends;
    bool playing;
} fx_audio_voice_status;

/* ---- Backends -------------------------------------------------------------- */

/* How a backend's voice is doing, in its clip's frames. */
typedef struct fx_audio_backend_status {
    uint64_t frame;
    uint32_t ends;
    bool playing;
} fx_audio_backend_status;

/* What a backend answers to. `impl` is what its opener made; a clip, a voice
 * and a submix are whatever it made of them. A WAVE clip reaches load_clip as
 * FX_AUDIO_PCM_F32; `output` is a submix's or NULL for the master; `start` is
 * in the clip's frames; `count` floats of `channels`, planar, are mixed. */
typedef struct fx_audio_backend_vtable {
    void (*destroy)(void *impl);
    void (*info)(void *impl, fx_audio_info *out);
    fx_audio_status (*load_clip)(void *impl, const fx_audio_clip_desc *desc, void **clip, fx_audio_clip_info *info);
    fx_audio_status (*load_oscillator)(void *impl, const fx_audio_oscillator_desc *desc, void **clip, fx_audio_clip_info *info);
    void (*unload_clip)(void *impl, void *clip);
    fx_audio_status (*play)(void *impl, void *clip, void *output, const fx_audio_play_desc *desc, uint64_t start, void **voice);
    void (*stop)(void *impl, void *voice);
    void (*set_volume)(void *impl, void *voice, float volume);
    void (*set_pan)(void *impl, void *voice, float pan);
    void (*set_pitch)(void *impl, void *voice, float pitch);
    void (*set_speed)(void *impl, void *voice, float speed);
    void (*set_looping)(void *impl, void *voice, bool looping);
    void (*set_paused)(void *impl, void *voice, bool paused);
    void (*seek)(void *impl, void *voice, uint64_t frame);
    void (*set_output)(void *impl, void *voice, void *output);
    void (*status)(void *impl, void *voice, fx_audio_backend_status *out);
    fx_audio_status (*create_submix)(void *impl, void *output, float volume, void **submix);
    void (*destroy_submix)(void *impl, void *submix);
    void (*set_submix_volume)(void *impl, void *submix, float volume);
    void (*set_submix_output)(void *impl, void *submix, void *output);
    void (*mix)(void *impl, uint32_t channels, uint32_t sample_rate, float *out, size_t count);
} fx_audio_backend_vtable;

typedef fx_audio_status (*fx_audio_open_fn)(const fx_audio_device_desc *desc, void **impl,
                                             const fx_audio_backend_vtable **vtable);

/* A way to open a device: a built-in backend's, or the caller's own. The name
 * is borrowed by every device it opens. */
typedef struct fx_audio_opener {
    const char *name;
    fx_audio_backend tag;
    fx_audio_open_fn open;
} fx_audio_opener;

/* The backends this build brings, as many as fit; how many there are. */
FX_AUDIO_API size_t fx_audio_available(fx_audio_backend *out, size_t capacity);
/* A built-in backend's opener; false when this build does not bring it. */
FX_AUDIO_API bool fx_audio_opener_of(fx_audio_backend backend, fx_audio_opener *out);

/* ---- Devices --------------------------------------------------------------- */

FX_AUDIO_API fx_audio_status fx_audio_device_create(const fx_audio_device_desc *desc, fx_audio_device **out);
/* On any opener; desc->backend is not looked at. */
FX_AUDIO_API fx_audio_status fx_audio_device_create_with(const fx_audio_device_desc *desc, const fx_audio_opener *opener,
                                                         fx_audio_device **out);
/* Every voice stopped, every submix and clip let go of, then the backend. */
FX_AUDIO_API void fx_audio_device_destroy(fx_audio_device *device);
FX_AUDIO_API void fx_audio_device_info(const fx_audio_device *device, fx_audio_info *out);
/* `count` floats of `channels` at `sample_rate`, one channel's in full then the
 * next's, each within -1 and 1. Left as it is where a sound device pulls. */
FX_AUDIO_API void fx_audio_device_mix(fx_audio_device *device, uint32_t channels, uint32_t sample_rate, float *out,
                                      size_t count);

FX_AUDIO_API fx_audio_status fx_audio_clip_load(fx_audio_device *device, const fx_audio_clip_desc *desc, fx_audio_clip *out);
FX_AUDIO_API fx_audio_status fx_audio_oscillator_load(fx_audio_device *device, const fx_audio_oscillator_desc *desc,
                                                      fx_audio_clip *out);
FX_AUDIO_API bool fx_audio_clip_get_info(const fx_audio_device *device, fx_audio_clip clip, fx_audio_clip_info *out);
/* Every voice playing it is stopped first. */
FX_AUDIO_API void fx_audio_clip_unload(fx_audio_device *device, fx_audio_clip clip);

/* desc may be NULL for fx_audio_play_desc_init's. */
FX_AUDIO_API fx_audio_status fx_audio_play(fx_audio_device *device, fx_audio_clip clip, const fx_audio_play_desc *desc,
                                           fx_audio_voice *out);
FX_AUDIO_API void fx_audio_stop(fx_audio_device *device, fx_audio_voice voice);
FX_AUDIO_API fx_audio_status fx_audio_voice_set_paused(fx_audio_device *device, fx_audio_voice voice, bool paused);
FX_AUDIO_API fx_audio_status fx_audio_voice_seek(fx_audio_device *device, fx_audio_voice voice, double seconds);
FX_AUDIO_API fx_audio_status fx_audio_voice_set_looping(fx_audio_device *device, fx_audio_voice voice, bool looping);
/* Into a submix, or zero for the master, from the next mix on. */
FX_AUDIO_API fx_audio_status fx_audio_voice_set_output(fx_audio_device *device, fx_audio_voice voice, fx_audio_submix output);
FX_AUDIO_API fx_audio_status fx_audio_voice_set_speed(fx_audio_device *device, fx_audio_voice voice, float speed);
FX_AUDIO_API fx_audio_status fx_audio_voice_set_volume(fx_audio_device *device, fx_audio_voice voice, float volume);
FX_AUDIO_API fx_audio_status fx_audio_voice_set_pan(fx_audio_device *device, fx_audio_voice voice, float pan);
FX_AUDIO_API fx_audio_status fx_audio_voice_set_pitch(fx_audio_device *device, fx_audio_voice voice, float pitch);
/* Read on any thread without waiting on the mix; a stale handle is not playing. */
FX_AUDIO_API void fx_audio_voice_get_status(const fx_audio_device *device, fx_audio_voice voice, fx_audio_voice_status *out);

FX_AUDIO_API fx_audio_status fx_audio_submix_create(fx_audio_device *device, float volume, fx_audio_submix output,
                                                    fx_audio_submix *out);
FX_AUDIO_API void fx_audio_submix_destroy(fx_audio_device *device, fx_audio_submix submix);
FX_AUDIO_API fx_audio_status fx_audio_submix_set_volume(fx_audio_device *device, fx_audio_submix submix, float volume);
FX_AUDIO_API fx_audio_status fx_audio_submix_set_output(fx_audio_device *device, fx_audio_submix submix,
                                                        fx_audio_submix output);

/* ---- WAVE files ------------------------------------------------------------ */

typedef struct fx_audio_wave {
    /* `frames` of channel 0, then of channel 1, and so on. */
    float *samples;
    size_t frames;
    uint32_t channels, sample_rate;
} fx_audio_wave;

/* FX_AUDIO_DECODE_FAILED for what is no WAVE file, FX_AUDIO_UNSUPPORTED for one
 * compressed or of a sample size no one writes. */
FX_AUDIO_API fx_audio_status fx_audio_wav_read(const void *bytes, size_t size, fx_audio_wave *out);
FX_AUDIO_API void fx_audio_wave_free(fx_audio_wave *wave);

typedef enum fx_audio_wav_encoding {
    FX_AUDIO_WAV_U8 = 0,  /* samples are uint8_t */
    FX_AUDIO_WAV_S16 = 1, /* int16_t */
    FX_AUDIO_WAV_S24 = 2, /* int32_t, each within 24 bits */
    FX_AUDIO_WAV_S32 = 3, /* int32_t */
    FX_AUDIO_WAV_F32 = 4, /* float */
    FX_AUDIO_WAV_F64 = 5, /* double */
} fx_audio_wav_encoding;

/* A WAVE file of `count` interleaved samples, as a tool writes one; freed with
 * fx_audio_free. */
FX_AUDIO_API fx_audio_status fx_audio_wav_write(const void *samples, size_t count, fx_audio_wav_encoding encoding,
                                                uint16_t channels, uint32_t sample_rate, void **file, size_t *size);
FX_AUDIO_API void fx_audio_free(void *memory);

#ifdef __cplusplus
}
#endif

#endif
