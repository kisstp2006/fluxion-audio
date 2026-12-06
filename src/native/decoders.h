/* SPDX-License-Identifier: CC0-1.0 */

/* What src/mixer/decoders.zig sees of the two decoders: their declarations only,
 * neither is given a file. */
#define STB_VORBIS_HEADER_ONLY 1
#define STB_VORBIS_NO_STDIO 1
#include "third_party/stb_vorbis.c"
#define MINIMP3_FLOAT_OUTPUT 1
#include "third_party/minimp3.h"

/* vorbis.c's own: a second stream of a clip's bytes that shares the setup of
 * one opened with stb_vorbis_open_memory and never read from, for as long as
 * that one is open. */
stb_vorbis *fluxion_vorbis_clone(const stb_vorbis *source);
void fluxion_vorbis_close_clone(stb_vorbis *clone);
