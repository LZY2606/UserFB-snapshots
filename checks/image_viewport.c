/*
 * Review checks for the explicit <image> support in src/nsvg_image.c.
 *
 * Uses a two color in-memory image with a transparent red corner pixel
 * (hidden color must never bleed through). Expectations are computed with an
 * independent premultiplied pixel formula derived straight from the SVG
 * parameters. Registered as normal/boundary/compatibility cases for the
 * task_review driver; no main() here.
 */

#include "task_review/check.h"
#include "src/nsvg_image.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define IMG_W 4
#define IMG_H 4
#define PI 3.14159265358979323846

/* Two colors, plus a transparent pixel with a hidden red color at (0,0). */
static unsigned char g_pixels[IMG_H * IMG_W * 4];

static void reset_pixels(void)
{
	int x, y;
	for (y = 0; y < IMG_H; y++) {
		for (x = 0; x < IMG_W; x++) {
			unsigned char* p = g_pixels + (y * IMG_W + x) * 4;
			if (x < IMG_W / 2) {
				p[0] = 10; p[1] = 200; p[2] = 20;	/* green half */
			} else {
				p[0] = 30; p[1] = 40; p[2] = 210;	/* blue half */
			}
			p[3] = 255;
		}
	}
	g_pixels[0] = 255; g_pixels[1] = 0; g_pixels[2] = 0; g_pixels[3] = 0; /* transparent red corner */
}

typedef struct TestResolver {
	int acquires;
	int releases;
} TestResolver;

static int test_acquire(void* ud, const char* href, NSVGimageBitmap* out)
{
	TestResolver* tr = (TestResolver*)ud;
	if (strcmp(href, "mem:two") != 0)
		return 0;
	tr->acquires++;
	out->width = IMG_W;
	out->height = IMG_H;
	out->stride = IMG_W * 4;
	out->data = g_pixels;
	return 1;
}

static void test_release(void* ud, const char* href, const NSVGimageBitmap* bitmap)
{
	TestResolver* tr = (TestResolver*)ud;
	(void)href;
	(void)bitmap;
	tr->releases++;
}

static void make_resolver(TestResolver* tr, NSVGimageResolver* res)
{
	memset(tr, 0, sizeof(*tr));
	res->userdata = tr;
	res->acquire = test_acquire;
	res->release = test_release;
}

/* Independent premultiplied bilinear sample of g_pixels at source coordinate
 * (u,v), clamped to the source edges. Returns premultiplied RGBA in 0..255. */
static void sample_premul(double u, double v, double out[4])
{
	double fx = u - 0.5, fy = v - 0.5;
	int ix = (int)floor(fx), iy = (int)floor(fy);
	double tx = fx - ix, ty = fy - iy;
	int xs[2], ys[2], i, j, k;
	xs[0] = ix < 0 ? 0 : (ix > IMG_W - 1 ? IMG_W - 1 : ix);
	xs[1] = ix + 1 < 0 ? 0 : (ix + 1 > IMG_W - 1 ? IMG_W - 1 : ix + 1);
	ys[0] = iy < 0 ? 0 : (iy > IMG_H - 1 ? IMG_H - 1 : iy);
	ys[1] = iy + 1 < 0 ? 0 : (iy + 1 > IMG_H - 1 ? IMG_H - 1 : iy + 1);
	for (k = 0; k < 4; k++) out[k] = 0.0;
	for (j = 0; j < 2; j++) {
		for (i = 0; i < 2; i++) {
			const unsigned char* p = g_pixels + (ys[j] * IMG_W + xs[i]) * 4;
			double w = (i ? tx : 1.0 - tx) * (j ? ty : 1.0 - ty);
			double a = p[3];
			out[0] += w * p[0] * a / 255.0;
			out[1] += w * p[1] * a / 255.0;
			out[2] += w * p[2] * a / 255.0;
			out[3] += w * a;
		}
	}
}

/* Source-over of a premultiplied sample (scaled by opacity) onto an opaque
 * background, matching the target's final non-premultiplied format. */
static void expect_over(const double src[4], double opacity, const unsigned char bg[3], unsigned char out[3])
{
	double s[4];
	double ia;
	int k;
	for (k = 0; k < 4; k++) s[k] = src[k] * opacity;
	ia = (255.0 - s[3]) / 255.0;
	for (k = 0; k < 3; k++) {
		double v = s[k] + ia * bg[k];
		int iv = (int)floor(v + 0.5);
		if (iv < 0) iv = 0;
		if (iv > 255) iv = 255;
		out[k] = (unsigned char)iv;
	}
}

