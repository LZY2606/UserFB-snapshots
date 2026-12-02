/***** BallInertia.h - Timestamped arcball with release inertia. *****/
#ifndef _H_BallInertia
#define _H_BallInertia
#include "Ball.h"

/* Opaque inertia controller bound to an existing BallData. All times are
 * in seconds on a single monotonically increasing clock. The published
 * pose is always read through Ball_Value on the bound BallData. */
typedef struct BallInertia BallInertia;

/* Create/destroy the controller. decayPerSecond is the exponential decay
 * constant of the inertial angular speed; negative values are clamped to
 * zero. Returns NULL if ball is NULL. */
BallInertia *BallInertiaCreate(BallData *ball, double decayPerSecond);
void BallInertiaDestroy(BallInertia *inertia);

/* Press: start a gesture at mouse, ending any inertia at the current pose.
 * Drag: feed a timestamped mouse position (call repeatedly).
 * Release: finish the gesture; inertia starts only if the last two valid
 * samples are more than zero and at most 120 ms apart and no focus loss
 * was signalled during the gesture. */
int BallInertiaBegin(BallInertia *inertia, double time, HVect mouse);
int BallInertiaSample(BallInertia *inertia, double time, HVect mouse);
int BallInertiaEnd(BallInertia *inertia, double time);

/* Advance inertia to the given total time. The pose is recomputed from the
 * release pose in closed form, so any subdivision of the same elapsed time
 * reaches the same pose. Returns 1 on success, 0 on a backwards timestamp. */
int BallInertiaTick(BallInertia *inertia, double time);

/* Stop immediately at the current pose (focus loss, constraint switch,
 * external cancel). During a drag it invalidates the gesture so the later
 * BallInertiaEnd produces no inertia. */
int BallInertiaInterrupt(BallInertia *inertia, double time);
#endif
