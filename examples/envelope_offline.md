# Source-Clocked Volume Envelopes on `ma_sound`

This note describes the `ma_volume_envelope_point` type and the
`ma_sound_set_volume_envelope()` API added to the engine section of `miniaudio.h`, and how to use
them for offline audio-editing previews. A runnable example lives in
[`examples/envelope_offline.c`](../examples/envelope_offline.c).

## Why a source clock?

A sound's volume envelope in an audio editor is tied to the material, not to wall-clock playback
time. If you change the playback speed ("pitch"), the fade that belongs to source frame 5000 must
stay at source frame 5000. If the sound loops back to a loop point, the curve must continue from
that loop point rather than restart at the first keyframe or at frame 0. And if you drag the
playhead, pre-read audio from the old position must not leak out with the wrong gain.

Conventional fades in miniaudio (`ma_sound_set_fade_*()`) are expressed in engine output time and
run after resampling, so they cannot provide these guarantees. The volume envelope here is instead
applied to the source samples immediately after they are read from the data source and before they
enter the sound's processing cache, resampling and channel conversion. That makes the result
equivalent to pre-multiplying the material by the curve and then playing it with the same range,
loop points and pitch.

## API

```c
typedef struct
{
    ma_uint64 frameIndex;   /* Source frame, relative to the start of the range. */
    float     volume;       /* Linear gain. Must be finite and non-negative. */
} ma_volume_envelope_point;

ma_result ma_sound_set_volume_envelope(ma_sound* pSound, const ma_volume_envelope_point* pPoints, ma_uint32 count);
```

### Semantics

* `frameIndex` uses the same clock as `ma_data_source_get_cursor_in_pcm_frames()`: it is relative
  to the beginning of the sound's range. It is not engine global time and not the number of frames
  already delivered to the speakers.
* Before the first point and after the last point the nearest end point's volume is held. Between
  two points the volume is linearly interpolated by source frame.
* Every channel of a source frame uses the same gain. The envelope does not clip; the normal output
  processing still applies.
* The point list is copied into memory allocated through the engine's `allocationCallbacks`. The
  caller's array is never referenced after the call returns.
* `count == 0` clears the envelope; `pPoints` may be `NULL` in that case.
* A non-empty list must have a valid `pPoints`, strictly increasing `frameIndex` values, and
  finite, non-negative `volume` values. Otherwise `MA_INVALID_ARGS` is returned and the previously
  configured envelope is left unchanged.
* Setting or clearing the envelope is intended for initialization and between playback runs. Do not
  call it concurrently with playback on the same sound.

The envelope interacts with the data source's range and loop points, which should be configured
before playback and left alone afterwards:

* A natural loop back to the loop point continues the envelope from that source position.
* With an envelope enabled, `ma_sound_seek_to_pcm_frame()` discards unconsumed cached frames and
  resets the resampler, so the next output matches a freshly started sound positioned at the same
  source frame. Without an envelope, seeking keeps its original behaviour.
* The envelope requires a seekable data source with a finite, queryable length and cursor, in
  `f32` or `s16`, with one or two channels. Chained data sources and self-managed ranges/loops are
  out of scope.

The existing `ma_sound_set_volume()`, fades and other processing are unchanged and still apply at
their original points in the chain. The envelope multiplies the source samples on top of those.

## Example

```c
#define MINIAUDIO_IMPLEMENTATION
#include "miniaudio.h"

ma_engine_config config = ma_engine_config_init();
config.noDevice         = MA_TRUE;
config.channels         = 2;
config.sampleRate       = 48000;
config.periodSizeInFrames = 0;
ma_engine_init(&config, &engine);

ma_audio_buffer_ref source;
ma_audio_buffer_ref_init(ma_format_f32, 2, pMyData, frameCount, &source);
ma_data_source_set_range_in_pcm_frames(&source, rangeBeg, rangeEnd);
ma_data_source_set_loop_point_in_pcm_frames(&source, loopBeg, loopEnd);

ma_sound sound;
ma_sound_init_from_data_source(&engine, &source,
    MA_SOUND_FLAG_NO_SPATIALIZATION | MA_SOUND_FLAG_NO_PITCH, NULL, &sound);
ma_sound_set_looping(&sound, MA_TRUE);

ma_volume_envelope_point points[3];
points[0].frameIndex = 0;    points[0].volume = 0.0f;   /* Fade in at the start of the range. */
points[1].frameIndex = 5000; points[1].volume = 1.0f;
points[2].frameIndex = 9000; points[2].volume = 0.2f;   /* Dip before the loop point. */
ma_sound_set_volume_envelope(&sound, points, 3);

ma_sound_start(&sound);
ma_engine_read_pcm_frames(&engine, pOut, frameCount, &framesRead);
```

Build the example offline (no device, resource manager or decoders required):

```sh
cc -std=c99 -DMA_NO_DEVICE_IO -DMA_NO_RESOURCE_MANAGER -DMA_NO_DECODING -DMA_NO_ENCODING \
   -I. examples/envelope_offline.c -lm -pthread -o envelope_offline
./envelope_offline            # print rendered samples
./envelope_offline out.wav    # also write a 16-bit PCM WAV
```

## Memory and processing notes

* The only new allocation is the copied point list; it is freed when the envelope is replaced,
  cleared, or when the sound is uninitialized. No extra per-sample allocations happen in the read
  path.
* The envelope is applied at data-source read time, so frames that are pre-read into the cache
  before being consumed are scaled exactly once.
* Reads are limited to the loop boundary so that the source-frame clock of each block is exact,
  even when the loop body is shorter than the engine's processing cache.
