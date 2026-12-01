/*
** Example/layer_boolean.c
**
** Demonstrates the layered boolean entry of libtess2: three overlapping
** rectangles are collected as three independent material layers, the shared
** sweep classifies every arrangement cell by its per-layer occupancy mask,
** and the accepted union is rasterized into a binary P6 PPM image whose color
** encodes the mask of each output triangle.
**
** Usage:
**   layer_boolean <output.ppm>
**
** The program uses only the C standard library plus the libtess2 public API.
*/

#include "tesselator.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define IMG_W 320
#define IMG_H 320

/* Colors indexed by the 3-bit layer occupancy mask. */
static const unsigned char PALETTE[8][3] = {
	{ 20, 22, 28 },    /* mask 0: exterior / background */
	{ 231, 76, 60 },   /* bit 0 only: layer A */
	{ 46, 204, 113 },  /* bit 1 only: layer B */
	{ 241, 196, 15 },  /* bits 0,1: A + B */
	{ 52, 152, 219 },  /* bit 2 only: layer C */
	{ 230, 126, 200 }, /* bits 0,2: A + C */
	{ 26, 188, 156 },  /* bits 1,2: B + C */
	{ 248, 248, 248 }, /* bits 0,1,2: A + B + C */
};

typedef struct { double x, y; } DPt;

static double edgeSign(double ax, double ay, double bx, double by,
					   double px, double py)
{
	return (px - ax) * (by - ay) - (py - ay) * (bx - ax);
}

/* Rasterize one CCW-or-CW triangle into the RGB framebuffer.  The test is
** sign-agnostic so the y-flip used for PPM row order does not matter. */
static void fillTriangle(unsigned char *fb, int w, int h,
						 DPt a, DPt b, DPt c, const unsigned char color[3])
{
	double minX = a.x < b.x ? (a.x < c.x ? a.x : c.x) : (b.x < c.x ? b.x : c.x);
	double maxX = a.x > b.x ? (a.x > c.x ? a.x : c.x) : (b.x > c.x ? b.x : c.x);
	double minY = a.y < b.y ? (a.y < c.y ? a.y : c.y) : (b.y < c.y ? b.y : c.y);
	double maxY = a.y > b.y ? (a.y > c.y ? a.y : c.y) : (b.y > c.y ? b.y : c.y);
	int x0 = (int)minX;
	int x1 = (int)(maxX + 1.0);
	int y0 = (int)minY;
	int y1 = (int)(maxY + 1.0);
	if (x0 < 0) x0 = 0;
	if (y0 < 0) y0 = 0;
	if (x1 > w - 1) x1 = w - 1;
	if (y1 > h - 1) y1 = h - 1;
	{
		int x, y;
		for (y = y0; y <= y1; ++y) {
			for (x = x0; x <= x1; ++x) {
			double px = x + 0.5, py = y + 0.5;
			double w0 = edgeSign(a.x, a.y, b.x, b.y, px, py);
			double w1 = edgeSign(b.x, b.y, c.x, c.y, px, py);
			double w2 = edgeSign(c.x, c.y, a.x, a.y, px, py);
			int inside = (w0 >= -1e-6 && w1 >= -1e-6 && w2 >= -1e-6) ||
						 (w0 <=  1e-6 && w1 <=  1e-6 && w2 <=  1e-6);
			if (inside) {
				unsigned char *dst = fb + (size_t)(y * w + x) * 3;
				dst[0] = color[0];
				dst[1] = color[1];
				dst[2] = color[2];
			}
			}
		}
	}
}

