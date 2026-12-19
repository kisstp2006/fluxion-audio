/* SPDX-License-Identifier: MIT OR Apache-2.0 */
/* A device: one backend, and the clips, voices and submixes made on it behind
 * generational handles, checked here before the backend sees them. The none
 * backend is here too: every call succeeds and nothing plays. */

#include "fluxion_audio_internal.h"

#include "fluxion_id.h"

#include <stddef.h>

/* ---- Handle tables ------------------------------------------------------------ */

/* Entries of `stride` bytes, each its value and then, at `slot`, its handle's
 * metadata. */
typedef struct table {
    uint8_t *items;
    size_t count, capacity, live, stride, slot;
    uint32_t first_free;
} table;

static fx_id_table view(const table *t) {
    return (fx_id_table){ t->items, t->capacity, t->count, t->stride, t->slot + offsetof(fx_id_slot, generation),
                          t->slot + offsetof(fx_id_slot, next_free), t->slot + offsetof(fx_id_slot, occupied), t->live,
                          t->first_free };
}

static void *value_at(const table *t, size_t index) { return t->items + index * t->stride; }

static void *lookup(const table *t, uint64_t h) {
    fx_id_table v = view(t);
    return fx_id_table_contains_unchecked(&v, h) ? value_at(t, (uint32_t)h) : NULL;
}

/* A new handle's value, or NULL. */
static void *insert(table *t, uint64_t *out) {
    if (t->first_free == FX_ID_END && t->count == t->capacity) {
        size_t capacity = t->capacity ? t->capacity * 2 : 8;
        uint8_t *grown = realloc(t->items, capacity * t->stride);
        if (!grown) return NULL;
        t->items = grown;
        t->capacity = capacity;
    }
    fx_id_table v = view(t);
    if (fx_id_table_add_unchecked(&v, out) != FX_ID_OK) return NULL;
    t->count = v.count;
    t->live = v.live;
    t->first_free = v.first_free;
    return value_at(t, (uint32_t)*out);
}

static void drop_handle(table *t, uint64_t h) {
    fx_id_table v = view(t);
    if (fx_id_table_remove_unchecked(&v, h) != FX_ID_OK) return;
    t->live = v.live;
    t->first_free = v.first_free;
}

/* The next live entry's value after `cursor`, and its handle. */
static void *next_entry(const table *t, size_t *cursor, uint64_t *h) {
    fx_id_table v = view(t);
    return fx_id_table_next_unchecked(&v, cursor, h) == FX_ID_OK ? value_at(t, (uint32_t)*h) : NULL;
}

typedef struct clip_entry { void *native; fx_audio_clip_info info; fx_id_slot slot; } clip_entry;
typedef struct voice_entry { void *native; fx_audio_clip clip; uint32_t sample_rate; fx_id_slot slot; } voice_entry;
typedef struct submix_entry { void *native; fx_id_slot slot; } submix_entry;

#define TABLE(T) ((table){ .stride = sizeof(T), .slot = offsetof(T, slot), .first_free = FX_ID_END })

struct fx_audio_device {
    void *impl;
    const fx_audio_backend_vtable *vt;
    fx_audio_backend tag;
    const char *name;
    table clips, voices, submixes;
};

/* ---- The none backend ------------------------------------------------------- */

/* A clip, a voice and a submix are each a real allocation, so that a use of
 * one let go of is a use of freed memory and not of nothing. */
