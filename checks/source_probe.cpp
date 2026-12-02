#include <cassert>
#include <cmath>
#include <cstdio>

#include "Cpp/FastNoiseLite.h"

int main()
{
    FastNoiseLite noise(17);
    noise.SetFrequency(1.0f);
    noise.SetNoiseType(FastNoiseLite::NoiseType_Perlin);
    const double x = -0.25;
    const double y = 0.375;
    const float unwrapped = noise.GetNoise(x, y);
    const float at_candidate_period = noise.GetNoise(x + 8.0, y);
    assert(std::isfinite(unwrapped) && std::isfinite(at_candidate_period));
    assert(std::abs(unwrapped - at_candidate_period) > 1e-3f);
    noise.SetFractalType(FastNoiseLite::FractalType_FBm);
    noise.SetFractalOctaves(3);
    noise.SetFractalLacunarity(2.0f);
    const float multi = noise.GetNoise(x, y);
    assert(std::isfinite(multi) && std::abs(multi - unwrapped) > 1e-3f);
    std::printf("baseline ok single=%.7f offset8=%.7f fbm=%.7f\n",
        unwrapped, at_candidate_period, multi);
}
