/* SPDX-License-Identifier: MIT OR Apache-2.0 */
/* RIFF WAVE files: read in whole into planar floats, and written as a tool
 * writes them. One loop per sample size, so the hot one has no switch in it. */

#include "fluxion_audio_internal.h"

enum { FORMAT_PCM = 1, FORMAT_FLOAT = 3, FORMAT_EXTENSIBLE = 0xFFFE };

static uint32_t u16_at(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }
static uint32_t u32_at(const uint8_t *p) { return u16_at(p) | u16_at(p + 2) << 16; }
static float f32_at(const uint8_t *p) {
    float v;
    uint32_t bits = u32_at(p);
    memcpy(&v, &bits, 4);
    return v;
}
static float f64_at(const uint8_t *p) {
    double v;
    uint64_t bits = u32_at(p) | (uint64_t)u32_at(p + 4) << 32;
    memcpy(&v, &bits, 8);
    return (float)v;
}

/* Each channel's samples of `cell` bytes into its own run of `frames`. */
#define DEINTERLEAVE(width, expr)                                                                  \
    for (uint32_t c = 0; c < channels; c++) {                                                      \
        const uint8_t *p = sound + (size_t)c * (width);                                            \
        float *to = samples + (size_t)c * frames;                                                  \
        for (size_t f = 0; f < frames; f++, p += stride) to[f] = (expr);                           \
    }

FX_AUDIO_API fx_audio_status fx_audio_wav_read(const void *file, size_t size, fx_audio_wave *out) {
    const uint8_t *bytes = file;
    if (size < 12 || memcmp(bytes, "RIFF", 4) || memcmp(bytes + 8, "WAVE", 4)) return FX_AUDIO_DECODE_FAILED;
    uint32_t channels = 0, sample_rate = 0, bits = 0, tag = FORMAT_PCM;
    const uint8_t *sound = NULL;
    size_t sound_size = 0;
    for (size_t at = 12; size - at >= 8;) {
        const uint8_t *id = bytes + at;
        size_t chunk = u32_at(id + 4), start = at + 8, body = chunk < size - start ? chunk : size - start;
        if (!memcmp(id, "fmt ", 4)) {
            if (body < 16) return FX_AUDIO_DECODE_FAILED;
            tag = u16_at(id + 8);
            channels = u16_at(id + 10);
            sample_rate = u32_at(id + 12);
            bits = u16_at(id + 22);
            if (tag == FORMAT_EXTENSIBLE) {
                if (body < 26) return FX_AUDIO_DECODE_FAILED;
                tag = u16_at(id + 32);
            }
            if (tag != FORMAT_PCM && tag != FORMAT_FLOAT) return FX_AUDIO_UNSUPPORTED;
        } else if (!memcmp(id, "data", 4)) {
            sound = bytes + start;
            sound_size = body;
        }
        if (chunk + (chunk & 1) >= size - start) break;
        at = start + chunk + (chunk & 1);
    }
    if (!sound || !channels || !sample_rate) return FX_AUDIO_DECODE_FAILED;
    if (tag == FORMAT_PCM ? bits != 8 && bits != 16 && bits != 24 && bits != 32 : bits != 32 && bits != 64)
        return FX_AUDIO_UNSUPPORTED;

    const size_t width = bits / 8, stride = width * channels, frames = sound_size / stride;
    float *samples = malloc(frames * channels ? frames * channels * sizeof(float) : 1);
    if (!samples) return FX_AUDIO_OUT_OF_MEMORY;
    if (tag == FORMAT_FLOAT && bits == 32) {
        DEINTERLEAVE(4, f32_at(p))
    } else if (tag == FORMAT_FLOAT) {
        DEINTERLEAVE(8, f64_at(p))
    } else if (bits == 8) {
        DEINTERLEAVE(1, ((float)p[0] - 128.0f) / 128.0f)
    } else if (bits == 16) {
        DEINTERLEAVE(2, (float)(int16_t)u16_at(p) / 32768.0f)
    } else if (bits == 24) {
        DEINTERLEAVE(3, (float)((int32_t)(u16_at(p) << 8 | (uint32_t)p[2] << 24) >> 8) / 8388608.0f)
    } else {
        DEINTERLEAVE(4, (float)((double)(int32_t)u32_at(p) / 2147483648.0))
    }
    *out = (fx_audio_wave){ samples, frames, channels, sample_rate };
    return FX_AUDIO_OK;
}

FX_AUDIO_API void fx_audio_wave_free(fx_audio_wave *wave) {
    free(wave->samples);
    *wave = (fx_audio_wave){ 0 };
}

FX_AUDIO_API fx_audio_status fx_audio_wav_write(const void *samples, size_t count, fx_audio_wav_encoding encoding,
                                                uint16_t channels, uint32_t sample_rate, void **file, size_t *size) {
    static const uint8_t widths[] = { 1, 2, 3, 4, 4, 8 };
    if ((unsigned)encoding > FX_AUDIO_WAV_F64) return FX_AUDIO_UNSUPPORTED;
    const uint32_t width = widths[encoding], data_size = (uint32_t)(count * width);
    const bool is_float = encoding >= FX_AUDIO_WAV_F32;
    uint8_t *out = malloc(44 + (size_t)data_size);
    if (!out) return FX_AUDIO_OUT_OF_MEMORY;
    const uint32_t header[] = { 36 + data_size, 16, (is_float ? FORMAT_FLOAT : FORMAT_PCM) | (uint32_t)channels << 16,
                                sample_rate, sample_rate * channels * width, channels * width | width * 8 << 16, data_size };
    static const uint8_t offsets[] = { 4, 16, 20, 24, 28, 32, 40 };
    memcpy(out, "RIFF", 4);
    memcpy(out + 8, "WAVEfmt ", 8);
    memcpy(out + 36, "data", 4);
    for (size_t i = 0; i < sizeof offsets; i++)
        for (int b = 0; b < 4; b++) out[offsets[i] + b] = (uint8_t)(header[i] >> 8 * b);
    uint8_t *at = out + 44;
    /* Little-endian, `width` bytes of each: the low ones of an int, the bits of a float. */
    for (size_t i = 0; i < count; i++) {
        uint64_t bits = 0;
        switch (encoding) {
        case FX_AUDIO_WAV_U8: bits = ((const uint8_t *)samples)[i]; break;
        case FX_AUDIO_WAV_S16: bits = (uint16_t)((const int16_t *)samples)[i]; break;
        case FX_AUDIO_WAV_S24:
        case FX_AUDIO_WAV_S32: bits = (uint32_t)((const int32_t *)samples)[i]; break;
        case FX_AUDIO_WAV_F32: {
            uint32_t word;
            memcpy(&word, (const float *)samples + i, 4);
            bits = word;
            break;
        }
        case FX_AUDIO_WAV_F64: memcpy(&bits, (const double *)samples + i, 8); break;
        default: break;
        }
        for (uint32_t b = 0; b < width; b++) *at++ = (uint8_t)(bits >> 8 * b);
    }
    *file = out;
    *size = 44 + (size_t)data_size;
    return FX_AUDIO_OK;
}

FX_AUDIO_API void fx_audio_free(void *memory) { free(memory); }
