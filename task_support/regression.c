#include "check.h"
#include "gemsiv/arcball/Ball.h"
#include "gemsiv/arcball/BallInertia.h"
#include <math.h>
#include <stdlib.h>

/* Asymmetric small inspection model: two distinct, off-axis vertices. */
static const HVect MODEL_PT[2] = {
    {0.30f, 0.10f, 0.05f, 1.f},
    {-0.20f, 0.25f, -0.15f, 1.f}
};

static HVect vmake(float x, float y)
{
    HVect v = {x, y, 0.f, 0.f};
    return v;
}

/* Transform a point by the real Ball_Value matrix (column vector). */
static HVect xform(const HMatrix m, HVect p)
{
    HVect o;
    o.x = m[0][0]*p.x + m[0][1]*p.y + m[0][2]*p.z + m[0][3]*p.w;
    o.y = m[1][0]*p.x + m[1][1]*p.y + m[1][2]*p.z + m[1][3]*p.w;
    o.z = m[2][0]*p.x + m[2][1]*p.y + m[2][2]*p.z + m[2][3]*p.w;
    o.w = 1.f;
    return o;
}

static void modelPose(BallData *b, HVect out[2])
{
    HMatrix m;
    int i;
    Ball_Value(b, m);
    for (i = 0; i < 2; ++i) out[i] = xform(m, MODEL_PT[i]);
}

static double pointGap(HVect a, HVect b)
{
    return fabs(a.x-b.x) + fabs(a.y-b.y) + fabs(a.z-b.z);
}

static double poseGap(const HVect a[2], const HVect b[2])
{
    return pointGap(a[0], b[0]) + pointGap(a[1], b[1]);
}

static double vdot(HVect a, HVect b)
{
    return a.x*b.x + a.y*b.y + a.z*b.z;
}

/* Constraint axis currently selected on the ball, as a world vector. */
static HVect selectedAxis(BallData *b)
{
    return *(HVect *)&b->sets[b->axisSet][b->axisIndex*4];
}

static void initBall(BallData *b)
{
    HVect center = {0,0,0,0};
    Ball_Init(b);
    Ball_Place(b, center, 1.f);
}

/* Standard flick: press at center, two drag samples, release at te. */
static int flick(BallData *b, double decay, double te, BallInertia **out)
{
    BallInertia *in = BallInertiaCreate(b, decay);
    HVect center = {0,0,0,0};
    TASK_CHECK(in != NULL);
    TASK_CHECK(BallInertiaBegin(in, 0.0, center));
    TASK_CHECK(BallInertiaSample(in, 0.02, vmake(0.12f, 0.04f)));
    TASK_CHECK(BallInertiaSample(in, 0.04, vmake(0.24f, 0.08f)));
    TASK_CHECK(BallInertiaEnd(in, te));
    *out = in;
    return 0;
}

/************************ inertiaFrames ************************/

static int case_frame_rate_split(void)
{
    BallData slow = {0}, fast = {0};
    BallInertia *a, *b;
    HVect pa[2], pb[2], released[2];
    int i;
    initBall(&slow);
    initBall(&fast);
    TASK_CHECK(flick(&slow, 3.0, 0.05, &a) == 0);
    TASK_CHECK(flick(&fast, 3.0, 0.05, &b) == 0);
    modelPose(&slow, released);
    /* 30 Hz vs 144 Hz frame grids after release, both ending at 0.50 s. */
    for (i = 1; 0.05 + i / 30.0 < 0.5; ++i)
	TASK_CHECK(BallInertiaTick(a, 0.05 + i / 30.0));
    TASK_CHECK(BallInertiaTick(a, 0.5));
    for (i = 1; 0.05 + i / 144.0 < 0.5; ++i)
	TASK_CHECK(BallInertiaTick(b, 0.05 + i / 144.0));
    TASK_CHECK(BallInertiaTick(b, 0.5));
    modelPose(&slow, pa);
    modelPose(&fast, pb);
    /* Closed-form integration: subdivision cannot change the endpoint. */
    TASK_CHECK(poseGap(pa, pb) < 1e-9);
    /* And the release pose really was left behind. */
    TASK_CHECK(poseGap(pa, released) > 1e-3);
    BallInertiaDestroy(a);
    BallInertiaDestroy(b);
    return 0;
}

