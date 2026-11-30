#include "check.h"
#include "../src/nanosvg_morph.h"
#include "../src/nanosvgrast.h"

#include <stdio.h>
#include <string.h>

/* ------------------------------------------------------------------------- */
/* Helpers                                                                   */
/* ------------------------------------------------------------------------- */

#define W 24
#define H 24
#define PIX (W * H * 4)

static char* parse_copy(const char* svg, NSVGimage** out)
{
	static char buf[8192];
	size_t n = strlen(svg);
	NSVGimage* img;
	if (n + 1 > sizeof(buf)) return NULL;
	memcpy(buf, svg, n + 1);
	img = nsvgParse(buf, "px", 96);
	*out = img;
	return (char*)buf;
}

static void render(NSVGrasterizer* r, const NSVGimage* img, unsigned char* dst)
{
	nsvgRasterize(r, (NSVGimage*)img, 0, 0, 1, dst, W, H, W * 4);
}

static unsigned char alpha_at(const unsigned char* px, int x, int y)
{
	return px[(y * W + x) * 4 + 3];
}

static int pixel_eq(const unsigned char* a, const unsigned char* b)
{
	return memcmp(a, b, PIX) == 0;
}

static int opaque_count(const unsigned char* px)
{
	int i, n = 0;
	for (i = 0; i < W * H; ++i)
		if (px[i * 4 + 3] >= 250) ++n;
	return n;
}

/* ------------------------------------------------------------------------- */
/* Fixtures                                                                  */
/* ------------------------------------------------------------------------- */

/* A square with a hole.  The end ring is reversed and rotated relative to
 * the start ring so naive index interpolation would tear the hole out. */
static const char* HOLE_A =
	"<svg width='24' height='24' xmlns='http://www.w3.org/2000/svg'>"
	"<path id='k' fill='#cc2222' fill-rule='evenodd' "
	"d='M2 2 H22 V22 H2 Z M8 8 H16 V16 H8 Z'/></svg>";

static const char* HOLE_B =
	"<svg width='24' height='24' xmlns='http://www.w3.org/2000/svg'>"
	"<path id='k' fill='#2222cc' fill-rule='evenodd' "
	"d='M18 18 V6 H6 V18 Z M10 10 V14 H14 V10 Z'/></svg>";

/* Same shape id, a ring plus two holes.  The end has a curved outer ring
 * starting from a different vertex and a different segment count; its holes
 * are swapped in index order to exercise closest-centroid pairing. */
static const char* MULTI_A =
	"<svg width='24' height='24' xmlns='http://www.w3.org/2000/svg'>"
	"<path id='m' fill='#228822' fill-rule='evenodd' "
	"d='M1 1 H23 V23 H1 Z"
	" M3 3 H7 V7 H3 Z"
	" M15 15 H21 V21 H15 Z'/></svg>";

static const char* MULTI_B =
	"<svg width='24' height='24' xmlns='http://www.w3.org/2000/svg'>"
	"<path id='m' fill='#882288' fill-rule='evenodd' "
	"d='M1 12 C1 5 5 1 12 1 C19 1 23 5 23 12 C23 19 19 23 12 23 C5 23 1 19 1 12 Z"
	" M16 16 V19 H19 V16 Z"
	" M5 5 V8 H8 V5 Z'/></svg>";

/* Multiple shapes whose ids appear in a different list order between the
 * two images. */
static const char* MULTI_SHAPE_A =
	"<svg width='24' height='24' xmlns='http://www.w3.org/2000/svg'>"
	"<path id='left' fill='#ff0000' fill-rule='evenodd' "
	"d='M1 1 H9 V9 H1 Z M3 3 H7 V7 H3 Z'/>"
	"<path id='right' fill='#00ff00' fill-rule='evenodd' "
	"d='M13 13 H23 V23 H13 Z'/></svg>";

static const char* MULTI_SHAPE_B =
	"<svg width='24' height='24' xmlns='http://www.w3.org/2000/svg'>"
	"<path id='right' fill='#0000ff' fill-rule='evenodd' "
	"d='M11 11 C11 15 15 11 22 22 L11 22 Z'/>"
	"<path id='left' fill='#ffff00' fill-rule='evenodd' "
	"d='M2 2 H10 V10 H2 Z M4 4 H8 V8 H4 Z'/></svg>";

