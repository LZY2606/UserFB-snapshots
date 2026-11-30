/*
 * group_demo.c
 *
 * Demonstrates the difference between a normal compositing group and a
 * knockout group. Each panel renders the same two overlapping semi-transparent
 * circles into an isolated group:
 *
 *   - normal group: the second circle is composited SRC_OVER the first, so
 *     their colors blend in the overlap;
 *   - knockout group: the shape of the second circle removes the contribution
 *     of the first circle in the overlap.
 *
 * The result is written as a binary PPM (P6) to the path given on the
 * command line. Only the C standard library and PlutoVG are used.
 */

#include <plutovg.h>

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>

#define PANEL_WIDTH 32
#define HEIGHT 32
#define GAP 4
#define WIDTH (2 * PANEL_WIDTH + GAP)

static void render_panel(plutovg_canvas_t* canvas, int offset_x, bool knockout)
{
    /* An isolated group starts from a transparent backdrop. */
    plutovg_canvas_begin_group(canvas, true, knockout, 1.0f);

    plutovg_canvas_set_rgba(canvas, 1, 0, 0, 0.6f);
    plutovg_canvas_circle(canvas, offset_x + 12, 16, 11);
    plutovg_canvas_fill(canvas);

    plutovg_canvas_set_rgba(canvas, 0, 1, 0, 0.6f);
    plutovg_canvas_circle(canvas, offset_x + 20, 16, 11);
    plutovg_canvas_fill(canvas);

    plutovg_canvas_end_group(canvas);
}

int main(int argc, char** argv)
{
    if(argc != 2) {
        fprintf(stderr, "usage: %s output.ppm\n", argv[0]);
        return 1;
    }

    plutovg_surface_t* surface = plutovg_surface_create(WIDTH, HEIGHT);
    plutovg_canvas_t* canvas = plutovg_canvas_create(surface);

    render_panel(canvas, 0, false);              /* normal group */
    render_panel(canvas, PANEL_WIDTH + GAP, true); /* knockout group */

    FILE* file = fopen(argv[1], "wb");
    if(file == NULL) {
        fprintf(stderr, "cannot open %s for writing\n", argv[1]);
        plutovg_canvas_destroy(canvas);
        plutovg_surface_destroy(surface);
        return 1;
    }

    fprintf(file, "P6\n%d %d\n255\n", WIDTH, HEIGHT);
    const int stride = plutovg_surface_get_stride(surface);
    const unsigned char* data = plutovg_surface_get_data(surface);
    for(int y = 0; y < HEIGHT; ++y) {
        const uint32_t* row = (const uint32_t*)(data + y * stride);
        for(int x = 0; x < WIDTH; ++x) {
            uint32_t pixel = row[x];
            unsigned char rgb[3] = {
                (unsigned char)((pixel >> 16) & 0xff), /* premultiplied red */
                (unsigned char)((pixel >> 8) & 0xff),  /* premultiplied green */
                (unsigned char)(pixel & 0xff)          /* premultiplied blue */
            };
            fwrite(rgb, 1, 3, file);
        }
    }

    fclose(file);
    plutovg_canvas_destroy(canvas);
    plutovg_surface_destroy(surface);
    return 0;
}
