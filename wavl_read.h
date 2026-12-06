/*
Opt-in reader for WAV files whose audio lives in a top-level LIST/wavl chunk
instead of a top-level "data" chunk.

This is deliberately separate from the regular drwav_init*() entry points. Files
with a normal top-level "data" chunk must keep using drwav_init(),
drwav_init_memory(), etc.

Only little-endian RIFF, PCM16, mono or stereo is supported. The sample data
stays in memory owned by the caller: this reader never copies the audio payload
and never allocates a buffer proportional to the length of a "slnt" gap.

Supported functions on an object initialized this way:
  drwav_read_pcm_frames()
  drwav_read_pcm_frames_s16()
  drwav_read_pcm_frames_f32()
  drwav_seek_to_pcm_frame()
  drwav_get_cursor_in_pcm_frames()
  drwav_get_length_in_pcm_frames()
  drwav_uninit()
*/
#ifndef WAVL_READ_H
#define WAVL_READ_H

#include "dr_wav.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
Initializes a pre-allocated drwav object from a WAVL image held in memory.

pWav     [out] The drwav object to initialize.
pData    [in]  The WAVL image. Its lifetime is managed by the caller and must
               remain valid until drwav_uninit() is called.
dataSize [in]  The size of the image in bytes.

Returns true on success; false if the image is not a supported WAVL file.

The total length reported by drwav_get_length_in_pcm_frames() includes "slnt"
frames. A "slnt" gap reproduces the last PCM frame of the preceding "data"
chunk (both channels are zero when the file starts with "slnt"). Consecutive
"slnt" chunks all reproduce that same frame.

Close the loader with drwav_uninit().
*/
DRWAV_API drwav_bool32 drwav_init_wavl_memory(drwav* pWav, const void* pData, size_t dataSize);

#ifdef __cplusplus
}
#endif

#endif /* WAVL_READ_H */
