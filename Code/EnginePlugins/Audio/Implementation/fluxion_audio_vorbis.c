/* SPDX-License-Identifier: MIT OR Apache-2.0 */

/* stb_vorbis, which the mixer reads Ogg Vorbis clips with. It is only ever
   given bytes already in memory, so it has no stdio. minimp3 is in a file of
   its own (`fluxion_audio_mp3.c`): the two have static functions of the same name. */

#if defined(__GNUC__)
#  pragma GCC diagnostic ignored "-Wunused-function"
#  pragma GCC diagnostic ignored "-Wunused-value"
#endif

#define STB_VORBIS_NO_STDIO
#include "stb_vorbis/stb_vorbis.c"

/* A stream opened once per clip is set up once: stb_vorbis_open_memory reads
   the setup header - codebooks, floors, residues, the IMDCT's tables - and
   decodes the first packet, which for a short sound is most of the cost of
   playing it. Nothing of the setup changes as a stream decodes, so a second
   stream of the same bytes can share it and needs only what does change: the
   decoder's state and its few buffers, copied from a stream that was opened
   and never read. A clone of one decodes to exactly the samples a stream
   opened anew would - it is, bit for bit, one opened anew. */

/* The clone and its buffers in one block, each 16-byte aligned: one malloc
   and one free a voice, not three for every channel. */
#define FX_VORBIS_ALIGN(n) (((size_t) (n) + 15) & ~(size_t) 15)

stb_vorbis *fx_audio_vorbis_clone(const stb_vorbis *source)
{
   int i, floor_values = 0;
   size_t buffer, window, y;
   char *block;
   stb_vorbis *f;
   /* Only the kind opened here: from memory, allocating with malloc. */
   if (source == NULL || source->alloc.alloc_buffer != NULL || source->push_mode) return NULL;
   /* What start_decoder sizes finalY by. */
   for (i = 0; i < source->floor_count; ++i)
      if (source->floor_types[i] == 1 && source->floor_config[i].floor1.values > floor_values)
         floor_values = source->floor_config[i].floor1.values;
   /* Sized as setup_malloc sizes them. */
   buffer = FX_VORBIS_ALIGN(sizeof(float) * source->blocksize_1);
   window = FX_VORBIS_ALIGN(sizeof(float) * (source->blocksize_1 / 2));
   y = FX_VORBIS_ALIGN(sizeof(int16) * floor_values);

   block = (char *) malloc(FX_VORBIS_ALIGN(sizeof(*f)) + (size_t) source->channels * (buffer + window + y));
   if (block == NULL) return NULL;
   f = (stb_vorbis *) block;
   memcpy(f, source, sizeof(*f));
   block += FX_VORBIS_ALIGN(sizeof(*f));
   for (i = 0; i < STB_VORBIS_MAX_CHANNELS; ++i) {
      f->channel_buffers[i] = NULL;
      f->previous_window[i] = NULL;
      f->finalY[i] = NULL;
      f->outputs[i] = NULL;
   }
   for (i = 0; i < source->channels; ++i, block += buffer + window + y) {
      f->channel_buffers[i] = (float *) block;
      f->previous_window[i] = (float *) (block + buffer);
      f->finalY[i] = y ? (int16 *) (block + buffer + window) : NULL;
      memcpy(f->channel_buffers[i], source->channel_buffers[i], sizeof(float) * source->blocksize_1);
      memcpy(f->previous_window[i], source->previous_window[i], sizeof(float) * (source->blocksize_1 / 2));
      if (y) memcpy(f->finalY[i], source->finalY[i], sizeof(int16) * floor_values);
      if (source->outputs[i])
         f->outputs[i] = f->channel_buffers[i] + (source->outputs[i] - source->channel_buffers[i]);
   }
   return f;
}

/* A clone let go of: its buffers are in its own block; the setup is shared. */
void fx_audio_vorbis_close_clone(stb_vorbis *f) { free(f); }
