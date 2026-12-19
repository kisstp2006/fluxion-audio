/* SPDX-License-Identifier: MIT OR Apache-2.0 */
/* What a clip is - samples in memory, a waveform made as it plays, or the
 * bytes of an Ogg Vorbis or MP3 file decoded as they play - and a place being
 * read in one. Coming to the end and going round again are the stream's. */

#include "fluxion_audio_internal.h"
#include "fluxion_audio_decoders.h"

#define MP3_MAX_SAMPLES (1152 * 2)

struct au_mp3_reader {
    mp3dec_t decoder;
    /* The next frame of the index, the channels of the last one decoded, its
     * frames of sound and how many are used. */
    size_t cursor;
    uint32_t frame_channels, decoded, at;
    /* Frames still to let go of before the place asked for, and before the
     * end of the music. */
    uint64_t pending, left;
    /* Last: what a reader at the start is, without it - nothing of it is read
     * before the next frame is decoded into it. */
    float pcm[MP3_MAX_SAMPLES];
};

enum { MP3_STATE = offsetof(au_mp3_reader, pcm) };

AU_FN au_data *au_data_pcm(uint32_t channels, uint32_t sample_rate, const float *planar, size_t count) {
    au_data *data = malloc(sizeof *data);
    float *samples = malloc(count ? count * sizeof(float) : 1);
    if (!data || !samples) {
        free(data);
        free(samples);
        return NULL;
    }
    if (count) memcpy(samples, planar, count * sizeof(float));
    *data = (au_data){ .channels = channels, .sample_rate = sample_rate, .kind = AU_PCM, .pcm = { samples, count } };
    return data;
}

AU_FN au_data *au_data_oscillator(const fx_audio_oscillator_desc *desc) {
    au_data *data = malloc(sizeof *data);
    if (!data) return NULL;
    *data = (au_data){ .channels = 1, .sample_rate = desc->sample_rate, .kind = AU_OSCILLATOR };
    data->oscillator.type = desc->type;
    data->oscillator.frequency = desc->frequency;
    data->oscillator.amplitude = desc->amplitude;
    data->oscillator.frames = fx_audio_oscillator_frames(desc);
    return data;
}

AU_FN fx_audio_status au_data_vorbis(const uint8_t *bytes, size_t size, au_data **out) {
    if (size > INT32_MAX) return FX_AUDIO_DECODE_FAILED;
    uint8_t *encoded = malloc(size ? size : 1);
    au_data *data = malloc(sizeof *data);
    if (!encoded || !data) {
        free(encoded);
        free(data);
        return FX_AUDIO_OUT_OF_MEMORY;
    }
    if (size) memcpy(encoded, bytes, size);
    stb_vorbis *setup = stb_vorbis_open_memory(encoded, (int)size, NULL, NULL);
    stb_vorbis_info info = setup ? stb_vorbis_get_info(setup) : (stb_vorbis_info){ 0 };
    if (!setup || info.channels <= 0) {
        if (setup) stb_vorbis_close(setup);
        free(encoded);
        free(data);
        return FX_AUDIO_DECODE_FAILED;
    }
    /* The length, read to the last page on a clone: the setup stays as opened. */
    stb_vorbis *probe = fx_audio_vorbis_clone(setup);
    if (!probe) {
        stb_vorbis_close(setup);
        free(encoded);
        free(data);
        return FX_AUDIO_OUT_OF_MEMORY;
    }
    uint64_t length = stb_vorbis_stream_length_in_samples(probe);
    fx_audio_vorbis_close_clone(probe);
    *data = (au_data){ .channels = (uint32_t)info.channels, .sample_rate = info.sample_rate, .kind = AU_VORBIS };
    data->vorbis.encoded = encoded;
    data->vorbis.frames = length;
    data->vorbis.setup = setup;
    *out = data;
    return FX_AUDIO_OK;
}

static uint32_t read_be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

/* Whether `frame` is a first frame that only says how the file was encoded -
 * a Xing or Info header - and the encoder's delay and padding its LAME tag
 * says, which are left out so a clip that loops goes round without a gap. */
