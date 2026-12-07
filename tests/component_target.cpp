#include "task_support/check.h"
#include "surface_component.h"
#include "surface_nets.h"

#include <Eigen/Dense>

#include <array>
#include <cmath>
#include <cstdio>
#include <functional>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace tp {

using field_t = std::function<float(float, float, float)>;

std::array<int, 3> constexpr kCornerLocal[8] = {
	{{0, 0, 0}}, {{1, 0, 0}}, {{1, 1, 0}}, {{0, 1, 0}},
	{{0, 0, 1}}, {{1, 0, 1}}, {{1, 1, 1}}, {{0, 1, 1}}};

std::uint8_t constexpr kEdges[12][2] = {
	{0u, 1u}, {1u, 2u}, {2u, 3u}, {3u, 0u},
	{4u, 5u}, {5u, 6u}, {6u, 7u}, {7u, 4u},
	{0u, 4u}, {1u, 5u}, {2u, 6u}, {3u, 7u}};

// Faces in the global (u/v) convention used by the implementation.
struct face_ref_t
{
	char const* name;
	std::size_t c00, c10, c11, c01;
};
// x-lower (u=y,v=z), x-upper, y-lower (u=x,v=z), y-upper, z-lower, z-upper
face_ref_t constexpr kFaces[6] = {
	{"x-", 0u, 3u, 7u, 4u}, {"x+", 1u, 2u, 6u, 5u},
	{"y-", 0u, 1u, 5u, 4u}, {"y+", 3u, 2u, 6u, 7u},
	{"z-", 0u, 1u, 2u, 3u}, {"z+", 4u, 5u, 6u, 7u}};

// --------------------------------------------------------------- mesh stats

struct stats_t
{
	std::size_t unique_edges = 0;
	std::size_t boundary_edges = 0;
	bool indices_ok = true;
	bool finite_ok = true;
	bool at_most_two = true;
	bool closed_oriented = true;
};

stats_t mesh_stats(common::igl_triangle_mesh const& m, bool closed)
{
	stats_t s;
	std::map<std::pair<int, int>, std::pair<int, int>> uses;
	for (int r = 0; r < m.F.rows(); ++r)
	{
		std::array<int, 3> const t{m.F(r, 0), m.F(r, 1), m.F(r, 2)};
		for (int c = 0; c < 3; ++c)
			if (t[c] < 0 || t[c] >= m.V.rows()) { s.indices_ok = false; }
		if (s.indices_ok)
			for (int c = 0; c < 3; ++c)
				for (int d = 0; d < 3; ++d)
					if (!std::isfinite(m.V(t[c], d))) s.finite_ok = false;
		for (int c = 0; c < 3; ++c)
		{
			int const a = t[c], b = t[(c + 1) % 3];
			std::pair<int, int>& u = uses[std::minmax(a, b)];
			if (a < b) ++u.first; else ++u.second;
		}
	}
	s.unique_edges = uses.size();
	for (auto const& kv : uses)
	{
		int const total = kv.second.first + kv.second.second;
		if (total > 2) s.at_most_two = false;
		if (closed)
		{
			if (total != 2 || kv.second.first != 1 || kv.second.second != 1)
				s.closed_oriented = false;
		}
		else if (total == 1)
			++s.boundary_edges;
		else if (total != 2 || kv.second.first != 1 || kv.second.second != 1)
			s.closed_oriented = false;
	}
	return s;
}

long long euler(common::igl_triangle_mesh const& m)
{
	stats_t const s = mesh_stats(m, false);
	return static_cast<long long>(m.V.rows()) -
	       static_cast<long long>(s.unique_edges) +
	       static_cast<long long>(m.F.rows());
}

int find_vertex(common::igl_triangle_mesh const& m, std::array<double, 3> const& p,
                double tol = 1e-4)
{
	for (int r = 0; r < m.V.rows(); ++r)
	{
		double d = 0;
		for (int i = 0; i < 3; ++i) d += (m.V(r, i) - p[i]) * (m.V(r, i) - p[i]);
		if (d <= tol * tol) return r;
	}
	return -1;
}

std::vector<int> third_vertices(common::igl_triangle_mesh const& m, int a, int b)
{
	std::vector<int> out;
	for (int r = 0; r < m.F.rows(); ++r)
	{
		std::array<int, 3> const t{m.F(r, 0), m.F(r, 1), m.F(r, 2)};
		for (int c = 0; c < 3; ++c)
		{
			int const u = t[c], v = t[(c + 1) % 3];
			if ((u == a && v == b) || (u == b && v == a))
			{
				out.push_back(t[(c + 2) % 3]);
				break;
			}
		}
	}
	return out;
}

bool edge_exists(common::igl_triangle_mesh const& m, int a, int b)
{
	return !third_vertices(m, a, b).empty();
}

std::vector<std::array<double, 3>> vertex_set(common::igl_triangle_mesh const& m)
{
	std::vector<std::array<double, 3>> out;
	for (int r = 0; r < m.V.rows(); ++r)
		out.push_back({m.V(r, 0), m.V(r, 1), m.V(r, 2)});
	return out;
}

