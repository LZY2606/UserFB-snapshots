# Stable row events (`Dav1dRowCallback`)

The optional row event interface lets a caller consume **final, fully filtered
horizontal stripes** of a picture while decoding is still in progress, instead
of waiting for `dav1d_get_picture()` to return the whole image.

It is implemented for the POSIX C build, all supported bit depths (8/10/12
bits per component) and all pixel layouts. The supplied verification
material exercises 8-bit I420 (`fixtures/rows8.ivf`), 10-bit I420 with
super-resolution (`fixtures/rows10.ivf`) and `show_existing_frame`
(`fixtures/show-existing.ivf`).

## Enabling the interface

Fill `Dav1dSettings` as usual (start from `dav1d_default_settings()`), set
`row_callback` to a non-NULL function and `row_cookie` to an opaque pointer:

```c
Dav1dSettings settings;
dav1d_default_settings(&settings);
settings.n_threads = 4;
settings.max_frame_delay = 1;   /* low-delay configuration used by the tests */
settings.apply_grain = 0;       /* required together with row_callback */
settings.row_callback = my_row_callback;
settings.row_cookie = my_context;

Dav1dContext *c = NULL;
int res = dav1d_open(&c, &settings);
if (res != 0) { /* res is a negative DAV1D_ERR code, e.g. -EINVAL */ }
```

A non-NULL `row_callback` together with `apply_grain != 0` is rejected by
`dav1d_open()` with `DAV1D_ERR(EINVAL)` (a negative error code) and no
context is returned. Row delivery reports the output of the in-loop stages
(deblocking, CDEF, super-resolution resize and loop restoration); decoder-side
film grain is applied after those stages and would change published pixels, so
it must be disabled. When `row_callback` is NULL the decoder behaves exactly
as before and the ordinary `dav1d_get_picture()` path is unchanged.

## Event sequence

For every **displayed** picture the callback receives, in order:

1. exactly one `DAV1D_ROW_BEGIN`;
2. zero or more `DAV1D_ROW_PIXELS`;
3. exactly one `DAV1D_ROW_END` (`status == 0`) **or** one
   `DAV1D_ROW_ABORT` (`status < 0`).

Hidden reference frames never produce events. A `show_existing_frame` display
is a new display occurrence: it gets a fresh `picture_id` and is delivered as a
single `DAV1D_ROW_PIXELS` covering the whole referenced picture (`[0, height)`),
followed by `DAV1D_ROW_END`; it never reuses the identity or event sequence of
the earlier coded display of the same reference buffer.

`Dav1dRowEvent` fields:

- `type` — one of `enum Dav1dRowEventType`;
- `picture_id` — a monotonically increasing **display occurrence number**
  assigned by the instance, starting at 1 and continuing across
  `dav1d_flush()`. It is never derived from the input `Dav1dDataProps.timestamp`
  (timestamps may repeat);
- `picture` — read-only `const Dav1dPicture *` for the final output image
  (same buffers/parameters as the picture later returned by
  `dav1d_get_picture()` with grain disabled). On `BEGIN` it already carries the
  picture parameters and the original input properties (`picture->m`, including
  the caller timestamp);
- `y0`, `y1` — luma row range `[y0, y1)` in **final output coordinates**
  (post super-resolution width/height; super-resolution only scales horizontally
  in AV1, so row coordinates are unchanged by it). `BEGIN` has `y0 == y1 == 0`;
- `status` — `0` for `BEGIN`/`PIXELS`/`END`, or a negative `DAV1D_ERR` code for
  `ABORT` (for example `-EINVAL` for a decode error or `DAV1D_ERR(ECANCELED)`
  when `dav1d_flush()` discards a started picture).

## Row coordinates and chroma

The `PIXELS` ranges of one picture partition the luma image from row `0` to
`picture->p.h` without overlap or holes: each event's `y0` equals the previous
event's `y1`, and the last `y1` equals the height.

Boundaries are chosen only after the real filter pipeline has finished for a
contiguous prefix of superblock rows. The deblock/CDEF/super-resolution/loop
restoration chain defers the last 8 luma rows of each 64/128-pixel superblock
row to the next sbrow's chain (4 chroma rows for 4:2:0), so a newly stable
frontier is `(completed_sbrows) * sb_height - 8` for intermediate prefixes and
the full height for the last sbrow. In the supplied 192x258 I420 streams
(64-pixel superblocks, height `258 = 4*64 + 2`) the single-threaded plan is

