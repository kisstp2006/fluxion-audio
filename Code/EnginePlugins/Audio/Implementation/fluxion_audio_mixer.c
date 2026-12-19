/* SPDX-License-Identifier: MIT OR Apache-2.0 */
/* The mixer backend: a clip is a graph's data, a voice a stream feeding a bus
 * of its own - with a gain, a pan and a pitch shift on it - into the master
 * or a submix. The output backends are this with an au_output attached, which
 * pulls from it and feeds the sound card. */

#include "fluxion_audio_internal.h"

typedef struct mixer {
    au_graph graph;
    au_id master;
    au_output output;
    bool attached;
} mixer;

/* The graph objects behind one voice, zero until made, and what its stream
 * says of itself. */
typedef struct voice {
    au_id stream, bus, gain, pan, pitch;
    au_voice_state *state;
} voice;

/* A bus with a gain for its volume. */
typedef struct submix {
    au_id bus, gain;
} submix;

static au_graph *graph_of(void *impl) { return &((mixer *)impl)->graph; }
static void send(void *impl, au_command command) { au_graph_submit(graph_of(impl), command); }
static au_id bus_of(void *impl, void *output) { return output ? ((submix *)output)->bus : ((mixer *)impl)->master; }

/* Every object of it out of the graph, and its hold on its state let go. */
static void forget(au_graph *graph, voice *v) {
    const au_id ids[] = { v->pitch, v->pan, v->gain, v->bus, v->stream };
    for (size_t i = 0; i < sizeof ids / sizeof *ids; i++)
        if (ids[i]) au_graph_delete(graph, ids[i]);
    if (v->state) au_voice_state_release(v->state);
}

static fx_audio_status submit(au_graph *graph, au_command command) {
    return au_graph_submit(graph, command) ? FX_AUDIO_OK : FX_AUDIO_OUT_OF_MEMORY;
}

/* A processor made and put on bus `bus`; its id, or 0. */
static au_id processor(au_graph *graph, au_id bus, uint32_t kind, float value) {
    au_processor *made = au_processor_create(kind, value);
    if (!made) return 0;
    au_id id = au_graph_next_id(graph);
    if (!au_graph_submit(graph, (au_command){ .op = AU_INIT_PROCESSOR, .id = id, .ptr = made })) {
        au_graph_delete(graph, id);
        return 0;
    }
    au_graph_submit(graph, (au_command){ .op = AU_ADD_PROCESSOR, .id = bus, .other = id });
    return id;
}

static void destroy(void *impl) {
    mixer *self = impl;
    /* The device reads the graph: it stops first. */
    if (self->attached) self->output.close(self->output.context);
    au_graph_deinit(&self->graph);
    free(self);
}

static void info(void *impl, fx_audio_info *out) {
    mixer *self = impl;
    *out = self->attached ? self->output.info : (fx_audio_info){ FX_AUDIO_MIXER, "mixer graph, no sound device", "" };
}

static fx_audio_status add_data(void *impl, au_data *data, void **clip, fx_audio_clip_info *info) {
    *info = (fx_audio_clip_info){ data->channels, data->sample_rate, au_data_frames(data) };
    au_id id = au_graph_next_id(graph_of(impl));
    fx_audio_status status = submit(graph_of(impl), (au_command){ .op = AU_INIT_DATA, .id = id, .ptr = data });
    *clip = (void *)(uintptr_t)id;
    return status;
}

static fx_audio_status load_clip(void *impl, const fx_audio_clip_desc *desc, void **clip, fx_audio_clip_info *info) {
    au_data *data = NULL;
    fx_audio_status status = FX_AUDIO_OK;
    switch (desc->format) {
    case FX_AUDIO_PCM_S16: {
        /* Interleaved and not necessarily aligned, into planar floats: scaled
         * by 32768 both ways, so -1 is reachable. */
        uint32_t channels = desc->channels;
        size_t frames = channels ? desc->size / 2 / channels : 0, count = frames * channels;
        float *planar = malloc(count ? count * sizeof(float) : 1);
        if (!planar) return FX_AUDIO_OUT_OF_MEMORY;
        const uint8_t *bytes = desc->bytes;
        for (size_t f = 0; f < frames; f++)
            for (uint32_t c = 0; c < channels; c++) {
                const uint8_t *at = bytes + (f * channels + c) * 2;
                planar[c * frames + f] = (float)(int16_t)(at[0] | at[1] << 8) / 32768.0f;
            }
        data = au_data_pcm(channels, desc->sample_rate, planar, count);
        free(planar);
        break;
    }
    case FX_AUDIO_PCM_F32: data = au_data_pcm(desc->channels, desc->sample_rate, desc->samples, desc->count); break;
    case FX_AUDIO_VORBIS: status = au_data_vorbis(desc->bytes, desc->size, &data); break;
    case FX_AUDIO_MP3: status = au_data_mp3(desc->bytes, desc->size, &data); break;
    default: return FX_AUDIO_UNSUPPORTED;
    }
    if (status != FX_AUDIO_OK) return status;
    if (!data) return FX_AUDIO_OUT_OF_MEMORY;
    return add_data(impl, data, clip, info);
}

