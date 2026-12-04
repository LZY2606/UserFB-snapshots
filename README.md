# Olive.c

<p align="center">
<a href="https://tsoding.github.io/olive.c/"><img src="./assets/olivec-200.png"></a>
</p>

> [!WARNING]
> THIS LIBRARY IS A WORK IN PROGRESS! ANYTHING CAN CHANGE AT ANY MOMENT WITHOUT ANY NOTICE! USE THIS LIBRARY AT YOUR OWN RISK!

Simple graphics library that does not have any dependencies and renders everything into the given memory pixel by pixel.

Visit [https://tsoding.github.io/olive.c/](https://tsoding.github.io/olive.c/) to see some demos.

The library is not concerned with displaying the image. It only fills up the memory with pixels. It's up to you what to do with those pixels.

The name is pronounced as "olivets'" which is a Ukrainian word for "pencil" (["олівець"](https://translate.google.com/?sl=uk&tl=en&text=%D0%BE%D0%BB%D1%96%D0%B2%D0%B5%D1%86%D1%8C&op=translate)).

The library itself does not require any special building. You can simply copy-paste [./olive.c](./olive.c) to your project and `#include` it. (Because the truly reusable code is the one that you can simply copy-paste).

Olive.c is a classical [stb-style](https://github.com/nothings/stb) single header library. That is by default it acts like a header, but if you `#define OLIVEC_IMPLEMENTATION` prior including the library it acts like a source file. The `.c` extension might be confusing, but it's a part of the name of the library (why JavaScript people can use `.js` as part of the name of a library and I cannot?)

## ROAM Terrain

[terrain/roam.h](./terrain/roam.h) (implementation in [terrain/roam.c](./terrain/roam.c)) adds a persistent [ROAM](https://citeseerx.ist.psu.edu/document?repid=rep1&type=pdf&doi=8ba05465f1f576f037e057d1a602f3b6b3b0c0c0)-style adaptive heightfield renderer on top of Olive.c. The mesh is a pair of binary triangle trees over a `(2^k+1) x (2^k+1)` grid (`1 <= k <= 10`) that refines locally when the camera gets close and coarsens back when it moves away, without ever rebuilding the whole tree. See [examples/roam.c](./examples/roam.c) for a complete program.

### Error metric

For every splittable tree node, the true height of the hypotenuse midpoint and the arithmetic midpoint of the two hypotenuse endpoints (both in world space) are projected to pixels with the current camera; the Euclidean distance between the two projections (pixel scale `width/2`, `height/2`) is the node's local error. A node's recursive error is the maximum of its local error and the recursive errors of all its splittable descendants; finest-level nodes have error 0. If either comparison point has clip `w <= 1e-6`, the local error is treated as infinite and the node is forced to expand toward the finest level. A leaf splits when its recursive error exceeds the threshold; a diamond (or boundary half-diamond) merges back only when all of its direct children are leaves, the merge produces no dangling edges, and both parents' recursive errors are below half the threshold, so repeating the same view never changes the topology.

### Ownership

The heightfield is copied at create time; the caller keeps ownership of the input array. `olivec_roam_mesh` never allocates: it returns the required leaf count and writes at most `capacity` entries (nothing when the buffer is NULL or short). `olivec_roam_draw` renders into caller-initialized color/depth canvases (depth elements hold float bits) and never clears them. Tree node IDs are stable and non-zero: a node that is merged away and later re-expanded reappears with the same ID.

### Budget failure

`olivec_roam_update` is transactional. When the error threshold, the conforming (no T-junction) constraint and the leaf budget cannot be satisfied at the same time — or the arguments are invalid (non-finite matrix, zero dimensions, non-positive/non-finite error, leaf limit below 2) or an allocation fails — it returns `false` and the mesh, the statistics, the committed camera and the node ID sequence are left exactly as they were, so the call can simply be retried with a larger budget.

## Quick Example (Flag of Japan)

> [!WARNING]
> Always initialize your Canvas with a color that has Non-Zero Alpha Channel! A lot of functions use `olivec_blend_color()` function to blend with the Background which preserves the original Alpha of the Background. So you may easily end up with a result that is perceptually transparent if the Alpha is Zero.

*This example also uses [stb_image_write.h](https://raw.githubusercontent.com/nothings/stb/master/stb_image_write.h) to create the PNG image*

```c
// flag_jp.c
#define OLIVEC_IMPLEMENTATION
#include "olive.c"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

#define WIDTH 900
#define HEIGHT 600

uint32_t pixels[WIDTH*HEIGHT];

int main(void)
{
    Olivec_Canvas oc = olivec_canvas(pixels, WIDTH, HEIGHT, WIDTH);
    // Taken from https://upload.wikimedia.org/wikipedia/en/9/9e/Flag_of_Japan.svg
    olivec_fill(oc, 0xFFFFFFFF);
    olivec_circle(oc, WIDTH/2, HEIGHT/2, 180, 0xFF2D00BC);

    const char *file_path = "flag_jp.png";
    if (!stbi_write_png(file_path, WIDTH, HEIGHT, 4, pixels, sizeof(uint32_t)*WIDTH)) {
        fprintf(stderr, "ERROR: could not write %s\n", file_path);
        return 1;
    }
    return 0;
}
```

## Building the Tests and Demos

Even though the library does not require any special building, the tests and demos do. We use [nob](https://github.com/tsoding/nob.h) build system:

```console
$ clang -o nob nob.c
$ ./nob
```

## Tests

Run the tests:

```console
$ ./build/test run
```

If the expected behavior of the library has changed in the way that breaks current test cases, you probably want to update them:

```console
$ ./build/test update
```

For more info see the help:

```console
$ ./build/test help
```

## Demos

The source code for demos is located at [demos](./demos/). Each demo is compiled for 3 different "platforms" that is 3 different ways to display the generated images:

1. [SDL](https://www.libsdl.org/) -- displays the images via [SDL_Texture](https://wiki.libsdl.org/SDL_Texture).
2. Terminal -- converts the images into ASCII art and prints them into the terminal.
3. WASM -- displays the images in [HTML5 canvas](https://developer.mozilla.org/en-US/docs/Web/API/Canvas_API)

To run the SDL version of a demo do

```console
$ ./build/demos/<demo>.sdl
```

To run the Terminal version of a demo do

```console
$ ./build/demos/<demo>.term
```

To run the WASM versions of the demos from [https://tsoding.github.io/olive.c/](https://tsoding.github.io/olive.c/) locally do

```console
$ python3 -m http.server 6969
$ iexplore.exe http://localhost:6969/
```

### Virtual Console

The support for several platforms is provided by Demo Virtual Console. It is implemented in two files:

- [./demos/vc.c](./demos/vc.c) -- the C runtime required by all platforms.
- [./js/vc.js](./js/vc.js) -- the JavaScript runtime for running in a browser when compiled to WebAssembly.

The Demo Virtual Console is not part of the main library and is designed specifically for demos. (I do consider including it into the main library, 'cause it looks pretty useful. The library is still in development).
