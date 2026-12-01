// Regression checks for <symbol> declarations and <use> instances.
// Cases are registered through task_support/check.h; the harness supplies main().
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "task_support/check.h"

#define NANOSVG_IMPLEMENTATION
#define NANOSVGRAST_IMPLEMENTATION
#include "nanosvg.h"
#include "nanosvgrast.h"

/* nsvgParse modifies its input buffer, so every parse gets a private copy. */
static NSVGimage* parse_copy(const char* src)
{
	char* buf = (char*)malloc(strlen(src) + 1);
	NSVGimage* image;
	if (buf == NULL) return NULL;
	strcpy(buf, src);
	image = nsvgParse(buf, "px", 96);
	free(buf);
	return image;
}

/* Parse, rasterize to a fresh RGBA buffer, and release the parsed image. */
static unsigned char* render(const char* src, int w, int h)
{
	NSVGimage* image = parse_copy(src);
	NSVGrasterizer* rast = nsvgCreateRasterizer();
	unsigned char* px = (unsigned char*)calloc((size_t)w * (size_t)h * 4, 1);
	if (image == NULL || rast == NULL || px == NULL) {
		nsvgDelete(image);
		nsvgDeleteRasterizer(rast);
		free(px);
		return NULL;
	}
	nsvgRasterize(rast, image, 0, 0, 1, px, w, h, w * 4);
	nsvgDeleteRasterizer(rast);
	nsvgDelete(image);
	return px;
}

static unsigned char channel(const unsigned char* px, int w, int x, int y, int c)
{
	return px[((size_t)y * (size_t)w + (size_t)x) * 4 + c];
}

static int shape_count(NSVGimage* image)
{
	int n = 0;
	NSVGshape* s;
	for (s = image->shapes; s != NULL; s = s->next) n++;
	return n;
}

static const char* S_ASPECT =
	"<svg xmlns='http://www.w3.org/2000/svg' width='80' height='40'>"
	"<symbol id='tile' viewBox='0 0 20 10'>"
	"<rect width='20' height='10' fill='#ff0000'/></symbol>"
	"<symbol id='stretch' viewBox='0 0 20 10' preserveAspectRatio='none'>"
	"<rect width='20' height='10' fill='#00ff00'/></symbol>"
	/* instance 1: 1:1 viewport for a 2:1 viewBox -> meet letterboxes vertically */
	"<use href='#tile' x='0' y='0' width='40' height='40'/>"
	/* instance 2: 2:1 viewport, non-uniform mapping fills the whole box */
	"<use href='#stretch' x='40' y='0' width='40' height='20'/>"
	"</svg>";

static const char* S_PLACE =
	"<svg xmlns='http://www.w3.org/2000/svg' width='40' height='40'>"
	"<symbol id='p'><rect width='2' height='2' fill='#ff0000'/></symbol>"
	"<use href='#p' x='10' y='20' transform='translate(5,5)'/>"
	"</svg>";

static const char* S_FORWARD =
	"<svg xmlns='http://www.w3.org/2000/svg' width='40' height='40'>"
	"<use href='#q' x='20' y='0'/>"
	"<symbol id='q'><rect x='10' width='2' height='2' fill='#00ff00'/></symbol>"
	"</svg>";

static const char* S_INHERIT =
	"<svg xmlns='http://www.w3.org/2000/svg' width='10' height='10'>"
	"<symbol id='i' viewBox='0 0 10 10'>"
	"<rect width='5' height='5' fill='#ff0000'/>"
	"<rect x='5' width='5' height='5' stroke='#00ff00' stroke-width='1'/></symbol>"
	"<use href='#i' width='10' height='10' fill='#0000ff' stroke='#000000'/>"
	"</svg>";

static const char* S_GRADIENT =
	"<svg xmlns='http://www.w3.org/2000/svg' width='20' height='20'>"
	"<defs><linearGradient id='lg' x1='0%' y1='0%' x2='100%' y2='0%'>"
	"<stop offset='0' stop-color='#ff0000'/><stop offset='1' stop-color='#0000ff'/></linearGradient></defs>"
	"<symbol id='g'><rect x='5' width='5' height='10' fill='url(#lg)'/></symbol>"
	"<use href='#g' x='0' y='0' width='20' height='20'/>"
	"</svg>";

