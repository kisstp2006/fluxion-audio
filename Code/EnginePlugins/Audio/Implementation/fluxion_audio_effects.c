/* SPDX-License-Identifier: MIT OR Apache-2.0 */
/* What a bus does to what it mixed: a gain, a stereo pan, or a pitch shift
 * that keeps the length (fluxion_audio_vocoder.c). */

#include "fluxion_audio_internal.h"

AU_FN au_processor *au_processor_create(uint32_t kind, float value) {
    au_processor *processor = calloc(1, sizeof *processor);
    if (!processor) return NULL;
    processor->enabled = true;
    processor->kind = kind;
    processor->value = value;
    processor->pitch.pitch = kind == AU_PITCH ? value : 1;
    return processor;
}

AU_FN void au_processor_destroy(au_processor *processor) {
    if (processor->bus) au_bus_remove_processor(processor->bus, processor);
    au_pitch_deinit(&processor->pitch);
    free(processor);
}

AU_FN void au_processor_process(au_processor *processor, uint32_t frames, uint32_t channels, uint32_t sample_rate,
                                float *samples) {
    float value = processor->value;
    switch (processor->kind) {
    case AU_GAIN:
        for (size_t i = 0, n = (size_t)frames * channels; i < n; i++) samples[i] *= value;
        break;
    case AU_PAN: {
        if (channels != 2) return;
        float left = value <= 0 ? 1 : 1 - value, right = value >= 0 ? 1 : 1 + value;
        for (uint32_t i = 0; i < frames; i++) samples[i] *= left;
        for (uint32_t i = 0; i < frames; i++) samples[frames + i] *= right;
        break;
    }
    default: au_pitch_process(&processor->pitch, frames, channels, sample_rate, samples);
    }
}