static int case_decay_shrinks_steps(void)
{
    BallData damped = {0}, steady = {0};
    BallInertia *a, *b;
    HVect p0[2], p1[2], p2[2], p3[2], qa[2], qb[2], releaseA[2], releaseB[2];
    double step1, step2, dampedTravel, steadyTravel;
    initBall(&damped);
    initBall(&steady);
    TASK_CHECK(flick(&damped, 3.0, 0.05, &a) == 0);
    TASK_CHECK(flick(&steady, 0.0, 0.05, &b) == 0);
    modelPose(&damped, releaseA);
    modelPose(&steady, releaseB);
    TASK_CHECK(BallInertiaTick(a, 0.10));
    modelPose(&damped, p0);
    TASK_CHECK(BallInertiaTick(a, 0.15));
    modelPose(&damped, p1);
    TASK_CHECK(BallInertiaTick(a, 0.20));
    modelPose(&damped, p2);
    TASK_CHECK(BallInertiaTick(a, 0.25));
    modelPose(&damped, p3);
    /* Equal time windows carry decreasing angular displacement. */
    step1 = poseGap(p1, p0);
    step2 = poseGap(p3, p2);
    TASK_CHECK(step1 > step2 && step2 > 0.0);
    /* Same gesture, same horizon: no decay spins farther than decay = 3. */
    TASK_CHECK(BallInertiaTick(b, 0.25));
    modelPose(&damped, qa);
    modelPose(&steady, qb);
    dampedTravel = poseGap(qa, releaseA);
    steadyTravel = poseGap(qb, releaseB);
    TASK_CHECK(steadyTravel > dampedTravel);
    BallInertiaDestroy(a);
    BallInertiaDestroy(b);
    return 0;
}

static int case_backwards_rejected(void)
{
    BallData ball = {0};
    BallInertia *in;
    HVect before[2], after[2];
    initBall(&ball);
    in = BallInertiaCreate(&ball, 3.0);
    TASK_CHECK(BallInertiaBegin(in, 0.0, vmake(0.f, 0.f)));
    TASK_CHECK(BallInertiaSample(in, 0.02, vmake(0.12f, 0.04f)));
    modelPose(&ball, before);
    /* Backwards drag sample: refused, pose untouched. */
    TASK_CHECK(!BallInertiaSample(in, 0.01, vmake(0.30f, 0.30f)));
    modelPose(&ball, after);
    TASK_CHECK(poseGap(before, after) < 1e-12);
    /* Backwards release: refused, drag stays live. */
    TASK_CHECK(!BallInertiaEnd(in, 0.01));
    TASK_CHECK(ball.dragging);
    TASK_CHECK(BallInertiaEnd(in, 0.03));
    modelPose(&ball, before);
    TASK_CHECK(!BallInertiaTick(in, 0.02));
    modelPose(&ball, after);
    TASK_CHECK(poseGap(before, after) < 1e-12);
    TASK_CHECK(BallInertiaTick(in, 0.10));
    BallInertiaDestroy(in);
    return 0;
}

static int case_stale_samples_no_inertia(void)
{
    BallData ball = {0};
    BallInertia *in;
    HVect released[2], later[2];
    HVect center = {0,0,0,0};
    initBall(&ball);
    in = BallInertiaCreate(&ball, 3.0);
    TASK_CHECK(BallInertiaBegin(in, 0.0, center));
    TASK_CHECK(BallInertiaSample(in, 0.02, vmake(0.12f, 0.04f)));
    /* Last two valid samples are 180 ms apart: older one is stale. */
    TASK_CHECK(BallInertiaSample(in, 0.20, vmake(0.24f, 0.08f)));
    TASK_CHECK(BallInertiaEnd(in, 0.21));
    modelPose(&ball, released);
    TASK_CHECK(BallInertiaTick(in, 0.50));
    modelPose(&ball, later);
    TASK_CHECK(poseGap(released, later) < 1e-12);
    BallInertiaDestroy(in);
    return 0;
}

static int case_zero_gap_no_inertia(void)
{
    BallData ball = {0};
    BallInertia *in;
    HVect released[2], later[2];
    HVect center = {0,0,0,0};
    initBall(&ball);
    in = BallInertiaCreate(&ball, 3.0);
    TASK_CHECK(BallInertiaBegin(in, 0.0, center));
    TASK_CHECK(BallInertiaSample(in, 0.02, vmake(0.12f, 0.04f)));
    TASK_CHECK(BallInertiaSample(in, 0.02, vmake(0.24f, 0.08f)));
    TASK_CHECK(BallInertiaEnd(in, 0.03));
    modelPose(&ball, released);
    TASK_CHECK(BallInertiaTick(in, 0.40));
    modelPose(&ball, later);
    TASK_CHECK(poseGap(released, later) < 1e-12);
    BallInertiaDestroy(in);
    return 0;
}

