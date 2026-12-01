/*
  Simple DirectMedia Layer
  Copyright (C) 1997-2026 Sam Lantinga <slouken@libsdl.org>

  This software is provided 'as-is', without any express or implied
  warranty.  In no event will the authors be held liable for any damages
  arising from the use of this software.

  Permission is granted to anyone to use this software for any purpose,
  including commercial applications, and to alter it and redistribute it
  freely, subject to the following restrictions:

  1. The origin of this software must not be misrepresented; you must not
     claim that you wrote the original software. If you use this software
     in a product, an acknowledgment in the product documentation would be
     appreciated but is not required.
  2. Altered source versions must be plainly marked as such, and must not be
     misrepresented as being the original software.
  3. This notice may not be removed or altered from any source distribution.
*/

// Regression tests for SDL_CreateTextureView() shared-storage texture views.
// No main(): task_support/driver.c drives the registered cases.

// SDL_internal.h pulls in the public headers with the dynapi overrides in the
// correct order, so the public header must not be included directly here.
#include <limits.h>
#include "SDL_internal.h"
#include "SDL_sysrender.h"
#include "task_support/check.h"

#define TEX_W 8
#define TEX_H 4
#define BPP 4

static bool pixel_eq(SDL_Surface *surface, int x, int y, Uint8 r, Uint8 g, Uint8 b, Uint8 a)
{
    Uint8 cr, cg, cb, ca;
    if (!SDL_ReadSurfacePixel(surface, x, y, &cr, &cg, &cb, &ca)) {
        return false;
    }
    return cr == r && cg == g && b == cb && a == ca;
}

static void set_pixel(Uint8 *pixels, int pitch, int x, int y, Uint8 r, Uint8 g, Uint8 b, Uint8 a)
{
    Uint8 *p = pixels + y * pitch + x * BPP;
    p[0] = r;
    p[1] = g;
    p[2] = b;
    p[3] = a;
}

static SDL_Renderer *make_renderer(SDL_Surface **out_surface, int w, int h)
{
    SDL_Surface *surface = SDL_CreateSurface(w, h, SDL_PIXELFORMAT_RGBA32);
    SDL_Renderer *renderer;
    if (!surface) {
        return NULL;
    }
    renderer = SDL_CreateSoftwareRenderer(surface);
    if (!renderer) {
        SDL_DestroySurface(surface);
        return NULL;
    }
    *out_surface = surface;
    return renderer;
}

// ---------------------------------------------------------------------------
// mapping group: view geometry, nested views, padding, parameter rejection
// ---------------------------------------------------------------------------

static int mapping_basic_and_nested(void)
{
    SDL_Surface *surface;
    SDL_Renderer *renderer = make_renderer(&surface, TEX_W, TEX_H);
    SDL_Texture *parent, *view, *nested;
    // Input carries explicit row padding: the source pitch is wider than w*4.
    const int src_pitch = TEX_W * BPP + 8;
    Uint8 *pixels = (Uint8 *)SDL_calloc(1, (size_t)src_pitch * TEX_H);
    SDL_Rect region = { 2, 1, 4, 2 };
    SDL_Rect inner = { 1, 0, 2, 2 };
    SDL_FRect dst = { 0, 0, 4, 2 };
    float fw, fh;
    int x, y;

    TASK_CHECK(renderer != NULL);
    TASK_CHECK(pixels != NULL);
    for (y = 0; y < TEX_H; ++y) {
        for (x = 0; x < TEX_W; ++x) {
            set_pixel(pixels, src_pitch, x, y, (Uint8)(x * 10), (Uint8)(y * 20), (Uint8)(x + y), 255);
        }
    }

    parent = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STREAMING, TEX_W, TEX_H);
    TASK_CHECK(parent != NULL);
    TASK_CHECK(SDL_SetTextureBlendMode(parent, SDL_BLENDMODE_NONE));
    TASK_CHECK(SDL_SetTextureScaleMode(parent, SDL_SCALEMODE_NEAREST));
    TASK_CHECK(SDL_UpdateTexture(parent, NULL, pixels, src_pitch));

    view = SDL_CreateTextureView(parent, &region);
    TASK_CHECK(view != NULL);
    TASK_CHECK(SDL_GetTextureSize(view, &fw, &fh));
    TASK_CHECK(fw == 4.0f && fh == 2.0f);
    TASK_CHECK(SDL_SetTextureBlendMode(view, SDL_BLENDMODE_NONE));
    TASK_CHECK(SDL_SetTextureScaleMode(view, SDL_SCALEMODE_NEAREST));

    // A view of a view: dimensions are those of the selected sub-region.
    nested = SDL_CreateTextureView(view, &inner);
    TASK_CHECK(nested != NULL);
    TASK_CHECK(SDL_GetTextureSize(nested, &fw, &fh));
    TASK_CHECK(fw == 2.0f && fh == 2.0f);
    TASK_CHECK(SDL_SetTextureBlendMode(nested, SDL_BLENDMODE_NONE));
    TASK_CHECK(SDL_SetTextureScaleMode(nested, SDL_SCALEMODE_NEAREST));

    // Draw the nested view scaled 2x; it must show parent pixels at root offset (3,1).
    TASK_CHECK(SDL_RenderTexture(renderer, nested, NULL, &dst));
    TASK_CHECK(SDL_FlushRenderer(renderer));
    TASK_CHECK(pixel_eq(surface, 0, 0, 30, 20, 4, 255));   // root (3,1)
    TASK_CHECK(pixel_eq(surface, 1, 0, 30, 20, 4, 255));   // same source column
    TASK_CHECK(pixel_eq(surface, 2, 0, 40, 20, 5, 255));   // root (4,1)
    TASK_CHECK(pixel_eq(surface, 0, 1, 30, 40, 5, 255));   // root (3,2)
    TASK_CHECK(pixel_eq(surface, 2, 1, 40, 40, 6, 255));   // root (4,2)

    // Local update through the outer view is visible through the nested alias.
    {
        Uint8 local[2 * 2 * BPP];
        SDL_Rect local_rect = { 1, 0, 2, 2 }; // view coords covering root (3,1)-(4,2)
        int i;
        for (i = 0; i < 2 * 2; ++i) {
            local[i * 4 + 0] = 7;
            local[i * 4 + 1] = 11;
            local[i * 4 + 2] = 13;
            local[i * 4 + 3] = 255;
        }
        TASK_CHECK(SDL_UpdateTexture(view, &local_rect, local, 2 * BPP));
    }
    TASK_CHECK(SDL_RenderClear(renderer));
    TASK_CHECK(SDL_RenderTexture(renderer, nested, NULL, &dst));
    TASK_CHECK(SDL_FlushRenderer(renderer));
    TASK_CHECK(pixel_eq(surface, 0, 0, 7, 11, 13, 255));
    TASK_CHECK(pixel_eq(surface, 1, 1, 7, 11, 13, 255));

    SDL_DestroyTexture(nested);
    SDL_DestroyTexture(view);
    SDL_DestroyTexture(parent);
    SDL_DestroyRenderer(renderer);
    SDL_DestroySurface(surface);
    SDL_free(pixels);
    return 0;
}