static int px_eq(const unsigned char* buf, int w, int x, int y, const unsigned char exp[3], int tol)
{
	const unsigned char* p = buf + (y * w + x) * 4;
	return abs(p[0] - exp[0]) <= tol && abs(p[1] - exp[1]) <= tol &&
	       abs(p[2] - exp[2]) <= tol && p[3] == 255;
}

static void fill_sentinel(unsigned char* buf, int n)
{
	int i;
	for (i = 0; i < n; i++)
		buf[i] = (unsigned char)(0xA5 ^ (i * 37 + 11));
}

/* ------------------------------------------------------------------ */
/* normal                                                              */
/* ------------------------------------------------------------------ */

/* Vector shape sandwiched between two image viewports reusing one href,
 * node opacity, and one borrow per href per draw. */
static int case_order_and_opacity(void)
{
	static char svg[] =
		"<svg xmlns='http://www.w3.org/2000/svg' width='10' height='6' viewBox='0 0 10 6'>"
		"<rect x='0' y='0' width='10' height='6' fill='#102030'/>"
		"<image href='mem:two' x='1' y='1' width='4' height='4'/>"
		"<rect x='3' y='2' width='2' height='2' fill='#ddaa44'/>"
		"<image href='mem:two' x='6' y='1' width='4' height='4' opacity='0.5'/>"
		"</svg>";
	static const unsigned char bg[3] = {16, 32, 48};
	static const unsigned char front[3] = {221, 170, 68};
	unsigned char buf[10 * 6 * 4];
	unsigned char exp[3];
	double s[4];
	TestResolver tr;
	NSVGimageResolver res;
	NSVGdocument* doc;
	NSVGrasterizer* rast;
	int ok;

	reset_pixels();
	make_resolver(&tr, &res);
	doc = nsvgParseWithImages(svg, "px", 96.0f);
	TASK_CHECK(doc != NULL);
	rast = nsvgCreateRasterizer();
	TASK_CHECK(rast != NULL);
	ok = nsvgRasterizeWithImages(rast, doc, 0, 0, 1.0f, buf, 10, 6, 10 * 4, &res);
	TASK_CHECK(ok);
	/* Same href in two viewports: borrowed once, released once. */
	TASK_CHECK(tr.acquires == 1);
	TASK_CHECK(tr.releases == 1);

	/* Transparent red corner: only the background may show through. */
	sample_premul(0.5, 0.5, s);
	expect_over(s, 1.0, bg, exp);
	TASK_CHECK(px_eq(buf, 10, 1, 1, exp, 1));
	TASK_CHECK(px_eq(buf, 10, 1, 1, bg, 1));

	/* Image over the background layer. */
	sample_premul(1.5, 0.5, s);
	expect_over(s, 1.0, bg, exp);
	TASK_CHECK(px_eq(buf, 10, 2, 1, exp, 1));
	sample_premul(3.5, 0.5, s);
	expect_over(s, 1.0, bg, exp);
	TASK_CHECK(px_eq(buf, 10, 4, 1, exp, 1));

	/* The middle vector rect is drawn after the first image... */
	TASK_CHECK(px_eq(buf, 10, 3, 2, front, 0));
	TASK_CHECK(px_eq(buf, 10, 4, 3, front, 0));
	/* ...while its neighbour keeps the image color. */
	sample_premul(1.5, 1.5, s);
	expect_over(s, 1.0, bg, exp);
	TASK_CHECK(px_eq(buf, 10, 2, 2, exp, 1));

	/* Second viewport of the same image, with node opacity 0.5. */
	sample_premul(0.5, 0.5, s);
	expect_over(s, 0.5, bg, exp);
	TASK_CHECK(px_eq(buf, 10, 6, 1, exp, 1));
	sample_premul(1.5, 0.5, s);
	expect_over(s, 0.5, bg, exp);
	TASK_CHECK(px_eq(buf, 10, 7, 1, exp, 1));
	sample_premul(3.5, 3.5, s);
	expect_over(s, 0.5, bg, exp);
	TASK_CHECK(px_eq(buf, 10, 9, 4, exp, 1));

	nsvgDeleteRasterizer(rast);
	nsvgDeleteWithImages(doc);
	return 0;
}

