/*
 * cyclic_spin_camera.h - closed-loop cyclic camera pose sampling.
 *
 * Companion to the Graphics Gems III quaternion routines in quatspin.c.
 *
 * Convention summary (see cyclic_spin_camera.c for the implementation):
 *
 *   Quaternions are Hamilton doubles {w,x,y,z}, q = cos(a/2) + sin(a/2)*u
 *   for an active world rotation by angle a about the unit world axis u.
 *   Quaternion multiplication is composition: q1*q2 means "apply q2,
 *   then q1", i.e. the rotation matrix is R1 * R2.
 *
 *   The track is a loop of n keyframes.  Key i carries a time t_i inside
 *   one period P (0 <= t_0 < ... < t_{n-1} < P) and a unit orientation.
 *   Segment i runs from key i to key (i+1 mod n); the wrap segment runs
 *   from t_{n-1} to t_0 + P and has duration d_i = P + t_0 - t_{n-1}.
 *   Any query time (positive, negative, arbitrarily large) is wrapped
 *   modulo P and evaluated by a pure table lookup; no sampling state is
 *   kept between queries.
 *
 *   The extra full turns of segment i are an observable RELATIVE to the
 *   closed baseline B(t) that visits every keyframe with continuous world
 *   angular velocity:
 *
 *       Q(t) = Rot(a_i, theta_i(u)) * B(t)
 *
 *   where u in [0,1] is the segment-local parameter and the unwrapped
 *   extra angle satisfies theta_i(0) = 0 and theta_i(1) = 2*pi*turns_i
 *   (signed).  The directed world axis a_i is the principal rotation
 *   axis from the segment start pose to its end pose; when the principal
 *   angle is <= 1e-6 rad the caller-supplied fallback axis is used; when
 *   the principal angle is within 1e-6 of pi the track is rejected as
 *   ambiguous.  The construction is invariant to negating any input
 *   quaternion: orientations, axes and world angular velocities come out
 *   identical.
 *
 *   At a keyframe joint the extra angular velocity is made continuous by
 *   rule: when the two adjacent segment axes have the same directed
 *   direction, both sides use the arithmetic mean of the two segment
 *   average extra angular velocities a_i*(2*pi*turns_i/d_i); otherwise
 *   the extra boundary velocity is zero and B(t) carries the continuity.
 *   Each theta_i is a cubic Hermite curve matching its endpoint angles
 *   and these endpoint velocities.  Coaxial, equal-duration, equal-turn
 *   segments therefore reduce to an exactly linear theta_i (uniform spin,
 *   including the closure joint).
 */
#ifndef GEMSIII_CYCLIC_SPIN_CAMERA_H
#define GEMSIII_CYCLIC_SPIN_CAMERA_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CSC_PI 3.141592653589793238462643383279502884

/* Principal-angle thresholds mandated by the task convention. */
#define CSC_NEAR_COINCIDENT_EPS 1.0e-6
#define CSC_PI_AMBIGUITY_EPS    1.0e-6
#define CSC_QUAT_UNIT_TOL       1.0e-8
#define CSC_AXIS_NORM_MIN       1.0e-12

typedef struct {
    double w, x, y, z;
} csc_quat;

typedef struct {
    double time;        /* keyframe time in seconds, in [0, period) */
    csc_quat quat;      /* unit orientation at `time` */
} csc_keyframe;

typedef struct {
    int turns;          /* signed extra full turns for this segment */
    double axis[3];     /* nonzero directed world fallback axis used when
                           the endpoint principal angle is <= 1e-6; the
                           vector is normalized internally */
} csc_segment;

typedef struct {
    double period;                  /* loop period in seconds, > 0 */
    size_t key_count;               /* number of keyframes, >= 1 */
    const csc_keyframe *keys;       /* key_count entries, times strictly
                                       increasing inside [0, period) */
    const csc_segment *segments;    /* key_count entries, one per cyclic
                                       segment i -> (i+1) mod key_count */
} csc_track;

/* A single point sample.  All vectors are in WORLD coordinates. */
typedef struct {
    csc_quat pose;          /* Q(t) = Rot(axis, angle) * B(t), canonical sign */
    double omega[3];        /* total world angular velocity of Q(t), rad/s */
    double base_omega[3];   /* world angular velocity of B(t) alone */
    double extra_omega[3];  /* world angular velocity of Rot(axis,theta) */
    double axis[3];         /* directed extra axis actually used (unit) */
    double angle;           /* unwrapped extra angle theta_i(u), signed rad */
    size_t segment;         /* segment used; exact key times report the
                               segment starting at that keyframe */
    double u;               /* segment-local parameter in [0,1] */
} csc_sample;

enum csc_status {
    CSC_OK = 0,
    CSC_E_ARG = 1,              /* null pointer, bad period/count/time/quaternion */
    CSC_E_AXIS = 2,             /* a fallback axis is zero/non-finite */
    CSC_E_PI_AMBIGUOUS = 3,     /* segment principal angle within 1e-6 of pi */
    CSC_E_NOMEM = 4
};

typedef struct csc_plan csc_plan;

/* Validate the track, derive axes/durations/joint velocities and build an
 * immutable plan.  The track arrays must remain alive while the plan is
 * used.  Returns a csc_status code; on success *plan is allocated and must
 * be released with csc_plan_destroy. */
int csc_plan_create(const csc_track *track, csc_plan **plan);
void csc_plan_destroy(csc_plan *plan);

/* Pure query: same plan + same time always yields the same sample, and any
 * time (negative or beyond one period) is accepted. */
int csc_query(const csc_plan *plan, double time, csc_sample *out);

/* Convenience one-shot: create, query and destroy in one call. */
int csc_sample_track(const csc_track *track, double time, csc_sample *out);

/* Human-readable text for a csc_status code (returns "unknown" otherwise). */
const char *csc_strerror(int status);

/* Small quaternion/matrix helpers shared by callers and tests. */
void csc_quat_normalize(csc_quat *q);
csc_quat csc_quat_axis_angle(double ax, double ay, double az, double angle);
void csc_quat_to_matrix(const csc_quat *q, double m[3][3]);
void csc_matrix_to_quat(const double m[3][3], csc_quat *q);
void csc_rodrigues(const double axis[3], double angle, double m[3][3]);

#ifdef __cplusplus
}
#endif

#endif /* GEMSIII_CYCLIC_SPIN_CAMERA_H */
