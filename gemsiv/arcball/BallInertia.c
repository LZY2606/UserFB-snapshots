/***** BallInertia.c - Timestamped arcball entry points with inertia. *****/
/* Extends the Graphics Gems IV Arcball (Ken Shoemake, 1993) with
 * timestamped mouse input and exponential-decay release inertia. The
 * original untimestamped Ball_* entry points are unchanged. */
#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include "BallInertia.h"
#include "BallMath.h"

#define STALE_SAMPLE_LIMIT 0.120	/* seconds */

enum InertiaState { INERTIA_IDLE, INERTIA_DRAGGING, INERTIA_SPINNING };

struct BallInertia {
    BallData *ball;
    double decay;			/* angular speed decay constant, per second */
    int state;
    int haveTime;			/* a timestamp has ever been accepted */
    double lastTime;			/* last accepted input timestamp */
    int focusLost;			/* gesture invalidated by Interrupt */
    /* Last two valid poses of the current gesture, oldest first. */
    Quat qHist[2];
    double tHist[2];
    int histCount;
    /* Constraint axis frozen at gesture start, in world coordinates. */
    HVect lockAxis;
    int hasLock;
    /* Inertia state captured at release. */
    Quat qRelease;
    double omega;			/* signed angular speed at release, rad/s */
    double releaseTime;
    double tickTime;
};