/* Pure solid colours differ between the endpoints, with element opacity. */
static const char* COLOR_A =
	"<svg width='24' height='24' xmlns='http://www.w3.org/2000/svg'>"
	"<path id='c' fill='#ff0000' opacity='1' fill-rule='evenodd' "
	"d='M3 3 H21 V21 H3 Z'/></svg>";

static const char* COLOR_B =
	"<svg width='24' height='24' xmlns='http://www.w3.org/2000/svg'>"
	"<path id='c' fill='#0000ff' opacity='0.5' fill-rule='evenodd' "
	"d='M3 3 H21 V21 H3 Z'/></svg>";

/* Two top-level outers; the second carries a hole and a curved outline. */
static const char* OWN_A =
	"<svg width='24' height='24' xmlns='http://www.w3.org/2000/svg'>"
	"<path id='o' fill='#334455' fill-rule='evenodd' "
	"d='M1 1 H9 V9 H1 Z M11 1 H23 V23 H11 Z M15 5 H21 V19 H15 Z'/></svg>";

static const char* OWN_B =
	"<svg width='24' height='24' xmlns='http://www.w3.org/2000/svg'>"
	"<path id='o' fill='#554433' fill-rule='evenodd' "
	"d='M9 9 V1 H1 V9 Z"
	" M11 1 C15 2 19 2 23 1 C23 9 23 15 23 23 C19 22 15 22 11 23 C11 15 11 9 11 1 Z"
	" M15 5 H21 V19 H15 Z'/></svg>";

/* Two holes on the diagonal, swappable across the endpoints.  Squared
 * centroid distances tie, so the tie-break must pick the end contour's
 * lexicographically smallest index list (identity pairing). */
static const char* TIE_A =
	"<svg width='24' height='24' xmlns='http://www.w3.org/2000/svg'>"
	"<path id='t' fill='#228822' fill-rule='evenodd' "
	"d='M1 1 H23 V23 H1 Z M3 3 H7 V7 H3 Z M13 13 H17 V17 H13 Z'/></svg>";

static const char* TIE_B =
	"<svg width='24' height='24' xmlns='http://www.w3.org/2000/svg'>"
	"<path id='t' fill='#882288' fill-rule='evenodd' "
	"d='M1 1 H23 V23 H1 Z M3 13 H7 V17 H3 Z M13 3 H17 V7 H13 Z'/></svg>";

/* ------------------------------------------------------------------------- */
/* morphAlignment: start-point independent interpolation                     */
/* ------------------------------------------------------------------------- */

static int alignment_curve_start(void)
{
	NSVGimage* a = NULL;
	NSVGimage* b = NULL;
	NSVGmorphPlan* plan;
	NSVGrasterizer* r = nsvgCreateRasterizer();
	unsigned char pm[PIX], pz[PIX], po[PIX], orig0[PIX], orig1[PIX];
	NSVGimage* z;
	NSVGimage* m;
	NSVGimage* o;

	TASK_CHECK(parse_copy(MULTI_A, &a) != NULL && a != NULL);
	TASK_CHECK(parse_copy(MULTI_B, &b) != NULL && b != NULL);
	TASK_CHECK(r != NULL);

	plan = nsvgMorphPlanCreate(a, b);
	TASK_CHECK(plan != NULL);
	render(r, a, orig0);
	render(r, b, orig1);
	nsvgDelete(a);
	nsvgDelete(b);

	z = nsvgMorphSample(plan, 0.0);
	m = nsvgMorphSample(plan, 0.5);
	o = nsvgMorphSample(plan, 1.0);
	TASK_CHECK(z && m && o);

	render(r, z, pz);
	render(r, m, pm);
	render(r, o, po);
	/* Both endpoints must rasterise identically to the originals. */
	TASK_CHECK(pixel_eq(pz, orig0));
	TASK_CHECK(pixel_eq(po, orig1));

	TASK_CHECK(opaque_count(pm) > 0);
	TASK_CHECK(alpha_at(pm, 12, 12) > 0);        /* body between the holes */
	TASK_CHECK(alpha_at(pm, 5, 5) == 0);         /* small hole region */
	TASK_CHECK(alpha_at(pm, 18, 18) == 0);       /* large hole region */
	TASK_CHECK(alpha_at(pm, 12, 2) > 0);         /* on the ring itself */

	/* A second, out-of-order sample must not disturb the first. */
	{
		NSVGimage* q = nsvgMorphSample(plan, 0.25);
		unsigned char pq[PIX];
		TASK_CHECK(q != NULL);
		render(r, q, pq);
		render(r, m, pz);
		TASK_CHECK(pixel_eq(pz, pm));
		nsvgDelete(q);
	}

	nsvgDelete(z);
	nsvgDelete(m);
	nsvgDelete(o);
	nsvgMorphPlanDestroy(plan);
	nsvgDeleteRasterizer(r);
	return 0;
}

