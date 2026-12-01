# canvas_ity alpha capture

This repository extends the single-header `canvas_ity` 2D canvas library with
an opt-in **alpha capture** pipeline.  While a capture session is active the
canvas records the pixel composites it actually performs, and a separate,
rasterizer-free module (`alpha_tape`) can later replay that record under a
different set of drawing-alpha values and compute the analytic gradient of a
pixel-wise objective with respect to those alphas.

The intent is offline opacity fitting: a fitting process never touches the
rasterizer, brushes, clipping, or blur code.  It only replays the recorded
Porter-Duff arithmetic and reverse-mode differentiation.

## Components

| Path | Role |
| --- | --- |
| `src/canvas_ity.hpp` | The original single-header canvas, plus the guarded capture API. |
| `src/alpha_tape.hpp` | Self-contained, rasterizer-free tape interface (no `canvas_ity.hpp` dependency). |
| `src/alpha_tape.cpp` | Tape replay, reverse-mode differentiation, and the binary protocol. |
| `examples/alpha_record.cpp` | Draws a generated scene with two parameters and writes the tape and a PPM. |
| `examples/alpha_replay.cpp` | Links only the tape module; reloads, evaluates, and writes a PPM and gradients. |
| `tests/alpha_target.cpp` | The `visibility` / `writes` / `transport` target test groups (no `main`). |
| `task_support/run.sh` | Builds and runs the production modules, probes, examples, tests, and upstream suites. |

## Enabling capture

Capture is compiled in only when `CANVAS_ITY_ALPHA_CAPTURE` is defined, e.g.

```sh
c++ -DCANVAS_ITY_ALPHA_CAPTURE -I. -include src/alpha_tape.hpp \
    src/alpha_tape.cpp my_program.cpp
```

Without the macro the header stays a standalone, single-header library: the
new methods and members disappear, no `alpha_tape.cpp` is needed at link
time, and the existing API and rendered output are unchanged.

The independent `alpha_tape.hpp` / `alpha_tape.cpp` module has no dependency
on the macro or on `canvas_ity.hpp`.  It builds and links on its own.

## Effective drawing alpha

A capture begins with a parameter array of finite values, each in `[0,1]`
(an empty array is legal):

```cpp
canvas_ity::canvas c(width, height);
c.begin_alpha_capture({0.8, 0.45});   // two shared alpha variables
c.set_alpha_parameter(0);             // bind subsequent draws to parameter 0
// ... drawing calls ...
c.set_alpha_parameter(-1);            // unbind: use the stored global_alpha
canvas_ity::AlphaTape tape;
c.end_alpha_capture(tape);            // finish and take ownership
```

- A bound draw uses `parameters[tag]` **in place of** the current
  `global_alpha`.  The stored `global_alpha` is never modified.
- An unbound draw (`tag == -1`) uses the canvas state's `global_alpha`,
  which is then frozen into the record as a constant alpha.
- One parameter is a single shared variable: every primitive bound to the
  same index moves together during replay.
- Even a fully transparent write (effective alpha zero) is recorded, so a
  later re-assignment of that parameter can make the primitive contribute.
- `set_alpha_parameter(-1)` is always accepted, even without an active
  session; any other index requires an active session and must be in range.
- Bindings participate in `save()` / `restore()` like other drawing state.
  The capture session itself is **not** part of the state stack.  A binding
  restored beyond the current parameter array's length reverts to `-1`.
- `clear_rectangle` is always an unbound constant-alpha clear (it records
  the original `destination_out` operation with alpha 1 and no parameter
  edge), while `put_image_data` records a direct pixel replacement.

Main fills/strokes and shadows are each recorded in their original order;
the shadow is recorded first.  Recorded source colors are the real
coverage-times-paint (or filtered shadow) values before the drawing alpha,
and the fractional clip visibility is stored separately.  Geometry, paths,
textures, blur radii, brushes, operators, and replacement bytes are all
treated as constants; no gradients for them are produced.

