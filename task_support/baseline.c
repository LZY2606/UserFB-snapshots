#include <stdlib.h>
#include <assert.h>
#include <stdio.h>
#define FONTSTASH_IMPLEMENTATION
#include "fontstash.h"

struct trace {
    int uploads;
    int draws;
    int vertices;
};

static void upload(void *data, int *rect, const unsigned char *pixels) {
    struct trace *t = data;
    assert(rect[0] < rect[2] && rect[1] < rect[3] && pixels != NULL);
    t->uploads++;
}

static void draw(void *data, const float *verts, const float *uv,
                 const unsigned int *colors, int count) {
    struct trace *t = data;
    assert(t->uploads >= 1 && verts && uv && colors && count > 0);
    t->draws++;
    t->vertices += count;
}

int main(void) {
    struct trace t = {0};
    FONSparams p = {0};
    p.width = p.height = 128;
    p.flags = FONS_ZERO_TOPLEFT;
    p.userPtr = &t;
    p.renderUpdate = upload;
    p.renderDraw = draw;
    FONScontext *fs = fonsCreateInternal(&p);
    assert(fs);
    int id = fonsAddFont(fs, "test", "example/DroidSerif-Regular.ttf");
    assert(id != FONS_INVALID);
    fonsSetFont(fs, id);
    fonsSetSize(fs, 20);
    assert(fonsDrawText(fs, 0, 20, "AB", NULL) > 0);
    assert(t.uploads == 1 && t.draws == 1 && t.vertices == 12);
    fonsDeleteInternal(fs);
    puts("FONTSTASH_BASELINE upload-before-draw");
    return 0;
}
