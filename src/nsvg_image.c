/*
 * Explicit SVG <image> drawing for NanoSVG.
 *
 * This translation unit is the single place that instantiates the bundled
 * parser (nanosvg.h) and rasterizer (nanosvgrast.h) implementations.  The rest
 * of the program only includes nsvg_image.h and therefore sees the public
 * declarations only.
 */

#define NANOSVG_IMPLEMENTATION
#include "nanosvg.h"
#define NANOSVGRAST_IMPLEMENTATION
#include "nanosvgrast.h"

#include "nsvg_image.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

NSVGimage* nsvgParseWithImages(char* input, const char* units, float dpi)
{
	return nsvgParse(input, units, dpi);
}

/* ------------------------------------------------------------------------- */
/* Affine helpers (column vectors, row-major [a b c d e f])                  */
/* ------------------------------------------------------------------------- */

static void nsvg__imgIdentity(float* m)
{
	m[0] = 1.0f; m[1] = 0.0f;
	m[2] = 0.0f; m[3] = 1.0f;
	m[4] = 0.0f; m[5] = 0.0f;
}

/* dst = a * b */
static void nsvg__imgMul(float* dst, const float* a, const float* b)
{
	float r[6];
	r[0] = a[0]*b[0] + a[2]*b[1];
	r[1] = a[1]*b[0] + a[3]*b[1];
	r[2] = a[0]*b[2] + a[2]*b[3];
	r[3] = a[1]*b[2] + a[3]*b[3];
	r[4] = a[0]*b[4] + a[2]*b[5] + a[4];
	r[5] = a[1]*b[4] + a[3]*b[5] + a[5];
	memcpy(dst, r, sizeof(r));
}

static int nsvg__imgInvert(float* inv, const float* m)
{
	double det = (double)m[0]*m[3] - (double)m[2]*m[1];
	if (!isfinite(det) || fabs(det) < 1e-12)
		return 0;
	{
		double id = 1.0 / det;
		inv[0] = (float)(m[3] * id);
		inv[1] = (float)(-m[1] * id);
		inv[2] = (float)(-m[2] * id);
		inv[3] = (float)(m[0] * id);
		inv[4] = (float)(-((double)m[4]*inv[0] + (double)m[5]*inv[2]));
		inv[5] = (float)(-((double)m[4]*inv[1] + (double)m[5]*inv[3]));
	}
	return isfinite(inv[0]) && isfinite(inv[1]) && isfinite(inv[2]) &&
		   isfinite(inv[3]) && isfinite(inv[4]) && isfinite(inv[5]);
}

static void nsvg__imgApply(float* x, float* y, float px, float py, const float* m)
{
	*x = px*m[0] + py*m[2] + m[4];
	*y = px*m[1] + py*m[3] + m[5];
}

/* ------------------------------------------------------------------------- */
/* Placement                                                                 */
/* ------------------------------------------------------------------------- */

typedef struct NSVGImagePlacement
{
	float map[6];			/* source pixel -> target pixel */
	float inv[6];			/* target pixel -> source pixel */
	float targetToLocal[6];	/* target pixel -> local SVG user coords */
	float painted[4];		/* painted region in local SVG user coords */
	float bounds[4];		/* target-space AABB of the painted region */
} NSVGImagePlacement;

/* Lays a source of natural size (sw,sh) into a viewport (vw,vh) following
 * preserveAspectRatio.  Returns the source -> viewport transform. */
static void nsvg__imgFit(float* m, float sw, float sh, float vw, float vh,
						 char alignX, char alignY, char alignType)
{
	float sx, sy;
	float offX = 0.0f, offY = 0.0f;

	if (alignType == NSVG_ALIGN_NONE) {
		sx = vw / sw;
		sy = vh / sh;
	} else {
		float fit = vw / sw < vh / sh ? vw / sw : vh / sh;
		float fill = vw / sw > vh / sh ? vw / sw : vh / sh;
		sx = sy = (alignType == NSVG_ALIGN_SLICE) ? fill : fit;
		offX = nsvg__viewAlign(sw * sx, vw, alignX);
		offY = nsvg__viewAlign(sh * sy, vh, alignY);
	}

	nsvg__imgIdentity(m);
	m[0] = sx;
	m[3] = sy;
	m[4] = offX;
	m[5] = offY;
}

