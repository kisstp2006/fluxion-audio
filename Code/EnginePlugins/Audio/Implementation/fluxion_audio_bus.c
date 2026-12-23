/* SPDX-License-Identifier: MIT OR Apache-2.0 */
/* Where streams and other buses mix together, through its processors, into
 * another bus or as the master. A stream at another rate or speed is
 * resampled to the output's, and one of other channels mixed up or down. */

#include "fluxion_audio_internal.h"

AU_FN bool au_reserve(void **items, size_t *cap, size_t need, size_t size) {
    if (need <= *cap) return true;
    size_t grown = *cap ? *cap * 2 : 8;
    if (grown < need) grown = need;
    void *moved = realloc(*items, grown * size);
    if (!moved) return false;
    *items = moved;
    *cap = grown;
    return true;
}

static size_t find(const au_ptrs *list, void *item) {
    for (size_t i = 0; i < list->len; i++)
        if (list->items[i] == item) return i;
    return SIZE_MAX;
}

AU_FN bool au_ptrs_has(const au_ptrs *list, void *item) { return find(list, item) != SIZE_MAX; }

AU_FN bool au_ptrs_add_unique(au_ptrs *list, void *item) {
    if (au_ptrs_has(list, item)) return true;
    if (!AU_RESERVE(list, list->len + 1)) return false;
    list->items[list->len++] = item;
    return true;
}

/* Taken out in order: the order things are mixed in is the order of their sums. */
AU_FN void au_ptrs_remove(au_ptrs *list, void *item) {
    size_t at = find(list, item);
    if (at == SIZE_MAX) return;
    memmove(list->items + at, list->items + at + 1, (list->len - at - 1) * sizeof(void *));
    list->len--;
}

AU_FN au_bus *au_bus_create(void) { return calloc(1, sizeof(au_bus)); }

/* Taken out of what it feeds, and let go of by what feeds it. */
AU_FN void au_bus_destroy(au_bus *bus) {
    if (bus->output) au_ptrs_remove(&bus->output->input_buses, bus);
    for (size_t i = 0; i < bus->input_buses.len; i++) ((au_bus *)bus->input_buses.items[i])->output = NULL;
    for (size_t i = 0; i < bus->input_streams.len; i++) ((au_stream *)bus->input_streams.items[i])->output = NULL;
    for (size_t i = 0; i < bus->processors.len; i++) ((au_processor *)bus->processors.items[i])->bus = NULL;
    free(bus->input_buses.items);
    free(bus->input_streams.items);
    free(bus->processors.items);
    free(bus->resample_buffer.items);
    free(bus->mix_buffer.items);
    free(bus->buffer.items);
    free(bus);
}

AU_FN bool au_bus_set_output(au_bus *bus, au_bus *output) {
    if (bus->output) au_ptrs_remove(&bus->output->input_buses, bus);
    bus->output = output;
    return !output || au_ptrs_add_unique(&output->input_buses, bus);
}

AU_FN bool au_bus_add_processor(au_bus *bus, au_processor *processor) {
    if (au_ptrs_has(&bus->processors, processor)) return true;
    if (!AU_RESERVE(&bus->processors, bus->processors.len + 1)) return false;
    if (processor->bus) au_bus_remove_processor(processor->bus, processor);
    processor->bus = bus;
    bus->processors.items[bus->processors.len++] = processor;
    return true;
}

AU_FN void au_bus_remove_processor(au_bus *bus, au_processor *processor) {
    if (!au_ptrs_has(&bus->processors, processor)) return;
    processor->bus = NULL;
    au_ptrs_remove(&bus->processors, processor);
}

static void add(float *samples, const float *added, size_t n) {
    for (size_t i = 0; i < n; i++) samples[i] += added[i];
}

/* `source_frames` of each channel, channel c's at source[c * stride], laid
 * over `frames` by straight lines between neighbours, the last on the last. */
