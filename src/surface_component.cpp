#include "surface_component.h"

#include <Eigen/Dense>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <queue>
#include <stdexcept>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>

namespace isosurface {
namespace {

// Corner convention, identical to the original surface_nets implementation:
// bit0 = x, bit1 = y, bit2 = z.
//        7          6
//        o----------o
//       /|         /|
//     4/ |       5/ |
//     o--|-------o  |
//     |  o-------|--o
//     | /3       | /2
//     |/         |/
//     o----------o
//     0          1
constexpr std::size_t k_edge_corners[12][2] = {
	{0u, 1u}, {1u, 2u}, {2u, 3u}, {3u, 0u},
	{4u, 5u}, {5u, 6u}, {6u, 7u}, {7u, 4u},
	{0u, 4u}, {1u, 5u}, {2u, 6u}, {3u, 7u}};

struct face_layout_t
{
	int axis;        // fixed axis of the face: 0=x, 1=y, 2=z
	int sign;        // 0 = low face (base[axis]), 1 = high face (base[axis]+1)
	int corners[4];  // s00, s10, s11, s01 in global positive u/v order
	int edges[4];    // cell edges bounding s00-s10, s10-s11, s11-s01, s01-s00
};

// The u/v axes are the two axes other than "axis", taken in increasing axis
// order, so the ordering depends only on global grid directions and is
// identical for the two cells sharing the face.
constexpr face_layout_t k_faces[6] = {
	// x fixed: u=y, v=z
	{0, 0, {0, 3, 7, 4}, {3, 11, 7, 8}},
	{0, 1, {1, 2, 6, 5}, {1, 10, 5, 9}},
	// y fixed: u=x, v=z
	{1, 0, {0, 1, 5, 4}, {0, 9, 4, 8}},
	{1, 1, {3, 2, 6, 7}, {2, 10, 6, 11}},
	// z fixed: u=x, v=y
	{2, 0, {0, 1, 2, 3}, {0, 1, 2, 3}},
	{2, 1, {4, 5, 6, 7}, {4, 5, 6, 7}},
};

struct ivec3
{
	std::size_t a[3];
};

struct point_key_t
{
	std::size_t x, y, z;

	bool operator==(point_key_t const& other) const
	{
		return x == other.x && y == other.y && z == other.z;
	}
};

struct point_key_hash_t
{
	std::size_t operator()(point_key_t const& key) const
	{
		// 64 bit splitmix style mixing of the three coordinates.
		std::uint64_t h = 1469598103934665603ull;
		auto const mix = [&h](std::size_t value) {
			h ^= static_cast<std::uint64_t>(value) + 0x9e3779b97f4a7c15ull;
			h = (h ^ (h >> 30)) * 0xbf58476d1ce4e5b9ull;
			h = (h ^ (h >> 27)) * 0x94d049bb133111ebull;
			h ^= h >> 31;
		};
		mix(key.x);
		mix(key.y);
		mix(key.z);
		return static_cast<std::size_t>(h);
	}
};

struct edge_key_t
{
	std::size_t x, y, z;
	int axis;

	bool operator==(edge_key_t const& other) const
	{
		return x == other.x && y == other.y && z == other.z && axis == other.axis;
	}
};

struct edge_key_hash_t
{
	std::size_t operator()(edge_key_t const& key) const
	{
		std::uint64_t h = 1469598103934665603ull;
		auto const mix = [&h](std::uint64_t value) {
			h ^= value + 0x9e3779b97f4a7c15ull;
			h = (h ^ (h >> 30)) * 0xbf58476d1ce4e5b9ull;
			h = (h ^ (h >> 27)) * 0x94d049bb133111ebull;
			h ^= h >> 31;
		};
		mix(key.x);
		mix(key.y);
		mix(key.z);
		mix(static_cast<std::uint64_t>(key.axis));
		return static_cast<std::size_t>(h);
	}
};

// Scalar samples cached per global grid point; each point is read at most once.
class sampler_t
{
public:
	explicit sampler_t(
		std::function<float(float, float, float)> const& fn,
		regular_grid_t const& grid,
		float isovalue)
		: fn_(fn), grid_(grid), isovalue_(isovalue)
	{
	}

