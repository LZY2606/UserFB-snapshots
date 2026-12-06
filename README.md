[![Actions](https://github.com/sammycage/plutovg/actions/workflows/main.yml/badge.svg)](https://github.com/sammycage/plutovg/actions)
[![License](https://img.shields.io/badge/License-MIT-blue.svg)](https://github.com/sammycage/plutovg/blob/main/LICENSE)
[![Releases](https://img.shields.io/github/v/release/sammycage/plutovg)](https://github.com/sammycage/plutovg/releases)
[![CodeFactor](https://www.codefactor.io/repository/github/sammycage/plutovg/badge)](https://www.codefactor.io/repository/github/sammycage/plutovg)

# PlutoVG
PlutoVG is a standalone 2D vector graphics library in C.

## Features
- Path Filling, Stroking and Dashing
- Solid, Gradient and Texture Paints
- Fonts and Texts
- Clipping and Compositing
- Transformations
- Images

## Example
```c
#include <plutovg.h>

int main(void)
{
    const int width = 150;
    const int height = 150;

    const float center_x = width / 2.f;
    const float center_y = height / 2.f;
    const float face_radius = 70;
    const float mouth_radius = 50;
    const float eye_radius = 10;
    const float eye_offset_x = 25;
    const float eye_offset_y = 20;
    const float eye_x = center_x - eye_offset_x;
    const float eye_y = center_y - eye_offset_y;

    plutovg_surface_t* surface = plutovg_surface_create(width, height);
    plutovg_canvas_t* canvas = plutovg_canvas_create(surface);

    plutovg_canvas_save(canvas);
    plutovg_canvas_arc(canvas, center_x, center_y, face_radius, 0, PLUTOVG_TWO_PI, 0);
    plutovg_canvas_set_rgb(canvas, 1, 1, 0);
    plutovg_canvas_fill_preserve(canvas);
    plutovg_canvas_set_rgb(canvas, 0, 0, 0);
    plutovg_canvas_set_line_width(canvas, 5);
    plutovg_canvas_stroke(canvas);
    plutovg_canvas_restore(canvas);

    plutovg_canvas_save(canvas);
    plutovg_canvas_arc(canvas, eye_x, eye_y, eye_radius, 0, PLUTOVG_TWO_PI, 0);
    plutovg_canvas_arc(canvas, center_x + eye_offset_x, eye_y, eye_radius, 0, PLUTOVG_TWO_PI, 0);
    plutovg_canvas_set_rgb(canvas, 0, 0, 0);
    plutovg_canvas_fill(canvas);
    plutovg_canvas_restore(canvas);

    plutovg_canvas_save(canvas);
    plutovg_canvas_arc(canvas, center_x, center_y, mouth_radius, 0, PLUTOVG_PI, 0);
    plutovg_canvas_set_rgb(canvas, 0, 0, 0);
    plutovg_canvas_set_line_width(canvas, 5);
    plutovg_canvas_stroke(canvas);
    plutovg_canvas_restore(canvas);

    plutovg_surface_write_to_png(surface, "smiley.png");
    plutovg_canvas_destroy(canvas);
    plutovg_surface_destroy(surface);
    return 0;
}
```

output:

![smiley.png](smiley.png)

## Compositing Groups

`plutovg_canvas_begin_group` / `plutovg_canvas_end_group` collect drawing into
an offscreen group that is composited onto the parent target as a single
object when the group ends. Groups nest arbitrarily.

```c
plutovg_canvas_begin_group(canvas, /*isolated=*/false, /*knockout=*/true, /*opacity=*/1.0f);
plutovg_canvas_set_rgb(canvas, 0.2f, 0.4f, 1.0f);
plutovg_canvas_circle(canvas, 45, 60, 30);
plutovg_canvas_fill(canvas);
plutovg_canvas_set_rgba(canvas, 1.0f, 0.2f, 0.2f, 0.6f);
plutovg_canvas_circle(canvas, 75, 60, 30);
plutovg_canvas_fill(canvas); /* replaces the first circle where it overlaps */
plutovg_canvas_end_group(canvas);
```

Semantics (normalized premultiplied channels): when a group begins, its
backdrop `B` is fixed — fully transparent for an isolated group, otherwise a
snapshot of the direct parent target. Each `fill`/`stroke`/`paint` call (and
each ended subgroup) is one object with shape coverage `k` (path intersected
with the current clip, without any color or opacity alpha) and premultiplied
source `s`/`a` (including all alphas and `k`). A normal group accumulates
`C = s + (1-a)C`; a knockout group accumulates `C = s + (1-k)C + (k-a)B`, so
later objects — even fully transparent ones — cut earlier siblings out of the
group by their shape. When the group ends, the contribution
`S = (C - (1-A)B) * opacity` with alpha `A * opacity` (the accumulated shape
`K` is not scaled) is composited as one object onto the parent; the root
target receives it with plain source-over.

State and ownership:

- The group inherits the full drawing state and the save/restore stack, but
  its current path starts empty.
- `plutovg_canvas_restore` cannot pop states saved before the group began.
- `plutovg_canvas_end_group` discards saves left open inside the group and
  restores the parent path and drawing state; the parent target is never
  modified before the group ends.
- Destroying a canvas with unended groups only releases their resources; the
  groups are never published to the parent target.
- `begin_group` returns `false` (leaving state unchanged) if `opacity` is not
  finite or outside `[0, 1]`; `end_group` returns `false` when no group is
  active.
- Inside groups, objects are composited with `SRC_OVER`; other operators and
  direct surface byte access are not supported there.

See `examples/group_demo.c` for a side-by-side comparison of normal and
knockout groups (writes a small PPM image to the path given as argument).

## Installation

Follow the steps below to install PlutoVG using either [Meson](https://mesonbuild.com/) or [CMake](https://cmake.org/).

### Using Meson

```bash
git clone https://github.com/sammycage/plutovg.git
cd plutovg
meson setup build
meson compile -C build
meson install -C build
```

### Using CMake

```bash
git clone https://github.com/sammycage/plutovg.git
cd plutovg
cmake -B build .
cmake --build build
cmake --install build
```

## Projects using PlutoVG
- [LunaSVG](https://github.com/sammycage/lunasvg)
- [PlutoSVG](https://github.com/sammycage/plutosvg)
