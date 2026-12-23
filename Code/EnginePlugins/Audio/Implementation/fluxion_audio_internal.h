/* SPDX-License-Identifier: MIT OR Apache-2.0 */
/* What the parts of the core share: the graph's objects, and the queue of
 * changes between the thread that calls a device and the one that mixes.
 *
 * Every float operation is the Zig library's, in its order: the core is built
 * with -ffp-contract=off, so nothing is fused, and its samples are that
 * library's to the bit (the tests check them against a trace it wrote). */
#ifndef FLUXION_AUDIO_INTERNAL_H
#define FLUXION_AUDIO_INTERNAL_H

#include "fluxion_audio.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

/* The core's own functions: internal to the one unit it is compiled as. */
#ifdef AU_UNITY
# define AU_FN static
#else
# define AU_FN
#endif

/* What Zig's @min and @max are: LLVM's minnum and maxnum. */
static inline float au_minf(float a, float b) { return __builtin_fminf(a, b); }
static inline float au_maxf(float a, float b) { return __builtin_fmaxf(a, b); }

/* A growable array of `T`: `items`, `len` of them, room for `cap`. */
#define AU_LIST(T) struct { T *items; size_t len, cap; }
typedef AU_LIST(float) au_floats;
typedef AU_LIST(void *) au_ptrs;
/* Room for `need` items of `size` bytes; false when there is none. */
AU_FN bool au_reserve(void **items, size_t *cap, size_t need, size_t size);
#define AU_RESERVE(list, need) au_reserve((void **)&(list)->items, &(list)->cap, (need), sizeof *(list)->items)
/* `n` floats, their old ones kept. */
static inline bool au_resize(au_floats *list, size_t n) {
    if (!AU_RESERVE(list, n)) return false;
    list->len = n;
    return true;
}
AU_FN bool au_ptrs_add_unique(au_ptrs *list, void *item);
AU_FN void au_ptrs_remove(au_ptrs *list, void *item);
AU_FN bool au_ptrs_has(const au_ptrs *list, void *item);

/* fluxion_audio_trig.c: musl's, as Zig's compiler-rt and standard library
 * have them. */
AU_FN float au_sinf(float x);
AU_FN float au_cosf(float x);
AU_FN float au_atan2f(float y, float x);

/* ---- Clips ------------------------------------------------------------------ */

struct stb_vorbis;
typedef struct au_mp3_reader au_mp3_reader;
typedef struct au_mp3_frame { size_t offset; uint64_t first; uint32_t count; } au_mp3_frame;

enum { AU_PCM, AU_OSCILLATOR, AU_VORBIS, AU_MP3 };

/* A clip: channels, a rate, a length, and the samples or the bytes behind
 * them. Samples are one channel's in full, then the next's. */
typedef struct au_data {
    uint32_t channels, sample_rate;
    uint32_t kind;
    union {
        struct { float *samples; size_t count; } pcm;
        struct { fx_audio_oscillator_type type; float frequency, amplitude; uint64_t frames; } oscillator;
        /* The stream opened once and never read: each voice's is a clone. */
        struct { uint8_t *encoded; uint64_t frames; struct stb_vorbis *setup; } vorbis;
        /* `start`: a reader at frame 0 up to its samples, copied on the
         * mixing thread the first time one is wanted there - every reader is. */
        struct {
            uint8_t *encoded;
            size_t size;
            au_mp3_frame *index;
            size_t count;
            uint64_t skip, music;
            void *start;
        } mp3;
    };
} au_data;

/* A place being read in a clip. */
typedef struct au_reader {
    uint64_t cursor;
    struct stb_vorbis *vorbis;
    float *outputs[16]; /* One a channel, at most stb_vorbis's 16. */
    au_mp3_reader *mp3;
} au_reader;

AU_FN au_data *au_data_pcm(uint32_t channels, uint32_t sample_rate, const float *planar, size_t count);
AU_FN au_data *au_data_oscillator(const fx_audio_oscillator_desc *desc);
AU_FN fx_audio_status au_data_vorbis(const uint8_t *bytes, size_t size, au_data **out);
AU_FN fx_audio_status au_data_mp3(const uint8_t *bytes, size_t size, au_data **out);
AU_FN void au_data_destroy(au_data *data);
AU_FN uint64_t au_data_frames(const au_data *data);
AU_FN bool au_reader_init(au_reader *reader, au_data *data);
AU_FN void au_reader_deinit(au_reader *reader);
/* Up to `count` frames, channel c's frame i at out[c * stride + offset + i];
 * fewer only at the end. */
AU_FN uint32_t au_reader_read(au_reader *reader, const au_data *data, float *out, uint32_t stride, uint32_t offset,
                              uint32_t count);
