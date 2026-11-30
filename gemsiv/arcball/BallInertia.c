/***** BallInertia.c - Timestamped turntable inertia for Arcball. *****/
#include <math.h>
#include <stdlib.h>
#include "BallInertia.h"

/* Drag samples separated by more than this many seconds are too stale
 * to define a release velocity and are discarded. */
#define BALL_INERTIA_MAX_GAP 0.120

struct BallInertia {
    BallData *ball;
    double decay;       /* exponential decay constant, per second */
    double lastTime;    /* newest timestamp accepted so far */
    int dragging;       /* between BallInertiaBegin and BallInertiaEnd */
    /* Last two valid drag poses, used to take the release velocity. */
    Quat qPrev, qLast;
    double tPrev, tLast;
    int nSamples;
    /* Inertial spin state: qNow(t) = spin(t) * qRelease. */
    int spinning;
    double releaseTime;
    Quat qRelease;
    HVect axis;         /* world axis frozen for this gesture */
    double omega0;      /* signed angular speed at release, rad/s */
};

BallInertia *BallInertiaCreate(BallData *ball, double decayPerSecond)
{
    BallInertia *bi;
    if (!ball || decayPerSecond < 0.0) return 0;
    bi = (BallInertia *)calloc(1, sizeof(BallInertia));
    if (!bi) return 0;
    bi->ball = ball;
    bi->decay = decayPerSecond;
    bi->lastTime = 0.0;
    return bi;
}

void BallInertiaDestroy(BallInertia *bi)
{
    free(bi);
}

/* Commit a pose to the ball, keeping qDown/mDown in sync so a later
 * classic or inertial drag continues from where the pose actually is. */
static void BallInertiaCommit(BallInertia *bi, Quat qNow)
{
    int i;
    BallData *ball = bi->ball;
    ball->qNow = ball->qDown = qNow;
    Qt_ToMatrix(Qt_Conj(qNow), &ball->mNow); /* transpose for GL, as Ball_Update */
    for (i=15; i>=0; i--)
	((float *)ball->mDown)[i] = ((float *)ball->mNow)[i];
}

/* Evaluate the inertial pose at an absolute time.  The angular speed
 * decays as omega0*exp(-decay*dt); the applied angular displacement is
 * its integral, a pure function of the total elapsed time. */
static void BallInertiaApply(BallInertia *bi, double time)
{
    double dt = time - bi->releaseTime;
    double theta, half, s;
    Quat qSpin;
    if (dt <= 0.0) return;
    if (bi->decay > 0.0)
	theta = bi->omega0 * (1.0 - exp(-bi->decay * dt)) / bi->decay;
    else
	theta = bi->omega0 * dt;
    half = 0.5 * theta;
    s = sin(half);
    qSpin.x = (float)(bi->axis.x * s);
    qSpin.y = (float)(bi->axis.y * s);
    qSpin.z = (float)(bi->axis.z * s);
    qSpin.w = (float)cos(half);
    BallInertiaCommit(bi, Qt_Mul(qSpin, bi->qRelease));
}

/* Push the current pose onto the two-deep sample history. */
static void BallInertiaRecord(BallInertia *bi, double time)
{
    if (bi->nSamples > 0 && time - bi->tLast > BALL_INERTIA_MAX_GAP)
	bi->nSamples = 0; /* stale history: start over */
    if (bi->nSamples > 0) {
	bi->qPrev = bi->qLast;
	bi->tPrev = bi->tLast;
	bi->nSamples = 2;
    } else {
	bi->nSamples = 1;
    }
    bi->qLast = bi->ball->qNow;
    bi->tLast = time;
}

int BallInertiaBegin(BallInertia *bi, double time, HVect mouse)
{
    BallData *ball;
    if (!bi || time < bi->lastTime) return 0;
    ball = bi->ball;
    if (bi->spinning) {
	/* Re-grab: end the spin at the pose reached right now. */
	BallInertiaApply(bi, time);
	bi->spinning = 0;
    }
    if (bi->dragging) Ball_EndDrag(ball);
    bi->lastTime = time;
    Ball_Mouse(ball, mouse);
    Ball_Update(ball); /* not dragging yet: picks the constraint axis */
    Ball_BeginDrag(ball);
    bi->dragging = 1;
    bi->nSamples = 0;
    BallInertiaRecord(bi, time);
    return 1;
}

int BallInertiaSample(BallInertia *bi, double time, HVect mouse)
{
    if (!bi || !bi->dragging || time < bi->lastTime) return 0;
    bi->lastTime = time;
    Ball_Mouse(bi->ball, mouse);
    Ball_Update(bi->ball);
    BallInertiaRecord(bi, time);
    return 1;
}

int BallInertiaEnd(BallInertia *bi, double time)
{
    BallData *ball;
    HVect axis = {0.f, 0.f, 0.f, 0.f};
    int constrained;
    if (!bi || !bi->dragging || time < bi->lastTime) return 0;
    ball = bi->ball;
    constrained = (ball->axisSet != NoAxes);
    if (constrained) {
	/* Freeze this gesture's world axis before EndDrag moves mDown
	 * (the body axis set lives inside mDown). */
	HVect *set = (HVect *)ball->sets[ball->axisSet];
	axis = V3_Unit(set[ball->axisIndex]);
    }
    bi->lastTime = time;
    Ball_EndDrag(ball);
    bi->dragging = 0;
    bi->spinning = 0;
    if (bi->nSamples == 2) {
	double dt = bi->tLast - bi->tPrev;
	if (dt > 0.0 && dt <= BALL_INERTIA_MAX_GAP) {
	    /* Shortest world-frame rotation between the last two poses,
	     * matching the Qt_Mul(qDrag, qDown) convention. */
	    Quat dq = Qt_Mul(bi->qLast, Qt_Conj(bi->qPrev));
	    double w, omega = 0.0;
	    int ok = 0;
	    if (dq.w < 0.f) { dq.x = -dq.x; dq.y = -dq.y; dq.z = -dq.z; dq.w = -dq.w; }
	    w = dq.w;
	    if (w > 1.0) w = 1.0;
	    if (constrained) {
		double s = dq.x*axis.x + dq.y*axis.y + dq.z*axis.z;
		omega = 2.0 * atan2(s, w) / dt;
		ok = 1;
	    } else {
		double s = sqrt(1.0 - w*w);
		if (s > 1e-9) {
		    axis.x = (float)(dq.x / s);
		    axis.y = (float)(dq.y / s);
		    axis.z = (float)(dq.z / s);
		    axis.w = 0.f;
		    omega = 2.0 * acos(w) / dt;
		    ok = 1;
		}
	    }
	    if (ok && fabs(omega) > 1e-9) {
		bi->spinning = 1;
		bi->releaseTime = time;
		bi->qRelease = ball->qNow;
		bi->axis = axis;
		bi->omega0 = omega;
	    }
	}
    }
    bi->nSamples = 0;
    return 1;
}

int BallInertiaTick(BallInertia *bi, double time)
{
    if (!bi || time < bi->lastTime) return 0;
    bi->lastTime = time;
    if (bi->spinning) BallInertiaApply(bi, time);
    return 1;
}

int BallInertiaInterrupt(BallInertia *bi, double time)
{
    if (!bi || time < bi->lastTime) return 0;
    if (bi->spinning) {
	BallInertiaApply(bi, time);
	bi->spinning = 0;
    }
    if (bi->dragging) {
	Ball_EndDrag(bi->ball);
	bi->dragging = 0;
    }
    bi->lastTime = time;
    bi->nSamples = 0; /* no velocity may span a focus loss */
    return 1;
}
