#include "check.h"
#include "src/nanosvg_morph.h"
#include "src/nanosvgrast.h"
#include <string.h>

#define MW 24
#define MH 24
#define MSTRIDE (MW * 4)
#define MBYTES (MW * MH * 4)
#define PXL(buf, x, y, ch) (buf[((y) * MW + (x)) * 4 + (ch)])

static NSVGimage *parse_svg(const char *svg) {
    char buf[2048];
    strcpy(buf, svg);
    return nsvgParse(buf, "px", 96);
}

static void render(const NSVGimage *img, unsigned char *out) {
    NSVGrasterizer *r = nsvgCreateRasterizer();
    nsvgRasterize(r, (NSVGimage *)img, 0, 0, 1, out, MW, MH, MSTRIDE);
    nsvgDeleteRasterizer(r);
}

/* Endpoints must reproduce the original renders, and the midpoint must keep
   the hole inside the body while blending the fill color. */
static int check_endpoints_and_mid(NSVGmorphPlan *plan, const char *svgA, const char *svgB,
                                   int hx, int hy, int bx, int by) {
    NSVGimage *origA = parse_svg(svgA), *origB = parse_svg(svgB);
    NSVGimage *s0, *s1, *sm;
    unsigned char refA[MBYTES], refB[MBYTES], out[MBYTES];
    int rc = 1;
    TASK_CHECK(origA && origB);
    render(origA, refA);
    render(origB, refB);
    nsvgDelete(origA);
    nsvgDelete(origB);
    s0 = nsvgMorphSample(plan, 0);
    s1 = nsvgMorphSample(plan, 1);
    sm = nsvgMorphSample(plan, 0.5);
    TASK_CHECK(s0 && s1 && sm);
    render(s0, out);
    TASK_CHECK(memcmp(out, refA, MBYTES) == 0);
    render(s1, out);
    TASK_CHECK(memcmp(out, refB, MBYTES) == 0);
    render(sm, out);
    TASK_CHECK(PXL(out, hx, hy, 3) == 0);        /* hole stays empty */
    TASK_CHECK(PXL(out, bx, by, 3) == 255);      /* body stays filled */
    TASK_CHECK(PXL(out, bx, by, 0) > 110 && PXL(out, bx, by, 0) < 145);
    TASK_CHECK(PXL(out, bx, by, 2) > 110 && PXL(out, bx, by, 2) < 145);
    TASK_CHECK(PXL(out, bx, by, 1) < 10);
    rc = 0;
    nsvgDelete(s0);
    nsvgDelete(s1);
    nsvgDelete(sm);
    return rc;
}

/* End shape starts at a different vertex, uses reversed winding and carries
   curved (cubic) edges; hole likewise. */
static int align_rotated_start(void) {
    static const char *svgA =
        "<svg width='24' height='24'><path id='sw' fill='#ff0000' fill-rule='evenodd' "
        "d='M2 2 H22 V22 H2 Z M7 7 H17 V17 H7 Z'/></svg>";
    static const char *svgB =
        "<svg width='24' height='24'><path id='sw' fill='#0000ff' fill-rule='evenodd' "
        "d='M22 22 V2 H2 C2 8 2 16 2 22 Z M17 17 V7 H7 C7 10 7 14 7 17 Z'/></svg>";
    NSVGimage *a = parse_svg(svgA), *b = parse_svg(svgB);
    NSVGmorphPlan *plan;
    int rc;
    TASK_CHECK(a && b);
    plan = nsvgMorphPlanCreate(a, b);
    TASK_CHECK(plan != NULL);
    nsvgDelete(a);
    nsvgDelete(b);
    rc = check_endpoints_and_mid(plan, svgA, svgB, 12, 12, 3, 3);
    TASK_CHECK(rc == 0);
    nsvgMorphPlanDestroy(plan);
    return 0;
}

/* Start contour is a 4-segment circle, end contour an 8-segment octagon with
   reversed winding: segment counts differ, so a common split is required. */
