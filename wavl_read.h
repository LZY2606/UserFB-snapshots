#ifndef wavl_read_h
#define wavl_read_h

#include "dr_wav.h"

/*
Opt-in loader for little-endian RIFF WAV files that carry their audio inside a
single "LIST/wavl" chunk instead of a top-level "data" chunk.

The wavl chunk holds an ordered stream of subchunks:
  - "data": raw little-endian PCM16 sample bytes, always a whole number of frames.
  - "slnt": a single little-endian uint32 frame count; the decoder repeats the
    most recently decoded frame for that many frames. When playback starts (or a
    seek lands) before any "data" subchunk, silence (zero) is held instead.

Only PCM16, mono or stereo, is supported. The source buffer is referenced, not
copied, so it must stay alive for the lifetime of the drwav object. On success
the returned object works with the existing drwav_read_pcm_frames,
drwav_read_pcm_frames_s16, drwav_read_pcm_frames_f32, drwav_seek_to_pcm_frame,
drwav_get_cursor_in_pcm_frames, drwav_get_length_in_pcm_frames and drwav_uninit
entry points. Files that do not match this layout are rejected (DRWAV_FALSE) so
that callers can fall back to drwav_init_memory().
*/
DRWAV_API drwav_bool32 drwav_init_wavl_memory(drwav* pWav, const void* data, size_t dataSize);

#endif /* wavl_read_h */
