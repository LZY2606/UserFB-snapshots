/*
 * Explicit <image> element support for NanoSVG (see nsvg_image.h).
 *
 * This translation unit instantiates the bundled parser and rasterizer and
 * builds the image extension on top of their public declarations and
 * internal helpers. The parser side only records the href and the draw
 * parameters of each <image> element; the raster side borrows the decoded
 * bitmaps through the caller supplied resolver, one borrow per distinct
 * href per draw call.
 */

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define NANOSVG_IMPLEMENTATION
#include "nanosvg.h"
#define NANOSVGRAST_IMPLEMENTATION
#include "nanosvgrast.h"

#include "nsvg_image.h"

enum NSVGidrawType {
	NSVGI_DRAW_SHAPE = 0,
	NSVGI_DRAW_IMAGE = 1
};

/* Recorded <image> element: reference plus draw parameters, no pixel data. */
typedef struct NSVGimageNode {
	char* href;					// Image reference (owned copy).
	float x, y, width, height;	// Viewport in local SVG user coordinates.
	float opacity;				// Node opacity.
	float xform[6];				// Local user space -> root image units (viewBox applied).
	int alignX, alignY;			// preserveAspectRatio alignment.
	int alignType;				// NSVG_ALIGN_NONE/MEET/SLICE.
	int visible;
} NSVGimageNode;

typedef struct NSVGidrawItem {
	int type;
	NSVGshape* shape;			// Valid when type == NSVGI_DRAW_SHAPE (owned by doc->image).
	NSVGimageNode* node;		// Valid when type == NSVGI_DRAW_IMAGE (owned by this item).
	struct NSVGidrawItem* next;
} NSVGidrawItem;

struct NSVGdocument {
	NSVGimage* image;			// Vector content, same shape chain as nsvgParse().
	NSVGidrawItem* items;		// Shapes and images in document order.
	NSVGidrawItem* tail;
};

typedef struct NSVGidocParser {
	NSVGparser* p;
	NSVGdocument* doc;
} NSVGidocParser;

/* One borrowed bitmap per distinct href per draw call. */
typedef struct NSVGiacquire {
	const char* href;			// Points at the node href, not owned.
	NSVGimageBitmap bitmap;
	struct NSVGiacquire* next;
} NSVGiacquire;

static int nsvgi__xformInverse(float* inv, const float* t)
{
	double invdet, det = (double)t[0] * t[3] - (double)t[2] * t[1];
	if (!isfinite(det) || (det > -1e-12 && det < 1e-12))
		return 0;
	invdet = 1.0 / det;
	inv[0] = (float)(t[3] * invdet);
	inv[2] = (float)(-t[2] * invdet);
	inv[4] = (float)(((double)t[2] * t[5] - (double)t[3] * t[4]) * invdet);
	inv[1] = (float)(-t[1] * invdet);
	inv[3] = (float)(t[0] * invdet);
	inv[5] = (float)(((double)t[1] * t[4] - (double)t[0] * t[5]) * invdet);
	return 1;
}

static void nsvgi__appendItem(NSVGidocParser* d, int type, NSVGshape* shape, NSVGimageNode* node)
{
	NSVGidrawItem* item = (NSVGidrawItem*)malloc(sizeof(NSVGidrawItem));
	if (item == NULL) return;
	item->type = type;
	item->shape = shape;
	item->node = node;
	item->next = NULL;
	if (d->doc->items == NULL)
		d->doc->items = item;
	else
		d->doc->tail->next = item;
	d->doc->tail = item;
}

