#include "material.h"
#include "render/state.h"

int material_init(Material *this, Texture *texture) {
  IF_NULL_RETURN(this, INIT_ERROR);

  this->texture = texture; /* NULL is allowed: the base color is white. */
  wave_material_defaults(&this->wave);
  return OK;
}

int material_wave_bind(Material *this, const WaveMaterial *config) {
  WaveMaterial candidate;

  IF_NULL_RETURN(this, SET_ERROR);

  if (config == NULL || config->field == NULL) {
    wave_material_defaults(&this->wave);
    return OK;
  }

  /* Validate on a local copy first so an illegal configuration cannot leave
   * a half-updated binding behind. */
  candidate = *config;
  if (!wave_material_config_valid(&candidate))
    return SET_ERROR;

  this->wave = candidate;
  return OK;
}

void material_wave_clear(Material *this) {
  if (this == NULL)
    return;
  wave_material_defaults(&this->wave);
}
