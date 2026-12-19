/* SPDX-License-Identifier: MIT OR Apache-2.0 */
/* ALSA's default device, opened as the program runs rather than linked: a
 * build for Linux runs - silent - on a machine without it, and builds on one
 * without its headers. What is declared here is the part of alsa/asoundlib.h
 * used, with the numbers the headers give. */

#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <time.h>

typedef struct snd_pcm snd_pcm;
typedef struct snd_hw snd_hw;
typedef struct snd_sw snd_sw;
typedef unsigned long snd_uframes;
typedef long snd_sframes;

enum { ALSA_PLAYBACK = 0, ALSA_NONBLOCK = 1, ALSA_RW_INTERLEAVED = 3, ALSA_S16_LE = 2, ALSA_FLOAT_LE = 14 };

#define ALSA_FUNCTIONS(X)                                                                                              \
    X(int, pcm_open, (snd_pcm **, const char *, int, int))                                                             \
    X(int, pcm_close, (snd_pcm *))                                                                                     \
    X(int, pcm_prepare, (snd_pcm *))                                                                                   \
    X(int, pcm_recover, (snd_pcm *, int, int))                                                                         \
    X(int, pcm_wait, (snd_pcm *, int))                                                                                 \
    X(snd_sframes, pcm_avail_update, (snd_pcm *))                                                                      \
    X(snd_sframes, pcm_writei, (snd_pcm *, const void *, snd_uframes))                                                 \
    X(int, pcm_hw_params_malloc, (snd_hw **))                                                                          \
    X(void, pcm_hw_params_free, (snd_hw *))                                                                            \
    X(int, pcm_hw_params_any, (snd_pcm *, snd_hw *))                                                                   \
    X(int, pcm_hw_params_set_access, (snd_pcm *, snd_hw *, int))                                                       \
    X(int, pcm_hw_params_test_format, (snd_pcm *, snd_hw *, int))                                                      \
    X(int, pcm_hw_params_set_format, (snd_pcm *, snd_hw *, int))                                                       \
    X(int, pcm_hw_params_set_rate, (snd_pcm *, snd_hw *, unsigned, int))                                               \
    X(int, pcm_hw_params_set_channels, (snd_pcm *, snd_hw *, unsigned))                                                \
    X(int, pcm_hw_params_set_buffer_time_near, (snd_pcm *, snd_hw *, unsigned *, int *))                               \
    X(int, pcm_hw_params_set_period_time_near, (snd_pcm *, snd_hw *, unsigned *, int *))                               \
    X(int, pcm_hw_params_get_period_size, (const snd_hw *, snd_uframes *, int *))                                      \
    X(int, pcm_hw_params_get_periods, (const snd_hw *, unsigned *, int *))                                             \
    X(int, pcm_hw_params_get_buffer_size, (const snd_hw *, snd_uframes *))                                             \
    X(int, pcm_hw_params, (snd_pcm *, snd_hw *))                                                                       \
    X(int, pcm_sw_params_malloc, (snd_sw **))                                                                          \
    X(void, pcm_sw_params_free, (snd_sw *))                                                                            \
    X(int, pcm_sw_params_current, (snd_pcm *, snd_sw *))                                                               \
    X(int, pcm_sw_params_set_avail_min, (snd_pcm *, snd_sw *, snd_uframes))                                            \
    X(int, pcm_sw_params_set_start_threshold, (snd_pcm *, snd_sw *, snd_uframes))                                      \
    X(int, pcm_sw_params, (snd_pcm *, snd_sw *))

#define ALSA_MEMBER(ret, name, args) ret(*name) args;
#define ALSA_NAME(ret, name, args) "snd_" #name,
typedef struct alsa_api { ALSA_FUNCTIONS(ALSA_MEMBER) } alsa_api;

static alsa_api alsa_loaded;
static pthread_once_t alsa_once = PTHREAD_ONCE_INIT;
static bool alsa_found;

/* The library, opened once and kept: an output closed and opened again finds
 * it where it was. */