bool set_equal(std::vector<std::array<double, 3>> const& a,
               std::vector<std::array<double, 3>> const& b, double tol = 1e-4)
{
	auto near = [tol](std::array<double, 3> const& p, std::array<double, 3> const& q) {
		double d = 0;
		for (int i = 0; i < 3; ++i) d += (p[i] - q[i]) * (p[i] - q[i]);
		return d <= tol * tol;
	};
	for (auto const& p : a)
	{
		bool found = false;
		for (auto const& q : b) if (near(p, q)) { found = true; break; }
		if (!found) return false;
	}
	for (auto const& q : b)
	{
		bool found = false;
		for (auto const& p : a) if (near(p, q)) { found = true; break; }
		if (!found) return false;
	}
	return true;
}

// --------------------------------------------------------- reference values

std::uint16_t expected_mask(field_t const& f, isosurface::regular_grid_t const& g,
                            long long i, long long j, long long k, float iso = 0.f)
{
	std::uint16_t mask = 0;
	for (std::size_t e = 0; e < 12; ++e)
	{
		float vals[2];
		for (int end = 0; end < 2; ++end)
		{
			std::size_t const c = kEdges[e][end];
			long long const p[3] = {i + kCornerLocal[c][0], j + kCornerLocal[c][1],
			                        k + kCornerLocal[c][2]};
			vals[end] = f(g.x + static_cast<float>(p[0]) * g.dx,
			                      g.y + static_cast<float>(p[1]) * g.dy,
			                      g.z + static_cast<float>(p[2]) * g.dz);
		}
		if ((vals[0] >= iso) != (vals[1] >= iso))
			mask |= static_cast<std::uint16_t>(1u << e);
	}
	return mask;
}

bool reference_root(field_t const& f, isosurface::regular_grid_t const& g,
                    long long x, long long y, long long z, int axis,
                    float iso, std::array<double, 3>& out)
{
	long long p[3] = {x, y, z};
	float vals[2];
	for (int end = 0; end < 2; ++end)
	{
		long long c[3] = {p[0], p[1], p[2]};
		if (end) ++c[axis];
		vals[end] = f(g.x + static_cast<float>(c[0]) * g.dx,
		                      g.y + static_cast<float>(c[1]) * g.dy,
		                      g.z + static_cast<float>(c[2]) * g.dz);
	}
	if ((vals[0] >= iso) == (vals[1] >= iso)) return false;
	double const t = (static_cast<double>(iso) - vals[0]) /
	                 (static_cast<double>(vals[1]) - vals[0]);
	for (int a = 0; a < 3; ++a)
	{
		double const orig = a == 0 ? g.x : (a == 1 ? g.y : g.z);
		double const step = a == 0 ? g.dx : (a == 1 ? g.dy : g.dz);
		out[a] = orig + (static_cast<double>(p[a]) + (a == axis ? t : 0.0)) * step;
	}
	return true;
}

isosurface::grid_edge_t edge(long long x, long long y, long long z, int axis)
{
	return isosurface::grid_edge_t{x, y, z, axis};
}

// ------------------------------------------------------------- example field

float example_field(float x, float y, float z)
{
	long long const i = std::llround(x);
	long long const j = std::llround(y);
	long long const k = std::llround(z);
	if ((i == 1 && j == 1 && k == 1) || (i == 2 && j == 2 && k == 2)) return -1.f;
	return 3.f;
}

isosurface::regular_grid_t example_grid()
{
	return isosurface::regular_grid_t{0.f, 0.f, 0.f, 1.f, 1.f, 1.f, 4u, 4u, 4u};
}

field_t grid_mapped_islands(isosurface::regular_grid_t const& g)
{
	return [g](float x, float y, float z) {
		long long const i = std::llround((x - g.x) / g.dx);
		long long const j = std::llround((y - g.y) / g.dy);
		long long const k = std::llround((z - g.z) / g.dz);
		if ((i == 1 && j == 1 && k == 1) || (i == 2 && j == 2 && k == 2)) return -1.f;
		return 3.f;
	};
}

// Sign pattern on a unit lattice: A at points with x+y even, -B otherwise.
// Cell (0,0,0) has four crossings on every z-parallel face pair? No: x/y
// faces of the cell show a saddle, z faces show two crossings.
field_t checker_field(float a, float b)
{
	return [a, b](float x, float y, float) {
		long long const i = std::llround(x);
		long long const j = std::llround(y);
		return (i + j) % 2 == 0 ? a : -b;
	};
}

// Cell (0,0,0) corner value under checker_field: (0,0)=A,(1,0)=-B,(1,1)=A,(0,1)=-B.
double checker_corner(float a, float b, std::size_t c)
{
	int const x = kCornerLocal[c][0];
	int const y = kCornerLocal[c][1];
	return ((x + y) % 2 == 0) ? a : -b;
}

