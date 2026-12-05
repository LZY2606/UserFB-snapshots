#pragma once

#include <array>
#include <cstddef>
#include <memory>
#include <utility>
#include <vector>

#include <polymesh/Mesh.hh>
#include <polymesh/attributes.hh>
#include <polymesh/detail/grid_quotient.hh>

namespace polymesh
{

/// One source-face fragment contributing to an output grid cell.
struct grid_atlas_fragment_info
{
    /// construction-time source face slot (pm::face_index::value)
    int source_face = -1;
    /// fragment area measured in the quad's local unit-grid coordinates;
    /// the areas of all fragments of one quad sum to 1
    double area = 0.0;
};

/// Cached barycentric source of one grid corner.
struct grid_atlas_corner_source
{
    /// construction-time source face slot (pm::face_index::value)
    int source_face = -1;
    /// three-component barycentric coordinates inside that source triangle
    std::array<double, 3> barycentric{{0.0, 0.0, 0.0}};
};

/// Immutable result of a successful grid-atlas construction.
///
/// The object owns both output meshes and all attributes bound to them; the
/// session keeps a cached partition/quotient recipe so that position updates
/// only re-evaluate the cached barycentric sources.
struct grid_atlas_result
{
    /// One quad per complete unit grid cell of the connection quotient.
    Mesh quad_mesh;
    /// Positions indexed by quad_mesh vertex slots (quotient grid nodes).
    vertex_attribute<std::array<double, 3>> quad_positions;

    /// Per quad (in quad_mesh face order): the source fragments and their
    /// local-coordinate areas (sum == 1).
    std::vector<std::vector<grid_atlas_fragment_info>> quad_fragments;
    /// Per quad corner (in quad face ring order, matching the four vertices):
    /// the retained source face and barycentric source.
    std::vector<std::array<grid_atlas_corner_source, 4>> quad_corner_sources;

    /// Re-triangulation of all clipped fragments that preserves every
    /// polyline produced by the original source triangle edges.
    Mesh render_mesh;
    /// Positions indexed by render_mesh vertex slots.
    vertex_attribute<std::array<double, 3>> render_positions;
    /// Per render halfedge: UV interpolated in the owning source face frame.
    halfedge_attribute<std::array<double, 2>> render_uv;
    /// Per render halfedge: oriented unit geometric normal of the owning
    /// source face (recomputed on position updates).
    halfedge_attribute<std::array<double, 3>> render_normals;
    /// Render face -> quad id (quad_mesh face slot).
    face_attribute<std::size_t> render_quad;
};

/// Builds a grid atlas (quad mesh + crease-preserving render mesh) from a
/// consistently oriented manifold triangle surface with per-corner UVs and
/// halfedge chart transitions.
///
/// The session takes its own snapshot of every input value, so releasing or
/// compactifying the source Mesh afterwards does not affect results.
class grid_atlas_session
{
public:
    grid_atlas_session(Mesh const& mesh,
                       vertex_attribute<std::array<double, 3>> const& position,
                       halfedge_attribute<std::array<double, 2>> const& uv,
                       halfedge_attribute<std::array<int, 3>> const& transition,
                       std::size_t fragment_budget);
    ~grid_atlas_session();

    grid_atlas_session(grid_atlas_session const&) = delete;
    grid_atlas_session& operator=(grid_atlas_session const&) = delete;
    grid_atlas_session(grid_atlas_session&&) = delete;
    grid_atlas_session& operator=(grid_atlas_session&&) = delete;

    /// Latest published result. Each successful update produces a new result
    /// object; previously returned shared pointers stay unchanged.
    std::shared_ptr<grid_atlas_result const> result() const;

    /// Updates source positions by construction-time source vertex slot.
    /// Repeated slots inside one edit vector take the last value.
    /// Only cached barycentric sources and geometric normals are re-evaluated;
    /// the parameter partition and cell quotient are never rebuilt.
    /// A degenerate/non-finite edit throws std::invalid_argument and leaves
    /// the previous result intact.
    void update_positions(std::vector<std::pair<int, std::array<double, 3>>> edits);

    /// Number of output quads (grid cells).
    std::size_t quad_count() const;

    /// Number of successful parameter partition + quotient builds.
    /// Equals 1 after construction and is unchanged by position updates.
    std::size_t partition_build_count() const;

private:
    std::unique_ptr<detail::grid_quotient::GridQuotient> m_quotient;
    std::vector<std::array<double, 3>> m_source_positions;
    std::vector<unsigned char> m_vertex_known;
    std::shared_ptr<grid_atlas_result> m_result;
    std::size_t m_partition_build_count = 0;
};

} // namespace polymesh
