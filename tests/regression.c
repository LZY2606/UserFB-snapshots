/*
 * Regression tests for local <symbol>/<use> support in NanoSVG.
 *
 * Registered through task_support/check.h (task_cases / task_case_count) and
 * driven by task_support/driver.c via `bash task_support/run.sh target`.
 *
 * The cases exercise, entirely offline with plain vector primitives:
 *   - two <use> instances of one two-part indicator symbol at different
 *     aspect ratios (xMidYMid meet and none), with positive/negative pixels;
 *   - forward references, xlink:href, per-instance transform/x/y placement;
 *   - fill/stroke inheritance from the instance while declaration-level
 *     paint stays authoritative, and objectBoundingBox gradients evaluated
 *     against each object's local range;
 *   - recursive symbol->use branches, reference-cycle pruning (only the
 *     cycle-forming branch is dropped), and recognizable missing '#id's.
 */

#include "task_support/check.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NANOSVG_IMPLEMENTATION
#define NANOSVGRAST_IMPLEMENTATION
#include "nanosvg.h"
#include "nanosvgrast.h"

/* ------------------------------------------------------------------ helpers */

static NSVGimage* task_parse_svg(const char* text)
{
	char* buf = (char*)malloc(strlen(text) + 1);
	NSVGimage* img;
	if (buf == NULL)
		return NULL;
	strcpy(buf, text);
	img = nsvgParse(buf, "px", 96);
	free(buf);
	return img;
}

static unsigned char* task_render(NSVGimage* img, int w, int h)
{
	unsigned char* px = (unsigned char*)calloc((size_t)w * (size_t)h * 4, 1);
	NSVGrasterizer* rast;
	if (px == NULL)
		return NULL;
	rast = nsvgCreateRasterizer();
	if (rast == NULL) {
		free(px);
		return NULL;
	}
	/* Root SVGs below use a 1:1 viewBox, so scale=1/tx=ty=0 maps user units
	   straight onto device pixels. */
	nsvgRasterize(rast, img, 0.0f, 0.0f, 1.0f, px, w, h, w * 4);
	nsvgDeleteRasterizer(rast);
	return px;
}

static const unsigned char* task_px(const unsigned char* px, int w, int x, int y)
{
	return &px[((size_t)y * (size_t)w + (size_t)x) * 4];
}

static int task_color_at(const unsigned char* px, int w, int x, int y,
						int r, int g, int b, int tol)
{
	const unsigned char* p = task_px(px, w, x, y);
	return p[3] >= 240 &&
		abs((int)p[0] - r) <= tol &&
		abs((int)p[1] - g) <= tol &&
		abs((int)p[2] - b) <= tol;
}

static int task_clear_at(const unsigned char* px, int w, int x, int y)
{
	const unsigned char* p = task_px(px, w, x, y);
	return p[3] <= 8 && p[0] == 0 && p[1] == 0 && p[2] == 0;
}

static int task_chan_in(const unsigned char* px, int w, int x, int y,
						int c, int lo, int hi)
{
	const unsigned char* p = task_px(px, w, x, y);
	return p[3] >= 240 && (int)p[c] >= lo && (int)p[c] <= hi;
}

static int task_count_shapes(NSVGimage* img)
{
	int n = 0;
	NSVGshape* s;
	for (s = img->shapes; s != NULL; s = s->next)
		n++;
	return n;
}

/* ------------------------------------------------------- group: instances */

/*
 * The card indicator: one symbol with a dark base path and an unpainted lamp
 * (color supplied by each <use>). Two instances use the same viewBox with
 * xMidYMid meet but viewports of very different aspect ratios:
 *   A: 40x20 (2:1, matches the 20x10 viewBox exactly, scale 2)
 *   B: 20x40 (1:2, uniform scale 1 with vertical centering letterbox)
 */