static int align_segment_counts(void) {
    static const char *svgA =
        "<svg width='24' height='24'><path id='knob' fill='#00ff00' fill-rule='evenodd' "
        "d='M12 3 C16.97 3 21 7.03 21 12 C21 16.97 16.97 21 12 21 "
        "C7.03 21 3 16.97 3 12 C3 7.03 7.03 3 12 3 Z'/></svg>";
    static const char *svgB =
        "<svg width='24' height='24'><path id='knob' fill='#ff0000' fill-rule='evenodd' "
        "d='M12 3 L5.636 5.636 L3 12 L5.636 18.364 L12 21 L18.364 18.364 "
        "L21 12 L18.364 5.636 Z'/></svg>";
    NSVGimage *a = parse_svg(svgA), *b = parse_svg(svgB);
    NSVGmorphPlan *plan;
    NSVGimage *origA, *origB, *s0, *s1, *sm;
    unsigned char refA[MBYTES], refB[MBYTES], out[MBYTES];
    TASK_CHECK(a && b);
    plan = nsvgMorphPlanCreate(a, b);
    TASK_CHECK(plan != NULL);
    origA = parse_svg(svgA);
    origB = parse_svg(svgB);
    render(origA, refA);
    render(origB, refB);
    nsvgDelete(origA);
    nsvgDelete(origB);
    nsvgDelete(a);
    nsvgDelete(b);
    s0 = nsvgMorphSample(plan, 0);
    s1 = nsvgMorphSample(plan, 1);
    sm = nsvgMorphSample(plan, 0.5);
    TASK_CHECK(s0 && s1 && sm);
    render(s0, out);
    TASK_CHECK(memcmp(out, refA, MBYTES) == 0);
    render(s1, out);
    TASK_CHECK(memcmp(out, refB, MBYTES) == 0);
    render(sm, out);
    TASK_CHECK(PXL(out, 12, 12, 3) == 255);   /* center covered */
    TASK_CHECK(PXL(out, 1, 1, 3) == 0);       /* corner stays empty */
    TASK_CHECK(PXL(out, 12, 4, 3) == 255);    /* near top covered */
    TASK_CHECK(PXL(out, 12, 12, 0) > 110 && PXL(out, 12, 12, 0) < 145);
    TASK_CHECK(PXL(out, 12, 12, 1) > 110 && PXL(out, 12, 12, 1) < 145);
    TASK_CHECK(PXL(out, 12, 12, 2) < 10);
    nsvgDelete(s0);
    nsvgDelete(s1);
    nsvgDelete(sm);
    nsvgMorphPlanDestroy(plan);
    return 0;
}

/* Two holes under one outer ring; the end file lists them in swapped order
   and slightly moved, so centroid pairing must match them correctly. */
static int holes_two_reordered(void) {
    static const char *svgA =
        "<svg width='24' height='24'><path id='holes' fill='#ff0000' fill-rule='evenodd' "
        "d='M1 1 H23 V23 H1 Z M3 3 H9 V9 H3 Z M15 15 H21 V21 H15 Z'/></svg>";
    static const char *svgB =
        "<svg width='24' height='24'><path id='holes' fill='#0000ff' fill-rule='evenodd' "
        "d='M23 23 V1 H1 V23 Z M14 14 H20 V20 H14 Z M4 4 H10 V10 H4 Z'/></svg>";
    NSVGimage *a = parse_svg(svgA), *b = parse_svg(svgB);
    NSVGmorphPlan *plan;
    NSVGimage *sm;
    unsigned char out[MBYTES];
    TASK_CHECK(a && b);
    plan = nsvgMorphPlanCreate(a, b);
    TASK_CHECK(plan != NULL);
    nsvgDelete(a);
    nsvgDelete(b);
    sm = nsvgMorphSample(plan, 0.5);
    TASK_CHECK(sm != NULL);
    render(sm, out);
    /* mid holes: 3.5..9.5 and 14.5..20.5 if pairing matched by proximity */
    TASK_CHECK(PXL(out, 5, 5, 3) == 0);
    TASK_CHECK(PXL(out, 17, 17, 3) == 0);
    TASK_CHECK(PXL(out, 19, 19, 3) == 0);
    TASK_CHECK(PXL(out, 12, 12, 3) == 255);
    TASK_CHECK(PXL(out, 6, 17, 3) == 255);
    TASK_CHECK(PXL(out, 17, 6, 3) == 255);
    TASK_CHECK(PXL(out, 2, 2, 3) == 255);
    nsvgDelete(sm);
    nsvgMorphPlanDestroy(plan);
    return 0;
}

