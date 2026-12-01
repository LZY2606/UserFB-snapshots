/*******************************************************************************
* Purpose   :  Containment preserving alignment of closed Clipper64 solutions  *
*              to a coarse integer grid. See clipper.snapmask.h.               *
*******************************************************************************/

#include "clipper2/clipper.snapmask.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

namespace Clipper2Lib
{
namespace
{
  const int64_t kMaxCoord = 1000000;  // absolute input coordinate limit
  const int64_t kMaxGrid = 1000000;
  const std::size_t kMaxVertices = 20;

  struct RingInfo
  {
    int parent = -1;         // index of the containing ring, or -1
    int depth = 0;
    std::size_t offset = 0;  // first flat vertex index
    Path64 original;
  };

  struct VertexOption
  {
    Point64 pt;
    int64_t dist2 = 0;
  };

  struct Segment
  {
    Point64 a;
    Point64 b;
    int ring = -1;
    int index = -1;  // segment k joins the ring's k-th and (k+1)-th vertex
  };

  // Exact coordinate arithmetic is safe here: |coords| <= kMaxCoord + kMaxGrid
  // and at most kMaxVertices vertices, so every cross product stays far below
  // the int64 range.
  inline int Orient(const Point64& a, const Point64& b, const Point64& c)
  {
    const int64_t v = (b.x - a.x) * (c.y - a.y) -
                      (b.y - a.y) * (c.x - a.x);
    return (v > 0) - (v < 0);
  }

  inline bool OnSegment(const Point64& a, const Point64& b, const Point64& p)
  {
    if (Orient(a, b, p) != 0) return false;
    return p.x >= (std::min)(a.x, b.x) && p.x <= (std::max)(a.x, b.x) &&
           p.y >= (std::min)(a.y, b.y) && p.y <= (std::max)(a.y, b.y);
  }

  // Inclusive intersection test: crossing or any touching.
  inline bool SegmentsTouch(const Point64& a, const Point64& b,
    const Point64& c, const Point64& d)
  {
    const int o1 = Orient(a, b, c);
    const int o2 = Orient(a, b, d);
    const int o3 = Orient(c, d, a);
    const int o4 = Orient(c, d, b);
    if (o1 == 0 && OnSegment(a, b, c)) return true;
    if (o2 == 0 && OnSegment(a, b, d)) return true;
    if (o3 == 0 && OnSegment(c, d, a)) return true;
    if (o4 == 0 && OnSegment(c, d, b)) return true;
    return (o1 > 0) != (o2 > 0) && (o3 > 0) != (o4 > 0);
  }

  // Consecutive edges (a,shared) and (shared,b) may only meet at `shared`.
  // They overlap when collinear and leaving `shared` in the same direction.
  inline bool AdjacentEdgesOverlap(const Point64& a, const Point64& shared,
    const Point64& b)
  {
    if (Orient(a, shared, b) != 0) return false;
    const int64_t dot = (a.x - shared.x) * (b.x - shared.x) +
                        (a.y - shared.y) * (b.y - shared.y);
    return dot > 0;
  }

  inline int64_t RingArea2(const Path64& path)
  {
    int64_t sum = 0;
    const std::size_t n = path.size();
    for (std::size_t i = 0; i < n; ++i)
    {
      const Point64& a = path[i];
      const Point64& b = path[(i + 1) % n];
      sum += a.x * b.y - b.x * a.y;
    }
    return sum;
  }

  // Floor division for a positive divisor.
  inline int64_t FloorDiv(int64_t value, int64_t divisor)
  {
    int64_t q = value / divisor;
    if (value % divisor != 0 && value < 0) --q;
    return q;
  }

  class Solver
  {
  public:
    Solver(const std::vector<RingInfo>& rings_, int64_t grid_,
      std::size_t budget_)
      : rings_(rings_), grid_(grid_), budget_(budget_)
    {
      std::size_t total = 0;
      for (const RingInfo& r : rings_) total += r.original.size();
      total_ = total;
      ringOf_.assign(total, -1);
      indexOf_.assign(total, -1);
      parentOf_.resize(rings_.size());
      originalArea2_.resize(rings_.size());

      std::size_t flat = 0;
      for (std::size_t r = 0; r < rings_.size(); ++r)
      {
        parentOf_[r] = rings_[r].parent;
        originalArea2_[r] = RingArea2(rings_[r].original);
        for (std::size_t j = 0; j < rings_[r].original.size(); ++j, ++flat)
        {
          ringOf_[flat] = static_cast<int>(r);
          indexOf_[flat] = static_cast<int>(j);
        }
      }

      options_.resize(total);
      flat = 0;
      for (const RingInfo& r : rings_)
        for (const Point64& p : r.original)
          options_[flat++] = BuildOptions(p);

      suffixMin_.assign(total + 1, 0);
      for (std::size_t k = total; k > 0; --k)
      {
        int64_t m = (std::numeric_limits<int64_t>::max)();
        for (const VertexOption& o : options_[k - 1])
          m = (std::min)(m, o.dist2);
        suffixMin_[k - 1] = suffixMin_[k] + m;
      }

      assigned_.assign(total, Point64{ 0, 0 });
    }