/* Multiple shapes, ids listed in opposite orders between the images. */
static int alignment_multi_shape(void)
{
	NSVGimage* a = NULL;
	NSVGimage* b = NULL;
	NSVGmorphPlan* plan;
	NSVGrasterizer* r = nsvgCreateRasterizer();
	unsigned char orig0[PIX], orig1[PIX], pz[PIX], po[PIX], pm[PIX];
	NSVGimage* z;
	NSVGimage* o;
	NSVGimage* m;

	TASK_CHECK(parse_copy(MULTI_SHAPE_A, &a) != NULL && a != NULL);
	TASK_CHECK(parse_copy(MULTI_SHAPE_B, &b) != NULL && b != NULL);
	TASK_CHECK(r != NULL);
	render(r, a, orig0);
	render(r, b, orig1);

	plan = nsvgMorphPlanCreate(a, b);
	TASK_CHECK(plan != NULL);
	nsvgDelete(a);
	nsvgDelete(b);

	z = nsvgMorphSample(plan, 0.0);
	o = nsvgMorphSample(plan, 1.0);
	m = nsvgMorphSample(plan, 0.5);
	TASK_CHECK(z && o && m);
	render(r, z, pz);
	render(r, o, po);
	TASK_CHECK(pixel_eq(pz, orig0));
	TASK_CHECK(pixel_eq(po, orig1));

	render(r, m, pm);
	/* 'left' keeps its hole; 'right' stays a closed blob. */
	TASK_CHECK(alpha_at(pm, 6, 6) == 0);
	TASK_CHECK(alpha_at(pm, 3, 3) > 0);
	TASK_CHECK(alpha_at(pm, 18, 18) > 0);

	nsvgDelete(z);
	nsvgDelete(o);
	nsvgDelete(m);
	nsvgMorphPlanDestroy(plan);
	nsvgDeleteRasterizer(r);
	return 0;
}

/* Sampling many times must leave earlier samples byte-identical. */
static int alignment_repeat_samples(void)
{
	NSVGimage* a = NULL;
	NSVGimage* b = NULL;
	NSVGmorphPlan* plan;
	NSVGrasterizer* r = nsvgCreateRasterizer();
	unsigned char first[PIX], now[PIX], rendered[PIX];
	NSVGimage* s;
	int i;

	TASK_CHECK(parse_copy(MULTI_A, &a) != NULL && a != NULL);
	TASK_CHECK(parse_copy(MULTI_B, &b) != NULL && b != NULL);
	TASK_CHECK(r != NULL);
	plan = nsvgMorphPlanCreate(a, b);
	TASK_CHECK(plan != NULL);
	nsvgDelete(a);
	nsvgDelete(b);

	s = nsvgMorphSample(plan, 0.4);
	TASK_CHECK(s != NULL);
	render(r, s, first);
	nsvgDelete(s);

	for (i = 1; i <= 8; ++i) {
		double t = 0.05 * (double)i;
		NSVGimage* next = nsvgMorphSample(plan, t);
		TASK_CHECK(next != NULL);
		render(r, next, rendered);
		/* Re-render a fresh 0.4 sample every iteration; it must match. */
		s = nsvgMorphSample(plan, 0.4);
		TASK_CHECK(s != NULL);
		render(r, s, now);
		TASK_CHECK(pixel_eq(now, first));
		nsvgDelete(s);
		nsvgDelete(next);
	}

	nsvgMorphPlanDestroy(plan);
	nsvgDeleteRasterizer(r);
	return 0;
}

/* ------------------------------------------------------------------------- */
/* morphHoles: containment pairing, winding, hole preservation               */
/* ------------------------------------------------------------------------- */