	std::size_t call_count() const { return call_count_; }

	float sample(std::size_t gx, std::size_t gy, std::size_t gz)
	{
		point_key_t const key{gx, gy, gz};
		auto const found = cache_.find(key);
		if (found != cache_.end())
			return found->second;

		float const wx = grid_.x + static_cast<float>(gx) * grid_.dx;
		float const wy = grid_.y + static_cast<float>(gy) * grid_.dy;
		float const wz = grid_.z + static_cast<float>(gz) * grid_.dz;
		float const value = fn_(wx, wy, wz);
		++call_count_;

		if (!std::isfinite(value))
		{
			throw std::invalid_argument(
				"surface_component: non-finite scalar sample at grid point (" +
				std::to_string(gx) + ", " + std::to_string(gy) + ", " +
				std::to_string(gz) + ")");
		}
		if (value == isovalue_)
		{
			throw std::invalid_argument(
				"surface_component: scalar sample equals the isovalue at grid point (" +
				std::to_string(gx) + ", " + std::to_string(gy) + ", " +
				std::to_string(gz) + ")");
		}
		cache_.emplace(key, value);
		return value;
	}

private:
	std::function<float(float, float, float)> const& fn_;
	regular_grid_t const& grid_;
	float isovalue_;
	std::size_t call_count_ = 0;
	std::unordered_map<point_key_t, float, point_key_hash_t> cache_;
};

// Integer (x, y, z) offsets of the eight cell corners. The numbering follows
// the original source (voxel_corner_grid_positions), which is not plain
// binary-bit ordering: 6 = (1,1,1) and 7 = (0,1,1).
constexpr int k_corner_offsets[8][3] = {
	{0, 0, 0}, {1, 0, 0}, {1, 1, 0}, {0, 1, 0},
	{0, 0, 1}, {1, 0, 1}, {1, 1, 1}, {0, 1, 1}};

std::array<int, 3> corner_offset(std::size_t corner)
{
	return {k_corner_offsets[corner][0],
			k_corner_offsets[corner][1],
			k_corner_offsets[corner][2]};
}

edge_key_t global_edge_of(ivec3 const& cell, int local_edge)
{
	auto const c0 = corner_offset(k_edge_corners[local_edge][0]);
	auto const c1 = corner_offset(k_edge_corners[local_edge][1]);
	edge_key_t key{};
	for (int axis = 0; axis < 3; ++axis)
	{
		if (c0[axis] != c1[axis])
		{
			key.axis = axis;
			key.x = cell.a[0] + static_cast<std::size_t>(std::min(c0[0], c1[0]));
			key.y = cell.a[1] + static_cast<std::size_t>(std::min(c0[1], c1[1]));
			key.z = cell.a[2] + static_cast<std::size_t>(std::min(c0[2], c1[2]));
			return key;
		}
	}
	throw std::logic_error("surface_component: malformed edge table");
}

int local_edge_for_global(ivec3 const& cell, edge_key_t const& wanted)
{
	for (int e = 0; e < 12; ++e)
	{
		edge_key_t const candidate = global_edge_of(cell, e);
		if (candidate == wanted)
			return e;
	}
	return -1;
}

struct cell_data_t
{
	std::array<float, 8> values{};
	std::uint16_t mask = 0;
	std::vector<std::vector<int>> loops;
	std::array<int, 12> edge_to_loop{};
};

struct traversal_t
{
	regular_grid_t const& grid;
	sampler_t& sampler;
	float isovalue;
	std::size_t max_cells;

	std::unordered_map<std::size_t, cell_data_t> cells;
	std::unordered_map<edge_key_t, int, edge_key_hash_t> edge_vertex;
	std::unordered_map<std::uint64_t, int> center_vertex;
	std::vector<Eigen::RowVector3d> vertices;
	std::vector<Eigen::RowVector3i> faces;
	std::vector<component_patch_cell_t> patch_cells;
	std::size_t decoded_cells = 0;

