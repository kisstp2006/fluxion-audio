/* SPDX-License-Identifier: MIT OR Apache-2.0 */
/* Web Audio, through fluxion-audio.js: the page asks for more between the
 * module's own calls, by fluxion_audio_pull, and sends it to a worklet. */

/* The most frames one pull mixes: MAX_FRAMES in fluxion-audio.js. */
#define WEB_MAX_FRAMES 4096u

#define WEB_IMPORT(name) __attribute__((import_module("fluxion_audio"), import_name(name)))
WEB_IMPORT("open") uint32_t fluxion_audio_web_open(void *web, uint32_t channels);
WEB_IMPORT("channels") uint32_t fluxion_audio_web_channels(uint32_t output);
WEB_IMPORT("sampleRate") uint32_t fluxion_audio_web_sample_rate(uint32_t output);
WEB_IMPORT("close") void fluxion_audio_web_close(uint32_t output);

typedef struct web {
    void *mixer;
    uint32_t output, channels, sample_rate;
    float *samples;
} web;

static void web_close(void *context) {
    web *self = context;
    if (self->output) fluxion_audio_web_close(self->output);
    free(self->samples);
    free(self);
}

static void *web_start(void *mixer, uint32_t channels, uint32_t sample_rate) {
    (void)sample_rate;
    web *self = calloc(1, sizeof *self);
    if (!self) return NULL;
    self->mixer = mixer;
    if ((self->output = fluxion_audio_web_open(self, channels ? channels : 2))) {
        self->channels = fluxion_audio_web_channels(self->output);
        self->sample_rate = fluxion_audio_web_sample_rate(self->output);
        if ((self->samples = malloc(WEB_MAX_FRAMES * self->channels * sizeof(float)))) return self;
    }
    web_close(self);
    return NULL;
}

/* `frames` mixed, at most WEB_MAX_FRAMES, planar: what the page plays. */
__attribute__((export_name("fluxion_audio_pull"))) float *fluxion_audio_pull(web *self, uint32_t frames) {
    frames = frames < WEB_MAX_FRAMES ? frames : WEB_MAX_FRAMES;
    au_mixer_pull(self->mixer, self->channels, self->sample_rate, self->samples, (size_t)frames * self->channels);
    return self->samples;
}

AU_FN fx_audio_status au_web_open(const fx_audio_device_desc *desc, void **impl, const fx_audio_backend_vtable **vtable) {
    static const au_output_kind kind = { FX_AUDIO_WEB, "Web Audio", web_start, web_close };
    return au_output_open(&kind, desc, impl, vtable);
}