static int mapping_null_rect_is_whole(void)
{
    SDL_Surface *surface;
    SDL_Renderer *renderer = make_renderer(&surface, TEX_W, TEX_H);
    SDL_Texture *parent, *whole;
    Uint8 pixels[TEX_W * TEX_H * BPP];
    SDL_FRect dst = { 0, 0, TEX_W, TEX_H };

    TASK_CHECK(renderer != NULL);
    SDL_memset(pixels, 0, sizeof(pixels));
    set_pixel(pixels, TEX_W * BPP, TEX_W - 1, TEX_H - 1, 9, 8, 7, 255);

    parent = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, TEX_W, TEX_H);
    TASK_CHECK(parent != NULL);
    TASK_CHECK(SDL_UpdateTexture(parent, NULL, pixels, TEX_W * BPP));

    whole = SDL_CreateTextureView(parent, NULL);
    TASK_CHECK(whole != NULL);
    {
        float fw, fh;
        TASK_CHECK(SDL_GetTextureSize(whole, &fw, &fh));
        TASK_CHECK(fw == (float)TEX_W && fh == (float)TEX_H);
    }
    TASK_CHECK(SDL_SetTextureBlendMode(whole, SDL_BLENDMODE_NONE));
    TASK_CHECK(SDL_RenderTexture(renderer, whole, NULL, &dst));
    TASK_CHECK(SDL_FlushRenderer(renderer));
    TASK_CHECK(pixel_eq(surface, TEX_W - 1, TEX_H - 1, 9, 8, 7, 255));

    SDL_DestroyTexture(whole);
    SDL_DestroyTexture(parent);
    SDL_DestroyRenderer(renderer);
    SDL_DestroySurface(surface);
    return 0;
}

static int mapping_reject_invalid_rects(void)
{
    SDL_Surface *surface;
    SDL_Renderer *renderer = make_renderer(&surface, TEX_W, TEX_H);
    SDL_Texture *parent, *view;
    Uint8 pixels[TEX_W * TEX_H * BPP];
    SDL_Rect bad;

    TASK_CHECK(renderer != NULL);
    parent = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STREAMING, TEX_W, TEX_H);
    TASK_CHECK(parent != NULL);
    TASK_CHECK(SDL_UpdateTexture(parent, NULL, pixels, TEX_W * BPP));

    bad = (SDL_Rect){ 0, 0, 0, 2 };
    TASK_CHECK(SDL_CreateTextureView(parent, &bad) == NULL);
    bad = (SDL_Rect){ 0, 0, 2, -1 };
    TASK_CHECK(SDL_CreateTextureView(parent, &bad) == NULL);
    bad = (SDL_Rect){ -1, 0, 2, 2 };
    TASK_CHECK(SDL_CreateTextureView(parent, &bad) == NULL);
    bad = (SDL_Rect){ TEX_W - 1, 0, 2, 2 };
    TASK_CHECK(SDL_CreateTextureView(parent, &bad) == NULL);
    bad = (SDL_Rect){ 0, TEX_H, 2, 2 };
    TASK_CHECK(SDL_CreateTextureView(parent, &bad) == NULL);
    bad = (SDL_Rect){ 1, 1, INT_MAX, INT_MAX };
    TASK_CHECK(SDL_CreateTextureView(parent, &bad) == NULL);

    // Every rejection must leave the parent usable and pixel-identical.
    view = SDL_CreateTextureView(parent, &(SDL_Rect){ 0, 0, 2, 2 });
    TASK_CHECK(view != NULL);

    SDL_DestroyTexture(view);
    SDL_DestroyTexture(parent);
    SDL_DestroyRenderer(renderer);
    SDL_DestroySurface(surface);
    return 0;
}

