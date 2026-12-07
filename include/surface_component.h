#pragma once

#include "regular_grid.h"
#include "mesh.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

namespace isosurface {

// Undirected lattice edge. x/y/z are the smaller endpoint's global integer
// coordinates; axis 0/1/2 runs +x/+y/+z. The larger endpoint is +1 on axis.
struct grid_edge_t
{
	std::int64_t x = 0;
	std::int64_t y = 0;
	std::int64_t z = 0;
	int axis = 0;
};

// One visited cell-local disk. Cells with several loops repeat coordinates.
// crossing_mask uses the twelve bit positions of the original edges[12] table.
struct component_patch_t
{
	std::size_t x = 0;
	std::size_t y = 0;
	std::size_t z = 0;
	std::uint16_t crossing_mask = 0;
};

struct component_result_t
{
	common::igl_triangle_mesh mesh;
	std::vector<component_patch_t> patches;
	std::size_t decoded_cells = 0;   // distinct cells decoded
	std::size_t callback_calls = 0;  // actual scalar callback invocations
};

// Extracts the connected surface sheet containing seed_edge, using the
// discrete model: one linear root per sign-changing edge; two roots per face
// joined, four roots paired by the bilinear saddle keeping same-sign corners
// connected; face arcs form disjoint loops and each loop spans one disk
// triangulated as a fan around the mean of its distinct edge roots. Shared
// lattice-edge roots and face pairing use global corner ordering, so two
// neighbouring cells agree on the shared arc. Samples are read lazily and
// cached per lattice point; only cells reached by the selected sheet are
// decoded. Throws if the budget (max_cells distinct cells) is exceeded.
component_result_t surface_component(
	std::function<float(float x, float y, float z)> const& implicit_function,
	regular_grid_t const& grid,
	grid_edge_t const& seed_edge,
	float isovalue    = 0.f,
	std::size_t max_cells = 1'000'000u);

} // namespace isosurface