static bool mp3_tag(const uint8_t *frame, size_t len, uint32_t *delay, uint32_t *padding) {
    if (len < 4) return false;
    bool mpeg1 = frame[1] & 0x08, mono = (frame[3] & 0xC0) == 0xC0, crc = !(frame[1] & 0x01);
    size_t at = 4 + (crc ? 2 : 0) + (mpeg1 ? (mono ? 17 : 32) : (mono ? 9 : 17));
    if (at + 8 > len) return false;
    if (memcmp(frame + at, "Xing", 4) && memcmp(frame + at, "Info", 4)) return false;
    uint32_t flags = read_be32(frame + at + 4);
    at += 8;
    if (flags & 1) at += 4;
    if (flags & 2) at += 4;
    if (flags & 4) at += 100;
    if (flags & 8) at += 4;
    *delay = *padding = 0;
    if (at + 24 <= len && frame[at] != 0) {
        const uint8_t *tag = frame + at + 21;
        int32_t d = (((int32_t)tag[0] << 4) | (tag[1] >> 4)) + 529;
        int32_t p = (((int32_t)(tag[1] & 0x0F) << 8) | tag[2]) - 529;
        *delay = d > 0 ? (uint32_t)d : 0;
        *padding = p > 0 ? (uint32_t)p : 0;
    }
    return true;
}

/* The file's bytes, copied, and an index of its MPEG frames - which of the
 * clip's frames of sound each holds - for a seek to start near its place. */
AU_FN fx_audio_status au_data_mp3(const uint8_t *bytes, size_t size, au_data **out) {
    uint8_t *encoded = malloc(size ? size : 1);
    mp3dec_t decoder;
    AU_LIST(au_mp3_frame) index = { 0 };
    fx_audio_status status = FX_AUDIO_OUT_OF_MEMORY;
    if (!encoded) goto fail;
    if (size) memcpy(encoded, bytes, size);
    mp3dec_init(&decoder);
    size_t at = 0;
    uint64_t total = 0;
    uint32_t delay = 0, padding = 0, channels = 0, sample_rate = 0;
    bool first = true;
    while (at < size) {
        mp3dec_frame_info_t info = { 0 };
        int remaining = (int)(size - at < INT32_MAX ? size - at : INT32_MAX);
        int count = mp3dec_decode_frame(&decoder, encoded + at, remaining, NULL, &info);
        if (info.frame_bytes == 0) break;
        if (count > 0) {
            size_t start = at + (size_t)info.frame_offset, length = (size_t)(info.frame_bytes - info.frame_offset);
            bool tag = first && mp3_tag(encoded + start, length < size - start ? length : size - start, &delay, &padding);
            first = false;
            if (tag) {
                channels = (uint32_t)info.channels;
                sample_rate = (uint32_t)info.hz;
                at += (size_t)info.frame_bytes;
                continue;
            }
            if (index.len == 0 && channels == 0) {
                channels = (uint32_t)info.channels;
                sample_rate = (uint32_t)info.hz;
            }
            if (!AU_RESERVE(&index, index.len + 1)) goto fail;
            index.items[index.len++] = (au_mp3_frame){ start, total, (uint32_t)count };
            total += (uint64_t)count;
        }
        at += (size_t)info.frame_bytes;
    }
    status = FX_AUDIO_DECODE_FAILED;
    if (index.len == 0 || channels == 0) goto fail;
    au_data *data = malloc(sizeof *data);
    status = FX_AUDIO_OUT_OF_MEMORY;
    if (!data) goto fail;
    uint64_t skip = delay < total ? delay : total, rest = total - skip;
    uint64_t end = total - (padding < rest ? padding : rest);
    *data = (au_data){ .channels = channels, .sample_rate = sample_rate, .kind = AU_MP3 };
    data->mp3.encoded = encoded;
    data->mp3.size = size;
    data->mp3.index = index.items;
    data->mp3.count = index.len;
    data->mp3.skip = skip;
    data->mp3.music = end - skip;
    *out = data;
    return FX_AUDIO_OK;
fail:
    free(encoded);
    free(index.items);
    return status;
}

