#include <plutovg.h>

#include <stdio.h>

#define WIDTH 240
#define HEIGHT 120

static void draw_pair(plutovg_canvas_t* canvas, float cx)
{
    plutovg_canvas_set_rgb(canvas, 0.2f, 0.4f, 1.0f);
    plutovg_canvas_circle(canvas, cx - 15.f, 60.f, 30.f);
    plutovg_canvas_fill(canvas);
    plutovg_canvas_set_rgba(canvas, 1.0f, 0.2f, 0.2f, 0.6f);
    plutovg_canvas_circle(canvas, cx + 15.f, 60.f, 30.f);
    plutovg_canvas_fill(canvas);
}

int main(int argc, char* argv[])
{
    if(argc < 2) {
        fprintf(stderr, "usage: %s <output.ppm>\n", argv[0]);
        return 1;
    }

    plutovg_surface_t* surface = plutovg_surface_create(WIDTH, HEIGHT);
    plutovg_canvas_t* canvas = plutovg_canvas_create(surface);

    plutovg_canvas_set_rgb(canvas, 0.9f, 0.9f, 0.85f);
    plutovg_canvas_paint(canvas);

    /* left: normal group, the translucent circle blends over the opaque one */
    plutovg_canvas_begin_group(canvas, false, false, 1.0f);
    draw_pair(canvas, 60.f);
    plutovg_canvas_end_group(canvas);

    /* right: knockout group, the translucent circle replaces the opaque one */
    plutovg_canvas_begin_group(canvas, false, true, 1.0f);
    draw_pair(canvas, 180.f);
    plutovg_canvas_end_group(canvas);

    FILE* file = fopen(argv[1], "wb");
    if(file == NULL) {
        plutovg_canvas_destroy(canvas);
        plutovg_surface_destroy(surface);
        return 1;
    }

    fprintf(file, "P6\n%d %d\n255\n", WIDTH, HEIGHT);
    const unsigned char* data = plutovg_surface_get_data(surface);
    const int stride = plutovg_surface_get_stride(surface);
    for(int y = 0; y < HEIGHT; ++y) {
        const unsigned int* row = (const unsigned int*)(data + y * stride);
        for(int x = 0; x < WIDTH; ++x) {
            unsigned int p = row[x];
            unsigned char rgb[3];
            rgb[0] = (unsigned char)((p >> 16) & 0xff);
            rgb[1] = (unsigned char)((p >> 8) & 0xff);
            rgb[2] = (unsigned char)(p & 0xff);
            fwrite(rgb, 1, 3, file);
        }
    }

    fclose(file);
    plutovg_canvas_destroy(canvas);
    plutovg_surface_destroy(surface);
    return 0;
}