static void alsa_load(void) {
    static const char *const names[] = { ALSA_FUNCTIONS(ALSA_NAME) };
    void *library = dlopen("libasound.so.2", RTLD_NOW | RTLD_LOCAL);
    if (!library) return;
    void *functions[sizeof names / sizeof *names];
    for (size_t i = 0; i < sizeof names / sizeof *names; i++)
        if (!(functions[i] = dlsym(library, names[i]))) {
            dlclose(library);
            return;
        }
    _Static_assert(sizeof functions == sizeof alsa_loaded, "one pointer per function");
    memcpy(&alsa_loaded, functions, sizeof functions);
    alsa_found = true;
}

typedef struct alsa {
    const alsa_api *api;
    void *mixer;
    snd_pcm *pcm;
    unsigned channels, sample_rate, periods;
    snd_uframes period_size, buffer_size;
    bool is_float;
    atomic_bool running;
    pthread_t thread;
    float *planar;
    uint8_t *interleaved;
} alsa;

static double alsa_now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec * 1e-9;
}

static int alsa_wait_ms(const alsa *self) {
    int ms = (int)(self->period_size * 2000 / self->sample_rate);
    return ms > 1 ? ms : 1;
}

/* All of `frames`, waiting for room as the device plays: what the mixer gave
 * is never dropped, or its voices would run ahead of what is heard. */
static bool alsa_write(alsa *self, uint32_t frames) {
    const size_t frame_bytes = (size_t)self->channels * (self->is_float ? sizeof(float) : sizeof(int16_t));
    for (uint32_t done = 0; done < frames && atomic_load(&self->running);) {
        snd_sframes result = self->api->pcm_writei(self->pcm, self->interleaved + done * frame_bytes, frames - done);
        if (result >= 0) done += (uint32_t)result;
        else if (result == -EAGAIN) self->api->pcm_wait(self->pcm, alsa_wait_ms(self));
        else if (self->api->pcm_recover(self->pcm, (int)result, 1) < 0) return false;
    }
    return true;
}

/* Mixed sound goes no further ahead of what has been heard than the device's
 * buffer. A device that keeps time makes this thread wait when it is full,
 * and that wait is the clock; one that never fills - the null device - would
 * let the mixer race through its clips, so the steady clock keeps it to time. */
static void *alsa_run(void *context) {
    alsa *self = context;
    const alsa_api *api = self->api;
    double since = alsa_now(), written = 0;
    while (atomic_load(&self->running)) {
        snd_sframes avail = api->pcm_avail_update(self->pcm);
        if (avail < 0) {
            if (api->pcm_recover(self->pcm, (int)avail, 1) < 0) break;
            continue;
        }
        if ((snd_uframes)avail < self->period_size) {
            /* Full: what is queued is all that is ahead of the ear. */
            since = alsa_now();
            written = (double)(self->buffer_size - ((snd_uframes)avail < self->buffer_size ? (snd_uframes)avail : self->buffer_size));
            api->pcm_wait(self->pcm, alsa_wait_ms(self));
            continue;
        }
        const double room = (alsa_now() - since) * self->sample_rate + (double)self->buffer_size - written;
        if (room < (double)self->period_size) {
            const double seconds = ((double)self->period_size - room) / self->sample_rate;
            nanosleep(&(struct timespec){ (time_t)seconds, (long)((seconds - (double)(time_t)seconds) * 1e9) }, NULL);
            continue;
        }
        double most = (double)avail < room ? (double)avail : room;
        const uint32_t frames = (uint32_t)(most < (double)self->buffer_size ? most : (double)self->buffer_size);
        au_mixer_pull(self->mixer, self->channels, self->sample_rate, self->planar, (size_t)frames * self->channels);
        au_interleave(self->planar, frames, self->channels, self->interleaved, self->is_float);
        if (!alsa_write(self, frames)) break;
        written += frames;
    }
    return NULL;
}

static void alsa_close(void *context) {
    alsa *self = context;
    if (atomic_exchange(&self->running, false)) pthread_join(self->thread, NULL);
    if (self->pcm) self->api->pcm_close(self->pcm);
    free(self->planar);
    free(self->interleaved);
    free(self);
}