static const char* S_NESTED =
	"<svg xmlns='http://www.w3.org/2000/svg' width='10' height='10'>"
	"<symbol id='leaf'><rect width='2' height='2' fill='#ff0000'/></symbol>"
	"<symbol id='outer'><rect width='2' height='2' fill='#0000ff'/>"
	"<use href='#leaf' x='4' y='0'/></symbol>"
	"<use href='#outer' x='0' y='0'/>"
	"</svg>";

static const char* S_CYCLE =
	"<svg xmlns='http://www.w3.org/2000/svg' width='20' height='20'>"
	"<symbol id='A'><rect width='4' height='4' fill='#00ff00'/><use href='#B' x='5' y='0'/></symbol>"
	"<symbol id='B'><rect width='2' height='2' fill='#ff0000'/><use href='#A'/>"
	"<rect x='8' y='1' width='1' height='1' fill='#ffff00'/></symbol>"
	"<use href='#A' x='0' y='0'/>"
	"</svg>";

static const char* S_MISSING =
	"<svg xmlns='http://www.w3.org/2000/svg' width='10' height='10'>"
	"<symbol id='declared'><rect width='5' height='5' fill='#ff0000'/></symbol>"
	"<use href='#absent' x='1' y='1'/>"
	"</svg>";

/* instances: one symbol body reused by instances with different aspect ratios. */
static int case_instances_aspect(void)
{
	unsigned char* px = render(S_ASPECT, 80, 40);
	TASK_CHECK(px != NULL);
	/* meet: the 20x10 viewBox fits a 40x40 viewport at 2x, leaving bands. */
	TASK_CHECK(channel(px, 80, 20, 20, 0) > 200 && channel(px, 80, 20, 20, 1) < 40);
	TASK_CHECK(channel(px, 80, 20, 5, 3) == 0);
	TASK_CHECK(channel(px, 80, 20, 5, 0) == 0);
	/* none: the same viewBox stretches over the 40x20 viewport. */
	TASK_CHECK(channel(px, 80, 60, 18, 1) > 200 && channel(px, 80, 60, 18, 0) < 40);
	TASK_CHECK(channel(px, 80, 45, 3, 1) > 200);
	TASK_CHECK(channel(px, 80, 39, 5, 3) == 0);	/* two symbols declared, both used */
	free(px);
	return 0;
}

/* instances: x/y placement happens after the instance's own transform. */
static int case_instances_placement(void)
{
	NSVGimage* image = parse_copy(S_PLACE);
	TASK_CHECK(image != NULL);
	TASK_CHECK(shape_count(image) == 1);
	NSVGshape* s = image->shapes;
	TASK_CHECK(s != NULL);
	TASK_CHECK(fabsf(s->bounds[0] - 15.0f) < 0.01f);
	TASK_CHECK(fabsf(s->bounds[1] - 25.0f) < 0.01f);
	TASK_CHECK(fabsf(s->bounds[2] - 17.0f) < 0.01f);
	TASK_CHECK(fabsf(s->bounds[3] - 27.0f) < 0.01f);
	nsvgDelete(image);
	return 0;
}

/* instances: forward references resolve, and declarations are not drawn. */
static int case_instances_forward_reference(void)
{
	NSVGimage* image = parse_copy(S_FORWARD);
	unsigned char* px;
	TASK_CHECK(image != NULL);
	TASK_CHECK(shape_count(image) == 1);
	nsvgDelete(image);
	px = render(S_FORWARD, 40, 40);
	TASK_CHECK(px != NULL);
	TASK_CHECK(channel(px, 40, 31, 1, 1) > 200 && channel(px, 40, 31, 1, 0) < 40);
	TASK_CHECK(channel(px, 40, 11, 1, 3) == 0);	/* symbol body in place */
	free(px);
	return 0;
}