static int case_two_aspect_ratios(void)
{
	static const char svg[] =
		"<svg xmlns='http://www.w3.org/2000/svg' width='220' height='120' "
		"viewBox='0 0 220 120'>"
		"<defs>"
		"<symbol id='lamp' viewBox='0 0 20 10' preserveAspectRatio='xMidYMid meet'>"
		"<path d='M0 6 L20 6 L20 10 L0 10 Z' fill='#444444'/>"
		"<circle cx='10' cy='3' r='3'/>"
		"</symbol>"
		"</defs>"
		"<use href='#lamp' x='10' y='10' width='40' height='20' fill='#ff0000'/>"
		"<use href='#lamp' x='10' y='60' width='20' height='40' fill='#00ff00'/>"
		"</svg>";
	NSVGimage* img = task_parse_svg(svg);
	unsigned char* px;
	TASK_CHECK(img != NULL);
	TASK_CHECK(img->width == 220.0f && img->height == 120.0f);
	TASK_CHECK(task_count_shapes(img) == 4);
	TASK_CHECK(img->missingReferences == 0);
	px = task_render(img, 220, 120);
	TASK_CHECK(px != NULL);

	/* Instance A: red lamp center maps to (10+10*2, 10+3*2) = (30,16). */
	TASK_CHECK(task_color_at(px, 220, 30, 16, 255, 0, 0, 6));
	/* Its explicitly colored base maps to y 22..30, center (30,26). */
	TASK_CHECK(task_color_at(px, 220, 30, 26, 68, 68, 68, 6));
	/* Positive separation: the two instances really carry their own colors. */
	TASK_CHECK(!task_color_at(px, 220, 30, 16, 0, 255, 0, 30));

	/* Instance B: meet scales by 1 and centers the 20x10 content in 20x40,
	   adding a 15px vertical offset; green lamp center lands at (20,78). */
	TASK_CHECK(task_color_at(px, 220, 20, 78, 0, 255, 0, 6));
	TASK_CHECK(task_color_at(px, 220, 20, 83, 68, 68, 68, 6));
	TASK_CHECK(!task_color_at(px, 220, 20, 78, 255, 0, 0, 30));

	/* Negative pixels: outside A, and inside B's letterbox margins. */
	TASK_CHECK(task_clear_at(px, 220, 30, 5));
	TASK_CHECK(task_clear_at(px, 220, 60, 20));
	TASK_CHECK(task_clear_at(px, 220, 20, 65));
	TASK_CHECK(task_clear_at(px, 220, 20, 95));
	/* Far background stays untouched. */
	TASK_CHECK(task_clear_at(px, 220, 200, 110));

	free(px);
	nsvgDelete(img);
	return 0;
}

/*
 * preserveAspectRatio="none" maps the symbol viewBox with independent x/y
 * scales: a 20x10 viewBox into a 40x40 viewport gives scale (2,4), stretching
 * the circle into an ellipse and the base bar across the full height.
 * Points that would be empty under meet (y=15 and y=45) must be painted.
 */
static int case_none_ratio_rule(void)
{
	static const char svg[] =
		"<svg xmlns='http://www.w3.org/2000/svg' width='140' height='70' "
		"viewBox='0 0 140 70'>"
		"<defs>"
		"<symbol id='stretch' viewBox='0 0 20 10' preserveAspectRatio='none'>"
		"<rect x='0' y='0' width='20' height='10' fill='#000000'/>"
		"<circle cx='10' cy='5' r='2' fill='#ffffff'/>"
		"</symbol>"
		"</defs>"
		"<use href='#stretch' x='10' y='10' width='40' height='40'/>"
		"</svg>";
	NSVGimage* img = task_parse_svg(svg);
	unsigned char* px;
	TASK_CHECK(img != NULL);
	TASK_CHECK(task_count_shapes(img) == 2);
	px = task_render(img, 140, 70);
	TASK_CHECK(px != NULL);

	/* Stretched white ellipse center: (10+10*2, 10+5*4) = (30,30). */
	TASK_CHECK(task_color_at(px, 140, 30, 30, 255, 255, 255, 6));
	TASK_CHECK(task_color_at(px, 140, 30, 26, 255, 255, 255, 6));
	/* Black bar reaches y=10..50 because sy=4 (meet would only reach 20..40). */
	TASK_CHECK(task_color_at(px, 140, 30, 15, 0, 0, 0, 6));
	TASK_CHECK(task_color_at(px, 140, 30, 45, 0, 0, 0, 6));
	TASK_CHECK(task_color_at(px, 140, 20, 30, 0, 0, 0, 6));
	TASK_CHECK(task_color_at(px, 140, 40, 30, 0, 0, 0, 6));

	/* Negative pixels outside the stretched viewport rectangle. */
	TASK_CHECK(task_clear_at(px, 140, 60, 30));
	TASK_CHECK(task_clear_at(px, 140, 30, 55));
	TASK_CHECK(task_clear_at(px, 140, 5, 30));

	free(px);
	nsvgDelete(img);
	return 0;
}