static int holes_survive_midpoint(void)
{
	NSVGimage* a = NULL;
	NSVGimage* b = NULL;
	NSVGmorphPlan* plan;
	NSVGrasterizer* r = nsvgCreateRasterizer();
	unsigned char mid[PIX];
	NSVGimage* m;
	int x, y;

	TASK_CHECK(parse_copy(HOLE_A, &a) != NULL && a != NULL);
	TASK_CHECK(parse_copy(HOLE_B, &b) != NULL && b != NULL);
	TASK_CHECK(r != NULL);
	plan = nsvgMorphPlanCreate(a, b);
	TASK_CHECK(plan != NULL);
	nsvgDelete(a);
	nsvgDelete(b);

	m = nsvgMorphSample(plan, 0.5);
	TASK_CHECK(m != NULL);
	render(r, m, mid);

	/* The outer body stays filled while the hole stays open.  HOLE_A spans
	 * [2,22] and HOLE_B spans [6,18]; the midpoint outer body is [4,20]. */
	TASK_CHECK(alpha_at(mid, 6, 6) > 0);
	TASK_CHECK(alpha_at(mid, 18, 18) > 0);
	TASK_CHECK(alpha_at(mid, 12, 12) == 0);
	TASK_CHECK(alpha_at(mid, 12, 6) > 0);        /* body above the hole */
	TASK_CHECK(alpha_at(mid, 6, 12) > 0);        /* body left of the hole */

	/* Interior of the outer body stays opaque across the transition. */
	for (y = 6; y <= 18; y += 3) {
		for (x = 6; x <= 18; x += 3) {
			int in_hole = (x >= 9 && x <= 15 && y >= 9 && y <= 15);
			if (in_hole) continue;
			TASK_CHECK(alpha_at(mid, x, y) > 0);
		}
	}

	nsvgDelete(m);
	nsvgMorphPlanDestroy(plan);
	nsvgDeleteRasterizer(r);
	return 0;
}

static int holes_closest_pairing(void)
{
	NSVGimage* a = NULL;
	NSVGimage* b = NULL;
	NSVGmorphPlan* plan;
	NSVGrasterizer* r = nsvgCreateRasterizer();
	unsigned char mid[PIX];
	NSVGimage* m;

	TASK_CHECK(parse_copy(MULTI_A, &a) != NULL && a != NULL);
	TASK_CHECK(parse_copy(MULTI_B, &b) != NULL && b != NULL);
	TASK_CHECK(r != NULL);
	plan = nsvgMorphPlanCreate(a, b);
	TASK_CHECK(plan != NULL);
	nsvgDelete(a);
	nsvgDelete(b);
	m = nsvgMorphSample(plan, 0.5);
	TASK_CHECK(m != NULL);
	render(r, m, mid);

	/* Both holes are open at the midpoint (cross-paired holes would sweep
	 * through each other and close one of them). */
	TASK_CHECK(alpha_at(mid, 5, 5) == 0);
	TASK_CHECK(alpha_at(mid, 18, 18) == 0);
	TASK_CHECK(alpha_at(mid, 12, 12) > 0);

	nsvgDelete(m);
	nsvgMorphPlanDestroy(plan);
	nsvgDeleteRasterizer(r);
	return 0;
}

/* Tied centroid distances: lexicographic tie-break must keep identity. */
static int holes_tie_break(void)
{
	NSVGimage* a = NULL;
	NSVGimage* b = NULL;
	NSVGmorphPlan* plan;
	NSVGrasterizer* r = nsvgCreateRasterizer();
	unsigned char mid[PIX];
	NSVGimage* m;

	TASK_CHECK(parse_copy(TIE_A, &a) != NULL && a != NULL);
	TASK_CHECK(parse_copy(TIE_B, &b) != NULL && b != NULL);
	TASK_CHECK(r != NULL);
	plan = nsvgMorphPlanCreate(a, b);
	TASK_CHECK(plan != NULL);
	nsvgDelete(a);
	nsvgDelete(b);
	m = nsvgMorphSample(plan, 0.5);
	TASK_CHECK(m != NULL);
	render(r, m, mid);

	/* Identity pairing slides each hole horizontally, giving two holes on one
	 * row centred near y=12.  The swapped pairing would stack the holes
	 * vertically and leave a clear body column at x=12. */
	TASK_CHECK(alpha_at(mid, 5, 10) == 0);
	TASK_CHECK(alpha_at(mid, 15, 10) == 0);
	TASK_CHECK(alpha_at(mid, 12, 10) > 0);   /* body between the two holes */
	TASK_CHECK(alpha_at(mid, 5, 3) > 0);     /* body above the holes */
	TASK_CHECK(alpha_at(mid, 5, 20) > 0);    /* body below the holes */

	nsvgDelete(m);
	nsvgMorphPlanDestroy(plan);
	nsvgDeleteRasterizer(r);
	return 0;
}