static bool resample_strided(uint32_t channels, uint32_t source_frames, const float *source, size_t stride,
                             uint32_t frames, au_floats *samples) {
    if (!au_resize(samples, (size_t)frames * channels)) return false;
    float *out = samples->items;
    if (source_frames < 2 || frames < 2) {
        /* Too few on either side to lay one across the other: the last held. */
        memset(out, 0, samples->len * sizeof(float));
        if (source_frames == 0) return true;
        for (uint32_t c = 0; c < channels; c++)
            for (uint32_t f = 0; f < frames; f++) out[(size_t)c * frames + f] = source[c * stride + source_frames - 1];
        return true;
    }
    /* Each frame's place worked out on its own, not added up: a sum drifts.
     * A run of frames at a time, then each channel laid over them. */
    enum { RUN = 64 };
    const double scale = (double)(source_frames - 1) / (double)(frames - 1), limit = (double)source_frames;
    const uint32_t last_pair = source_frames - 2;
    uint32_t currents[RUN];
    float fractions[RUN];
    for (uint32_t start = 0; start < frames - 1; start += RUN) {
        uint32_t count = frames - 1 - start < RUN ? frames - 1 - start : RUN;
        for (uint32_t i = 0; i < count; i++) {
            double position = (double)(start + i) * scale;
            uint32_t current = (uint32_t)__builtin_fmin(position, limit);
            if (current > last_pair) current = last_pair;
            currents[i] = current;
            fractions[i] = (float)(position - (double)current);
        }
        for (uint32_t c = 0; c < channels; c++) {
            const float *from = source + c * stride;
            float *to = out + (size_t)c * frames + start;
            for (uint32_t i = 0; i < count; i++) {
                float a = from[currents[i]];
                to[i] = a + (from[currents[i] + 1] - a) * fractions[i];
            }
        }
    }
    for (uint32_t c = 0; c < channels; c++)
        out[(size_t)c * frames + frames - 1] = source[c * stride + source_frames - 1];
    return true;
}

/* `source_channels` mixed up or down to `channels`: mono, stereo, quad, 5.1
 * and 7.1, the centre and the surrounds a little under the fronts. Between any
 * other counts each channel goes to its own, so that no output is silent. */
static bool convert(uint32_t frames, uint32_t source_channels, const float *s, uint32_t channels, au_floats *samples) {
    if (!au_resize(samples, (size_t)frames * channels)) return false;
    float *out = samples->items;
    const size_t n = frames;
    if (source_channels == channels) {
        memcpy(out, s, samples->len * sizeof(float));
        return true;
    }
    memset(out, 0, samples->len * sizeof(float));
    const uint32_t pair = source_channels << 4 | channels;
    for (size_t f = 0; f < n; f++) {
        switch (pair) {
        case 0x12:
        case 0x14:
        case 0x18: out[f] = s[f], out[n + f] = s[f]; break;
        case 0x16: out[2 * n + f] = s[f]; break;
        case 0x21: out[f] = (s[f] + s[n + f]) * 0.5f; break;
        case 0x24:
        case 0x26:
        case 0x28: out[f] = s[f], out[n + f] = s[n + f]; break;
        case 0x41: out[f] = (s[f] + s[n + f] + s[2 * n + f] + s[3 * n + f]) * 0.25f; break;
        case 0x42:
            out[f] = (s[f] + s[2 * n + f]) * 0.5f;
            out[n + f] = (s[n + f] + s[3 * n + f]) * 0.5f;
            break;
        case 0x46:
        case 0x48:
            out[f] = s[f], out[n + f] = s[n + f];
            out[4 * n + f] = s[2 * n + f], out[5 * n + f] = s[3 * n + f];
            break;
        case 0x61: out[f] = (s[f] + s[n + f]) * 0.7071f + s[2 * n + f] + (s[4 * n + f] + s[5 * n + f]) * 0.5f; break;
        case 0x62:
            out[f] = s[f] + (s[2 * n + f] + s[4 * n + f]) * 0.7071f;
            out[n + f] = s[n + f] + (s[2 * n + f] + s[5 * n + f]) * 0.7071f;
            break;
        case 0x64:
            out[f] = s[f] + s[2 * n + f] * 0.7071f;
            out[n + f] = s[n + f] + s[2 * n + f] * 0.7071f;
            out[2 * n + f] = s[4 * n + f], out[3 * n + f] = s[5 * n + f];
            break;
        case 0x81:
            out[f] = (s[f] + s[n + f]) * 0.7071f + s[2 * n + f] +
                     (s[4 * n + f] + s[5 * n + f] + s[6 * n + f] + s[7 * n + f]) * 0.5f;
            break;
        case 0x82:
            out[f] = s[f] + (s[2 * n + f] + s[4 * n + f] + s[6 * n + f]) * 0.7071f;
            out[n + f] = s[n + f] + (s[2 * n + f] + s[5 * n + f] + s[7 * n + f]) * 0.7071f;
            break;
        case 0x84:
            out[f] = s[f] + s[2 * n + f] * 0.7071f;
            out[n + f] = s[n + f] + s[2 * n + f] * 0.7071f;
            out[2 * n + f] = s[4 * n + f] + s[6 * n + f] * 0.7071f;
            out[3 * n + f] = s[5 * n + f] + s[7 * n + f] * 0.7071f;
            break;
        case 0x86:
            for (uint32_t c = 0; c < channels; c++) out[c * n + f] = s[c * n + f];
            out[4 * n + f] += s[6 * n + f] * 0.7071f, out[5 * n + f] += s[7 * n + f] * 0.7071f;
            break;
        default:
            for (uint32_t c = 0; c < channels && c < source_channels; c++) out[c * n + f] = s[c * n + f];
            if (source_channels == 1) out[n + f] = s[f];
        }
    }
    return true;
}