AU_FN void au_reader_rewind(au_reader *reader, au_data *data, uint64_t frame);

/* ---- Streams ---------------------------------------------------------------- */

/* What a playing stream says of itself, written as it mixes and read on any
 * thread. Two hold it, the stream and its voice; the last to let go frees it. */
typedef struct au_voice_state {
    atomic_uint holders, playing, ends;
    atomic_size_t frame;
} au_voice_state;

AU_FN au_voice_state *au_voice_state_create(void);
AU_FN void au_voice_state_release(au_voice_state *state);
/* What it will be once a change asked for now is mixed. */
AU_FN void au_voice_state_expect(au_voice_state *state, bool playing, uint64_t frame);

typedef struct au_bus au_bus;

typedef struct au_stream {
    au_data *data;
    au_reader reader;
    au_voice_state *state;
    au_bus *output;
    uint64_t position;
    /* The part of a frame the last mix owed. */
    double carry;
    float speed;
    bool playing, looping;
} au_stream;

AU_FN au_stream *au_stream_create(au_data *data, au_voice_state *state);
AU_FN void au_stream_destroy(au_stream *stream);
AU_FN bool au_stream_set_output(au_stream *stream, au_bus *output);
AU_FN void au_stream_play(au_stream *stream);
AU_FN void au_stream_stop(au_stream *stream, bool reset);
AU_FN void au_stream_set_speed(au_stream *stream, float speed);
AU_FN void au_stream_seek(au_stream *stream, uint64_t to);
/* `frames` in the clip's own channels, planar. */
AU_FN bool au_stream_generate(au_stream *stream, uint32_t frames, au_floats *samples);
/* The next `frames` of samples in memory where they are, taken as generate
 * takes them; NULL, nothing done, where generate would do more. Channel c's
 * are at result[c * *stride]. */
AU_FN const float *au_stream_take_in_place(au_stream *stream, uint32_t frames, size_t *stride);

/* ---- Processors ------------------------------------------------------------- */

typedef struct au_shifter au_shifter;
typedef struct au_twiddles au_twiddles;

/* A phase-vocoder pitch shift: one shifter a channel, a twin taking the
 * first's output while its samples are the first's. */
typedef struct au_pitch {
    float pitch;
    bool ran;
    uint32_t count;
    au_shifter **shifters;
    bool *twins;
    au_twiddles *twiddles;
    au_floats scratch;
} au_pitch;

enum { AU_GAIN, AU_PAN, AU_PITCH };

typedef struct au_processor {
    au_bus *bus;
    bool enabled;
    uint32_t kind;
    /* A gain's or a pan's. */
    float value;
    au_pitch pitch;
} au_processor;

/* A pan is heard on two speakers and on eight; four and six keep what the Zig
 * library's trace has, which is none. */
static inline bool au_pans(uint32_t channels) { return channels == 2 || channels == 8; }
/* What a pan leaves of channel `c`: left and right in turn, but for the centre
 * and the low one of eight, which it leaves alone. */
static inline float au_pan_factor(float pan, uint32_t c) {
    if (c == 2 || c == 3) return 1;
    if (c & 1) return pan >= 0 ? 1 : 1 + pan;
    return pan <= 0 ? 1 : 1 - pan;
}
AU_FN au_processor *au_processor_create(uint32_t kind, float value);
AU_FN void au_processor_destroy(au_processor *processor);
AU_FN void au_processor_process(au_processor *processor, uint32_t frames, uint32_t channels, uint32_t sample_rate,
                                float *samples);
/* fluxion_audio_vocoder.c */
AU_FN void au_pitch_process(au_pitch *pitch, uint32_t frames, uint32_t channels, uint32_t sample_rate, float *samples);
AU_FN void au_pitch_deinit(au_pitch *pitch);

/* ---- Buses ------------------------------------------------------------------ */

struct au_bus {
    au_bus *output;
    au_ptrs input_buses, input_streams, processors;
    au_floats resample_buffer, mix_buffer, buffer;
};

AU_FN au_bus *au_bus_create(void);
AU_FN void au_bus_destroy(au_bus *bus);
AU_FN bool au_bus_set_output(au_bus *bus, au_bus *output);
AU_FN bool au_bus_add_processor(au_bus *bus, au_processor *processor);
AU_FN void au_bus_remove_processor(au_bus *bus, au_processor *processor);
/* `frames` of `channels`, planar: every bus feeding it, every stream, then
 * the processors. */
AU_FN bool au_bus_generate(au_bus *bus, uint32_t frames, uint32_t channels, uint32_t sample_rate, au_floats *samples);

/* ---- The graph -------------------------------------------------------------- */

