/* SPDX-License-Identifier: MIT OR Apache-2.0 */
/* The core as one translation unit: what one file calls in another - a bus
 * into its streams and processors, the vocoder into its trigonometry - is
 * inlined across files, as the Zig library was compiled whole. The files stay
 * the source; this is what the build compiles. The decoders are units of their
 * own, built as their authors build them. */
#if !defined(_WIN32)
/* clock_gettime and nanosleep, which -std=c11 leaves out. */
# define _POSIX_C_SOURCE 200809L
#endif
#define AU_UNITY
#include "fluxion_audio_trig.c"
#include "fluxion_audio_clips.c"
#include "fluxion_audio_stream.c"
#include "fluxion_audio_vocoder.c"
#include "fluxion_audio_effects.c"
#include "fluxion_audio_bus.c"
#include "fluxion_audio_graph.c"
#include "fluxion_audio_mixer.c"
#include "fluxion_audio_wav.c"
#include "fluxion_audio_device.c"

#if defined(_WIN32)
# include "Win/fluxion_audio_wasapi.inl"
#elif defined(__ANDROID__)
# include "Android/fluxion_audio_opensl.inl"
#elif defined(__linux__)
# include "Linux/fluxion_audio_alsa.inl"
#elif defined(__wasm__)
# include "Web/fluxion_audio_web.inl"
#endif