	std::size_t cell_index(ivec3 const& cell) const
	{
		return cell.a[0] + cell.a[1] * grid.sx + cell.a[2] * grid.sx * grid.sy;
	}

	bool inside(ivec3 const& cell) const
	{
		return cell.a[0] < grid.sx && cell.a[1] < grid.sy && cell.a[2] < grid.sz;
	}

	Eigen::RowVector3d sample_world(std::size_t gx, std::size_t gy, std::size_t gz) const
	{
		return Eigen::RowVector3d(
			static_cast<double>(grid.x) + static_cast<double>(gx) * grid.dx,
			static_cast<double>(grid.y) + static_cast<double>(gy) * grid.dy,
			static_cast<double>(grid.z) + static_cast<double>(gz) * grid.dz);
	}

	Eigen::RowVector3d intersection_position(edge_key_t const& edge, float s_low, float s_high)
	{
		double const t =
			(static_cast<double>(isovalue) - static_cast<double>(s_low)) /
			(static_cast<double>(s_high) - static_cast<double>(s_low));
		double const spacing[3] = {grid.dx, grid.dy, grid.dz};
		Eigen::RowVector3d const low = sample_world(edge.x, edge.y, edge.z);
		Eigen::RowVector3d p = low;
		p[edge.axis] += t * spacing[edge.axis];
		return p;
	}

	int intersection_vertex(ivec3 const& cell, int local_edge)
	{
		edge_key_t const key = global_edge_of(cell, local_edge);
		auto const found = edge_vertex.find(key);
		if (found != edge_vertex.end())
			return found->second;

		// Edges are not always stored low-to-high along their axis (edges
		// 2, 3, 6, 7 run backwards); pick the corner at the global lower
		// endpoint so the linear root uses consistent endpoint ordering.
		std::size_t const corner_a = k_edge_corners[local_edge][0];
		std::size_t const corner_b = k_edge_corners[local_edge][1];
		auto const offset_a = corner_offset(corner_a);
		auto const offset_b = corner_offset(corner_b);
		std::size_t const low_corner =
			offset_a[key.axis] < offset_b[key.axis] ? corner_a : corner_b;
		std::size_t const high_corner = low_corner == corner_a ? corner_b : corner_a;
		std::size_t const cell_id = cell_index(cell);
		float const s_low = cells.at(cell_id).values[low_corner];
		float const s_high = cells.at(cell_id).values[high_corner];

		Eigen::RowVector3d const position = intersection_position(key, s_low, s_high);
		int const id = static_cast<int>(vertices.size());
		vertices.push_back(position);
		edge_vertex.emplace(key, id);
		return id;
	}

	// Resolve the two arcs of one face using the global corner ordering. The
	// returned pairs reference local cell edges; each pair is one undirected
	// connection arc between two edge crossings.
	std::array<std::pair<int, int>, 2> face_arcs(
		ivec3 const& cell,
		cell_data_t const& data,
		face_layout_t const& face)
	{
		int cyclic[4];
		int count = 0;
		for (int q = 0; q < 4; ++q)
		{
			int const e = face.edges[q];
			if ((data.mask & (std::uint16_t{1} << e)) != 0)
				cyclic[count++] = e;
		}

		if (count != 4)
		{
			// A sign cycle around a quadrilateral has 0, 2 or 4 transitions;
			// with two crossings they connect directly, with none there is
			// no arc on this face.
			if (count == 2)
				return {std::make_pair(cyclic[0], cyclic[1]), std::make_pair(-1, -1)};
			return {std::make_pair(-1, -1), std::make_pair(-1, -1)};
		}

		// Four crossings: bilinear saddle decision on s = value - isovalue.
		float const s00 = data.values[face.corners[0]] - isovalue;
		float const s10 = data.values[face.corners[1]] - isovalue;
		float const s11 = data.values[face.corners[2]] - isovalue;
		float const s01 = data.values[face.corners[3]] - isovalue;
		float const m = std::max(
			std::max(std::abs(s00), std::abs(s10)),
			std::max(std::abs(s11), std::abs(s01)));
		float const q = (s00 * s11 - s10 * s01) / (m * m);

		if (std::abs(q) <= 1e-12f)
		{
			ivec3 anchor = cell;
			auto const c00 = corner_offset(static_cast<std::size_t>(face.corners[0]));
			anchor.a[0] += static_cast<std::size_t>(c00[0]);
			anchor.a[1] += static_cast<std::size_t>(c00[1]);
			anchor.a[2] += static_cast<std::size_t>(c00[2]);
			throw std::invalid_argument(
				"surface_component: ambiguous saddle face (|Q| <= 1e-12) with anchor grid point (" +
				std::to_string(anchor.a[0]) + ", " + std::to_string(anchor.a[1]) + ", " +
				std::to_string(anchor.a[2]) + ") on axis " + std::to_string(face.axis));
		}

		// cyclic[0..3] are the crossings on edges s00-s10, s10-s11,
		// s11-s01, s01-s00 respectively (all four are present here).
		if (q > 0.f)
		{
			// Negative-saddle connectivity: isolate corners s10 and s01.
			return {std::make_pair(cyclic[0], cyclic[1]),
					std::make_pair(cyclic[2], cyclic[3])};
		}
		// Positive-saddle connectivity: isolate corners s00 and s11.
		return {std::make_pair(cyclic[0], cyclic[3]),
				std::make_pair(cyclic[1], cyclic[2])};
	}

