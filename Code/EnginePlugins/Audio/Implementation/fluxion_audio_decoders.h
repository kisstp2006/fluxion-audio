/* SPDX-License-Identifier: MIT OR Apache-2.0 */
/* What the clips see of the two decoders: their declarations only. Each is
 * compiled in a file of its own (fluxion_audio_vorbis.c, fluxion_audio_mp3.c):
 * the two have static functions of the same name. */
#ifndef FLUXION_AUDIO_DECODERS_H
#define FLUXION_AUDIO_DECODERS_H

#define STB_VORBIS_HEADER_ONLY 1
#define STB_VORBIS_NO_STDIO 1
#include "stb_vorbis/stb_vorbis.c"
#define MINIMP3_FLOAT_OUTPUT 1
#include "minimp3/minimp3.h"

/* A second stream of a clip's bytes sharing the setup of one opened with
 * stb_vorbis_open_memory and never read from, for as long as that one is
 * open: what a fresh open gives, bit for bit, without reading the setup again. */
stb_vorbis *fx_audio_vorbis_clone(const stb_vorbis *source);
void fx_audio_vorbis_close_clone(stb_vorbis *clone);

#endif