static fx_audio_status load_oscillator(void *impl, const fx_audio_oscillator_desc *desc, void **clip,
                                       fx_audio_clip_info *info) {
    au_data *data = au_data_oscillator(desc);
    return data ? add_data(impl, data, clip, info) : FX_AUDIO_OUT_OF_MEMORY;
}

static void unload_clip(void *impl, void *clip) { au_graph_delete(graph_of(impl), (au_id)(uintptr_t)clip); }

static fx_audio_status play(void *impl, void *clip, void *output, const fx_audio_play_desc *desc, uint64_t start,
                            void **out) {
    au_graph *graph = graph_of(impl);
    voice *v = calloc(1, sizeof *v);
    if (!v) return FX_AUDIO_OUT_OF_MEMORY;
    v->stream = au_graph_next_id(graph);
    au_voice_state *state = au_voice_state_create();
    if (!state) goto fail;
    /* The change holds it until the stream takes the hold; the voice is the other. */
    if (!au_graph_submit(graph, (au_command){ .op = AU_INIT_STREAM, .id = v->stream, .other = (au_id)(uintptr_t)clip, .ptr = state })) {
        au_voice_state_release(state);
        goto fail;
    }
    v->state = state;
    v->bus = au_graph_next_id(graph);
    if (!au_graph_submit(graph, (au_command){ .op = AU_INIT_BUS, .id = v->bus })) goto fail;
    send(impl, (au_command){ .op = AU_SET_STREAM_OUTPUT, .id = v->stream, .other = v->bus });
    send(impl, (au_command){ .op = AU_SET_BUS_OUTPUT, .id = v->bus, .other = bus_of(impl, output) });
    if (!(v->gain = processor(graph, v->bus, AU_GAIN, desc->volume))) goto fail;
    if (!(v->pan = processor(graph, v->bus, AU_PAN, desc->pan))) goto fail;
    if (!(v->pitch = processor(graph, v->bus, AU_PITCH, desc->pitch))) goto fail;
    if (desc->loop) send(impl, (au_command){ .op = AU_SET_STREAM_LOOPING, .id = v->stream, .flag = true });
    if (desc->speed != 1) send(impl, (au_command){ .op = AU_SET_STREAM_SPEED, .id = v->stream, .value = au_maxf(desc->speed, 0.01f) });
    if (start > 0) send(impl, (au_command){ .op = AU_SEEK_STREAM, .id = v->stream, .frame = start });
    if (!desc->paused) send(impl, (au_command){ .op = AU_PLAY_STREAM, .id = v->stream });
    au_voice_state_expect(state, !desc->paused, start);
    *out = v;
    return FX_AUDIO_OK;
fail:
    forget(graph, v);
    free(v);
    return FX_AUDIO_OUT_OF_MEMORY;
}

static void stop(void *impl, void *v) {
    forget(graph_of(impl), v);
    free(v);
}

static void set_volume(void *impl, void *v, float volume) {
    send(impl, (au_command){ .op = AU_SET_GAIN, .id = ((voice *)v)->gain, .value = volume });
}

static void set_pan(void *impl, void *v, float pan) {
    send(impl, (au_command){ .op = AU_SET_PAN, .id = ((voice *)v)->pan, .value = pan });
}

static void set_pitch(void *impl, void *v, float pitch) {
    send(impl, (au_command){ .op = AU_SET_PITCH, .id = ((voice *)v)->pitch, .value = pitch });
}

static void set_speed(void *impl, void *v, float speed) {
    send(impl, (au_command){ .op = AU_SET_STREAM_SPEED, .id = ((voice *)v)->stream, .value = speed });
}

static void set_looping(void *impl, void *v, bool looping) {
    send(impl, (au_command){ .op = AU_SET_STREAM_LOOPING, .id = ((voice *)v)->stream, .flag = looping });
}

static void set_paused(void *impl, void *v, bool paused) {
    voice *self = v;
    send(impl, paused ? (au_command){ .op = AU_STOP_STREAM, .id = self->stream }
                      : (au_command){ .op = AU_PLAY_STREAM, .id = self->stream });
    au_voice_state_expect(self->state, !paused, atomic_load_explicit(&self->state->frame, memory_order_relaxed));
}

static void seek(void *impl, void *v, uint64_t frame) {
    voice *self = v;
    send(impl, (au_command){ .op = AU_SEEK_STREAM, .id = self->stream, .frame = frame });
    au_voice_state_expect(self->state, atomic_load_explicit(&self->state->playing, memory_order_acquire), frame);
}

static void set_output(void *impl, void *v, void *output) {
    send(impl, (au_command){ .op = AU_SET_BUS_OUTPUT, .id = ((voice *)v)->bus, .other = bus_of(impl, output) });
}