/* Outer ring with a hole and a filled island inside the hole; the end file
   lists the island before the hole, so containment depth must drive pairing. */
static int holes_nested_islands(void) {
    static const char *svgA =
        "<svg width='24' height='24'><path id='nest' fill='#ff0000' fill-rule='evenodd' "
        "d='M1 1 H23 V23 H1 Z M5 5 H19 V19 H5 Z M9 9 H15 V15 H9 Z'/></svg>";
    static const char *svgB =
        "<svg width='24' height='24'><path id='nest' fill='#0000ff' fill-rule='evenodd' "
        "d='M23 23 V1 H1 V23 Z M10 10 H16 V16 H10 Z M6 6 H18 V18 H6 Z'/></svg>";
    NSVGimage *a = parse_svg(svgA), *b = parse_svg(svgB);
    NSVGmorphPlan *plan;
    NSVGimage *sm;
    unsigned char out[MBYTES];
    TASK_CHECK(a && b);
    plan = nsvgMorphPlanCreate(a, b);
    TASK_CHECK(plan != NULL);
    nsvgDelete(a);
    nsvgDelete(b);
    sm = nsvgMorphSample(plan, 0.5);
    TASK_CHECK(sm != NULL);
    render(sm, out);
    /* mid: hole band 5.5..18.5, island 9.5..15.5 */
    TASK_CHECK(PXL(out, 2, 2, 3) == 255);    /* outer ring body */
    TASK_CHECK(PXL(out, 20, 20, 3) == 255);  /* outer ring body */
    TASK_CHECK(PXL(out, 7, 7, 3) == 0);      /* hole band */
    TASK_CHECK(PXL(out, 17, 7, 3) == 0);     /* hole band */
    TASK_CHECK(PXL(out, 12, 12, 3) == 255);  /* island */
    nsvgDelete(sm);
    nsvgMorphPlanDestroy(plan);
    return 0;
}

/* Two separate top-level outer rings, each with a hole; the end file lists
   the rings in swapped order. */
static int holes_two_outers(void) {
    static const char *svgA =
        "<svg width='24' height='24'><path id='duo' fill='#ff0000' fill-rule='evenodd' "
        "d='M1 1 H11 V11 H1 Z M4 4 H8 V8 H4 Z M13 13 H23 V23 H13 Z M16 16 H20 V20 H16 Z'/></svg>";
    static const char *svgB =
        "<svg width='24' height='24'><path id='duo' fill='#0000ff' fill-rule='evenodd' "
        "d='M14 14 H22 V22 H14 Z M17 17 H19 V19 H17 Z M2 2 H10 V10 H2 Z M5 5 H7 V7 H5 Z'/></svg>";
    NSVGimage *a = parse_svg(svgA), *b = parse_svg(svgB);
    NSVGmorphPlan *plan;
    NSVGimage *sm;
    unsigned char out[MBYTES];
    TASK_CHECK(a && b);
    plan = nsvgMorphPlanCreate(a, b);
    TASK_CHECK(plan != NULL);
    nsvgDelete(a);
    nsvgDelete(b);
    sm = nsvgMorphSample(plan, 0.5);
    TASK_CHECK(sm != NULL);
    render(sm, out);
    /* mid: ring1 1.5..10.5 hole 4.5..7.5, ring2 13.5..22.5 hole 16.5..19.5 */
    TASK_CHECK(PXL(out, 6, 6, 3) == 0);
    TASK_CHECK(PXL(out, 18, 18, 3) == 0);
    TASK_CHECK(PXL(out, 2, 2, 3) == 255);
    TASK_CHECK(PXL(out, 21, 21, 3) == 255);
    TASK_CHECK(PXL(out, 12, 12, 3) == 0);
    nsvgDelete(sm);
    nsvgMorphPlanDestroy(plan);
    return 0;
}

