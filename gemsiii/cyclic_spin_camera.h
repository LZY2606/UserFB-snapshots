/*
 * cyclic_spin_camera.h - Closed-loop ("cyclic") quaternion keyframe sampler
 * with explicit signed full-turn control per segment.  Written as a companion
 * to the classic Graphics Gems quaternion routines (gemsiii/quatspin.c);
 * the open-ended slerp there keeps its own conventions and is untouched.
 *
 * Conventions
 * -----------
 * Quaternions are (w, x, y, z), unit length; q rotates a vector v as
 * q (0,v) q^-1.  q and -q denote the same pose.
 *
 * A track is n >= 2 keys (time, unit quaternion), one signed spin count per
 * segment, a loop period, and a non-zero world-space fallback axis.  Segment i
 * runs from key i to key (i+1) mod n; the last segment wraps across the
 * period boundary.  Key times must be strictly increasing and span less than
 * one period.
 *
 * The sampled pose factors as
 *
 *     q(t) = S_i(theta(t)) * B(t)
 *
 * where S_i is a rotation about the segment's fixed WORLD axis a_i (left
 * factor) and B(t) is the zero-spin closed baseline:
 *
 * - theta is the continuous unwrapped angle of the segment: theta = 0 at the
 *   segment start and theta = 2*pi*spins_i at the segment end.  The net full
 *   turns of a segment are therefore exactly spins_i, an observable of the
 *   pose relative to B(t).
 *
 * - a_i is the world axis of the principal (angle in [0, pi]) rotation
 *   key_{i+1} * key_i^-1.  If that principal angle is <= 1e-6 rad the
 *   caller-supplied fallback axis is used instead; B(t) still passes through
 *   both real endpoints even when they are not exactly equal.  If the
 *   principal angle is within 1e-6 rad of pi the directed axis cannot be
 *   chosen stably and csc_init reports CSC_ERR_AMBIGUOUS_AXIS.
 *
 * - B(t) itself loops through every key and has continuous world angular
 *   velocity at the joints; the baseline key velocity is the mean of the two
 *   adjacent segments' average rotation vectors.
 *
 * - Extra spin rate at a joint: if the two adjacent segment axes are the same
 *   direction, both sides use the arithmetic mean of the two segments'
 *   average spin rates (2*pi*spins/duration); if the axes differ the extra
 *   rate is zero on both sides and continuity is left to B(t).
 *
 * - Within a segment theta(t) and the baseline rotation vector are cubic
 *   Hermite curves matching these endpoint values and rates.  In particular
 *   same-axis, equal-duration, equal-spin pure rotations are exactly uniform,
 *   closure point included.
 *
 * Negating any input quaternion leaves every sampled pose and world angular
 * velocity unchanged (inputs are canonicalized to one hemisphere first).
 *
 * csc_sample is a pure function of t (times are wrapped into the period):
 * queries may be made at any time, forward or backward, in any order, with
 * no dependence on previous samples.  The world angular velocity is returned
 * for every t, key times included.
 */
#ifndef GEMSIII_CYCLIC_SPIN_CAMERA_H
#define GEMSIII_CYCLIC_SPIN_CAMERA_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct { double w, x, y, z; } CSCQuat;
typedef struct { double x, y, z; } CSCVec3;

enum CSCStatus {
    CSC_OK = 0,
    CSC_ERR_ARGUMENT = 1,       /* bad times/period/axis/quaternion inputs */
    CSC_ERR_AMBIGUOUS_AXIS = 2, /* segment principal angle within 1e-6 of pi */
    CSC_ERR_MEMORY = 3
};

typedef struct CSCTrack {
    size_t n;          /* number of keys (and segments) */
    double period;     /* loop period */
    void *storage;     /* single backing allocation for the arrays below */
    double *times;     /* n key times */
    CSCQuat *keys;     /* n canonicalized unit key quaternions */
    CSCVec3 *axis;     /* n segment world axes (unit) */
    double *turns;     /* n unwrapped segment end angles, 2*pi*spins_i */
    double *dur;       /* n segment durations (last one wraps the period) */
    CSCVec3 *log_rel;  /* n principal rotation vectors key_{i+1} * key_i^-1 */
    CSCVec3 *hermite_end; /* n baseline rotation-vector end derivatives */
    CSCVec3 *omega_key;   /* n baseline world angular velocities at keys */
    double *rate;      /* n extra spin rates at key i (= start of segment i) */
} CSCTrack;

/* Build a track.  quats need only be non-zero (they are normalized and
 * canonicalized).  spins[i] is the signed full-turn count of segment i.
 * fallback_axis must be non-zero and is used (normalized) for segments whose
 * principal angle is <= 1e-6 rad.  On failure the track is left zeroed and
 * csc_free is safe (but not required). */
int csc_init(CSCTrack *tr, size_t n,
             const double *times, const CSCQuat *quats, const int *spins,
             double period, CSCVec3 fallback_axis);

void csc_free(CSCTrack *tr);

/* Sample pose and world angular velocity at time t (wrapped into the period).
 * Either output pointer may be NULL. */
void csc_sample(const CSCTrack *tr, double t, CSCQuat *out_quat, CSCVec3 *out_omega);

#ifdef __cplusplus
}
#endif
#endif