	cell_data_t const& decode_cell(ivec3 const& cell)
	{
		std::size_t const id = cell_index(cell);
		auto const found = cells.find(id);
		if (found != cells.end())
			return found->second;

		if (decoded_cells >= max_cells)
		{
			throw std::runtime_error(
				"surface_component: cell budget of " + std::to_string(max_cells) +
				" exhausted while reaching cell (" + std::to_string(cell.a[0]) + ", " +
				std::to_string(cell.a[1]) + ", " + std::to_string(cell.a[2]) + ")");
		}

		cell_data_t data{};
		data.edge_to_loop.fill(-1);
		for (std::size_t corner = 0; corner < 8; ++corner)
		{
			auto const offset = corner_offset(corner);
			data.values[corner] = sampler.sample(
				cell.a[0] + static_cast<std::size_t>(offset[0]),
				cell.a[1] + static_cast<std::size_t>(offset[1]),
				cell.a[2] + static_cast<std::size_t>(offset[2]));
		}

		for (int e = 0; e < 12; ++e)
		{
			float const a = data.values[k_edge_corners[e][0]];
			float const b = data.values[k_edge_corners[e][1]];
			if ((a < isovalue && b > isovalue) || (a > isovalue && b < isovalue))
				data.mask |= static_cast<std::uint16_t>(std::uint16_t{1} << e);
		}

		// Build the undirected arc graph over crossing edges: every crossing
		// has degree two, one incident arc per adjacent face.
		std::array<std::array<int, 2>, 12> adjacency{};
		std::array<int, 12> degree{};
		adjacency.fill({-1, -1});
		for (face_layout_t const& face : k_faces)
		{
			std::array<std::pair<int, int>, 2> const arcs = face_arcs(cell, data, face);
			for (auto const& arc : arcs)
			{
				if (arc.first < 0)
					continue;
				adjacency[arc.first][degree[arc.first]++] = arc.second;
				adjacency[arc.second][degree[arc.second]++] = arc.first;
			}
		}

		// Partition into disjoint closed loops.
		std::array<bool, 12> seen{};
		for (int start = 0; start < 12; ++start)
		{
			if ((data.mask & (std::uint16_t{1} << start)) == 0 || seen[start])
				continue;

			std::vector<int> loop;
			int previous = -1;
			int current = start;
			do
			{
				loop.push_back(current);
				seen[current] = true;
				int const next =
					adjacency[current][0] != previous ? adjacency[current][0] : adjacency[current][1];
				previous = current;
				current = next;
			} while (current != start);

			int const loop_id = static_cast<int>(data.loops.size());
			for (int const edge : loop)
				data.edge_to_loop[edge] = loop_id;
			data.loops.push_back(std::move(loop));
		}

		++decoded_cells;
		patch_cells.push_back(component_patch_cell_t{
			cell.a[0], cell.a[1], cell.a[2], data.mask});
		auto const inserted = cells.emplace(id, std::move(data));
		return inserted.first->second;
	}

