#include "surface_component.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace isosurface {
namespace {

// ---------------------------------------------------------------- utilities

std::string coord_string(std::int64_t x, std::int64_t y, std::int64_t z)
{
	std::ostringstream os;
	os << '(' << x << ',' << y << ',' << z << ')';
	return os.str();
}

std::string face_string(std::int64_t x, std::int64_t y, std::int64_t z, int face)
{
	static char const* const axis_name[3] = {"x", "y", "z"};
	std::ostringstream os;
	os << "cell " << coord_string(x, y, z) << " face " << axis_name[face / 2]
	   << (face % 2 == 0 ? "-lower" : "-upper");
	return os.str();
}

struct edge_key_t
{
	std::int64_t x{}, y{}, z{};
	int axis{};
};

bool operator==(edge_key_t const& a, edge_key_t const& b)
{
	return a.x == b.x && a.y == b.y && a.z == b.z && a.axis == b.axis;
}

struct edge_key_hash
{
	std::size_t operator()(edge_key_t const& e) const
	{
		std::uint64_t h = static_cast<std::uint64_t>(e.x) * 73856093ull;
		h ^= static_cast<std::uint64_t>(e.y) * 19349663ull;
		h ^= static_cast<std::uint64_t>(e.z) * 83492791ull;
		h ^= static_cast<std::uint64_t>(e.axis + 1) * 2654435761ull;
		return static_cast<std::size_t>(h);
	}
};

struct lattice_key_t
{
	std::int64_t x{}, y{}, z{};
	bool operator==(lattice_key_t const& o) const { return x == o.x && y == o.y && z == o.z; }
};

struct lattice_key_hash
{
	std::size_t operator()(lattice_key_t const& p) const
	{
		std::uint64_t h = static_cast<std::uint64_t>(p.x) * 73856093ull;
		h ^= static_cast<std::uint64_t>(p.y) * 19349663ull;
		h ^= static_cast<std::uint64_t>(p.z) * 83492791ull;
		return static_cast<std::size_t>(h);
	}
};

struct cell_key_t
{
	std::int64_t x{}, y{}, z{};
	bool operator==(cell_key_t const& o) const { return x == o.x && y == o.y && z == o.z; }
};

struct cell_key_hash
{
	std::size_t operator()(cell_key_t const& c) const
	{
		std::uint64_t h = static_cast<std::uint64_t>(c.x) * 73856093ull;
		h ^= static_cast<std::uint64_t>(c.y) * 19349663ull;
		h ^= static_cast<std::uint64_t>(c.z) * 83492791ull;
		return static_cast<std::size_t>(h);
	}
};

struct loop_key_t
{
	cell_key_t cell;
	std::size_t loop = 0;
	bool operator==(loop_key_t const& o) const { return loop == o.loop && cell == o.cell; }
};

struct loop_key_hash
{
	std::size_t operator()(loop_key_t const& k) const
	{
		return cell_key_hash{}(k.cell) * 1000003ull ^ static_cast<std::size_t>(k.loop + 1);
	}
};

// ------------------------------------------------------------------ sampler

class sampler_t
{
public:
	sampler_t(std::function<float(float, float, float)> const& f,
	          regular_grid_t const& grid,
	          float isovalue)
		: f_(f), grid_(grid), isovalue_(isovalue)
	{
	}

	// Evaluates the callback at global lattice point (i,j,k) at most once.
	float at(std::int64_t i, std::int64_t j, std::int64_t k)
	{
		lattice_key_t key{i, j, k};
		auto it = cache_.find(key);
		if (it != cache_.end()) return it->second;

		float const x = grid_.x + static_cast<float>(i) * grid_.dx;
		float const y = grid_.y + static_cast<float>(j) * grid_.dy;
		float const z = grid_.z + static_cast<float>(k) * grid_.dz;
		float const value = f_(x, y, z);
		++calls_;

		if (!std::isfinite(value))
			throw std::runtime_error(
				"surface_component: non-finite sample at " + coord_string(i, j, k));
		if (value == isovalue_)
			throw std::runtime_error(
				"surface_component: sample equals isovalue at " + coord_string(i, j, k));

		cache_.emplace(key, value);
		return value;
	}