static void nsvgi__parseImage(NSVGidocParser* d, const char** attr)
{
	NSVGparser* p = d->p;
	NSVGattrib* at;
	NSVGimageNode* node;
	const char* href = NULL;
	const char* xhref = NULL;
	float x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f;
	int alignX = NSVG_ALIGN_MID, alignY = NSVG_ALIGN_MID, alignType = NSVG_ALIGN_MEET;
	int i;

	/* Pick up inherited and local presentation attributes (transform, opacity, display). */
	nsvg__pushAttr(p);
	nsvg__parseAttribs(p, attr);
	at = nsvg__getAttr(p);

	for (i = 0; attr[i]; i += 2) {
		if (strcmp(attr[i], "x") == 0) {
			x = nsvg__parseCoordinate(p, attr[i + 1], nsvg__actualOrigX(p), nsvg__actualWidth(p));
		} else if (strcmp(attr[i], "y") == 0) {
			y = nsvg__parseCoordinate(p, attr[i + 1], nsvg__actualOrigY(p), nsvg__actualHeight(p));
		} else if (strcmp(attr[i], "width") == 0) {
			w = nsvg__parseCoordinate(p, attr[i + 1], nsvg__actualOrigX(p), nsvg__actualWidth(p));
		} else if (strcmp(attr[i], "height") == 0) {
			h = nsvg__parseCoordinate(p, attr[i + 1], nsvg__actualOrigY(p), nsvg__actualHeight(p));
		} else if (strcmp(attr[i], "href") == 0) {
			href = attr[i + 1];
		} else if (strcmp(attr[i], "xlink:href") == 0) {
			xhref = attr[i + 1];
		} else if (strcmp(attr[i], "preserveAspectRatio") == 0) {
			const char* v = attr[i + 1];
			if (strstr(v, "none") != 0) {
				alignType = NSVG_ALIGN_NONE;
			} else {
				if (strstr(v, "xMin") != 0) alignX = NSVG_ALIGN_MIN;
				else if (strstr(v, "xMid") != 0) alignX = NSVG_ALIGN_MID;
				else if (strstr(v, "xMax") != 0) alignX = NSVG_ALIGN_MAX;
				if (strstr(v, "YMin") != 0) alignY = NSVG_ALIGN_MIN;
				else if (strstr(v, "YMid") != 0) alignY = NSVG_ALIGN_MID;
				else if (strstr(v, "YMax") != 0) alignY = NSVG_ALIGN_MAX;
				alignType = NSVG_ALIGN_MEET;
				if (strstr(v, "slice") != 0) alignType = NSVG_ALIGN_SLICE;
			}
		}
	}
	/* href wins over xlink:href when both are present. */
	if (href == NULL)
		href = xhref;

	node = (NSVGimageNode*)malloc(sizeof(NSVGimageNode));
	if (node == NULL) goto done;
	node->href = nsvg__strndup(href != NULL ? href : "", href != NULL ? strlen(href) : 0);
	if (node->href == NULL) {
		free(node);
		goto done;
	}
	node->x = x;
	node->y = y;
	node->width = w;
	node->height = h;
	node->opacity = at->opacity;
	node->visible = at->visible;
	node->alignX = alignX;
	node->alignY = alignY;
	node->alignType = alignType;
	memcpy(node->xform, at->xform, sizeof(float) * 6);
	nsvgi__appendItem(d, NSVGI_DRAW_IMAGE, NULL, node);

done:
	nsvg__popAttr(p);
}

static void nsvgi__startElement(void* ud, const char* el, const char** attr)
{
	NSVGidocParser* d = (NSVGidocParser*)ud;
	NSVGparser* p = d->p;
	NSVGshape* before;
	NSVGshape* shape;

	if (!p->defsFlag && strcmp(el, "image") == 0) {
		nsvgi__parseImage(d, attr);
		return;
	}

	/* Delegate to the stock parser and record any shapes it appended so the
	 * draw list keeps the document order between shapes and images. */
	before = p->shapesTail;
	nsvg__startElement(p, el, attr);
	if (p->shapesTail != before) {
		shape = before != NULL ? before->next : p->image->shapes;
		for (; shape != NULL; shape = shape->next)
			nsvgi__appendItem(d, NSVGI_DRAW_SHAPE, shape, NULL);
	}
}

static void nsvgi__endElement(void* ud, const char* el)
{
	NSVGidocParser* d = (NSVGidocParser*)ud;
	nsvg__endElement(d->p, el);
}

static void nsvgi__content(void* ud, const char* s)
{
	NSVGidocParser* d = (NSVGidocParser*)ud;
	nsvg__content(d->p, s);
}

