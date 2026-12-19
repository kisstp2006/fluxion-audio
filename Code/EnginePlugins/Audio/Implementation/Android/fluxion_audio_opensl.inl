/* SPDX-License-Identifier: MIT OR Apache-2.0 */
/* An OpenSL ES output mix and a player on a queue of two buffers, each 20 ms
 * of 16-bit sound mixed when the last one was taken. */

#include <SLES/OpenSLES.h>
#include <SLES/OpenSLES_Android.h>

typedef struct opensl {
    void *mixer;
    uint32_t channels, sample_rate, frames;
    SLObjectItf engine_object, mix_object, player_object;
    SLPlayItf player;
    SLAndroidSimpleBufferQueueItf queue;
    float *planar;
    int16_t *interleaved;
} opensl;

static SLuint32 opensl_speakers(uint32_t channels) {
    switch (channels) {
    case 1: return SL_SPEAKER_FRONT_CENTER;
    case 2: return SL_SPEAKER_FRONT_LEFT | SL_SPEAKER_FRONT_RIGHT;
    case 4: return SL_SPEAKER_FRONT_LEFT | SL_SPEAKER_FRONT_RIGHT | SL_SPEAKER_BACK_LEFT | SL_SPEAKER_BACK_RIGHT;
    case 6:
        return SL_SPEAKER_FRONT_LEFT | SL_SPEAKER_FRONT_RIGHT | SL_SPEAKER_FRONT_CENTER | SL_SPEAKER_LOW_FREQUENCY |
               SL_SPEAKER_SIDE_LEFT | SL_SPEAKER_SIDE_RIGHT;
    default: return 0;
    }
}

static void opensl_enqueue(SLAndroidSimpleBufferQueueItf queue, void *context) {
    opensl *self = context;
    au_mixer_pull(self->mixer, self->channels, self->sample_rate, self->planar, (size_t)self->frames * self->channels);
    au_interleave(self->planar, self->frames, self->channels, self->interleaved, false);
    (*queue)->Enqueue(queue, self->interleaved, (SLuint32)((size_t)self->frames * self->channels * sizeof(int16_t)));
}

static void opensl_close(void *context) {
    opensl *self = context;
    if (self->player) (*self->player)->SetPlayState(self->player, SL_PLAYSTATE_STOPPED);
    if (self->player_object) (*self->player_object)->Destroy(self->player_object);
    if (self->mix_object) (*self->mix_object)->Destroy(self->mix_object);
    if (self->engine_object) (*self->engine_object)->Destroy(self->engine_object);
    free(self->planar);
    free(self->interleaved);
    free(self);
}

static void *opensl_start(void *mixer, uint32_t channels, uint32_t sample_rate) {
    opensl *self = calloc(1, sizeof *self);
    if (!self) return NULL;
    self->mixer = mixer;
    self->channels = channels ? channels : 2;
    self->sample_rate = sample_rate ? sample_rate : 44100;
    self->frames = self->sample_rate / 50;
    const size_t count = (size_t)self->frames * self->channels;
    const SLInterfaceID engine_ids[] = { SL_IID_ENGINE, SL_IID_ENGINECAPABILITIES }, player_ids[] = { SL_IID_BUFFERQUEUE, SL_IID_PLAY };
    const SLboolean engine_needs[] = { SL_BOOLEAN_TRUE, SL_BOOLEAN_FALSE }, player_needs[] = { SL_BOOLEAN_TRUE, SL_BOOLEAN_TRUE };
    SLEngineItf engine = NULL;
    SLDataLocator_AndroidSimpleBufferQueue location = { SL_DATALOCATOR_ANDROIDSIMPLEBUFFERQUEUE, 2 };
    SLDataFormat_PCM format = { SL_DATAFORMAT_PCM, self->channels, self->sample_rate * 1000, 16, 16,
                                opensl_speakers(self->channels), SL_BYTEORDER_LITTLEENDIAN };
    SLDataSource source = { &location, &format };
    SLDataLocator_OutputMix sink_location = { SL_DATALOCATOR_OUTPUTMIX, NULL };
    SLDataSink sink = { &sink_location, NULL };
    bool ok = format.channelMask && (self->planar = malloc(count * sizeof(float))) &&
              (self->interleaved = malloc(count * sizeof(int16_t))) &&
              slCreateEngine(&self->engine_object, 0, NULL, 2, engine_ids, engine_needs) == SL_RESULT_SUCCESS &&
              (*self->engine_object)->Realize(self->engine_object, SL_BOOLEAN_FALSE) == SL_RESULT_SUCCESS &&
              (*self->engine_object)->GetInterface(self->engine_object, SL_IID_ENGINE, &engine) == SL_RESULT_SUCCESS &&
              (*engine)->CreateOutputMix(engine, &self->mix_object, 0, NULL, NULL) == SL_RESULT_SUCCESS &&
              (*self->mix_object)->Realize(self->mix_object, SL_BOOLEAN_FALSE) == SL_RESULT_SUCCESS;
    sink_location.outputMix = self->mix_object;
    ok = ok &&
         (*engine)->CreateAudioPlayer(engine, &self->player_object, &source, &sink, 2, player_ids, player_needs) == SL_RESULT_SUCCESS &&
         (*self->player_object)->Realize(self->player_object, SL_BOOLEAN_FALSE) == SL_RESULT_SUCCESS &&
         (*self->player_object)->GetInterface(self->player_object, SL_IID_PLAY, &self->player) == SL_RESULT_SUCCESS &&
         (*self->player_object)->GetInterface(self->player_object, SL_IID_BUFFERQUEUE, &self->queue) == SL_RESULT_SUCCESS &&
         (*self->queue)->RegisterCallback(self->queue, opensl_enqueue, self) == SL_RESULT_SUCCESS;
    if (ok) {
        opensl_enqueue(self->queue, self);
        ok = (*self->player)->SetPlayState(self->player, SL_PLAYSTATE_PLAYING) == SL_RESULT_SUCCESS;
    }
    if (ok) return self;
    opensl_close(self);
    return NULL;
}

AU_FN fx_audio_status au_opensl_open(const fx_audio_device_desc *desc, void **impl, const fx_audio_backend_vtable **vtable) {
    static const au_output_kind kind = { FX_AUDIO_OPENSL, "OpenSL ES output mix", opensl_start, opensl_close };
    return au_output_open(&kind, desc, impl, vtable);
}