	std::size_t calls() const { return calls_; }

private:
	std::function<float(float, float, float)> f_;
	regular_grid_t grid_;
	float isovalue_;
	std::unordered_map<lattice_key_t, float, lattice_key_hash> cache_;
	std::size_t calls_ = 0;
};

// ----------------------------------------------------------- cell decoding

// The twelve cube edges, in the ordering used by the original source.
std::uint8_t constexpr kEdges[12][2] = {
	{0u, 1u}, {1u, 2u}, {2u, 3u}, {3u, 0u},
	{4u, 5u}, {5u, 6u}, {6u, 7u}, {7u, 4u},
	{0u, 4u}, {1u, 5u}, {2u, 6u}, {3u, 7u}};

// Corner local coordinates matching the original voxel numbering:
//   0=(0,0,0) 1=(1,0,0) 2=(1,1,0) 3=(0,1,0)
//   4=(0,0,1) 5=(1,0,1) 6=(1,1,1) 7=(0,1,1)
std::array<int, 3> corner_local(std::size_t c)
{
	static std::array<std::array<int, 3>, 8> const kCorners = {{
		{{0, 0, 0}}, {{1, 0, 0}}, {{1, 1, 0}}, {{0, 1, 0}},
		{{0, 0, 1}}, {{1, 0, 1}}, {{1, 1, 1}}, {{0, 1, 1}}}};
	return kCorners[c];
}

edge_key_t make_edge(std::int64_t i, std::int64_t j, std::int64_t k,
                     std::size_t a, std::size_t b)
{
	std::array<int, 3> const lo = corner_local(a);
	std::array<int, 3> const hi = corner_local(b);
	std::int64_t const x0 = i + lo[0], y0 = j + lo[1], z0 = k + lo[2];
	std::int64_t const x1 = i + hi[0], y1 = j + hi[1], z1 = k + hi[2];

	edge_key_t e;
	e.x = std::min(x0, x1);
	e.y = std::min(y0, y1);
	e.z = std::min(z0, z1);
	e.axis = x0 != x1 ? 0 : (y0 != y1 ? 1 : 2);
	return e;
}

point_t edge_world(edge_key_t const& e, int end, regular_grid_t const& grid)
{
	point_t p{
		grid.x + static_cast<float>(e.x) * grid.dx,
		grid.y + static_cast<float>(e.y) * grid.dy,
		grid.z + static_cast<float>(e.z) * grid.dz};
	if (end != 0)
	{
		if (e.axis == 0) p.x += grid.dx;
		else if (e.axis == 1) p.y += grid.dy;
		else p.z += grid.dz;
	}
	return p;
}

// Six cell faces. w is the face normal axis, q the side (0 lower, 1 upper).
// u/v are the two other axes in increasing global axis order; corners are
// s00, s10, s11, s01 in that u/v frame, the same ordering from both cells
// sharing the face.
struct face_def_t
{
	int w, q;
	std::size_t c00, c10, c11, c01;
};

std::array<face_def_t, 6> constexpr kFaces = {{
	{0, 0, 0u, 3u, 7u, 4u},
	{0, 1, 1u, 2u, 6u, 5u},
	{1, 0, 0u, 1u, 5u, 4u},
	{1, 1, 3u, 2u, 6u, 7u},
	{2, 0, 0u, 1u, 2u, 3u},
	{2, 1, 4u, 5u, 6u, 7u}}};

struct face_arc_t
{
	edge_key_t a, b;
	int face;
};

struct loop_t
{
	std::vector<edge_key_t> roots;
	std::vector<int> arc_faces; // face of arc roots[i] -> roots[i+1]
};

struct face_root_key_t
{
	int face{};
	edge_key_t root{};
	bool operator==(face_root_key_t const& o) const
	{
		return face == o.face && root == o.root;
	}
};

struct face_root_key_hash
{
	std::size_t operator()(face_root_key_t const& k) const
	{
		return (edge_key_hash{}(k.root) * 131ull) ^ static_cast<std::size_t>(k.face + 1);
	}
};

struct cell_data_t
{
	std::int64_t x{}, y{}, z{};
	std::array<float, 8> values{};
	std::uint16_t mask{};
	std::vector<loop_t> loops;
	std::unordered_map<edge_key_t, std::size_t, edge_key_hash> edge_loop;
	std::unordered_map<face_root_key_t, std::size_t, face_root_key_hash> face_loop;
};

bool is_bipolar(float a, float b, float isovalue)
{
	return (a >= isovalue) != (b >= isovalue);
}

// Builds the disjoint contour loops of one cell from its face arcs.
void build_loops(cell_data_t& cell, float isovalue)
{
	std::int64_t const i = cell.x, j = cell.y, k = cell.z;
	std::vector<face_arc_t> arcs;
	arcs.reserve(24);

	for (int f = 0; f < 6; ++f)
	{
		face_def_t const& fd = kFaces[f];
		float const s00 = cell.values[fd.c00] - isovalue;
		float const s10 = cell.values[fd.c10] - isovalue;
		float const s11 = cell.values[fd.c11] - isovalue;
		float const s01 = cell.values[fd.c01] - isovalue;

		edge_key_t const eb = make_edge(i, j, k, fd.c00, fd.c10);
		edge_key_t const er = make_edge(i, j, k, fd.c10, fd.c11);
		edge_key_t const et = make_edge(i, j, k, fd.c11, fd.c01);
		edge_key_t const el = make_edge(i, j, k, fd.c01, fd.c00);

		bool const cb = is_bipolar(s00, s10, 0.f);
		bool const cr = is_bipolar(s10, s11, 0.f);
		bool const ct = is_bipolar(s11, s01, 0.f);
		bool const cl = is_bipolar(s01, s00, 0.f);

		int const count = int(cb) + int(cr) + int(ct) + int(cl);
		if (count == 0) continue;
		if (count == 2)
		{
			// Exactly two crossings: the face contour is the single segment
			// joining them (they may sit on adjacent or opposite face edges).
			face_arc_t arc;
			arc.face = f;
			if (cb && cr) { arc.a = eb; arc.b = er; }
			else if (cr && ct) { arc.a = er; arc.b = et; }
			else if (ct && cl) { arc.a = et; arc.b = el; }
			else if (cl && cb) { arc.a = el; arc.b = eb; }
			else if (cb && ct) { arc.a = eb; arc.b = et; }
			else { arc.a = er; arc.b = el; }
			arcs.push_back(arc);
			continue;
		}
		if (count != 4)
			throw std::runtime_error(
				"surface_component: impossible face crossing count at " +
				face_string(i, j, k, f));

		double const d00 = static_cast<double>(s00);
		double const d10 = static_cast<double>(s10);
		double const d11 = static_cast<double>(s11);
		double const d01 = static_cast<double>(s01);
		double const m = std::max({std::abs(d00), std::abs(d10),
		                           std::abs(d11), std::abs(d01)});
		if (m == 0.0)
			throw std::runtime_error(
				"surface_component: zero face field at " + face_string(i, j, k, f));
		double const Q = (d00 * d11 - d10 * d01) / (m * m);
		if (!(std::abs(Q) > 1e-12))
			throw std::runtime_error(
				"surface_component: ambiguous bilinear saddle at " +
				face_string(i, j, k, f) + " Q=" + std::to_string(Q));

		// Q > 0: the saddle has s00's sign, so s00 and s11 remain connected;
		// cut off the s10 bottom-right arc and the s01 top-left arc.
		// Q < 0: the saddle has s10's sign, so s10 and s01 remain connected;
		// cut off the s00 bottom-left arc and the s11 top-right arc.
		face_arc_t a1, a2;
		a1.face = a2.face = f;
		if (Q > 0.0)
		{
			a1.a = eb; a1.b = er;
			a2.a = et; a2.b = el;
		}
		else
		{
			a1.a = eb; a1.b = el;
			a2.a = er; a2.b = et;
		}
		arcs.push_back(a1);
		arcs.push_back(a2);
	}

	// Every crossing lattice edge is incident to exactly two cell faces,
	// hence to exactly two arcs, so the arcs split into disjoint cycles.
	std::unordered_map<edge_key_t, std::vector<std::size_t>, edge_key_hash> incident;
	for (std::size_t ai = 0; ai < arcs.size(); ++ai)
	{
		incident[arcs[ai].a].push_back(ai);
		incident[arcs[ai].b].push_back(ai);
	}

	std::vector<char> used(arcs.size(), 0);
	for (std::size_t ai = 0; ai < arcs.size(); ++ai)
	{
		if (used[ai]) continue;

		loop_t loop;
		edge_key_t const start = arcs[ai].a;
		edge_key_t entry = start;
		std::size_t arc = ai;
		used[ai] = 1;

		while (true)
		{
			edge_key_t const exit = (arcs[arc].a == entry) ? arcs[arc].b : arcs[arc].a;
			loop.roots.push_back(entry);
			loop.arc_faces.push_back(arcs[arc].face);
			if (exit == start) break;

			auto const it = incident.find(exit);
			if (it == incident.end() || it->second.size() != 2)
				throw std::runtime_error(
					"surface_component: broken cell loop at " + coord_string(i, j, k));
			std::size_t next_arc = it->second[0];
			if (next_arc == arc) next_arc = it->second[1];
			if (used[next_arc])
				throw std::runtime_error(
					"surface_component: premature cell loop closure at " +
					coord_string(i, j, k));
			used[next_arc] = 1;
			arc = next_arc;
			entry = exit;
		}

		std::size_t const loop_index = cell.loops.size();
		for (std::size_t r = 0; r < loop.roots.size(); ++r)
		{
			cell.edge_loop.emplace(loop.roots[r], loop_index);
			int const face = loop.arc_faces[r];
			std::size_t const rn = (r + 1) % loop.roots.size();
			cell.face_loop.emplace(face_root_key_t{face, loop.roots[r]}, loop_index);
			cell.face_loop.emplace(face_root_key_t{face, loop.roots[rn]}, loop_index);
		}
		cell.loops.push_back(std::move(loop));
	}
}

cell_data_t decode_cell(sampler_t& sampler,
                        std::int64_t i, std::int64_t j, std::int64_t k,
                        float isovalue)
{
	cell_data_t cell;
	cell.x = i;
	cell.y = j;
	cell.z = k;

	for (std::size_t c = 0; c < 8; ++c)
	{
		std::array<int, 3> const d = corner_local(c);
		cell.values[c] = sampler.at(i + d[0], j + d[1], k + d[2]);
	}

	for (std::size_t e = 0; e < 12; ++e)
	{
		if (is_bipolar(cell.values[kEdges[e][0]], cell.values[kEdges[e][1]], isovalue))
			cell.mask |= static_cast<std::uint16_t>(1u << e);
	}

	build_loops(cell, isovalue);
	return cell;
}

// Trilinear gradient of the cell field in world units at local (u,v,w).
std::array<double, 3> cell_gradient(cell_data_t const& cell,
                                    regular_grid_t const& grid,
                                    double u, double v, double w)
{
	double const v000 = cell.values[0], v100 = cell.values[1];
	double const v110 = cell.values[2], v010 = cell.values[3];
	double const v001 = cell.values[4], v101 = cell.values[5];
	double const v111 = cell.values[6], v011 = cell.values[7];

	double const dfdu0 = (v100 - v000) * (1.0 - v) + (v110 - v010) * v;
	double const dfdu1 = (v101 - v001) * (1.0 - v) + (v111 - v011) * v;
	double const dfdu = dfdu0 * (1.0 - w) + dfdu1 * w;

	double const dfdv0 = (v010 - v000) * (1.0 - u) + (v110 - v100) * u;
	double const dfdv1 = (v011 - v001) * (1.0 - u) + (v111 - v101) * u;
	double const dfdv = dfdv0 * (1.0 - w) + dfdv1 * w;

	double const f0 = v000 * (1.0 - u) * (1.0 - v) + v100 * u * (1.0 - v) +
	                  v110 * u * v + v010 * (1.0 - u) * v;
	double const f1 = v001 * (1.0 - u) * (1.0 - v) + v101 * u * (1.0 - v) +
	                  v111 * u * v + v011 * (1.0 - u) * v;
	double const dfdw = f1 - f0;

	return {dfdu / static_cast<double>(grid.dx),
	        dfdv / static_cast<double>(grid.dy),
	        dfdw / static_cast<double>(grid.dz)};
}

// Root of the linear interpolant along a crossing edge, in world coordinates.
point_t root_world(edge_key_t const& e, sampler_t& sampler,
                   regular_grid_t const& grid, float isovalue)
{
	float const s0 = sampler.at(e.x, e.y, e.z);
	std::int64_t x1 = e.x, y1 = e.y, z1 = e.z;
	if (e.axis == 0) ++x1;
	else if (e.axis == 1) ++y1;
	else ++z1;
	float const s1 = sampler.at(x1, y1, z1);

	float const t = (isovalue - s0) / (s1 - s0);
	point_t const p0 = edge_world(e, 0, grid);
	point_t const p1 = edge_world(e, 1, grid);
	return point_t{
		p0.x + t * (p1.x - p0.x),
		p0.y + t * (p1.y - p0.y),
		p0.z + t * (p1.z - p0.z)};
}

// --------------------------------------------------------------- traversal

using cell_map_t = std::unordered_map<cell_key_t, std::shared_ptr<cell_data_t>, cell_key_hash>;

} // namespace

