#pragma once

#include "mesh.h"
#include "point.h"
#include "regular_grid.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

namespace isosurface {

/**
 * @brief Integer grid edge used as a seed for component extraction.
 *
 * A grid edge is identified by the global integer grid coordinates (x, y, z)
 * of its lower endpoint and by @c axis (0 = x, 1 = y, 2 = z); the other
 * endpoint is obtained by stepping one sample along @c axis. Grid coordinates
 * index sample points: cell (i, j, k) has corners (i..i+1, j..j+1, k..k+1).
 */
struct grid_edge_t
{
	std::size_t x = 0;
	std::size_t y = 0;
	std::size_t z = 0;
	int axis = 0;
};

/**
 * @brief One visited cell of the extracted connected patch.
 *
 * @c cell_mask is a 12 bit mask of the crossing edges of the cell, using the
 * edge numbering of the original source (edges[12], bit e is set for edge e).
 */
struct component_patch_cell_t
{
	std::size_t i = 0;
	std::size_t j = 0;
	std::size_t k = 0;
	std::uint16_t cell_mask = 0;
};

/**
 * @brief Result of a lazy connected-component surface extraction.
 */
struct surface_component_result_t
{
	/// Triangle mesh of the single connected patch containing the seed edge.
	common::igl_triangle_mesh mesh;
	/// Every cell reached by the patch, with its twelve crossing-edge mask.
	std::vector<component_patch_cell_t> patch_cells;
	/// Number of distinct cells whose eight corner samples were decoded.
	std::size_t decoded_cell_count = 0;
	/// Number of distinct calls made to the scalar callback.
	std::size_t callback_count = 0;
};

/**
 * @brief Extract the single connected isosurface patch through a seed edge.
 *
 * The discrete surface model is defined as follows. Every sign-changing grid
 * edge carries one intersection at its linear root. On each cell face the
 * intersections are paired into arcs (two intersections connect directly;
 * with four intersections the bilinear saddle decides the pairing). The six
 * face arc sets of a cell decompose into disjoint closed loops; each loop
 * spans one independent disk triangulated as a fan around the mean position
 * of its (distinct) edge intersections. Crossing between cells is only
 * possible through the single face arc that belongs to the current loop, so
 * two disconnected disks sharing one cell are never bridged.
 *
 * Sampling is lazy and cached per global grid point: only the eight corners
 * of cells actually reached by the selected patch are ever read, each point
 * at most once. No full-volume scan is performed.
 *
 * @param implicit_function scalar callback evaluated at sample points.
 * @param grid              regular grid; sx/sy/sz are cell counts, samples
 *                          include the upper boundary.
 * @param seed              sign-changing grid edge contained in the domain.
 * @param isovalue          level-set value; no sample may equal it.
 * @param max_cells         strictly positive budget of distinct decoded
 *                          cells; exceeding it throws and returns nothing.
 *
 * @throws std::invalid_argument on any invalid input (the exception message
 * identifies the offending coordinates/value), including an ambiguous saddle
 * face (|Q| <= 1e-12), which reports the face coordinates.
 * @throws std::runtime_error when the patch needs more than @p max_cells
 * distinct cells.
 */
surface_component_result_t surface_component(
	std::function<float(float x, float y, float z)> const& implicit_function,
	regular_grid_t const& grid,
	grid_edge_t const& seed,
	float isovalue = 0.f,
	std::size_t max_cells = 1'048'576u);

} // namespace isosurface