/* Recomputes the root viewBox transform, mirroring nsvg__scaleToViewbox().
 * Must be called after it, when the view fields are final. */
static void nsvgi__viewboxXform(NSVGparser* p, const char* units, float* t)
{
	float tx, ty, sx, sy, us;

	tx = -p->viewMinx;
	ty = -p->viewMiny;
	sx = p->viewWidth > 0 ? p->image->width / p->viewWidth : 0;
	sy = p->viewHeight > 0 ? p->image->height / p->viewHeight : 0;
	us = 1.0f / nsvg__convertToPixels(p, nsvg__coord(1.0f, nsvg__parseUnits(units)), 0.0f, 1.0f);

	if (p->alignType == NSVG_ALIGN_MEET) {
		sx = sy = nsvg__minf(sx, sy);
		tx += nsvg__viewAlign(p->viewWidth*sx, p->image->width, p->alignX) / sx;
		ty += nsvg__viewAlign(p->viewHeight*sy, p->image->height, p->alignY) / sy;
	} else if (p->alignType == NSVG_ALIGN_SLICE) {
		sx = sy = nsvg__maxf(sx, sy);
		tx += nsvg__viewAlign(p->viewWidth*sx, p->image->width, p->alignX) / sx;
		ty += nsvg__viewAlign(p->viewHeight*sy, p->image->height, p->alignY) / sy;
	}

	sx *= us;
	sy *= us;
	t[0] = sx;  t[1] = 0.0f;
	t[2] = 0.0f; t[3] = sy;
	t[4] = tx * sx; t[5] = ty * sy;
}

NSVGdocument* nsvgParseWithImages(char* input, const char* units, float dpi)
{
	NSVGparser* p;
	NSVGdocument* doc;
	NSVGidocParser d;
	NSVGidrawItem* item;
	float viewbox[6];

	p = nsvg__createParser();
	if (p == NULL) return NULL;
	doc = (NSVGdocument*)malloc(sizeof(NSVGdocument));
	if (doc == NULL) {
		nsvg__deleteParser(p);
		return NULL;
	}
	memset(doc, 0, sizeof(NSVGdocument));
	p->dpi = dpi;

	d.p = p;
	d.doc = doc;
	nsvg__parseXML(input, nsvgi__startElement, nsvgi__endElement, nsvgi__content, &d);

	/* Create gradients after all definitions have been parsed. */
	nsvg__createGradients(p);

	/* Scale vector content to the viewBox, then fold the very same transform
	 * into the recorded image transforms. */
	nsvg__scaleToViewbox(p, units);
	nsvgi__viewboxXform(p, units, viewbox);
	for (item = doc->items; item != NULL; item = item->next) {
		if (item->type == NSVGI_DRAW_IMAGE && item->node != NULL)
			nsvg__xformMultiply(item->node->xform, viewbox);
	}

	doc->image = p->image;
	p->image = NULL;

	nsvg__deleteParser(p);

	return doc;
}

void nsvgDeleteWithImages(NSVGdocument* doc)
{
	NSVGidrawItem* item;
	if (doc == NULL) return;
	item = doc->items;
	while (item != NULL) {
		NSVGidrawItem* next = item->next;
		if (item->node != NULL) {
			free(item->node->href);
			free(item->node);
		}
		free(item);
		item = next;
	}
	nsvgDelete(doc->image);
	free(doc);
}

static void nsvgi__releaseAll(NSVGiacquire* acq, const NSVGimageResolver* resolver)
{
	while (acq != NULL) {
		NSVGiacquire* next = acq->next;
		if (resolver != NULL && resolver->release != NULL)
			resolver->release(resolver->userdata, acq->href, &acq->bitmap);
		free(acq);
		acq = next;
	}
}