/* The next draw re-acquires and sees replaced pixels. */
static int case_reacquire_sees_replacement(void)
{
	static char svg[] =
		"<svg xmlns='http://www.w3.org/2000/svg' width='4' height='4' viewBox='0 0 4 4'>"
		"<image href='mem:two' x='0' y='0' width='4' height='4'/>"
		"</svg>";
	static const unsigned char bg[3] = {0, 0, 0};
	unsigned char buf[4 * 4 * 4];
	unsigned char exp[3];
	double s[4];
	TestResolver tr;
	NSVGimageResolver res;
	NSVGdocument* doc;
	NSVGrasterizer* rast;
	int i;

	reset_pixels();
	make_resolver(&tr, &res);
	doc = nsvgParseWithImages(svg, "px", 96.0f);
	TASK_CHECK(doc != NULL);
	rast = nsvgCreateRasterizer();
	TASK_CHECK(rast != NULL);

	TASK_CHECK(nsvgRasterizeWithImages(rast, doc, 0, 0, 1.0f, buf, 4, 4, 4 * 4, &res));
	sample_premul(1.5, 0.5, s);
	expect_over(s, 1.0, bg, exp);
	TASK_CHECK(px_eq(buf, 4, 1, 0, exp, 1));
	TASK_CHECK(buf[(0 * 4 + 1) * 4 + 1] == 200); /* green channel as parsed */

	/* Replace the pixel content behind the same href. */
	for (i = 0; i < IMG_W * IMG_H * 4; i += 4) {
		g_pixels[i + 0] = 200;
		g_pixels[i + 1] = 100;
		g_pixels[i + 2] = 50;
		g_pixels[i + 3] = 255;
	}
	TASK_CHECK(nsvgRasterizeWithImages(rast, doc, 0, 0, 1.0f, buf, 4, 4, 4 * 4, &res));
	sample_premul(1.5, 0.5, s);
	expect_over(s, 1.0, bg, exp);
	TASK_CHECK(px_eq(buf, 4, 1, 0, exp, 1));
	TASK_CHECK(buf[(0 * 4 + 1) * 4 + 0] == 200 && buf[(0 * 4 + 1) * 4 + 2] == 50);

	/* Each draw borrowed and released exactly once. */
	TASK_CHECK(tr.acquires == 2);
	TASK_CHECK(tr.releases == 2);

	nsvgDeleteRasterizer(rast);
	nsvgDeleteWithImages(doc);
	return 0;
}

/* ------------------------------------------------------------------ */
/* boundary                                                            */
/* ------------------------------------------------------------------ */

/* slice clips to the image's own local viewport rect before the group
 * rotation, not to the rotated bounding box. */
static int case_slice_clip_rotated(void)
{
	static char svg[] =
		"<svg xmlns='http://www.w3.org/2000/svg' width='10' height='10' viewBox='0 0 10 10'>"
		"<rect x='0' y='0' width='10' height='10' fill='#102030'/>"
		"<g transform='translate(5 5) rotate(45)'>"
		"<image href='mem:two' x='-2' y='-1' width='4' height='2' preserveAspectRatio='xMidYMid slice'/>"
		"</g>"
		"</svg>";
	static const unsigned char bg[3] = {16, 32, 48};
	unsigned char buf[10 * 10 * 4];
	unsigned char exp[3];
	double s[4];
	TestResolver tr;
	NSVGimageResolver res;
	NSVGdocument* doc;
	NSVGrasterizer* rast;
	int px, py;
	double dx, dy, lx, ly, c, sn;

	reset_pixels();
	make_resolver(&tr, &res);
	doc = nsvgParseWithImages(svg, "px", 96.0f);
	TASK_CHECK(doc != NULL);
	rast = nsvgCreateRasterizer();
	TASK_CHECK(rast != NULL);
	TASK_CHECK(nsvgRasterizeWithImages(rast, doc, 0, 0, 1.0f, buf, 10, 10, 10 * 4, &res));
	TASK_CHECK(tr.acquires == 1 && tr.releases == 1);

	c = cos(PI / 4.0);
	sn = sin(PI / 4.0);
	for (py = 0; py < 10; py++) {
		for (px = 0; px < 10; px++) {
			/* Independent model: local = rotate(-45) * (device - (5,5));
			 * the slice clip is the axis aligned local rect [-2,2)x[-1,1). */
			dx = px + 0.5 - 5.0;
			dy = py + 0.5 - 5.0;
			lx = c * dx + sn * dy;
			ly = -sn * dx + c * dy;
			if (lx >= -2.0 && lx < 2.0 && ly >= -1.0 && ly < 1.0) {
				sample_premul(lx + 2.0, ly + 2.0, s);
				expect_over(s, 1.0, bg, exp);
			} else {
				exp[0] = bg[0]; exp[1] = bg[1]; exp[2] = bg[2];
			}
			TASK_CHECK(px_eq(buf, 10, px, py, exp, 1));
		}
	}
	/* Explicitly: (5,3) sits inside the rotated bounding box of the unclipped
	 * 4x4 placement, but outside the local slice viewport -> background. */
	TASK_CHECK(px_eq(buf, 10, 5, 3, bg, 0));
	TASK_CHECK(px_eq(buf, 10, 3, 5, bg, 0));

	nsvgDeleteRasterizer(rast);
	nsvgDeleteWithImages(doc);
	return 0;
}