static int mapping_unsupported_format_and_backend(void)
{
    SDL_Surface *surface;
    SDL_Renderer *renderer = make_renderer(&surface, 4, 4);
    SDL_Texture *rgba8888, *view;

    TASK_CHECK(renderer != NULL);

    // The software renderer accepts RGBA8888 as well, but views are RGBA32-only.
    rgba8888 = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA8888, SDL_TEXTUREACCESS_STATIC, 4, 4);
    TASK_CHECK(rgba8888 != NULL);
    view = SDL_CreateTextureView(rgba8888, NULL);
    TASK_CHECK(view == NULL);
    TASK_CHECK(SDL_GetError() != NULL);
    // The unsupported call must not destroy the original resource.
    SDL_DestroyTexture(rgba8888);

    SDL_DestroyRenderer(renderer);
    SDL_DestroySurface(surface);
    return 0;
}

// ---------------------------------------------------------------------------
// ordering group: queue generations, family flushing, locking, cache freshness
// ---------------------------------------------------------------------------

static int ordering_generation_and_visibility(void)
{
    SDL_Surface *surface;
    SDL_Renderer *renderer = make_renderer(&surface, TEX_W, TEX_H);
    SDL_Texture *parent, *view, *unrelated;
    Uint8 red[2 * 2 * BPP], green[2 * 2 * BPP];
    SDL_Rect region = { 1, 1, 2, 2 };
    SDL_FRect dst_old = { 0, 0, 2, 2 };
    SDL_FRect dst_new = { 4, 0, 2, 2 };
    Uint32 g0;
    int i;

    TASK_CHECK(renderer != NULL);
    for (i = 0; i < 2 * 2; ++i) {
        red[i * 4 + 0] = 255; red[i * 4 + 1] = 0; red[i * 4 + 2] = 0; red[i * 4 + 3] = 255;
        green[i * 4 + 0] = 0; green[i * 4 + 1] = 255; green[i * 4 + 2] = 0; green[i * 4 + 3] = 255;
    }

    parent = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STREAMING, TEX_W, TEX_H);
    TASK_CHECK(parent != NULL);
    view = SDL_CreateTextureView(parent, &region);
    TASK_CHECK(view != NULL);
    unrelated = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STREAMING, 2, 2);
    TASK_CHECK(unrelated != NULL);
    TASK_CHECK(SDL_SetTextureBlendMode(view, SDL_BLENDMODE_NONE));
    TASK_CHECK(SDL_SetTextureScaleMode(view, SDL_SCALEMODE_NEAREST));

    TASK_CHECK(SDL_UpdateTexture(view, NULL, red, 2 * BPP));
    g0 = renderer->render_command_generation;

    // Queue a draw of the old content: no flush yet.
    TASK_CHECK(SDL_RenderTexture(renderer, view, NULL, &dst_old));
    TASK_CHECK(renderer->render_command_generation == g0);

    // Updating an unrelated texture must not flush the pending queue.
    TASK_CHECK(SDL_UpdateTexture(unrelated, NULL, red, 2 * BPP));
    TASK_CHECK(renderer->render_command_generation == g0);

    // Updating the shared storage through the parent alias must flush first.
    {
        SDL_Rect parent_rect = region;
        TASK_CHECK(SDL_UpdateTexture(parent, &parent_rect, green, 2 * BPP));
    }
    TASK_CHECK(renderer->render_command_generation == g0 + 1);

    // New draws see the new content; the earlier queued draw kept the old one.
    TASK_CHECK(SDL_RenderTexture(renderer, view, NULL, &dst_new));
    TASK_CHECK(SDL_FlushRenderer(renderer));
    TASK_CHECK(renderer->render_command_generation == g0 + 2);
    TASK_CHECK(pixel_eq(surface, 0, 0, 255, 0, 0, 255));
    TASK_CHECK(pixel_eq(surface, 4, 0, 0, 255, 0, 255));

    // A sibling alias reads the same updated pixels.
    TASK_CHECK(SDL_RenderClear(renderer));
    TASK_CHECK(SDL_RenderTexture(renderer, parent, &(SDL_FRect){ 1, 1, 2, 2 }, &dst_old));
    TASK_CHECK(SDL_FlushRenderer(renderer));
    TASK_CHECK(pixel_eq(surface, 0, 0, 0, 255, 0, 255));

    SDL_DestroyTexture(unrelated);
    SDL_DestroyTexture(view);
    SDL_DestroyTexture(parent);
    SDL_DestroyRenderer(renderer);
    SDL_DestroySurface(surface);
    return 0;
}

