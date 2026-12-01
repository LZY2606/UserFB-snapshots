
Simple DirectMedia Layer (SDL for short) is a cross-platform library
designed to make it easy to write multi-media software, such as games
and emulators.

You can find the latest release and additional information at:
https://www.libsdl.org/

Installation instructions and a quick introduction is available in
[INSTALL.md](INSTALL.md)

This library is distributed under the terms of the zlib license,
available in [LICENSE.txt](LICENSE.txt).

## Texture views

`SDL_CreateTextureView(parent, rect)` creates an `SDL_Texture` that aliases a
half-open sub-rectangle of an existing texture. The view shares the parent's
pixel storage: there is no pixel copy when the view is created or sampled, and
writes made through any handle of the family (updates, locks or rendering to a
target view) are immediately visible through the other handles. Views may be
nested; each new handle has the dimensions of its selected rectangle and
inherits its parent's access mode and renderer. Color/alpha modulation, blend
mode and scale mode are copied at creation time and stay independent per
handle afterwards.

Supported scope:

- Only the software renderer (`SDL_CreateSoftwareRenderer()`) is supported.
- Only `SDL_PIXELFORMAT_RGBA32` textures are supported.
- Any other backend or pixel format makes `SDL_CreateTextureView()` fail with
  NULL and an error message, without changing the parent texture.
- Invalid rectangles (non-positive size, negative origin, out-of-bounds extent,
  integer overflow) are rejected before any resource is allocated.

Ownership and lifetime:

- Every handle (the original texture and each view) is destroyed with
  `SDL_DestroyTexture()`. The shared pixel buffer is released when the last
  handle of the family is destroyed, so the parent texture can be destroyed
  while views remain in use. Destroying the renderer still reclaims all
  textures and views it created.
- For streaming textures, locks are serialized per shared storage: a second
  lock through any handle of the family fails until the holding handle unlocks.
- When the current render target and a sampling source share storage, the draw
  call (`SDL_RenderTexture`, `SDL_RenderTextureRotated`, `SDL_RenderGeometry`)
  is rejected before any command is queued, even if their rectangles do not
  overlap.

Enjoy!

Sam Lantinga (slouken@libsdl.org)
