/*
 * Regression tests for local <symbol>/<use> support in NanoSVG.
 *
 * Registered through task_support/check.h in the required groups:
 *   instances   - placement, width/height, meet vs none, forward references
 *   inheritance - presentation attributes and objectBoundingBox gradients
 *   cycles      - recursive/mutual references, legal nested uses, bad ids
 *
 * The checks compare rasterized pixels (positive = expected color present,
 * negative = expected emptiness), using two instances with different aspect
 * ratios and a recursive branch as requested.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NANOSVG_IMPLEMENTATION
#define NANOSVGRAST_IMPLEMENTATION
#include "nanosvg.h"
#include "nanosvgrast.h"

#include "task_support/check.h"

// NanoSVG packs colors as NSVG_RGB(r,g,b) = r | g<<8 | b<<16, so name the
// expected colors instead of writing easily-misread hex constants.
#define COL_RED    NSVG_RGB(255, 0, 0)
#define COL_GREEN  NSVG_RGB(0, 255, 0)
#define COL_BLUE   NSVG_RGB(0, 0, 255)
#define COL_YELLOW NSVG_RGB(255, 255, 0)

static const unsigned char* px_at(const unsigned char* px, int w, int x, int y)
{
	return &px[(y * w + x) * 4];
}

static int is_blank(const unsigned char* p)
{
	return p[3] == 0;
}

static int is_rgb(const unsigned char* p, unsigned int rgb)
{
	unsigned char r = (unsigned char)(rgb & 0xff);
	unsigned char g = (unsigned char)((rgb >> 8) & 0xff);
	unsigned char b = (unsigned char)((rgb >> 16) & 0xff);
	return p[3] == 255 && p[0] == r && p[1] == g && p[2] == b;
}

// nsvgParse() mutates its input, so feed it a writable copy. Returns the
// rasterized buffer (caller frees) and optionally the parsed image.
static NSVGimage* render(const char* svg, int w, int h, unsigned char* px)
{
	char* buf = (char*)malloc(strlen(svg) + 1);
	NSVGimage* image;
	NSVGrasterizer* rast;
	if (buf == NULL) return NULL;
	memcpy(buf, svg, strlen(svg) + 1);

	image = nsvgParse(buf, "px", 96);
	free(buf);
	if (image == NULL) return NULL;

	memset(px, 0, (size_t)w * h * 4);
	rast = nsvgCreateRasterizer();
	if (rast == NULL) { nsvgDelete(image); return NULL; }
	nsvgRasterize(rast, image, 0, 0, 1, px, w, h, w * 4);
	nsvgDeleteRasterizer(rast);
	return image;
}

static int count_shapes(NSVGimage* image)
{
	int n = 0;
	NSVGshape* s;
	for (s = image->shapes; s != NULL; s = s->next) n++;
	return n;
}

/* ---- group: instances ---------------------------------------------------- */