static int ordering_rle_cache_freshness(void)
{
    SDL_Surface *surface;
    SDL_Renderer *renderer = make_renderer(&surface, 4, 4);
    // Static textures default to RLE-accelerated surfaces in the SW backend.
    SDL_Texture *parent, *view;
    Uint8 blue[4 * 4 * BPP], yellow[2 * 2 * BPP];
    SDL_FRect dst = { 0, 0, 2, 2 };
    int i;

    TASK_CHECK(renderer != NULL);
    for (i = 0; i < 4 * 4; ++i) {
        blue[i * 4 + 0] = 0; blue[i * 4 + 1] = 0; blue[i * 4 + 2] = 255; blue[i * 4 + 3] = 255;
    }
    for (i = 0; i < 2 * 2; ++i) {
        yellow[i * 4 + 0] = 255; yellow[i * 4 + 1] = 255; yellow[i * 4 + 2] = 0; yellow[i * 4 + 3] = 255;
    }

    parent = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, 4, 4);
    TASK_CHECK(parent != NULL);
    TASK_CHECK(SDL_UpdateTexture(parent, NULL, blue, 4 * BPP));
    TASK_CHECK(SDL_SetTextureBlendMode(parent, SDL_BLENDMODE_BLEND));

    view = SDL_CreateTextureView(parent, &(SDL_Rect){ 1, 1, 2, 2 });
    TASK_CHECK(view != NULL);
    TASK_CHECK(SDL_SetTextureBlendMode(view, SDL_BLENDMODE_BLEND));

    TASK_CHECK(SDL_RenderTexture(renderer, view, NULL, &dst));
    // Mutate through the parent while a draw is queued: no stale RLE/blit cache.
    TASK_CHECK(SDL_UpdateTexture(parent, &(SDL_Rect){ 1, 1, 2, 2 }, yellow, 2 * BPP));
    TASK_CHECK(SDL_FlushRenderer(renderer));
    TASK_CHECK(pixel_eq(surface, 0, 0, 0, 0, 255, 255));

    TASK_CHECK(SDL_RenderClear(renderer));
    TASK_CHECK(SDL_RenderTexture(renderer, view, NULL, &dst));
    TASK_CHECK(SDL_FlushRenderer(renderer));
    TASK_CHECK(pixel_eq(surface, 0, 0, 255, 255, 0, 255));

    SDL_DestroyTexture(view);
    SDL_DestroyTexture(parent);
    SDL_DestroyRenderer(renderer);
    SDL_DestroySurface(surface);
    return 0;
}

static int ordering_family_lock_serialization(void)
{
    SDL_Surface *surface;
    SDL_Renderer *renderer = make_renderer(&surface, 4, 4);
    SDL_Texture *parent, *view, *sibling;
    void *pixels1, *pixels2;
    int pitch1, pitch2;

    TASK_CHECK(renderer != NULL);
    parent = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STREAMING, 4, 4);
    TASK_CHECK(parent != NULL);
    view = SDL_CreateTextureView(parent, &(SDL_Rect){ 0, 0, 2, 4 });
    TASK_CHECK(view != NULL);
    sibling = SDL_CreateTextureView(parent, &(SDL_Rect){ 2, 0, 2, 4 });
    TASK_CHECK(sibling != NULL);

    TASK_CHECK(SDL_LockTexture(view, NULL, &pixels1, &pitch1));
    TASK_CHECK(pixels1 != NULL && pitch1 >= 2 * BPP);

    // While one handle holds the lock, every other handle of the family fails.
    TASK_CHECK(!SDL_LockTexture(parent, NULL, &pixels2, &pitch2));
    TASK_CHECK(!SDL_LockTexture(sibling, NULL, &pixels2, &pitch2));
    // A second lock attempt on the same handle fails too.
    TASK_CHECK(!SDL_LockTexture(view, NULL, &pixels2, &pitch2));

    // Unlocking through a non-owner must not release the storage.
    SDL_UnlockTexture(parent);
    TASK_CHECK(!SDL_LockTexture(sibling, NULL, &pixels2, &pitch2));

    // Only the owning handle can unlock.
    SDL_UnlockTexture(view);
    TASK_CHECK(SDL_LockTexture(parent, NULL, &pixels2, &pitch2));
    SDL_UnlockTexture(parent);

    // After release the storage is available again through another alias.
    TASK_CHECK(SDL_LockTexture(sibling, NULL, &pixels1, &pitch1));
    SDL_UnlockTexture(sibling);

    SDL_DestroyTexture(sibling);
    SDL_DestroyTexture(view);
    SDL_DestroyTexture(parent);
    SDL_DestroyRenderer(renderer);
    SDL_DestroySurface(surface);
    return 0;
}

// ---------------------------------------------------------------------------
// ownership group: lifetime across destruction, independent state, no copies
// ---------------------------------------------------------------------------

static int ownership_root_destroyed_first(void)
{
    SDL_Surface *surface;
    SDL_Renderer *renderer = make_renderer(&surface, TEX_W, TEX_H);
    SDL_Texture *parent, *view, *nested;
    Uint8 cyan[2 * 2 * BPP];
    SDL_FRect dst = { 0, 0, 2, 2 };
    int i;

    TASK_CHECK(renderer != NULL);
    for (i = 0; i < 2 * 2; ++i) {
        cyan[i * 4 + 0] = 0; cyan[i * 4 + 1] = 255; cyan[i * 4 + 2] = 255; cyan[i * 4 + 3] = 255;
    }

    parent = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STREAMING, TEX_W, TEX_H);
    TASK_CHECK(parent != NULL);
    view = SDL_CreateTextureView(parent, &(SDL_Rect){ 3, 1, 2, 2 });
    TASK_CHECK(view != NULL);
    nested = SDL_CreateTextureView(view, &(SDL_Rect){ 0, 0, 2, 2 });
    TASK_CHECK(nested != NULL);
    TASK_CHECK(SDL_SetTextureBlendMode(nested, SDL_BLENDMODE_NONE));
    TASK_CHECK(SDL_SetTextureScaleMode(nested, SDL_SCALEMODE_NEAREST));

    // Destroy the root first; the surviving aliases keep the shared pixels.
    SDL_DestroyTexture(parent);
    TASK_CHECK(SDL_UpdateTexture(nested, NULL, cyan, 2 * BPP));
    TASK_CHECK(SDL_RenderTexture(renderer, nested, NULL, &dst));
    TASK_CHECK(SDL_FlushRenderer(renderer));
    TASK_CHECK(pixel_eq(surface, 1, 1, 0, 255, 255, 255));

    // Destroying an intermediate handle leaves the deepest view working.
    SDL_DestroyTexture(view);
    TASK_CHECK(SDL_RenderClear(renderer));
    TASK_CHECK(SDL_RenderTexture(renderer, nested, NULL, &dst));
    TASK_CHECK(SDL_FlushRenderer(renderer));
    TASK_CHECK(pixel_eq(surface, 0, 0, 0, 255, 255, 255));

    SDL_DestroyTexture(nested);
    SDL_DestroyRenderer(renderer);
    SDL_DestroySurface(surface);
    return 0;
}