// Root of cube edge `e` in cell (0,0,0) for the checker field, world coords
// (cell origin at the lattice origin, unit spacing).
std::array<double, 3> checker_root(std::size_t e, float a, float b)
{
	std::array<int, 3> const p0 = kCornerLocal[kEdges[e][0]];
	std::array<int, 3> const p1 = kCornerLocal[kEdges[e][1]];
	double const s0 = checker_corner(a, b, kEdges[e][0]);
	double const s1 = checker_corner(a, b, kEdges[e][1]);
	double const t = (0.0 - s0) / (s1 - s0);
	std::array<double, 3> out;
	for (int d = 0; d < 3; ++d) out[d] = p0[d] + t * (p1[d] - p0[d]);
	return out;
}

// Expected number of loop roots / triangles of a loop built from a cell's
// face pairings.  (helper for reasoning, tests hard-code the values)
bool face_has_four_crossings(float a, float b, int face, double& Q)
{
	face_ref_t const& fd = kFaces[face];
	double const s00 = checker_corner(a, b, fd.c00);
	double const s10 = checker_corner(a, b, fd.c10);
	double const s11 = checker_corner(a, b, fd.c11);
	double const s01 = checker_corner(a, b, fd.c01);
	// Four crossings means every face-boundary edge is sign-changing.
	int const n = int((s00 >= 0) != (s10 >= 0)) + int((s10 >= 0) != (s11 >= 0)) +
	              int((s11 >= 0) != (s01 >= 0)) + int((s01 >= 0) != (s00 >= 0));
	if (n != 4) { Q = 0; return false; }
	double const m = std::max({std::abs(s00), std::abs(s10), std::abs(s11), std::abs(s01)});
	Q = (s00 * s11 - s10 * s01) / (m * m);
	return true;
}

// Mask of two crossing cube edges: the expected mask of cell (0,0,0).
std::uint16_t checker_mask(float a, float b)
{
	std::uint16_t m = 0;
	for (std::size_t e = 0; e < 12; ++e)
	{
		double const s0 = checker_corner(a, b, kEdges[e][0]);
		double const s1 = checker_corner(a, b, kEdges[e][1]);
		if ((s0 >= 0) != (s1 >= 0)) m |= static_cast<std::uint16_t>(1u << e);
	}
	return m;
}




// ============================================================== topology

static int topology_example_sheets(void)
{
	using namespace tp;
	field_t f = example_field;
	isosurface::regular_grid_t g = example_grid();
	isosurface::grid_edge_t const seed1 = edge(0, 1, 1, 0);
	isosurface::grid_edge_t const seed2 = edge(1, 2, 2, 0);

	auto r1 = isosurface::surface_component(f, g, seed1, 0.f, 64u);
	auto r2 = isosurface::surface_component(f, g, seed2, 0.f, 64u);

	stats_t const s1 = mesh_stats(r1.mesh, false);
	stats_t const s2 = mesh_stats(r2.mesh, false);
	TASK_CHECK(s1.indices_ok && s1.finite_ok && s1.at_most_two && s1.closed_oriented);
	TASK_CHECK(s2.indices_ok && s2.finite_ok && s2.at_most_two && s2.closed_oriented);
	TASK_CHECK(s1.boundary_edges == 0u && s2.boundary_edges == 0u);

	TASK_CHECK(r1.mesh.V.rows() == 14);
	TASK_CHECK(r1.mesh.F.rows() == 24);
	TASK_CHECK(euler(r1.mesh) == 2);
	TASK_CHECK(r2.mesh.V.rows() == 14);
	TASK_CHECK(r2.mesh.F.rows() == 24);
	TASK_CHECK(euler(r2.mesh) == 2);

	// The roots of each sheet are the six lattice edges around its negative
	// lattice point; only the three leaving the smaller endpoint are checked.
	struct root_case { long long x, y, z; int axis; };
	root_case const roots1[2] = {{1, 1, 1, 0}, {1, 1, 1, 1}};
	root_case const roots2[2] = {{2, 2, 2, 0}, {2, 2, 2, 1}};
	for (auto const& rc : roots1)
	{
		std::array<double, 3> p;
		TASK_CHECK(reference_root(f, g, rc.x, rc.y, rc.z, rc.axis, 0.f, p));
		TASK_CHECK(find_vertex(r1.mesh, p) >= 0);
	}
	for (auto const& rc : roots2)
	{
		std::array<double, 3> p;
		TASK_CHECK(reference_root(f, g, rc.x, rc.y, rc.z, rc.axis, 0.f, p));
		TASK_CHECK(find_vertex(r2.mesh, p) >= 0);
	}

	// The two sheets share the cell (1,1,1) yet no vertex coordinate.
	TASK_CHECK(!set_equal(vertex_set(r1.mesh), vertex_set(r2.mesh)));
	for (int r = 0; r < r1.mesh.V.rows(); ++r)
	{
		for (int d = 0; d < 3; ++d)
			TASK_CHECK(r1.mesh.V(r, d) >= -1e-5 && r1.mesh.V(r, d) <= 2.0 + 1e-5);
		TASK_CHECK(std::abs(r1.mesh.V(r, 0) - 2.f) > 1e-4 || std::abs(r1.mesh.V(r, 1) - 2.f) > 1e-4);
	}
	for (int r = 0; r < r2.mesh.V.rows(); ++r)
		for (int d = 0; d < 3; ++d)
			TASK_CHECK(r2.mesh.V(r, d) >= 1.0 - 1e-5 && r2.mesh.V(r, d) <= 3.0 + 1e-5);

	// Patch bookkeeping: eight cells per sheet, 27 corner samples once.
	TASK_CHECK(r1.patches.size() == 8u);
	TASK_CHECK(r2.patches.size() == 8u);
	TASK_CHECK(r1.decoded_cells == 8u);
	TASK_CHECK(r2.decoded_cells == 8u);
	TASK_CHECK(r1.callback_calls == 27u);
	TASK_CHECK(r2.callback_calls == 27u);

	for (auto const& p : r1.patches)
		TASK_CHECK(p.crossing_mask ==
		           expected_mask(f, g, static_cast<long long>(p.x),
		                         static_cast<long long>(p.y),
		                         static_cast<long long>(p.z)));
	for (auto const& p : r2.patches)
		TASK_CHECK(p.crossing_mask ==
		           expected_mask(f, g, static_cast<long long>(p.x),
		                         static_cast<long long>(p.y),
		                         static_cast<long long>(p.z)));
	return 0;
}

