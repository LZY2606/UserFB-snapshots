#include "task_support/check.h"

#include "surface_component.h"
#include "surface_nets.h"

#include <Eigen/Dense>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

namespace {

using namespace isosurface;

constexpr double k_eps = 1e-5;

bool near(double a, double b)
{
	return std::abs(a - b) <= k_eps * std::max(1.0, std::abs(b));
}

// Edge numbering identical to the original surface_nets edges[12].
constexpr std::size_t k_edges[12][2] = {
	{0u, 1u}, {1u, 2u}, {2u, 3u}, {3u, 0u},
	{4u, 5u}, {5u, 6u}, {6u, 7u}, {7u, 4u},
	{0u, 4u}, {1u, 5u}, {2u, 6u}, {3u, 7u}};

constexpr int k_corner_xyz[8][3] = {
	{0, 0, 0}, {1, 0, 0}, {1, 1, 0}, {0, 1, 0},
	{0, 0, 1}, {1, 0, 1}, {1, 1, 1}, {0, 1, 1}};

// Scalar field of the reference dual-blob example, expressed in integer
// grid point coordinates.
float blob_value(int i, int j, int k)
{
	if ((i == 1 && j == 1 && k == 1) || (i == 2 && j == 2 && k == 2))
		return -1.f;
	return 3.f;
}

// Dual-blob field with arbitrary negative-point locations.
std::function<float(int, int, int)> make_blob(
	std::tuple<int, int, int> first,
	std::tuple<int, int, int> second)
{
	return [first, second](int i, int j, int k) {
		auto const p = std::make_tuple(i, j, k);
		return (p == first || p == second) ? -1.f : 3.f;
	};
}

// Recorder wrapping an integer-coordinate field: it maps world coordinates
// back to grid indices, logs every distinct invocation point and proves the
// world coordinates follow origin + index * spacing.
struct recording_field_t
{
	regular_grid_t const& grid;
	std::function<float(int, int, int)> values;
	std::vector<std::tuple<int, int, int>> sampled;
	std::vector<Eigen::Vector3f> world_args;