/* How many of the clip's frames these are: its rate against the output's,
 * times the speed, and what the last mix owed, so a rate that is no whole
 * number of frames a mix keeps its time. */
static uint32_t source_frames_of(au_stream *stream, uint32_t frames, uint32_t sample_rate) {
    double exact = (double)frames * (double)stream->data->sample_rate * (double)stream->speed / (double)sample_rate +
                   stream->carry;
    uint32_t source_frames = (uint32_t)__builtin_fmax(exact, 1);
    stream->carry = __builtin_fmax(-1, __builtin_fmin(exact - (double)source_frames, 1));
    return source_frames;
}

/* What `stream` plays over `frames` of the output in `channels`: resampled and
 * mixed up or down as need be, in one of this bus's buffers or `converted`. */
static const float *stream_samples(au_bus *bus, au_stream *stream, uint32_t source_frames, uint32_t frames,
                                   uint32_t channels, au_floats *converted) {
    uint32_t source_channels = stream->data->channels;
    if (source_frames != frames) {
        if (!au_stream_generate(stream, source_frames, &bus->resample_buffer)) return NULL;
        if (!resample_strided(source_channels, source_frames, bus->resample_buffer.items, source_frames, frames,
                              &bus->mix_buffer))
            return NULL;
    } else if (!au_stream_generate(stream, frames, &bus->mix_buffer)) {
        return NULL;
    }
    if (source_channels == channels) return bus->mix_buffer.items;
    return convert(frames, source_channels, bus->mix_buffer.items, channels, converted) ? converted->items : NULL;
}

/* into[i] += source[i] * factors[0] * factors[1] ..., in that order. */
static inline void scale_add(float *into, const float *source, size_t n, const float *factors, uint32_t count) {
    switch (count) {
    case 0: add(into, source, n); break;
#define SCALE_ADD(k, ...)                                                                                              \
    case k:                                                                                                            \
        for (size_t i = 0; i < n; i++) into[i] += source[i] __VA_ARGS__;                                               \
        break;
        SCALE_ADD(1, *factors[0])
        SCALE_ADD(2, *factors[0] * factors[1])
        SCALE_ADD(3, *factors[0] * factors[1] * factors[2])
        SCALE_ADD(4, *factors[0] * factors[1] * factors[2] * factors[3])
#undef SCALE_ADD
    }
}

enum { SIMPLE_FACTORS = 4, SIMPLE_CHANNELS = 8 };

/* This bus's samples added to `into` with nothing in between, when it is one
 * stream through processors that only scale each channel - a gain, a pan, a
 * pitch left at 1 - which is a voice's bus: each sample times each factor in
 * the processors' order, then added, as generating it and adding would have
 * it, without the passes over a buffer of its own. 0 for any other bus, -1
 * when out of memory. */
