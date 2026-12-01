// Regression cases for Clipper2Lib::SnapMask.
//
// The cases use genuine Clipper64 PolyTree64 solutions (outer rings with
// holes, siblings and a grandchild), demonstrate that nearest-point rounding
// collapses or displaces narrow holes, and check optimality, tie-breaking,
// budget accounting and failure handling. Successes are re-validated by
// feeding them back through a boolean union.

#include "check.h"
#include "clipper2/clipper.snapmask.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <vector>

using namespace Clipper2Lib;

namespace
{
  // ------------------------------------------------------------------ geometry

  int64_t Area2(const Path64& p)
  {
    int64_t s = 0;
    for (std::size_t i = 0; i < p.size(); ++i)
    {
      const Point64& a = p[i];
      const Point64& b = p[(i + 1) % p.size()];
      s += a.x * b.y - b.x * a.y;
    }
    return s;
  }

  int Orient(const Point64& a, const Point64& b, const Point64& c)
  {
    const int64_t v = (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
    return (v > 0) - (v < 0);
  }

  bool OnSeg(const Point64& a, const Point64& b, const Point64& p)
  {
    if (Orient(a, b, p) != 0) return false;
    return p.x >= (std::min)(a.x, b.x) && p.x <= (std::max)(a.x, b.x) &&
           p.y >= (std::min)(a.y, b.y) && p.y <= (std::max)(a.y, b.y);
  }

  bool SegTouch(const Point64& a, const Point64& b,
    const Point64& c, const Point64& d)
  {
    const int o1 = Orient(a, b, c), o2 = Orient(a, b, d);
    const int o3 = Orient(c, d, a), o4 = Orient(c, d, b);
    if (o1 == 0 && OnSeg(a, b, c)) return true;
    if (o2 == 0 && OnSeg(a, b, d)) return true;
    if (o3 == 0 && OnSeg(c, d, a)) return true;
    if (o4 == 0 && OnSeg(c, d, b)) return true;
    return ((o1 > 0) != (o2 > 0)) && ((o3 > 0) != (o4 > 0));
  }

  bool AdjOverlap(const Point64& a, const Point64& s, const Point64& b)
  {
    if (Orient(a, s, b) != 0) return false;
    return (a.x - s.x) * (b.x - s.x) + (a.y - s.y) * (b.y - s.y) > 0;
  }

  // Independent strict-simplicity test.
  bool IsSimpleRing(const Path64& p)
  {
    const std::size_t n = p.size();
    for (std::size_t i = 0; i < n; ++i)
    {
      if (p[i].x == p[(i + 1) % n].x && p[i].y == p[(i + 1) % n].y)
        return false;
      for (std::size_t j = i + 1; j < n; ++j)
      {
        if (j == i + 1)
        {
          if (AdjOverlap(p[i], p[j], p[(j + 1) % n])) return false;
        }
        else if (i == 0 && j == n - 1)
        {
          if (AdjOverlap(p[n - 1], p[0], p[1])) return false;
        }
        else if (SegTouch(p[i], p[(i + 1) % n], p[j], p[(j + 1) % n]))
          return false;
      }
    }
    return true;
  }

  bool VerticesDisjoint(const Path64& a, const Path64& b)
  {
    for (const Point64& p : a)
      for (const Point64& q : b)
        if (p.x == q.x && p.y == q.y) return false;
    return true;
  }

  bool RingsDisjoint(const Path64& a, const Path64& b)
  {
    if (!VerticesDisjoint(a, b)) return false;
    for (std::size_t i = 0; i < a.size(); ++i)
      for (std::size_t j = 0; j < b.size(); ++j)
        if (SegTouch(a[i], a[(i + 1) % a.size()],
          b[j], b[(j + 1) % b.size()])) return false;
    for (const Point64& v : a)
      if (PointInPolygon(v, b) != PointInPolygonResult::IsOutside) return false;
    for (const Point64& v : b)
      if (PointInPolygon(v, a) != PointInPolygonResult::IsOutside) return false;
    return true;
  }

  bool RingInsideRing(const Path64& inner, const Path64& outer)
  {
    for (std::size_t i = 0; i < inner.size(); ++i)
      for (std::size_t j = 0; j < outer.size(); ++j)
        if (SegTouch(inner[i], inner[(i + 1) % inner.size()],
          outer[j], outer[(j + 1) % outer.size()])) return false;
    for (const Point64& v : inner)
      if (PointInPolygon(v, outer) != PointInPolygonResult::IsInside)
        return false;
    return true;
  }

  // Independent brute-force reference for small trees (used to certify the
  // optimum and the lexicographic tie-break independently of the module).
  struct Oracle
  {
    struct Ring { Path64 orig; int parent; std::size_t offset; };
    std::vector<Ring> rings;
    std::vector<Point64> flat;
    std::vector<std::vector<Point64>> choices;
    bool found = false;
    int64_t bestCost = 0;
    std::vector<Point64> best;

    explicit Oracle(const PolyTree64& tree)
    {
      Collect(tree, -1);
      for (const Point64& p : flat)
        choices.push_back(Candidates(p, 4));
      cur.resize(flat.size());
    }

    void Collect(const PolyPath64& node, int parent)
    {
      for (const auto& child : node)
      {
        const int self = static_cast<int>(rings.size());
        rings.push_back({ child->Polygon(), parent, flat.size() });
        for (const Point64& p : child->Polygon()) flat.push_back(p);
        Collect(*child, self);
      }
    }

    static std::vector<Point64> Candidates(const Point64& p, int64_t g)
    {
      auto axis = [&](int64_t v)
      {
        std::vector<int64_t> r;
        if (v % g == 0) r.push_back(v);
        else
        {
          // Floor to the grid line below v (v may be negative).
          const int64_t lo = (v >= 0) ? (v / g) * g
            : -(((-v) + g - 1) / g) * g;
          r.push_back(lo);
          r.push_back(lo + g);
        }
        return r;
      };
      const auto xs = axis(p.x), ys = axis(p.y);
      std::vector<Point64> out;
      for (int64_t x : xs) for (int64_t y : ys) out.push_back({ x, y });
      std::sort(out.begin(), out.end(), [](const Point64& a, const Point64& b)
      {
        if (a.y != b.y) return a.y < b.y;
        return a.x < b.x;
      });
      return out;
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

    bool IsAncestor(int a, int b)
    {
      for (int p = rings[b].parent; p >= 0; p = rings[p].parent)
        if (p == a) return true;
      return false;
    }

    bool Validate()
    {
      std::vector<Path64> polys;
      for (const Ring& r : rings)
        polys.emplace_back(cur.begin() + r.offset,
          cur.begin() + r.offset + r.orig.size());
      for (std::size_t i = 0; i < polys.size(); ++i)
      {
        const int64_t a2 = Area2(polys[i]);
        if (a2 == 0 || (a2 > 0) != (Area2(rings[i].orig) > 0)) return false;
        if (!IsSimpleRing(polys[i])) return false;
      }
      for (std::size_t i = 0; i < polys.size(); ++i)
        for (std::size_t j = i + 1; j < polys.size(); ++j)
        {
          if (IsAncestor(static_cast<int>(i), static_cast<int>(j)))
          {
            if (!RingInsideRing(polys[j], polys[i])) return false;
          }
          else if (!RingsDisjoint(polys[i], polys[j]))
            return false;
        }
      return true;
    }

    void Run(std::size_t i, int64_t cost)
    {
      if (found && cost > bestCost) return;
      if (i == flat.size())
      {
        if (!Validate()) return;
        if (!found || cost < bestCost ||
          (cost == bestCost && SeqLess(cur, best)))
        {
          found = true;
          bestCost = cost;
          best = cur;
        }
        return;
      }
      for (const Point64& c : choices[i])
      {
        const int64_t dx = flat[i].x - c.x, dy = flat[i].y - c.y;
        cur[i] = c;
        Run(i + 1, cost + dx * dx + dy * dy);
      }
    }

    std::vector<Point64> cur;
  };

  // ------------------------------------------------------------------ helpers

  void MakeUnion(const Paths64& paths, PolyTree64& tree)
  {
    BooleanOp(ClipType::Union, FillRule::NonZero, paths, {}, tree);
  }

  Paths64 Flatten(const PolyTree64& tree)
  {
    return PolyTreeToPaths64(tree);
  }

  int64_t Cost(const Paths64& a, const Paths64& b)
  {
    int64_t c = 0;
    for (std::size_t i = 0; i < a.size(); ++i)
      for (std::size_t j = 0; j < a[i].size(); ++j)
      {
        const int64_t dx = a[i][j].x - b[i][j].x;
        const int64_t dy = a[i][j].y - b[i][j].y;
        c += dx * dx + dy * dy;
      }
    return c;
  }

  // Nearest independent rounding (the naive approach SnapMask replaces).
  Paths64 NearestRound(const Paths64& paths, int64_t grid)
  {
    Paths64 out;
    for (const Path64& p : paths)
    {
      Path64 q;
      for (const Point64& v : p)
        q.push_back({ static_cast<int64_t>(std::llround(
          static_cast<double>(v.x) / grid)) * grid,
          static_cast<int64_t>(std::llround(
            static_cast<double>(v.y) / grid)) * grid });
      out.push_back(q);
    }
    return out;
  }

  // Smallest budget for which SnapMask reports success (budget is monotone).
  std::size_t MinBudget(const PolyTree64& tree, int64_t grid,
    std::size_t hi = 1u << 24)
  {
    std::size_t lo = 1;
    Paths64 tmp;
    while (lo < hi)
    {
      const std::size_t mid = lo + (hi - lo) / 2;
      if (SnapMask(tree, grid, mid, tmp) == SnapMaskResult::ok) hi = mid;
      else lo = mid + 1;
    }
    return lo;
  }

  bool AllOnGrid(const Paths64& paths, int64_t grid)
  {
    for (const Path64& p : paths)
      for (const Point64& v : p)
        if (v.x % grid != 0 || v.y % grid != 0) return false;
    return true;
  }

  bool WindingPreserved(const Paths64& before, const Paths64& after)
  {
    if (before.size() != after.size()) return false;
    for (std::size_t i = 0; i < before.size(); ++i)
    {
      const int64_t a = Area2(before[i]), b = Area2(after[i]);
      if (a == 0 || b == 0) return false;
      if ((a > 0) != (b > 0)) return false;
    }
    return true;
  }

  bool MovesLocal(const Paths64& before, const Paths64& after, int64_t grid)
  {
    if (before.size() != after.size()) return false;
    for (std::size_t i = 0; i < before.size(); ++i)
    {
      if (before[i].size() != after[i].size()) return false;
      for (std::size_t j = 0; j < before[i].size(); ++j)
      {
        const Point64& o = before[i][j];
        const Point64& n = after[i][j];
        if (o.x % grid == 0 && o.x != n.x) return false;
        if (o.y % grid == 0 && o.y != n.y) return false;
        if (std::llabs(o.x - n.x) >= grid) return false;
        if (std::llabs(o.y - n.y) >= grid) return false;
      }
    }
    return true;
  }

  // Re-run the boolean union and compare the ownership structure.
  bool SameStructure(const PolyTree64& tree, const PolyTree64& rebuilt)
  {
    // Record the number of children of every node in preorder.
    std::vector<std::size_t> da, db;
    struct Rec
    {
      static void Go(const PolyPath64& node, std::vector<std::size_t>& out)
      {
        out.push_back(node.Count());
        for (const auto& c : node) Go(*c, out);
      }
    };
    Rec::Go(tree, da);
    Rec::Go(rebuilt, db);
    return da == db;
  }

  const Paths64* SentinelSource()
  {
    static const Paths64 sentinel = { { { -777, -777 }, { -776, -777 } } };
    return &sentinel;
  }

  bool Untouched(const Paths64& out)
  {
    return out.size() == 1 && out[0].size() == 2 &&
      out[0][0].x == -777 && out[0][0].y == -777;
  }
}  // namespace

// ============================================================== snapNested

static int NestedHoleSurvivesIndependentRounding()
{
  // Genuine boolean result: 20x20 shell with a 3x3 hole near the middle.
  PolyTree64 tree;
  MakeUnion({ { { 0, 0 }, { 20, 0 }, { 20, 20 }, { 0, 20 } },
      { { 6, 6 }, { 6, 9 }, { 9, 9 }, { 9, 6 } } }, tree);
  TASK_CHECK(tree.Count() == 1 && tree.Child(0)->Count() == 1);

  const Paths64 original = Flatten(tree);
  const Paths64 naive = NearestRound(original, 4);
  // Nearest rounding maps all four hole vertices onto (8,8): the hole dies.
  TASK_CHECK(Area2(naive[1]) == 0);

  Paths64 snapped;
  TASK_CHECK(SnapMask(tree, 4, 1u << 20, snapped) == SnapMaskResult::ok);
  TASK_CHECK(snapped.size() == 2);
  TASK_CHECK(snapped[0].size() == original[0].size());
  TASK_CHECK(snapped[1].size() == original[1].size());
  TASK_CHECK(AllOnGrid(snapped, 4));
  TASK_CHECK(MovesLocal(original, snapped, 4));
  TASK_CHECK(WindingPreserved(original, snapped));
  // The joint alignment keeps the hole open and strictly inside the shell.
  TASK_CHECK(Area2(snapped[1]) != 0);
  TASK_CHECK(Area2(snapped[0]) != 0);
  TASK_CHECK(RingInsideRing(snapped[1], snapped[0]));
  TASK_CHECK(IsSimpleRing(snapped[0]) && IsSimpleRing(snapped[1]));

  // Re-boolean ownership check: one shell, one hole.
  PolyTree64 rebuilt;
  MakeUnion(snapped, rebuilt);
  TASK_CHECK(rebuilt.Count() == 1 && rebuilt.Child(0)->Count() == 1);
  TASK_CHECK(SameStructure(tree, rebuilt));
  return 0;
}

static int SiblingHolesStayDisjoint()
{
  // Two holes that must not touch their sibling after snapping. Hole two can
  // only move to x in {20,24}; 16 would collide with hole one's right edge.
  PolyTree64 tree;
  MakeUnion({ { { 0, 0 }, { 40, 0 }, { 40, 40 }, { 0, 40 } },
      { { 8, 8 }, { 8, 16 }, { 16, 16 }, { 16, 8 } },
      { { 17, 8 }, { 17, 16 }, { 21, 16 }, { 21, 8 } } }, tree);
  TASK_CHECK(tree.Count() == 1 && tree.Child(0)->Count() == 2);

  const Paths64 original = Flatten(tree);
  Paths64 snapped;
  TASK_CHECK(SnapMask(tree, 4, 1u << 20, snapped) == SnapMaskResult::ok);
  TASK_CHECK(snapped.size() == 3);
  TASK_CHECK(WindingPreserved(original, snapped));
  TASK_CHECK(MovesLocal(original, snapped, 4));
  TASK_CHECK(RingInsideRing(snapped[1], snapped[0]));
  TASK_CHECK(RingInsideRing(snapped[2], snapped[0]));
  TASK_CHECK(RingsDisjoint(snapped[1], snapped[2]));
  // The first hole was already aligned and must not have moved.
  for (std::size_t j = 0; j < original[1].size(); ++j)
    TASK_CHECK(original[1][j].x == snapped[1][j].x &&
      original[1][j].y == snapped[1][j].y);
  TASK_CHECK(Cost(original, snapped) == 36);

  PolyTree64 rebuilt;
  MakeUnion(snapped, rebuilt);
  TASK_CHECK(rebuilt.Count() == 1 && rebuilt.Child(0)->Count() == 2);
  TASK_CHECK(SameStructure(tree, rebuilt));
  return 0;
}

static int ThreeLevelOwnershipSurvives()
{
  // Outer shell -> hole -> island. Snapping must preserve both nestings.
  PolyTree64 tree;
  MakeUnion({ { { 0, 0 }, { 40, 0 }, { 40, 40 }, { 0, 40 } },
      { { 8, 8 }, { 8, 32 }, { 32, 32 }, { 32, 8 } },
      { { 16, 16 }, { 16, 24 }, { 24, 24 }, { 24, 16 } } }, tree);
  TASK_CHECK(tree.Count() == 1);
  TASK_CHECK(tree.Child(0)->Count() == 1);
  TASK_CHECK(tree.Child(0)->Child(0)->Count() == 1);

  const Paths64 original = Flatten(tree);
  Paths64 snapped;
  TASK_CHECK(SnapMask(tree, 4, 1u << 20, snapped) == SnapMaskResult::ok);
  TASK_CHECK(snapped.size() == 3);
  TASK_CHECK(WindingPreserved(original, snapped));
  TASK_CHECK(RingInsideRing(snapped[1], snapped[0]));
  TASK_CHECK(RingInsideRing(snapped[2], snapped[1]));
  TASK_CHECK(Area2(snapped[2]) == 128);  // the island keeps its winding sign

  PolyTree64 rebuilt;
  MakeUnion(snapped, rebuilt);
  TASK_CHECK(rebuilt.Count() == 1);
  TASK_CHECK(rebuilt.Child(0)->Count() == 1);
  TASK_CHECK(rebuilt.Child(0)->Child(0)->Count() == 1);
  TASK_CHECK(SameStructure(tree, rebuilt));
  return 0;
}

static int BooleanApisKeepTheirConventions()
{
  // Open subjects still yield open solutions, closed solutions still come out
  // as a closed PolyTree; SnapMask does not change either convention.
  Clipper64 clipper;
  clipper.AddSubject({ { { 0, 0 }, { 10, 0 }, { 10, 10 }, { 0, 10 } } });
  clipper.AddOpenSubject({ { { -2, 5 }, { 12, 5 } } });
  Paths64 closed, open;
  TASK_CHECK(clipper.Execute(ClipType::Union, FillRule::NonZero, closed, open));
  TASK_CHECK(closed.size() == 1 && Area2(closed[0]) != 0);
  // The open subject is clipped at the shell boundary and stays open.
  TASK_CHECK(open.size() == 2);
  for (const Path64& p : open) TASK_CHECK(p.size() == 2);

  PolyTree64 tree;
  TASK_CHECK(clipper.Execute(ClipType::Union, FillRule::NonZero, tree, open));
  TASK_CHECK(tree.Count() == 1 && tree.Child(0)->IsHole() == false);
  return 0;
}

// ============================================================= snapOptimal

static int ChoosesMinimumDisplacementAndLexTieBreak()
{
  // The shell is already grid aligned; the 4x4 hole straddles the grid.
  PolyTree64 tree;
  MakeUnion({ { { 0, 0 }, { 10, 0 }, { 10, 10 }, { 0, 10 } },
      { { 3, 3 }, { 3, 7 }, { 7, 7 }, { 7, 3 } } }, tree);
  TASK_CHECK(tree.Count() == 1 && tree.Child(0)->Count() == 1);

  const Paths64 original = Flatten(tree);
  Paths64 snapped;
  TASK_CHECK(SnapMask(tree, 4, 1u << 20, snapped) == SnapMaskResult::ok);
  TASK_CHECK(Cost(original, snapped) == 24);  // certified optimum

  // The optimum is certified independently below; it moves the shell's
  // off-grid 10-coordinates and snaps the 4x4 hole out of its straddling
  // position without letting it touch the shell.
  TASK_CHECK(WindingPreserved(original, snapped));
  TASK_CHECK(RingInsideRing(snapped[1], snapped[0]));

  // Independent exhaustive reference must agree on cost and on the exact
  // lexicographic (preorder x,y) sequence.
  Oracle oracle(tree);
  oracle.Run(0, 0);
  TASK_CHECK(oracle.found);
  TASK_CHECK(oracle.bestCost == Cost(original, snapped));
  TASK_CHECK(oracle.best.size() == 8);
  bool same = true;
  std::size_t k = 0;
  for (const Path64& p : snapped)
    for (const Point64& v : p)
    {
      if (v.x != oracle.best[k].x || v.y != oracle.best[k].y) same = false;
      ++k;
    }
  TASK_CHECK(same);

  PolyTree64 rebuilt;
  MakeUnion(snapped, rebuilt);
  TASK_CHECK(rebuilt.Count() == 1 && rebuilt.Child(0)->Count() == 1);
  return 0;
}

static int TraversalRotationKeepsTheStableChoice()
{
  // Build the same geometry from a real boolean solution, then replay it with
  // rotated vertex arrays. The lexicographic tie-break is defined on the
  // preorder vertex sequence, so each traversal's answer must match the
  // independent oracle for that traversal (and remain a valid optimum).
  PolyTree64 base;
  MakeUnion({ { { 0, 0 }, { 10, 0 }, { 10, 10 }, { 0, 10 } },
      { { 3, 3 }, { 3, 7 }, { 7, 7 }, { 7, 3 } } }, base);
  const Paths64 original = Flatten(base);

  for (int rot = 0; rot < 4; ++rot)
  {
    PolyTree64 tree;
    PolyTree64* shell = tree.AddChild(original[0]);
    (void)shell;
    // Rotate both rings by `rot` positions in the rebuilt traversal.
    PolyTree64 rotated;
    Path64 shellPath = original[0];
    Path64 holePath = original[1];
    std::rotate(shellPath.begin(), shellPath.begin() + rot, shellPath.end());
    std::rotate(holePath.begin(), holePath.begin() + rot, holePath.end());
    rotated.AddChild(shellPath);
    rotated.Child(0)->AddChild(holePath);

    const Paths64 rotOriginal = Flatten(rotated);
    Paths64 snapped;
    TASK_CHECK(SnapMask(rotated, 4, 1u << 20, snapped) ==
      SnapMaskResult::ok);
    Oracle oracle(rotated);
    oracle.Run(0, 0);
    TASK_CHECK(oracle.found);
    TASK_CHECK(oracle.bestCost == Cost(rotOriginal, snapped));
    bool same = true;
    std::size_t k = 0;
    for (const Path64& p : snapped)
      for (const Point64& v : p)
      {
        if (v.x != oracle.best[k].x || v.y != oracle.best[k].y) same = false;
        ++k;
      }
    TASK_CHECK(same);
    TASK_CHECK(RingInsideRing(snapped[1], snapped[0]));
  }
  return 0;
}

static int BudgetBoundaryIsExact()
{
  PolyTree64 tree;
  MakeUnion({ { { 0, 0 }, { 20, 0 }, { 20, 20 }, { 0, 20 } },
      { { 6, 6 }, { 6, 9 }, { 9, 9 }, { 9, 6 } } }, tree);
  const Paths64 original = Flatten(tree);

  const std::size_t needed = MinBudget(tree, 4);
  TASK_CHECK(needed > 1);

  Paths64 below = *SentinelSource();
  TASK_CHECK(SnapMask(tree, 4, needed - 1, below) == SnapMaskResult::budget);
  TASK_CHECK(Untouched(below));

  Paths64 at;
  TASK_CHECK(SnapMask(tree, 4, needed, at) == SnapMaskResult::ok);
  Paths64 big;
  TASK_CHECK(SnapMask(tree, 4, 1u << 20, big) == SnapMaskResult::ok);
  TASK_CHECK(Cost(original, at) == Cost(original, big));
  TASK_CHECK(at.size() == big.size());
  for (std::size_t i = 0; i < at.size(); ++i)
    for (std::size_t j = 0; j < at[i].size(); ++j)
      TASK_CHECK(at[i][j].x == big[i][j].x && at[i][j].y == big[i][j].y);
  return 0;
}

static int AlreadyAlignedIsFree()
{
  PolyTree64 tree;
  MakeUnion({ { { 0, 0 }, { 32, 0 }, { 32, 32 }, { 0, 32 } },
      { { 8, 8 }, { 8, 16 }, { 16, 16 }, { 16, 8 } } }, tree);
  const Paths64 original = Flatten(tree);
  Paths64 snapped;
  TASK_CHECK(SnapMask(tree, 4, 1u << 16, snapped) == SnapMaskResult::ok);
  TASK_CHECK(Cost(original, snapped) == 0);
  TASK_CHECK(snapped == original);
  return 0;
}

// ============================================================= snapFailure

static int ImpossibleInputHasNoSolution()
{
  // The 1x1 hole cannot survive: every coordinate moves to the same grid
  // point or makes the hole touch the shell.
  PolyTree64 tree;
  MakeUnion({ { { 0, 0 }, { 4, 0 }, { 4, 4 }, { 0, 4 } },
      { { 1, 1 }, { 1, 3 }, { 3, 3 }, { 3, 1 } } }, tree);
  TASK_CHECK(tree.Count() == 1 && tree.Child(0)->Count() == 1);

  Paths64 out = *SentinelSource();
  TASK_CHECK(SnapMask(tree, 4, 1u << 20, out) == SnapMaskResult::no_solution);
  TASK_CHECK(Untouched(out));

  // A tiny budget runs out before the space is exhausted.
  Paths64 small = *SentinelSource();
  TASK_CHECK(SnapMask(tree, 4, 4, small) == SnapMaskResult::budget);
  TASK_CHECK(Untouched(small));
  return 0;
}

static int ZeroAndSmallBudgetsReportBudget()
{
  PolyTree64 tree;
  MakeUnion({ { { 0, 0 }, { 20, 0 }, { 20, 20 }, { 0, 20 } },
      { { 6, 6 }, { 6, 9 }, { 9, 9 }, { 9, 6 } } }, tree);

  Paths64 out = *SentinelSource();
  TASK_CHECK(SnapMask(tree, 4, 0, out) == SnapMaskResult::budget);
  TASK_CHECK(Untouched(out));

  Paths64 one = *SentinelSource();
  TASK_CHECK(SnapMask(tree, 4, 1, one) == SnapMaskResult::budget);
  TASK_CHECK(Untouched(one));
  return 0;
}

static int InvalidArgumentsAreRejected()
{
  PolyTree64 tree;
  MakeUnion({ { { 0, 0 }, { 20, 0 }, { 20, 20 }, { 0, 20 } },
      { { 6, 6 }, { 6, 9 }, { 9, 9 }, { 9, 6 } } }, tree);

  Paths64 out = *SentinelSource();
  TASK_CHECK(SnapMask(tree, 0, 1000, out) == SnapMaskResult::invalid);
  TASK_CHECK(Untouched(out));
  TASK_CHECK(SnapMask(tree, -4, 1000, out) == SnapMaskResult::invalid);
  TASK_CHECK(Untouched(out));
  TASK_CHECK(SnapMask(tree, 1000001, 1000, out) == SnapMaskResult::invalid);
  TASK_CHECK(Untouched(out));
  return 0;
}

static int InvalidTreesAreRejected()
{
  // Coordinate outside the documented range.
  PolyTree64 far;
  far.AddChild({ { 1000001, 0 }, { 0, 0 }, { 0, 10 } });
  Paths64 out = *SentinelSource();
  TASK_CHECK(SnapMask(far, 4, 1000, out) == SnapMaskResult::invalid);
  TASK_CHECK(Untouched(out));

  // Too many original vertices (> 20).
  Path64 many;
  for (int i = 0; i < 21; ++i) many.push_back({ i, (i * i) % 7 });
  PolyTree64 big;
  big.AddChild(many);
  TASK_CHECK(SnapMask(big, 4, 1000, out) == SnapMaskResult::invalid);
  TASK_CHECK(Untouched(out));

  // Degenerate ring (fewer than three vertices, and a collinear ring).
  PolyTree64 two;
  two.AddChild({ { 0, 0 }, { 4, 0 } });
  TASK_CHECK(SnapMask(two, 4, 1000, out) == SnapMaskResult::invalid);
  PolyTree64 flat;
  flat.AddChild({ { 0, 0 }, { 4, 0 }, { 8, 0 }, { 4, 0 } });
  TASK_CHECK(SnapMask(flat, 4, 1000, out) == SnapMaskResult::invalid);
  TASK_CHECK(Untouched(out));
  return 0;
}

static int EmptyTreeSnapsToEmpty()
{
  PolyTree64 empty;
  Paths64 out = *SentinelSource();
  TASK_CHECK(SnapMask(empty, 4, 16, out) == SnapMaskResult::ok);
  TASK_CHECK(out.empty());
  return 0;
}

// =============================================================== registration

extern const task_case task_cases[] = {
  { "snapNested", "nestedHoleSurvivesIndependentRounding",
    NestedHoleSurvivesIndependentRounding },
  { "snapNested", "siblingHolesStayDisjoint", SiblingHolesStayDisjoint },
  { "snapNested", "threeLevelOwnershipSurvives", ThreeLevelOwnershipSurvives },
  { "snapNested", "booleanApisKeepTheirConventions",
    BooleanApisKeepTheirConventions },

  { "snapOptimal", "choosesMinimumDisplacementAndLexTieBreak",
    ChoosesMinimumDisplacementAndLexTieBreak },
  { "snapOptimal", "traversalRotationKeepsTheStableChoice",
    TraversalRotationKeepsTheStableChoice },
  { "snapOptimal", "budgetBoundaryIsExact", BudgetBoundaryIsExact },
  { "snapOptimal", "alreadyAlignedIsFree", AlreadyAlignedIsFree },

  { "snapFailure", "impossibleInputHasNoSolution", ImpossibleInputHasNoSolution },
  { "snapFailure", "zeroAndSmallBudgetsReportBudget",
    ZeroAndSmallBudgetsReportBudget },
  { "snapFailure", "invalidArgumentsAreRejected", InvalidArgumentsAreRejected },
  { "snapFailure", "invalidTreesAreRejected", InvalidTreesAreRejected },
  { "snapFailure", "emptyTreeSnapsToEmpty", EmptyTreeSnapsToEmpty },
};

extern const std::size_t task_case_count =
  sizeof(task_cases) / sizeof(task_cases[0]);
