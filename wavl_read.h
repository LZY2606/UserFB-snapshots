#ifndef WAVL_READ_H
#define WAVL_READ_H

#include "dr_wav.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
Opt-in loader for little-endian RIFF WAV files that carry their audio in the
"data"/"slnt" sub-chunks of a top-level LIST/wavl chunk instead of a regular
top-level "data" chunk.

Only 16-bit PCM with 1 or 2 channels is supported. "slnt" sub-chunks hold a
single little-endian uint32 frame count and expand to that many repetitions
of the last frame of the preceding "data" sub-chunk (or silence when no
"data" sub-chunk has been seen yet). The expanded frames count towards
totalPCMFrameCount, but no buffer of that size is ever allocated.

The memory pointed to by `data` is not copied; the caller keeps ownership and
must keep it valid until drwav_uninit() is called.

On success the object works with drwav_read_pcm_frames(),
drwav_read_pcm_frames_s16(), drwav_read_pcm_frames_f32(),
drwav_seek_to_pcm_frame(), drwav_get_cursor_in_pcm_frames(),
drwav_get_length_in_pcm_frames() and drwav_uninit(), exactly like an object
opened with one of the regular drwav_init_*() functions.

Returns DRWAV_TRUE on success. Returns DRWAV_FALSE (leaving the object
unusable) when the file is not a supported wavl image: a top-level "data"
chunk (use drwav_init_memory() for plain WAV files), a second LIST/wavl
chunk, a truncated final sub-chunk, a "data" sub-chunk that does not contain
a whole number of frames, or a malformed "slnt" sub-chunk.
*/
DRWAV_API drwav_bool32 drwav_init_wavl_memory(drwav* pWav, const void* data, size_t dataSize);

#ifdef __cplusplus
}
#endif

#endif /* WAVL_READ_H */