	int center_vertex_for(ivec3 const& cell, int loop_id)
	{
		std::uint64_t const key =
			cell_index(cell) * 16ull + static_cast<std::uint64_t>(loop_id);
		auto const found = center_vertex.find(key);
		if (found != center_vertex.end())
			return found->second;

		cell_data_t const& data = cells.at(cell_index(cell));
		std::vector<int> const& loop = data.loops[static_cast<std::size_t>(loop_id)];

		Eigen::RowVector3d center(0.0, 0.0, 0.0);
		for (int const edge : loop)
		{
			int const vertex = intersection_vertex(cell, edge);
			center += vertices[static_cast<std::size_t>(vertex)];
		}
		center /= static_cast<double>(loop.size());

		int const id = static_cast<int>(vertices.size());
		vertices.push_back(center);
		center_vertex.emplace(key, id);
		return id;
	}

	void emit_fan(ivec3 const& cell, int loop_id)
	{
		cell_data_t const& data = cells.at(cell_index(cell));
		std::vector<int> loop = data.loops[static_cast<std::size_t>(loop_id)];

		int const center = center_vertex_for(cell, loop_id);
		std::vector<int> ring(loop.size());
		for (std::size_t i = 0; i < loop.size(); ++i)
			ring[i] = intersection_vertex(cell, loop[i]);

		// Orient the fan so its normal points from the negative side to the
		// positive side. Use the aggregate fan normal (robust for large loops)
		// and check it against the negative-to-positive direction of the
		// first loop edge; fall back to that edge's own triangle normal if
		// the aggregate happens to cancel to zero.
		int const edge0 = loop[0];
		std::size_t const c0 = k_edge_corners[edge0][0];
		std::size_t const c1 = k_edge_corners[edge0][1];
		bool const first_is_negative = data.values[c0] < isovalue;
		std::size_t const neg_corner = first_is_negative ? c0 : c1;
		std::size_t const pos_corner = first_is_negative ? c1 : c0;
		auto const neg_offset = corner_offset(neg_corner);
		auto const pos_offset = corner_offset(pos_corner);
		Eigen::RowVector3d const neg_world = sample_world(
			cell.a[0] + neg_offset[0], cell.a[1] + neg_offset[1], cell.a[2] + neg_offset[2]);
		Eigen::RowVector3d const pos_world = sample_world(
			cell.a[0] + pos_offset[0], cell.a[1] + pos_offset[1], cell.a[2] + pos_offset[2]);
		Eigen::RowVector3d const directed = pos_world - neg_world;

		Eigen::RowVector3d aggregate(0.0, 0.0, 0.0);
		for (std::size_t i = 0; i < ring.size(); ++i)
		{
			Eigen::RowVector3d const a = vertices[ring[i]] - vertices[center];
			Eigen::RowVector3d const b =
				vertices[ring[(i + 1) % ring.size()]] - vertices[center];
			aggregate += a.cross(b);
		}
		double orientation_dot = aggregate.dot(directed);
		if (orientation_dot == 0.0)
		{
			Eigen::RowVector3d const a = vertices[ring[0]] - vertices[center];
			Eigen::RowVector3d const b = vertices[ring[1]] - vertices[center];
			orientation_dot = a.cross(b).dot(directed);
		}
		if (orientation_dot < 0.0)
			std::reverse(ring.begin() + 1, ring.end());

		for (std::size_t i = 0; i < ring.size(); ++i)
		{
			int const v1 = ring[i];
			int const v2 = ring[(i + 1) % ring.size()];
			faces.emplace_back(center, v1, v2);
		}
	}

