/* SPDX-License-Identifier: MIT OR Apache-2.0 */
/* A second of 440 Hz through WASAPI: zig build example-tone. It needs a sound
 * device and makes sound, so it is run by hand and is no test. */
#include <math.h>
#include <stdio.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "fluxion_audio.h"

int main(void) {
    fx_audio_device_desc desc;
    fx_audio_device_desc_init(&desc);
    desc.backend = FX_AUDIO_WASAPI;
    fx_audio_device *device;
    if (fx_audio_device_create(&desc, &device) != FX_AUDIO_OK) return fprintf(stderr, "no WASAPI device\n"), 1;
    static int16_t samples[44100];
    for (int i = 0; i < 44100; i++) samples[i] = (int16_t)(sinf(2 * 3.14159265f * 440 * (float)i / 44100) * 0.2f * 32767);
    fx_audio_clip_desc clip_desc;
    fx_audio_clip_desc_init(&clip_desc, FX_AUDIO_PCM_S16);
    clip_desc.bytes = samples, clip_desc.size = sizeof samples, clip_desc.channels = 1;
    fx_audio_clip clip;
    fx_audio_voice voice;
    if (fx_audio_clip_load(device, &clip_desc, &clip) != FX_AUDIO_OK || fx_audio_play(device, clip, NULL, &voice) != FX_AUDIO_OK)
        return fprintf(stderr, "could not play\n"), 1;
    printf("playing a 440 Hz tone for one second...\n");
    Sleep(1000);
    fx_audio_device_destroy(device);
    printf("done\n");
    return 0;
}
