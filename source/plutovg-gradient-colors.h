#ifndef PLUTOVG_GRADIENT_COLORS_H
#define PLUTOVG_GRADIENT_COLORS_H

#include "plutovg.h"

#include <stdint.h>

/*
 * Builds the gradient sampler's premultiplied color table.
 *
 * When oklch is false the stops are interpolated in premultiplied sRGB, which
 * is the original gradient behavior. When oklch is true the stops are converted
 * to OKLCH, lightness and chroma are interpolated with alpha premultiplication,
 * and hue follows a single directed arc per stop segment (long_arc selects the
 * long arc; otherwise the short arc).
 *
 * The library build compiles this module with PLUTOVG_GRADIENT_COLORS_EXTERNAL
 * so plutovg-blend.c does not also emit its legacy weak fallback definition.
 */
void plutovg_gradient_build_colortable(uint32_t* colortable, int size, const plutovg_gradient_stop_t* stops, int nstops, float opacity, bool oklch, int long_arc);

#endif // PLUTOVG_GRADIENT_COLORS_H
