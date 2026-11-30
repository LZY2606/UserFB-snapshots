#include "check.h"
#include "gemsiv/arcball/BallInertia.h"
#include <math.h>

/* Asymmetric little model: no two vertices share a coordinate plane. */
static const double MODEL[3][3] = {
    { 1.3, -0.7,  0.4},
    {-0.2,  1.1, -0.9},
    { 0.6,  0.3,  1.7}
};

/* Transform a vertex by the real Ball_Value matrix.  Ball stores the
 * transpose for GL, so the GL column-major transform is v' = m^T v. */
static void xform(const HMatrix m, const double v[3], double out[3])
{
    int i, j;
    for (i = 0; i < 3; i++) {
	double s = 0.0;
	for (j = 0; j < 3; j++) s += (double)m[j][i] * v[j];
	out[i] = s;
    }
}

static double matGap(const HMatrix a, const HMatrix b)
{
    double total = 0.0;
    int i, j;
    for (i = 0; i < 4; i++)
	for (j = 0; j < 4; j++)
	    total += fabs((double)a[i][j] - (double)b[i][j]);
    return total;
}

/* Largest difference between the two matrices' images of the model. */
static double vertGap(const HMatrix a, const HMatrix b)
{
    double worst = 0.0;
    int k, i;
    for (k = 0; k < 3; k++) {
	double va[3], vb[3];
	xform(a, MODEL[k], va);
	xform(b, MODEL[k], vb);
	for (i = 0; i < 3; i++) {
	    double d = fabs(va[i] - vb[i]);
	    if (d > worst) worst = d;
	}
    }
    return worst;
}

static BallInertia *make(BallData *ball, double decay)
{
    HVect center = {0.f, 0.f, 0.f, 0.f};
    Ball_Init(ball);
    Ball_Place(ball, center, 1.0f);
    return BallInertiaCreate(ball, decay);
}

/* The same quick flick used by several cases: press at t=0, drag
 * samples 20 ms apart, release at t=0.05. */
static void flick(BallInertia *bi)
{
    HVect p0 = {0.f, 0.f, 0.f, 0.f};
    HVect p1 = {0.12f, 0.04f, 0.f, 0.f};
    HVect p2 = {0.24f, 0.08f, 0.f, 0.f};
    BallInertiaBegin(bi, 0.0, p0);
    BallInertiaSample(bi, 0.02, p1);
    BallInertiaSample(bi, 0.04, p2);
    BallInertiaEnd(bi, 0.05);
}

/* --- inertiaFrames ------------------------------------------------- */

/* The same gesture, ticked at 30 Hz and at 144 Hz, must land on the
 * same pose after the same total elapsed time. */
static int caseSplitFrames(void)
{
    BallData da = {0}, db = {0};
    BallInertia *a = make(&da, 3.0), *b = make(&db, 3.0);
    HMatrix rel, ma, mb;
    double t;
    TASK_CHECK(a && b);
    flick(a);
    flick(b);
    Ball_Value(&da, rel);
    for (t = 0.1; t < 0.9; t += 1.0/30.0) TASK_CHECK(BallInertiaTick(a, t));
    TASK_CHECK(BallInertiaTick(a, 0.9));
    for (t = 0.1; t < 0.9; t += 1.0/144.0) TASK_CHECK(BallInertiaTick(b, t));
    TASK_CHECK(BallInertiaTick(b, 0.9));
    Ball_Value(&da, ma);
    Ball_Value(&db, mb);
    TASK_CHECK(matGap(rel, ma) > 0.1); /* the flick really spun */
    TASK_CHECK(matGap(ma, mb) < 1e-5);
    TASK_CHECK(vertGap(ma, mb) < 1e-5);
    BallInertiaDestroy(a);
    BallInertiaDestroy(b);
    return 0;
}

/* Drag input that went quiet more than 120 ms before release is stale
 * and must not launch inertia. */
static int caseStaleInputDies(void)
{
    BallData d = {0};
    BallInertia *bi = make(&d, 3.0);
    HVect p0 = {0.f, 0.f, 0.f, 0.f};
    HVect p1 = {0.12f, 0.04f, 0.f, 0.f};
    HVect p2 = {0.24f, 0.08f, 0.f, 0.f};
    HMatrix rel, spun;
    TASK_CHECK(bi != 0);
    TASK_CHECK(BallInertiaBegin(bi, 0.0, p0));
    TASK_CHECK(BallInertiaSample(bi, 0.02, p1));
    TASK_CHECK(BallInertiaSample(bi, 0.20, p2)); /* 180 ms gap: stale */
    TASK_CHECK(BallInertiaEnd(bi, 0.21));
    Ball_Value(&d, rel);
    TASK_CHECK(BallInertiaTick(bi, 1.0));
    Ball_Value(&d, spun);
    TASK_CHECK(matGap(rel, spun) < 1e-6);
    TASK_CHECK(vertGap(rel, spun) < 1e-6);
    BallInertiaDestroy(bi);
    return 0;
}