    SnapMaskResult Run(Paths64& output)
    {
      Search(0, 0);
      if (aborted_) return SnapMaskResult::budget;
      if (!haveBest_) return SnapMaskResult::no_solution;

      Paths64 result;
      result.reserve(rings_.size());
      for (const RingInfo& r : rings_)
        result.emplace_back(bestSeq_.begin() + r.offset,
          bestSeq_.begin() + r.offset + r.original.size());
      output.swap(result);
      return SnapMaskResult::ok;
    }

  private:
    std::vector<VertexOption> BuildOptions(const Point64& p) const
    {
      int64_t xs[2], ys[2];
      int nx = 0, ny = 0;
      if (p.x % grid_ == 0) xs[nx++] = p.x;
      else
      {
        const int64_t lo = FloorDiv(p.x, grid_) * grid_;
        xs[nx++] = lo;
        xs[nx++] = lo + grid_;
      }
      if (p.y % grid_ == 0) ys[ny++] = p.y;
      else
      {
        const int64_t lo = FloorDiv(p.y, grid_) * grid_;
        ys[ny++] = lo;
        ys[ny++] = lo + grid_;
      }
      std::vector<VertexOption> result;
      result.reserve(static_cast<std::size_t>(nx) * ny);
      for (int ix = 0; ix < nx; ++ix)
        for (int iy = 0; iy < ny; ++iy)
        {
          const int64_t dx = p.x - xs[ix];
          const int64_t dy = p.y - ys[iy];
          result.push_back({ Point64{ xs[ix], ys[iy] }, dx * dx + dy * dy });
        }
      // Cheapest first, then in sequence (x,y) order: with this ordering the
      // first complete optimum found is already the tie-break winner, but the
      // explicit comparison below keeps the rule independent of search order.
      std::sort(result.begin(), result.end(),
        [](const VertexOption& a, const VertexOption& b)
        {
          if (a.dist2 != b.dist2) return a.dist2 < b.dist2;
          if (a.pt.y != b.pt.y) return a.pt.y < b.pt.y;
          return a.pt.x < b.pt.x;
        });
      return result;
    }

    bool IsAncestor(int anc, int node) const
    {
      for (int p = parentOf_[node]; p >= 0; p = parentOf_[p])
        if (p == anc) return true;
      return false;
    }

    // Applies a candidate for vertex `flat`; on failure no state is retained
    // (the caller trims segments_ back to its mark).
    bool TryPlace(std::size_t flat, const Point64& cand)
    {
      const int r = ringOf_[flat];
      const int j = indexOf_[flat];
      const std::size_t n = rings_[r].original.size();

      // Distinct boundaries may not touch, so vertices never coincide.
      for (std::size_t k = 0; k < flat; ++k)
        if (assigned_[k].x == cand.x && assigned_[k].y == cand.y)
          return false;

      if (j == 0)
      {
        // A vertex cannot appear in the interior of an earlier edge.
        for (const Segment& s : segments_)
          if (OnSegment(s.a, s.b, cand)) return false;
      }
      else
      {
        const Point64 prev = assigned_[flat - 1];
        if (prev.x == cand.x && prev.y == cand.y) return false;
        const int edgeIndex = j - 1;
        for (const Segment& s : segments_)
        {
          if (s.ring == r && s.index == edgeIndex - 1)
          {
            if (AdjacentEdgesOverlap(s.a, prev, cand)) return false;
          }
          else if (SegmentsTouch(s.a, s.b, prev, cand))
            return false;
        }
        segments_.push_back({ prev, cand, r, edgeIndex });
      }

      assigned_[flat] = cand;
      if (static_cast<std::size_t>(j) + 1 == n)
        return FinishRing(r);
      return true;
    }