static fx_audio_status placeholder(void **out) { return (*out = malloc(1)) ? FX_AUDIO_OK : FX_AUDIO_OUT_OF_MEMORY; }
static void none_free(void *impl, void *native) { (void)impl, free(native); }
static void none_destroy(void *impl) { (void)impl; }
static void none_info(void *impl, fx_audio_info *out) {
    (void)impl;
    *out = (fx_audio_info){ FX_AUDIO_NONE, "nothing at all", "" };
}
/* Nothing is decoded: a raw clip is what its desc says, an encoded one says nothing. */
static fx_audio_status none_load_clip(void *impl, const fx_audio_clip_desc *desc, void **clip, fx_audio_clip_info *info) {
    (void)impl;
    uint32_t channels = desc->channels;
    uint64_t frames = !channels ? 0 : desc->format == FX_AUDIO_PCM_S16 ? desc->size / 2 / channels
                                    : desc->format == FX_AUDIO_PCM_F32 ? desc->count / channels : 0;
    if (desc->format > FX_AUDIO_PCM_F32) *info = (fx_audio_clip_info){ 0 };
    else *info = (fx_audio_clip_info){ channels, desc->sample_rate, frames };
    return placeholder(clip);
}
static fx_audio_status none_load_oscillator(void *impl, const fx_audio_oscillator_desc *desc, void **clip,
                                            fx_audio_clip_info *info) {
    (void)impl;
    *info = (fx_audio_clip_info){ 1, desc->sample_rate, fx_audio_oscillator_frames(desc) };
    return placeholder(clip);
}
static fx_audio_status none_play(void *impl, void *clip, void *output, const fx_audio_play_desc *desc, uint64_t start,
                                 void **voice) {
    (void)impl, (void)clip, (void)output, (void)desc, (void)start;
    return placeholder(voice);
}
static void none_float(void *impl, void *native, float value) { (void)impl, (void)native, (void)value; }
static void none_bool(void *impl, void *native, bool value) { (void)impl, (void)native, (void)value; }
static void none_seek(void *impl, void *native, uint64_t frame) { (void)impl, (void)native, (void)frame; }
static void none_route(void *impl, void *native, void *output) { (void)impl, (void)native, (void)output; }
/* Never playing: there is nothing behind a voice to play. */
static void none_status(void *impl, void *voice, fx_audio_backend_status *out) {
    (void)impl, (void)voice;
    *out = (fx_audio_backend_status){ 0 };
}
static fx_audio_status none_create_submix(void *impl, void *output, float volume, void **submix) {
    (void)impl, (void)output, (void)volume;
    return placeholder(submix);
}
static void none_mix(void *impl, uint32_t channels, uint32_t sample_rate, float *out, size_t count) {
    (void)impl, (void)channels, (void)sample_rate;
    memset(out, 0, count * sizeof(float));
}

static const fx_audio_backend_vtable none_vtable = {
    none_destroy, none_info, none_load_clip, none_load_oscillator, none_free,  none_play,
    none_free,    none_float, none_float,    none_float,           none_float, none_bool,
    none_bool,    none_seek, none_route,     none_status,          none_create_submix, none_free,
    none_float,   none_route, none_mix,
};

static fx_audio_status none_open(const fx_audio_device_desc *desc, void **impl, const fx_audio_backend_vtable **vt) {
    (void)desc;
    *impl = NULL;
    *vt = &none_vtable;
    return FX_AUDIO_OK;
}

/* ---- Backends -------------------------------------------------------------- */

static const fx_audio_opener openers[] = {
    { "none", FX_AUDIO_NONE, none_open },
    { "mixer", FX_AUDIO_MIXER, au_mixer_open },
#if defined(_WIN32)
    { "wasapi", FX_AUDIO_WASAPI, au_wasapi_open },
#elif defined(__ANDROID__)
    { "opensl", FX_AUDIO_OPENSL, au_opensl_open },
#elif defined(__linux__)
    { "alsa", FX_AUDIO_ALSA, au_alsa_open },
#elif defined(__wasm__)
    { "web", FX_AUDIO_WEB, au_web_open },
#endif
};
#define OPENERS (sizeof openers / sizeof *openers)

FX_AUDIO_API uint32_t fx_audio_abi_version(void) { return FX_AUDIO_ABI_VERSION; }

FX_AUDIO_API size_t fx_audio_available(fx_audio_backend *out, size_t capacity) {
    for (size_t i = 0; i < OPENERS && i < capacity; i++) out[i] = openers[i].tag;
    return OPENERS;
}

FX_AUDIO_API bool fx_audio_opener_of(fx_audio_backend backend, fx_audio_opener *out) {
    for (size_t i = 0; i < OPENERS; i++)
        if (openers[i].tag == backend) return *out = openers[i], true;
    return false;
}

FX_AUDIO_API void fx_audio_device_desc_init(fx_audio_device_desc *desc) {
    *desc = (fx_audio_device_desc){ FX_AUDIO_NONE, 44100, 2 };
}

FX_AUDIO_API void fx_audio_clip_desc_init(fx_audio_clip_desc *desc, fx_audio_clip_format format) {
    *desc = (fx_audio_clip_desc){ .format = format, .channels = 2, .sample_rate = 44100 };
}