/* Float if the device takes it, else 16-bit; four periods of 1024 frames
 * asked for, and what it gives taken. */
static bool alsa_configure(alsa *self) {
    const alsa_api *api = self->api;
    snd_hw *hw = NULL;
    snd_sw *sw = NULL;
    unsigned period_us = (unsigned)(self->period_size * 1000000u / self->sample_rate), buffer_us = period_us * self->periods;
    int dir;
    bool ok = api->pcm_hw_params_malloc(&hw) == 0 && api->pcm_hw_params_any(self->pcm, hw) >= 0 &&
              api->pcm_hw_params_set_access(self->pcm, hw, ALSA_RW_INTERLEAVED) == 0;
    if (ok) {
        self->is_float = api->pcm_hw_params_test_format(self->pcm, hw, ALSA_FLOAT_LE) == 0;
        if (self->is_float || api->pcm_hw_params_test_format(self->pcm, hw, ALSA_S16_LE) == 0)
            api->pcm_hw_params_set_format(self->pcm, hw, self->is_float ? ALSA_FLOAT_LE : ALSA_S16_LE);
        ok = api->pcm_hw_params_set_rate(self->pcm, hw, self->sample_rate, 0) == 0 &&
             api->pcm_hw_params_set_channels(self->pcm, hw, self->channels) == 0;
    }
    if (ok) {
        api->pcm_hw_params_set_buffer_time_near(self->pcm, hw, &buffer_us, &dir);
        api->pcm_hw_params_set_period_time_near(self->pcm, hw, &period_us, &dir);
        api->pcm_hw_params_get_period_size(hw, &self->period_size, &dir);
        api->pcm_hw_params_get_periods(hw, &self->periods, &dir);
        ok = api->pcm_hw_params(self->pcm, hw) == 0;
        if (ok && api->pcm_hw_params_get_buffer_size(hw, &self->buffer_size) != 0)
            self->buffer_size = self->periods * self->period_size;
    }
    /* Woken as soon as a period has room. */
    ok = ok && api->pcm_sw_params_malloc(&sw) == 0 && api->pcm_sw_params_current(self->pcm, sw) == 0;
    if (ok) {
        api->pcm_sw_params_set_avail_min(self->pcm, sw, self->period_size);
        api->pcm_sw_params_set_start_threshold(self->pcm, sw, 0);
        ok = api->pcm_sw_params(self->pcm, sw) == 0 && api->pcm_prepare(self->pcm) == 0;
    }
    if (hw) api->pcm_hw_params_free(hw);
    if (sw) api->pcm_sw_params_free(sw);
    return ok;
}

static void *alsa_start(void *mixer, uint32_t channels, uint32_t sample_rate) {
    pthread_once(&alsa_once, alsa_load);
    if (!alsa_found) return NULL;
    alsa *self = calloc(1, sizeof *self);
    if (!self) return NULL;
    *self = (alsa){ .api = &alsa_loaded, .mixer = mixer, .channels = channels ? channels : 2,
                    .sample_rate = sample_rate ? sample_rate : 44100, .periods = 4, .period_size = 1024, .buffer_size = 4096 };
    if (self->api->pcm_open(&self->pcm, "default", ALSA_PLAYBACK, ALSA_NONBLOCK) < 0) self->pcm = NULL;
    else if (alsa_configure(self) && (self->planar = malloc(self->buffer_size * self->channels * sizeof(float))) &&
             (self->interleaved = malloc(self->buffer_size * self->channels * sizeof(float)))) {
        atomic_store(&self->running, true);
        if (pthread_create(&self->thread, NULL, alsa_run, self) == 0) return self;
        atomic_store(&self->running, false);
    }
    alsa_close(self);
    return NULL;
}

AU_FN fx_audio_status au_alsa_open(const fx_audio_device_desc *desc, void **impl, const fx_audio_backend_vtable **vtable) {
    static const au_output_kind kind = { FX_AUDIO_ALSA, "ALSA default playback device", alsa_start, alsa_close };
    return au_output_open(&kind, desc, impl, vtable);
}