static const NSVGimageBitmap* nsvgi__acquire(NSVGiacquire** head, const NSVGimageResolver* resolver, const char* href)
{
	NSVGiacquire* acq;
	for (acq = *head; acq != NULL; acq = acq->next) {
		if (strcmp(acq->href, href) == 0)
			return &acq->bitmap;
	}
	acq = (NSVGiacquire*)malloc(sizeof(NSVGiacquire));
	if (acq == NULL) return NULL;
	acq->href = href;
	acq->next = *head;
	if (!resolver->acquire(resolver->userdata, href, &acq->bitmap) ||
		acq->bitmap.data == NULL || acq->bitmap.width <= 0 || acq->bitmap.height <= 0 ||
		acq->bitmap.stride < acq->bitmap.width * 4) {
		free(acq);
		return NULL;
	}
	*head = acq;
	return &acq->bitmap;
}

/* Bilinear sample of the borrowed bitmap at source coordinate (u,v), with the
 * four taps premultiplied before interpolation so hidden colors of
 * transparent pixels cannot bleed in. Clamps to the source edges. Blends the
 * result, scaled by the node opacity, over the premultiplied destination. */
static void nsvgi__blendImagePixel(unsigned char* dst, const NSVGimageBitmap* bmp, float u, float v, float opacity)
{
	float fx = u - 0.5f, fy = v - 0.5f;
	int ix = (int)floorf(fx), iy = (int)floorf(fy);
	float tx = fx - (float)ix, ty = fy - (float)iy;
	int x0 = ix < 0 ? 0 : (ix > bmp->width - 1 ? bmp->width - 1 : ix);
	int x1 = ix + 1 < 0 ? 0 : (ix + 1 > bmp->width - 1 ? bmp->width - 1 : ix + 1);
	int y0 = iy < 0 ? 0 : (iy > bmp->height - 1 ? bmp->height - 1 : iy);
	int y1 = iy + 1 < 0 ? 0 : (iy + 1 > bmp->height - 1 ? bmp->height - 1 : iy + 1);
	const unsigned char* taps[4];
	float weights[4];
	float r = 0.0f, g = 0.0f, b = 0.0f, a = 0.0f, ia;
	int i, out[4];

	taps[0] = bmp->data + y0 * bmp->stride + x0 * 4;
	taps[1] = bmp->data + y0 * bmp->stride + x1 * 4;
	taps[2] = bmp->data + y1 * bmp->stride + x0 * 4;
	taps[3] = bmp->data + y1 * bmp->stride + x1 * 4;
	weights[0] = (1.0f - tx) * (1.0f - ty);
	weights[1] = tx * (1.0f - ty);
	weights[2] = (1.0f - tx) * ty;
	weights[3] = tx * ty;

	for (i = 0; i < 4; i++) {
		float pa = (float)taps[i][3];
		r += weights[i] * (float)taps[i][0] * pa / 255.0f;
		g += weights[i] * (float)taps[i][1] * pa / 255.0f;
		b += weights[i] * (float)taps[i][2] * pa / 255.0f;
		a += weights[i] * pa;
	}
	r *= opacity;
	g *= opacity;
	b *= opacity;
	a *= opacity;
	ia = 255.0f - a;

	out[0] = (int)(r + ia * (float)dst[0] / 255.0f + 0.5f);
	out[1] = (int)(g + ia * (float)dst[1] / 255.0f + 0.5f);
	out[2] = (int)(b + ia * (float)dst[2] / 255.0f + 0.5f);
	out[3] = (int)(a + ia * (float)dst[3] / 255.0f + 0.5f);
	for (i = 0; i < 4; i++)
		dst[i] = (unsigned char)(out[i] > 255 ? 255 : out[i]);
}