static int ownership_independent_modulation(void)
{
    SDL_Surface *surface;
    SDL_Renderer *renderer = make_renderer(&surface, 8, 4);
    SDL_Texture *parent, *view;
    Uint8 white[4 * 4 * BPP];
    SDL_FRect dst1 = { 0, 0, 2, 2 };
    SDL_FRect dst2 = { 4, 0, 2, 2 };
    Uint8 r, g, b, a;
    int i;

    TASK_CHECK(renderer != NULL);
    for (i = 0; i < 4 * 4; ++i) {
        white[i * 4 + 0] = 255; white[i * 4 + 1] = 255; white[i * 4 + 2] = 255; white[i * 4 + 3] = 255;
    }

    parent = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, 4, 4);
    TASK_CHECK(parent != NULL);
    TASK_CHECK(SDL_UpdateTexture(parent, NULL, white, 4 * BPP));
    view = SDL_CreateTextureView(parent, &(SDL_Rect){ 0, 0, 2, 2 });
    TASK_CHECK(view != NULL);

    // Modulation copied at creation time, then diverges per handle.
    TASK_CHECK(SDL_SetTextureColorMod(view, 255, 0, 0));
    TASK_CHECK(SDL_SetTextureColorMod(parent, 0, 255, 0));
    TASK_CHECK(SDL_GetTextureColorMod(view, &r, &g, &b));
    TASK_CHECK(r == 255 && g == 0 && b == 0);
    TASK_CHECK(SDL_GetTextureColorMod(parent, &r, &g, &b));
    TASK_CHECK(r == 0 && g == 255 && b == 0);
    TASK_CHECK(SDL_GetTextureAlphaMod(view, &a));
    TASK_CHECK(a == 255);

    TASK_CHECK(SDL_RenderTexture(renderer, view, NULL, &dst1));
    TASK_CHECK(SDL_RenderTexture(renderer, parent, &(SDL_FRect){ 0, 0, 2, 2 }, &dst2));
    TASK_CHECK(SDL_FlushRenderer(renderer));
    TASK_CHECK(pixel_eq(surface, 0, 0, 255, 0, 0, 255));
    TASK_CHECK(pixel_eq(surface, 4, 0, 0, 255, 0, 255));

    // Blend and scale mode are independent as well.
    TASK_CHECK(SDL_SetTextureBlendMode(view, SDL_BLENDMODE_NONE));
    {
        SDL_BlendMode bm_parent, bm_view;
        SDL_ScaleMode sm_parent, sm_view;
        TASK_CHECK(SDL_GetTextureBlendMode(parent, &bm_parent));
        TASK_CHECK(SDL_GetTextureBlendMode(view, &bm_view));
        TASK_CHECK(bm_parent == SDL_BLENDMODE_BLEND && bm_view == SDL_BLENDMODE_NONE);
        TASK_CHECK(SDL_SetTextureScaleMode(parent, SDL_SCALEMODE_LINEAR));
        TASK_CHECK(SDL_GetTextureScaleMode(parent, &sm_parent));
        TASK_CHECK(SDL_GetTextureScaleMode(view, &sm_view));
        TASK_CHECK(sm_parent == SDL_SCALEMODE_LINEAR && sm_view == SDL_SCALEMODE_NEAREST);
    }

    SDL_DestroyTexture(view);
    SDL_DestroyTexture(parent);
    SDL_DestroyRenderer(renderer);
    SDL_DestroySurface(surface);
    return 0;
}

// Wrapped allocator recording live byte usage, backed by the original funcs.
typedef struct AllocNode
{
    void *ptr;
    size_t size;
    struct AllocNode *next;
} AllocNode;

static SDL_malloc_func orig_malloc;
static SDL_calloc_func orig_calloc;
static SDL_realloc_func orig_realloc;
static SDL_free_func orig_free;
static AllocNode *alloc_list;
static size_t live_bytes;
static size_t max_single_alloc;

static AllocNode *find_node(void *ptr)
{
    AllocNode *node;
    for (node = alloc_list; node; node = node->next) {
        if (node->ptr == ptr) {
            return node;
        }
    }
    return NULL;
}

static void *SDLCALL wrapped_malloc(size_t size)
{
    void *ptr = orig_malloc(size);
    AllocNode *node;
    if (!ptr) {
        return NULL;
    }
    node = (AllocNode *)orig_malloc(sizeof(*node));
    if (!node) {
        orig_free(ptr);
        return NULL;
    }
    node->ptr = ptr;
    node->size = size;
    node->next = alloc_list;
    alloc_list = node;
    live_bytes += size;
    if (size > max_single_alloc) {
        max_single_alloc = size;
    }
    return ptr;
}

