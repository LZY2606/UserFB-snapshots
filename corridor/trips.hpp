// Synthetic GPS trips used by the corridor tools.
// Coordinates are in centimetres (int64). A "trip" is an open polyline.
#pragma once
#include "clipper2/clipper.h"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <random>
#include <utility>
#include <vector>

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

namespace detail {

// Workloads at or below this many input vertices keep the original single
// shot Clipper call: exact behaviour and cheap at this scale.
constexpr size_t kDirectMaxPoints = 4096;

// Long polylines are offset in chunks of this many vertices. Clipper's
// finishing union scales super-linearly with the size of the (self-
// intersecting) offset contour, so bounding every offset call to a small
// chunk turns the O(n^~1.7) global blow-up into near-linear work. Adjacent
// chunks share one boundary vertex; their round end caps reconstruct the
// disk at the cut, and merging the chunk corridors recovers the whole
// corridor (up to Clipper's own arc tessellation).
constexpr size_t kChunkPoints = 1024;

// Cross-trip unions are grouped into batches holding at most this many
// output vertices. Small batches keep every Clipper union fast and bound
// peak memory; a few large batches still resolve all inter-trip overlap into
// a canonical (non-overlapping) result.
constexpr size_t kBatchRingVertices = 200000;

inline Paths64 BufferRoundOpen(const Path64& path, double radius)
{
  Paths64 single;
  single.push_back(path);
  return Clipper2Lib::InflatePaths(single, radius,
    Clipper2Lib::JoinType::Round, Clipper2Lib::EndType::Round);
}

// Union a collection of already-clean corridor rings into one Paths64.
inline Paths64 UnionRings(const Paths64& rings)
{
  Paths64 merged;
  if (rings.empty()) return merged;
  Clipper2Lib::Clipper64 clipper;
  clipper.AddSubject(rings);
  clipper.Execute(Clipper2Lib::ClipType::Union,
    Clipper2Lib::FillRule::Positive, merged);
  return merged;
}

inline size_t CountVertices(const Paths64& paths)
{
  size_t total = 0;
  for (const Path64& path : paths) total += path.size();
  return total;
}

// Buffer one (possibly very long) open polyline with round joins/caps.
// Short paths go through Clipper untouched; long paths are chunked and the
// chunk corridors are merged back into the single trip corridor.
inline Paths64 BufferTrip(const Path64& path, double radius)
{
  if (path.size() <= kChunkPoints)
    return BufferRoundOpen(path, radius);

  Paths64 chunk_rings;
  for (size_t start = 0; start < path.size(); start += kChunkPoints)
  {
    // Include the first vertex of the next chunk so the two chunks share the
    // cut point and every segment of the original polyline is covered.
    size_t end = std::min(start + kChunkPoints + 1, path.size());
    Path64 chunk;
    chunk.reserve(end - start);
    chunk.insert(chunk.end(),
      path.begin() + static_cast<std::ptrdiff_t>(start),
      path.begin() + static_cast<std::ptrdiff_t>(end));
    Paths64 buffered = BufferRoundOpen(chunk, radius);
    for (Path64& ring : buffered)
      chunk_rings.push_back(std::move(ring));
  }
  return UnionRings(chunk_rings);
}

} // namespace detail

// Corridor = every trip buffered by `radius` with round joins and round ends.
//
// The covered region is the union of the per-trip round corridors. The
// historical implementation handed every raw offset contour to one global
// Clipper union, whose cost grows super-linearly on dense GPS data (tens of
// thousands of centimetre-spaced, noisy fixes against a metre-scale radius).
// Here each trip is buffered independently (long tracks are partitioned into
// small chunks), and the per-trip corridors are canonicalised with a few
// bounded batch unions. The result covers the same region as the single-shot
// call within Clipper's integer/arc rounding, is single-threaded and uses only
// the vendored Clipper2 plus the C++17 standard library.
inline Paths64 Corridor(const Paths64& trips, double radius)
{
  if (trips.empty()) return Paths64{};

  // Clipper treats offsets below 0.5 coordinate units as a no-op and returns
  // the (duplicate-stripped) inputs; keep that exact behaviour for the edge.
  if (std::fabs(radius) < 0.5)
  {
    return Clipper2Lib::InflatePaths(trips, radius,
      Clipper2Lib::JoinType::Round, Clipper2Lib::EndType::Round);
  }

  size_t total_points = 0;
  for (const Path64& trip : trips) total_points += trip.size();

  // Small workloads: preserve the exact historical single-call behaviour.
  if (total_points <= detail::kDirectMaxPoints)
  {
    return Clipper2Lib::InflatePaths(trips, radius,
      Clipper2Lib::JoinType::Round, Clipper2Lib::EndType::Round);
  }

  Paths64 result;
  Paths64 batch;
  size_t batch_vertices = 0;
  size_t batch_trips = 0;

  auto flush_batch = [&]()
  {
    if (batch.empty()) return;
    if (batch_trips == 1)
    {
      // A single trip's corridor is already a clean result (its chunk merge
      // ran inside BufferTrip); pass it through without another union.
      for (Path64& ring : batch) result.push_back(std::move(ring));
    }
    else
    {
      Paths64 merged = detail::UnionRings(batch);
      for (Path64& ring : merged) result.push_back(std::move(ring));
    }
    batch.clear();
    batch_vertices = 0;
    batch_trips = 0;
  };

  for (const Path64& trip : trips)
  {
    Paths64 rings = detail::BufferTrip(trip, radius);
    const size_t ring_vertices = detail::CountVertices(rings);
    if (batch_trips > 0 && batch_vertices + ring_vertices > detail::kBatchRingVertices)
      flush_batch();

    for (Path64& ring : rings)
    {
      batch_vertices += ring.size(); // count before moving the ring
      batch.push_back(std::move(ring));
    }
    ++batch_trips;

    // A saturated batch (or one oversized trip) is closed immediately.
    if (batch_vertices >= detail::kBatchRingVertices)
      flush_batch();
  }
  flush_batch();

  return result;
}

} // namespace corridor