/* meet letterbox stays transparent for all nine alignments, none stretches. */
static int case_meet_letterbox_and_none(void)
{
	static const char* aligns[9] = {
		"xMinYMin", "xMidYMin", "xMaxYMin",
		"xMinYMid", "xMidYMid", "xMaxYMid",
		"xMinYMax", "xMidYMax", "xMaxYMax"
	};
	static const unsigned char bg[3] = {16, 32, 48};
	char svg[512];
	unsigned char buf[10 * 8 * 4];
	unsigned char exp[3];
	double s[4];
	TestResolver tr;
	NSVGimageResolver res;
	NSVGdocument* doc;
	NSVGrasterizer* rast;
	int k, px, py;

	reset_pixels();
	make_resolver(&tr, &res);
	rast = nsvgCreateRasterizer();
	TASK_CHECK(rast != NULL);

	for (k = 0; k < 9; k++) {
		int alignX = k % 3; /* 0=min 1=mid 2=max */
		int alignY = k / 3;
		/* Two viewport orientations so both axes see a letterbox. */
		int cfg;
		for (cfg = 0; cfg < 2; cfg++) {
			double vx = 2.0, vy = cfg == 0 ? 1.0 : 0.0;
			double vw = cfg == 0 ? 7.0 : 5.0;
			double vh = cfg == 0 ? 5.0 : 7.0;
			double sc = vw / IMG_W < vh / IMG_H ? vw / IMG_W : vh / IMG_H; /* meet */
			double pw = IMG_W * sc, ph = IMG_H * sc;
			double ax = alignX == 0 ? 0.0 : (alignX == 1 ? (vw - pw) / 2.0 : vw - pw);
			double ay = alignY == 0 ? 0.0 : (alignY == 1 ? (vh - ph) / 2.0 : vh - ph);
			double x0 = vx + ax, y0 = vy + ay;
			snprintf(svg, sizeof(svg),
				"<svg xmlns='http://www.w3.org/2000/svg' width='10' height='8' viewBox='0 0 10 8'>"
				"<rect x='0' y='0' width='10' height='8' fill='#102030'/>"
				"<image href='mem:two' x='%g' y='%g' width='%g' height='%g' preserveAspectRatio='%s meet'/>"
				"</svg>", vx, vy, vw, vh, aligns[k]);
			doc = nsvgParseWithImages(svg, "px", 96.0f);
			TASK_CHECK(doc != NULL);
			TASK_CHECK(nsvgRasterizeWithImages(rast, doc, 0, 0, 1.0f, buf, 10, 8, 10 * 4, &res));
			/* Probe the viewport corners, the placement edges and the center. */
			for (py = 0; py < 8; py++) {
				for (px = 0; px < 10; px++) {
					double u = (px + 0.5 - x0) / sc;
					double v = (py + 0.5 - y0) / sc;
					if (u >= 0.0 && u < IMG_W && v >= 0.0 && v < IMG_H) {
						sample_premul(u, v, s);
						expect_over(s, 1.0, bg, exp);
					} else {
						exp[0] = bg[0]; exp[1] = bg[1]; exp[2] = bg[2];
					}
					TASK_CHECK(px_eq(buf, 10, px, py, exp, 1));
				}
			}
			nsvgDeleteWithImages(doc);
		}
	}

	/* preserveAspectRatio='none': non-uniform stretch, edge clamping. */
	snprintf(svg, sizeof(svg),
		"<svg xmlns='http://www.w3.org/2000/svg' width='10' height='8' viewBox='0 0 10 8'>"
		"<rect x='0' y='0' width='10' height='8' fill='#102030'/>"
		"<image href='mem:two' x='2' y='1' width='6' height='5' preserveAspectRatio='none'/>"
		"</svg>");
	doc = nsvgParseWithImages(svg, "px", 96.0f);
	TASK_CHECK(doc != NULL);
	TASK_CHECK(nsvgRasterizeWithImages(rast, doc, 0, 0, 1.0f, buf, 10, 8, 10 * 4, &res));
	for (py = 0; py < 8; py++) {
		for (px = 0; px < 10; px++) {
			double u = (px + 0.5 - 2.0) / 1.5;
			double v = (py + 0.5 - 1.0) / 1.25;
			if (u >= 0.0 && u < IMG_W && v >= 0.0 && v < IMG_H) {
				sample_premul(u, v, s);
				expect_over(s, 1.0, bg, exp);
			} else {
				exp[0] = bg[0]; exp[1] = bg[1]; exp[2] = bg[2];
			}
			TASK_CHECK(px_eq(buf, 10, px, py, exp, 1));
		}
	}
	nsvgDeleteWithImages(doc);

	nsvgDeleteRasterizer(rast);
	return 0;
}