static void status(void *impl, void *v, fx_audio_backend_status *out) {
    (void)impl;
    au_voice_state *state = ((voice *)v)->state;
    out->playing = atomic_load_explicit(&state->playing, memory_order_acquire);
    out->frame = atomic_load_explicit(&state->frame, memory_order_relaxed);
    out->ends = atomic_load_explicit(&state->ends, memory_order_acquire);
}

static fx_audio_status create_submix(void *impl, void *output, float volume, void **out) {
    au_graph *graph = graph_of(impl);
    submix *s = malloc(sizeof *s);
    if (!s) return FX_AUDIO_OUT_OF_MEMORY;
    s->bus = au_graph_next_id(graph);
    if (!au_graph_submit(graph, (au_command){ .op = AU_INIT_BUS, .id = s->bus })) goto fail;
    send(impl, (au_command){ .op = AU_SET_BUS_OUTPUT, .id = s->bus, .other = bus_of(impl, output) });
    if (!(s->gain = processor(graph, s->bus, AU_GAIN, volume))) goto fail;
    *out = s;
    return FX_AUDIO_OK;
fail:
    au_graph_delete(graph, s->bus);
    free(s);
    return FX_AUDIO_OUT_OF_MEMORY;
}

static void destroy_submix(void *impl, void *s) {
    au_graph_delete(graph_of(impl), ((submix *)s)->gain);
    au_graph_delete(graph_of(impl), ((submix *)s)->bus);
    free(s);
}

static void set_submix_volume(void *impl, void *s, float volume) {
    send(impl, (au_command){ .op = AU_SET_GAIN, .id = ((submix *)s)->gain, .value = volume });
}

static void set_submix_output(void *impl, void *s, void *output) {
    send(impl, (au_command){ .op = AU_SET_BUS_OUTPUT, .id = ((submix *)s)->bus, .other = bus_of(impl, output) });
}

AU_FN void au_mixer_pull(void *impl, uint32_t channels, uint32_t sample_rate, float *out, size_t count) {
    au_graph_get_samples(graph_of(impl), (uint32_t)(count / channels), channels, sample_rate, out);
}

/* With a sound device attached it is the one that pulls, and `out` is left
 * as it is rather than racing it. */
static void mix(void *impl, uint32_t channels, uint32_t sample_rate, float *out, size_t count) {
    if (!((mixer *)impl)->attached) au_mixer_pull(impl, channels, sample_rate, out, count);
}

static const fx_audio_backend_vtable vtable = {
    destroy,     info,       load_clip, load_oscillator, unload_clip,   play,           stop,
    set_volume,  set_pan,    set_pitch, set_speed,       set_looping,   set_paused,     seek,
    set_output,  status,     create_submix, destroy_submix, set_submix_volume, set_submix_output, mix,
};

AU_FN fx_audio_status au_mixer_open(const fx_audio_device_desc *desc, void **impl, const fx_audio_backend_vtable **out) {
    (void)desc;
    mixer *self = calloc(1, sizeof *self);
    if (!self) return FX_AUDIO_OUT_OF_MEMORY;
    self->master = au_graph_next_id(&self->graph);
    if (!au_graph_submit(&self->graph, (au_command){ .op = AU_INIT_BUS, .id = self->master }) ||
        !au_graph_submit(&self->graph, (au_command){ .op = AU_SET_MASTER_BUS, .id = self->master })) {
        au_graph_deinit(&self->graph);
        free(self);
        return FX_AUDIO_OUT_OF_MEMORY;
    }
    *impl = self;
    *out = &vtable;
    return FX_AUDIO_OK;
}

AU_FN fx_audio_status au_output_open(const au_output_kind *kind, const fx_audio_device_desc *desc, void **impl,
                                     const fx_audio_backend_vtable **out) {
    fx_audio_status status = au_mixer_open(desc, impl, out);
    if (status != FX_AUDIO_OK) return status;
    mixer *self = *impl;
    if (!(self->output.context = kind->start(self, desc->channels, desc->sample_rate))) {
        destroy(self);
        return FX_AUDIO_NO_DEVICE;
    }
    self->output.close = kind->close;
    self->output.info = (fx_audio_info){ kind->tag, kind->device_name, "" };
    self->attached = true;
    return FX_AUDIO_OK;
}

#if !defined(__wasm__) /* The page interleaves its own. */
AU_FN void au_interleave(const float *planar, uint32_t frames, uint32_t channels, void *out, bool is_float) {
    float *floats = out;
    int16_t *ints = out;
    for (uint32_t c = 0; c < channels; c++) {
        const float *from = planar + (size_t)c * frames;
        if (is_float)
            for (uint32_t f = 0; f < frames; f++) floats[(size_t)f * channels + c] = from[f];
        else
            for (uint32_t f = 0; f < frames; f++)
                ints[(size_t)f * channels + c] = (int16_t)(au_maxf(-1, au_minf(from[f], 1)) * 32767.0f);
    }
}
#endif
