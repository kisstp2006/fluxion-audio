/* SPDX-License-Identifier: CC0-1.0 */

/* stb_vorbis, which the mixer reads Ogg Vorbis clips with. It is only ever
   given bytes already in memory, so it has no stdio. minimp3 is in a file of
   its own (`mp3.c`): the two have static functions of the same name. */

#if defined(__GNUC__)
#  pragma GCC diagnostic ignored "-Wunused-function"
#  pragma GCC diagnostic ignored "-Wunused-value"
#endif

#define STB_VORBIS_NO_STDIO
#include "third_party/stb_vorbis.c"

/* A stream opened once per clip is set up once: stb_vorbis_open_memory reads
   the setup header - codebooks, floors, residues, the IMDCT's tables - and
   decodes the first packet, which for a short sound is most of the cost of
   playing it. Nothing of the setup changes as a stream decodes, so a second
   stream of the same bytes can share it and needs only what does change: the
   decoder's state and its few buffers, copied from a stream that was opened
   and never read. A clone of one decodes to exactly the samples a stream
   opened anew would - it is, bit for bit, one opened anew. */

void fluxion_vorbis_close_clone(stb_vorbis *f);

stb_vorbis *fluxion_vorbis_clone(const stb_vorbis *source)
{
   int i, floor_values = 0;
   stb_vorbis *f;
   /* Only the kind opened here: from memory, allocating with malloc. */
   if (source == NULL || source->alloc.alloc_buffer != NULL || source->push_mode) return NULL;
   /* What start_decoder sizes finalY by. */
   for (i = 0; i < source->floor_count; ++i)
      if (source->floor_types[i] == 1 && source->floor_config[i].floor1.values > floor_values)
         floor_values = source->floor_config[i].floor1.values;

   f = (stb_vorbis *) malloc(sizeof(*f));
   if (f == NULL) return NULL;
   memcpy(f, source, sizeof(*f));
   for (i = 0; i < STB_VORBIS_MAX_CHANNELS; ++i) {
      f->channel_buffers[i] = NULL;
      f->previous_window[i] = NULL;
      f->finalY[i] = NULL;
      f->outputs[i] = NULL;
   }
   for (i = 0; i < source->channels; ++i) {
      /* Sized as setup_malloc sizes them. */
      size_t buffer = (sizeof(float) * source->blocksize_1 + 3) & ~(size_t) 3;
      size_t window = (sizeof(float) * (source->blocksize_1 / 2) + 3) & ~(size_t) 3;
      size_t y = (sizeof(int16) * floor_values + 3) & ~(size_t) 3;
      f->channel_buffers[i] = (float *) malloc(buffer);
      f->previous_window[i] = (float *) malloc(window);
      f->finalY[i] = (int16 *) malloc(y ? y : 4);
      if (f->channel_buffers[i] == NULL || f->previous_window[i] == NULL || f->finalY[i] == NULL) {
         fluxion_vorbis_close_clone(f);
         return NULL;
      }
      memcpy(f->channel_buffers[i], source->channel_buffers[i], buffer);
      memcpy(f->previous_window[i], source->previous_window[i], window);
      if (y) memcpy(f->finalY[i], source->finalY[i], y);
      if (source->outputs[i])
         f->outputs[i] = f->channel_buffers[i] + (source->outputs[i] - source->channel_buffers[i]);
   }
   return f;
}

/* A clone let go of: its own buffers, and none of the setup it shares. */
void fluxion_vorbis_close_clone(stb_vorbis *f)
{
   int i;
   if (f == NULL) return;
   for (i = 0; i < STB_VORBIS_MAX_CHANNELS; ++i) {
      free(f->channel_buffers[i]);
      free(f->previous_window[i]);
      free(f->finalY[i]);
   }
   free(f);
}
