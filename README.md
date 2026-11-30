# canvas_ity alpha capture

This tree extends the single-header `canvas_ity` rasterizer with an optional
**alpha capture** facility. While capture is active, the canvas records the
pixel composites that its normal rendering loops actually perform. A separate,
rasterizer-free module can then replay that recording with a different set of
shared alpha values and report both the resulting image and the analytic
gradient of `sum(adjoint * image)` with respect to those values.

The protocol is specified in `task_support/alpha_contract.md`.

## Building

* `src/canvas_ity.hpp` is still a single header. Defining
  `CANVAS_ITY_IMPLEMENTATION` in exactly one translation unit builds it
  normally; nothing else is required.
* Define `CANVAS_ITY_ALPHA_CAPTURE` (in addition to the implementation macro)
  to add the capture methods to `canvas_ity::canvas`. This is the only
  behavior the macro changes; all drawing, state, and output stay identical.
* `src/alpha_tape.cpp` + `src/alpha_tape.hpp` are the independent module. It
  has no dependency on `canvas_ity.hpp`, and neither the header nor the
  implementation includes it. Link `alpha_tape.cpp` alone to save, load,
  replay, and differentiate a tape.

## Effective alpha

A capture session is started with a finite parameter vector, each value in
`[0, 1]` (`begin_alpha_capture`). While it is active, `set_alpha_parameter(i)`
binds subsequent drawing to parameter `i`; `-1` unbinds. The effective drawing
alpha for a draw is then `parameters[i]` instead of `global_alpha`. The stored
`global_alpha` is never modified by binding, and unbound draws keep using it.
One parameter index is the same variable across every primitive that binds it
(shapes, strokes, shadows, images, and text).

Bindings are part of the saved canvas state, so `save()`/`restore()` restore
them. The capture session itself is not part of that state: it stays active
across `restore()`, and a restored tag that is no longer inside the current
parameter vector becomes `-1`.

## Snapshots and ownership

`begin_alpha_capture` snapshots the current floating-point, linear,
premultiplied canvas contents; that snapshot is the replay background.
`end_alpha_capture` returns a self-contained `AlphaTape` that owns all of its
data. After it returns, the canvas, any source image bytes, and any brushes may
be changed or destroyed without affecting the tape. The tape is immutable
during `evaluate`.

`end_alpha_capture` leaves its output untouched when no session is active;
`begin_alpha_capture` rejects a second session, bad dimensions, or invalid
parameters; and `set_alpha_parameter` rejects indices outside the active
parameter range. None of these failures modify existing pixels, records, or
bookkeeping.

## What is recorded, and what the gradient covers

Every actual pixel store is recorded: main composites, shadow composites, and
`put_image_data` replacements. Writes performed with zero effective alpha are
kept, since rebinding a positive value later may make them contribute.
`clear_rectangle` is recorded as the unbound constant-alpha `destination_out`
composite the library performs, so it still propagates gradients into the old
backdrop. `put_image_data` is a replacement, not a Porter-Duff composite: the
old backdrop's adjoint is discarded at those pixels. `AlphaStats` counts all
writes, the shadow subset, and the replacement subset.

Replay starts from the recorded background and applies, in order, each
record's original Porter-Duff operator and fractional clip visibility, using
the new parameter value for bound records and the recorded constant otherwise.
Both the source color and the visible backdrop contribute, so the gradient
accounts for occlusion (a later shape's backdrop adjoint flows into earlier,
now-covered shapes). The alpha clamp `blend.a = min(blend.a, 1)` is
re-evaluated at the new parameter value; once clamped, the derivative with
respect to the saturated side is zero.

Only shared alpha parameters receive gradients. Geometry, paths, paint,
textures, and blur radius are treated as fixed constants; no numerical
differentiation is performed.

## Binary format

`AlphaTape::save` writes and `AlphaTape::load` reads the canonical
little-endian format documented in `task_support/alpha_contract.md`
(`ALPHATP1`, fixed 62-byte records, IEEE-754 binary64, no padding, at most
256 MiB total). `load` validates the entire stream — magic, limits, arithmetic
overflow, every field, and absence of trailing bytes — before constructing a
tape; malformed input throws `std::runtime_error`. `evaluate` throws
`std::invalid_argument` for an empty tape, a wrong-sized adjoint, or
out-of-range/non-finite parameters or adjoint values. Stream failure during
`save` also throws `std::runtime_error`.

## Examples

```
c++ -DCANVAS_ITY_ALPHA_CAPTURE -std=c++17 -I. -include src/alpha_tape.hpp \
    src/alpha_tape.cpp examples/alpha_record.cpp -o record
c++ -std=c++17 -I. -include src/alpha_tape.hpp \
    src/alpha_tape.cpp examples/alpha_replay.cpp -o replay
./record out && ./replay out
```

`record` draws a shadowed gradient with two shared parameters plus an
unbound wipe, and writes `out/capture.bin` and `out/record.ppm`. `replay`
links only the independent module, reads the capture, evaluates it at the
original parameters with an all-ones adjoint, and writes `out/replay.ppm` and
`out/gradients.txt` (exactly one decimal number per shared parameter).

## Tests

`tests/alpha_target.cpp` defines `CANVAS_ITY_IMPLEMENTATION`, uses
`task_support/check.h`, and registers three groups (`visibility`, `writes`,
`transport`) with `task_cases`/`task_case_count`. It checks the forward
recurrence against an independent implementation for all eleven operators,
shared-parameter occlusion, fractional clipping, zero-alpha rebinding,
gradient and image brushes, and offset/blurred shadows, and checks gradients
against two-sided central differences. It also covers `clear`/`put`, state
restore, source destruction, repeated evaluation, and the binary protocol
(hand-built minimal files plus truncation, trailing bytes, bad values, and
count/index rejection). `bash task_support/run.sh target` builds the real
production module, the fixed probes, the three test groups, and both
standalone example processes, then re-runs the original composite, clip, and
save/restore tests.