AU_FN void au_data_destroy(au_data *data) {
    switch (data->kind) {
    case AU_PCM: free(data->pcm.samples); break;
    case AU_VORBIS:
        stb_vorbis_close(data->vorbis.setup);
        free(data->vorbis.encoded);
        break;
    case AU_MP3:
        free(data->mp3.encoded);
        free(data->mp3.index);
        free(data->mp3.start);
        break;
    }
    free(data);
}

AU_FN uint64_t au_data_frames(const au_data *data) {
    switch (data->kind) {
    case AU_PCM: return data->channels ? data->pcm.count / data->channels : 0;
    case AU_OSCILLATOR: return data->oscillator.frames;
    case AU_VORBIS: return data->vorbis.frames;
    default: return data->mp3.music;
    }
}

/* ---- MP3: decoded a frame at a time ----------------------------------------- */

static bool mp3_decode_next(au_mp3_reader *r, const au_data *data) {
    if (r->cursor >= data->mp3.count) return false;
    size_t from = data->mp3.index[r->cursor++].offset, left = data->mp3.size - from;
    mp3dec_frame_info_t info = { 0 };
    int count = mp3dec_decode_frame(&r->decoder, data->mp3.encoded + from, (int)(left < INT32_MAX ? left : INT32_MAX),
                                    r->pcm, &info);
    r->frame_channels = info.channels > 0 ? (uint32_t)info.channels : 1;
    r->decoded = count > 0 ? (uint32_t)count : 0;
    uint32_t skipped = r->pending < r->decoded ? (uint32_t)r->pending : r->decoded;
    r->at = skipped;
    r->pending -= skipped;
    return true;
}

/* From the frame holding `frame`, the few before it decoded and let go: a
 * frame's sound may start in the bytes of the ones before. The start, where
 * every voice begins and every loop goes back to, is worked out once a clip
 * and copied after that: a decoder at the start is the same whoever made it. */
static void mp3_rewind(au_mp3_reader *r, au_data *data, uint64_t frame) {
    if (frame == 0 && data->mp3.start) {
        memcpy(r, data->mp3.start, MP3_STATE);
        return;
    }
    const au_mp3_frame *index = data->mp3.index;
    size_t count = data->mp3.count, after = 0;
    uint64_t target = frame + data->mp3.skip;
    while (after < count && index[after].first <= target) after++;
    size_t holding = after ? after - 1 : 0;
    mp3dec_init(&r->decoder);
    r->pending = 0;
    r->cursor = holding >= 3 ? holding - 3 : 0;
    while (r->cursor < holding) mp3_decode_next(r, data);
    r->decoded = r->at = 0;
    r->pending = holding < count && target > index[holding].first ? target - index[holding].first : 0;
    uint64_t length = au_data_frames(data);
    r->left = frame < length ? length - frame : 0;
    if (frame == 0 && (data->mp3.start = malloc(MP3_STATE))) memcpy(data->mp3.start, r, MP3_STATE);
}

static uint32_t mp3_read(au_mp3_reader *r, const au_data *data, float *out, uint32_t stride, uint32_t offset,
                         uint32_t count) {
    uint32_t channels = data->channels, got = 0;
    while (got < count && r->left > 0) {
        if (r->at == r->decoded) {
            if (!mp3_decode_next(r, data)) break;
            continue;
        }
        uint64_t room = count - got < r->decoded - r->at ? count - got : r->decoded - r->at;
        uint32_t taken = (uint32_t)(room < r->left ? room : r->left);
        const float *from = r->pcm + (size_t)r->at * r->frame_channels;
        if (r->frame_channels == 1) {
            for (uint32_t c = 0; c < channels; c++) memcpy(out + (size_t)c * stride + offset + got, from, taken * sizeof(float));
        } else if (r->frame_channels == channels) {
            for (uint32_t c = 0; c < channels; c++) {
                float *to = out + (size_t)c * stride + offset + got;
                for (uint32_t f = 0; f < taken; f++) to[f] = from[(size_t)f * channels + c];
            }
        } else {
            for (uint32_t f = 0; f < taken; f++) {
                float mixed = (from[(size_t)f * r->frame_channels] + from[(size_t)f * r->frame_channels + 1]) * 0.5f;
                for (uint32_t c = 0; c < channels; c++) out[(size_t)c * stride + offset + got + f] = mixed;
            }
        }
        r->at += taken;
        got += taken;
        r->left -= taken;
    }
    return got;
}