## Snapshot ownership

`begin_alpha_capture` snapshots the current floating-point, linear,
premultiplied canvas as the background.  `end_alpha_capture` hands the canvas
an owned, immutable `AlphaTape` and ends the session (the binding resets to
`-1`).  From that moment the tape is fully independent:

- destroying or mutating the canvas, its source images, or its brushes never
  affects a finished tape;
- tapes are copyable and share immutable underlying storage;
- evaluations may be repeated and interleaved freely and always start from
  the recorded background.

## Offline replay and gradients

```cpp
canvas_ity::AlphaResult result =
    tape.evaluate(new_parameters, output_adjoint);
```

`evaluate` replays, from the recorded background, the exact Porter-Duff
operations and fractional clips in their original order, using the supplied
parameter values for bound writes.  It returns:

- `image`: the full row-major `width*height*4` floating-point image (linear,
  premultiplied RGBA);
- `gradient`: one value per recorded parameter, equal to the analytic
  derivative of `sum(adjoint * image)`.

The adjoint is a row-major `width*height*4` RGBA array.  Differentiation is
analytic reverse mode: it never perturbs the parameters, uses no finite
differences, and does not re-run coverage, sampling, or convolution.  The
source alpha affects both the source color and the later visibility of
background terms, so derivatives are transported through the whole operation
sequence rather than computed locally.  All eleven library composite
operators are supported.  When the output alpha is clamped to one, the alpha
derivative is zero on the saturated side while the RGB derivatives survive.

Two operation kinds are distinguished:

- a **clear** is an ordinary constant-alpha composite whose gradient still
  flows into whatever old background was not fully erased;
- a `put_image_data` **replacement** is a hard barrier: the covered pixel's
  old adjoint is zeroed, and the two kinds are never merged.

`evaluate` throws `std::invalid_argument` on an empty tape, a wrong-length
or non-finite adjoint, or non-finite / out-of-`[0,1]` parameters.

## Binary protocol

The on-disk format is unpadded, little-endian IEEE-754 binary64:

```
8 bytes  ASCII "ALPHATP1"
uint32   width, height, parameter_count
uint64   record_count
width*height*4 binary64 background values
parameter_count binary64 original parameter values
record_count fixed 62-byte records:
    uint8   kind (0 = main composite, 1 = shadow composite,
                  2 = direct replacement)
    uint64  pixel_index
    uint8   operator enum
    int32   parameter tag (-1 = unbound)
    binary64 constant_alpha
    binary64 clip_visibility
    4 x binary64 source RGBA
```

Limits: `parameter_count <= 65536`, `width,height <= 4096`,
`width*height <= 4194304`, total stream at most 256 MiB.  Composite
operators must be one of `{1,2,3,4,7,10,11,12,13,14,15}`; replacement
records are canonical (`operator=0`, `tag=-1`, `constant_alpha=1`,
`clip=1`).  Source and background RGBA values are arbitrary finite numbers
so that bicubic overshoot and `lighter` values above one are preserved.

`save` writes this canonical form and reports stream failures as
`std::runtime_error`.  `load` fully validates the stream before returning a
tape: bad magic, truncation, trailing bytes, overflow, zero or over-limit
dimensions, unknown enumerants or kinds, invalid tags or pixel indices,
non-finite values, and noncanonical replacement fields all throw
`std::runtime_error`, and no partial tape is published.

## Examples and tests

```sh
bash task_support/run.sh target
```

This compiles the production modules and the fixed call probes, builds and
runs the three new test groups and the two independent example processes,
checks their generated artifacts, and then re-runs the original
composite/clip/save-restore suites.  The record example writes
`capture.bin` and `record.ppm`; the replay example (which never includes
`canvas_ity.hpp`) reads the tape and writes `replay.ppm` plus a
`gradients.txt` containing exactly the parameter count of whitespace
separated decimal numbers and no labels.  Both PPM files are comment-free
P6, maxval 255, and use one documented linear-to-sRGB display mapping.
