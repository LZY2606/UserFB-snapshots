#ifndef PLUTOVG_GRADIENT_COLORS_H
#define PLUTOVG_GRADIENT_COLORS_H

#include "plutovg.h"
#include <stdint.h>

typedef struct {
    float l;
    float c;
    float h;
    float a;
} plutovg_oklch_t;

void plutovg_color_to_oklch(const plutovg_color_t* color, plutovg_oklch_t* oklch);
void plutovg_oklch_to_color(const plutovg_oklch_t* oklch, plutovg_color_t* color);
float plutovg_oklch_hue_arc(float from, float to, int long_arc);
void plutovg_gradient_interpolate_oklch(const plutovg_color_t* from, const plutovg_color_t* to, float t, int long_arc, plutovg_color_t* result);
void plutovg_gradient_build_oklch_colortable(const plutovg_gradient_stop_t* stops, int nstops, float opacity, int long_arc, uint32_t* colortable, int size);

#endif // PLUTOVG_GRADIENT_COLORS_H