static int case_resize_keeps_matrix(void)
{
    BallData ball = {0};
    BallInertia *in;
    HVect before[2], after[2];
    HVect newCenter = {0.25f, -0.25f, 0.f, 0.f};
    initBall(&ball);
    TASK_CHECK(flick(&ball, 3.0, 0.05, &in) == 0);
    TASK_CHECK(BallInertiaTick(in, 0.20));
    modelPose(&ball, before);
    /* Canvas resize only remaps the mouse; the published matrix is fixed. */
    Ball_Place(&ball, newCenter, 2.5f);
    Ball_Mouse(&ball, vmake(0.7f, -0.7f));
    modelPose(&ball, after);
    TASK_CHECK(poseGap(before, after) < 1e-12);
    BallInertiaDestroy(in);
    return 0;
}

/************************ inertiaAxis ************************/

/* Locked inertia keeps rotating about the world axis frozen at gesture
 * start, expressed in the arcball's own quaternion convention: every
 * incremental quaternion qNow*conj(qRelease) must have its vector part
 * parallel to that lock axis (this is exactly the axis of qDrag during a
 * native locked drag). Returns 0 on success. */
static int checkAxisInvariance(BallData *b, BallInertia *in, HVect axis,
			       Quat qRelease)
{
    double times[] = {0.10, 0.20, 0.35};
    int k;
    for (k = 0; k < 3; ++k) {
	Quat delta;
	double vn, qn, alignment;
	TASK_CHECK(BallInertiaTick(in, times[k]));
	delta = Qt_Mul(b->qNow, Qt_Conj(qRelease));
	vn = sqrt(delta.x*delta.x + delta.y*delta.y + delta.z*delta.z);
	TASK_CHECK(vn > 1e-6);			/* inertia really rotates */
	alignment = (delta.x*axis.x + delta.y*axis.y + delta.z*axis.z) / vn;
	TASK_CHECK(fabs(fabs(alignment) - 1.0) < 1e-4);
	qn = sqrt(vn*vn + delta.w*delta.w);	/* stays a unit quaternion */
	TASK_CHECK(fabs(qn - 1.0) < 1e-4);
    }
    return 0;
}

static int case_camera_axis_lock(void)
{
    BallData ball = {0};
    BallInertia *in;
    HVect axis, released[2], moved[2];
    Quat qRelease;
    initBall(&ball);
    Ball_UseSet(&ball, CameraAxes);
    TASK_CHECK(flick(&ball, 3.0, 0.05, &in) == 0);
    qRelease = ball.qNow;
    axis = selectedAxis(&ball);
    /* Camera axes are world X/Y/Z: a single unit component. */
    TASK_CHECK(fabs(fabs(axis.x) + fabs(axis.y) + fabs(axis.z) - 1.0) < 1e-5);
    modelPose(&ball, released);
    TASK_CHECK(checkAxisInvariance(&ball, in, axis, qRelease) == 0);
    modelPose(&ball, moved);
    TASK_CHECK(poseGap(released, moved) > 1e-3);
    BallInertiaDestroy(in);
    return 0;
}

/* Give a ball a non-trivial starting orientation using an unconstrained
 * gesture that is interrupted, so no inertia remains. Returns 0 on ok. */
static int preRotate(BallData *b)
{
    BallInertia *in = BallInertiaCreate(b, 3.0);
    HVect center = {0,0,0,0};
    TASK_CHECK(in != NULL);
    TASK_CHECK(BallInertiaBegin(in, 0.0, center));
    TASK_CHECK(BallInertiaSample(in, 0.02, vmake(0.15f, -0.10f)));
    TASK_CHECK(BallInertiaSample(in, 0.04, vmake(0.30f, -0.20f)));
    TASK_CHECK(BallInertiaInterrupt(in, 0.05));
    BallInertiaDestroy(in);
    return 0;
}

static int case_body_axis_lock(void)
{
    BallData ball = {0};
    BallInertia *in;
    HVect axis, row, released[2], moved[2];
    Quat qRelease;
    initBall(&ball);
    TASK_CHECK(preRotate(&ball) == 0);
    Ball_UseSet(&ball, BodyAxes);
    TASK_CHECK(flick(&ball, 3.0, 0.05, &in) == 0);
    qRelease = ball.qNow;
    axis = selectedAxis(&ball);
    /* The frozen body axis is the mDown row captured at gesture start. */
    row = *(HVect *)&ball.mDown[ball.axisIndex];
    TASK_CHECK(fabs(axis.x-row.x) + fabs(axis.y-row.y)
	       + fabs(axis.z-row.z) < 1e-6);
    modelPose(&ball, released);
    TASK_CHECK(checkAxisInvariance(&ball, in, axis, qRelease) == 0);
    modelPose(&ball, moved);
    TASK_CHECK(poseGap(released, moved) > 1e-3);
    BallInertiaDestroy(in);
    return 0;
}

