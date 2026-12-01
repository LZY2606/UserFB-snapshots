#ifndef PINGO_WAVE_MATERIAL_H
#define PINGO_WAVE_MATERIAL_H

#include "pixel.h"
#include "wave_field.h"

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Wave binding carried by a Material.
 *
 * `field` is borrowed: the Material (and every Renderer drawing it) only
 * reads the field. The caller owns the WaveField and must destroy it only
 * after the binding has been cleared / the material is no longer rendered.
 * One read-only field may be shared by many materials and renderers.
 *
 * low/high are linear RGB endpoint colors in [0,1]; gain is non-negative;
 * bump is a signed normal strength (positive or negative). tol_value and
 * tol_gradient are the per-query absolute skipped-term tolerances passed to
 * wave_field_sample(). A binding with field == NULL is inactive and the
 * material shades exactly as without waves.
 */
typedef struct WaveMaterial {
  WaveField *field;
  double low[3];
  double high[3];
  double gain;
  double bump;
  double tol_value;
  double tol_gradient;
} WaveMaterial;

/** Sets `wm` to the inactive default (no field, neutral endpoints). */
void wave_material_defaults(WaveMaterial *wm);

/** Validates a candidate binding. Returns 1 only when every value is legal. */
int wave_material_config_valid(const WaveMaterial *cfg);

/**
 * Shades one fragment with the wave material using a single field query whose
 * F and G drive both color and bump.
 *
 * P is the object-local fragment position reconstructed with the same
 * perspective-correct quotient as the texture coordinates; Px/Py are the
 * screen-step derivatives of that quotient and Sigma is built as
 * (Px Px^T + Py Py^T) / 12 inside. Nlocal is the unit object-local face
 * normal in the triangle's index winding. Lin is the 3x3 linear part of the
 * view*model matrix actually applied to the positions (row-major, matching
 * Mat4.elements[0..2], [4..6], [8..10]); det_sign is sign(det(Lin)) so
 * mirrored instances keep the winding convention of their vertices.
 *
 * base is the sampled original texture color (white when the material has no
 * texture); its alpha is preserved in *out. On success *sample receives the
 * query counters (may be NULL). Returns WAVE_OK or a WaveFieldStatus error;
 * on error *out is not written.
 */
int wave_material_fragment(const WaveMaterial *wm,
                           const double P[3], const double Px[3],
                           const double Py[3], const double Nlocal[3],
                           const double Lin[3][3], double det_sign,
                           Pixel base, Pixel *out, WaveSample *sample);

#ifdef __cplusplus
}
#endif

#endif /* PINGO_WAVE_MATERIAL_H */
