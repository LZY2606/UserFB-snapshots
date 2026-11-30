/*
 * cyclic_spin_camera.h
 *
 * Closed-loop attitude sampling for a camera that orbits an exhibit on a
 * periodic path.  The path is described by unit quaternion key frames with
 * times, a cycle period, a signed number of extra full turns per segment,
 * and a nonzero world-space fallback axis for near-coincident segments.
 *
 * Convention (see cyclic_spin_camera.c for the full derivation):
 *
 *   Q(t) = exp(phi(t) * a_i / 2) * B(t)        on segment i
 *
 * where B(t) is the spin-free closed baseline that passes through every
 * real key frame, a_i is a fixed world-space axis for the segment, and
 * phi(t) is the continuously unwrapped extra angle with phi = 0 at the
 * segment start and phi = 2*pi*spin_i at its end.
 *
 * All queries are pure functions of the built curve: sampling forwards,
 * backwards or at arbitrary times never depends on previous samples.
 */
#ifndef GEMSIII_CYCLIC_SPIN_CAMERA_H
#define GEMSIII_CYCLIC_SPIN_CAMERA_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    double w, x, y, z;          /* unit quaternion, acts as q v q^-1 */
} CscQuat;

typedef struct {
    double t;                   /* key frame time */
    CscQuat q;                  /* unit quaternion (sign is irrelevant) */
} CscKey;

typedef struct CscCurve CscCurve;

enum CscStatus {
    CSC_OK = 0,
    CSC_ERR_INVALID = 1,        /* null pointers, n < 2, bad times/period */
    CSC_ERR_NONUNIT = 2,        /* a key quaternion is not unit length */
    CSC_ERR_ZERO_AXIS = 3,      /* a fallback world axis is zero */
    CSC_ERR_AMBIGUOUS_AXIS = 4  /* principal angle within 1e-6 of pi */
};

/*
 * Build a periodic curve.
 *
 *   keys           n key frames, times strictly increasing
 *   period         cycle period; must exceed keys[n-1].t - keys[0].t.
 *                  The closing segment runs from key n-1 to key 0 shifted
 *                  by one period.
 *   spins          n signed extra full turns, one per segment
 *   fallback_axes  n nonzero world axes used on segments whose principal
 *                  angle is <= 1e-6 rad (rows of 3 doubles)
 *   error          optional destination for an enum CscStatus value
 *
 * Returns a heap-allocated curve (free with csc_curve_free), or NULL on
 * error.
 */
CscCurve *csc_curve_build(const CscKey *keys, size_t n, double period,
                          const int *spins, const double fallback_axes[][3],
                          int *error);

void csc_curve_free(CscCurve *curve);

size_t csc_segment_count(const CscCurve *curve);
double csc_period(const CscCurve *curve);

/* Fixed world-space spin axis chosen for segment i (i wraps). */
void csc_segment_axis(const CscCurve *curve, size_t i, double axis[3]);

/*
 * Sample the curve at any time t (negative or arbitrarily far in the
 * future; t is wrapped by the period).  The pose quaternion is written to
 * pose and the world-space angular velocity vector (rad/s) to omega;
 * either output pointer may be NULL.
 */
void csc_sample(const CscCurve *curve, double t,
                CscQuat *pose, double omega[3]);

/*
 * World-space angular velocity shared by both sides of key frame j
 * (j wraps modulo the number of key frames).
 */
void csc_key_omega(const CscCurve *curve, size_t j, double omega[3]);

#ifdef __cplusplus
}
#endif

#endif /* GEMSIII_CYCLIC_SPIN_CAMERA_H */