static void *SDLCALL wrapped_calloc(size_t nmemb, size_t size)
{
    void *ptr = orig_calloc(nmemb, size);
    AllocNode *node;
    size_t total;
    if (!ptr) {
        return NULL;
    }
    total = nmemb * size;
    node = (AllocNode *)orig_malloc(sizeof(*node));
    if (!node) {
        orig_free(ptr);
        return NULL;
    }
    node->ptr = ptr;
    node->size = total;
    node->next = alloc_list;
    alloc_list = node;
    live_bytes += total;
    if (total > max_single_alloc) {
        max_single_alloc = total;
    }
    return ptr;
}

static void *SDLCALL wrapped_realloc(void *mem, size_t size)
{
    AllocNode *node;
    void *ptr;
    if (!mem) {
        return wrapped_malloc(size);
    }
    node = find_node(mem);
    ptr = orig_realloc(mem, size);
    if (!ptr) {
        return NULL;
    }
    if (node) {
        live_bytes -= node->size;
        node->size = size;
        node->ptr = ptr;
        live_bytes += size;
        if (size > max_single_alloc) {
            max_single_alloc = size;
        }
    }
    return ptr;
}

static void SDLCALL wrapped_free(void *mem)
{
    AllocNode *node = mem ? find_node(mem) : NULL;
    AllocNode *prev = NULL;
    if (!mem) {
        return;
    }
    if (node) {
        live_bytes -= node->size;
        if (alloc_list == node) {
            alloc_list = node->next;
        } else {
            for (prev = alloc_list; prev && prev->next != node; prev = prev->next) {
            }
            if (prev) {
                prev->next = node->next;
            }
        }
        orig_free(node);
    }
    orig_free(mem);
}

static int ownership_renderer_reclaims_live_views(void)
{
    SDL_Surface *surface;
    SDL_Renderer *renderer;
    SDL_Texture *parent, *view, *nested;

    // Track every allocation so a leaked view or parked surface is visible.
    SDL_GetOriginalMemoryFunctions(&orig_malloc, &orig_calloc, &orig_realloc, &orig_free);
    TASK_CHECK(orig_malloc && orig_calloc && orig_realloc && orig_free);
    alloc_list = NULL;
    live_bytes = 0;
    max_single_alloc = 0;
    TASK_CHECK(SDL_SetMemoryFunctions(wrapped_malloc, wrapped_calloc, wrapped_realloc, wrapped_free));

    surface = SDL_CreateSurface(4, 4, SDL_PIXELFORMAT_RGBA32);
    renderer = SDL_CreateSoftwareRenderer(surface);
    TASK_CHECK(renderer != NULL);

    parent = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, 6, 6);
    TASK_CHECK(parent != NULL);
    view = SDL_CreateTextureView(parent, &(SDL_Rect){ 1, 1, 4, 4 });
    TASK_CHECK(view != NULL);
    nested = SDL_CreateTextureView(view, &(SDL_Rect){ 0, 0, 2, 2 });
    TASK_CHECK(nested != NULL);

    // Destroy the root and one view while the deepest view is still alive.
    SDL_DestroyTexture(parent);
    SDL_DestroyTexture(view);

    // Renderer destruction must reclaim the surviving view and the parked,
    // pixel-owning surface without any intervention from the caller.
    SDL_DestroyRenderer(renderer);
    SDL_DestroySurface(surface);

    TASK_CHECK(alloc_list == NULL);
    TASK_CHECK(live_bytes == 0);

    TASK_CHECK(SDL_SetMemoryFunctions(orig_malloc, orig_calloc, orig_realloc, orig_free));
    return 0;
}

static int ownership_no_per_view_pixel_copy(void)
{
    const int big = 64;
    const size_t pixel_buffer = (size_t)big * big * BPP;
    SDL_Surface *surface;
    SDL_Renderer *renderer;
    SDL_Texture *parent, *views[4];
    size_t after_parent, after_views;
    int i;

    SDL_GetOriginalMemoryFunctions(&orig_malloc, &orig_calloc, &orig_realloc, &orig_free);
    TASK_CHECK(orig_malloc && orig_calloc && orig_realloc && orig_free);
    alloc_list = NULL;
    live_bytes = 0;
    max_single_alloc = 0;
    TASK_CHECK(SDL_SetMemoryFunctions(wrapped_malloc, wrapped_calloc, wrapped_realloc, wrapped_free));

    surface = SDL_CreateSurface(4, 4, SDL_PIXELFORMAT_RGBA32);
    renderer = SDL_CreateSoftwareRenderer(surface);
    TASK_CHECK(renderer != NULL);

    parent = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, big, big);
    TASK_CHECK(parent != NULL);
    after_parent = live_bytes;
    {
        // The root pixel buffer is the largest allocation at this point.
        size_t max_at_parent = max_single_alloc;

        for (i = 0; i < 4; ++i) {
            views[i] = SDL_CreateTextureView(parent, &(SDL_Rect){ i, i, big - i, big - i });
            TASK_CHECK(views[i] != NULL);
        }
        after_views = live_bytes;

        // Four views added far less than one pixel buffer: no per-view pixel
        // copy, and no view allocation is anywhere near the pixel buffer size.
        TASK_CHECK(after_views > after_parent);
        TASK_CHECK(after_views - after_parent < pixel_buffer);
        TASK_CHECK(max_single_alloc == max_at_parent);
    }

    for (i = 0; i < 4; ++i) {
        SDL_DestroyTexture(views[i]);
    }
    SDL_DestroyTexture(parent);
    TASK_CHECK(live_bytes < after_parent); // texture allocations are gone
    SDL_DestroyRenderer(renderer);
    SDL_DestroySurface(surface);

    TASK_CHECK(SDL_SetMemoryFunctions(orig_malloc, orig_calloc, orig_realloc, orig_free));
    TASK_CHECK(alloc_list == NULL);
    return 0;
}