/* ------------------------------------------------------------------ */
/* compatibility                                                       */
/* ------------------------------------------------------------------ */

/* Stock nsvgParse/nsvgRasterize and the shape chain stay usable; documents
 * without images draw fine without a resolver. */
static int case_stock_chain_intact(void)
{
	static char svg[] =
		"<svg xmlns='http://www.w3.org/2000/svg' width='8' height='6' viewBox='0 0 8 6'>"
		"<rect x='0' y='0' width='8' height='6' fill='#224466'/>"
		"<image href='memory:two_colors' x='1' y='1' width='6' height='4'/>"
		"<rect x='5' y='1' width='2' height='3' fill='#ddaa44'/>"
		"</svg>";
	static char svg2[] =
		"<svg xmlns='http://www.w3.org/2000/svg' width='2' height='2' viewBox='0 0 2 2'>"
		"<rect x='0' y='0' width='2' height='2' fill='#224466'/>"
		"</svg>";
	unsigned char rgba[8 * 6 * 4] = {0};
	unsigned char small[2 * 2 * 4] = {0};
	NSVGimage* image;
	NSVGshape* shape;
	NSVGdocument* doc;
	NSVGrasterizer* rast;
	unsigned count = 0;

	/* Stock parser ignores the image element, shape chain unchanged. */
	image = nsvgParse(svg, "px", 96.0f);
	TASK_CHECK(image != NULL);
	TASK_CHECK(image->width == 8.0f && image->height == 6.0f);
	for (shape = image->shapes; shape != NULL; shape = shape->next) ++count;
	TASK_CHECK(count == 2);
	rast = nsvgCreateRasterizer();
	TASK_CHECK(rast != NULL);
	nsvgRasterize(rast, image, 0, 0, 1, rgba, 8, 6, 8 * 4);
	TASK_CHECK(rgba[(2 * 8 + 2) * 4 + 0] == 34 && rgba[(2 * 8 + 2) * 4 + 1] == 68 &&
	           rgba[(2 * 8 + 2) * 4 + 2] == 102 && rgba[(2 * 8 + 2) * 4 + 3] == 255);
	TASK_CHECK(rgba[(2 * 8 + 5) * 4 + 0] == 221 && rgba[(2 * 8 + 5) * 4 + 1] == 170 &&
	           rgba[(2 * 8 + 5) * 4 + 2] == 68 && rgba[(2 * 8 + 5) * 4 + 3] == 255);
	nsvgDelete(image);

	/* Document without images draws without any resolver. */
	doc = nsvgParseWithImages(svg2, "px", 96.0f);
	TASK_CHECK(doc != NULL);
	TASK_CHECK(nsvgRasterizeWithImages(rast, doc, 0, 0, 1.0f, small, 2, 2, 2 * 4, NULL));
	TASK_CHECK(small[0] == 34 && small[1] == 68 && small[2] == 102 && small[3] == 255);
	nsvgDeleteWithImages(doc);

	nsvgDeleteRasterizer(rast);
	return 0;
}