/* ------------------------------------------------------------------------- */
/* morphOwnership: colours, opacity and plan lifetime                        */
/* ------------------------------------------------------------------------- */

static int ownership_colour_lerp(void)
{
	NSVGimage* a = NULL;
	NSVGimage* b = NULL;
	NSVGmorphPlan* plan;
	NSVGrasterizer* r = nsvgCreateRasterizer();
	unsigned char mid[PIX];
	NSVGimage* m;
	const unsigned char* px;
	unsigned int rr, gg, bb, aa;

	TASK_CHECK(parse_copy(COLOR_A, &a) != NULL && a != NULL);
	TASK_CHECK(parse_copy(COLOR_B, &b) != NULL && b != NULL);
	TASK_CHECK(r != NULL);
	plan = nsvgMorphPlanCreate(a, b);
	TASK_CHECK(plan != NULL);
	nsvgDelete(a);
	nsvgDelete(b); /* inputs released before sampling */

	m = nsvgMorphSample(plan, 0.5);
	TASK_CHECK(m != NULL);
	render(r, m, mid);
	px = &mid[(12 * W + 12) * 4];
	rr = px[0]; gg = px[1]; bb = px[2]; aa = px[3];
	/* Red -> blue at t=0.5, effective alpha 255 -> 128 at t=0.5. */
	TASK_CHECK(rr > 115 && rr < 140);
	TASK_CHECK(gg < 8);
	TASK_CHECK(bb > 115 && bb < 140);
	TASK_CHECK(aa > 180 && aa < 202);

	nsvgDelete(m);
	nsvgMorphPlanDestroy(plan);
	nsvgDeleteRasterizer(r);
	return 0;
}

static int ownership_endpoints_after_inputs_deleted(void)
{
	NSVGimage* a = NULL;
	NSVGimage* b = NULL;
	NSVGmorphPlan* plan;
	NSVGrasterizer* r = nsvgCreateRasterizer();
	unsigned char orig0[PIX], orig1[PIX], s0[PIX], s1[PIX];
	NSVGimage* z;
	NSVGimage* o;

	TASK_CHECK(parse_copy(OWN_A, &a) != NULL && a != NULL);
	TASK_CHECK(parse_copy(OWN_B, &b) != NULL && b != NULL);
	TASK_CHECK(r != NULL);
	render(r, a, orig0);
	render(r, b, orig1);
	plan = nsvgMorphPlanCreate(a, b);
	TASK_CHECK(plan != NULL);
	nsvgDelete(a);
	nsvgDelete(b);

	z = nsvgMorphSample(plan, -1.0);
	o = nsvgMorphSample(plan, 2.0);
	TASK_CHECK(z && o);
	render(r, z, s0);
	render(r, o, s1);
	TASK_CHECK(pixel_eq(s0, orig0));
	TASK_CHECK(pixel_eq(s1, orig1));

	nsvgDelete(z);
	nsvgDelete(o);
	nsvgMorphPlanDestroy(plan);
	nsvgDeleteRasterizer(r);
	return 0;
}