static double clampd(double v, double lo, double hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

/* Signed rotation angle of a unit quaternion, chosen on the short arc
 * (-pi, pi]. Mirrors the shortest-rotation convention used by
 * Qt_FromBallPoints. */
static double Qt_ShortAngle(const Quat *q)
{
    double angle = 2.0 * acos(clampd((double)q->w, -1.0, 1.0));
    if (angle > M_PI) angle -= 2.0 * M_PI;
    return angle;
}

/* Unit quaternion for angle radians around the already-unit axis. */
static Quat Qt_FromAxisAngle(HVect axis, double angle)
{
    Quat q;
    double half = 0.5 * angle;
    double s = sin(half);
    q.x = (float)(axis.x * s);
    q.y = (float)(axis.y * s);
    q.z = (float)(axis.z * s);
    q.w = (float)cos(half);
    return q;
}

/* Publish qNow to the bound ball exactly as Ball_Update does. */
static void Publish(BallInertia *in, const Quat *qNow)
{
    in->ball->qNow = *qNow;
    Qt_ToMatrix(Qt_Conj(*qNow), &in->ball->mNow); /* transpose for GL */
}

/* Recompute the inertial pose at total elapsed time dt since release.
 * Closed form in dt makes every frame subdivision land on the same pose:
 * omega(t) = omega0 * exp(-decay*t), so
 * theta(dt) = omega0 * (1 - exp(-decay*dt)) / decay. */
static void ApplySpin(BallInertia *in, double dt)
{
    double factor;
    Quat delta, qNow;
    if (in->decay > 0.0)
	factor = (1.0 - exp(-in->decay * dt)) / in->decay;
    else
	factor = dt;
    delta = Qt_FromAxisAngle(in->lockAxis, in->omega * factor);
    qNow = Qt_Mul(delta, in->qRelease);	/* same left-multiply as Ball_Update */
    Publish(in, &qNow);
}

BallInertia *BallInertiaCreate(BallData *ball, double decayPerSecond)
{
    BallInertia *in;
    if (ball == NULL) return NULL;
    in = (BallInertia *)calloc(1, sizeof(BallInertia));
    if (in == NULL) return NULL;
    in->ball = ball;
    in->decay = (decayPerSecond > 0.0) ? decayPerSecond : 0.0;
    in->state = INERTIA_IDLE;
    return in;
}

void BallInertiaDestroy(BallInertia *inertia)
{
    free(inertia);
}

/* Freeze any running inertia at the pose already published. */
static void StopSpin(BallInertia *in)
{
    in->state = INERTIA_IDLE;
    in->histCount = 0;
    in->omega = 0.0;
}

int BallInertiaBegin(BallInertia *in, double time, HVect mouse)
{
    BallData *ball;
    HVect loose;
    if (in == NULL) return 0;
    if (in->haveTime && time < in->lastTime) return 0;
    if (in->state == INERTIA_DRAGGING) return 0;	/* already pressed */
    ball = in->ball;
    /* Re-grab ends inertia at the current pose; commit that pose so the
     * new gesture builds on it rather than on the release-time pose. */
    if (in->state == INERTIA_SPINNING) StopSpin(in);
    ball->qDown = ball->qNow;
    for (int i = 15; i >= 0; --i)
	((float *)ball->mDown)[i] = ((float *)ball->mNow)[i];
    /* Freeze the constraint axis for this gesture, in world coordinates.
     * Body axes are mDown rows, captured here before any drag rotation. */
    in->hasLock = 0;
    if (ball->axisSet != NoAxes) {
	int setSize = ball->setSizes[ball->axisSet];
	HVect *set = (HVect *)(ball->sets[ball->axisSet]);
	loose = MouseOnSphere(mouse, ball->center, ball->radius);
	ball->axisIndex = NearestConstraintAxis(loose, set, setSize);
	in->lockAxis = set[ball->axisIndex];
	in->hasLock = 1;
    }
    ball->vNow = mouse;
    Ball_BeginDrag(ball);
    Ball_Update(ball);
    in->qHist[0] = ball->qNow;
    in->tHist[0] = time;
    in->histCount = 1;
    in->focusLost = 0;
    in->state = INERTIA_DRAGGING;
    in->lastTime = time;
    in->haveTime = 1;
    return 1;
}

int BallInertiaSample(BallInertia *in, double time, HVect mouse)
{
    if (in == NULL || in->state != INERTIA_DRAGGING) return 0;
    if (time < in->lastTime) return 0;	/* backwards timestamp: reject */
    Ball_Mouse(in->ball, mouse);
    Ball_Update(in->ball);
    /* A focus loss kills inertia; keep updating the live pose but stop
     * collecting the velocity history. */
    if (!in->focusLost) {
	if (in->histCount >= 2) {
	    in->qHist[0] = in->qHist[1];
	    in->tHist[0] = in->tHist[1];
	}
	in->qHist[1] = in->ball->qNow;
	in->tHist[1] = time;
	if (in->histCount < 2) in->histCount++;
    }
    in->lastTime = time;
    return 1;
}

int BallInertiaEnd(BallInertia *in, double time)
{
    BallData *ball;
    Quat conj, delta;
    double dt, angle, axisNorm, signedOmega;
    HVect axis;
    if (in == NULL) return 0;
    if (in->haveTime && time < in->lastTime) return 0;
    if (in->state != INERTIA_DRAGGING) {
	/* A prior BallInertiaInterrupt already ended the gesture. */
	if (in->focusLost) {
	    in->lastTime = time;
	    return 1;
	}
	return 0;
    }
    ball = in->ball;
    Ball_EndDrag(ball);		/* commit the pose, matrices unchanged */
    in->lastTime = time;
    /* Inertia needs the last two valid samples, close together in time,
     * with an uninterrupted gesture. Zero or over-stale gaps give none. */
    if (in->focusLost || in->histCount < 2) {
	in->state = INERTIA_IDLE;
	return 1;
    }
    dt = in->tHist[1] - in->tHist[0];
    if (!(dt > 0.0) || dt > STALE_SAMPLE_LIMIT) {
	in->state = INERTIA_IDLE;
	return 1;
    }
    /* Relative rotation between the two sample poses, short arc. The
     * multiplication order matches Ball_Update: qLast = qDrag * qPrev. */
    conj = Qt_Conj(in->qHist[0]);
    delta = Qt_Mul(in->qHist[1], conj);
    if (delta.w < 0.0f) {
	delta.x = -delta.x; delta.y = -delta.y;
	delta.z = -delta.z; delta.w = -delta.w;
    }
    angle = Qt_ShortAngle(&delta);
    axisNorm = sqrt((double)delta.x*delta.x +
		    (double)delta.y*delta.y + (double)delta.z*delta.z);
    if (axisNorm <= 1e-12 || fabs(angle) <= 1e-12) {
	in->state = INERTIA_IDLE;
	return 1;
    }
    axis.x = (float)(delta.x / axisNorm);
    axis.y = (float)(delta.y / axisNorm);
    axis.z = (float)(delta.z / axisNorm);
    axis.w = 0.0f;
    if (in->hasLock) {
	/* Integrate along the world axis frozen at gesture start, keeping
	 * the measured spin's sign along that axis. */
	double sign = (double)axis.x*in->lockAxis.x +
		      (double)axis.y*in->lockAxis.y +
		      (double)axis.z*in->lockAxis.z;
	signedOmega = (sign < 0.0 ? -angle : angle) / dt;
	axis = in->lockAxis;
    } else {
	signedOmega = angle / dt;
    }
    in->lockAxis = axis;
    in->omega = signedOmega;
    in->qRelease = ball->qNow;
    in->releaseTime = time;	/* Tick at the release instant is a no-op */
    in->tickTime = time;
    in->histCount = 0;
    in->state = INERTIA_SPINNING;
    return 1;
}

int BallInertiaTick(BallInertia *in, double time)
{
    if (in == NULL) return 0;
    if (in->state != INERTIA_SPINNING) return 1; /* nothing to advance */
    if (time < in->tickTime) return 0;	/* backwards timestamp: reject */
    ApplySpin(in, time - in->releaseTime);
    in->tickTime = time;
    return 1;
}

int BallInertiaInterrupt(BallInertia *in, double time)
{
    if (in == NULL) return 0;
    if (in->haveTime && time < in->lastTime) return 0;
    if (in->state == INERTIA_DRAGGING) {
	/* Focus loss / constraint switch mid-gesture: commit the live
	 * pose and guarantee no inertia comes out of BallInertiaEnd. */
	Ball_EndDrag(in->ball);
	in->focusLost = 1;
	in->histCount = 0;
	in->state = INERTIA_IDLE;
    } else if (in->state == INERTIA_SPINNING) {
	StopSpin(in);	/* pose already published at the last tick */
    }
    in->lastTime = time;
    return 1;
}