// Two symbols sharing the same square viewBox but using different aspect
// rules, each instantiated into a wider 2:1 viewport (different aspect ratio).
// The <use> elements appear before the <symbol> definitions (forward reference).
static int test_aspect_two_instances(void)
{
	static const char svg[] =
		"<svg xmlns='http://www.w3.org/2000/svg' width='44' height='14' viewBox='0 0 44 14'>"
		"<use href='#meetlamp' x='1' y='2' width='20' height='10'/>"
		"<use href='#nonelamp' x='23' y='2' width='20' height='10'/>"
		"<defs>"
		"<symbol id='meetlamp' viewBox='0 0 10 10' preserveAspectRatio='xMidYMid meet'>"
		"<rect x='0' y='0' width='10' height='10' fill='#ff0000'/></symbol>"
		"<symbol id='nonelamp' viewBox='0 0 10 10' preserveAspectRatio='none'>"
		"<rect x='0' y='0' width='10' height='10' fill='#0000ff'/></symbol>"
		"</defs></svg>";
	unsigned char px[44 * 14 * 4];
	NSVGimage* image = render(svg, 44, 14, px);
	TASK_CHECK(image != NULL);
	TASK_CHECK(count_shapes(image) == 2); // one shape per instance, declarations paint nothing

	// meet: 10x10 content centered in the 20x10 viewport, side columns stay empty.
	TASK_CHECK(is_rgb(px_at(px, 44, 11, 7), COL_RED));
	TASK_CHECK(is_blank(px_at(px, 44, 2, 7)));   // left letterbox column
	TASK_CHECK(is_blank(px_at(px, 44, 20, 7)));  // right letterbox column
	TASK_CHECK(is_blank(px_at(px, 44, 11, 1)));  // above the viewport

	// none: stretched over the whole viewport, corners covered and no letterbox.
	TASK_CHECK(is_rgb(px_at(px, 44, 24, 3), COL_BLUE));
	TASK_CHECK(is_rgb(px_at(px, 44, 42, 11), COL_BLUE));
	TASK_CHECK(is_rgb(px_at(px, 44, 23, 7), COL_BLUE));

	// The gap between the two viewports stays empty.
	TASK_CHECK(is_blank(px_at(px, 44, 22, 7)));

	nsvgDelete(image);
	return 0;
}

// The instance's own transform and x/y place it, independent of the viewBox map.
static int test_placement_transform(void)
{
	static const char svg[] =
		"<svg xmlns='http://www.w3.org/2000/svg' width='24' height='16' viewBox='0 0 24 16'>"
		"<defs><symbol id='p' viewBox='0 0 4 4'>"
		"<rect x='0' y='0' width='4' height='4' fill='#00ff00'/></symbol></defs>"
		"<use href='#p' x='2' y='1' width='8' height='8' transform='translate(4,3)'/></svg>";
	unsigned char px[24 * 16 * 4];
	NSVGimage* image = render(svg, 24, 16, px);
	// translate(4,3) then x/y (2,1): viewport origin at (6,4), 8x8 box.
	TASK_CHECK(image != NULL);
	TASK_CHECK(is_rgb(px_at(px, 24, 7, 5), COL_GREEN));   // inside
	TASK_CHECK(is_rgb(px_at(px, 24, 13, 11), COL_GREEN)); // far inside corner
	TASK_CHECK(is_blank(px_at(px, 24, 5, 5)));            // left of the box
	TASK_CHECK(is_blank(px_at(px, 24, 7, 3)));            // above the box
	nsvgDelete(image);
	return 0;
}

// A symbol without a viewBox is placed by x/y/transform only.
static int test_symbol_without_viewbox(void)
{
	static const char svg[] =
		"<svg xmlns='http://www.w3.org/2000/svg' width='12' height='12' viewBox='0 0 12 12'>"
		"<defs><symbol id='p'><rect x='0' y='0' width='4' height='4' fill='#0000ff'/></symbol></defs>"
		"<use href='#p' x='2' y='3'/></svg>";
	unsigned char px[12 * 12 * 4];
	NSVGimage* image = render(svg, 12, 12, px);
	TASK_CHECK(image != NULL);
	TASK_CHECK(is_rgb(px_at(px, 12, 3, 4), COL_BLUE));
	TASK_CHECK(is_blank(px_at(px, 12, 1, 4)));
	TASK_CHECK(is_blank(px_at(px, 12, 3, 2)));
	nsvgDelete(image);
	return 0;
}

// A top-level symbol declaration (outside defs) must not paint on its own.
static int test_declaration_not_painted(void)
{
	static const char svg[] =
		"<svg xmlns='http://www.w3.org/2000/svg' width='8' height='8' viewBox='0 0 8 8'>"
		"<symbol id='s' viewBox='0 0 4 4'><rect width='4' height='4' fill='#ff0000'/></symbol>"
		"</svg>";
	unsigned char px[8 * 8 * 4];
	NSVGimage* image = render(svg, 8, 8, px);
	TASK_CHECK(image != NULL);
	TASK_CHECK(image->shapes == NULL);
	TASK_CHECK(is_blank(px_at(px, 8, 0, 0)));
	TASK_CHECK(is_blank(px_at(px, 8, 3, 3)));
	nsvgDelete(image);
	return 0;
}