int main(int argc, char **argv)
{
	static const TESSreal rectA[8] = { 0, 0, 5, 0, 5, 5, 0, 5 };
	static const TESSreal rectB[8] = { 3, 1, 8, 1, 8, 6, 3, 6 };
	static const TESSreal rectC[8] = { 1, 3, 4, 3, 4, 9, 1, 9 };
	static const int rules[3] = {
		TESS_WINDING_NONZERO, TESS_WINDING_NONZERO, TESS_WINDING_NONZERO
	};
	/* Keep every non-empty mask; accept[0] must stay 0. */
	unsigned char accept[8] = { 0, 1, 1, 1, 1, 1, 1, 1 };
	static const TESSreal normal[3] = { 0, 0, 1 };

	TESStesselator *tess;
	const TESSreal *verts;
	const TESSindex *elems;
	const unsigned int *masks;
	unsigned char *fb;
	FILE *out;
	int elemCount, vertCount, i;
	double xmin = 0.0, xmax = 8.0, ymin = 0.0, ymax = 9.0;

	if (argc < 2) {
		fprintf(stderr, "usage: %s <output.ppm>\n", argv[0]);
		return 2;
	}

	tess = tessNewTess(NULL);
	if (!tess) {
		fprintf(stderr, "tessNewTess failed\n");
		return 1;
	}

	/* Three intersecting regions, each its own layer. */
	tessAddContourLayer(tess, 0, 2, rectA, 2 * (int)sizeof(TESSreal), 4);
	tessAddContourLayer(tess, 1, 2, rectB, 2 * (int)sizeof(TESSreal), 4);
	tessAddContourLayer(tess, 2, 2, rectC, 2 * (int)sizeof(TESSreal), 4);

	if (!tessTesselateLayers(tess, 3, rules, accept, TESS_POLYGONS, 3, 2, normal)) {
		fprintf(stderr, "tessTesselateLayers failed status=%d\n",
				(int)tessGetStatus(tess));
		tessDeleteTess(tess);
		return 1;
	}

	elemCount = tessGetElementCount(tess);
	vertCount = tessGetVertexCount(tess);
	verts = tessGetVertices(tess);
	elems = tessGetElements(tess);
	masks = tessGetElementLayerMasks(tess);
	if (elemCount <= 0 || vertCount <= 0 || !verts || !elems || !masks) {
		fprintf(stderr, "unexpected empty result (elements=%d)\n", elemCount);
		tessDeleteTess(tess);
		return 1;
	}

	fb = (unsigned char *)malloc((size_t)IMG_W * IMG_H * 3);
	if (!fb) {
		fprintf(stderr, "framebuffer allocation failed\n");
		tessDeleteTess(tess);
		return 1;
	}
	for (i = 0; i < IMG_W * IMG_H * 3; ++i)
		fb[i] = PALETTE[0][i % 3];

	for (i = 0; i < elemCount; ++i) {
		TESSindex ia = elems[i * 3 + 0];
		TESSindex ib = elems[i * 3 + 1];
		TESSindex ic = elems[i * 3 + 2];
		unsigned int mask = masks[i];
		DPt sa, sb, sc;
		const unsigned char *color;
		if (ia < 0 || ib < 0 || ic < 0 ||
			ia >= vertCount || ib >= vertCount || ic >= vertCount ||
			mask > 7)
			continue;
		color = PALETTE[mask];
		/* World XY -> pixel coordinates; PPM row 0 is the top, so flip y. */
		sa.x = ((double)verts[2 * ia] - xmin) / (xmax - xmin) * (IMG_W - 1);
		sa.y = (1.0 - ((double)verts[2 * ia + 1] - ymin) / (ymax - ymin)) * (IMG_H - 1);
		sb.x = ((double)verts[2 * ib] - xmin) / (xmax - xmin) * (IMG_W - 1);
		sb.y = (1.0 - ((double)verts[2 * ib + 1] - ymin) / (ymax - ymin)) * (IMG_H - 1);
		sc.x = ((double)verts[2 * ic] - xmin) / (xmax - xmin) * (IMG_W - 1);
		sc.y = (1.0 - ((double)verts[2 * ic + 1] - ymin) / (ymax - ymin)) * (IMG_H - 1);
		fillTriangle(fb, IMG_W, IMG_H, sa, sb, sc, color);
	}

	out = fopen(argv[1], "wb");
	if (!out) {
		fprintf(stderr, "cannot open %s for writing\n", argv[1]);
		free(fb);
		tessDeleteTess(tess);
		return 1;
	}
	if (fprintf(out, "P6\n%d %d\n255\n", IMG_W, IMG_H) < 0 ||
		fwrite(fb, 1, (size_t)IMG_W * IMG_H * 3, out) !=
			(size_t)IMG_W * IMG_H * 3) {
		fprintf(stderr, "failed writing PPM data\n");
		fclose(out);
		free(fb);
		tessDeleteTess(tess);
		return 1;
	}
	if (fclose(out) != 0) {
		fprintf(stderr, "failed closing %s\n", argv[1]);
		free(fb);
		tessDeleteTess(tess);
		return 1;
	}

	free(fb);
	tessDeleteTess(tess);
	printf("LAYER_PPM_WRITTEN %s %dx%d elements=%d\n", argv[1], IMG_W, IMG_H, elemCount);
	return 0;
}