static int topology_saddle_pairing(void)
{
	using namespace tp;
	isosurface::regular_grid_t const g{0.f, 0.f, 0.f, 1.f, 1.f, 1.f, 1u, 1u, 1u};
	double Q = 0.0;

	// checker21: Q > 0 on the two four-crossing z faces, whose two contour
	// arcs cut off the negative corners (0,1,0) and (0,0,1).  The seed cell
	// loop therefore uses cube edges 0,1,4 and 5.
	{
		float const a = 2.f, b = 1.f;
		field_t f = checker_field(a, b);
		TASK_CHECK(face_has_four_crossings(a, b, 4, Q));
		TASK_CHECK(Q > 1e-9);
		TASK_CHECK(face_has_four_crossings(a, b, 5, Q));
		TASK_CHECK(Q > 1e-9);

		auto r = isosurface::surface_component(f, g, edge(0, 0, 0, 0), 0.f, 4u);
		TASK_CHECK(r.decoded_cells == 1u);
		TASK_CHECK(r.patches.size() == 1u);
		TASK_CHECK(r.patches[0].crossing_mask == checker_mask(a, b));
		TASK_CHECK(r.mesh.V.rows() == 5u && r.mesh.F.rows() == 4u);

		auto get = [&](std::size_t e) {
			std::array<double, 3> p = checker_root(e, a, b);
			return find_vertex(r.mesh, p);
		};
		int const i0 = get(0), i1 = get(1), i4 = get(4), i5 = get(5);
		TASK_CHECK(i0 >= 0 && i1 >= 0 && i4 >= 0 && i5 >= 0);
		// z=0 face arc joins edges 0-1; z=1 face arc joins 4-5.
		TASK_CHECK(edge_exists(r.mesh, i0, i1));
		TASK_CHECK(edge_exists(r.mesh, i4, i5));
		// The other pairing (0-3 / 1-2) must not be used.
		TASK_CHECK(find_vertex(r.mesh, checker_root(2, a, b)) < 0);
		TASK_CHECK(find_vertex(r.mesh, checker_root(3, a, b)) < 0);
	}
	// checker12: Q < 0, same field amplitudes swapped.  Now the positive
	// corners are cut off, and the seed loop uses edges 0,3,4,7: on z=0 the
	// arc is 0-3 and on z=1 it is 4-7.
	{
		float const a = 1.f, b = 2.f;
		field_t f = checker_field(a, b);
		TASK_CHECK(face_has_four_crossings(a, b, 4, Q));
		TASK_CHECK(Q < -1e-9);

		auto r = isosurface::surface_component(f, g, edge(0, 0, 0, 0), 0.f, 4u);
		TASK_CHECK(r.decoded_cells == 1u);
		TASK_CHECK(r.patches.size() == 1u);
		TASK_CHECK(r.patches[0].crossing_mask == checker_mask(a, b));
		TASK_CHECK(r.mesh.V.rows() == 5u && r.mesh.F.rows() == 4u);

		auto get = [&](std::size_t e) {
			std::array<double, 3> p = checker_root(e, a, b);
			return find_vertex(r.mesh, p);
		};
		int const i0 = get(0), i3 = get(3), i4 = get(4), i7 = get(7);
		TASK_CHECK(i0 >= 0 && i3 >= 0 && i4 >= 0 && i7 >= 0);
		TASK_CHECK(edge_exists(r.mesh, i0, i3));
		TASK_CHECK(edge_exists(r.mesh, i4, i7));
		// The previous pairing (0-1 / 4-5) must not appear now.
		TASK_CHECK(find_vertex(r.mesh, checker_root(1, a, b)) < 0);
		TASK_CHECK(find_vertex(r.mesh, checker_root(5, a, b)) < 0);
	}
	return 0;
}