static void nsvgi__drawImage(NSVGrasterizer* r, const NSVGimageNode* node, const NSVGimageBitmap* bmp,
							 float tx, float ty, float scale)
{
	float dev[6], root[6], place[6], chain[6], inv[6];
	float sx, sy, ax = 0.0f, ay = 0.0f;
	float umin, umax, vmin, vmax;
	float opacity = node->opacity;
	int x, y;

	if (opacity < 0.0f) opacity = 0.0f;
	if (opacity > 1.0f) opacity = 1.0f;
	if (opacity <= 0.0f) return;

	/* preserveAspectRatio placement: source pixels -> local viewport space. */
	if (node->alignType == NSVG_ALIGN_NONE) {
		sx = node->width / (float)bmp->width;
		sy = node->height / (float)bmp->height;
	} else {
		if (node->alignType == NSVG_ALIGN_SLICE)
			sx = nsvg__maxf(node->width / (float)bmp->width, node->height / (float)bmp->height);
		else
			sx = nsvg__minf(node->width / (float)bmp->width, node->height / (float)bmp->height);
		sy = sx;
		ax = nsvg__viewAlign((float)bmp->width * sx, node->width, node->alignX);
		ay = nsvg__viewAlign((float)bmp->height * sy, node->height, node->alignY);
	}

	/* Visible source region: the placement clipped by the image's own local
	 * viewport rect, before any group transform is applied. */
	umin = -ax / sx;
	if (umin < 0.0f) umin = 0.0f;
	umax = (node->width - ax) / sx;
	if (umax > (float)bmp->width) umax = (float)bmp->width;
	vmin = -ay / sy;
	if (vmin < 0.0f) vmin = 0.0f;
	vmax = (node->height - ay) / sy;
	if (vmax > (float)bmp->height) vmax = (float)bmp->height;
	if (umin >= umax || vmin >= vmax)
		return;

	/* Full chain: source pixel -> local viewport -> group transforms -> root
	 * viewBox -> rasterize offset/scale. */
	dev[0] = scale; dev[1] = 0.0f;
	dev[2] = 0.0f;  dev[3] = scale;
	dev[4] = tx;    dev[5] = ty;
	memcpy(root, node->xform, sizeof(float) * 6);
	nsvg__xformMultiply(root, dev);
	place[0] = sx;  place[1] = 0.0f;
	place[2] = 0.0f; place[3] = sy;
	place[4] = node->x + ax; place[5] = node->y + ay;
	memcpy(chain, place, sizeof(float) * 6);
	nsvg__xformMultiply(chain, root);
	if (!nsvgi__xformInverse(inv, chain))
		return;

	for (y = 0; y < r->height; y++) {
		unsigned char* row = r->bitmap + y * r->stride;
		float fy = (float)y + 0.5f;
		for (x = 0; x < r->width; x++) {
			float fx = (float)x + 0.5f;
			float u = fx * inv[0] + fy * inv[2] + inv[4];
			float v = fx * inv[1] + fy * inv[3] + inv[5];
			if (u < umin || u >= umax || v < vmin || v >= vmax)
				continue;
			nsvgi__blendImagePixel(row + x * 4, bmp, u, v, opacity);
		}
	}
}

/* Per-shape rasterization, mirroring the body of nsvgRasterize() so images
 * can be interleaved with shapes in document order on the same target. */
static void nsvgi__rasterizeShape(NSVGrasterizer* r, NSVGshape* shape, float tx, float ty, float scale)
{
	NSVGedge* e = NULL;
	NSVGcachedPaint cache;
	int i, j;
	unsigned char paintOrder;

	if (!(shape->flags & NSVG_FLAGS_VISIBLE))
		return;

	for (j = 0; j < 3; j++) {
		paintOrder = (shape->paintOrder >> (2 * j)) & 0x03;

		if (paintOrder == NSVG_PAINT_FILL && shape->fill.type != NSVG_PAINT_NONE) {
			nsvg__resetPool(r);
			r->freelist = NULL;
			r->nedges = 0;

			nsvg__flattenShape(r, shape, scale);

			for (i = 0; i < r->nedges; i++) {
				e = &r->edges[i];
				e->x0 = tx + e->x0;
				e->y0 = (ty + e->y0) * NSVG__SUBSAMPLES;
				e->x1 = tx + e->x1;
				e->y1 = (ty + e->y1) * NSVG__SUBSAMPLES;
			}

			if (r->nedges != 0)
				qsort(r->edges, r->nedges, sizeof(NSVGedge), nsvg__cmpEdge);

			nsvg__initPaint(&cache, &shape->fill, shape->opacity);

			nsvg__rasterizeSortedEdges(r, tx, ty, scale, &cache, shape->fillRule);
		}
		if (paintOrder == NSVG_PAINT_STROKE && shape->stroke.type != NSVG_PAINT_NONE && (shape->strokeWidth * scale) > 0.01f) {
			nsvg__resetPool(r);
			r->freelist = NULL;
			r->nedges = 0;

			nsvg__flattenShapeStroke(r, shape, scale);

			for (i = 0; i < r->nedges; i++) {
				e = &r->edges[i];
				e->x0 = tx + e->x0;
				e->y0 = (ty + e->y0) * NSVG__SUBSAMPLES;
				e->x1 = tx + e->x1;
				e->y1 = (ty + e->y1) * NSVG__SUBSAMPLES;
			}

			if (r->nedges != 0)
				qsort(r->edges, r->nedges, sizeof(NSVGedge), nsvg__cmpEdge);

			nsvg__initPaint(&cache, &shape->stroke, shape->opacity);

			nsvg__rasterizeSortedEdges(r, tx, ty, scale, &cache, NSVG_FILLRULE_NONZERO);
		}
	}
}

