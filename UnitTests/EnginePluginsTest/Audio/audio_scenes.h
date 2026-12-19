/* SPDX-License-Identifier: MIT OR Apache-2.0 */
#ifndef AUDIO_SCENES_H
#define AUDIO_SCENES_H

#include <stdbool.h>
#include <stddef.h>
#include "fluxion_audio.h"

typedef struct audio_file { void *bytes; size_t size; } audio_file;

/* Plays the scenes the Zig library traced; whether they match `want`, and
 * where not, said on stderr. */
bool audio_scenes_match(const audio_file *want, const audio_file *ogg, const audio_file *mp3);

#endif