static int topology_shared_face(void)
{
	using namespace tp;
	// The checker21 field is z-independent, so every cell-local loop lies in
	// an x/y plane.  Cell (0,0,0)'s loop continues through its z-upper face
	// into cell (0,0,1); both must agree on the shared face arc.
	field_t f = checker_field(2.f, 1.f);
	isosurface::regular_grid_t const g{0.f, 0.f, 0.f, 1.f, 1.f, 1.f, 2u, 2u, 2u};
	isosurface::grid_edge_t const seed = edge(0, 0, 0, 0); // X(0,0,0)
	auto r = isosurface::surface_component(f, g, seed, 0.f, 8u);

	TASK_CHECK(r.decoded_cells == 4u);
	TASK_CHECK(r.patches.size() == 4u);
	TASK_CHECK(r.callback_calls == 18u);
	bool have_first = false, have_second = false;
	for (auto const& p : r.patches)
	{
		if (p.x == 0u && p.y == 0u && p.z == 0u) have_first = true;
		if (p.x == 0u && p.y == 0u && p.z == 1u) have_second = true;
	}
	TASK_CHECK(have_first && have_second);

	// Shared z=1 face arc joins X(0,0,1) and Y(0,0,1).
	std::array<double, 3> root_x, root_y;
	TASK_CHECK(reference_root(f, g, 1, 0, 1, 0, 0.f, root_x));
	TASK_CHECK(reference_root(f, g, 1, 0, 1, 1, 0.f, root_y));
	int const ix = find_vertex(r.mesh, root_x);
	int const iy = find_vertex(r.mesh, root_y);
	TASK_CHECK(ix >= 0 && iy >= 0);
	TASK_CHECK(edge_exists(r.mesh, ix, iy));

	// The shared arc is used by a triangle from each incident cell, so as an
	// interior rim edge its two uses run in opposite directions.
	{
		int forward = 0, backward = 0;
		for (int t = 0; t < r.mesh.F.rows(); ++t)
		{
			std::array<int, 3> const tri{r.mesh.F(t, 0), r.mesh.F(t, 1), r.mesh.F(t, 2)};
			for (int c = 0; c < 3; ++c)
			{
				int const u = tri[c], v = tri[(c + 1) % 3];
				if (u == ix && v == iy) ++forward;
				if (u == iy && v == ix) ++backward;
			}
		}
		TASK_CHECK(forward == 1 && backward == 1);
	}

	// No cell-local duplicate of any root coordinate.
	for (int u = 0; u < r.mesh.V.rows(); ++u)
		for (int v = u + 1; v < r.mesh.V.rows(); ++v)
		{
			double d = 0;
			for (int i = 0; i < 3; ++i) d += (r.mesh.V(u, i) - r.mesh.V(v, i)) *
			                              (r.mesh.V(u, i) - r.mesh.V(v, i));
			TASK_CHECK(d > 1e-8);
		}
	return 0;
}

// ============================================================== selection

static int selection_mapped_grid(void)
{
	using namespace tp;
	isosurface::regular_grid_t const g{1.5f, -2.f, 0.25f, 0.5f, 1.f, 0.75f, 4u, 4u, 4u};
	field_t f = grid_mapped_islands(g);
	isosurface::grid_edge_t const seed = edge(0, 1, 1, 0); // crosses into (1,1,1)
	auto r = isosurface::surface_component(f, g, seed, 0.f, 64u);

	TASK_CHECK(r.mesh.V.rows() == 14);
	TASK_CHECK(r.mesh.F.rows() == 24);
	stats_t const st = mesh_stats(r.mesh, false);
	TASK_CHECK(st.indices_ok && st.finite_ok && st.at_most_two && st.closed_oriented);
	TASK_CHECK(st.boundary_edges == 0u);
	TASK_CHECK(euler(r.mesh) == 2);
	TASK_CHECK(r.decoded_cells == 8u);
	TASK_CHECK(r.callback_calls == 27u);

	for (int axis = 0; axis < 3; ++axis)
	{
		std::array<double, 3> root;
		TASK_CHECK(reference_root(f, g, 1, 1, 1, axis, 0.f, root));
		// The three edges leaving lattice point (1,1,1) all cross.
		if (root[0] != 0.0 || root[1] != 0.0 || root[2] != 0.0)
			TASK_CHECK(find_vertex(r.mesh, root) >= 0);
	}
	float const xmin = g.x, xmax = g.x + 2.f * g.dx;
	float const ymin = g.y, ymax = g.y + 2.f * g.dy;
	float const zmin = g.z, zmax = g.z + 2.f * g.dz;
	// All roots lie inside the 8-cell block around lattice point (1,1,1):
	// this sheet's world box spans lattice [0,2] on each axis.
	for (int i = 0; i < r.mesh.V.rows(); ++i)
	{
		TASK_CHECK(r.mesh.V(i, 0) >= xmin - 1e-4 && r.mesh.V(i, 0) <= xmax + 1e-4);
		TASK_CHECK(r.mesh.V(i, 1) >= ymin - 1e-4 && r.mesh.V(i, 1) <= ymax + 1e-4);
		TASK_CHECK(r.mesh.V(i, 2) >= zmin - 1e-4 && r.mesh.V(i, 2) <= zmax + 1e-4);
	}
	// The other island's roots (around lattice (2,2,2)) are not present.
	TASK_CHECK(find_vertex(r.mesh, std::array<double, 3>{
		g.x + 2.0 * g.dx, g.y + 2.5 * g.dy, g.z + 2.0 * g.dz}) < 0);
	return 0;
}