static int case_body_and_camera_axes_differ(void)
{
    BallData bodyBall = {0}, camBall = {0};
    BallInertia *ib, *ic;
    HVect bodyAxis, camAxis;
    HVect center = {0,0,0,0};
    HVect baseB[2], baseC[2], endB[2], endC[2];
    Quat qRelB, qRelC;
    initBall(&bodyBall);
    initBall(&camBall);
    TASK_CHECK(preRotate(&bodyBall) == 0);
    TASK_CHECK(preRotate(&camBall) == 0);
    modelPose(&bodyBall, baseB);
    modelPose(&camBall, baseC);
    TASK_CHECK(poseGap(baseB, baseC) < 1e-12); /* identical start pose */
    Ball_UseSet(&bodyBall, BodyAxes);
    Ball_UseSet(&camBall, CameraAxes);
    ib = BallInertiaCreate(&bodyBall, 3.0);
    ic = BallInertiaCreate(&camBall, 3.0);
    TASK_CHECK(BallInertiaBegin(ib, 0.0, center));
    TASK_CHECK(BallInertiaBegin(ic, 0.0, center));
    TASK_CHECK(BallInertiaSample(ib, 0.02, vmake(0.12f, 0.04f)));
    TASK_CHECK(BallInertiaSample(ic, 0.02, vmake(0.12f, 0.04f)));
    TASK_CHECK(BallInertiaSample(ib, 0.04, vmake(0.24f, 0.08f)));
    TASK_CHECK(BallInertiaSample(ic, 0.04, vmake(0.24f, 0.08f)));
    bodyAxis = selectedAxis(&bodyBall);
    camAxis = selectedAxis(&camBall);
    /* The two frozen world axes cannot be the same ray. */
    TASK_CHECK(fabs(vdot(bodyAxis, camAxis)) < 1.0 - 1e-4);
    TASK_CHECK(BallInertiaEnd(ib, 0.05));
    TASK_CHECK(BallInertiaEnd(ic, 0.05));
    qRelB = bodyBall.qNow;
    qRelC = camBall.qNow;
    TASK_CHECK(checkAxisInvariance(&bodyBall, ib, bodyAxis, qRelB) == 0);
    TASK_CHECK(checkAxisInvariance(&camBall, ic, camAxis, qRelC) == 0);
    /* Same input, same horizon: the two constraint policies diverge. */
    modelPose(&bodyBall, endB);
    modelPose(&camBall, endC);
    TASK_CHECK(poseGap(endB, endC) > 1e-3);
    BallInertiaDestroy(ib);
    BallInertiaDestroy(ic);
    return 0;
}

/************************ inertiaInterrupt ************************/

static int case_regrab_freezes_pose(void)
{
    BallData ball = {0};
    BallInertia *in;
    HVect frozen[2], grabbed[2], dragged[2];
    initBall(&ball);
    TASK_CHECK(flick(&ball, 3.0, 0.05, &in) == 0);
    TASK_CHECK(BallInertiaTick(in, 0.10));
    TASK_CHECK(BallInertiaTick(in, 0.15));
    modelPose(&ball, frozen);
    /* Re-grab ends inertia at the current pose, then builds on it. */
    TASK_CHECK(BallInertiaBegin(in, 0.15, vmake(0.24f, 0.08f)));
    modelPose(&ball, grabbed);
    TASK_CHECK(poseGap(frozen, grabbed) < 1e-12);
    TASK_CHECK(BallInertiaSample(in, 0.17, vmake(0.30f, 0.12f)));
    TASK_CHECK(BallInertiaSample(in, 0.19, vmake(0.36f, 0.16f)));
    modelPose(&ball, dragged);
    TASK_CHECK(poseGap(frozen, dragged) > 1e-4);
    TASK_CHECK(BallInertiaEnd(in, 0.20));
    TASK_CHECK(BallInertiaTick(in, 0.25));
    BallInertiaDestroy(in);
    return 0;
}