// Missing ids render nothing; external references are rejected while a local
// reference in the same document still works.
static int test_bad_references(void)
{
	static const char missing_svg[] =
		"<svg xmlns='http://www.w3.org/2000/svg' width='8' height='8' viewBox='0 0 8 8'>"
		"<use href='#ghost' x='0' y='0' width='8' height='8'/></svg>";
	unsigned char px[8 * 8 * 4];
	NSVGimage* image = render(missing_svg, 8, 8, px);
	TASK_CHECK(image != NULL);
	TASK_CHECK(image->shapes == NULL);
	TASK_CHECK(is_blank(px_at(px, 8, 4, 4)));
	nsvgDelete(image);

	static const char external_svg[] =
		"<svg xmlns='http://www.w3.org/2000/svg' width='8' height='8' viewBox='0 0 8 8'>"
		"<defs><symbol id='a'><rect width='4' height='4' fill='#ff0000'/></symbol></defs>"
		"<use href='other.svg#a' x='0' y='0' width='4' height='4'/>"
		"<use href='#a' x='4' y='4' width='4' height='4'/></svg>";
	image = render(external_svg, 8, 8, px);
	TASK_CHECK(image != NULL);
	TASK_CHECK(count_shapes(image) == 1);
	TASK_CHECK(is_blank(px_at(px, 8, 2, 2)));          // external use produced nothing
	TASK_CHECK(is_rgb(px_at(px, 8, 6, 6), COL_RED)); // local use still rendered
	nsvgDelete(image);
	return 0;
}

/* ---- group: inheritance -------------------------------------------------- */

// Explicit fill inside the symbol keeps its meaning; an unset fill is supplied
// by the instance-level inheritance.
static int test_fill_inheritance(void)
{
	static const char svg[] =
		"<svg xmlns='http://www.w3.org/2000/svg' width='20' height='10' viewBox='0 0 20 10'>"
		"<defs><symbol id='s' viewBox='0 0 10 10'>"
		"<rect x='0' y='0' width='5' height='10' fill='#00ff00'/>"
		"<rect x='5' y='0' width='5' height='10'/>"
		"</symbol></defs>"
		"<use href='#s' x='0' y='0' width='10' height='10' fill='#0000ff'/>"
		"<use href='#s' x='10' y='0' width='10' height='10' fill='#ffff00'/></svg>";
	unsigned char px[20 * 10 * 4];
	NSVGimage* image = render(svg, 20, 10, px);
	TASK_CHECK(image != NULL);
	TASK_CHECK(count_shapes(image) == 4);
	// First instance: explicit green stays, unset fill inherits blue.
	TASK_CHECK(is_rgb(px_at(px, 20, 2, 5), COL_GREEN));
	TASK_CHECK(is_rgb(px_at(px, 20, 7, 5), COL_BLUE));
	// Second instance inherits independently (yellow), green still fixed.
	TASK_CHECK(is_rgb(px_at(px, 20, 12, 5), COL_GREEN));
	TASK_CHECK(is_rgb(px_at(px, 20, 17, 5), COL_YELLOW));
	nsvgDelete(image);
	return 0;
}

// Stroke declared only on the instance chain reaches symbol content that does
// not specify its own stroke.
static int test_stroke_inheritance(void)
{
	static const char svg[] =
		"<svg xmlns='http://www.w3.org/2000/svg' width='12' height='12' viewBox='0 0 12 12'>"
		"<defs><symbol id='t' viewBox='0 0 10 10'>"
		"<rect x='2' y='2' width='6' height='6' fill='#ff0000' stroke-width='1'/>"
		"</symbol></defs>"
		"<g stroke='#0000ff'><use href='#t' x='1' y='1' width='10' height='10'/></g></svg>";
	unsigned char px[12 * 12 * 4];
	NSVGimage* image = render(svg, 12, 12, px);
	const unsigned char* edge;
	TASK_CHECK(image != NULL);
	TASK_CHECK(is_rgb(px_at(px, 12, 6, 6), COL_RED)); // interior keeps explicit red fill
	edge = px_at(px, 12, 2, 6);                          // outer stroke edge of the rect
	TASK_CHECK(edge[3] != 0 && edge[2] > 200 && edge[2] > edge[0]);
	TASK_CHECK(is_blank(px_at(px, 12, 1, 1)));           // nothing outside the rect
	nsvgDelete(image);
	return 0;
}