/*
 * References may appear before their symbol definition (forward reference),
 * xlink:href is accepted, and each instance is placed with its own transform
 * and x/y (x/y land in the use-local frame, then the use transform maps the
 * whole viewport outward). A wrapping <g fill> supplies inherited paint
 * through the use frame.
 */
static int case_forward_ref_and_placement(void)
{
	static const char svg[] =
		"<svg xmlns='http://www.w3.org/2000/svg' "
		"xmlns:xlink='http://www.w3.org/1999/xlink' width='160' height='80' "
		"viewBox='0 0 160 80'>"
		"<use xlink:href='#lamp' x='0' y='0' width='20' height='10' "
		"transform='translate(40,30)' fill='#123456'/>"
		"<g fill='#00ff00'>"
		"<use href='#lamp' x='0' y='0' width='20' height='10' "
		"transform='translate(10,10)'/>"
		"</g>"
		"<use href='#lamp' x='5' y='7' width='20' height='10' "
		"transform='translate(100,20)' fill='#ff8800'/>"
		"<defs>"
		"<symbol id='lamp' viewBox='0 0 20 10' preserveAspectRatio='xMidYMid meet'>"
		"<rect x='0' y='6' width='20' height='4' fill='#444444'/>"
		"<circle cx='10' cy='3' r='3'/>"
		"</symbol>"
		"</defs>"
		"</svg>";
	NSVGimage* img = task_parse_svg(svg);
	unsigned char* px;
	TASK_CHECK(img != NULL);
	TASK_CHECK(task_count_shapes(img) == 6);
	TASK_CHECK(img->missingReferences == 0);
	px = task_render(img, 160, 80);
	TASK_CHECK(px != NULL);

	/* First instance: identity view map (20x10 into 20x10), then the use's
	   translate(40,30); inherited lamp color is the use's #123456.
	   Circle center (10,3) -> (50,33). */
	TASK_CHECK(task_color_at(px, 160, 50, 33, 18, 52, 86, 6));
	TASK_CHECK(task_color_at(px, 160, 50, 39, 68, 68, 68, 6));
	/* Second instance inherits green from the wrapping g; circle -> (20,13). */
	TASK_CHECK(task_color_at(px, 160, 20, 13, 0, 255, 0, 6));
	TASK_CHECK(task_color_at(px, 160, 20, 19, 68, 68, 68, 6));
	/* Third instance combines x/y=(5,7) with translate(100,20): the circle
	   maps (10,3) -> view (10,3) -> +(5,7) = (15,10) -> +(100,20) = (115,30). */
	TASK_CHECK(task_color_at(px, 160, 115, 30, 255, 136, 0, 6));
	TASK_CHECK(task_color_at(px, 160, 115, 35, 68, 68, 68, 6));
	/* The untransformed/local pre-placement spot and far background stay empty. */
	TASK_CHECK(task_clear_at(px, 160, 0, 0));
	TASK_CHECK(task_clear_at(px, 160, 15, 10));
	TASK_CHECK(task_clear_at(px, 160, 130, 30));
	TASK_CHECK(task_clear_at(px, 160, 100, 70));

	free(px);
	nsvgDelete(img);
	return 0;
}