/* Zero never names a live object. */
typedef size_t au_id;

enum {
    AU_DELETE,
    AU_INIT_BUS,
    AU_SET_BUS_OUTPUT,
    AU_SET_MASTER_BUS,
    AU_ADD_PROCESSOR,
    AU_REMOVE_PROCESSOR,
    AU_INIT_DATA,
    AU_INIT_STREAM,
    AU_PLAY_STREAM,
    AU_STOP_STREAM,
    AU_SET_STREAM_OUTPUT,
    AU_SEEK_STREAM,
    AU_SET_STREAM_LOOPING,
    AU_SET_STREAM_SPEED,
    AU_INIT_PROCESSOR,
    AU_SET_GAIN,
    AU_SET_PAN,
    AU_SET_PITCH,
};

/* A change: `id` and, as the change has it, `other`, `frame`, `value`,
 * `flag` or what it carries in `ptr`. */
typedef struct au_command {
    uint32_t op;
    bool flag;
    float value;
    au_id id, other;
    uint64_t frame;
    void *ptr;
} au_command;

typedef AU_LIST(au_command) au_commands;
enum { AU_NO_OBJECT, AU_BUS_OBJECT, AU_DATA_OBJECT, AU_STREAM_OBJECT, AU_PROCESSOR_OBJECT };
typedef struct au_object { uint32_t kind; void *ptr; } au_object;

/* The calling thread asks for ids and queues changes; the sound thread
 * applies them and mixes, and is the only one that touches the objects. */
typedef struct au_graph {
    /* The calling thread's: ids let go of, a heap smallest first. */
    au_id last_id;
    AU_LIST(au_id) free_ids;
    /* Shared, under the lock. */
    atomic_bool lock;
    au_commands pending;
    /* The sound thread's. */
    au_commands working;
    AU_LIST(au_object) objects;
    au_bus *master;
    au_floats mixed;
} au_graph;

AU_FN void au_graph_deinit(au_graph *graph);
AU_FN au_id au_graph_next_id(au_graph *graph);
/* What a change carries is let go of here when it cannot be queued. */
AU_FN bool au_graph_submit(au_graph *graph, au_command command);
AU_FN void au_graph_delete(au_graph *graph, au_id id);
/* The changes queued, then `frames` of `channels` through the master into
 * `out`, each within -1 and 1. */
AU_FN void au_graph_get_samples(au_graph *graph, uint32_t frames, uint32_t channels, uint32_t sample_rate, float *out);

/* ---- Backends --------------------------------------------------------------- */

/* A sound device fed from a mixer: closed, its pulling stopped, before the
 * graph goes. */
typedef struct au_output {
    void *context;
    void (*close)(void *context);
    fx_audio_info info;
} au_output;

AU_FN fx_audio_status au_mixer_open(const fx_audio_device_desc *desc, void **impl, const fx_audio_backend_vtable **vtable);
/* `count` floats of `channels` mixed into `out`: what an output calls. */
AU_FN void au_mixer_pull(void *impl, uint32_t channels, uint32_t sample_rate, float *out, size_t count);

/* A sound API's half of a backend: started on a mixer, asked for `channels`
 * at `sample_rate` (0 for its own choice), its context or NULL. */
typedef struct au_output_kind {
    fx_audio_backend tag;
    const char *device_name;
    void *(*start)(void *mixer, uint32_t channels, uint32_t sample_rate);
    void (*close)(void *context);
} au_output_kind;

/* A mixer with `kind` pulling from it. */
AU_FN fx_audio_status au_output_open(const au_output_kind *kind, const fx_audio_device_desc *desc, void **impl,
                                     const fx_audio_backend_vtable **vtable);
/* `frames` of `channels`, planar, into what a sound card takes: interleaved
 * floats, or 16-bit integers clamped to -1 and 1. */
#if !defined(__wasm__)
AU_FN void au_interleave(const float *planar, uint32_t frames, uint32_t channels, void *out, bool is_float);
#endif

#if defined(_WIN32)
AU_FN fx_audio_status au_wasapi_open(const fx_audio_device_desc *desc, void **impl, const fx_audio_backend_vtable **vtable);
#elif defined(__ANDROID__)
AU_FN fx_audio_status au_opensl_open(const fx_audio_device_desc *desc, void **impl, const fx_audio_backend_vtable **vtable);
#elif defined(__linux__)
AU_FN fx_audio_status au_alsa_open(const fx_audio_device_desc *desc, void **impl, const fx_audio_backend_vtable **vtable);
#elif defined(__wasm__)
AU_FN fx_audio_status au_web_open(const fx_audio_device_desc *desc, void **impl, const fx_audio_backend_vtable **vtable);
#endif

#endif
