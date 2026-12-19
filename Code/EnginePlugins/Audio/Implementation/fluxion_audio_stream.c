/* SPDX-License-Identifier: MIT OR Apache-2.0 */
/* A clip being played: a place in it, the bus it feeds, and how it goes -
 * looping or not, at what speed - said to a voice state any thread reads. */

#include "fluxion_audio_internal.h"

AU_FN au_voice_state *au_voice_state_create(void) {
    au_voice_state *state = malloc(sizeof *state);
    if (!state) return NULL;
    atomic_init(&state->holders, 2);
    atomic_init(&state->playing, 0);
    atomic_init(&state->ends, 0);
    atomic_init(&state->frame, 0);
    return state;
}

AU_FN void au_voice_state_release(au_voice_state *state) {
    if (atomic_fetch_sub_explicit(&state->holders, 1, memory_order_acq_rel) == 1) free(state);
}

AU_FN void au_voice_state_expect(au_voice_state *state, bool playing, uint64_t frame) {
    atomic_store_explicit(&state->frame, (size_t)frame, memory_order_relaxed);
    atomic_store_explicit(&state->playing, playing, memory_order_release);
}

static void publish(au_stream *stream) {
    if (stream->state) au_voice_state_expect(stream->state, stream->playing, stream->position);
}

AU_FN au_stream *au_stream_create(au_data *data, au_voice_state *state) {
    au_stream *stream = malloc(sizeof *stream);
    if (!stream) return NULL;
    *stream = (au_stream){ .data = data, .state = state, .speed = 1 };
    if (!au_reader_init(&stream->reader, data)) {
        free(stream);
        return NULL;
    }
    return stream;
}

AU_FN void au_stream_destroy(au_stream *stream) {
    if (stream->output) au_ptrs_remove(&stream->output->input_streams, stream);
    if (stream->state) au_voice_state_release(stream->state);
    au_reader_deinit(&stream->reader);
    free(stream);
}

AU_FN bool au_stream_set_output(au_stream *stream, au_bus *output) {
    if (stream->output) au_ptrs_remove(&stream->output->input_streams, stream);
    stream->output = output;
    return !output || au_ptrs_add_unique(&output->input_streams, stream);
}

AU_FN void au_stream_play(au_stream *stream) {
    stream->playing = true;
    publish(stream);
}

AU_FN void au_stream_stop(au_stream *stream, bool reset) {
    stream->playing = false;
    if (reset) au_stream_seek(stream, 0);
    else publish(stream);
}

AU_FN void au_stream_set_speed(au_stream *stream, float speed) { stream->speed = speed > 0 ? speed : 0; }

/* From frame `to` on - its end, for one past it. */
AU_FN void au_stream_seek(au_stream *stream, uint64_t to) {
    uint64_t frames = au_data_frames(stream->data), at = frames != 0 && to > frames ? frames : to;
    au_reader_rewind(&stream->reader, stream->data, at);
    stream->position = at;
    stream->carry = 0;
    publish(stream);
}

/* Stopped at its end, back at the start, and said. */
static void end(au_stream *stream) {
    stream->playing = false;
    au_reader_rewind(&stream->reader, stream->data, 0);
    stream->position = 0;
    if (stream->state) atomic_fetch_add_explicit(&stream->state->ends, 1, memory_order_release);
}

AU_FN bool au_stream_generate(au_stream *stream, uint32_t frames, au_floats *samples) {
    au_data *data = stream->data;
    if (!au_resize(samples, (size_t)frames * data->channels)) return false;
    uint64_t length = au_data_frames(data);
    uint32_t done = 0;
    while (done < frames && stream->playing) {
        uint32_t wanted = frames - done, got = au_reader_read(&stream->reader, data, samples->items, frames, done, wanted);
        done += got;
        stream->position += got;
        /* All that was asked for - and one of a known length that played its
         * last frame with it ends now, not a mix later. */
        if (got == wanted && (stream->looping || length == 0 || stream->position < length)) break;
        /* A clip that looped round and read nothing ends rather than going
         * round for ever. */
        if (stream->looping && stream->position > 0) {
            au_reader_rewind(&stream->reader, data, 0);
            stream->position = 0;
            continue;
        }
        end(stream);
    }
    for (uint32_t c = 0; c < data->channels; c++)
        memset(samples->items + (size_t)c * frames + done, 0, (size_t)(frames - done) * sizeof(float));
    publish(stream);
    return true;
}

AU_FN const float *au_stream_take_in_place(au_stream *stream, uint32_t frames, size_t *stride) {
    if (!stream->playing || frames == 0 || stream->data->kind != AU_PCM) return NULL;
    uint64_t total = au_data_frames(stream->data), cursor = stream->reader.cursor;
    if (cursor + frames > total) return NULL;
    /* One that plays its last frame now and does not loop ends: generate's. */
    if (!stream->looping && cursor + frames == total) return NULL;
    stream->reader.cursor += frames;
    stream->position += frames;
    publish(stream);
    *stride = (size_t)total;
    return stream->data->pcm.samples + cursor;
}