/* Two samples sharing a timestamp give a zero interval: no inertia. */
static int caseZeroIntervalDies(void)
{
    BallData d = {0};
    BallInertia *bi = make(&d, 3.0);
    HVect p0 = {0.f, 0.f, 0.f, 0.f};
    HVect p1 = {0.12f, 0.04f, 0.f, 0.f};
    HVect p2 = {0.24f, 0.08f, 0.f, 0.f};
    HVect p3 = {0.30f, 0.10f, 0.f, 0.f};
    HMatrix rel, spun;
    TASK_CHECK(bi != 0);
    TASK_CHECK(BallInertiaBegin(bi, 0.0, p0));
    TASK_CHECK(BallInertiaSample(bi, 0.02, p1));
    TASK_CHECK(BallInertiaSample(bi, 0.04, p2));
    TASK_CHECK(BallInertiaSample(bi, 0.04, p3)); /* zero interval */
    TASK_CHECK(BallInertiaEnd(bi, 0.05));
    Ball_Value(&d, rel);
    TASK_CHECK(BallInertiaTick(bi, 1.0));
    Ball_Value(&d, spun);
    TASK_CHECK(matGap(rel, spun) < 1e-6);
    TASK_CHECK(vertGap(rel, spun) < 1e-6);
    BallInertiaDestroy(bi);
    return 0;
}

/* Backwards timestamps are rejected and leave the pose untouched. */
static int caseBackwardsRejected(void)
{
    BallData d = {0};
    BallInertia *bi = make(&d, 3.0);
    HVect p0 = {0.f, 0.f, 0.f, 0.f};
    HVect p1 = {0.12f, 0.04f, 0.f, 0.f};
    HMatrix before, after;
    TASK_CHECK(bi != 0);
    flick(bi);
    TASK_CHECK(BallInertiaTick(bi, 0.5));
    Ball_Value(&d, before);
    TASK_CHECK(!BallInertiaTick(bi, 0.49));  /* backwards tick */
    TASK_CHECK(!BallInertiaBegin(bi, 0.4, p0)); /* backwards press */
    Ball_Value(&d, after);
    TASK_CHECK(matGap(before, after) < 1e-7);
    TASK_CHECK(vertGap(before, after) < 1e-7);
    TASK_CHECK(BallInertiaBegin(bi, 0.6, p0)); /* re-grab stops the spin */
    TASK_CHECK(!BallInertiaSample(bi, 0.55, p1)); /* backwards sample */
    TASK_CHECK(BallInertiaSample(bi, 0.62, p1));
    TASK_CHECK(BallInertiaEnd(bi, 0.63));
    TASK_CHECK(!BallInertiaEnd(bi, 0.7)); /* not dragging anymore */
    BallInertiaDestroy(bi);
    return 0;
}

/* --- inertiaAxis --------------------------------------------------- */

/* With the body-axis constraint locked, the inertial spin must keep
 * integrating about the world axis frozen by this gesture, not drift
 * to a camera axis. */