static int ownership_rejects_invalid(void)
{
	NSVGimage* a = NULL;
	NSVGimage* b = NULL;
	NSVGimage bad;
	static const char* MISSING_ID =
		"<svg width='24' height='24'><path fill='#000000' "
		"d='M1 1 H9 V9 H1 Z'/></svg>";
	static const char* DUPLICATE_ID =
		"<svg width='24' height='24'><path id='k' fill='#000000' "
		"d='M1 1 H9 V9 H1 Z'/><path id='k' fill='#000000' "
		"d='M11 1 H23 V23 H11 Z'/></svg>";
	static const char* OPEN_PATH =
		"<svg width='24' height='24'><path id='k' fill='#000000' "
		"d='M1 1 H9 V9'/></svg>";
	static const char* CROSSING =
		"<svg width='24' height='24'><path id='k' fill='#000000' "
		"d='M1 1 H23 V23 H1 Z M1 23 H23 V1 H1 Z'/></svg>";
	static const char* DEPTH_A =
		"<svg width='24' height='24'><path id='k' fill='#000000' fill-rule='evenodd' "
		"d='M1 1 H23 V23 H1 Z M6 6 H18 V18 H6 Z'/></svg>";
	static const char* DEPTH_B =
		"<svg width='24' height='24'><path id='k' fill='#000000' fill-rule='evenodd' "
		"d='M1 1 H23 V23 H1 Z M6 6 H18 V18 H6 Z M9 9 H15 V15 H9 Z'/></svg>";

	/* Missing id. */
	TASK_CHECK(parse_copy(MISSING_ID, &a) != NULL && a != NULL);
	TASK_CHECK(parse_copy(OWN_A, &b) != NULL && b != NULL);
	TASK_CHECK(nsvgMorphPlanCreate(a, b) == NULL);
	nsvgDelete(a);
	nsvgDelete(b);

	/* Duplicate id. */
	TASK_CHECK(parse_copy(DUPLICATE_ID, &a) != NULL && a != NULL);
	TASK_CHECK(parse_copy(OWN_A, &b) != NULL && b != NULL);
	TASK_CHECK(nsvgMorphPlanCreate(a, b) == NULL);
	nsvgDelete(a);
	nsvgDelete(b);

	/* Open path. */
	TASK_CHECK(parse_copy(OPEN_PATH, &a) != NULL && a != NULL);
	TASK_CHECK(parse_copy(OWN_A, &b) != NULL && b != NULL);
	TASK_CHECK(nsvgMorphPlanCreate(a, b) == NULL);
	nsvgDelete(a);
	nsvgDelete(b);

	/* Crossing contours. */
	TASK_CHECK(parse_copy(CROSSING, &a) != NULL && a != NULL);
	TASK_CHECK(parse_copy(OWN_A, &b) != NULL && b != NULL);
	TASK_CHECK(nsvgMorphPlanCreate(a, b) == NULL);
	nsvgDelete(a);
	nsvgDelete(b);

	/* Hierarchy depths differ: outer + hole vs outer + hole + island. */
	TASK_CHECK(parse_copy(DEPTH_A, &a) != NULL && a != NULL);
	TASK_CHECK(parse_copy(DEPTH_B, &b) != NULL && b != NULL);
	TASK_CHECK(nsvgMorphPlanCreate(a, b) == NULL);
	nsvgDelete(a);
	nsvgDelete(b);

	/* Unmatched root counts: two outers vs one. */
	TASK_CHECK(parse_copy(OWN_A, &a) != NULL && a != NULL);
	TASK_CHECK(parse_copy(HOLE_A, &b) != NULL && b != NULL);
	TASK_CHECK(nsvgMorphPlanCreate(a, b) == NULL);
	nsvgDelete(a);
	nsvgDelete(b);

	/* Null / empty inputs. */
	bad.width = W; bad.height = H; bad.shapes = NULL;
	TASK_CHECK(nsvgMorphPlanCreate(&bad, &bad) == NULL);
	return 0;
}

/* ------------------------------------------------------------------------- */
/* Registration                                                              */
/* ------------------------------------------------------------------------- */

const struct task_case task_cases[] = {
	{ "morphAlignment", "curve_start",       alignment_curve_start },
	{ "morphAlignment", "multi_shape",       alignment_multi_shape },
	{ "morphAlignment", "repeat_samples",    alignment_repeat_samples },
	{ "morphHoles",     "survive_midpoint",  holes_survive_midpoint },
	{ "morphHoles",     "closest_pairing",   holes_closest_pairing },
	{ "morphHoles",     "tie_break",         holes_tie_break },
	{ "morphOwnership", "colour_lerp",       ownership_colour_lerp },
	{ "morphOwnership", "endpoints",         ownership_endpoints_after_inputs_deleted },
	{ "morphOwnership", "rejects_invalid",   ownership_rejects_invalid },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