```
[0,56) [56,120) [120,184) [184,248) [248,258)
```

With worker threads, sbrow chains may complete out of order; the tracker only
publishes the contiguous stable prefix, so individual `PIXELS` events may cover
several sbrows at once (for example `[0,120)` then `[120,258)`), but the
partition and byte content are identical.

For 4:2:0, non-final stripe boundaries are aligned to the chroma vertical
sampling period (even luma rows). The chroma rows corresponding to a luma
range `[y0, y1)` are `[y0 >> 1, (y1 + 1) >> 1)`; for aligned boundaries this is
simply `[y0/2, y1/2)`. For 4:2:2/4:4:4 there is no vertical chroma
subsampling. Plane pointers and strides are those of `event->picture->data[]`
and `event->picture->stride[]`; for 10/12-bit content samples are little-endian
`uint16_t` values in the LSBs of each stride-padded row, exactly as for
`Dav1dPicture`.

Only the rows inside the announced range are guaranteed final. Published bytes
never change afterwards; concatenating all `PIXELS` stripes (luma and chroma,
using the picture strides) yields byte-identical planes to the final
`dav1d_get_picture()` result for the same settings — this is asserted by
`tests/row_delivery.c` for every frame of the supplied fixtures at 1 and 4
threads.

## Callback lifetime and threading

The `Dav1dRowEvent` structure and the `picture` pointer/data are valid **only
for the duration of the callback invocation**. Copy any pixels or metadata you
need to keep into your own storage (the test suite copies every stripe). The
library keeps an internal reference to the output picture for the whole event
sequence, and the pixel buffer is not freed while a callback is running.

Callbacks may execute on dav1d worker threads in multi-threaded decoding (the
single-threaded path invokes them on the thread calling `dav1d_send_data()`).
All callbacks for one decoder instance are serialized by the delivery lock, so
callbacks for the same picture never run concurrently; events for different
pictures may interleave in configurations with frame threading, and the caller
is responsible for any cross-picture synchronization. The callback must not
re-enter the same `Dav1dContext` (no `dav1d_send_data`, `dav1d_get_picture`,
`dav1d_flush`, `dav1d_close`, ...). A slow callback applies back-pressure to
decoding.

`DAV1D_ROW_END` is delivered before the corresponding successful
`dav1d_get_picture()` call returns the picture.

## Errors, flush and close

If decoding fails after a `BEGIN`, the picture receives exactly one
`DAV1D_ROW_ABORT` with the negative error code and no further events for that
`picture_id`. Prefixes already copied by the callback may be retained, but they
are not a successful output and must not be treated as the complete picture.

`dav1d_flush()` abandons any picture that has begun but not terminated: it
emits one `ABORT` (negative code) per such occurrence and then resets decoder
state. `dav1d_flush()` and `dav1d_close()` synchronize with callbacks currently
executing (they wait for the delivery lock / worker shutdown), so after either
call returns no old-picture callback can still be running and no callback can
observe freed pixels. After `dav1d_flush()`, feeding a normal stream starts a
clean event sequence with fresh, instance-monotonic `picture_id`s; the instance
can be reused. `dav1d_close()` internally flushes and joins all worker threads.

The test `lifetime_flush_callback_overlap` exercises a callback blocked inside
the first `PIXELS` event while another thread calls `dav1d_flush()`, then
reuses the instance and verifies the new id sequence and byte-identical
recovery output.

## Testing

```sh
bash task_support/run.sh baseline   # original whole-frame decode check
bash task_support/run.sh target     # builds the library and runs tests/row_delivery.c
```

`tests/row_delivery.c` registers the `rows`, `threads` and `lifetime` case
groups through `task_cases`/`task_case_count` (it has no `main`;
`task_support/driver.c` provides it and `task_support/check.h` the assertions).
It decodes the supplied fixtures for real, compares assembled stripes against
the final pictures and known content hashes, checks stripe/chroma geometry and
early delivery stage state, compares 1- vs 4-thread output, drives a
deterministic out-of-order completion sequence through the real tracker, and
covers corruption-induced abort plus recovery, flush/callback overlap, instance
reuse with repeated timestamps, `show_existing_frame` and settings validation.
The corrupted stream used by the error case is generated in memory at runtime by
mutating `fixtures/rows8.ivf`'s first packet; no additional media or network
access is required.
