#pragma once

#include "fwd.h"
#include "texture.h"
#include "wave_material.h"

struct Material {
  Texture *texture;

  /* Wave binding. `wave.field == NULL` means the material renders exactly
   * as before (texture times the fixed face lighting); see wave_material.h
   * for the ownership rules of the borrowed WaveField. */
  WaveMaterial wave;
};

/* Initializes a material. texture may be NULL, in which case wave shading
 * and the plain untextured path use white as the base color. The wave
 * binding starts inactive. */
int material_init(Material *this, Texture *texture);

/* Validates and installs a wave binding. An invalid configuration leaves the
 * material's previous wave settings untouched. Passing NULL or a config with
 * field == NULL clears the binding (returns to the legacy shading path). */
int material_wave_bind(Material *this, const WaveMaterial *config);

/* Clears the wave binding without touching the texture. */
void material_wave_clear(Material *this);