/* inheritance: declared paint wins, unset paint comes from the instance. */
static int case_inheritance_paint(void)
{
	unsigned char* px = render(S_INHERIT, 10, 10);
	TASK_CHECK(px != NULL);
	TASK_CHECK(channel(px, 10, 2, 2, 0) > 200 && channel(px, 10, 2, 2, 3) > 200);
	TASK_CHECK(channel(px, 10, 2, 2, 2) < 60);	/* explicit red kept */
	TASK_CHECK(channel(px, 10, 7, 2, 2) > 200);	/* unset fill inherited */
	TASK_CHECK(channel(px, 10, 7, 2, 0) < 60);
	TASK_CHECK(channel(px, 10, 9, 2, 1) > 60 && channel(px, 10, 9, 2, 0) < 40);	/* explicit green stroke */
	free(px);
	return 0;
}

/* inheritance: objectBoundingBox gradient uses the object's local bounds. */
static int case_inheritance_gradient(void)
{
	unsigned char* px = render(S_GRADIENT, 20, 20);
	TASK_CHECK(px != NULL);
	TASK_CHECK(channel(px, 20, 5, 5, 0) > 200 && channel(px, 20, 5, 5, 2) < 60);
	TASK_CHECK(channel(px, 20, 9, 5, 2) > 200 && channel(px, 20, 9, 5, 0) < 60);
	TASK_CHECK(channel(px, 20, 15, 5, 3) == 0);
	free(px);
	return 0;
}

/* cycles: a symbol may use another symbol. */
static int case_cycles_nested(void)
{
	NSVGimage* image = parse_copy(S_NESTED);
	unsigned char* px;
	TASK_CHECK(image != NULL);
	TASK_CHECK(shape_count(image) == 2);
	nsvgDelete(image);
	px = render(S_NESTED, 10, 10);
	TASK_CHECK(px != NULL);
	TASK_CHECK(channel(px, 10, 1, 1, 2) > 200 && channel(px, 10, 1, 1, 0) < 40);
	TASK_CHECK(channel(px, 10, 5, 1, 0) > 200 && channel(px, 10, 5, 1, 2) < 40);
	free(px);
	return 0;
}

/* cycles: only the branch that closes the cycle is skipped. */
static int case_cycles_recursive_branch(void)
{
	NSVGimage* image = parse_copy(S_CYCLE);
	unsigned char* px;
	TASK_CHECK(image != NULL);
	/* A's rect, B's rect, and B's sibling rect: the recursive A branch is skipped. */
	TASK_CHECK(shape_count(image) == 3);
	nsvgDelete(image);
	px = render(S_CYCLE, 20, 20);
	TASK_CHECK(px != NULL);
	TASK_CHECK(channel(px, 20, 1, 1, 1) > 200 && channel(px, 20, 1, 1, 0) < 40);
	TASK_CHECK(channel(px, 20, 6, 1, 0) > 200 && channel(px, 20, 6, 1, 1) < 40);
	TASK_CHECK(channel(px, 20, 13, 1, 0) > 200 && channel(px, 20, 13, 1, 1) > 200);
	TASK_CHECK(channel(px, 20, 6, 3, 3) == 0);	/* recursive branch not drawn */
	free(px);
	return 0;
}

/* cycles: an unknown id draws nothing and stays out of the output. */
static int case_cycles_missing_reference(void)
{
	NSVGimage* image = parse_copy(S_MISSING);
	unsigned char* px;
	TASK_CHECK(image != NULL);
	TASK_CHECK(image->shapes == NULL);
	nsvgDelete(image);
	px = render(S_MISSING, 10, 10);
	TASK_CHECK(px != NULL);
	TASK_CHECK(channel(px, 10, 2, 2, 3) == 0);
	free(px);
	return 0;
}

const struct task_case task_cases[] = {
	{ "instances", "aspect_ratios", case_instances_aspect },
	{ "instances", "placement_transform", case_instances_placement },
	{ "instances", "forward_reference", case_instances_forward_reference },
	{ "inheritance", "explicit_and_inherited_paint", case_inheritance_paint },
	{ "inheritance", "object_bounding_box_gradient", case_inheritance_gradient },
	{ "cycles", "nested_symbols", case_cycles_nested },
	{ "cycles", "recursive_branch_skipped", case_cycles_recursive_branch },
	{ "cycles", "missing_reference", case_cycles_missing_reference },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