static int case_interrupt_mid_drag(void)
{
    BallData ball = {0};
    BallInertia *in;
    HVect stopped[2], later[2];
    HVect center = {0,0,0,0};
    initBall(&ball);
    in = BallInertiaCreate(&ball, 3.0);
    TASK_CHECK(BallInertiaBegin(in, 0.0, center));
    TASK_CHECK(BallInertiaSample(in, 0.02, vmake(0.12f, 0.04f)));
    TASK_CHECK(BallInertiaSample(in, 0.04, vmake(0.24f, 0.08f)));
    /* Backwards interrupt time is refused before the focus loss counts. */
    TASK_CHECK(!BallInertiaInterrupt(in, 0.03));
    TASK_CHECK(BallInertiaInterrupt(in, 0.05));
    modelPose(&ball, stopped);
    /* Drag input after focus loss is rejected. */
    TASK_CHECK(!BallInertiaSample(in, 0.06, vmake(0.40f, 0.40f)));
    TASK_CHECK(BallInertiaEnd(in, 0.07));
    TASK_CHECK(BallInertiaTick(in, 0.50));
    modelPose(&ball, later);
    TASK_CHECK(poseGap(stopped, later) < 1e-12);
    BallInertiaDestroy(in);
    return 0;
}

static int case_interrupt_spin_stops(void)
{
    BallData ball = {0};
    BallInertia *in;
    HVect stopped[2], later[2];
    initBall(&ball);
    TASK_CHECK(flick(&ball, 3.0, 0.05, &in) == 0);
    TASK_CHECK(BallInertiaTick(in, 0.10));
    TASK_CHECK(BallInertiaInterrupt(in, 0.12));
    modelPose(&ball, stopped);
    /* Ticks after the stop are harmless no-ops; the pose is frozen. */
    TASK_CHECK(BallInertiaTick(in, 0.30));
    TASK_CHECK(BallInertiaTick(in, 0.50));
    modelPose(&ball, later);
    TASK_CHECK(poseGap(stopped, later) < 1e-12);
    BallInertiaDestroy(in);
    return 0;
}

static int case_constraint_switch_stops_inertia(void)
{
    BallData ball = {0};
    BallInertia *in;
    HVect stopped[2], later[2], moved[2];
    initBall(&ball);
    Ball_UseSet(&ball, CameraAxes);
    TASK_CHECK(flick(&ball, 3.0, 0.05, &in) == 0);
    TASK_CHECK(BallInertiaTick(in, 0.10));
    TASK_CHECK(BallInertiaInterrupt(in, 0.12));
    modelPose(&ball, stopped);
    /* App switches constraint policy while nothing is dragging. */
    Ball_UseSet(&ball, NoAxes);
    TASK_CHECK(BallInertiaTick(in, 0.50));
    modelPose(&ball, later);
    TASK_CHECK(poseGap(stopped, later) < 1e-12);
    /* A fresh unconstrained gesture works from the frozen pose. */
    TASK_CHECK(BallInertiaBegin(in, 0.50, vmake(0.f, 0.f)));
    TASK_CHECK(BallInertiaSample(in, 0.52, vmake(-0.12f, 0.10f)));
    TASK_CHECK(BallInertiaSample(in, 0.54, vmake(-0.24f, 0.20f)));
    modelPose(&ball, moved);
    TASK_CHECK(poseGap(stopped, moved) > 1e-4);
    TASK_CHECK(BallInertiaEnd(in, 0.55));
    BallInertiaDestroy(in);
    return 0;
}

const struct task_case task_cases[] = {
    {"inertiaFrames", "frameRateSplit", case_frame_rate_split},
    {"inertiaFrames", "decayShrinksSteps", case_decay_shrinks_steps},
    {"inertiaFrames", "backwardsRejected", case_backwards_rejected},
    {"inertiaFrames", "staleSamplesNoInertia", case_stale_samples_no_inertia},
    {"inertiaFrames", "zeroGapNoInertia", case_zero_gap_no_inertia},
    {"inertiaFrames", "resizeKeepsMatrix", case_resize_keeps_matrix},
    {"inertiaAxis", "cameraAxisLock", case_camera_axis_lock},
    {"inertiaAxis", "bodyAxisLock", case_body_axis_lock},
    {"inertiaAxis", "bodyAndCameraAxesDiffer", case_body_and_camera_axes_differ},
    {"inertiaInterrupt", "regrabFreezesPose", case_regrab_freezes_pose},
    {"inertiaInterrupt", "interruptMidDrag", case_interrupt_mid_drag},
    {"inertiaInterrupt", "interruptSpinStops", case_interrupt_spin_stops},
    {"inertiaInterrupt", "constraintSwitchStopsInertia",
	case_constraint_switch_stops_inertia},
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
