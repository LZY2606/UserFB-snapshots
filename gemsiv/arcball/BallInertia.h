/***** BallInertia.h - Timestamped turntable inertia for Arcball. *****/
#ifndef _H_BallInertia
#define _H_BallInertia
#include "Ball.h"

/* Opaque inertia controller.  The model pose itself stays in the
 * BallData it was created with and is always read back via Ball_Value;
 * this layer only adds timestamped entry points on top of the classic
 * Ball_Mouse/Ball_Update/Ball_BeginDrag/Ball_EndDrag calls, which keep
 * working unchanged. */
typedef struct BallInertia BallInertia;

/* All times are in seconds on a monotonic clock chosen by the caller.
 * The state functions return 1 on success and 0 when the request is
 * rejected; a rejected request (for example a timestamp that moves
 * backwards) never changes the current pose. */
BallInertia *BallInertiaCreate(BallData *ball, double decayPerSecond);
void BallInertiaDestroy(BallInertia *bi);

/* Press and drag.  Begin also ends any running inertia at the pose
 * reached by `time`, so a re-grab freezes the model where it is. */
int BallInertiaBegin(BallInertia *bi, double time, HVect mouse);
int BallInertiaSample(BallInertia *bi, double time, HVect mouse);

/* Release.  The release velocity is taken from the last two valid drag
 * poses; a zero interval, a gap over 120 ms, or a focus loss in between
 * means no inertia is produced. */
int BallInertiaEnd(BallInertia *bi, double time);

/* Advance the pose to the given absolute time.  The pose is a pure
 * function of the total elapsed time since release, so any frame
 * slicing of the same interval yields the same orientation. */
int BallInertiaTick(BallInertia *bi, double time);

/* Stop everything (focus loss, constraint policy switch) at the pose
 * reached by `time`. */
int BallInertiaInterrupt(BallInertia *bi, double time);
#endif
