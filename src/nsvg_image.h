/*
 * Explicit SVG <image> support for NanoSVG.
 *
 * The parser only records the image href and its placement parameters.  Pixels
 * are supplied by the caller through a lookup callback when the image is
 * actually drawn; this file never opens files, performs network requests or
 * pulls in an image decoding dependency.
 */

#ifndef NSVG_IMAGE_H
#define NSVG_IMAGE_H

#include "nanosvg.h"
#include "nanosvgrast.h"

#ifndef NSVG_IMAGE_CPLUSPLUS
#ifdef __cplusplus
extern "C" {
#endif
#endif

/* An RGBA8 image as handed back by the caller provided lookup callback.
 * Pixels are straight (non-premultiplied) alpha, top-to-bottom, with `stride`
 * bytes per row (stride >= width * 4).  The buffer stays owned by the caller
 * and may be released once the drawing call that borrowed it has returned. */
typedef struct NSVGImageBitmap
{
	int width;					/* Natural width in pixels. */
	int height;					/* Natural height in pixels. */
	int stride;					/* Bytes per row. */
	const unsigned char* pixels;	/* RGBA8 pixel data. */
} NSVGImageBitmap;

/* Looks up an image by its href.  Returns non-zero when the bitmap was filled
 * in.  The same href is looked up at most once per drawing call. */
typedef int (*NSVGImageFetch)(void* user, const char* href, NSVGImageBitmap* bitmap);

/* Releases an image borrowed by a previous NSVGImageFetch.  Called once for
 * every successful fetch when the drawing call ends. */
typedef void (*NSVGImageRelease)(void* user, const char* href);

/* Parses an SVG document and records <image> nodes (exposed as
 * NSVGimage::images) alongside the regular vector shapes.  The href is stored
 * verbatim; nothing is loaded while parsing. */
NSVGimage* nsvgParseWithImages(char* input, const char* units, float dpi);

/* Rasterizes vector shapes and <image> nodes into `dst` (RGBA8), preserving
 * their document order so images stay sandwiched between vector layers.
 *
 * `tx`, `ty` and `scale` have the same meaning as in nsvgRasterize().  Images
 * are sampled with bilinear filtering in premultiplied alpha and blended with
 * the same source-over rule as the vector rasterizer.
 *
 * Returns 1 on success.  Returns 0 when a visible image has an invalid
 * placement rectangle or cannot be found through `fetch`; in that case `dst`
 * is left exactly as it was and every image borrowed so far is released.
 */
int nsvgRasterizeWithImages(NSVGrasterizer* rasterizer, NSVGimage* image,
							float tx, float ty, float scale,
							unsigned char* dst, int w, int h, int stride,
							NSVGImageFetch fetch, NSVGImageRelease release, void* user);

#ifndef NSVG_IMAGE_CPLUSPLUS
#ifdef __cplusplus
}
#endif
#endif

#endif /* NSVG_IMAGE_H */