static int add_simple(au_bus *bus, uint32_t frames, uint32_t channels, uint32_t sample_rate, float *into,
                      au_floats *scratch) {
    if (bus->input_buses.len != 0 || bus->input_streams.len != 1) return 0;
    if (channels > SIMPLE_CHANNELS || bus->processors.len > SIMPLE_FACTORS) return 0;
    float factors[SIMPLE_CHANNELS][SIMPLE_FACTORS];
    uint32_t count = 0;
    for (size_t p = 0; p < bus->processors.len; p++) {
        const au_processor *processor = bus->processors.items[p];
        if (!processor->enabled) continue;
        float value = processor->value;
        switch (processor->kind) {
        case AU_GAIN:
            for (uint32_t c = 0; c < channels; c++) factors[c][count] = value;
            count++;
            break;
        case AU_PAN:
            if (!au_pans(channels)) continue;
            for (uint32_t c = 0; c < channels; c++) factors[c][count] = au_pan_factor(value, c);
            count++;
            break;
        default:
            if (processor->pitch.pitch != 1) return 0;
        }
    }
    /* A factor that is no number would make something of a stopped stream's
     * silence. */
    for (uint32_t c = 0; c < channels; c++)
        for (uint32_t k = 0; k < count; k++)
            if (!__builtin_isfinite(factors[c][k])) return 0;

    au_stream *stream = bus->input_streams.items[0];
    if (!stream->playing) return 1;
    const uint32_t source_channels = stream->data->channels, source_frames = source_frames_of(stream, frames, sample_rate);
    const bool mono_on_two = source_channels == 1 && channels == 2;
    const size_t n = frames;
    /* Samples in memory, in the output's channels or mono on two: read where
     * they are, and resampled from there at another rate or speed. */
    if (source_channels == channels || mono_on_two) {
        size_t stride;
        const float *source = au_stream_take_in_place(stream, source_frames, &stride);
        if (source) {
            if (source_frames != frames) {
                if (!resample_strided(mono_on_two ? 1 : channels, source_frames, source, stride, frames, &bus->mix_buffer))
                    return -1;
                source = bus->mix_buffer.items;
                stride = n;
            }
            for (uint32_t c = 0; c < channels; c++)
                scale_add(into + c * n, source + (mono_on_two ? 0 : c * stride), n, factors[c], count);
            return 1;
        }
    }
    /* Mono on two channels: the one channel read twice, not copied to two. */
    const float *mixed = stream_samples(bus, stream, source_frames, frames, mono_on_two ? 1 : channels, scratch);
    if (!mixed) return -1;
    for (uint32_t c = 0; c < channels; c++) scale_add(into + c * n, mixed + (mono_on_two ? 0 : c * n), n, factors[c], count);
    return 1;
}

AU_FN bool au_bus_generate(au_bus *bus, uint32_t frames, uint32_t channels, uint32_t sample_rate, au_floats *samples) {
    const size_t n = (size_t)frames * channels;
    if (!au_resize(samples, n)) return false;
    memset(samples->items, 0, n * sizeof(float));
    for (size_t i = 0; i < bus->input_buses.len; i++) {
        au_bus *input = bus->input_buses.items[i];
        int simple = add_simple(input, frames, channels, sample_rate, samples->items, &bus->buffer);
        if (simple < 0) return false;
        if (simple) continue;
        if (!au_bus_generate(input, frames, channels, sample_rate, &bus->buffer)) return false;
        add(samples->items, bus->buffer.items, n);
    }
    for (size_t i = 0; i < bus->input_streams.len; i++) {
        au_stream *stream = bus->input_streams.items[i];
        if (!stream->playing) continue;
        const float *mixed = stream_samples(bus, stream, source_frames_of(stream, frames, sample_rate), frames, channels,
                                            &bus->buffer);
        if (!mixed) return false;
        add(samples->items, mixed, n);
    }
    for (size_t i = 0; i < bus->processors.len; i++) {
        au_processor *processor = bus->processors.items[i];
        if (processor->enabled) au_processor_process(processor, frames, channels, sample_rate, samples->items);
    }
    return true;
}