/* ----------------------------------------------------- group: inheritance */

/*
 * Paint resolution across the symbol/use boundary:
 *   - the bar declares fill='#112233' inside the symbol -> keeps it in every
 *     instance regardless of the use color;
 *   - the lamp circle declares no fill -> inherits the instance color, which
 *     differs per use (red / blue / green from a wrapping group).
 */
static int case_paint_inheritance(void)
{
	static const char svg[] =
		"<svg xmlns='http://www.w3.org/2000/svg' width='140' height='45' "
		"viewBox='0 0 140 45'>"
		"<defs>"
		"<symbol id='swatch' viewBox='0 0 30 10'>"
		"<rect x='0' y='0' width='10' height='10' fill='#112233'/>"
		"<circle cx='20' cy='5' r='4'/>"
		"</symbol>"
		"</defs>"
		"<use href='#swatch' x='5' y='5' width='30' height='10' fill='#ff0000'/>"
		"<use href='#swatch' x='5' y='25' width='30' height='10' fill='#0000ff'/>"
		"<g fill='#00ff00'>"
		"<use href='#swatch' x='55' y='5' width='30' height='10'/>"
		"</g>"
		"</svg>";
	NSVGimage* img = task_parse_svg(svg);
	unsigned char* px;
	TASK_CHECK(img != NULL);
	TASK_CHECK(task_count_shapes(img) == 6);
	TASK_CHECK(img->missingReferences == 0);
	px = task_render(img, 140, 45);
	TASK_CHECK(px != NULL);

	/* Instance 1 (red): explicit bar unchanged, inherited circle red. */
	TASK_CHECK(task_color_at(px, 140, 10, 10, 17, 34, 51, 4));
	TASK_CHECK(task_color_at(px, 140, 25, 10, 255, 0, 0, 6));
	/* Instance 2 (blue): same explicit bar, inherited circle blue. */
	TASK_CHECK(task_color_at(px, 140, 10, 30, 17, 34, 51, 4));
	TASK_CHECK(task_color_at(px, 140, 25, 30, 0, 0, 255, 6));
	/* Instance 3 (green via ancestor g): same explicit bar, green circle. */
	TASK_CHECK(task_color_at(px, 140, 60, 10, 17, 34, 51, 4));
	TASK_CHECK(task_color_at(px, 140, 75, 10, 0, 255, 0, 6));

	/* Negative pixels in gaps between instances. */
	TASK_CHECK(task_clear_at(px, 140, 45, 10));
	TASK_CHECK(task_clear_at(px, 140, 90, 10));
	TASK_CHECK(task_clear_at(px, 140, 25, 42));

	free(px);
	nsvgDelete(img);
	return 0;
}

/*
 * Stroke inheritance mirrors fill: the diagonal path declares its own magenta
 * stroke and keeps it on every instance; the rectangle only declares a width,
 * so its stroke color is supplied by the use (cyan then red). fill='none'
 * declared inside the symbol is respected (interior stays transparent).
 */
