#include <assert.h>
#include <math.h>
#include <stdio.h>
#define STB_PERLIN_IMPLEMENTATION
#include "stb_perlin.h"

int main(void) {
    const float value = stb_perlin_noise3_seed(-.375f, .25f, 1.625f, 8, 4, 16, 11);
    const float wrapped = stb_perlin_noise3_seed(7.625f, -3.75f, 17.625f, 8, 4, 16, 11);
    const float different = stb_perlin_noise3_seed(-.375f, .25f, 1.625f, 8, 4, 16, 19);
    assert(isfinite(value) && value == wrapped && fabsf(value-different) > .0001f);
    printf("BASELINE stb_perlin wrap=8,4,16 repeat=exact seed_distinct=1\n");
    return 0;
}
