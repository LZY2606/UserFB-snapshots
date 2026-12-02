#ifndef WAVL_READ_H
#define WAVL_READ_H

/*
Opt-in reader for little-endian RIFF WAVE files whose audio lives in a "wavl"
LIST instead of a top-level "data" chunk.

A "wavl" list is a chain of "data" and "slnt" sub-chunks. Each "slnt" sub-chunk
holds a single little-endian uint32 frame count and repeats the last PCM frame
of the preceding "data" sub-chunk for that many frames (the very first sample of
the following "data" sub-chunk is where the value changes). When the file
starts with "slnt", the repeated frame is silence (all channels zero).

This entry point only accepts 16-bit little-endian PCM with one or two
channels. It keeps referencing the caller-owned input memory for the raw
samples; no copy of the audio data is made. The resulting drwav object can be
used with the usual drwav_read_pcm_frames(), drwav_read_pcm_frames_s16(),
drwav_read_pcm_frames_f32(), drwav_seek_to_pcm_frame(),
drwav_get_cursor_in_pcm_frames(), drwav_get_length_in_pcm_frames() and
drwav_uninit() APIs. Silence frames are synthesized on the fly, so a very long
"slnt" sub-chunk does not require an equally long allocation.

Files that do not contain a "wavl" list are rejected by this function; keep
using drwav_init_memory() (or the other regular entry points) for normal WAVs.
*/

#include "dr_wav.h"

#ifdef __cplusplus
extern "C" {
#endif

DRWAV_API drwav_bool32 drwav_init_wavl_memory(drwav* pWav, const void* data, size_t dataSize);

#ifdef __cplusplus
}
#endif

#endif  /* WAVL_READ_H */