// An objectBoundingBox gradient is computed against each instance's own box:
// both instances restart the black->white ramp at their own left edge.
static int test_gradient_per_instance_box(void)
{
	static const char svg[] =
		"<svg xmlns='http://www.w3.org/2000/svg' width='20' height='10' viewBox='0 0 20 10'>"
		"<defs><linearGradient id='g' x1='0' y1='0' x2='1' y2='0'>"
		"<stop offset='0' stop-color='#000000'/><stop offset='1' stop-color='#ffffff'/>"
		"</linearGradient>"
		"<symbol id='s' viewBox='0 0 10 10'>"
		"<rect x='0' y='0' width='10' height='10' fill='url(#g)'/></symbol></defs>"
		"<use href='#s' x='0' y='0' width='10' height='10'/>"
		"<use href='#s' x='10' y='0' width='10' height='10'/></svg>";
	unsigned char px[20 * 10 * 4];
	NSVGimage* image = render(svg, 20, 10, px);
	TASK_CHECK(image != NULL);
	TASK_CHECK(px_at(px, 20, 0, 5)[0] < 20);   // first box starts black
	TASK_CHECK(px_at(px, 20, 9, 5)[0] > 230);  // first box ends white
	TASK_CHECK(px_at(px, 20, 10, 5)[0] < 20);  // second box restarts black on its own box
	TASK_CHECK(px_at(px, 20, 19, 5)[0] > 230); // second box ends white
	nsvgDelete(image);
	return 0;
}

/* ---- group: cycles ------------------------------------------------------- */

// A self-recursive symbol: the cycle-forming branch is skipped while the plain
// sibling content and other instances keep rendering. Positive and negative
// pixel checks guard both sides.
static int test_self_cycle_keeps_siblings(void)
{
	static const char svg[] =
		"<svg xmlns='http://www.w3.org/2000/svg' width='20' height='10' viewBox='0 0 20 10'>"
		"<defs><symbol id='A' viewBox='0 0 10 10'>"
		"<rect x='0' y='0' width='4' height='4' fill='#ff0000'/>"
		"<use href='#A' x='5' y='0' width='5' height='5'/>"
		"</symbol></defs>"
		"<use href='#A' x='0' y='0' width='10' height='10'/>"
		"<use href='#A' x='10' y='0' width='10' height='10'/></svg>";
	unsigned char px[20 * 10 * 4];
	NSVGimage* image = render(svg, 20, 10, px);
	TASK_CHECK(image != NULL);
	TASK_CHECK(count_shapes(image) == 2); // only the plain rects, one per instance
	// Positive: ordinary element of the symbol rendered in both instances.
	TASK_CHECK(is_rgb(px_at(px, 20, 2, 2), COL_RED));
	TASK_CHECK(is_rgb(px_at(px, 20, 12, 2), COL_RED));
	// Negative: the recursive branch (viewport starting at x=5 within each
	// instance) produced no pixels and the recursion terminated.
	TASK_CHECK(is_blank(px_at(px, 20, 7, 2)));
	TASK_CHECK(is_blank(px_at(px, 20, 17, 2)));
	nsvgDelete(image);
	return 0;
}

