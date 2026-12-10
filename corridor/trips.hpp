// Synthetic GPS trips used by the corridor tools.
// Coordinates are in centimetres (int64). A "trip" is an open polyline.
#pragma once
#include "clipper2/clipper.h"
#include <cmath>
#include <cstdint>
#include <random>

namespace corridor {

using Clipper2Lib::Path64;
using Clipper2Lib::Paths64;
using Clipper2Lib::Point64;

// One long, densely sampled trip: ~5 cm between fixes, ~3 cm receiver noise,
// the road meanders north/south while heading east.
inline Path64 LongTrip(size_t n, uint64_t seed)
{
  std::mt19937_64 rng(seed);
  std::normal_distribution<double> noise(0.0, 3.0);
  Path64 p;
  p.reserve(n);
  for (size_t i = 0; i < n; ++i)
  {
    double t = static_cast<double>(i) * 0.01;
    double x = static_cast<double>(i) * 5.0 + noise(rng);
    double y = 2000.0 * std::sin(t) + 300.0 * std::sin(t * 0.37) + noise(rng);
    p.push_back(Point64(x, y));
  }
  return p;
}

// Many short trips (20 fixes each) scattered over a district.
inline Paths64 Fleet(size_t trips, uint64_t seed)
{
  std::mt19937_64 rng(seed);
  std::uniform_real_distribution<double> start(0.0, 200000.0);
  std::normal_distribution<double> wobble(0.0, 40.0);
  Paths64 out;
  out.reserve(trips);
  for (size_t i = 0; i < trips; ++i)
  {
    Path64 p;
    double x = static_cast<double>(i) * 30.0, y = start(rng);
    for (int k = 0; k < 20; ++k)
    {
      p.push_back(Point64(x + wobble(rng), y));
      y += 500.0 + wobble(rng);
    }
    out.push_back(std::move(p));
  }
  return out;
}

// Corridor = every trip buffered by `radius` with round joins and round ends.
inline Paths64 Corridor(const Paths64& trips, double radius)
{
  return Clipper2Lib::InflatePaths(trips, radius,
    Clipper2Lib::JoinType::Round, Clipper2Lib::EndType::Round);
}

} // namespace corridor