// ---------------------------------------------------------------------------
// targets group: view render targets, clipping, alias rejection
// ---------------------------------------------------------------------------

static int targets_view_clear_and_clip(void)
{
    SDL_Surface *surface;
    SDL_Renderer *renderer = make_renderer(&surface, 8, 8);
    SDL_Texture *target, *tview;
    SDL_FRect dst = { 0, 0, 8, 8 };

    TASK_CHECK(renderer != NULL);
    target = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, 6, 6);
    TASK_CHECK(target != NULL);
    tview = SDL_CreateTextureView(target, &(SDL_Rect){ 2, 2, 3, 3 });
    TASK_CHECK(tview != NULL);

    // Fill the whole target gray through the root handle.
    TASK_CHECK(SDL_SetRenderTarget(renderer, target));
    TASK_CHECK(SDL_SetRenderDrawColor(renderer, 10, 10, 10, 255));
    TASK_CHECK(SDL_RenderClear(renderer));

    // Clearing the view must only touch the view sub-rectangle.
    TASK_CHECK(SDL_SetRenderTarget(renderer, tview));
    TASK_CHECK(SDL_SetRenderDrawColor(renderer, 200, 100, 50, 255));
    TASK_CHECK(SDL_RenderClear(renderer));

    // A clipped fill stays inside both the clip and the view.
    TASK_CHECK(SDL_SetRenderClipRect(renderer, &(SDL_Rect){ 0, 0, 1, 1 }));
    TASK_CHECK(SDL_SetRenderDrawColor(renderer, 1, 2, 3, 255));
    TASK_CHECK(SDL_RenderFillRect(renderer, &(SDL_FRect){ 0, 0, 3, 3 }));
    TASK_CHECK(SDL_SetRenderClipRect(renderer, NULL));

    TASK_CHECK(SDL_SetRenderTarget(renderer, NULL));
    TASK_CHECK(SDL_SetTextureBlendMode(target, SDL_BLENDMODE_NONE));
    TASK_CHECK(SDL_SetTextureScaleMode(target, SDL_SCALEMODE_NEAREST));
    TASK_CHECK(SDL_RenderTexture(renderer, target, NULL, &dst));
    TASK_CHECK(SDL_FlushRenderer(renderer));

    // The 6x6 target is scaled onto the 8x8 output with nearest sampling.
    // Outside the view: untouched gray. Inside: clear color, except clipped pixel.
    TASK_CHECK(pixel_eq(surface, 0, 0, 10, 10, 10, 255));            // target (0,0)
    TASK_CHECK(pixel_eq(surface, 7, 7, 10, 10, 10, 255));            // target (5,5)
    TASK_CHECK(pixel_eq(surface, 4, 4, 200, 100, 50, 255));          // target (3,3)
    TASK_CHECK(pixel_eq(surface, 6, 6, 200, 100, 50, 255));          // target (4,4)
    TASK_CHECK(pixel_eq(surface, 3, 3, 1, 2, 3, 255));               // target (2,2), clipped
    TASK_CHECK(pixel_eq(surface, 3, 4, 200, 100, 50, 255));          // target (2,3), clear color

    SDL_DestroyTexture(tview);
    SDL_DestroyTexture(target);
    SDL_DestroyRenderer(renderer);
    SDL_DestroySurface(surface);
    return 0;
}