static int case_stroke_inheritance(void)
{
	static const char svg[] =
		"<svg xmlns='http://www.w3.org/2000/svg' width='120' height='50' "
		"viewBox='0 0 120 50'>"
		"<defs>"
		"<symbol id='sm' viewBox='0 0 20 20'>"
		"<path d='M3 3 L17 17' fill='none' stroke='#ff00ff' stroke-width='2'/>"
		"<rect x='2' y='2' width='16' height='16' fill='none' stroke-width='3'/>"
		"</symbol>"
		"</defs>"
		"<use href='#sm' x='10' y='10' width='20' height='20' stroke='#00ffff'/>"
		"<use href='#sm' x='60' y='10' width='20' height='20' stroke='#ff0000'/>"
		"</svg>";
	NSVGimage* img = task_parse_svg(svg);
	unsigned char* px;
	TASK_CHECK(img != NULL);
	TASK_CHECK(task_count_shapes(img) == 4);
	px = task_render(img, 120, 50);
	TASK_CHECK(px != NULL);

	/* Instance 1: inherited cyan rectangle border. */
	TASK_CHECK(task_color_at(px, 120, 20, 12, 0, 255, 255, 10));
	TASK_CHECK(task_color_at(px, 120, 12, 20, 0, 255, 255, 10));
	TASK_CHECK(task_color_at(px, 120, 28, 20, 0, 255, 255, 10));
	TASK_CHECK(task_color_at(px, 120, 20, 28, 0, 255, 255, 10));
	/* Explicit magenta diagonal survives the cyan instance stroke. */
	TASK_CHECK(task_color_at(px, 120, 20, 20, 255, 0, 255, 12));
	TASK_CHECK(task_color_at(px, 120, 22, 22, 255, 0, 255, 12));
	/* fill='none' inside the symbol keeps the rectangle interior empty. */
	TASK_CHECK(task_clear_at(px, 120, 24, 16));

	/* Instance 2: inherited red border, explicit magenta diagonal again. */
	TASK_CHECK(task_color_at(px, 120, 70, 12, 255, 0, 0, 10));
	TASK_CHECK(task_color_at(px, 120, 62, 20, 255, 0, 0, 10));
	TASK_CHECK(task_color_at(px, 120, 70, 20, 255, 0, 255, 12));
	TASK_CHECK(task_color_at(px, 120, 72, 22, 255, 0, 255, 12));
	TASK_CHECK(task_clear_at(px, 120, 74, 16));

	free(px);
	nsvgDelete(img);
	return 0;
}

/*
 * objectBoundingBox gradients declared inside a symbol must be evaluated over
 * the actual local object range and then carried through each instance map.
 * The first symbol uses meet at matching 2:1 ratio (red->blue); the second
 * uses none into a 40x40 box (green->magenta, non-uniformly mapped).
 */
static int case_object_bounding_box_gradient(void)
{
	static const char svg[] =
		"<svg xmlns='http://www.w3.org/2000/svg' width='120' height='90' "
		"viewBox='0 0 120 90'>"
		"<defs>"
		"<symbol id='gb' viewBox='0 0 20 10'>"
		"<linearGradient id='lg' gradientUnits='objectBoundingBox' "
		"x1='0%' y1='0%' x2='100%' y2='0%'>"
		"<stop offset='0' stop-color='#ff0000'/>"
		"<stop offset='1' stop-color='#0000ff'/>"
		"</linearGradient>"
		"<rect x='0' y='0' width='20' height='10' fill='url(#lg)'/>"
		"</symbol>"
		"<symbol id='gbn' viewBox='0 0 20 10' preserveAspectRatio='none'>"
		"<linearGradient id='lgn' gradientUnits='objectBoundingBox' "
		"x1='0%' y1='0%' x2='100%' y2='0%'>"
		"<stop offset='0' stop-color='#00ff00'/>"
		"<stop offset='1' stop-color='#ff00ff'/>"
		"</linearGradient>"
		"<rect x='0' y='0' width='20' height='10' fill='url(#lgn)'/>"
		"</symbol>"
		"</defs>"
		"<use href='#gb' x='5' y='5' width='40' height='20'/>"
		"<use href='#gbn' x='5' y='40' width='40' height='40'/>"
		"</svg>";
	NSVGimage* img = task_parse_svg(svg);
	unsigned char* px;
	TASK_CHECK(img != NULL);
	TASK_CHECK(task_count_shapes(img) == 2);
	TASK_CHECK(img->missingReferences == 0);
	px = task_render(img, 120, 90);
	TASK_CHECK(px != NULL);

	/* First gradient: red at the object's left edge (x=5..), blue at right. */
	TASK_CHECK(task_chan_in(px, 120, 8, 15, 0, 200, 255));
	TASK_CHECK(task_chan_in(px, 120, 8, 15, 2, 0, 80));
	TASK_CHECK(task_chan_in(px, 120, 42, 15, 2, 200, 255));
	TASK_CHECK(task_chan_in(px, 120, 42, 15, 0, 0, 80));
	/* Midpoint blends to purple (~128,0,127). */
	TASK_CHECK(task_chan_in(px, 120, 25, 15, 0, 90, 170));
	TASK_CHECK(task_chan_in(px, 120, 25, 15, 2, 90, 170));

	/* Second gradient under none mapping: green left -> magenta right. */
	TASK_CHECK(task_chan_in(px, 120, 8, 60, 1, 200, 255));
	TASK_CHECK(task_chan_in(px, 120, 8, 60, 0, 0, 80));
	TASK_CHECK(task_chan_in(px, 120, 42, 60, 0, 200, 255));
	TASK_CHECK(task_chan_in(px, 120, 42, 60, 2, 200, 255));
	TASK_CHECK(task_chan_in(px, 120, 42, 60, 1, 0, 80));
	TASK_CHECK(task_chan_in(px, 120, 25, 60, 0, 90, 170));
	TASK_CHECK(task_chan_in(px, 120, 25, 60, 1, 90, 170));
	TASK_CHECK(task_chan_in(px, 120, 25, 60, 2, 90, 170));

	/* No gradient paint outside the instance rectangles. */
	TASK_CHECK(task_clear_at(px, 120, 60, 15));
	TASK_CHECK(task_clear_at(px, 120, 60, 60));

	free(px);
	nsvgDelete(img);
	return 0;
}