FX_AUDIO_API void fx_audio_oscillator_desc_init(fx_audio_oscillator_desc *desc) {
    *desc = (fx_audio_oscillator_desc){ FX_AUDIO_SINE, 440, 0.5f, 0, 44100 };
}

FX_AUDIO_API uint64_t fx_audio_oscillator_frames(const fx_audio_oscillator_desc *desc) {
    if (!(desc->length > 0)) return 0;
    return (uint64_t)__builtin_round((double)desc->length * (double)desc->sample_rate);
}

FX_AUDIO_API void fx_audio_play_desc_init(fx_audio_play_desc *desc) {
    *desc = (fx_audio_play_desc){ .volume = 1, .pitch = 1, .speed = 1 };
}

/* ---- Devices --------------------------------------------------------------- */

FX_AUDIO_API fx_audio_status fx_audio_device_create_with(const fx_audio_device_desc *desc, const fx_audio_opener *opener,
                                                         fx_audio_device **out) {
    fx_audio_device *device = calloc(1, sizeof *device);
    if (!device) return FX_AUDIO_OUT_OF_MEMORY;
    fx_audio_status status = opener->open(desc, &device->impl, &device->vt);
    if (status != FX_AUDIO_OK) {
        free(device);
        return status;
    }
    device->tag = opener->tag;
    device->name = opener->name;
    device->clips = TABLE(clip_entry);
    device->voices = TABLE(voice_entry);
    device->submixes = TABLE(submix_entry);
    *out = device;
    return FX_AUDIO_OK;
}

FX_AUDIO_API fx_audio_status fx_audio_device_create(const fx_audio_device_desc *desc, fx_audio_device **out) {
    fx_audio_opener opener;
    if (!fx_audio_opener_of(desc->backend, &opener)) return FX_AUDIO_UNSUPPORTED;
    return fx_audio_device_create_with(desc, &opener, out);
}

FX_AUDIO_API void fx_audio_device_destroy(fx_audio_device *device) {
    if (!device) return;
    size_t at = 0;
    uint64_t h;
    voice_entry *voice;
    while ((voice = next_entry(&device->voices, &at, &h))) device->vt->stop(device->impl, voice->native);
    void **submix;
    for (at = 0; (submix = next_entry(&device->submixes, &at, &h));) device->vt->destroy_submix(device->impl, *submix);
    clip_entry *clip;
    for (at = 0; (clip = next_entry(&device->clips, &at, &h));) device->vt->unload_clip(device->impl, clip->native);
    free(device->voices.items);
    free(device->submixes.items);
    free(device->clips.items);
    device->vt->destroy(device->impl);
    free(device);
}

FX_AUDIO_API void fx_audio_device_info(const fx_audio_device *device, fx_audio_info *out) {
    device->vt->info(device->impl, out);
    out->backend = device->tag;
    out->name = device->name;
}

FX_AUDIO_API void fx_audio_device_mix(fx_audio_device *device, uint32_t channels, uint32_t sample_rate, float *out,
                                      size_t count) {
    device->vt->mix(device->impl, channels, sample_rate, out, count);
}

/* ---- Clips ------------------------------------------------------------------- */

static fx_audio_status keep_clip(fx_audio_device *device, fx_audio_status status, void *native, fx_audio_clip_info info,
                                 fx_audio_clip *out) {
    if (status != FX_AUDIO_OK) return status;
    clip_entry *entry = insert(&device->clips, out);
    if (!entry) {
        device->vt->unload_clip(device->impl, native);
        return FX_AUDIO_OUT_OF_MEMORY;
    }
    entry->native = native;
    entry->info = info;
    return FX_AUDIO_OK;
}

FX_AUDIO_API fx_audio_status fx_audio_clip_load(fx_audio_device *device, const fx_audio_clip_desc *desc,
                                                fx_audio_clip *out) {
    void *native = NULL;
    fx_audio_clip_info info = { 0 };
    if (desc->format != FX_AUDIO_WAV)
        return keep_clip(device, device->vt->load_clip(device->impl, desc, &native, &info), native, info, out);
    /* Read here, on every backend, and handed over as floats. */
    fx_audio_wave wave;
    fx_audio_status status = fx_audio_wav_read(desc->bytes, desc->size, &wave);
    if (status != FX_AUDIO_OK) return status == FX_AUDIO_OUT_OF_MEMORY ? status : FX_AUDIO_DECODE_FAILED;
    fx_audio_clip_desc pcm = { .format = FX_AUDIO_PCM_F32, .channels = wave.channels, .sample_rate = wave.sample_rate,
                               .samples = wave.samples, .count = wave.frames * wave.channels };
    status = fx_audio_clip_load(device, &pcm, out);
    fx_audio_wave_free(&wave);
    return status;
}