    // Closure, area, winding and containment checks for a completed ring.
    bool FinishRing(int r)
    {
      const std::size_t n = rings_[r].original.size();
      const std::size_t offset = rings_[r].offset;
      const Point64 first = assigned_[offset];
      const Point64 last = assigned_[offset + n - 1];
      const int closeIndex = static_cast<int>(n) - 1;

      for (const Segment& s : segments_)
      {
        if (s.ring != r)
        {
          if (SegmentsTouch(s.a, s.b, last, first)) return false;
          continue;
        }
        if (s.index == closeIndex - 1)
        {
          // Edge (v[n-2], v[n-1]) and the closing edge share `last`.
          if (AdjacentEdgesOverlap(s.a, last, first)) return false;
        }
        else if (s.index == 0)
        {
          // Edge (v[0], v[1]) and the closing edge (v[n-1], v[0]) share v[0].
          if (AdjacentEdgesOverlap(s.b, first, last)) return false;
        }
        else if (SegmentsTouch(s.a, s.b, last, first))
          return false;
      }

      const Path64 ringPath(assigned_.begin() + offset,
        assigned_.begin() + offset + n);
      const int64_t area2 = RingArea2(ringPath);
      if (area2 == 0) return false;
      if ((area2 > 0) != (originalArea2_[r] > 0)) return false;

      // Every earlier ring in preorder is a completed ancestor or sibling.
      for (int q = 0; q < r; ++q)
      {
        const std::size_t qn = rings_[q].original.size();
        const std::size_t qoff = rings_[q].offset;
        const Path64 other(assigned_.begin() + qoff,
          assigned_.begin() + qoff + qn);
        if (IsAncestor(q, r))
        {
          for (const Point64& v : ringPath)
            if (PointInPolygon(v, other) != PointInPolygonResult::IsInside)
              return false;
        }
        else
        {
          for (const Point64& v : ringPath)
            if (PointInPolygon(v, other) != PointInPolygonResult::IsOutside)
              return false;
          for (const Point64& v : other)
            if (PointInPolygon(v, ringPath) != PointInPolygonResult::IsOutside)
              return false;
        }
      }

      segments_.push_back({ last, first, r, closeIndex });
      return true;
    }

    static bool SeqLess(const std::vector<Point64>& a,
      const std::vector<Point64>& b)
    {
      const std::size_t n = (std::min)(a.size(), b.size());
      for (std::size_t i = 0; i < n; ++i)
      {
        if (a[i].x != b[i].x) return a[i].x < b[i].x;
        if (a[i].y != b[i].y) return a[i].y < b[i].y;
      }
      return a.size() < b.size();
    }

    void Search(std::size_t flat, int64_t cost)
    {
      if (flat == total_)
      {
        if (!haveBest_ || cost < bestCost_ ||
          (cost == bestCost_ && SeqLess(assigned_, bestSeq_)))
        {
          haveBest_ = true;
          bestCost_ = cost;
          bestSeq_ = assigned_;
        }
        return;
      }

      // suffixMin_ is an admissible relaxation of the remaining displacement.
      if (haveBest_ && cost + suffixMin_[flat] > bestCost_) return;

      for (const VertexOption& opt : options_[flat])
      {
        // Each trial is one candidate prefix, counted whether it goes on to
        // be completed, pruned by the displacement bound, or rejected here
        // by the intersection tests.
        if (tried_ >= budget_)
        {
          aborted_ = true;
          return;
        }
        ++tried_;

        const std::size_t mark = segments_.size();
        if (TryPlace(flat, opt.pt))
        {
          Search(flat + 1, cost + opt.dist2);
          if (aborted_) return;
        }
        segments_.resize(mark);
      }
    }

    const std::vector<RingInfo>& rings_;
    int64_t grid_;
    std::size_t budget_;
    std::size_t total_ = 0;
    std::vector<int> ringOf_;
    std::vector<int> indexOf_;
    std::vector<int> parentOf_;
    std::vector<int64_t> originalArea2_;
    std::vector<std::vector<VertexOption>> options_;
    std::vector<int64_t> suffixMin_;

    std::vector<Point64> assigned_;
    std::vector<Segment> segments_;
    std::size_t tried_ = 0;
    bool aborted_ = false;

    bool haveBest_ = false;
    int64_t bestCost_ = 0;
    std::vector<Point64> bestSeq_;
  };

  bool CollectRings(const PolyPath64& node, int parent, int depth,
    std::size_t& offset, std::vector<RingInfo>& rings)
  {
    for (const auto& childPtr : node)
    {
      const PolyPath64& child = *childPtr;
      const Path64& poly = child.Polygon();
      if (poly.size() < 3) return false;
      if (rings.size() >= kMaxVertices) return false;
      for (const Point64& p : poly)
      {
        if (p.x < -kMaxCoord || p.x > kMaxCoord ||
          p.y < -kMaxCoord || p.y > kMaxCoord)
          return false;
      }

      RingInfo info;
      info.parent = parent;
      info.depth = depth;
      info.offset = offset;
      info.original = poly;
      rings.push_back(info);
      offset += poly.size();
      if (offset > kMaxVertices) return false;

      if (!CollectRings(child, static_cast<int>(rings.size()) - 1,
        depth + 1, offset, rings))
        return false;
    }
    return true;
  }
}  // namespace

SnapMaskResult SnapMask(const PolyTree64& input, int64_t grid,
  std::size_t budget, Paths64& output)
{
  if (grid <= 0 || grid > kMaxGrid) return SnapMaskResult::invalid;

  std::vector<RingInfo> rings;
  std::size_t offset = 0;
  if (!CollectRings(input, -1, 0, offset, rings))
    return SnapMaskResult::invalid;

  // A closed Clipper2 ring always encloses a non-zero signed area.
  for (const RingInfo& r : rings)
    if (RingArea2(r.original) == 0) return SnapMaskResult::invalid;

  if (budget == 0) return SnapMaskResult::budget;

  Solver solver(rings, grid, budget);
  return solver.Run(output);
}

}  // namespace Clipper2Lib
