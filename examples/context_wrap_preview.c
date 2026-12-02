/*
 * context_wrap_preview.c - render task_support/context_fixture.ass through
 * the contextual {\zbr} wrap path and write a 320x180 P5 PGM coverage
 * map of the composited frame.
 *
 * Usage: context_wrap_preview <output.pgm>
 * Exits non-zero on any error.
 *
 * This is a small standalone example for the task harness; it links the
 * same production libass objects as the test suite and drives the public
 * ass_set_contextual_wrap_enabled() switch plus ass_render_frame().
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "ass.h"

#define PREVIEW_W 320
#define PREVIEW_H 180

static int add_font_file(ASS_Library *lib, const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return 0;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return 0;
    }
    long n = ftell(f);
    if (n <= 0) {
        fclose(f);
        return 0;
    }
    rewind(f);
    char *buf = malloc((size_t) n);
    if (!buf) {
        fclose(f);
        return 0;
    }
    size_t rd = fread(buf, 1, (size_t) n, f);
    fclose(f);
    if (rd != (size_t) n) {
        free(buf);
        return 0;
    }
    ass_add_font(lib, path, buf, (int) n);
    free(buf);
    return 1;
}

/* Composite an ASS_Image list into an 8-bit coverage buffer, mirroring
 * the task pixel probe's alpha math. */
static void composite_coverage(ASS_Image *img, unsigned char *out)
{
    for (; img; img = img->next) {
        for (int y = 0; y < img->h; y++) {
            for (int x = 0; x < img->w; x++) {
                int px = img->dst_x + x;
                int py = img->dst_y + y;
                if (px < 0 || py < 0 || px >= PREVIEW_W || py >= PREVIEW_H)
                    continue;
                unsigned cov = (unsigned) img->bitmap[y * img->stride + x] *
                               (unsigned) (255 - (img->color & 0xFF)) / 255u;
                unsigned char *d = &out[py * PREVIEW_W + px];
                *d = (unsigned char) (255 -
                        (255 - (unsigned) *d) * (255 - cov) / 255u);
            }
        }
    }
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: %s <output.pgm>\n", argv[0]);
        return 2;
    }

    ASS_Library *lib = ass_library_init();
    if (!lib) {
        fprintf(stderr, "ass_library_init failed\n");
        return 1;
    }

    if (!add_font_file(lib, "task_support/fonts/NotoSans-Regular.ttf") ||
        !add_font_file(lib, "task_support/fonts/NotoSansArabic-Regular.ttf") ||
        !add_font_file(lib, "task_support/fonts/NotoSansHebrew-Regular.ttf")) {
        fprintf(stderr, "failed to load bundled fonts\n");
        ass_library_done(lib);
        return 1;
    }

    ASS_Renderer *r = ass_renderer_init(lib);
    if (!r) {
        fprintf(stderr, "ass_renderer_init failed\n");
        ass_library_done(lib);
        return 1;
    }
    ass_set_frame_size(r, PREVIEW_W, PREVIEW_H);
    ass_set_storage_size(r, PREVIEW_W, PREVIEW_H);
    ass_set_fonts(r, NULL, "Noto Sans", ASS_FONTPROVIDER_NONE, NULL, 1);
    ass_set_contextual_wrap_enabled(r, 1);

    ASS_Track *track = ass_read_file(lib, "task_support/context_fixture.ass", NULL);
    if (!track || track->n_events != 1) {
        fprintf(stderr, "failed to read task_support/context_fixture.ass\n");
        if (track)
            ass_free_track(track);
        ass_renderer_done(r);
        ass_library_done(lib);
        return 1;
    }

    int changed = 0;
    ASS_Image *imgs = ass_render_frame(r, track, 1000, &changed);

    unsigned char *coverage = calloc((size_t) PREVIEW_W * PREVIEW_H, 1);
    if (!coverage) {
        ass_free_track(track);
        ass_renderer_done(r);
        ass_library_done(lib);
        return 1;
    }
    composite_coverage(imgs, coverage);

    unsigned long sum = 0;
    for (int i = 0; i < PREVIEW_W * PREVIEW_H; i++)
        sum += coverage[i];
    if (!sum) {
        fprintf(stderr, "preview frame has no coverage\n");
        free(coverage);
        ass_free_track(track);
        ass_renderer_done(r);
        ass_library_done(lib);
        return 1;
    }

    FILE *f = fopen(argv[1], "wb");
    if (!f) {
        fprintf(stderr, "cannot open output %s\n", argv[1]);
        free(coverage);
        ass_free_track(track);
        ass_renderer_done(r);
        ass_library_done(lib);
        return 1;
    }
    if (fprintf(f, "P5\n%d %d\n255\n", PREVIEW_W, PREVIEW_H) < 0 ||
        fwrite(coverage, 1, (size_t) PREVIEW_W * PREVIEW_H, f) !=
            (size_t) PREVIEW_W * PREVIEW_H) {
        fprintf(stderr, "failed writing PGM\n");
        fclose(f);
        free(coverage);
        ass_free_track(track);
        ass_renderer_done(r);
        ass_library_done(lib);
        return 1;
    }
    if (fclose(f) != 0) {
        fprintf(stderr, "failed closing PGM\n");
        free(coverage);
        ass_free_track(track);
        ass_renderer_done(r);
        ass_library_done(lib);
        return 1;
    }

    free(coverage);
    ass_free_track(track);
    ass_renderer_done(r);
    ass_library_done(lib);
    printf("CONTEXT_PREVIEW_OK %s coverage_sum=%lu\n", argv[1], sum);
    return 0;
}
