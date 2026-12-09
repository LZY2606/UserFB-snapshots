#pragma once

// Synthetic layers that mimic what the tile pipeline feeds the tessellator: cadastral parcels
// (lots of small rings, some with a courtyard) and paved lots from the site survey (one big
// boundary each, with the planters and bollard bases cut out).

#include "tess.hpp"

#include <cmath>
#include <cstdint>

namespace workloads {

struct Rng {
    uint64_t s;
    explicit Rng(uint64_t seed) : s(seed * 0x9E3779B97F4A7C15ull + 0x632BE59BD9B4E019ull) {}
    uint64_t next() {
        uint64_t z = (s += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    }
    double uniform() { return static_cast<double>(next() >> 11) * (1.0 / 9007199254740992.0); }
    double range(double a, double b) { return a + (b - a) * uniform(); }
    int irange(int a, int b) { return a + static_cast<int>(next() % static_cast<uint64_t>(b - a + 1)); }
};

constexpr double kPi = 3.14159265358979323846;

// closed polar ring around (cx, cy); clockwise flag only flips the order
inline void polarRing(tess::FeatureSet& fs, Rng& rng, double cx, double cy, double radius, int n, double jitter,
                      bool reverse) {
    fs.beginRing();
    const double phase = rng.range(0, 2 * kPi);
    double xs[64], ys[64];
    for (int i = 0; i < n; i++) {
        const double a = phase + 2 * kPi * i / n;
        const double r = radius * (1.0 + rng.range(-jitter, jitter));
        xs[i] = std::round((cx + r * std::cos(a)) * 100.0) / 100.0; // centimetre survey grid
        ys[i] = std::round((cy + r * std::sin(a)) * 100.0) / 100.0;
    }
    for (int k = 0; k < n; k++) {
        const int i = reverse ? n - 1 - k : k;
        fs.addPoint(xs[i], ys[i]);
    }
    const int i0 = reverse ? n - 1 : 0;
    fs.addPoint(xs[i0], ys[i0]);
}

inline void parcels(tess::FeatureSet& fs, uint64_t seed, int count) {
    Rng rng(seed);
    const double ox = 512000.0, oy = 4183000.0; // UTM-ish easting / northing
    for (int f = 0; f < count; f++) {
        fs.beginFeature();
        const double cx = ox + rng.range(0, 6000), cy = oy + rng.range(0, 6000);
        const double r = rng.range(8, 40);
        const int n = rng.irange(4, 24);
        polarRing(fs, rng, cx, cy, r, n, 0.25, false);
        if (rng.uniform() < 0.25) polarRing(fs, rng, cx, cy, r * 0.3, rng.irange(4, 8), 0.1, true);
    }
    fs.finish();
}

// Paved lots on the survey grid (whole units): one outer boundary with a grid of planters /
// bollard bases cut out as holes. Planter sides are digitised with a vertex every unit.
inline void lot(tess::FeatureSet& fs, Rng& rng, double x0, double y0, int cols, int rows) {
    const int cell = 12;
    const double w = cols * cell + 4.0, h = rows * cell + 4.0;
    fs.beginFeature();
    fs.beginRing();
    for (int i = 0; i < 8; i++) fs.addPoint(x0 + w * i / 8, y0);
    for (int i = 0; i < 8; i++) fs.addPoint(x0 + w, y0 + h * i / 8);
    for (int i = 0; i < 8; i++) fs.addPoint(x0 + w - w * i / 8, y0 + h);
    for (int i = 0; i < 8; i++) fs.addPoint(x0, y0 + h - h * i / 8);
    fs.addPoint(x0, y0);
    for (int c = 0; c < cols; c++) {
        for (int r = 0; r < rows; r++) {
            const int hw = rng.irange(3, 7), hh = rng.irange(3, 8);
            const double hx = x0 + 2 + c * cell + rng.irange(1, cell - hw - 1);
            const double hy = y0 + 2 + r * cell + rng.irange(1, cell - hh - 1);
            fs.beginRing();
            fs.addPoint(hx, hy);
            for (int k = 1; k <= hh; k++) fs.addPoint(hx, hy + k);          // west side, going up
            fs.addPoint(hx + hw, hy + hh);
            for (int k = hh - 1; k >= 0; k--) fs.addPoint(hx + hw, hy + k); // east side, going down
            fs.addPoint(hx, hy);
        }
    }
}

inline void lots(tess::FeatureSet& fs, uint64_t seed, int count, int cols, int rows) {
    Rng rng(seed);
    for (int f = 0; f < count; f++) lot(fs, rng, 505000.0 + 4000.0 * f, 4179000.0, cols, rows);
    fs.finish();
}

} // namespace workloads