/* Failures keep the caller's pixels and release what was borrowed. */
static int case_failure_preserves_buffer(void)
{
	static char svg_missing[] =
		"<svg xmlns='http://www.w3.org/2000/svg' width='4' height='4' viewBox='0 0 4 4'>"
		"<rect x='0' y='0' width='4' height='4' fill='#102030'/>"
		"<image href='mem:two' x='0' y='0' width='2' height='2'/>"
		"<image href='mem:gone' x='2' y='2' width='2' height='2'/>"
		"</svg>";
	static char svg_both_href[] =
		"<svg xmlns='http://www.w3.org/2000/svg' width='4' height='4' viewBox='0 0 4 4'>"
		"<image xlink:href='mem:gone' href='mem:two' x='0' y='0' width='4' height='4'/>"
		"</svg>";
	static char svg_bad_viewport[] =
		"<svg xmlns='http://www.w3.org/2000/svg' width='4' height='4' viewBox='0 0 4 4'>"
		"<image href='mem:two' x='0' y='0' width='0' height='4'/>"
		"</svg>";
	static char svg_singular[] =
		"<svg xmlns='http://www.w3.org/2000/svg' width='4' height='4' viewBox='0 0 4 4'>"
		"<g transform='scale(0)'>"
		"<image href='mem:two' x='0' y='0' width='4' height='4'/>"
		"</g>"
		"</svg>";
	unsigned char buf[4 * 4 * 4];
	unsigned char keep[4 * 4 * 4];
	TestResolver tr;
	NSVGimageResolver res;
	NSVGdocument* doc;
	NSVGrasterizer* rast;

	reset_pixels();
	make_resolver(&tr, &res);
	rast = nsvgCreateRasterizer();
	TASK_CHECK(rast != NULL);

	/* The last image cannot be resolved: draw fails, buffer untouched, and
	 * the bitmap borrowed earlier in the same call is released again. */
	fill_sentinel(buf, sizeof(buf));
	memcpy(keep, buf, sizeof(buf));
	doc = nsvgParseWithImages(svg_missing, "px", 96.0f);
	TASK_CHECK(doc != NULL);
	TASK_CHECK(!nsvgRasterizeWithImages(rast, doc, 0, 0, 1.0f, buf, 4, 4, 4 * 4, &res));
	TASK_CHECK(memcmp(buf, keep, sizeof(buf)) == 0);
	TASK_CHECK(tr.acquires == 1);
	TASK_CHECK(tr.releases == 1);
	nsvgDeleteWithImages(doc);

	/* href wins over xlink:href when both are present. */
	make_resolver(&tr, &res);
	doc = nsvgParseWithImages(svg_both_href, "px", 96.0f);
	TASK_CHECK(doc != NULL);
	TASK_CHECK(nsvgRasterizeWithImages(rast, doc, 0, 0, 1.0f, buf, 4, 4, 4 * 4, &res));
	TASK_CHECK(tr.acquires == 1 && tr.releases == 1);
	TASK_CHECK(buf[(1 * 4 + 1) * 4 + 1] == 200); /* green from mem:two */
	nsvgDeleteWithImages(doc);

	/* Invalid viewport: fails before any borrow, buffer untouched. */
	make_resolver(&tr, &res);
	fill_sentinel(buf, sizeof(buf));
	doc = nsvgParseWithImages(svg_bad_viewport, "px", 96.0f);
	TASK_CHECK(doc != NULL);
	TASK_CHECK(!nsvgRasterizeWithImages(rast, doc, 0, 0, 1.0f, buf, 4, 4, 4 * 4, &res));
	TASK_CHECK(memcmp(buf, keep, sizeof(buf)) == 0);
	TASK_CHECK(tr.acquires == 0 && tr.releases == 0);
	nsvgDeleteWithImages(doc);

	/* Non-invertible image transform: fails, borrow released. */
	make_resolver(&tr, &res);
	fill_sentinel(buf, sizeof(buf));
	doc = nsvgParseWithImages(svg_singular, "px", 96.0f);
	TASK_CHECK(doc != NULL);
	TASK_CHECK(!nsvgRasterizeWithImages(rast, doc, 0, 0, 1.0f, buf, 4, 4, 4 * 4, &res));
	TASK_CHECK(memcmp(buf, keep, sizeof(buf)) == 0);
	TASK_CHECK(tr.acquires == 1 && tr.releases == 1);
	nsvgDeleteWithImages(doc);

	nsvgDeleteRasterizer(rast);
	return 0;
}

const struct task_case task_cases[] = {
	{"normal", "order_and_opacity", case_order_and_opacity},
	{"normal", "reacquire_sees_replacement", case_reacquire_sees_replacement},
	{"boundary", "slice_clip_rotated", case_slice_clip_rotated},
	{"boundary", "meet_letterbox_and_none", case_meet_letterbox_and_none},
	{"compatibility", "stock_chain_intact", case_stock_chain_intact},
	{"compatibility", "failure_preserves_buffer", case_failure_preserves_buffer},
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