/* Repeated sampling must not disturb frames sampled earlier. */
static int own_frames_independent(void) {
    static const char *svgA =
        "<svg width='24' height='24'><path id='k' fill='#ff0000' fill-rule='evenodd' "
        "d='M2 2 H22 V22 H2 Z M7 7 H17 V17 H7 Z'/></svg>";
    static const char *svgB =
        "<svg width='24' height='24'><path id='k' fill='#0000ff' fill-rule='evenodd' "
        "d='M22 22 V2 H2 C2 8 2 16 2 22 Z M17 17 V7 H7 C7 10 7 14 7 17 Z'/></svg>";
    NSVGimage *a = parse_svg(svgA), *b = parse_svg(svgB);
    NSVGmorphPlan *plan;
    NSVGimage *f1, *f2, *f3;
    unsigned char buf1[MBYTES], buf1copy[MBYTES], buf1again[MBYTES], buf2[MBYTES];
    TASK_CHECK(a && b);
    plan = nsvgMorphPlanCreate(a, b);
    TASK_CHECK(plan != NULL);
    nsvgDelete(a);
    nsvgDelete(b);
    f1 = nsvgMorphSample(plan, 0.25);
    TASK_CHECK(f1 != NULL);
    render(f1, buf1);
    memcpy(buf1copy, buf1, MBYTES);
    f2 = nsvgMorphSample(plan, 0.5);
    f3 = nsvgMorphSample(plan, 0.75);
    TASK_CHECK(f2 && f3);
    render(f2, buf2);
    /* frames differ from each other */
    TASK_CHECK(memcmp(buf1, buf2, MBYTES) != 0);
    /* frames own independent storage */
    TASK_CHECK(f1->shapes->paths->pts != f2->shapes->paths->pts);
    TASK_CHECK(f1->shapes->paths != f3->shapes->paths);
    /* the first frame was not rewritten by later sampling */
    render(f1, buf1again);
    TASK_CHECK(memcmp(buf1again, buf1copy, MBYTES) == 0);
    nsvgDelete(f1);
    nsvgDelete(f2);
    nsvgDelete(f3);
    nsvgMorphPlanDestroy(plan);
    return 0;
}

/* Invalid inputs are rejected and remain usable for standalone rendering. */
static int own_invalid_inputs(void) {
    static const char *svgOk =
        "<svg width='24' height='24'><path id='k' fill='#ff0000' fill-rule='evenodd' "
        "d='M2 2 H22 V22 H2 Z M7 7 H17 V17 H7 Z'/></svg>";
    static const char *svgNoId =
        "<svg width='24' height='24'><path fill='#0000ff' fill-rule='evenodd' "
        "d='M2 2 H22 V22 H2 Z M7 7 H17 V17 H7 Z'/></svg>";
    static const char *svgDupId =
        "<svg width='24' height='24'>"
        "<path id='k' fill='#0000ff' fill-rule='evenodd' d='M2 2 H22 V22 H2 Z M7 7 H17 V17 H7 Z'/>"
        "<path id='k' fill='#00ff00' fill-rule='evenodd' d='M4 4 H8 V8 H4 Z'/></svg>";
    static const char *svgOpen =
        "<svg width='24' height='24'><path id='k' fill='#0000ff' fill-rule='evenodd' "
        "d='M2 2 H22 V22 M7 7 H17 V17 H7 Z'/></svg>";
    static const char *svgMismatch =
        "<svg width='24' height='24'><path id='other' fill='#0000ff' fill-rule='evenodd' "
        "d='M2 2 H22 V22 H2 Z M7 7 H17 V17 H7 Z'/></svg>";
    static const char *svgCross =
        "<svg width='24' height='24'><path id='k' fill='#0000ff' fill-rule='evenodd' "
        "d='M2 2 H22 V22 H2 Z M12 4 H26 V20 H12 Z'/></svg>";
    static const char *svgHoleCount =
        "<svg width='24' height='24'><path id='k' fill='#0000ff' fill-rule='evenodd' "
        "d='M2 2 H22 V22 H2 Z M4 4 H8 V8 H4 Z M10 10 H14 V14 H10 Z'/></svg>";
    const char *bads[] = {svgNoId, svgDupId, svgOpen, svgMismatch, svgCross, svgHoleCount};
    unsigned char out[MBYTES];
    int i;
    for (i = 0; i < 6; ++i) {
        NSVGimage *a = parse_svg(svgOk), *b = parse_svg(bads[i]);
        NSVGmorphPlan *plan;
        TASK_CHECK(a && b);
        plan = nsvgMorphPlanCreate(a, b);
        TASK_CHECK(plan == NULL);
        /* inputs stay usable for standalone rendering after the failure */
        render(a, out);
        TASK_CHECK(PXL(out, 3, 3, 3) == 255);
        TASK_CHECK(PXL(out, 12, 12, 3) == 0);
        render(b, out);
        nsvgDelete(a);
        nsvgDelete(b);
    }
    TASK_CHECK(nsvgMorphPlanCreate(NULL, NULL) == NULL);
    {
        NSVGimage *a = parse_svg(svgOk);
        NSVGimage bad = {24, 24, NULL};
        TASK_CHECK(a != NULL);
        TASK_CHECK(nsvgMorphPlanCreate(a, &bad) == NULL);
        TASK_CHECK(nsvgMorphPlanCreate(&bad, a) == NULL);
        nsvgDelete(a);
    }
    return 0;
}