static int nsvg__buildPlacement(NSVGImagePlacement* out, const NSVGimageNode* img,
								const NSVGImageBitmap* bitmap, float tx, float ty, float scale)
{
	float local[6];			/* source pixel -> viewport-local */
	float xf[6];			/* local SVG user -> raster units */
	float screen[6];		/* raster units -> target pixels */
	float srcToUser[6];		/* source pixel -> local SVG user */
	float userToTarget[6];	/* local SVG user -> target pixels */
	float fitW, fitH;
	float ix0, iy0, ix1, iy1;
	float sw = (float)bitmap->width;
	float sh = (float)bitmap->height;
	int i;

	nsvg__imgFit(local, sw, sh, img->width, img->height,
				 img->alignX, img->alignY, img->alignType);

	/* The natural image sits at the placement rectangle's top-left. */
	{
		float trans[6];
		nsvg__imgIdentity(trans);
		trans[4] = img->x;
		trans[5] = img->y;
		nsvg__imgMul(srcToUser, trans, local);
	}

	memcpy(xf, img->xform, sizeof(xf));

	nsvg__imgIdentity(screen);
	screen[0] = scale;
	screen[3] = scale;
	screen[4] = tx;
	screen[5] = ty;

	nsvg__imgMul(userToTarget, screen, xf);
	nsvg__imgMul(out->map, userToTarget, srcToUser);

	if (!nsvg__imgInvert(out->inv, out->map))
		return 0;
	if (!nsvg__imgInvert(out->targetToLocal, userToTarget))
		return 0;

	/* Painted region: the fitted source rectangle clipped to the viewport.
	 * For meet the fitted rectangle is inside the viewport, so its padding
	 * remains transparent; for slice it is clipped by the local viewport
	 * rectangle itself, not by the rotated bounding box. */
	fitW = sw * local[0];
	fitH = sh * local[3];
	ix0 = local[4] > 0.0f ? local[4] : 0.0f;
	iy0 = local[5] > 0.0f ? local[5] : 0.0f;
	ix1 = local[4] + fitW < (float)img->width ? local[4] + fitW : (float)img->width;
	iy1 = local[5] + fitH < (float)img->height ? local[5] + fitH : (float)img->height;
	if (ix0 > ix1) ix0 = ix1;
	if (iy0 > iy1) iy0 = iy1;

	/* Convert to local SVG user coordinates (viewport origin is x,y). */
	out->painted[0] = img->x + ix0;
	out->painted[1] = img->y + iy0;
	out->painted[2] = img->x + ix1;
	out->painted[3] = img->y + iy1;

	/* Target-space AABB of the four painted-rect corners (candidate range). */
	out->bounds[0] = out->bounds[2] = 0.0f;
	out->bounds[1] = out->bounds[3] = 0.0f;
	for (i = 0; i < 4; i++) {
		float lx = (i == 1 || i == 3) ? out->painted[2] : out->painted[0];
		float ly = (i >= 2) ? out->painted[3] : out->painted[1];
		float px, py;
		nsvg__imgApply(&px, &py, lx, ly, userToTarget);
		if (i == 0) {
			out->bounds[0] = out->bounds[2] = px;
			out->bounds[1] = out->bounds[3] = py;
		} else {
			if (px < out->bounds[0]) out->bounds[0] = px;
			if (py < out->bounds[1]) out->bounds[1] = py;
			if (px > out->bounds[2]) out->bounds[2] = px;
			if (py > out->bounds[3]) out->bounds[3] = py;
		}
	}

	for (i = 0; i < 6; i++) {
		if (!isfinite(out->map[i]) || !isfinite(out->targetToLocal[i]))
			return 0;
	}
	for (i = 0; i < 4; i++) {
		if (!isfinite(out->bounds[i]))
			return 0;
	}
	if (ix1 <= ix0 || iy1 <= iy0)
		return 0;

	return 1;
}