static int caseBodyAxisFrozen(void)
{
    BallData d = {0};
    BallInertia *bi = make(&d, 3.0);
    HVect c  = {0.f, 0.f, 0.f, 0.f};
    HVect t1 = {0.05f, 0.15f, 0.f, 0.f};
    HVect t2 = {0.10f, 0.30f, 0.f, 0.f};
    HVect p0 = {0.10f, 0.f, 0.f, 0.f};
    HVect p1 = {0.25f, 0.03f, 0.f, 0.f};
    HVect p2 = {0.40f, 0.06f, 0.f, 0.f};
    HMatrix tilt, rel, spun;
    double axis[3];
    int idx, k, i;
    TASK_CHECK(bi != 0);
    /* Tilt the model so the body axes leave the camera frame. */
    TASK_CHECK(BallInertiaBegin(bi, 0.0, c));
    TASK_CHECK(BallInertiaSample(bi, 0.02, t1));
    TASK_CHECK(BallInertiaSample(bi, 0.04, t2));
    TASK_CHECK(BallInertiaEnd(bi, 0.05));
    TASK_CHECK(BallInertiaInterrupt(bi, 0.05)); /* kill the tilt spin */
    Ball_Value(&d, tilt);
    Ball_UseSet(&d, BodyAxes);
    /* Locked drag; the frozen world axis is the body axis row as of
     * the start of this gesture. */
    TASK_CHECK(BallInertiaBegin(bi, 0.5, p0));
    idx = d.axisIndex;
    TASK_CHECK(idx >= 0 && idx < 3);
    TASK_CHECK(BallInertiaSample(bi, 0.52, p1));
    TASK_CHECK(BallInertiaSample(bi, 0.54, p2));
    TASK_CHECK(BallInertiaEnd(bi, 0.55));
    Ball_Value(&d, rel);
    for (i = 0; i < 3; i++) axis[i] = tilt[idx][i];
    TASK_CHECK(BallInertiaTick(bi, 1.5));
    Ball_Value(&d, spun);
    TASK_CHECK(matGap(rel, spun) > 0.05); /* it kept spinning */
    /* A rotation about the frozen axis preserves its dot product with
     * every model vertex. */
    for (k = 0; k < 3; k++) {
	double vr[3], vs[3], dr = 0.0, ds = 0.0;
	xform(rel, MODEL[k], vr);
	xform(spun, MODEL[k], vs);
	for (i = 0; i < 3; i++) { dr += axis[i]*vr[i]; ds += axis[i]*vs[i]; }
	TASK_CHECK(fabs(dr - ds) < 1e-4);
    }
    /* The tilt moved the body axis off every camera axis, so no camera
     * axis component of the model may be preserved: the spin is not a
     * camera-frame rotation. */
    {
	int cam;
	double worst = 0.0;
	for (cam = 0; cam < 3; cam++) {
	    if (fabs(axis[cam]) > 0.9) continue; /* skip near-parallel */
	    for (k = 0; k < 3; k++) {
		double vr[3], vs[3], d;
		xform(rel, MODEL[k], vr);
		xform(spun, MODEL[k], vs);
		d = fabs(vr[cam] - vs[cam]);
		if (d > worst) worst = d;
	    }
	}
	TASK_CHECK(worst > 1e-3);
    }
    BallInertiaDestroy(bi);
    return 0;
}

/* With the camera-axis constraint locked, the spin stays on the fixed
 * camera axis chosen by the gesture. */
static int caseCameraAxisLocked(void)
{
    BallData d = {0};
    BallInertia *bi = make(&d, 3.0);
    HVect p0 = {0.20f, 0.f, 0.f, 0.f};
    HVect p1 = {0.35f, 0.f, 0.f, 0.f};
    HVect p2 = {0.50f, 0.f, 0.f, 0.f};
    HMatrix rel, spun;
    double axis[3] = {0.0, 0.0, 0.0};
    int idx, k, i;
    TASK_CHECK(bi != 0);
    Ball_UseSet(&d, CameraAxes);
    TASK_CHECK(BallInertiaBegin(bi, 0.0, p0));
    idx = d.axisIndex;
    TASK_CHECK(idx >= 0 && idx < 3);
    TASK_CHECK(BallInertiaSample(bi, 0.02, p1));
    TASK_CHECK(BallInertiaSample(bi, 0.04, p2));
    TASK_CHECK(BallInertiaEnd(bi, 0.05));
    Ball_Value(&d, rel);
    axis[idx] = 1.0; /* camera axes are the fixed identity rows */
    TASK_CHECK(BallInertiaTick(bi, 1.0));
    Ball_Value(&d, spun);
    TASK_CHECK(matGap(rel, spun) > 0.05);
    for (k = 0; k < 3; k++) {
	double vr[3], vs[3], dr = 0.0, ds = 0.0;
	xform(rel, MODEL[k], vr);
	xform(spun, MODEL[k], vs);
	for (i = 0; i < 3; i++) { dr += axis[i]*vr[i]; ds += axis[i]*vs[i]; }
	TASK_CHECK(fabs(dr - ds) < 1e-4);
    }
    BallInertiaDestroy(bi);
    return 0;
}

/* --- inertiaInterrupt ---------------------------------------------- */

/* Grabbing the model again ends the spin immediately at the pose the
 * spin had reached at the grab time. */
static int caseRegrabFreezes(void)
{
    BallData da = {0}, db = {0};
    BallInertia *a = make(&da, 3.0), *b = make(&db, 3.0);
    HVect c  = {0.f, 0.f, 0.f, 0.f};
    HVect p1 = {0.12f, 0.04f, 0.f, 0.f};
    HVect p2 = {0.24f, 0.08f, 0.f, 0.f};
    HMatrix want, got, rel, after;
    TASK_CHECK(a && b);
    flick(a);
    flick(b);
    TASK_CHECK(BallInertiaTick(a, 0.3));
    TASK_CHECK(BallInertiaTick(b, 0.4)); /* control: spin pose at 0.4 */
    Ball_Value(&db, want);
    TASK_CHECK(BallInertiaBegin(a, 0.4, c)); /* re-grab mid-spin */
    Ball_Value(&da, got);
    TASK_CHECK(matGap(want, got) < 1e-6);
    TASK_CHECK(vertGap(want, got) < 1e-6);
    TASK_CHECK(BallInertiaTick(a, 0.45)); /* old spin is dead */
    Ball_Value(&da, after);
    TASK_CHECK(matGap(got, after) < 1e-7);
    /* Drag on, but let the input go stale before release: no new spin. */
    TASK_CHECK(BallInertiaSample(a, 0.46, p1));
    TASK_CHECK(BallInertiaSample(a, 0.64, p2)); /* 180 ms gap */
    TASK_CHECK(BallInertiaEnd(a, 0.65));
    Ball_Value(&da, rel);
    TASK_CHECK(BallInertiaTick(a, 1.0));
    Ball_Value(&da, after);
    TASK_CHECK(matGap(rel, after) < 1e-6);
    TASK_CHECK(vertGap(rel, after) < 1e-6);
    BallInertiaDestroy(a);
    BallInertiaDestroy(b);
    return 0;
}