/* ------------------------------------------------------------- group: cycles */

/*
 * Recursive branch plus a reference cycle:
 *   branch -> leaf            (ordinary nested symbol use, must render)
 *   cycA -> cycB -> cycA      (cycle: the back-edge branch is skipped, while
 *                              the ordinary rects of cycA and cycB and a second
 *                              independent cycA instance all survive)
 *   #nope                     (missing id, no pixels, counted once)
 *
 * Positive pixels prove the recursive branch and both surviving declarations;
 * negative pixels sit exactly where the cycle-forming re-instantiation would
 * have painted. Completing this case also proves the recursion guard terminates.
 */
static int case_recursive_branch_and_cycle_skip(void)
{
	static const char svg[] =
		"<svg xmlns='http://www.w3.org/2000/svg' width='120' height='110' "
		"viewBox='0 0 120 110'>"
		"<defs>"
		"<symbol id='leaf' viewBox='0 0 10 10'>"
		"<rect x='0' y='0' width='10' height='10' fill='#0000ff'/>"
		"</symbol>"
		"<symbol id='branch' viewBox='0 0 20 10'>"
		"<rect x='0' y='0' width='10' height='10' fill='#ff00ff'/>"
		"<use href='#leaf' x='10' y='0' width='10' height='10'/>"
		"</symbol>"
		"<symbol id='cycA' viewBox='0 0 20 10'>"
		"<rect x='0' y='0' width='10' height='10' fill='#ff8800'/>"
		"<use href='#cycB' x='10' y='0' width='10' height='10'/>"
		"</symbol>"
		"<symbol id='cycB' viewBox='0 0 20 10'>"
		"<rect x='0' y='0' width='10' height='10' fill='#00aaaa'/>"
		"<use href='#cycA' x='10' y='0' width='10' height='10'/>"
		"</symbol>"
		"</defs>"
		"<use href='#branch' x='5' y='5' width='20' height='10'/>"
		"<use href='#cycA' x='5' y='30' width='20' height='10'/>"
		"<use href='#cycA' x='5' y='55' width='20' height='10'/>"
		"<use href='#nope' x='5' y='85' width='10' height='10'/>"
		"</svg>";
	NSVGimage* img = task_parse_svg(svg);
	unsigned char* px;
	TASK_CHECK(img != NULL);
	/* branch: 2 shapes; each cycA instance keeps A+B ordinary rects = 2+2. */
	TASK_CHECK(task_count_shapes(img) == 6);
	TASK_CHECK(img->missingReferences == 1);
	px = task_render(img, 120, 110);
	TASK_CHECK(px != NULL);

	/* Recursive nesting branch @y=5: magenta branch rect + blue leaf. */
	TASK_CHECK(task_color_at(px, 120, 10, 10, 255, 0, 255, 8));
	TASK_CHECK(task_color_at(px, 120, 20, 10, 0, 0, 255, 8));

	/* First cycA instance @y=30: A's orange rect survives on the left; B's
	   cyan rect is mapped (meet-centered) into the right half. */
	TASK_CHECK(task_color_at(px, 120, 10, 35, 255, 136, 0, 12));
	TASK_CHECK(task_color_at(px, 120, 17, 35, 0, 170, 170, 12));
	/* The cycle back-edge (B -> A) occupies x~20..25 and must stay empty. */
	TASK_CHECK(task_clear_at(px, 120, 22, 35));
	TASK_CHECK(task_clear_at(px, 120, 24, 34));

	/* Second independent cycA instance @y=55 proves other instances remain. */
	TASK_CHECK(task_color_at(px, 120, 10, 60, 255, 136, 0, 12));
	TASK_CHECK(task_color_at(px, 120, 17, 60, 0, 170, 170, 12));
	TASK_CHECK(task_clear_at(px, 120, 22, 60));

	/* Missing id reference renders nothing. */
	TASK_CHECK(task_clear_at(px, 120, 10, 90));

	free(px);
	nsvgDelete(img);
	return 0;
}