static int selection_sign_flip(void)
{
	using namespace tp;
	isosurface::regular_grid_t const g{0.f, 0.f, 0.f, 1.f, 1.f, 1.f, 4u, 4u, 4u};
	field_t f = [](float x, float y, float z) { return -example_field(x, y, z); };
	// The same lattice edge crosses under the negated field (3 -> -1 flips
	// sign), so it selects the same sheet geometry with reversed winding.
	isosurface::grid_edge_t const seed = edge(0, 1, 1, 0);

	auto r = isosurface::surface_component(f, g, seed, 0.f, 64u);
	TASK_CHECK(r.mesh.V.rows() == 14);
	TASK_CHECK(r.mesh.F.rows() == 24);
	TASK_CHECK(r.decoded_cells == 8u);
	TASK_CHECK(r.callback_calls == 27u);

	// Root positions are unchanged by the sign flip: t=(0-s0)/(s1-s0) is the
	// same either way.
	for (int axis = 0; axis < 3; ++axis)
	{
		std::array<double, 3> root;
		TASK_CHECK(reference_root(f, g, 1, 1, 1, axis, 0.f, root));
		TASK_CHECK(find_vertex(r.mesh, root) >= 0);
	}

	// The positive island is now at (1,1,1): the gradient points inward, so
	// every triangle normal points towards the island center.
	Eigen::Vector3d const island{1.0, 1.0, 1.0};
	for (int t = 0; t < r.mesh.F.rows(); ++t)
	{
		Eigen::Vector3d const v0{r.mesh.V(r.mesh.F(t, 0), 0), r.mesh.V(r.mesh.F(t, 0), 1),
		                         r.mesh.V(r.mesh.F(t, 0), 2)};
		Eigen::Vector3d const v1{r.mesh.V(r.mesh.F(t, 1), 0), r.mesh.V(r.mesh.F(t, 1), 1),
		                         r.mesh.V(r.mesh.F(t, 1), 2)};
		Eigen::Vector3d const v2{r.mesh.V(r.mesh.F(t, 2), 0), r.mesh.V(r.mesh.F(t, 2), 1),
		                         r.mesh.V(r.mesh.F(t, 2), 2)};
		Eigen::Vector3d const centroid = (v0 + v1 + v2) / 3.0;
		TASK_CHECK((v1 - v0).cross(v2 - v0).dot(island - centroid) > 0.0);
	}
	return 0;
}

static int selection_open_boundary(void)
{
	using namespace tp;
	isosurface::regular_grid_t const g{0.f, 0.f, 0.f, 1.f, 1.f, 1.f, 3u, 3u, 3u};
	auto f = [](float x, float, float) { return x - 0.5f; };
	isosurface::grid_edge_t const seed = edge(0, 0, 0, 0);
	auto r = isosurface::surface_component(f, g, seed, 0.f, 9u);
	TASK_CHECK(r.mesh.V.rows() > 0 && r.mesh.F.rows() > 0);

	stats_t const st = mesh_stats(r.mesh, false);
	TASK_CHECK(st.indices_ok && st.finite_ok && st.at_most_two && st.closed_oriented);
	TASK_CHECK(st.boundary_edges > 0u);
	TASK_CHECK(r.patches.size() == 9u);
	TASK_CHECK(r.decoded_cells == 9u);
	TASK_CHECK(r.callback_calls == 32u);
	// All roots lie on the plane x = 0.5.
	for (int i = 0; i < r.mesh.V.rows(); ++i)
		TASK_CHECK(std::abs(r.mesh.V(i, 0) - 0.5) < 1e-5);
	return 0;
}

// ================================================================ lazy

static int lazy_work_set(void)
{
	using namespace tp;
	isosurface::regular_grid_t const big{0.f, 0.f, 0.f, 1.f, 1.f, 1.f, 40u, 40u, 40u};
	field_t f = grid_mapped_islands(big);
	auto r = isosurface::surface_component(f, big, edge(0, 1, 1, 0), 0.f, 64u);
	TASK_CHECK(r.decoded_cells == 8u);
	TASK_CHECK(r.callback_calls == 27u);

	isosurface::regular_grid_t const mid{0.f, 0.f, 0.f, 1.f, 1.f, 1.f, 12u, 12u, 12u};
	auto r2 = isosurface::surface_component(f, mid, edge(0, 1, 1, 0), 0.f, 64u);
	TASK_CHECK(r2.decoded_cells == 8u);
	TASK_CHECK(r2.callback_calls == 27u);

	std::vector<std::array<long long, 3>> seen;
	auto recorder = [&seen, &f](float x, float y, float z) {
		seen.push_back({std::llround(x), std::llround(y), std::llround(z)});
		return f(x, y, z);
	};
	auto r3 = isosurface::surface_component(recorder, big, edge(0, 1, 1, 0), 0.f, 64u);
	TASK_CHECK(seen.size() == r3.callback_calls);
	for (auto const& p : seen)
	{
		TASK_CHECK(p[0] >= 0 && p[0] <= 2);
		TASK_CHECK(p[1] >= 0 && p[1] <= 2);
		TASK_CHECK(p[2] >= 0 && p[2] <= 2);
	}
	for (std::size_t i = 0; i < seen.size(); ++i)
		for (std::size_t j = i + 1; j < seen.size(); ++j)
			TASK_CHECK(!(seen[i][0] == seen[j][0] && seen[i][1] == seen[j][1] &&
			             seen[i][2] == seen[j][2]));
	return 0;
}