/* ---- Readers ---------------------------------------------------------------- */

AU_FN bool au_reader_init(au_reader *reader, au_data *data) {
    *reader = (au_reader){ 0 };
    if (data->kind == AU_VORBIS) {
        if (!(reader->vorbis = fx_audio_vorbis_clone(data->vorbis.setup))) return false;
    } else if (data->kind == AU_MP3) {
        if (!(reader->mp3 = malloc(sizeof *reader->mp3))) return false;
        mp3_rewind(reader->mp3, data, 0);
    }
    return true;
}

AU_FN void au_reader_deinit(au_reader *reader) {
    if (reader->vorbis) fx_audio_vorbis_close_clone(reader->vorbis);
    free(reader->mp3);
}

/* One sample of the waveform, `phase` the fraction of a cycle done. */
static float wave_at(fx_audio_oscillator_type type, float phase) {
    switch (type) {
    case FX_AUDIO_SINE: return au_sinf(phase * 6.28318530717958647692f);
    case FX_AUDIO_SQUARE: return phase < 0.5f ? 1.0f : -1.0f;
    case FX_AUDIO_SAWTOOTH: return phase * 2 - 1;
    default: return 1 - 4 * __builtin_fabsf(phase - 0.5f);
    }
}

AU_FN uint32_t au_reader_read(au_reader *reader, const au_data *data, float *out, uint32_t stride, uint32_t offset,
                              uint32_t count) {
    switch (data->kind) {
    case AU_PCM: {
        uint64_t total = au_data_frames(data), cursor = reader->cursor;
        if (cursor >= total) return 0;
        uint32_t taken = (uint32_t)(count < total - cursor ? count : total - cursor);
        for (uint32_t c = 0; c < data->channels; c++)
            memcpy(out + (size_t)c * stride + offset, data->pcm.samples + c * total + cursor, taken * sizeof(float));
        reader->cursor += taken;
        return taken;
    }
    case AU_OSCILLATOR: {
        float rate = (float)data->sample_rate, frequency = data->oscillator.frequency;
        float amplitude = data->oscillator.amplitude;
        uint64_t frames = data->oscillator.frames;
        uint32_t written = 0;
        while (written < count && (frames == 0 || reader->cursor < frames)) {
            float cycles = (float)reader->cursor * frequency / rate;
            out[offset + written] = wave_at(data->oscillator.type, cycles - __builtin_floorf(cycles)) * amplitude;
            reader->cursor++;
            written++;
        }
        return written;
    }
    case AU_VORBIS: {
        uint32_t got = 0;
        /* stb_vorbis hands out what one packet decodes to at a time. */
        while (got < count) {
            for (uint32_t c = 0; c < data->channels; c++) reader->outputs[c] = out + (size_t)c * stride + offset + got;
            int now = stb_vorbis_get_samples_float(reader->vorbis, (int)data->channels, reader->outputs, (int)(count - got));
            if (now <= 0) break;
            got += (uint32_t)now;
        }
        return got;
    }
    default: return mp3_read(reader->mp3, data, out, stride, offset, count);
    }
}

AU_FN void au_reader_rewind(au_reader *reader, au_data *data, uint64_t frame) {
    switch (data->kind) {
    case AU_VORBIS:
        if (frame == 0) stb_vorbis_seek_start(reader->vorbis);
        else stb_vorbis_seek(reader->vorbis, (unsigned)(frame < UINT32_MAX ? frame : UINT32_MAX));
        break;
    case AU_MP3: mp3_rewind(reader->mp3, data, frame); break;
    default: reader->cursor = frame;
    }
}