/*
 * A missing local '#id' is recognizable via the image diagnostic counter and
 * produces no pixels, while a valid sibling instance still renders and an
 * external (non-fragment) reference is ignored rather than resolved.
 */
static int case_missing_id_recognized(void)
{
	static const char svg[] =
		"<svg xmlns='http://www.w3.org/2000/svg' width='100' height='40' "
		"viewBox='0 0 100 40'>"
		"<defs>"
		"<symbol id='ok' viewBox='0 0 10 10'>"
		"<rect x='0' y='0' width='10' height='10' fill='#00ff00'/>"
		"</symbol>"
		"</defs>"
		"<use href='#ghost' x='5' y='5' width='10' height='10'/>"
		"<use href='#ok' x='40' y='5' width='10' height='10'/>"
		"<use href='external.svg#ok' x='70' y='5' width='10' height='10'/>"
		"</svg>";
	NSVGimage* img = task_parse_svg(svg);
	unsigned char* px;
	TASK_CHECK(img != NULL);
	TASK_CHECK(img->missingReferences == 1);
	TASK_CHECK(task_count_shapes(img) == 1);
	px = task_render(img, 100, 40);
	TASK_CHECK(px != NULL);

	TASK_CHECK(task_clear_at(px, 100, 10, 10));
	TASK_CHECK(task_color_at(px, 100, 45, 10, 0, 255, 0, 6));
	TASK_CHECK(task_clear_at(px, 100, 75, 10));
	TASK_CHECK(task_clear_at(px, 100, 50, 30));

	free(px);
	nsvgDelete(img);
	return 0;
}

/* ------------------------------------------------------------- registration */

const struct task_case task_cases[] = {
	{ "instances",   "two_aspect_ratios",                 case_two_aspect_ratios },
	{ "instances",   "none_ratio_rule",                   case_none_ratio_rule   },
	{ "instances",   "forward_ref_and_placement",         case_forward_ref_and_placement },
	{ "inheritance", "explicit_and_inherited_paint",      case_paint_inheritance },
	{ "inheritance", "stroke_inheritance",                case_stroke_inheritance },
	{ "inheritance", "object_bounding_box_gradient",      case_object_bounding_box_gradient },
	{ "cycles",      "recursive_branch_and_cycle_skip",  case_recursive_branch_and_cycle_skip },
	{ "cycles",      "missing_id_recognized",             case_missing_id_recognized },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