component_result_t surface_component(
	std::function<float(float x, float y, float z)> const& implicit_function,
	regular_grid_t const& grid,
	grid_edge_t const& seed_edge,
	float isovalue,
	std::size_t max_cells)
{
	// ---- argument validation ------------------------------------------
	if (!(std::isfinite(grid.dx) && grid.dx > 0.f) ||
	    !(std::isfinite(grid.dy) && grid.dy > 0.f) ||
	    !(std::isfinite(grid.dz) && grid.dz > 0.f))
		throw std::invalid_argument(
			"surface_component: grid spacing must be finite and positive");
	if (grid.sx < 1u || grid.sy < 1u || grid.sz < 1u)
		throw std::invalid_argument(
			"surface_component: grid must have at least one cell per axis");
	if (!std::isfinite(isovalue))
		throw std::invalid_argument("surface_component: isovalue must be finite");
	if (max_cells == 0u)
		throw std::invalid_argument("surface_component: max_cells must be positive");
	if (seed_edge.axis < 0 || seed_edge.axis > 2)
		throw std::invalid_argument(
			"surface_component: invalid seed edge axis " +
			std::to_string(seed_edge.axis) + " at " +
			coord_string(seed_edge.x, seed_edge.y, seed_edge.z));

	std::array<std::int64_t, 3> const origin{seed_edge.x, seed_edge.y, seed_edge.z};
	std::array<std::size_t, 3> const cells_dim{grid.sx, grid.sy, grid.sz};
	for (int a = 0; a < 3; ++a)
	{
		std::int64_t const lo = origin[a];
		std::int64_t const hi = static_cast<std::int64_t>(cells_dim[a]) -
		                        (a == seed_edge.axis ? 1 : 0);
		if (lo < 0 || lo > hi)
			throw std::invalid_argument(
				"surface_component: seed edge at " +
				coord_string(seed_edge.x, seed_edge.y, seed_edge.z) +
				" axis=" + std::to_string(seed_edge.axis) +
				" is outside the grid domain");
	}

	sampler_t sampler{implicit_function, grid, isovalue};

	// Check that the seed edge actually crosses the surface.
	float const seed_s0 = sampler.at(seed_edge.x, seed_edge.y, seed_edge.z);
	std::array<std::int64_t, 3> high{seed_edge.x, seed_edge.y, seed_edge.z};
	++high[seed_edge.axis];
	float const seed_s1 = sampler.at(high[0], high[1], high[2]);
	if ((seed_s0 >= isovalue) == (seed_s1 >= isovalue))
		throw std::invalid_argument(
			"surface_component: seed edge at " +
			coord_string(seed_edge.x, seed_edge.y, seed_edge.z) +
			" axis=" + std::to_string(seed_edge.axis) + " is not sign-changing");

	// Canonical cell containing the seed edge (inside the domain).
	auto const cell_coord = [](std::int64_t c, std::size_t n) -> std::int64_t {
		return c < static_cast<std::int64_t>(n) ? c : static_cast<std::int64_t>(n) - 1;
	};
	cell_key_t const seed_cell{
		cell_coord(seed_edge.x, grid.sx),
		cell_coord(seed_edge.y, grid.sy),
		cell_coord(seed_edge.z, grid.sz)};

	// ---- lazy decoding with a shared per-point cache ------------------
	cell_map_t cells;
	std::size_t decoded_cells = 0;

	auto const get_cell = [&](std::int64_t i, std::int64_t j,
	                          std::int64_t k) -> cell_data_t const& {
		cell_key_t const key{i, j, k};
		auto const found = cells.find(key);
		if (found != cells.end()) return *found->second;

		if (decoded_cells >= max_cells)
		{
			std::ostringstream os;
			os << "surface_component: cell budget exhausted (max_cells=" << max_cells
			   << ") while decoding " << coord_string(i, j, k);
			throw std::runtime_error(os.str());
		}

		std::shared_ptr<cell_data_t> cell =
			std::make_shared<cell_data_t>(decode_cell(sampler, i, j, k, isovalue));
		++decoded_cells;
		auto const inserted = cells.emplace(key, cell);
		return *inserted.first->second;
	};

	// ---- traversal of cell-local loops --------------------------------
	// Resolve the loop in the seed cell that contains the seed lattice edge.
	auto const seed_data = std::make_shared<cell_data_t>(
		decode_cell(sampler, seed_cell.x, seed_cell.y, seed_cell.z, isovalue));
	++decoded_cells;
	cells.emplace(seed_cell, seed_data);

	edge_key_t seed_key{seed_edge.x, seed_edge.y, seed_edge.z, seed_edge.axis};
	auto const seed_loop_it = seed_data->edge_loop.find(seed_key);
	if (seed_loop_it == seed_data->edge_loop.end())
		throw std::runtime_error(
			"surface_component: seed edge at " +
			coord_string(seed_edge.x, seed_edge.y, seed_edge.z) +
			" axis=" + std::to_string(seed_edge.axis) +
			" does not lie on a decoded loop");

	mesh result_mesh;
	std::vector<component_patch_t> patches;

	std::deque<loop_key_t> frontier;
	std::unordered_set<loop_key_t, loop_key_hash> visited;
	loop_key_t const seed_loop{seed_cell, seed_loop_it->second};
	frontier.push_back(seed_loop);
	visited.insert(seed_loop);

	// Fan orientation is propagated over the dual graph of cell-local loops:
	// adjacent loops must traverse their shared face arc in opposite
	// directions, which makes the union of disks a closed oriented surface.
	// The seed loop's own winding is aligned with the negative-to-positive
	// gradient so the whole sheet faces that way.
	std::unordered_map<loop_key_t, bool, loop_key_hash> loop_flips;
	{
		loop_t const& seed_loop_data = seed_data->loops[seed_loop_it->second];
		point_t center{0.f, 0.f, 0.f};
		std::vector<point_t> positions(seed_loop_data.roots.size());
		for (std::size_t r = 0; r < seed_loop_data.roots.size(); ++r)
		{
			positions[r] = root_world(seed_loop_data.roots[r], sampler, grid, isovalue);
			center = center + positions[r];
		}
		center = center / static_cast<float>(positions.size());
		Eigen::Vector3d normal{0.0, 0.0, 0.0};
		for (std::size_t r = 0; r < positions.size(); ++r)
		{
			std::size_t const rn = (r + 1) % positions.size();
			Eigen::Vector3d const a{
				positions[r].x - center.x, positions[r].y - center.y,
				positions[r].z - center.z};
			Eigen::Vector3d const b{
				positions[rn].x - center.x, positions[rn].y - center.y,
				positions[rn].z - center.z};
			normal += a.cross(b);
		}
		double const u = (static_cast<double>(center.x) - seed_cell.x * grid.dx - grid.x) /
		                 grid.dx;
		double const v = (static_cast<double>(center.y) - seed_cell.y * grid.dy - grid.y) /
		                 grid.dy;
		double const w = (static_cast<double>(center.z) - seed_cell.z * grid.dz - grid.z) /
		                 grid.dz;
		std::array<double, 3> const grad =
			cell_gradient(*seed_data, grid, u, v, w);
		loop_flips.emplace(seed_loop,
		                   normal.dot(Eigen::Vector3d{grad[0], grad[1], grad[2]}) < 0.0);
	}

	// Every root lattice edge maps to a single global vertex so two cells
	// sharing the edge share the vertex index.
	std::unordered_map<edge_key_t, std::uint64_t, edge_key_hash> root_vertices;

	auto const obtain_root_vertex = [&](edge_key_t const& e) -> std::uint64_t {
		auto const it = root_vertices.find(e);
		if (it != root_vertices.end()) return it->second;
		std::uint64_t const index = result_mesh.vertex_count();
		result_mesh.add_vertex(root_world(e, sampler, grid, isovalue));
		root_vertices.emplace(e, index);
		return index;
	};

	while (!frontier.empty())
	{
		loop_key_t const key = frontier.front();
		frontier.pop_front();

		cell_data_t const& cell = get_cell(key.cell.x, key.cell.y, key.cell.z);
		loop_t const& loop = cell.loops[key.loop];
		bool const loop_flip = loop_flips.at(key);

		// One patch per visited cell-local loop.
		patches.push_back(component_patch_t{
			static_cast<std::size_t>(cell.x),
			static_cast<std::size_t>(cell.y),
			static_cast<std::size_t>(cell.z),
			cell.mask});

		// Geometric center of the loop's distinct edge roots.
		point_t center{0.f, 0.f, 0.f};
		std::vector<point_t> root_positions(loop.roots.size());
		for (std::size_t r = 0; r < loop.roots.size(); ++r)
		{
			root_positions[r] = root_world(loop.roots[r], sampler, grid, isovalue);
			center = center + root_positions[r];
		}
		center = center / static_cast<float>(loop.roots.size());
		std::uint64_t const center_index = result_mesh.vertex_count();
		result_mesh.add_vertex(center);


		for (std::size_t r = 0; r < loop.roots.size(); ++r)
		{
			std::uint64_t const v0 = obtain_root_vertex(loop.roots[r]);
			std::uint64_t const v1 = obtain_root_vertex(
				loop.roots[(r + 1) % loop.roots.size()]);
			if (loop_flip)
				result_mesh.add_face(mesh::triangle_t{center_index, v1, v0});
			else
				result_mesh.add_face(mesh::triangle_t{center_index, v0, v1});
		}

		// Follow the loop's own arcs into neighbouring cells.
		for (std::size_t r = 0; r < loop.roots.size(); ++r)
		{
			int const face = loop.arc_faces[r];
			std::int64_t ni = cell.x, nj = cell.y, nk = cell.z;
			if (face == 0) --ni;
			else if (face == 1) ++ni;
			else if (face == 2) --nj;
			else if (face == 3) ++nj;
			else if (face == 4) --nk;
			else ++nk;

			if (ni < 0 || nj < 0 || nk < 0 ||
			    ni >= static_cast<std::int64_t>(grid.sx) ||
			    nj >= static_cast<std::int64_t>(grid.sy) ||
			    nk >= static_cast<std::int64_t>(grid.sz))
				continue; // open domain boundary: no cap

			cell_data_t const& neighbor = get_cell(ni, nj, nk);
			int const opposite_face = face ^ 1;
			edge_key_t const& a = loop.roots[r];
			edge_key_t const& b = loop.roots[(r + 1) % loop.roots.size()];

			// The neighbour must expose the very same face arc: both of its
			// endpoints have to resolve to one and the same neighbour loop.
			auto const fa = neighbor.face_loop.find(face_root_key_t{opposite_face, a});
			auto const fb = neighbor.face_loop.find(face_root_key_t{opposite_face, b});
			if (fa == neighbor.face_loop.end() || fb == neighbor.face_loop.end() ||
			    fa->second != fb->second)
				throw std::runtime_error(
					"surface_component: no matching face arc across " +
					face_string(cell.x, cell.y, cell.z, face));
			loop_key_t const next{cell_key_t{ni, nj, nk}, fa->second};

			// Determine the neighbour loop's natural traversal of the shared
			// arc: its root sequence contains a and b consecutively in either
			// order.  Adjacent patches must use the arc in opposite
			// directions; store the resulting fan flip.
			loop_t const& other_loop = neighbor.loops[fa->second];
			int natural = -1; // 0: a->b, 1: b->a
			for (std::size_t q = 0; q < other_loop.roots.size(); ++q)
			{
				edge_key_t const& u0 = other_loop.roots[q];
				edge_key_t const& u1 = other_loop.roots[(q + 1) % other_loop.roots.size()];
				if (u0 == a && u1 == b) { natural = 0; break; }
				if (u0 == b && u1 == a) { natural = 1; break; }
			}
			if (natural < 0)
				throw std::runtime_error(
					"surface_component: neighbour loop does not contain shared arc at " +
					face_string(cell.x, cell.y, cell.z, face));
			// Shared arcs must be traversed in opposite directions by the two
			// incident fans.  natural==0 means the neighbour's unflipped walk
			// uses a->b; natural==1 means b->a.  The parent's emitted walk uses
			// a->b iff loop_flip is false.  Flipping the neighbour swaps its
			// direction, so flipping is required exactly when the two unflipped
			// directions agree.
			bool const next_flip = (natural == (loop_flip ? 1 : 0));
			auto const inserted = loop_flips.emplace(next, next_flip);
			if (inserted.second)
			{
				if (visited.insert(next).second) frontier.push_back(next);
			}
			else if (inserted.first->second != next_flip)
				throw std::runtime_error(
					"surface_component: inconsistent surface orientation at " +
					face_string(cell.x, cell.y, cell.z, face));
		}
	}

	component_result_t result;
	result.mesh = common::convert::from(result_mesh);
	result.patches = std::move(patches);
	result.decoded_cells = decoded_cells;
	result.callback_calls = sampler.calls();
	return result;
}

} // namespace isosurface