/* ------------------------------------------------------------------------- */
/* Sampling                                                                  */
/* ------------------------------------------------------------------------- */

/* Bilinear sample of a straight-alpha RGBA source.  `fx`, `fy` are continuous
 * source pixel coordinates where integer coordinates address the centre of a
 * pixel (the inverse of the `pixel centre + 0.5` mapping).  The four texels are
 * premultiplied before interpolation, so the hidden colour of transparent
 * pixels cannot bleed onto visible edges.  Coordinates are clamped to the
 * source edge, and padding left by meet stays transparent.  The result is
 * premultiplied RGBA in 0..255. */
static void nsvg__samplePremul(const unsigned char* src, int sw, int sh, int stride,
							   float fx, float fy, float* out)
{
	int x0, y0, x1, y1;
	float ax, ay;
	float c[4][4];
	int ty, tx, k;

	if (fx < 0.0f) fx = 0.0f;
	if (fx > (float)(sw - 1)) fx = (float)(sw - 1);
	if (fy < 0.0f) fy = 0.0f;
	if (fy > (float)(sh - 1)) fy = (float)(sh - 1);

	x0 = (int)floorf(fx);
	y0 = (int)floorf(fy);
	ax = fx - (float)x0;
	ay = fy - (float)y0;
	x1 = x0 + 1;
	y1 = y0 + 1;
	if (x1 >= sw) x1 = sw - 1;
	if (y1 >= sh) y1 = sh - 1;

	for (ty = 0; ty < 2; ty++) {
		for (tx = 0; tx < 2; tx++) {
			int px = tx ? x1 : x0;
			int py = ty ? y1 : y0;
			const unsigned char* p = src + (size_t)py * (size_t)stride + (size_t)px * 4;
			float a = (float)p[3];
			c[ty*2 + tx][0] = (float)p[0] * a / 255.0f;
			c[ty*2 + tx][1] = (float)p[1] * a / 255.0f;
			c[ty*2 + tx][2] = (float)p[2] * a / 255.0f;
			c[ty*2 + tx][3] = a;
		}
	}

	for (k = 0; k < 4; k++) {
		float top = c[0][k] * (1.0f - ax) + c[1][k] * ax;
		float bot = c[2][k] * (1.0f - ax) + c[3][k] * ax;
		out[k] = top * (1.0f - ay) + bot * ay;
	}
}

/* ------------------------------------------------------------------------- */
/* Per-drawing image cache                                                   */
/* ------------------------------------------------------------------------- */

typedef struct NSVGImageSlot
{
	char* href;
	NSVGImageBitmap bitmap;
} NSVGImageSlot;

typedef struct NSVGImageCache
{
	NSVGImageSlot* slots;
	int count;
	int capacity;
} NSVGImageCache;

/* Borrows an image for `img`, reusing a previous lookup for the same href
 * within this drawing call.  Returns NULL on failure. */
