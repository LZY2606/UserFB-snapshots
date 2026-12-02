#include <assert.h>
#include <stdio.h>
#include "nanovg.h"

static int create(void *p) { (void)p; return 1; }
static int create_texture(void *p, int type, int w, int h, int flags, const unsigned char *data) {
    (void)p; (void)type; (void)w; (void)h; (void)flags; (void)data; return 1;
}
static int delete_texture(void *p, int image) { (void)p; (void)image; return 1; }
static void viewport(void *p, float w, float h, float ratio) { (void)p; (void)w; (void)h; (void)ratio; }
static void simple(void *p) { (void)p; }
static void fill(void *p, NVGpaint *paint, NVGcompositeOperationState op, NVGscissor *scissor,
                 float fringe, const float *bounds, const NVGpath *paths, int count) {
    (void)paint; (void)op;
    assert(count == 2 && paths[0].nfill >= 4 && paths[1].nfill >= 4);
    assert(fringe > 0 && bounds[0] == 0.f && bounds[2] == 10.f);
    assert(scissor->extent[0] == 4.f && scissor->extent[1] == 4.f);
    ++*(int *)p;
}

int main(void) {
    int seen = 0;
    NVGparams p = {0};
    p.userPtr = &seen;
    p.edgeAntiAlias = 1;
    p.renderCreate = create;
    p.renderCreateTexture = create_texture;
    p.renderDeleteTexture = delete_texture;
    p.renderViewport = viewport;
    p.renderFlush = simple;
    p.renderFill = fill;
    p.renderDelete = simple;
    NVGcontext *ctx = nvgCreateInternal(&p);
    assert(ctx);
    nvgBeginFrame(ctx, 16, 16, 1);
    nvgScissor(ctx, 1, 1, 8, 8);
    nvgBeginPath(ctx);
    nvgRect(ctx, 0, 0, 10, 10);
    nvgRect(ctx, 3, 3, 3, 3);
    nvgPathWinding(ctx, NVG_HOLE);
    nvgFill(ctx);
    nvgEndFrame(ctx);
    nvgDeleteInternal(ctx);
    assert(seen == 1);
    printf("BASELINE nanovg fill_calls=%d paths=2 clip_width=8\n", seen);
    return 0;
}