static int lazy_independent_queries(void)
{
	using namespace tp;
	isosurface::regular_grid_t const g = example_grid();
	field_t f = example_field;

	auto a = isosurface::surface_component(f, g, edge(0, 1, 1, 0), 0.f, 64u);
	auto b = isosurface::surface_component(f, g, edge(1, 2, 2, 0), 0.f, 64u);
	TASK_CHECK(!set_equal(vertex_set(a.mesh), vertex_set(b.mesh)));

	bool threw = false;
	try
	{
		isosurface::surface_component(f, g, edge(0, 1, 1, 0), 0.f, 4u);
	}
	catch (std::exception const&) { threw = true; }
	TASK_CHECK(threw);

	auto again = isosurface::surface_component(f, g, edge(0, 1, 1, 0), 0.f, 64u);
	TASK_CHECK(again.mesh.V.rows() == a.mesh.V.rows());
	TASK_CHECK(again.mesh.F.rows() == a.mesh.F.rows());
	TASK_CHECK(again.decoded_cells == a.decoded_cells);
	TASK_CHECK(again.callback_calls == a.callback_calls);
	return 0;
}

// ============================================================== compat

// The original surface-nets entry points still extract the unit sphere.
static int compat_sphere_entries(void)
{
	using namespace tp;
	isosurface::regular_grid_t const g{-2.f, -2.f, -2.f, 0.5f, 0.5f, 0.5f, 8u, 8u, 8u};
	auto f = [](float x, float y, float z) { return x * x + y * y + z * z - 1.21f; };
	auto full = isosurface::surface_nets(f, g, 0.f);
	TASK_CHECK(full.V.rows() > 0 && full.F.rows() > 0);
	for (int r = 0; r < full.V.rows(); ++r)
		for (int c = 0; c < 3; ++c)
			TASK_CHECK(std::isfinite(full.V(r, c)) && std::abs(full.V(r, c)) < 1.11);
	for (int r = 0; r < full.F.rows(); ++r)
		for (int c = 0; c < 3; ++c)
			TASK_CHECK(full.F(r, c) >= 0 && full.F(r, c) < full.V.rows());

	auto par = isosurface::par_surface_nets(f, g, 0.f);
	TASK_CHECK(par.V.rows() > 0 && par.F.rows() > 0);

	auto hinted = isosurface::surface_nets(f, g, isosurface::point_t{0.f, 0.f, 0.f}, 0.f);
	TASK_CHECK(hinted.V.rows() > 0 && hinted.F.rows() > 0);
	return 0;
}

// Every emitted face has a positive projection on the negative-to-positive
// gradient of its trilinear cell field (sphere normals point outward).
static int compat_orientation(void)
{
	using namespace tp;
	isosurface::regular_grid_t const g{-1.f, -0.5f, 0.f, 0.4f, 0.6f, 0.5f, 7u, 6u, 8u};
	auto f = [](float x, float y, float z) { return x * x + y * y + z * z - 1.0f; };
	isosurface::grid_edge_t const seed = edge(0, 0, 0, 0);
	auto r = isosurface::surface_component(f, g, seed, 0.f, 4096u);
	TASK_CHECK(r.mesh.V.rows() > 0 && r.mesh.F.rows() > 0);
	stats_t const st = mesh_stats(r.mesh, false);
	TASK_CHECK(st.indices_ok && st.finite_ok);
	TASK_CHECK(st.closed_oriented);

	// The surface is the unit sphere: each face normal must point away from
	// the origin.
	for (int t = 0; t < r.mesh.F.rows(); ++t)
	{
		Eigen::Vector3d const a{r.mesh.V(r.mesh.F(t, 0), 0), r.mesh.V(r.mesh.F(t, 0), 1),
		                        r.mesh.V(r.mesh.F(t, 0), 2)};
		Eigen::Vector3d const b{r.mesh.V(r.mesh.F(t, 1), 0), r.mesh.V(r.mesh.F(t, 1), 1),
		                        r.mesh.V(r.mesh.F(t, 1), 2)};
		Eigen::Vector3d const c{r.mesh.V(r.mesh.F(t, 2), 0), r.mesh.V(r.mesh.F(t, 2), 1),
		                        r.mesh.V(r.mesh.F(t, 2), 2)};
		Eigen::Vector3d const n = (b - a).cross(c - a);
		Eigen::Vector3d const mid = (a + b + c) / 3.0;
		TASK_CHECK(n.dot(mid) > 0.0);
	}
	return 0;
}