FX_AUDIO_API fx_audio_status fx_audio_oscillator_load(fx_audio_device *device, const fx_audio_oscillator_desc *desc,
                                                      fx_audio_clip *out) {
    void *native = NULL;
    fx_audio_clip_info info = { 0 };
    return keep_clip(device, device->vt->load_oscillator(device->impl, desc, &native, &info), native, info, out);
}

FX_AUDIO_API bool fx_audio_clip_get_info(const fx_audio_device *device, fx_audio_clip clip, fx_audio_clip_info *out) {
    const clip_entry *entry = lookup(&device->clips, clip);
    if (entry) *out = entry->info;
    return entry != NULL;
}

FX_AUDIO_API void fx_audio_clip_unload(fx_audio_device *device, fx_audio_clip clip) {
    clip_entry *entry = lookup(&device->clips, clip);
    if (!entry) return;
    /* A voice reads its clip as it plays. */
    size_t at = 0;
    uint64_t h;
    voice_entry *voice;
    while ((voice = next_entry(&device->voices, &at, &h))) {
        if (voice->clip != clip) continue;
        device->vt->stop(device->impl, voice->native);
        drop_handle(&device->voices, h);
    }
    device->vt->unload_clip(device->impl, entry->native);
    drop_handle(&device->clips, clip);
}

/* ---- Voices ------------------------------------------------------------------ */

static uint64_t frames_of(double seconds, uint32_t rate) { return !(seconds > 0) ? 0 : (uint64_t)(seconds * rate); }

/* A submix's native, NULL for the master; false for a stale one. */
static bool output_of(const fx_audio_device *device, fx_audio_submix submix, void **out) {
    void **native = submix ? lookup(&device->submixes, submix) : NULL;
    *out = native ? *native : NULL;
    return !submix || native;
}

FX_AUDIO_API fx_audio_status fx_audio_play(fx_audio_device *device, fx_audio_clip clip, const fx_audio_play_desc *desc,
                                           fx_audio_voice *out) {
    fx_audio_play_desc defaults;
    if (!desc) fx_audio_play_desc_init(&defaults), desc = &defaults;
    const clip_entry *entry = lookup(&device->clips, clip);
    void *output;
    if (!entry || !output_of(device, desc->output, &output)) return FX_AUDIO_INVALID_HANDLE;
    const uint32_t rate = entry->info.sample_rate;
    void *native;
    fx_audio_status status = device->vt->play(device->impl, entry->native, output, desc, frames_of(desc->start, rate), &native);
    if (status != FX_AUDIO_OK) return status;
    voice_entry *voice = insert(&device->voices, out);
    if (!voice) {
        device->vt->stop(device->impl, native);
        return FX_AUDIO_OUT_OF_MEMORY;
    }
    voice->native = native;
    voice->clip = clip;
    voice->sample_rate = rate;
    return FX_AUDIO_OK;
}

FX_AUDIO_API void fx_audio_stop(fx_audio_device *device, fx_audio_voice voice) {
    voice_entry *entry = lookup(&device->voices, voice);
    if (!entry) return;
    device->vt->stop(device->impl, entry->native);
    drop_handle(&device->voices, voice);
}

/* `entry`, the voice's, or out with FX_AUDIO_INVALID_HANDLE. */
#define VOICE(entry)                                                                                                   \
    voice_entry *entry = lookup(&device->voices, voice);                                                                  \
    if (!entry) return FX_AUDIO_INVALID_HANDLE

FX_AUDIO_API fx_audio_status fx_audio_voice_set_paused(fx_audio_device *device, fx_audio_voice voice, bool paused) {
    VOICE(entry);
    device->vt->set_paused(device->impl, entry->native, paused);
    return FX_AUDIO_OK;
}

FX_AUDIO_API fx_audio_status fx_audio_voice_seek(fx_audio_device *device, fx_audio_voice voice, double seconds) {
    VOICE(entry);
    device->vt->seek(device->impl, entry->native, frames_of(seconds, entry->sample_rate));
    return FX_AUDIO_OK;
}

