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

// Off-screen texture atlas update and view-based post-processing, using only
// the software renderer (no window, GPU or extra packages). The processed
// pixels are written back into a sub-rectangle of the atlas through a texture
// view, and the result is written as a binary PPM (P6) to the path given on
// the command line.

#include <SDL3/SDL.h>
#include <stdio.h>

#define ATLAS_W 8
#define ATLAS_H 8
#define BPP 4

typedef struct
{
    Uint8 r, g, b;
} RGB;

static void put_rgb(Uint8 *pixels, int pitch, int x, int y, Uint8 r, Uint8 g, Uint8 b)
{
    Uint8 *p = pixels + y * pitch + x * BPP;
    p[0] = r;
    p[1] = g;
    p[2] = b;
    p[3] = 255;
}

static bool write_ppm(const char *path, SDL_Surface *surface)
{
    FILE *fp = fopen(path, "wb");
    int x, y;
    if (!fp) {
        return false;
    }
    fprintf(fp, "P6\n%d %d\n255\n", surface->w, surface->h);
    for (y = 0; y < surface->h; ++y) {
        for (x = 0; x < surface->w; ++x) {
            Uint8 r, g, b, a;
            RGB pixel;
            if (!SDL_ReadSurfacePixel(surface, x, y, &r, &g, &b, &a)) {
                fclose(fp);
                return false;
            }
            pixel.r = r;
            pixel.g = g;
            pixel.b = b;
            if (fwrite(&pixel, sizeof(pixel), 1, fp) != 1) {
                fclose(fp);
                return false;
            }
        }
    }
    fclose(fp);
    return true;
}

int main(int argc, char *argv[])
{
    const char *output;
    SDL_Surface *output_surface = NULL;
    SDL_Renderer *renderer = NULL;
    SDL_Texture *atlas = NULL;
    SDL_Texture *target_view = NULL;
    SDL_Texture *sprite_view = NULL;
    Uint8 gradient[ATLAS_W * ATLAS_H * BPP];
    int x, y;
    int result = 1;

    if (argc != 2) {
        SDL_Log("Usage: %s <output.ppm>", argv[0]);
        return 2;
    }
    output = argv[1];

    // The software renderer works directly on a surface and needs no video
    // device, so there is no SDL_Init()/SDL_Quit() video subsystem here.

    output_surface = SDL_CreateSurface(ATLAS_W, ATLAS_H, SDL_PIXELFORMAT_RGBA32);
    if (!output_surface) {
        SDL_Log("CreateSurface failed: %s", SDL_GetError());
        return 1;
    }
    renderer = SDL_CreateSoftwareRenderer(output_surface);
    if (!renderer) {
        SDL_Log("CreateSoftwareRenderer failed: %s", SDL_GetError());
        goto fail_surface;
    }

    // A single target-capable atlas texture; every view shares its pixels.
    atlas = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32,
                              SDL_TEXTUREACCESS_TARGET, ATLAS_W, ATLAS_H);
    if (!atlas) {
        SDL_Log("CreateTexture failed: %s", SDL_GetError());
        goto fail_renderer;
    }

    // 1) Atlas update: fill the shared pixels with a gradient in one upload.
    for (y = 0; y < ATLAS_H; ++y) {
        for (x = 0; x < ATLAS_W; ++x) {
            put_rgb(gradient, ATLAS_W * BPP, x, y,
                    (Uint8)(x * 32), (Uint8)(y * 32), 40);
        }
    }
    if (!SDL_UpdateTexture(atlas, NULL, gradient, ATLAS_W * BPP)) {
        SDL_Log("UpdateTexture failed: %s", SDL_GetError());
        goto fail_atlas;
    }

    // 2) A view of a sub-rectangle becomes the post-processing target. Drawing
    //    into it writes straight back into the atlas pixels, with no copy.
    target_view = SDL_CreateTextureView(atlas, &(SDL_Rect){ 0, 0, 4, 4 });
    if (!target_view) {
        SDL_Log("CreateTextureView(target) failed: %s", SDL_GetError());
        goto fail_atlas;
    }
    if (!SDL_SetRenderTarget(renderer, target_view)) {
        SDL_Log("SetRenderTarget failed: %s", SDL_GetError());
        goto fail_target;
    }

    // Clear the sub-image to a solid post-process color; the clear is scoped
    // to the view and cannot touch the atlas pixels outside its rectangle.
    if (!SDL_SetRenderDrawColor(renderer, 10, 60, 120, 255) ||
        !SDL_RenderClear(renderer)) {
        goto fail_target;
    }
    // A clipped highlight marks the processed corner, still inside the view.
    if (!SDL_SetRenderClipRect(renderer, &(SDL_Rect){ 0, 0, 2, 2 }) ||
        !SDL_SetRenderDrawColor(renderer, 255, 255, 255, 255) ||
        !SDL_RenderFillRect(renderer, &(SDL_FRect){ 0, 0, 4, 4 }) ||
        !SDL_SetRenderClipRect(renderer, NULL)) {
        goto fail_target;
    }
    if (!SDL_SetRenderTarget(renderer, NULL)) {
        goto fail_target;
    }

    // 3) Back on the output surface, sample the two sub-image views. The
    //    target is no longer a view, so sampling the shared atlas is legal.
    if (!SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255) ||
        !SDL_RenderClear(renderer)) {
        goto fail_target;
    }

    if (!SDL_SetTextureBlendMode(target_view, SDL_BLENDMODE_NONE) ||
        !SDL_SetTextureScaleMode(target_view, SDL_SCALEMODE_NEAREST) ||
        !SDL_RenderTexture(renderer, target_view, NULL,
                           &(SDL_FRect){ 0, 0, 4, 4 })) {
        SDL_Log("RenderTexture(processed view) failed: %s", SDL_GetError());
        goto fail_target;
    }

    sprite_view = SDL_CreateTextureView(atlas, &(SDL_Rect){ 4, 4, 4, 4 });
    if (!sprite_view) {
        SDL_Log("CreateTextureView(sprite) failed: %s", SDL_GetError());
        goto fail_target;
    }
    if (!SDL_SetTextureBlendMode(sprite_view, SDL_BLENDMODE_NONE) ||
        !SDL_SetTextureScaleMode(sprite_view, SDL_SCALEMODE_NEAREST) ||
        !SDL_RenderTexture(renderer, sprite_view, NULL,
                           &(SDL_FRect){ 4, 4, 4, 4 })) {
        SDL_Log("RenderTexture(sprite) failed: %s", SDL_GetError());
        goto fail_sprite;
    }
    if (!SDL_FlushRenderer(renderer)) {
        goto fail_sprite;
    }

    if (!write_ppm(output, output_surface)) {
        SDL_Log("failed to write %s", output);
        goto fail_sprite;
    }

    result = 0;

fail_sprite:
    if (sprite_view) {
        SDL_DestroyTexture(sprite_view);
    }
fail_target:
    if (target_view) {
        SDL_DestroyTexture(target_view);
    }
fail_atlas:
    if (atlas) {
        SDL_DestroyTexture(atlas);
    }
fail_renderer:
    if (renderer) {
        SDL_DestroyRenderer(renderer);
    }
fail_surface:
    if (output_surface) {
        SDL_DestroySurface(output_surface);
    }
    if (result == 0) {
        SDL_Log("wrote %s", output);
    }
    return result;
}
