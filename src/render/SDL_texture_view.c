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
#include "SDL_internal.h"

#include <limits.h>

// Texture views: multiple SDL_Texture handles sharing one pixel storage.
//
// Currently only the software renderer and SDL_PIXELFORMAT_RGBA32 are
// supported. A view owns a driver surface whose pixel pointer aliases a
// sub-rectangle of another texture's surface, without any pixel copy.

#include "SDL_sysrender.h"
#include "../video/SDL_RLEaccel_c.h"
#include "../video/SDL_pixels_c.h"
#include "../video/SDL_surface_c.h"

// Return the half-open rectangle of the original root texture covered by this
// handle, in root pixel coordinates. A non-view covers its whole texture.
void SDL_GetTextureViewRootRect(SDL_Texture *texture, SDL_Rect *rect)
{
    if (texture->shared) {
        *rect = texture->view_rect;
    } else {
        rect->x = 0;
        rect->y = 0;
        rect->w = texture->w;
        rect->h = texture->h;
    }
}

// True when both handles read and write the same pixel storage.
bool SDL_TexturesShareStorage(SDL_Texture *a, SDL_Texture *b)
{
    if (a == b) {
        return true;
    }
    if (!a || !b) {
        return false;
    }
    if (a->shared && b->shared) {
        return a->shared == b->shared;
    }
    return false;
}

// True when the storage backing this texture is locked through a handle other
// than 'except', which may be NULL to match any holding handle.
bool SDL_TextureStorageLocked(SDL_Texture *texture, SDL_Texture *except)
{
    if (texture->shared) {
        SDL_Texture *owner = texture->shared->lock_owner;
        return owner != NULL && owner != except;
    }
    return false;
}

// Flush the render queue if any queued command samples this shared storage.
// Returns true when it is safe to mutate the pixels, false on a flush error.
bool SDL_FlushRenderCommandsIfSharedStorageNeeded(SDL_Texture *texture)
{
    SDL_Renderer *renderer = texture->renderer;

    if (!texture->shared) {
        if (texture->last_command_generation == renderer->render_command_generation) {
            return SDL_FlushRenderer(renderer);
        }
        return true;
    }

    // Queued draw commands may reference any alias of the family, so check
    // every live handle before touching the shared pixels.
    for (SDL_Texture *t = renderer->textures; t; t = t->next) {
        if (t->shared == texture->shared &&
            t->last_command_generation == renderer->render_command_generation) {
            return SDL_FlushRenderer(renderer);
        }
    }
    return true;
}

// Drop every cached blit mapping and RLE encoding of a shared family. The
// caches key off per-handle modulation/blend state, while the pixels are
// shared, so a stale mapping could otherwise sample outdated content.
void SDL_InvalidateTextureStorageCaches(SDL_Texture *texture)
{
    if (!texture->shared) {
        return;
    }

    SDL_Renderer *renderer = texture->renderer;
    for (SDL_Texture *t = renderer->textures; t; t = t->next) {
        SDL_Surface *surface;

        if (t->shared != texture->shared) {
            continue;
        }

        surface = (SDL_Surface *)t->internal;
        if (!surface) {
            continue;
        }
#ifdef SDL_HAVE_RLE
        if (surface->internal_flags & SDL_INTERNAL_SURFACE_RLEACCEL) {
            SDL_UnRLESurface(surface);
        }
#endif
        SDL_InvalidateMap(&surface->map);
    }
}

static bool TextureViewSupported(SDL_Renderer *renderer, SDL_Texture *parent)
{
    if (!renderer->software) {
        SDL_SetError("SDL_CreateTextureView() is only supported by the software renderer");
        return false;
    }
    if (parent->format != SDL_PIXELFORMAT_RGBA32) {
        return SDL_SetError("SDL_CreateTextureView() is only supported for SDL_PIXELFORMAT_RGBA32");
    }
    if (parent->native || parent->yuv || parent->palette_surface) {
        return SDL_SetError("SDL_CreateTextureView() is not supported for converted textures");
    }
    return true;
}

