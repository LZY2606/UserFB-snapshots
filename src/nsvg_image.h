/*
 * Explicit <image> element support for NanoSVG.
 *
 * The parser only stores the image reference (href) and the drawing
 * parameters (viewport, opacity, transform, preserveAspectRatio). It never
 * opens files, performs requests or decodes image data. The caller provides
 * an NSVGimageResolver callback which maps an href to a decoded RGBA8
 * bitmap in memory. Bitmaps are borrowed per draw call: each distinct href
 * is acquired at most once per nsvgRasterizeWithImages() call and released
 * again before the call returns; the next draw re-acquires.
 *
 * The stock nsvgParse()/nsvgRasterize() entry points and the shape chain
 * they produce are unaffected by this extension.
 */

#ifndef NSVG_IMAGE_H
#define NSVG_IMAGE_H

#include "nanosvg.h"
#include "nanosvgrast.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Borrowed decoded image, RGBA8 (4 bytes per pixel, non-premultiplied). */
typedef struct NSVGimageBitmap {
	int width;					// Width in pixels, must be > 0.
	int height;					// Height in pixels, must be > 0.
	int stride;					// Bytes per row, must be >= width*4.
	const unsigned char* data;	// RGBA8 pixel data.
} NSVGimageBitmap;

/* Caller provided href -> bitmap lookup. */
typedef struct NSVGimageResolver {
	void* userdata;
	// Fills 'out' with the bitmap for 'href' and returns non-zero.
	// Returns 0 when the href cannot be resolved.
	int (*acquire)(void* userdata, const char* href, NSVGimageBitmap* out);
	// Releases a bitmap previously acquired with the same href. May be NULL.
	void (*release)(void* userdata, const char* href, const NSVGimageBitmap* bitmap);
} NSVGimageResolver;

typedef struct NSVGdocument NSVGdocument;

// Parses SVG from a null terminated string like nsvgParse(), but also records
// <image> elements (reference and draw parameters only).
// Important note: changes the string.
NSVGdocument* nsvgParseWithImages(char* input, const char* units, float dpi);

// Deletes a document returned by nsvgParseWithImages().
void nsvgDeleteWithImages(NSVGdocument* doc);

// Rasterizes a document parsed with nsvgParseWithImages(), drawing recorded
// <image> nodes in document order between the vector shapes, into the same
// RGBA (non-premultiplied) target format as nsvgRasterize().
// Returns non-zero on success. On failure (invalid image viewport,
// non-invertible image transform, or an href the resolver cannot provide)
// the destination buffer is left untouched, every bitmap borrowed during the
// call is released, and 0 is returned.
int nsvgRasterizeWithImages(NSVGrasterizer* r, NSVGdocument* doc,
							float tx, float ty, float scale,
							unsigned char* dst, int w, int h, int stride,
							const NSVGimageResolver* resolver);

#ifdef __cplusplus
}
#endif

#endif // NSVG_IMAGE_H