	void traverse(ivec3 const& seed_cell, int seed_local_edge)
	{
		struct job_t
		{
			ivec3 cell;
			int loop_id;
		};
		std::queue<job_t> queue;
		std::unordered_map<std::uint64_t, unsigned char> visited;

		cell_data_t const& seed_data = decode_cell(seed_cell);
		int const seed_loop = seed_data.edge_to_loop[seed_local_edge];
		if (seed_loop < 0)
			throw std::invalid_argument("surface_component: seed edge is not a crossing edge");
		queue.push({seed_cell, seed_loop});

		while (!queue.empty())
		{
			job_t const job = queue.front();
			queue.pop();

			std::uint64_t const visit_key =
				cell_index(job.cell) * 16ull + static_cast<std::uint64_t>(job.loop_id);
			if (visited.count(visit_key) != 0)
				continue;
			visited.emplace(visit_key, 1);

			// decode_cell may insert into the cell map and rehash it, so do
			// not hold a reference to the current cell's data across calls;
			// take a private copy of the loop (at most twelve edge ids).
			std::size_t const job_id = cell_index(job.cell);
			std::vector<int> const loop =
				cells.at(job_id).loops[static_cast<std::size_t>(job.loop_id)];

			emit_fan(job.cell, job.loop_id);

			// Every adjacency of a loop node lies on one of the cell faces;
			// cross only the arc that belongs to this loop.
			for (int const local_edge : loop)
			{
				for (face_layout_t const& face : k_faces)
				{
					bool const bounds_edge =
						face.edges[0] == local_edge || face.edges[1] == local_edge ||
						face.edges[2] == local_edge || face.edges[3] == local_edge;
					if (!bounds_edge)
						continue;

					std::array<std::pair<int, int>, 2> const arcs =
						face_arcs(job.cell, cells.at(job_id), face);
					int other = -1;
					for (auto const& arc : arcs)
					{
						if (arc.first == local_edge)
							other = arc.second;
						else if (arc.second == local_edge)
							other = arc.first;
					}
					if (other < 0)
						continue; // face arc absent at this crossing

					ivec3 neighbor = job.cell;
					if (face.sign == 0)
					{
						if (neighbor.a[face.axis] == 0)
							continue; // open domain boundary, no cap
						--neighbor.a[face.axis];
					}
					else
					{
						++neighbor.a[face.axis];
						if (!inside(neighbor))
							continue; // open domain boundary, no cap
					}

					edge_key_t const global_arc_edge = global_edge_of(job.cell, other);
					decode_cell(neighbor);
					cell_data_t const& neighbor_data = cells.at(cell_index(neighbor));
					int const neighbor_edge = local_edge_for_global(neighbor, global_arc_edge);
					if (neighbor_edge < 0 ||
						(neighbor_data.mask & (std::uint16_t{1} << neighbor_edge)) == 0)
					{
						throw std::logic_error(
							"surface_component: shared face arc missing in neighbor cell");
					}
					int const neighbor_loop = neighbor_data.edge_to_loop[neighbor_edge];
					queue.push({neighbor, neighbor_loop});
				}
			}
		}
	}
};

// Cell whose interior contains the seed edge: along the edge axis the cell
// index is the lower endpoint index; on the other axes it is one below,
// clamped to the domain (the seed has already been range-checked).
ivec3 seed_cell_of(grid_edge_t const& seed)
{
	ivec3 cell{};
	std::size_t const coords[3] = {seed.x, seed.y, seed.z};
	for (int axis = 0; axis < 3; ++axis)
	{
		if (axis == seed.axis)
			cell.a[axis] = coords[axis];
		else
			cell.a[axis] = coords[axis] == 0 ? 0 : coords[axis] - 1;
	}
	return cell;
}

} // namespace

surface_component_result_t surface_component(
	std::function<float(float x, float y, float z)> const& implicit_function,
	regular_grid_t const& grid,
	grid_edge_t const& seed,
	float const isovalue,
	std::size_t const max_cells)
{
	if (!std::isfinite(grid.dx) || grid.dx <= 0.f ||
		!std::isfinite(grid.dy) || grid.dy <= 0.f ||
		!std::isfinite(grid.dz) || grid.dz <= 0.f)
	{
		throw std::invalid_argument(
			"surface_component: grid spacing must be finite and positive (got dx=" +
			std::to_string(grid.dx) + ", dy=" + std::to_string(grid.dy) +
			", dz=" + std::to_string(grid.dz) + ")");
	}
	if (grid.sx < 1 || grid.sy < 1 || grid.sz < 1)
	{
		throw std::invalid_argument(
			"surface_component: grid cell counts must each be at least 1 (got sx=" +
			std::to_string(grid.sx) + ", sy=" + std::to_string(grid.sy) +
			", sz=" + std::to_string(grid.sz) + ")");
	}
	if (!std::isfinite(grid.x) || !std::isfinite(grid.y) || !std::isfinite(grid.z))
	{
		throw std::invalid_argument("surface_component: grid origin must be finite");
	}
	if (!std::isfinite(isovalue))
		throw std::invalid_argument("surface_component: isovalue must be finite");
	if (max_cells == 0)
		throw std::invalid_argument("surface_component: max_cells must be positive");
	if (seed.axis < 0 || seed.axis > 2)
	{
		throw std::invalid_argument(
			"surface_component: seed axis must be 0, 1 or 2 (got " +
			std::to_string(seed.axis) + ")");
	}

	std::size_t const dims[3] = {grid.sx, grid.sy, grid.sz};
	std::size_t const coords[3] = {seed.x, seed.y, seed.z};
	for (int axis = 0; axis < 3; ++axis)
	{
		// Along the edge axis the upper endpoint must stay inside the samples.
		std::size_t const limit = dims[axis] - (axis == seed.axis ? 1 : 0);
		if (coords[axis] > limit)
		{
			throw std::invalid_argument(
				"surface_component: seed edge (" + std::to_string(seed.x) + ", " +
				std::to_string(seed.y) + ", " + std::to_string(seed.z) +
				", axis=" + std::to_string(seed.axis) + ") lies outside the grid");
		}
	}

	sampler_t sampler(implicit_function, grid, isovalue);
	float const low_value = sampler.sample(seed.x, seed.y, seed.z);
	std::size_t upper[3] = {seed.x, seed.y, seed.z};
	++upper[seed.axis];
	float const high_value = sampler.sample(upper[0], upper[1], upper[2]);
	bool const opposite_signs =
		(low_value < isovalue && high_value > isovalue) ||
		(low_value > isovalue && high_value < isovalue);
	if (!opposite_signs)
	{
		throw std::invalid_argument(
			"surface_component: seed edge (" + std::to_string(seed.x) + ", " +
			std::to_string(seed.y) + ", " + std::to_string(seed.z) +
			", axis=" + std::to_string(seed.axis) +
			") endpoints do not straddle the isovalue");
	}

	ivec3 const seed_cell = seed_cell_of(seed);
	edge_key_t const seed_key{seed.x, seed.y, seed.z, seed.axis};
	int const seed_local_edge = local_edge_for_global(seed_cell, seed_key);
	if (seed_local_edge < 0)
		throw std::logic_error("surface_component: seed edge missing from seed cell");

	traversal_t traversal{grid, sampler, isovalue, max_cells, {}, {}, {}, {}, {}, {}, 0};
	traversal.traverse(seed_cell, seed_local_edge);

	surface_component_result_t result;
	result.mesh.V.resize(static_cast<Eigen::Index>(traversal.vertices.size()), 3);
	result.mesh.F.resize(static_cast<Eigen::Index>(traversal.faces.size()), 3);
	for (std::size_t i = 0; i < traversal.vertices.size(); ++i)
		result.mesh.V.row(static_cast<Eigen::Index>(i)) = traversal.vertices[i];
	for (std::size_t i = 0; i < traversal.faces.size(); ++i)
		result.mesh.F.row(static_cast<Eigen::Index>(i)) = traversal.faces[i];
	result.patch_cells = std::move(traversal.patch_cells);
	result.decoded_cell_count = traversal.decoded_cells;
	result.callback_count = sampler.call_count();
	return result;
}

} // namespace isosurface