SDL_Texture *SDL_CreateTextureView(SDL_Texture *parent, const SDL_Rect *rect)
{
    SDL_Renderer *renderer;
    SDL_Texture *view;
    SDL_Surface *parent_surface;
    SDL_Surface *view_surface;
    SDL_Rect region;
    SDL_Rect parent_rect;
    size_t row_bytes, pixel_bytes, offset, pixel_address;
    int bpp;

    if (!SDL_ObjectValid(parent, SDL_OBJECT_TYPE_TEXTURE)) {
        SDL_InvalidParamError("parent");
        return NULL;
    }

    renderer = parent->renderer;
    if (!TextureViewSupported(renderer, parent)) {
        return NULL;
    }

    parent_surface = (SDL_Surface *)parent->internal;
    if (!parent_surface) {
        SDL_SetError("SDL_CreateTextureView(): parent texture has no pixel storage");
        return NULL;
    }

    region.x = 0;
    region.y = 0;
    region.w = parent->w;
    region.h = parent->h;
    if (rect) {
        region = *rect;
    }

    // Reject everything before allocating or changing any state.
    if (region.w <= 0 || region.h <= 0) {
        SDL_InvalidParamError("rect");
        return NULL;
    }
    if (region.x < 0 || region.y < 0) {
        SDL_InvalidParamError("rect");
        return NULL;
    }
    if (region.x > parent->w - region.w || region.y > parent->h - region.h) {
        SDL_SetError("SDL_CreateTextureView(): rectangle extends outside the parent texture");
        return NULL;
    }

    bpp = SDL_BYTESPERPIXEL(parent->format);

    // The view surface borrows the parent pixels; verify every offset step
    // against size_t overflow before aliasing the buffer.
    if (!SDL_size_mul_check_overflow((size_t)region.y, (size_t)parent_surface->pitch, &row_bytes) ||
        !SDL_size_mul_check_overflow((size_t)region.x, (size_t)bpp, &pixel_bytes) ||
        !SDL_size_add_check_overflow(row_bytes, pixel_bytes, &offset) ||
        !SDL_size_add_check_overflow((size_t)parent_surface->pixels, offset, &pixel_address)) {
        SDL_SetError("SDL_CreateTextureView(): pixel offset overflow");
        return NULL;
    }

    // Bookkeeping rectangle in original root coordinates; the surface itself
    // only needs the parent-relative offset computed above.
    SDL_GetTextureViewRootRect(parent, &parent_rect);
    {
        size_t root_x, root_y;
        if (!SDL_size_add_check_overflow((size_t)parent_rect.x, (size_t)region.x, &root_x) ||
            !SDL_size_add_check_overflow((size_t)parent_rect.y, (size_t)region.y, &root_y) ||
            root_x > (size_t)INT_MAX || root_y > (size_t)INT_MAX) {
            SDL_SetError("SDL_CreateTextureView(): rectangle overflow");
            return NULL;
        }
        parent_rect.x = (int)root_x;
        parent_rect.y = (int)root_y;
        parent_rect.w = region.w;
        parent_rect.h = region.h;
    }

    // All parameter validation above happens before any state change. Shared
    // storage must never keep an RLE encoding: it replaces the pixel pointer
    // with an encoded copy and would hide sibling writes. Disabling it on the
    // parent also restores the real pixel pointer the view surface aliases.
#ifdef SDL_HAVE_RLE
    if (parent_surface->internal_flags & SDL_INTERNAL_SURFACE_RLEACCEL) {
        SDL_UnRLESurface(parent_surface);
    }
#endif
    SDL_SetSurfaceRLE(parent_surface, false);
    SDL_InvalidateMap(&parent_surface->map);

    // The view surface is preallocated: SDL_DestroySurface() must never free
    // the borrowed pixels.
    view_surface = SDL_CreateSurfaceFrom(region.w, region.h, parent->format,
                                         (void *)pixel_address,
                                         parent_surface->pitch);
    if (!view_surface) {
        return NULL;
    }

    view = (SDL_Texture *)SDL_calloc(1, sizeof(*view));
    if (!view) {
        SDL_DestroySurface(view_surface);
        return NULL;
    }

    view->refcount = 1;
    SDL_SetObjectValid(view, SDL_OBJECT_TYPE_TEXTURE, true);
    view->format = parent->format;
    view->access = parent->access;
    view->w = region.w;
    view->h = region.h;
    view->renderer = renderer;
    view->colorspace = parent->colorspace;
    view->SDR_white_point = parent->SDR_white_point;
    view->HDR_headroom = parent->HDR_headroom;
    // Copy the parent modulation, blend and scale mode; later changes to
    // either handle stay independent.
    view->color = parent->color;
    view->blendMode = parent->blendMode;
    view->scaleMode = parent->scaleMode;
    view->palette_colorkey = -1;
    view->internal = view_surface;

    // Target texture view state, scoped to the view dimensions.
    view->view.pixel_w = region.w;
    view->view.pixel_h = region.h;
    view->view.viewport.w = -1.0f;
    view->view.viewport.h = -1.0f;
    view->view.scale.x = 1.0f;
    view->view.scale.y = 1.0f;
    view->view.logical_scale.x = 1.0f;
    view->view.logical_scale.y = 1.0f;
    view->view.current_scale.x = 1.0f;
    view->view.current_scale.y = 1.0f;
    SDL_InitializeTextureViewState(renderer, view);

    if (!parent->shared) {
        SDL_TextureShared *shared = (SDL_TextureShared *)SDL_calloc(1, sizeof(*shared));
        if (!shared) {
            SDL_DestroySurface(view_surface);
            SDL_free(view);
            return NULL;
        }
        shared->refcount = 1;
        shared->root = parent;
        parent->shared = shared;
        parent->view_rect.x = 0;
        parent->view_rect.y = 0;
        parent->view_rect.w = parent->w;
        parent->view_rect.h = parent->h;
    }
    parent->shared->refcount++;
    view->shared = parent->shared;
    view->view_rect = parent_rect;

    // Publish the handle in the renderer texture list so queue generation
    // tracking and renderer destruction reach it like any other texture.
    view->next = renderer->textures;
    if (renderer->textures) {
        renderer->textures->prev = view;
    }
    renderer->textures = view;

    // Shared storage must never use RLE encoding: sibling mutations would not
    // invalidate an encoded copy, and the surfaces borrow their pixels.
    SDL_SetSurfaceRLE(view_surface, false);
    SDL_SetSurfaceColorMod(view_surface,
                           (Uint8)SDL_roundf(SDL_clamp(view->color.r, 0.0f, 1.0f) * 255.0f),
                           (Uint8)SDL_roundf(SDL_clamp(view->color.g, 0.0f, 1.0f) * 255.0f),
                           (Uint8)SDL_roundf(SDL_clamp(view->color.b, 0.0f, 1.0f) * 255.0f));
    SDL_SetSurfaceAlphaMod(view_surface,
                           (Uint8)SDL_roundf(SDL_clamp(view->color.a, 0.0f, 1.0f) * 255.0f));
    SDL_SetSurfaceBlendMode(view_surface, view->blendMode);

    return view;
}