FX_AUDIO_API fx_audio_status fx_audio_voice_set_looping(fx_audio_device *device, fx_audio_voice voice, bool looping) {
    VOICE(entry);
    device->vt->set_looping(device->impl, entry->native, looping);
    return FX_AUDIO_OK;
}

FX_AUDIO_API fx_audio_status fx_audio_voice_set_output(fx_audio_device *device, fx_audio_voice voice,
                                                       fx_audio_submix output) {
    VOICE(entry);
    void *native;
    if (!output_of(device, output, &native)) return FX_AUDIO_INVALID_HANDLE;
    device->vt->set_output(device->impl, entry->native, native);
    return FX_AUDIO_OK;
}

FX_AUDIO_API fx_audio_status fx_audio_voice_set_speed(fx_audio_device *device, fx_audio_voice voice, float speed) {
    VOICE(entry);
    device->vt->set_speed(device->impl, entry->native, au_maxf(speed, 0.01f));
    return FX_AUDIO_OK;
}

FX_AUDIO_API fx_audio_status fx_audio_voice_set_volume(fx_audio_device *device, fx_audio_voice voice, float volume) {
    VOICE(entry);
    device->vt->set_volume(device->impl, entry->native, volume);
    return FX_AUDIO_OK;
}

FX_AUDIO_API fx_audio_status fx_audio_voice_set_pan(fx_audio_device *device, fx_audio_voice voice, float pan) {
    VOICE(entry);
    device->vt->set_pan(device->impl, entry->native, pan);
    return FX_AUDIO_OK;
}

FX_AUDIO_API fx_audio_status fx_audio_voice_set_pitch(fx_audio_device *device, fx_audio_voice voice, float pitch) {
    VOICE(entry);
    device->vt->set_pitch(device->impl, entry->native, pitch);
    return FX_AUDIO_OK;
}

FX_AUDIO_API void fx_audio_voice_get_status(const fx_audio_device *device, fx_audio_voice voice,
                                            fx_audio_voice_status *out) {
    const voice_entry *entry = lookup(&device->voices, voice);
    *out = (fx_audio_voice_status){ 0 };
    if (!entry) return;
    fx_audio_backend_status raw;
    device->vt->status(device->impl, entry->native, &raw);
    out->position = entry->sample_rate ? (double)raw.frame / (double)entry->sample_rate : 0;
    out->ends = raw.ends;
    out->playing = raw.playing;
}

/* ---- Submixes ---------------------------------------------------------------- */

FX_AUDIO_API fx_audio_status fx_audio_submix_create(fx_audio_device *device, float volume, fx_audio_submix output,
                                                    fx_audio_submix *out) {
    void *to, *native;
    if (!output_of(device, output, &to)) return FX_AUDIO_INVALID_HANDLE;
    fx_audio_status status = device->vt->create_submix(device->impl, to, volume, &native);
    if (status != FX_AUDIO_OK) return status;
    void **entry = insert(&device->submixes, out);
    if (!entry) {
        device->vt->destroy_submix(device->impl, native);
        return FX_AUDIO_OUT_OF_MEMORY;
    }
    *entry = native;
    return FX_AUDIO_OK;
}

FX_AUDIO_API void fx_audio_submix_destroy(fx_audio_device *device, fx_audio_submix submix) {
    void **entry = lookup(&device->submixes, submix);
    if (!entry) return;
    device->vt->destroy_submix(device->impl, *entry);
    drop_handle(&device->submixes, submix);
}

FX_AUDIO_API fx_audio_status fx_audio_submix_set_volume(fx_audio_device *device, fx_audio_submix submix, float volume) {
    void **entry = lookup(&device->submixes, submix);
    if (!entry) return FX_AUDIO_INVALID_HANDLE;
    device->vt->set_submix_volume(device->impl, *entry, volume);
    return FX_AUDIO_OK;
}

FX_AUDIO_API fx_audio_status fx_audio_submix_set_output(fx_audio_device *device, fx_audio_submix submix,
                                                        fx_audio_submix output) {
    void **entry = lookup(&device->submixes, submix), *to;
    if (!entry || !output_of(device, output, &to)) return FX_AUDIO_INVALID_HANDLE;
    device->vt->set_submix_output(device->impl, *entry, to);
    return FX_AUDIO_OK;
}