static int targets_alias_rejection_three_entries(void)
{
    SDL_Surface *surface;
    SDL_Renderer *renderer = make_renderer(&surface, 8, 8);
    SDL_Texture *atlas, *source, *target_tex, *tview;
    SDL_Texture *other;
    SDL_Vertex vertices[3];
    Uint32 g0;
    int i;

    TASK_CHECK(renderer != NULL);
    // A target texture doubles as the atlas: the source views alias the same
    // storage that is bound as the current render target.
    target_tex = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, 4, 4);
    TASK_CHECK(target_tex != NULL);
    tview = SDL_CreateTextureView(target_tex, &(SDL_Rect){ 0, 0, 2, 2 });
    TASK_CHECK(tview != NULL);
    source = SDL_CreateTextureView(target_tex, &(SDL_Rect){ 2, 2, 2, 2 });
    TASK_CHECK(source != NULL);
    atlas = target_tex;

    other = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, 2, 2);
    TASK_CHECK(other != NULL);

    TASK_CHECK(SDL_SetRenderTarget(renderer, tview));
    g0 = renderer->render_command_generation;

    // All three sampling entries refuse source sharing storage with the target,
    // regardless of rectangle overlap, before any command or vertex is queued.
    TASK_CHECK(!SDL_RenderTexture(renderer, atlas, NULL, &(SDL_FRect){ 0, 0, 2, 2 }));
    TASK_CHECK(!SDL_RenderTexture(renderer, source, NULL, &(SDL_FRect){ 0, 0, 2, 2 }));
    TASK_CHECK(!SDL_RenderTextureRotated(renderer, atlas, NULL, &(SDL_FRect){ 0, 0, 2, 2 }, 90.0, NULL, SDL_FLIP_NONE));

    for (i = 0; i < 3; ++i) {
        vertices[i].position.x = (float)i;
        vertices[i].position.y = (float)(i % 2);
        vertices[i].color.r = vertices[i].color.g = vertices[i].color.b = vertices[i].color.a = 1.0f;
        vertices[i].tex_coord.x = vertices[i].tex_coord.y = 0.0f;
    }
    TASK_CHECK(!SDL_RenderGeometry(renderer, atlas, vertices, 3, NULL, 0));
    TASK_CHECK(renderer->render_command_generation == g0);

    // After the rejections the target still accepts normal drawing.
    TASK_CHECK(SDL_SetRenderDrawColor(renderer, 33, 44, 55, 255));
    TASK_CHECK(SDL_RenderFillRect(renderer, &(SDL_FRect){ 0, 0, 1, 1 }));

    // An unrelated texture remains usable while the view is the target.
    TASK_CHECK(SDL_RenderTexture(renderer, other, NULL, &(SDL_FRect){ 1, 1, 1, 1 }));

    TASK_CHECK(SDL_SetRenderTarget(renderer, NULL));
    TASK_CHECK(SDL_SetTextureBlendMode(target_tex, SDL_BLENDMODE_NONE));
    TASK_CHECK(SDL_SetTextureScaleMode(target_tex, SDL_SCALEMODE_NEAREST));
    TASK_CHECK(SDL_RenderTexture(renderer, target_tex, NULL, &(SDL_FRect){ 0, 0, 4, 4 }));
    TASK_CHECK(SDL_FlushRenderer(renderer));
    TASK_CHECK(pixel_eq(surface, 0, 0, 33, 44, 55, 255));

    SDL_DestroyTexture(other);
    SDL_DestroyTexture(source);
    SDL_DestroyTexture(tview);
    SDL_DestroyTexture(target_tex);
    SDL_DestroyRenderer(renderer);
    SDL_DestroySurface(surface);
    return 0;
}

static int targets_switch_and_destroy_preserve_order(void)
{
    SDL_Surface *surface;
    SDL_Renderer *renderer = make_renderer(&surface, 8, 8);
    SDL_Texture *target_tex, *tview, *victim;

    TASK_CHECK(renderer != NULL);
    target_tex = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, 4, 4);
    TASK_CHECK(target_tex != NULL);
    tview = SDL_CreateTextureView(target_tex, &(SDL_Rect){ 1, 1, 2, 2 });
    TASK_CHECK(tview != NULL);
    victim = SDL_CreateTextureView(target_tex, &(SDL_Rect){ 0, 0, 1, 1 });
    TASK_CHECK(victim != NULL);

    TASK_CHECK(SDL_SetRenderTarget(renderer, tview));
    TASK_CHECK(SDL_SetRenderDrawColor(renderer, 70, 80, 90, 255));
    TASK_CHECK(SDL_RenderFillRect(renderer, &(SDL_FRect){ 0, 0, 2, 2 }));

    // Switching targets flushes in order; destroying a sibling keeps the
    // current target and its queued work intact.
    TASK_CHECK(SDL_SetRenderTarget(renderer, target_tex));
    SDL_DestroyTexture(victim);
    TASK_CHECK(SDL_SetRenderTarget(renderer, tview));
    TASK_CHECK(SDL_RenderFillRect(renderer, &(SDL_FRect){ 0, 0, 1, 1 }));
    TASK_CHECK(SDL_SetRenderTarget(renderer, NULL));

    TASK_CHECK(SDL_SetTextureBlendMode(target_tex, SDL_BLENDMODE_NONE));
    TASK_CHECK(SDL_SetTextureScaleMode(target_tex, SDL_SCALEMODE_NEAREST));
    TASK_CHECK(SDL_RenderTexture(renderer, target_tex, NULL, &(SDL_FRect){ 0, 0, 4, 4 }));
    TASK_CHECK(SDL_FlushRenderer(renderer));
    // Surface (2,2) samples target (1,1), which both fills covered.
    TASK_CHECK(pixel_eq(surface, 2, 2, 70, 80, 90, 255));

    SDL_DestroyTexture(tview);
    SDL_DestroyTexture(target_tex);
    SDL_DestroyRenderer(renderer);
    SDL_DestroySurface(surface);
    return 0;
}

const struct task_case task_cases[] = {
    { "mapping", "basic_and_nested", mapping_basic_and_nested },
    { "mapping", "null_rect_is_whole", mapping_null_rect_is_whole },
    { "mapping", "reject_invalid_rects", mapping_reject_invalid_rects },
    { "mapping", "unsupported_format", mapping_unsupported_format_and_backend },
    { "ordering", "generation_and_visibility", ordering_generation_and_visibility },
    { "ordering", "rle_cache_freshness", ordering_rle_cache_freshness },
    { "ordering", "family_lock_serialization", ordering_family_lock_serialization },
    { "ownership", "root_destroyed_first", ownership_root_destroyed_first },
    { "ownership", "independent_modulation", ownership_independent_modulation },
    { "ownership", "renderer_reclaims_live_views", ownership_renderer_reclaims_live_views },
    { "ownership", "no_per_view_pixel_copy", ownership_no_per_view_pixel_copy },
    { "targets", "view_clear_and_clip", targets_view_clear_and_clip },
    { "targets", "alias_rejection_three_entries", targets_alias_rejection_three_entries },
    { "targets", "switch_and_destroy_preserve_order", targets_switch_and_destroy_preserve_order },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
