# Row delivery events (Dav1dRowCallback)

dav1d can optionally deliver stable horizontal bands of a picture **while it
is still being decoded**, so a consumer does not have to wait for
`dav1d_get_picture()` to return the complete frame before it can start
processing the first rows.

The interface is strictly optional: when `Dav1dSettings.row_callback` is
`NULL` (the default), decoding behaves and produces exactly the same pixels
as before.

## Enabling

```c
Dav1dSettings s;
dav1d_default_settings(&s);
s.apply_grain  = 0;            /* required: row events are incompatible
                                  with film grain synthesis */
s.row_callback = my_row_cb;    /* void my_row_cb(void *cookie,
                                  const Dav1dRowEvent *ev) */
s.row_cookie   = my_state;
Dav1dContext *c;
if (dav1d_open(&c, &s) < 0)    /* fails with DAV1D_ERR(EINVAL) if
                                  apply_grain is still set */
    ...
```

8, 10 and 12 bit streams and all pixel layouts are supported.

## Event sequence

For every displayed picture the callback receives, in order:

1. exactly one `DAV1D_ROW_BEGIN` — picture parameters and the original
   input attributes (`event->picture->m`: timestamp, duration, offset) are
   available; the row interval is empty;
2. one or more `DAV1D_ROW_PIXELS` — each publishes a new half-open band
   `[y0, y1)` of final, immutable rows;
3. exactly one of `DAV1D_ROW_END` (status 0) or `DAV1D_ROW_ABORT`
   (negative status).

`DAV1D_ROW_END` is always delivered before the corresponding complete
picture can be returned by `dav1d_get_picture()`.

`picture_id` is a per-decoder-instance, monotonically increasing *display
occurrence* number. It is not derived from input timestamps, which may
repeat. Hidden reference pictures produce no events at all. A
`show_existing_frame` display is a new display occurrence with a fresh
`picture_id` (the identity of the previous display of the same picture is
not reused); since the referenced picture is already fully decoded, its
whole image may be published in a single band. Events of different pictures
may be interleaved when frame threading is active, but the events of any
single picture are never delivered concurrently.

## Row coordinates

`y0`/`y1` are **luma rows of the final output image**, i.e. they refer to
the picture after super-resolution upscaling (super-resolution only scales
horizontally, so row numbers are unaffected) and span the full output
width. Successive `DAV1D_ROW_PIXELS` events of one picture:

* start at row 0,
* are contiguous, non-overlapping and leave no holes,
* jointly cover the full picture height by the time `DAV1D_ROW_END`
  arrives,
* keep non-final band boundaries aligned to the chroma vertical
  subsampling, so the covered chroma rows of a band are
  `[y0 >> ss_ver, (y1 + (1 << ss_ver) - 1) >> ss_ver)` per chroma plane.

A row is only published once the whole in-loop filter pipeline — deblock,
CDEF, super-resolution and loop restoration — has finalized it; neither
entropy decoding progress nor freshly reconstructed superblock rows are
reported. When filter tasks complete out of order under multithreading,
only the continuous stable prefix is published. Bands copied out during
the callbacks concatenate byte-for-byte to the valid image of the
`Dav1dPicture` that `dav1d_get_picture()` returns for the same display
occurrence under identical settings.

## Callback lifetime and threading

The callback may run on an internal worker thread (and, for
single-threaded decoding, on the thread that called `dav1d_send_data()` /
`dav1d_get_picture()`). The `event` pointer, `event->picture` and the
pixel memory it references are **only valid for the duration of the
call**; copy anything that must be kept, and only read rows inside the
published interval. The callee must synchronize its own state across
pictures and must not call back into any dav1d API function.

## Cancellation

If decoding of a begun picture fails, or `dav1d_flush()` discards it
before completion, exactly one `DAV1D_ROW_ABORT` with a negative
`DAV1D_ERR()` status is emitted and no further rows of that picture
follow. Rows copied out before the abort remain valid, but they are a
prefix, not a complete picture. After `dav1d_flush()` or `dav1d_close()`
returns, no further callbacks for old pictures can occur, and neither
function returns while a callback is still executing — pixel memory being
read inside a callback is never released underneath it. Feeding a valid
stream after a flush continues with fresh, ever-increasing `picture_id`
values and clean event sequences.