// -------------------------------------------------------- failure handling

static int compat_seed_errors(void)
{
	using namespace tp;
	isosurface::regular_grid_t const g = example_grid();
	field_t f = example_field;

	auto expect_throw = [&](isosurface::grid_edge_t const& e) {
		bool threw = false;
		try
		{
			isosurface::surface_component(f, g, e, 0.f, 64u);
		}
		catch (std::invalid_argument const& err)
		{
			threw = true;
			std::string const msg = err.what();
			std::ostringstream oss;
			oss << '(' << e.x << ',' << e.y << ',' << e.z << ')';
			TASK_CHECK(msg.find(oss.str()) != std::string::npos);
		}
		TASK_CHECK(threw);
	};
	expect_throw(edge(-1, 0, 0, 0));
	expect_throw(edge(4, 0, 0, 0));
	expect_throw(edge(0, 0, 0, 2));
	expect_throw(edge(0, 2, 2, 0)); // 3 vs 3, no crossing
	expect_throw(edge(0, 2, 2, 2)); // +3 vs +3, no crossing

	{
		bool threw = false;
		try
		{
			isosurface::surface_component(f, g, edge(0, 0, 0, 3), 0.f, 64u);
		}
		catch (std::exception const&) { threw = true; }
		TASK_CHECK(threw);
	}
	{
		isosurface::regular_grid_t z{0.f, 0.f, 0.f, 0.f, 1.f, 1.f, 4u, 4u, 4u};
		bool threw = false;
		try
		{
			isosurface::surface_component(f, z, edge(0, 0, 0, 0), 0.f, 64u);
		}
		catch (std::exception const&) { threw = true; }
		TASK_CHECK(threw);
	}
	{
		bool threw = false;
		try
		{
			isosurface::surface_component(f, g, edge(0, 1, 1, 0), 0.f, 0u);
		}
		catch (std::exception const&) { threw = true; }
		TASK_CHECK(threw);
	}
	return 0;
}

static int compat_sample_errors(void)
{
	using namespace tp;
	isosurface::regular_grid_t const g = example_grid();

	// A sample equal to the isovalue is illegal, and the message names it.
	auto equal_iso = [](float x, float, float) { return x == 0.f ? 0.f : 1.f; };
	bool threw = false;
	try
	{
		isosurface::surface_component(equal_iso, g, edge(0, 0, 0, 0), 0.f, 64u);
	}
	catch (std::runtime_error const& err)
	{
		threw = true;
		TASK_CHECK(std::string(err.what()).find("(0,0,0)") != std::string::npos);
	}
	TASK_CHECK(threw);

	// NaN samples are illegal too.
	auto nan_field = [](float x, float, float) {
		return x == 1.f ? std::numeric_limits<float>::quiet_NaN() : 1.f;
	};
	threw = false;
	try
	{
		isosurface::surface_component(nan_field, g, edge(0, 0, 0, 0), 0.f, 64u);
	}
	catch (std::exception const&) { threw = true; }
	TASK_CHECK(threw);
	return 0;
}

// The ambiguous-saddle guard fires when the bilinear face field has Q == 0.
static int compat_ambiguous_saddle(void)
{
	using namespace tp;
	// Checker face s00=A, s10=-B, s11=A, s01=-B -> Q = (A*A-B*B)/(m*m).
	// With A == B the saddle is ambiguous and the call must throw.
	field_t f = checker_field(1.f, 1.f);
	isosurface::regular_grid_t const g{0.f, 0.f, 0.f, 1.f, 1.f, 1.f, 1u, 1u, 1u};
	bool threw = false;
	try
	{
		isosurface::surface_component(f, g, edge(0, 0, 0, 0), 0.f, 4u);
	}
	catch (std::exception const& err)
	{
		threw = true;
		std::string const msg = err.what();
		TASK_CHECK(msg.find("face") != std::string::npos);
	}
	TASK_CHECK(threw);
	return 0;
}

} // namespace tp


const task_case task_cases[] = {
	{"topology", "example_sheets", tp::topology_example_sheets},
	{"topology", "saddle_pairing", tp::topology_saddle_pairing},
	{"topology", "shared_face", tp::topology_shared_face},
	{"selection", "mapped_grid", tp::selection_mapped_grid},
	{"selection", "sign_flip", tp::selection_sign_flip},
	{"selection", "open_boundary", tp::selection_open_boundary},
	{"lazy", "work_set", tp::lazy_work_set},
	{"lazy", "independent_queries", tp::lazy_independent_queries},
	{"compat", "sphere_entries", tp::compat_sphere_entries},
	{"compat", "orientation", tp::compat_orientation},
	{"compat", "seed_errors", tp::compat_seed_errors},
	{"compat", "sample_errors", tp::compat_sample_errors},
	{"compat", "ambiguous_saddle", tp::compat_ambiguous_saddle},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);