int nsvgRasterizeWithImages(NSVGrasterizer* r, NSVGdocument* doc,
							float tx, float ty, float scale,
							unsigned char* dst, int w, int h, int stride,
							const NSVGimageResolver* resolver)
{
	NSVGidrawItem* item;
	NSVGiacquire* acquired = NULL;
	int ok = 0;
	int i, k;

	if (r == NULL || doc == NULL || dst == NULL || w <= 0 || h <= 0 || stride < w * 4)
		return 0;

	/* Validate every image node and borrow its bitmap before touching the
	 * destination buffer. Any failure leaves the caller's pixels intact. */
	for (item = doc->items; item != NULL; item = item->next) {
		NSVGimageNode* node;
		float dev[6], root[6];
		double det;
		if (item->type != NSVGI_DRAW_IMAGE || item->node == NULL)
			continue;
		node = item->node;
		if (!node->visible)
			continue;
		if (!isfinite(node->x) || !isfinite(node->y) ||
			!isfinite(node->width) || !isfinite(node->height) ||
			node->width <= 0.0f || node->height <= 0.0f)
			goto done;
		for (k = 0; k < 6; k++) {
			if (!isfinite(node->xform[k]))
				goto done;
		}
		if (resolver == NULL || resolver->acquire == NULL)
			goto done;
		if (nsvgi__acquire(&acquired, resolver, node->href) == NULL)
			goto done;
		dev[0] = scale; dev[1] = 0.0f;
		dev[2] = 0.0f;  dev[3] = scale;
		dev[4] = tx;    dev[5] = ty;
		memcpy(root, node->xform, sizeof(float) * 6);
		nsvg__xformMultiply(root, dev);
		det = (double)root[0] * root[3] - (double)root[2] * root[1];
		if (!isfinite(det) || (det > -1e-12 && det < 1e-12))
			goto done;
	}

	if (w > r->cscanline) {
		r->cscanline = w;
		r->scanline = (unsigned char*)realloc(r->scanline, w);
		if (r->scanline == NULL)
			goto done;
	}

	r->bitmap = dst;
	r->width = w;
	r->height = h;
	r->stride = stride;

	for (i = 0; i < h; i++)
		memset(&dst[i * stride], 0, w * 4);

	for (item = doc->items; item != NULL; item = item->next) {
		if (item->type == NSVGI_DRAW_SHAPE) {
			nsvgi__rasterizeShape(r, item->shape, tx, ty, scale);
		} else if (item->node != NULL && item->node->visible) {
			const NSVGimageBitmap* bmp = nsvgi__acquire(&acquired, resolver, item->node->href);
			if (bmp != NULL)
				nsvgi__drawImage(r, item->node, bmp, tx, ty, scale);
		}
	}

	nsvg__unpremultiplyAlpha(dst, w, h, stride);

	r->bitmap = NULL;
	r->width = 0;
	r->height = 0;
	r->stride = 0;
	ok = 1;

done:
	nsvgi__releaseAll(acquired, resolver);
	return ok;
}