static const NSVGImageBitmap* nsvg__cacheImage(NSVGImageCache* cache,
											   const NSVGimageNode* img,
											   NSVGImageFetch fetch,
											   NSVGImageRelease release,
											   void* user,
											   int* ok)
{
	NSVGImageSlot* slot;
	int i;

	*ok = 1;
	if (img->href == NULL || fetch == NULL) {
		*ok = 0;
		return NULL;
	}

	for (i = 0; i < cache->count; i++) {
		if (strcmp(cache->slots[i].href, img->href) == 0)
			return &cache->slots[i].bitmap;
	}

	if (cache->count == cache->capacity) {
		int next = cache->capacity ? cache->capacity * 2 : 8;
		NSVGImageSlot* slots = (NSVGImageSlot*)realloc(cache->slots, sizeof(NSVGImageSlot) * next);
		if (slots == NULL) {
			*ok = 0;
			return NULL;
		}
		cache->slots = slots;
		cache->capacity = next;
	}

	slot = &cache->slots[cache->count];
	memset(slot, 0, sizeof(*slot));
	{
		size_t len = strlen(img->href);
		slot->href = (char*)malloc(len + 1);
		if (slot->href == NULL) {
			*ok = 0;
			return NULL;
		}
		memcpy(slot->href, img->href, len + 1);
	}

	if (!fetch(user, slot->href, &slot->bitmap) ||
		slot->bitmap.pixels == NULL ||
		slot->bitmap.width <= 0 ||
		slot->bitmap.height <= 0 ||
		slot->bitmap.stride < slot->bitmap.width * 4) {
		/* A successful fetch that fails validation must still be released:
		 * the caller's pixel buffer is owned by it. */
		if (slot->bitmap.pixels != NULL && release != NULL)
			release(user, slot->href);
		free(slot->href);
		slot->href = NULL;
		memset(&slot->bitmap, 0, sizeof(slot->bitmap));
		*ok = 0;
		return NULL;
	}

	cache->count++;
	return &slot->bitmap;
}

static void nsvg__releaseCache(NSVGImageCache* cache, NSVGImageRelease release, void* user)
{
	int i;
	if (release != NULL) {
		for (i = 0; i < cache->count; i++)
			release(user, cache->slots[i].href);
	}
	for (i = 0; i < cache->count; i++)
		free(cache->slots[i].href);
	free(cache->slots);
	cache->slots = NULL;
	cache->count = cache->capacity = 0;
}

/* ------------------------------------------------------------------------- */
/* Drawing                                                                   */
/* ------------------------------------------------------------------------- */

/* Draws one image into `dst`, which is premultiplied RGBA8.  Returns 0 when the
 * placement is not a finite invertible transform. */
static int nsvg__drawImage(const NSVGimageNode* img, const NSVGImageBitmap* bitmap,
						   float tx, float ty, float scale,
						   unsigned char* dst, int w, int h, int stride)
{
	NSVGImagePlacement place;
	float opacity = img->opacity;
	int x, y, minx, miny, maxx, maxy;

	if (!nsvg__buildPlacement(&place, img, bitmap, tx, ty, scale))
		return 0;
	if (opacity < 0.0f) opacity = 0.0f;
	if (opacity > 1.0f) opacity = 1.0f;

	minx = (int)floorf(place.bounds[0]);
	miny = (int)floorf(place.bounds[1]);
	maxx = (int)ceilf(place.bounds[2]);
	maxy = (int)ceilf(place.bounds[3]);
	if (minx < 0) minx = 0;
	if (miny < 0) miny = 0;
	if (maxx > w) maxx = w;
	if (maxy > h) maxy = h;

	for (y = miny; y < maxy; y++) {
		unsigned char* row = dst + (size_t)y * (size_t)stride;
		for (x = minx; x < maxx; x++) {
			float px = (float)x + 0.5f;
			float py = (float)y + 0.5f;
			float lx, ly;
			float sxp, syp;
			float sample[4];
			unsigned char* p;
			int a, ia, k;
			unsigned char out[4];

			/* Viewport coverage: the target pixel centre, mapped back into
			 * local SVG user coordinates, must lie in the painted region. */
			nsvg__imgApply(&lx, &ly, px, py, place.targetToLocal);
			if (lx < place.painted[0] || lx > place.painted[2] ||
				ly < place.painted[1] || ly > place.painted[3])
				continue;

			/* Inverse-map the target pixel centre to the source pixel centre
			 * for bilinear sampling.  Pixel centres sit at i + 0.5, so the
			 * continuous coordinate is corrected by 0.5 before sampling. */
			nsvg__imgApply(&sxp, &syp, px, py, place.inv);
			nsvg__samplePremul(bitmap->pixels, bitmap->width, bitmap->height,
							   bitmap->stride, sxp - 0.5f, syp - 0.5f, sample);

			a = (int)lroundf(sample[3] * opacity);
			if (a <= 0) continue;
			if (a > 255) a = 255;
			ia = 255 - a;

			p = row + (size_t)x * 4;
			/* Premultiplied source-over into the premultiplied destination. */
			for (k = 0; k < 4; k++) {
				float v = sample[k] * opacity;
				float dv = (float)p[k];
				long r = (long)lroundf(v + (float)ia * dv / 255.0f);
				if (k == 3)
					r = a + (long)lroundf((float)ia * dv / 255.0f);
				if (r < 0) r = 0;
				if (r > 255) r = 255;
				out[k] = (unsigned char)r;
			}
			memcpy(p, out, 4);
		}
	}

	return 1;
}