/* Interrupt stops the spin at the pose reached by the interrupt time;
 * later ticks no longer move the model. */
static int caseInterruptStops(void)
{
    BallData da = {0}, db = {0};
    BallInertia *a = make(&da, 3.0), *b = make(&db, 3.0);
    HMatrix want, got, after;
    TASK_CHECK(a && b);
    flick(a);
    flick(b);
    TASK_CHECK(BallInertiaTick(a, 0.3));
    TASK_CHECK(BallInertiaTick(b, 0.45)); /* control: spin pose at 0.45 */
    Ball_Value(&db, want);
    TASK_CHECK(BallInertiaInterrupt(a, 0.45));
    Ball_Value(&da, got);
    TASK_CHECK(matGap(want, got) < 1e-6);
    TASK_CHECK(vertGap(want, got) < 1e-6);
    TASK_CHECK(BallInertiaTick(a, 0.9)); /* stopped: no more motion */
    Ball_Value(&da, after);
    TASK_CHECK(matGap(got, after) < 1e-7);
    TASK_CHECK(vertGap(got, after) < 1e-7);
    TASK_CHECK(!BallInertiaInterrupt(a, 0.8)); /* backwards: rejected */
    TASK_CHECK(BallInertiaInterrupt(a, 0.95)); /* idempotent stop */
    Ball_Value(&da, after);
    TASK_CHECK(matGap(got, after) < 1e-7);
    BallInertiaDestroy(a);
    BallInertiaDestroy(b);
    return 0;
}

/* Resizing the canvas only remaps the mouse; the matrix already
 * published to the scene must not change. */
static int caseResizeKeepsPose(void)
{
    BallData d = {0};
    BallInertia *bi = make(&d, 3.0);
    HVect newCenter = {0.5f, -0.25f, 0.f, 0.f};
    HVect p0 = {0.5f, -0.25f, 0.f, 0.f};  /* the new center */
    HVect p1 = {1.0f, -0.25f, 0.f, 0.f};
    HVect p2 = {1.5f, -0.25f, 0.f, 0.f};
    HMatrix before, after, dragged;
    TASK_CHECK(bi != 0);
    flick(bi);
    TASK_CHECK(BallInertiaTick(bi, 0.4));
    Ball_Value(&d, before);
    Ball_Place(&d, newCenter, 2.5f); /* canvas resize: new mapping */
    Ball_Value(&d, after);
    TASK_CHECK(matGap(before, after) < 1e-7);
    TASK_CHECK(vertGap(before, after) < 1e-7);
    /* The controller still works with the new mapping. */
    TASK_CHECK(BallInertiaBegin(bi, 0.5, p0));
    TASK_CHECK(BallInertiaSample(bi, 0.52, p1));
    TASK_CHECK(BallInertiaSample(bi, 0.54, p2));
    TASK_CHECK(BallInertiaEnd(bi, 0.55));
    TASK_CHECK(BallInertiaInterrupt(bi, 0.55));
    Ball_Value(&d, dragged);
    TASK_CHECK(matGap(after, dragged) > 1e-3);
    BallInertiaDestroy(bi);
    return 0;
}

const struct task_case task_cases[] = {
    {"inertiaFrames",   "split30vs144",       caseSplitFrames},
    {"inertiaFrames",   "staleInputDies",     caseStaleInputDies},
    {"inertiaFrames",   "zeroIntervalDies",   caseZeroIntervalDies},
    {"inertiaFrames",   "backwardsRejected",  caseBackwardsRejected},
    {"inertiaAxis",     "bodyAxisFrozen",     caseBodyAxisFrozen},
    {"inertiaAxis",     "cameraAxisLocked",   caseCameraAxisLocked},
    {"inertiaInterrupt","regrabFreezes",      caseRegrabFreezes},
    {"inertiaInterrupt","interruptStops",     caseInterruptStops},
    {"inertiaInterrupt","resizeKeepsPose",    caseResizeKeepsPose},
};
const size_t task_case_count = sizeof(task_cases)/sizeof(task_cases[0]);