/* Effective alpha (fill alpha times shape opacity) is interpolated. */
static int own_effective_alpha(void) {
    static const char *svgA =
        "<svg width='24' height='24'><path id='k' opacity='0.4' fill='#ff0000' fill-rule='evenodd' "
        "d='M2 2 H22 V22 H2 Z M7 7 H17 V17 H7 Z'/></svg>";
    static const char *svgB =
        "<svg width='24' height='24'><path id='k' opacity='1.0' fill='#0000ff' fill-rule='evenodd' "
        "d='M2 2 H22 V22 H2 Z M7 7 H17 V17 H7 Z'/></svg>";
    NSVGimage *a = parse_svg(svgA), *b = parse_svg(svgB);
    NSVGimage *origA, *s0, *sm;
    NSVGmorphPlan *plan;
    unsigned char refA[MBYTES], out[MBYTES];
    TASK_CHECK(a && b);
    plan = nsvgMorphPlanCreate(a, b);
    TASK_CHECK(plan != NULL);
    origA = parse_svg(svgA);
    render(origA, refA);
    nsvgDelete(origA);
    nsvgDelete(a);
    nsvgDelete(b);
    s0 = nsvgMorphSample(plan, 0);
    sm = nsvgMorphSample(plan, 0.5);
    TASK_CHECK(s0 && sm);
    render(s0, out);
    TASK_CHECK(memcmp(out, refA, MBYTES) == 0);
    render(sm, out);
    /* effective alpha lerps 0.4 -> 1.0 to 0.7 (about 179) */
    TASK_CHECK(PXL(out, 3, 3, 3) > 160 && PXL(out, 3, 3, 3) < 200);
    TASK_CHECK(PXL(out, 3, 3, 0) > 100 && PXL(out, 3, 3, 0) < 150);
    TASK_CHECK(PXL(out, 3, 3, 2) > 100 && PXL(out, 3, 3, 2) < 150);
    TASK_CHECK(PXL(out, 12, 12, 3) == 0);
    nsvgDelete(s0);
    nsvgDelete(sm);
    nsvgMorphPlanDestroy(plan);
    return 0;
}

const struct task_case task_cases[] = {
    {"morphAlignment", "rotated_start", align_rotated_start},
    {"morphAlignment", "segment_count_mismatch", align_segment_counts},
    {"morphHoles", "two_holes_reordered", holes_two_reordered},
    {"morphHoles", "nested_islands", holes_nested_islands},
    {"morphHoles", "two_top_level_outers", holes_two_outers},
    {"morphOwnership", "frames_independent", own_frames_independent},
    {"morphOwnership", "invalid_inputs", own_invalid_inputs},
    {"morphOwnership", "effective_alpha", own_effective_alpha},
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