int nsvgRasterizeWithImages(NSVGrasterizer* rasterizer, NSVGimage* image,
							float tx, float ty, float scale,
							unsigned char* dst, int w, int h, int stride,
							NSVGImageFetch fetch, NSVGImageRelease release, void* user)
{
	NSVGImageCache cache;
	unsigned char* work;
	NSVGshape* shape;
	NSVGimageNode* img;
	int ok = 1;
	int x, y;

	memset(&cache, 0, sizeof(cache));

	if (rasterizer == NULL || image == NULL || dst == NULL ||
		w <= 0 || h <= 0 || stride < w * 4)
		return 0;

	/* Reject invalid placements before touching the caller's buffer. */
	for (img = image->images; img != NULL; img = img->next) {
		if ((img->flags & NSVG_FLAGS_VISIBLE) && !img->valid)
			return 0;
	}

	/* Allocate a result buffer independently of the caller's destination so a
	 * failed image lookup leaves their pixels untouched. */
	work = (unsigned char*)malloc((size_t)w * (size_t)h * 4);
	if (work == NULL)
		return 0;
	memset(work, 0, (size_t)w * (size_t)h * 4);

	/* Bind the scratch target with the same layout nsvgRasterize() uses and
	 * drive the existing vector shape chain over it. */
	rasterizer->bitmap = work;
	rasterizer->width = w;
	rasterizer->height = h;
	rasterizer->stride = w * 4;
	if (w > rasterizer->cscanline) {
		rasterizer->cscanline = w;
		rasterizer->scanline = (unsigned char*)realloc(rasterizer->scanline, (size_t)w);
		if (rasterizer->scanline == NULL) {
			rasterizer->bitmap = NULL;
			free(work);
			return 0;
		}
	}

	shape = image->shapes;
	img = image->images;
	while (shape != NULL || img != NULL) {
		int drawShape;
		if (shape == NULL)
			drawShape = 0;
		else if (img == NULL)
			drawShape = 1;
		else
			drawShape = shape->drawOrder < img->drawOrder;

		if (drawShape) {
			if (shape->flags & NSVG_FLAGS_VISIBLE)
				nsvg__rasterizeShape(rasterizer, shape, tx, ty, scale);
			shape = shape->next;
			continue;
		}

		if (img->flags & NSVG_FLAGS_VISIBLE) {
			int fetched;
			const NSVGImageBitmap* bitmap = nsvg__cacheImage(&cache, img, fetch, release, user, &fetched);
			if (!fetched || bitmap == NULL ||
				!nsvg__drawImage(img, bitmap, tx, ty, scale, work, w, h, w * 4)) {
				ok = 0;
				break;
			}
		}
		img = img->next;
	}

	if (ok) {
		/* Un-premultiply once, at the very end, and hand the result to the
		 * caller.  The caller's original pixels survive whenever we fail. */
		nsvg__unpremultiplyAlpha(work, w, h, w * 4);
		for (y = 0; y < h; y++) {
			unsigned char* src = work + (size_t)y * (size_t)(w * 4);
			unsigned char* drow = dst + (size_t)y * (size_t)stride;
			for (x = 0; x < w * 4; x++)
				drow[x] = src[x];
		}
	}

	rasterizer->bitmap = NULL;
	rasterizer->width = 0;
	rasterizer->height = 0;
	rasterizer->stride = 0;

	nsvg__releaseCache(&cache, release, user);
	free(work);

	return ok;
}