	float operator()(float x, float y, float z)
	{
		int const i = static_cast<int>(std::lround((x - grid.x) / grid.dx));
		int const j = static_cast<int>(std::lround((y - grid.y) / grid.dy));
		int const k = static_cast<int>(std::lround((z - grid.z) / grid.dz));
		sampled.emplace_back(i, j, k);
		world_args.emplace_back(x, y, z);
		return values(i, j, k);
	}
};

std::function<float(float, float, float)> wrap(
	regular_grid_t const& grid,
	std::function<float(int, int, int)> values,
	recording_field_t*& recorder_out)
{
	auto recorder = new recording_field_t{grid, std::move(values), {}, {}};
	recorder_out = recorder;
	return [recorder](float x, float y, float z) { return (*recorder)(x, y, z); };
}

bool finite_mesh(common::igl_triangle_mesh const& m)
{
	for (int r = 0; r < m.V.rows(); ++r)
		for (int c = 0; c < 3; ++c)
			if (!std::isfinite(m.V(r, c)))
				return false;
	for (int r = 0; r < m.F.rows(); ++r)
		for (int c = 0; c < 3; ++c)
			if (m.F(r, c) < 0 || m.F(r, c) >= m.V.rows())
				return false;
	return true;
}

std::map<std::pair<int, int>, int> undirected_edge_usage(common::igl_triangle_mesh const& m)
{
	std::map<std::pair<int, int>, int> usage;
	for (int f = 0; f < m.F.rows(); ++f)
	{
		int t[3] = {m.F(f, 0), m.F(f, 1), m.F(f, 2)};
		for (int q = 0; q < 3; ++q)
		{
			int u = t[q];
			int v = t[(q + 1) % 3];
			if (u > v)
				std::swap(u, v);
			++usage[{u, v}];
		}
	}
	return usage;
}

// A closed manifold uses every undirected edge in exactly two triangles.
bool closed_manifold(common::igl_triangle_mesh const& m)
{
	auto const usage = undirected_edge_usage(m);
	if (usage.empty())
		return false;
	for (auto const& kv : usage)
		if (kv.second != 2)
			return false;
	return true;
}

int find_vertex(common::igl_triangle_mesh const& m, double x, double y, double z)
{
	for (int r = 0; r < m.V.rows(); ++r)
	{
		if (near(m.V(r, 0), x) && near(m.V(r, 1), y) && near(m.V(r, 2), z))
			return r;
	}
	return -1;
}

bool no_duplicate_vertices(common::igl_triangle_mesh const& m)
{
	for (int a = 0; a < m.V.rows(); ++a)
		for (int b = a + 1; b < m.V.rows(); ++b)
			if (near(m.V(a, 0), m.V(b, 0)) && near(m.V(a, 1), m.V(b, 1)) &&
				near(m.V(a, 2), m.V(b, 2)))
				return false;
	return true;
}

std::uint16_t independent_mask(
	std::size_t i,
	std::size_t j,
	std::size_t k,
	std::function<float(int, int, int)> const& values,
	float isovalue)
{
	float corner[8];
	for (std::size_t c = 0; c < 8; ++c)
	{
		corner[c] = values(
			static_cast<int>(i) + k_corner_xyz[c][0],
			static_cast<int>(j) + k_corner_xyz[c][1],
			static_cast<int>(k) + k_corner_xyz[c][2]);
	}
	std::uint16_t mask = 0;
	for (int e = 0; e < 12; ++e)
	{
		float const a = corner[k_edges[e][0]];
		float const b = corner[k_edges[e][1]];
		if ((a < isovalue && b > isovalue) || (a > isovalue && b < isovalue))
			mask |= static_cast<std::uint16_t>(1u << e);
	}
	return mask;
}

// Fan triangles store their center in column 0, so columns (1, 2) are the
// loop arcs between consecutive edge intersections.
std::set<std::pair<int, int>> fan_arc_pairs(common::igl_triangle_mesh const& m)
{
	std::set<std::pair<int, int>> arcs;
	for (int f = 0; f < m.F.rows(); ++f)
	{
		int u = m.F(f, 1);
		int v = m.F(f, 2);
		if (u > v)
			std::swap(u, v);
		arcs.insert({u, v});
	}
	return arcs;
}

Eigen::RowVector3d unit_corner(std::size_t corner)
{
	return Eigen::RowVector3d(
		static_cast<double>(k_corner_xyz[corner][0]),
		static_cast<double>(k_corner_xyz[corner][1]),
		static_cast<double>(k_corner_xyz[corner][2]));
}

Eigen::RowVector3d root_on_unit_edge(
	int edge,
	std::function<float(int, int, int)> const& values,
	float isovalue)
{
	std::size_t const ca = k_edges[edge][0];
	std::size_t const cb = k_edges[edge][1];
	float const sa = values(k_corner_xyz[ca][0], k_corner_xyz[ca][1], k_corner_xyz[ca][2]);
	float const sb = values(k_corner_xyz[cb][0], k_corner_xyz[cb][1], k_corner_xyz[cb][2]);
	double const t =
		(static_cast<double>(isovalue) - sa) / (static_cast<double>(sb) - sa);
	Eigen::RowVector3d const pa = unit_corner(ca);
	Eigen::RowVector3d const pb = unit_corner(cb);
	return pa + t * (pb - pa);
}

// ---------------------------------------------------------------- topology

int topology_dual_blob_closed()
{
	regular_grid_t const grid{0, 0, 0, 1, 1, 1, 4, 4, 4};
	recording_field_t* rec = nullptr;
	auto const fn = wrap(grid, blob_value, rec);

	grid_edge_t const seeds[2] = {{0, 1, 1, 0}, {1, 2, 2, 0}};
	double const centers[2][3] = {{1, 1, 1}, {2, 2, 2}};

	for (int pick = 0; pick < 2; ++pick)
	{
		auto const r = surface_component(fn, grid, seeds[pick], 0.f, 1000);
		TASK_CHECK(finite_mesh(r.mesh));
		TASK_CHECK(closed_manifold(r.mesh));
		TASK_CHECK(no_duplicate_vertices(r.mesh));
		TASK_CHECK(r.mesh.V.rows() == 14);
		TASK_CHECK(r.mesh.F.rows() == 24);
		TASK_CHECK(r.decoded_cell_count == 8);
		TASK_CHECK(r.patch_cells.size() == 8);

		// Every patch cell carries the independently computed crossing mask.
		for (auto const& cell : r.patch_cells)
		{
			TASK_CHECK((cell.cell_mask & 0xf000u) == 0);
			TASK_CHECK(cell.cell_mask ==
				independent_mask(cell.i, cell.j, cell.k, blob_value, 0.f));
		}

		// The component stays in the one-cell shell around its negative point.
		double const* c = centers[pick];
		for (int row = 0; row < r.mesh.V.rows(); ++row)
		{
			for (int axis = 0; axis < 3; ++axis)
			{
				TASK_CHECK(r.mesh.V(row, axis) >= c[axis] - 0.75 - k_eps);
				TASK_CHECK(r.mesh.V(row, axis) <= c[axis] + 0.75 + k_eps);
			}
		}
	}
	return 0;
}

int topology_saddle_pairing()
{
	// Single cell, checkerboard in the xy plane, extruded along z. The z
	// faces carry four crossings; the saddle discriminant flips sign when
	// the positive/negative magnitudes swap.
	auto make_field = [](float positive, float negative) {
		return [positive, negative](int i, int j, int) {
			return ((i + j) % 2 == 0) ? positive : -negative;
		};
	};

	struct expectation_t
	{
		float positive, negative;
		int bottom_arc[2]; // the seed loop's z-low face arc, in cell edges
		double center_x;   // side of x = 0.5 the seed disk center falls on
	};
	// Q > 0 (positive corners dominate): negative-saddle pairing isolates
	// the negative corners s10, s01; the seed loop uses the bottom arc
	// (e0, e1) and bulges toward +x. Q < 0: positive-saddle pairing isolates
	// s00, s11; the seed loop's bottom arc is (e0, e3) and it bulges to -x.
	expectation_t const cases[2] = {
		{2.f, 1.f, {0, 1}, 5.0 / 6.0},
		{1.f, 2.f, {0, 3}, 1.0 / 6.0}};

	std::set<std::set<std::tuple<long long, long long, long long>>> observed_pairings;
	for (expectation_t const& tc : cases)
	{
		regular_grid_t const grid{0, 0, 0, 1, 1, 1, 1, 1, 1};
		auto const values = make_field(tc.positive, tc.negative);
		recording_field_t* rec = nullptr;
		auto const fn = wrap(grid, values, rec);
		auto const r = surface_component(fn, grid, grid_edge_t{0, 0, 0, 0}, 0.f, 100);

		TASK_CHECK(finite_mesh(r.mesh));
		// Only the seed loop's disk is returned: one four-node fan. With no
		// neighbor cell its face arcs are open (no capping): four ring edges
		// used once, four radial edges used twice.
		auto const usage = undirected_edge_usage(r.mesh);
		int boundary = 0;
		int interior = 0;
		for (auto const& kv : usage)
		{
			TASK_CHECK(kv.second == 1 || kv.second == 2);
			if (kv.second == 1)
				++boundary;
			else
				++interior;
		}
		TASK_CHECK(boundary == 4);
		TASK_CHECK(interior == 4);
		TASK_CHECK(r.mesh.V.rows() == 5); // 4 edge roots + 1 loop center
		TASK_CHECK(r.mesh.F.rows() == 4);

		// The fan center sits on the side dictated by the saddle decision.
		int const center_vertex = r.mesh.F(0, 0);
		TASK_CHECK(near(r.mesh.V(center_vertex, 0), tc.center_x));
		TASK_CHECK(near(r.mesh.V(center_vertex, 1), 0.1666666667));
		TASK_CHECK(near(r.mesh.V(center_vertex, 2), 0.5));

		// The seed loop has exactly one arc lying on the z-low face.
		auto const arcs = fan_arc_pairs(r.mesh);
		std::set<std::tuple<long long, long long, long long>> bottom_roots;
		for (auto const& arc : arcs)
		{
			if (!near(r.mesh.V(arc.first, 2), 0.0) ||
				!near(r.mesh.V(arc.second, 2), 0.0))
				continue;
			for (int endpoint = 0; endpoint < 2; ++endpoint)
			{
				int const v = endpoint == 0 ? arc.first : arc.second;
				bottom_roots.insert({
					std::llround(r.mesh.V(v, 0) * 1e6),
					std::llround(r.mesh.V(v, 1) * 1e6),
					std::llround(r.mesh.V(v, 2) * 1e6)});
			}
		}
		TASK_CHECK(bottom_roots.size() == 2);

		std::set<std::tuple<long long, long long, long long>> expected_roots;
		for (int endpoint = 0; endpoint < 2; ++endpoint)
		{
			Eigen::RowVector3d const p =
				root_on_unit_edge(tc.bottom_arc[endpoint], values, 0.f);
			int const rv = find_vertex(r.mesh, p.x(), p.y(), p.z());
			TASK_CHECK(rv >= 0);
			expected_roots.insert({
				std::llround(p.x() * 1e6),
				std::llround(p.y() * 1e6),
				std::llround(p.z() * 1e6)});
		}
		TASK_CHECK(bottom_roots == expected_roots);
		observed_pairings.insert(bottom_roots);
	}
	// Changing the amplitudes must change the actual pairing.
	TASK_CHECK(observed_pairings.size() == 2);
	return 0;
}

int topology_shared_face_arc()
{
	regular_grid_t const grid{0, 0, 0, 1, 1, 1, 4, 4, 4};
	recording_field_t* rec = nullptr;
	auto const fn = wrap(grid, blob_value, rec);
	auto const r = surface_component(fn, grid, grid_edge_t{0, 1, 1, 0}, 0.f, 1000);

	TASK_CHECK(no_duplicate_vertices(r.mesh));

	// The patch crosses the shared face x = 1 between cells (0,0,0) and
	// (1,0,0). Every edge intersection on that face is a single shared
	// vertex referenced by fans on both sides of the face.
	std::set<int> center_rows;
	for (int f = 0; f < r.mesh.F.rows(); ++f)
		center_rows.insert(r.mesh.F(f, 0));

	int shared = 0;
	for (int v = 0; v < r.mesh.V.rows(); ++v)
	{
		if (!near(r.mesh.V(v, 0), 1.0) || center_rows.count(v) != 0)
			continue;
		++shared;
		bool low_side = false;
		bool high_side = false;
		for (int f = 0; f < r.mesh.F.rows(); ++f)
		{
			bool const touches =
				r.mesh.F(f, 0) == v || r.mesh.F(f, 1) == v || r.mesh.F(f, 2) == v;
			if (!touches)
				continue;
			int const center = r.mesh.F(f, 0);
			if (r.mesh.V(center, 0) < 1.0)
				low_side = true;
			if (r.mesh.V(center, 0) > 1.0)
				high_side = true;
		}
		TASK_CHECK(low_side && high_side);

		// Opposite winding: the shared arc is traversed in both directions
		// by the two adjacent fans.
		bool forward = false;
		bool backward = false;
		for (int f = 0; f < r.mesh.F.rows(); ++f)
		{
			if (r.mesh.F(f, 1) == v)
			{
				int const other = r.mesh.F(f, 2);
				if (near(r.mesh.V(other, 0), 1.0))
					forward = true;
			}
			if (r.mesh.F(f, 2) == v)
			{
				int const other = r.mesh.F(f, 1);
				if (near(r.mesh.V(other, 0), 1.0))
					backward = true;
			}
		}
		TASK_CHECK(forward && backward);
	}
	TASK_CHECK(shared >= 2);
	return 0;
}

int topology_open_plane()
{
	// f = x - 0.5 crosses the x edges at the x = 0.5 layer; the sheet is
	// open on the y/z domain boundaries and must not be capped.
	regular_grid_t const grid{0, 0, 0, 1, 1, 1, 3, 3, 3};
	auto const fn = [](float x, float, float) { return x - 0.5f; };
	auto const r = surface_component(fn, grid, grid_edge_t{0, 1, 1, 0}, 0.f, 1000);

	TASK_CHECK(finite_mesh(r.mesh));
	// Nine cells, each with a four-node loop fan (the x-parallel local edges
	// are e0, e2, e4, e6), so 36 triangles.
	TASK_CHECK(r.mesh.F.rows() == 36);
	for (int v = 0; v < r.mesh.V.rows(); ++v)
		TASK_CHECK(near(r.mesh.V(v, 0), 0.5));

	auto const usage = undirected_edge_usage(r.mesh);
	int boundary_edges = 0;
	for (auto const& kv : usage)
	{
		TASK_CHECK(kv.second == 1 || kv.second == 2);
		if (kv.second == 1)
			++boundary_edges;
	}
	// Perimeter of a 3x3 quad sheet: 3 arcs on each of its four sides.
	TASK_CHECK(boundary_edges == 12);

	// All triangle normals point toward the positive x side.
	for (int f = 0; f < r.mesh.F.rows(); ++f)
	{
		auto const a = r.mesh.V.row(r.mesh.F(f, 0));
		auto const b = r.mesh.V.row(r.mesh.F(f, 1));
		auto const c = r.mesh.V.row(r.mesh.F(f, 2));
		auto const normal = (b - a).cross(c - a);
		TASK_CHECK(normal.x() > 0.0);
	}
	return 0;
}

// -------------------------------------------------------------- selection

int selection_seed_picks_one_patch()
{
	regular_grid_t const grid{0, 0, 0, 1, 1, 1, 4, 4, 4};
	recording_field_t* rec_a = nullptr;
	auto const fn_a = wrap(grid, blob_value, rec_a);
	auto const a = surface_component(fn_a, grid, grid_edge_t{0, 1, 1, 0}, 0.f, 1000);

	recording_field_t* rec_b = nullptr;
	auto const fn_b = wrap(grid, blob_value, rec_b);
	auto const b = surface_component(fn_b, grid, grid_edge_t{1, 2, 2, 0}, 0.f, 1000);

	TASK_CHECK(a.mesh.V.rows() == b.mesh.V.rows());
	TASK_CHECK(a.mesh.F.rows() == b.mesh.F.rows());

	// Both patches decode the shared cell (1,1,1) ...
	bool shared_cell_a = false;
	bool shared_cell_b = false;
	for (auto const& c : a.patch_cells)
		if (c.i == 1 && c.j == 1 && c.k == 1)
			shared_cell_a = true;
	for (auto const& c : b.patch_cells)
		if (c.i == 1 && c.j == 1 && c.k == 1)
			shared_cell_b = true;
	TASK_CHECK(shared_cell_a && shared_cell_b);

	// ... yet share no vertex, i.e. the shared cell never bridges the loops.
	for (int va = 0; va < a.mesh.V.rows(); ++va)
		for (int vb = 0; vb < b.mesh.V.rows(); ++vb)
			TASK_CHECK(!(near(a.mesh.V(va, 0), b.mesh.V(vb, 0)) &&
						near(a.mesh.V(va, 1), b.mesh.V(vb, 1)) &&
						near(a.mesh.V(va, 2), b.mesh.V(vb, 2))));

	// The first patch never reaches the second blob's shell coordinates.
	for (auto const& cell : a.patch_cells)
		TASK_CHECK(!(cell.i == 2 && cell.j == 2 && cell.k == 2));
	return 0;
}

int selection_mask_attribution()
{
	regular_grid_t const grid{0, 0, 0, 1, 1, 1, 4, 4, 4};
	recording_field_t* rec = nullptr;
	auto const fn = wrap(grid, blob_value, rec);
	auto const r = surface_component(fn, grid, grid_edge_t{0, 1, 1, 0}, 0.f, 1000);

	// Seed cell is (0,0,0); the seed x edge is local edge 6 there
	// (corners 7 -> 6, global lower endpoint (0,1,1)).
	bool seed_cell_seen = false;
	for (auto const& cell : r.patch_cells)
	{
		TASK_CHECK(cell.cell_mask ==
			independent_mask(cell.i, cell.j, cell.k, blob_value, 0.f));
		if (cell.i == 0 && cell.j == 0 && cell.k == 0)
		{
			seed_cell_seen = true;
			TASK_CHECK((cell.cell_mask & (1u << 6)) != 0);
			// The three cell edges incident to the negative corner cross.
			TASK_CHECK(__builtin_popcount(cell.cell_mask) >= 3);
		}
	}
	TASK_CHECK(seed_cell_seen);

	// The mask recorded for the shared cell is identical for both queries.
	recording_field_t* rec2 = nullptr;
	auto const fn2 = wrap(grid, blob_value, rec2);
	auto const r2 = surface_component(fn2, grid, grid_edge_t{1, 2, 2, 0}, 0.f, 1000);
	std::uint16_t shared_mask_a = 0;
	std::uint16_t shared_mask_b = 0;
	for (auto const& c : r.patch_cells)
		if (c.i == 1 && c.j == 1 && c.k == 1)
			shared_mask_a = c.cell_mask;
	for (auto const& c : r2.patch_cells)
		if (c.i == 1 && c.j == 1 && c.k == 1)
			shared_mask_b = c.cell_mask;
	TASK_CHECK(shared_mask_a == shared_mask_b);
	TASK_CHECK(shared_mask_a == independent_mask(1, 1, 1, blob_value, 0.f));
	return 0;
}

int selection_linear_root()
{
	// Values chosen so the linear root sits at t = 0.25 of the seed edge.
	// Endpoint values -1 and +3: t = (0 - (-1)) / (3 - (-1)) = 0.25, and on
	// a spacing-2 x edge the world root is at x = 0.25 * 2 = 0.5.
	regular_grid_t const grid{0, 0, 0, 2, 2, 2, 2, 2, 2};
	// Seed integer edge (0,2,2), axis 0 has world endpoints (0,4,4) and
	// (2,4,4). Give the lower endpoint -1 and everything else +3.
	auto const fn = [](float x, float y, float z) {
		if (x == 0.f && y == 4.f && z == 4.f)
			return -1.f;
		return 3.f;
	};
	auto const r = surface_component(fn, grid, grid_edge_t{0, 2, 2, 0}, 0.f, 100);

	int const root = find_vertex(r.mesh, 0.5, 4.0, 4.0);
	TASK_CHECK(root >= 0);
	// Linear root on a spacing-2 x edge at t=0.25.
	TASK_CHECK(near(r.mesh.V(root, 0), 0.5));
	TASK_CHECK(near(r.mesh.V(root, 1), 4.0));
	TASK_CHECK(near(r.mesh.V(root, 2), 4.0));
	return 0;
}

int selection_directed_orientation()
{
	regular_grid_t const grid{0, 0, 0, 1, 1, 1, 4, 4, 4};
	recording_field_t* rec = nullptr;
	auto const fn = wrap(grid, blob_value, rec);
	auto const r = surface_component(fn, grid, grid_edge_t{0, 1, 1, 0}, 0.f, 1000);

	// Every triangle normal must point away from the enclosed negative
	// sample (1,1,1), i.e. from the negative side toward the positive side.
	for (int f = 0; f < r.mesh.F.rows(); ++f)
	{
		auto const a = r.mesh.V.row(r.mesh.F(f, 0));
		auto const b = r.mesh.V.row(r.mesh.F(f, 1));
		auto const c = r.mesh.V.row(r.mesh.F(f, 2));
		auto const normal = (b - a).cross(c - a);
		Eigen::RowVector3d const away =
			Eigen::RowVector3d(a.x(), a.y(), a.z()) - Eigen::RowVector3d(1, 1, 1);
		TASK_CHECK(normal.dot(away) > 0.0);
	}
	return 0;
}

// ------------------------------------------------------------------- lazy

int lazy_large_domain_workset()
{
	constexpr std::size_t n = 32;
	regular_grid_t const grid{0, 0, 0, 1, 1, 1, n, n, n};
	// Two blobs deep inside the volume; the query only touches the shell of
	// the first one and never scans the rest of the domain.
	auto const values = make_blob({16, 16, 16}, {17, 17, 17});
	recording_field_t* rec = nullptr;
	auto const fn = wrap(grid, values, rec);
	auto const r = surface_component(fn, grid, grid_edge_t{15, 16, 16, 0}, 0.f, 1000);

	TASK_CHECK(r.decoded_cell_count == 8);
	TASK_CHECK(r.callback_count == 27);
	TASK_CHECK(rec->sampled.size() == 27);

	// Every sampled point belongs to the 3x3x3 corner block of the eight
	// reached cells; nothing outside the working set is read.
	for (auto const& point : rec->sampled)
	{
		int const i = std::get<0>(point);
		int const j = std::get<1>(point);
		int const k = std::get<2>(point);
		TASK_CHECK(i >= 15 && i <= 17);
		TASK_CHECK(j >= 15 && j <= 17);
		TASK_CHECK(k >= 15 && k <= 17);
	}
	// The work set is tiny relative to the whole volume.
	TASK_CHECK(r.callback_count * 100u < (n + 1) * (n + 1) * (n + 1));

	// World coordinates passed to the callback follow origin+index*spacing.
	for (auto const& w : rec->world_args)
	{
		TASK_CHECK(std::abs(w.x() - std::lround(w.x())) < 1e-6f);
		TASK_CHECK(std::abs(w.y() - std::lround(w.y())) < 1e-6f);
		TASK_CHECK(std::abs(w.z() - std::lround(w.z())) < 1e-6f);
	}
	return 0;
}

int lazy_sampling_cached_once()
{
	regular_grid_t const grid{0, 0, 0, 1, 1, 1, 4, 4, 4};
	recording_field_t* rec = nullptr;
	auto const fn = wrap(grid, blob_value, rec);
	auto const r = surface_component(fn, grid, grid_edge_t{0, 1, 1, 0}, 0.f, 1000);

	std::set<std::tuple<int, int, int>> unique(rec->sampled.begin(), rec->sampled.end());
	TASK_CHECK(unique.size() == rec->sampled.size());
	TASK_CHECK(r.callback_count == unique.size());
	TASK_CHECK(r.callback_count == 27);
	return 0;
}

bool results_equal(surface_component_result_t const& a, surface_component_result_t const& b)
{
	if (a.mesh.V.rows() != b.mesh.V.rows() || a.mesh.F.rows() != b.mesh.F.rows())
		return false;
	for (int r = 0; r < a.mesh.V.rows(); ++r)
		for (int c = 0; c < 3; ++c)
			if (!near(a.mesh.V(r, c), b.mesh.V(r, c)))
				return false;
	for (int r = 0; r < a.mesh.F.rows(); ++r)
		for (int c = 0; c < 3; ++c)
			if (a.mesh.F(r, c) != b.mesh.F(r, c))
				return false;
	if (a.patch_cells.size() != b.patch_cells.size() ||
		a.decoded_cell_count != b.decoded_cell_count ||
		a.callback_count != b.callback_count)
		return false;
	for (std::size_t i = 0; i < a.patch_cells.size(); ++i)
		if (std::tie(a.patch_cells[i].i, a.patch_cells[i].j, a.patch_cells[i].k,
					 a.patch_cells[i].cell_mask) !=
			std::tie(b.patch_cells[i].i, b.patch_cells[i].j, b.patch_cells[i].k,
					 b.patch_cells[i].cell_mask))
			return false;
	return true;
}

int lazy_budget_and_independence()
{
	regular_grid_t const grid{0, 0, 0, 1, 1, 1, 4, 4, 4};

	// A failing, budget-exhausted query must not poison a later query and
	// must never return a partial mesh.
	recording_field_t* rec_fail = nullptr;
	auto const fn_fail = wrap(grid, blob_value, rec_fail);
	bool threw = false;
	try
	{
		surface_component(fn_fail, grid, grid_edge_t{0, 1, 1, 0}, 0.f, 7);
	}
	catch (std::runtime_error const& e)
	{
		threw = true;
		TASK_CHECK(std::string(e.what()).find("budget") != std::string::npos);
	}
	TASK_CHECK(threw);

	recording_field_t* rec_a = nullptr;
	auto const fn_a = wrap(grid, blob_value, rec_a);
	auto const a = surface_component(fn_a, grid, grid_edge_t{0, 1, 1, 0}, 0.f, 8);
	TASK_CHECK(a.decoded_cell_count == 8);

	recording_field_t* rec_b = nullptr;
	auto const fn_b = wrap(grid, blob_value, rec_b);
	auto const b = surface_component(fn_b, grid, grid_edge_t{0, 1, 1, 0}, 0.f, 1000);
	TASK_CHECK(results_equal(a, b));

	// Two independent queries own independent arrays.
	TASK_CHECK(a.mesh.V.data() != b.mesh.V.data());
	TASK_CHECK(a.patch_cells.data() != b.patch_cells.data());
	return 0;
}

int lazy_invalid_inputs()
{
	regular_grid_t const grid{0, 0, 0, 1, 1, 1, 4, 4, 4};
	auto const fn = [](float x, float y, float z) { return blob_value(int(x), int(y), int(z)); };

	auto expect_invalid = [&](grid_edge_t seed, float iso, std::size_t budget,
							  regular_grid_t const& g) {
		try
		{
			surface_component(fn, g, seed, iso, budget);
			return false;
		}
		catch (std::invalid_argument const&)
		{
			return true;
		}
	};

	TASK_CHECK(expect_invalid({4, 0, 0, 0}, 0.f, 1000, grid)); // outside along edge axis
	TASK_CHECK(expect_invalid({0, 0, 0, 0}, 0.f, 1000, grid)); // same sign endpoints
	TASK_CHECK(expect_invalid({0, 1, 1, 3}, 0.f, 1000, grid)); // bad axis
	TASK_CHECK(expect_invalid({0, 1, 1, 0}, 0.f, 0, grid));    // zero budget
	TASK_CHECK(expect_invalid({0, 1, 1, 0},
		std::numeric_limits<float>::quiet_NaN(), 1000, grid)); // non-finite iso

	regular_grid_t zero_spacing = grid;
	zero_spacing.dx = 0.f;
	TASK_CHECK(expect_invalid({0, 1, 1, 0}, 0.f, 1000, zero_spacing));
	regular_grid_t const zero_cells{0, 0, 0, 1, 1, 1, 0, 4, 4};
	TASK_CHECK(expect_invalid({0, 1, 1, 0}, 0.f, 1000, zero_cells));

	// Sample equal to the isovalue, reported with its grid coordinates.
	auto const zero_field = [](float, float, float) { return 0.f; };
	try
	{
		surface_component(zero_field, grid, grid_edge_t{0, 1, 1, 0}, 0.f, 1000);
		TASK_CHECK(false);
	}
	catch (std::invalid_argument const& e)
	{
		std::string const message = e.what();
		TASK_CHECK(message.find("equals the isovalue") != std::string::npos);
		TASK_CHECK(message.find("(0, 1, 1)") != std::string::npos);
	}

	// Non-finite sample.
	auto const nan_field = [](float x, float, float) {
		return x == 0.f ? std::numeric_limits<float>::quiet_NaN() : 1.f;
	};
	try
	{
		surface_component(nan_field, grid, grid_edge_t{0, 1, 1, 0}, 0.f, 1000);
		TASK_CHECK(false);
	}
	catch (std::invalid_argument const& e)
	{
		TASK_CHECK(std::string(e.what()).find("non-finite") != std::string::npos);
	}

	// Exactly degenerate saddle (Q = 0): equal-magnitude checkerboard. Only
	// the two z faces carry four crossings; the z-low face is evaluated first
	// and the message identifies its anchor grid point and fixed axis.
	regular_grid_t const single{0, 0, 0, 1, 1, 1, 1, 1, 1};
	auto const checker = [](int i, int j, int) {
		return ((i + j) % 2 == 0) ? 1.f : -1.f;
	};
	recording_field_t* rec = nullptr;
	auto const checker_fn = wrap(single, checker, rec);
	try
	{
		surface_component(checker_fn, single, grid_edge_t{0, 0, 0, 0}, 0.f, 100);
		TASK_CHECK(false);
	}
	catch (std::invalid_argument const& e)
	{
		std::string const message = e.what();
		TASK_CHECK(message.find("saddle") != std::string::npos);
		TASK_CHECK(message.find("(0, 0, 0)") != std::string::npos);
		TASK_CHECK(message.find("axis 2") != std::string::npos);
	}
	return 0;
}

// ----------------------------------------------------------------- compat

int compat_non_unit_transform()
{
	regular_grid_t const unit{0, 0, 0, 1, 1, 1, 4, 4, 4};
	recording_field_t* rec_unit = nullptr;
	auto const fn_unit = wrap(unit, blob_value, rec_unit);
	auto const reference = surface_component(fn_unit, unit, grid_edge_t{0, 1, 1, 0}, 0.f, 1000);

	regular_grid_t const shaped{10.f, -20.f, 30.f, 0.5f, 2.f, 0.25f, 4, 4, 4};
	recording_field_t* rec = nullptr;
	auto const fn = wrap(shaped, blob_value, rec);
	auto const mapped = surface_component(fn, shaped, grid_edge_t{0, 1, 1, 0}, 0.f, 1000);

	TASK_CHECK(mapped.mesh.V.rows() == reference.mesh.V.rows());
	TASK_CHECK(mapped.mesh.F.rows() == reference.mesh.F.rows());
	TASK_CHECK(mapped.callback_count == reference.callback_count);

	for (int row = 0; row < reference.mesh.V.rows(); ++row)
	{
		double const wx = 10.0 + 0.5 * reference.mesh.V(row, 0);
		double const wy = -20.0 + 2.0 * reference.mesh.V(row, 1);
		double const wz = 30.0 + 0.25 * reference.mesh.V(row, 2);
		TASK_CHECK(find_vertex(mapped.mesh, wx, wy, wz) >= 0);
	}

	// The callback really received world-space origin + index * spacing.
	std::set<std::tuple<int, int, int>> seen;
	for (std::size_t q = 0; q < rec->sampled.size(); ++q)
	{
		auto const idx = rec->sampled[q];
		auto const w = rec->world_args[q];
		TASK_CHECK(near(w.x(), 10.0 + 0.5 * std::get<0>(idx)));
		TASK_CHECK(near(w.y(), -20.0 + 2.0 * std::get<1>(idx)));
		TASK_CHECK(near(w.z(), 30.0 + 0.25 * std::get<2>(idx)));
		seen.insert(idx);
	}
	TASK_CHECK(seen.size() == 27);
	return 0;
}

int compat_sign_inversion()
{
	regular_grid_t const grid{0, 0, 0, 1, 1, 1, 4, 4, 4};
	recording_field_t* rec_pos = nullptr;
	auto const fn_pos = wrap(grid, blob_value, rec_pos);
	auto const positive =
		surface_component(fn_pos, grid, grid_edge_t{0, 1, 1, 0}, 0.f, 1000);

	auto const inverted = [](int i, int j, int k) { return -blob_value(i, j, k); };
	recording_field_t* rec_neg = nullptr;
	auto const fn_neg = wrap(grid, inverted, rec_neg);
	auto const flipped =
		surface_component(fn_neg, grid, grid_edge_t{0, 1, 1, 0}, 0.f, 1000);

	TASK_CHECK(flipped.mesh.V.rows() == positive.mesh.V.rows());
	TASK_CHECK(flipped.mesh.F.rows() == positive.mesh.F.rows());

	// Same vertex positions as an unordered set.
	std::set<std::tuple<long long, long long, long long>> positions;
	for (int r = 0; r < positive.mesh.V.rows(); ++r)
	{
		positions.insert({
			std::llround(positive.mesh.V(r, 0) * 1e6),
			std::llround(positive.mesh.V(r, 1) * 1e6),
			std::llround(positive.mesh.V(r, 2) * 1e6)});
	}
	for (int r = 0; r < flipped.mesh.V.rows(); ++r)
	{
		std::tuple<long long, long long, long long> const key{
			std::llround(flipped.mesh.V(r, 0) * 1e6),
			std::llround(flipped.mesh.V(r, 1) * 1e6),
			std::llround(flipped.mesh.V(r, 2) * 1e6)};
		TASK_CHECK(positions.count(key) == 1);
	}

	// Geometry must match triangle-by-triangle: the same triangle centroid
	// appears in both meshes, but with a reversed normal.
	std::map<std::tuple<long long, long long, long long>, Eigen::RowVector3d> normals;
	for (int f = 0; f < positive.mesh.F.rows(); ++f)
	{
		auto const a = positive.mesh.V.row(positive.mesh.F(f, 0));
		auto const b = positive.mesh.V.row(positive.mesh.F(f, 1));
		auto const c = positive.mesh.V.row(positive.mesh.F(f, 2));
		auto const center = ((a + b + c) / 3.0).eval();
		std::tuple<long long, long long, long long> const key{
			std::llround(center.x() * 1e6),
			std::llround(center.y() * 1e6),
			std::llround(center.z() * 1e6)};
		normals.emplace(key, (b - a).cross(c - a));
	}
	int matched = 0;
	for (int f = 0; f < flipped.mesh.F.rows(); ++f)
	{
		auto const a = flipped.mesh.V.row(flipped.mesh.F(f, 0));
		auto const b = flipped.mesh.V.row(flipped.mesh.F(f, 1));
		auto const c = flipped.mesh.V.row(flipped.mesh.F(f, 2));
		auto const center = ((a + b + c) / 3.0).eval();
		std::tuple<long long, long long, long long> const key{
			std::llround(center.x() * 1e6),
			std::llround(center.y() * 1e6),
			std::llround(center.z() * 1e6)};
		auto const found = normals.find(key);
		TASK_CHECK(found != normals.end());
		auto const flipped_normal = (b - a).cross(c - a);
		TASK_CHECK(found->second.dot(flipped_normal) < 0.0);
		++matched;
	}
	TASK_CHECK(matched == positive.mesh.F.rows());
	return 0;
}

int compat_upstream_entries()
{
	regular_grid_t const grid{-2, -2, -2, 0.5f, 0.5f, 0.5f, 8, 8, 8};
	auto const sphere = [](float x, float y, float z) {
		return x * x + y * y + z * z - 1.21f;
	};

	auto const full = surface_nets(sphere, grid, 0.f);
	auto const parallel = par_surface_nets(sphere, grid, 0.f);
	auto const hinted = surface_nets(sphere, grid, point_t{0.f, 0.f, 0.f}, 0.f, 4096);

	TASK_CHECK(finite_mesh(full));
	TASK_CHECK(finite_mesh(parallel));
	TASK_CHECK(finite_mesh(hinted));
	TASK_CHECK(full.V.rows() > 0 && full.F.rows() > 0);
	TASK_CHECK(parallel.V.rows() == full.V.rows());
	TASK_CHECK(hinted.V.rows() > 0 && hinted.F.rows() > 0);
	return 0;
}

} // namespace

const struct task_case task_cases[] = {
	{"topology", "dual_blob_closed", topology_dual_blob_closed},
	{"topology", "saddle_pairing_flip", topology_saddle_pairing},
	{"topology", "shared_face_arc_winding", topology_shared_face_arc},
	{"topology", "open_plane_no_cap", topology_open_plane},
	{"selection", "seed_picks_one_patch", selection_seed_picks_one_patch},
	{"selection", "mask_attribution", selection_mask_attribution},
	{"selection", "linear_root_position", selection_linear_root},
	{"selection", "directed_face_orientation", selection_directed_orientation},
	{"lazy", "large_domain_workset", lazy_large_domain_workset},
	{"lazy", "sampling_cached_once", lazy_sampling_cached_once},
	{"lazy", "budget_and_independence", lazy_budget_and_independence},
	{"lazy", "invalid_inputs", lazy_invalid_inputs},
	{"compat", "non_unit_grid_transform", compat_non_unit_transform},
	{"compat", "global_sign_inversion", compat_sign_inversion},
	{"compat", "upstream_entry_points", compat_upstream_entries},
};

const std::size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
