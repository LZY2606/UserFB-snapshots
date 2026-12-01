/*******************************************************************************
* Purpose   :  Containment preserving alignment of closed Clipper64 solutions  *
*              to a coarse integer grid (interactive canvas snapping).         *
*                                                                              *
*              Snapping each vertex to its nearest grid point independently    *
*              frequently collapses narrow holes into zero-area slivers or     *
*              moves them across their parent boundary. This module instead    *
*              searches for a joint alignment in which every vertex may only   *
*              move to an adjacent grid point (or stay put when already       *
*              aligned), while all winding, non-zero area, simplicity and      *
*              parent/child containment relations of the source PolyTree are  *
*              strictly preserved. Among all feasible alignments the one with *
*              the least total squared displacement is returned; ties are     *
*              resolved by the lexicographic order of the preorder vertex     *
*              (x,y) sequence.                                                *
*******************************************************************************/

#ifndef CLIPPER_SNAPMASK_H
#define CLIPPER_SNAPMASK_H

#include "clipper2/clipper.h"
#include <cstddef>
#include <cstdint>

namespace Clipper2Lib
{
  enum class SnapMaskResult
  {
    ok,          // a feasible alignment was found and written to output
    no_solution, // the search space was exhausted without a feasible alignment
    budget,      // the search budget was exhausted before proving optimality
    invalid      // the input tree, grid or arguments are not acceptable
  };

  // SnapMask - align a closed PolyTree64 to an integer grid.
  //
  // Every coordinate may only be replaced by the nearest grid points that
  // straddle it (a coordinate already on the grid is fixed). The result
  // preserves, for every ring, the vertex correspondence, winding direction,
  // non-zero area and simplicity; boundaries of distinct rings may neither
  // cross nor touch, and every parent/child and sibling containment relation
  // of the input tree is kept. Paths are written in input preorder and each
  // path keeps its original vertex order.
  //
  // `budget` bounds the total number of candidate prefixes tried (each
  // partially assigned alignment, whether it is later completed, rejected for
  // an intersection, pruned by the displacement lower bound, or found
  // complete). A zero budget returns SnapMaskResult::budget without touching
  // `output`.
  //
  // On any result other than SnapMaskResult::ok, `output` is left unchanged.
  SnapMaskResult SnapMask(const PolyTree64& input, int64_t grid,
    std::size_t budget, Paths64& output);

}  // namespace Clipper2Lib

#endif  // CLIPPER_SNAPMASK_H