// Two symbols referencing each other: only the branches that close the cycle
// are dropped, each symbol's own rectangles survive.
static int test_mutual_cycle(void)
{
	static const char svg[] =
		"<svg xmlns='http://www.w3.org/2000/svg' width='20' height='10' viewBox='0 0 20 10'>"
		"<defs>"
		"<symbol id='A' viewBox='0 0 10 10'><rect width='3' height='3' fill='#ff0000'/>"
		"<use href='#B' x='4' y='0' width='6' height='6'/></symbol>"
		"<symbol id='B' viewBox='0 0 10 10'><rect x='0' y='4' width='3' height='3' fill='#00ff00'/>"
		"<use href='#A' x='4' y='0' width='6' height='6'/></symbol>"
		"</defs>"
		"<use href='#A' x='0' y='0' width='10' height='10'/>"
		"<use href='#B' x='10' y='0' width='10' height='10'/></svg>";
	unsigned char px[20 * 10 * 4];
	NSVGimage* image = render(svg, 20, 10, px);
	TASK_CHECK(image != NULL);
	TASK_CHECK(count_shapes(image) == 4); // A and B rects through both outer instances
	// First instance (A): A's own red rect, then B's own green rect one level in.
	TASK_CHECK(is_rgb(px_at(px, 20, 1, 1), COL_RED));
	TASK_CHECK(is_rgb(px_at(px, 20, 4, 3), COL_GREEN));
	// Second instance (B): B's own green rect, then A's own red rect one level in.
	TASK_CHECK(is_rgb(px_at(px, 20, 11, 5), COL_GREEN));
	TASK_CHECK(is_rgb(px_at(px, 20, 14, 0), COL_RED));
	// The branches that would close the cycle are empty (past the first level).
	TASK_CHECK(is_blank(px_at(px, 20, 8, 2)));
	TASK_CHECK(is_blank(px_at(px, 20, 18, 5)));
	nsvgDelete(image);
	return 0;
}

// A legal chain where one symbol uses another must render fully.
static int test_nested_symbol_use(void)
{
	static const char svg[] =
		"<svg xmlns='http://www.w3.org/2000/svg' width='20' height='10' viewBox='0 0 20 10'>"
		"<defs>"
		"<symbol id='inner' viewBox='0 0 5 5'><rect width='5' height='5' fill='#0000ff'/></symbol>"
		"<symbol id='outer' viewBox='0 0 10 10'><rect width='2' height='2' fill='#ff0000'/>"
		"<use href='#inner' x='3' y='3' width='7' height='7'/></symbol>"
		"</defs>"
		"<use href='#outer' x='0' y='0' width='10' height='10'/>"
		"<use href='#outer' x='10' y='0' width='10' height='10'/></svg>";
	unsigned char px[20 * 10 * 4];
	NSVGimage* image = render(svg, 20, 10, px);
	TASK_CHECK(image != NULL);
	TASK_CHECK(count_shapes(image) == 4); // outer rect + inner rect per instance
	TASK_CHECK(is_rgb(px_at(px, 20, 1, 1), COL_RED));
	TASK_CHECK(is_rgb(px_at(px, 20, 8, 8), COL_BLUE));
	TASK_CHECK(is_rgb(px_at(px, 20, 11, 1), COL_RED));
	TASK_CHECK(is_rgb(px_at(px, 20, 18, 8), COL_BLUE));
	nsvgDelete(image);
	return 0;
}

const struct task_case task_cases[] = {
	{ "instances", "aspect_two_instances",    test_aspect_two_instances },
	{ "instances", "placement_transform",     test_placement_transform },
	{ "instances", "symbol_without_viewbox",  test_symbol_without_viewbox },
	{ "instances", "declaration_not_painted", test_declaration_not_painted },
	{ "instances", "bad_references",          test_bad_references },
	{ "inheritance", "fill_inheritance",      test_fill_inheritance },
	{ "inheritance", "stroke_inheritance",    test_stroke_inheritance },
	{ "inheritance", "gradient_per_instance_box", test_gradient_per_instance_box },
	{ "cycles", "self_cycle_keeps_siblings",  test_self_cycle_keeps_siblings },
	{ "cycles", "mutual_cycle",               test_mutual_cycle },
	{ "cycles", "nested_symbol_use",          test_nested_symbol_use },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
