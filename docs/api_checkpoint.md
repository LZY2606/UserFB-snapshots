---
layout: default
---

# Persistent Checkpoint API

The three sinc converters (`SRC_SINC_BEST_QUALITY`,
`SRC_SINC_MEDIUM_QUALITY` and `SRC_SINC_FASTEST`) can serialise their entire
resampling state into a flat byte buffer. A long conversion can therefore be
paused, the buffer written to disk and the process exited; a later process
reads the buffer back and continues from exactly the same resampling point,
producing bit identical PCM to an uninterrupted run. The already consumed
input audio is not stored and does not have to be read again.

`SRC_ZERO_ORDER_HOLD` and `SRC_LINEAR` are not supported: their checkpoint
functions report this rather than guessing.

## Functions

```c
size_t     src_checkpoint_size (SRC_STATE *state) ;
int        src_checkpoint_write (SRC_STATE *state, void *buffer, size_t bytes) ;
SRC_STATE *src_checkpoint_read (const void *buffer, size_t bytes,
                                src_callback_t callback, void *cb_data,
                                int *error) ;
```

`src_checkpoint_size` returns the number of bytes a checkpoint of `state`
needs. It returns 0 for a `NULL` state, an unsupported converter or an
internally inconsistent state.

`src_checkpoint_write` serialises `state` into `buffer`, which must hold at
least `src_checkpoint_size(state)` bytes. It returns 0 on success and a non
zero error code otherwise. It never modifies the source state, so the
converter keeps running unchanged after a save.

`src_checkpoint_read` validates the buffer and returns a new, independently
owned state. On failure it returns `NULL` and sets `*error` (when non-NULL)
to a non zero code. The returned state has no relationship to any object in
the writing process; nothing is located through callback addresses, file
names or global tables, and the original state, callback buffers and
checkpoint bytes may all be destroyed once the new state exists. A clone of
the restored state (`src_clone`) owns separate storage, `src_reset` clears
the restored audio and callback leftovers, and `src_delete` releases all of
its memory.

## Process and callback modes

A checkpoint of a process mode (`src_process`) state must be restored with a
`NULL` callback:

```c
SRC_STATE *state = src_checkpoint_read (buffer, size, NULL, NULL, &error) ;
```

A checkpoint of a callback mode (`src_callback_new`) state must be restored
with a new, non-NULL callback and its context:

```c
SRC_STATE *state = src_checkpoint_read (buffer, size, my_callback,
                                        my_cb_data, &error) ;
```

A single callback may return many frames at once, only some of which have
entered the filter when the checkpoint is taken. The checkpoint stores these
leftover frames. After a restore they are consumed first, so the new
callback's data cursor must be placed at the end of the data that had already
been returned at save time; the callback must not re-send the leftover
frames. Restoring a process blob with a callback, or a callback blob without
one, is rejected.

## On-disk format

The format is platform independent. Every integer is a fixed width little
endian value; every floating point value is stored as its IEEE-754 bit
pattern (32 bit for `float`, 64 bit for `double`). There are no pointers, no
structure padding bytes and no host `long` values. Multi-byte values are
naturally aligned within the header but no host alignment is assumed when
reading.

A blob is one contiguous region made up of a fixed 112 byte header followed
by two `float32` payload arrays. All sizes and offsets are in bytes.

| Offset | Size | Type   | Field |
|--------|------|--------|-------|
| 0      | 4    | u32    | magic, the ASCII bytes `S R C K` (`0x4B435253`) |
| 4      | 4    | u32    | format version, currently `1` |
| 8      | 8    | u64    | total blob size (header plus both payload arrays) |
| 16     | 4    | i32    | converter type (`SRC_SINC_*` enum value) |
| 20     | 4    | i32    | channel count |
| 24     | 4    | i32    | mode: `0` process, `1` callback |
| 28     | 4    | i32    | end of input announced: `0` or `1` |
| 32     | 8    | f64    | `SRC_STATE.last_ratio` |
| 40     | 8    | f64    | `SRC_STATE.last_position`, fractional input position in `[0, 1)` |
| 48     | 4    | i32    | `SINC_FILTER.coeff_half_len` |
| 52     | 4    | i32    | `SINC_FILTER.index_inc` |
| 56     | 4    | i32    | `SINC_FILTER.b_current` |
| 60     | 4    | i32    | `SINC_FILTER.b_end` |
| 64     | 4    | i32    | `SINC_FILTER.b_real_end`, or `0` when EOF has not been announced |
| 68     | 4    | i32    | `SINC_FILTER.b_len`, the ring buffer capacity in `float` samples |
| 72     | 8    | f64    | `SINC_FILTER.src_ratio` |
| 80     | 8    | f64    | `SINC_FILTER.input_index`, in `[0, 1)` |
| 88     | 8    | u64    | `history_start`, absolute index of the first saved FIR window sample |
| 96     | 8    | u64    | `window_count`, number of saved FIR window `float32` samples |
| 104    | 8    | u64    | `saved_frame_count`, callback leftover frames (0 in process mode) |
| 112    | 4 × window_count | f32[] | FIR window samples at absolute indices `[history_start, history_start + window_count)` |
| after  | 4 × saved_frame_count × channels | f32[] | interleaved callback leftover frames |

The FIR window holds every sample the band limited filter can still read:
the not-yet-consumed samples from `b_current` up to `b_end`, plus the filter
history kept before `b_current` that the left half of the sinc window
needs. The window is a contiguous, non wrapping range, and
`window_count == b_end - history_start`. Audio older than the window has
already been consumed and is not stored.

The total size therefore always equals

```
112 + 4 * window_count
    + 4 * saved_frame_count * channels
```

which must match the u64 total at offset 8.

## Validation rules

Readers are strict and never repair a blob. Any of the following causes the
read to fail:

- an unknown magic or a version this build does not understand,
- a declared total size different from the supplied byte count,
- a truncated blob (payload shorter than the declared counts),
- a converter number that is unknown or not enabled in this build,
- coefficient description fields that do not match the named converter,
- a channel count outside the supported range,
- an unknown mode, an out of range flag, ratio or fractional position,
- buffer indices that are out of range, non frame aligned where required, or
  inconsistent with `history_start`, `window_count` and `b_end`,
- an end of input marker whose `b_real_end` is outside `[b_current, b_end]`,
- a process blob presented with a callback, a callback blob presented with a
  `NULL` callback, or any non zero leftover count in a process blob,
- trailing bytes beyond the declared total size.

Repeatedly saving an unchanged state always yields byte identical output,
because none of the stored values depend on host addresses or padding.
