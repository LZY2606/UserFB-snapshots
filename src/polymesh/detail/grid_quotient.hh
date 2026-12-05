#pragma once

// Cross-chart grid-cell quotient construction for pm::grid_atlas_session.
//
// This header contains the deterministic, dependency-free (apart from the C++
// standard library) partition + connection-quotient machinery:
//
//   1. every source triangle is clipped by the integer grid lines of its own
//      UV frame into convex fragments,
//   2. fragments are matched along real source edges using the declared
//      rotation/translation transitions,
//   3. fragment components become the output unit grid cells and lattice
//      occurrences are unioned into quotient grid corners,
//   4. the native-pm::Mesh representability of the resulting quotient is
//      simulated before any output mesh is assembled.
//
// Everything here is pure data / pure functions so that grid_atlas.cc can
// snapshot a live pm::Mesh and assemble the two output meshes from the
// returned recipe without re-running the partition on position updates.

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace polymesh::detail::grid_quotient
{

using V2 = std::array<double, 2>;
using I2 = std::array<int, 2>;

/// Integer affine chart transform: dst = R_r * src + (tx, ty).
/// R_r is the counter-clockwise rotation by r * 90 degrees, r in 0..3.
struct Xf
{
    int r = 0;
    int tx = 0;
    int ty = 0;
};

// ---------------------------------------------------------------------------
// numerical helpers
// ---------------------------------------------------------------------------

constexpr double kRelTol = 1e-10;
constexpr long long kCoordLimit = 1'000'000;
constexpr int kMaxCellsPerFace = 4096;

V2 xf_apply(Xf const& t, V2 p);
I2 xf_apply_i(Xf const& t, I2 p);
Xf xf_inverse(Xf const& t);
/// exact integer equality (reverse transitions must be exactly inverse)
bool xf_equal(Xf const& a, Xf const& b);

double v2_cross(V2 const& a, V2 const& b);
double v2_sub_cross(V2 const& a, V2 const& b, V2 const& c); // (b-a) x (c-a)
bool v2_finite(V2 const& p);

/// relative comparison with the mandated 1e-10 tolerance
bool rel_close(double a, double b);
bool rel_close(V2 const& a, V2 const& b);

/// Snap a coordinate to the nearest integer when the grid-line hit is within
/// the relative tolerance. Returns false when no integer is close enough.
bool snap_integer(double x, int& out);

/// Compose A after B: result(p) = A(B(p)). Accumulates in 64 bit.
Xf xf_compose(Xf const& a, Xf const& b);

// ---------------------------------------------------------------------------
// Snapshot of the source surface (all slot numbers are construction-time
// pm primitive index values; the builder never touches the live mesh)
// ---------------------------------------------------------------------------

struct QCorner
{
    int vertex_slot = -1;
    V2 uv{{0.0, 0.0}};
};

struct QFace
{
    int face_slot = -1;
    /// halfedge slots in face ring order; he[i].vertex_to() is corner c[i]
    std::array<int, 3> he{{-1, -1, -1}};
    std::array<QCorner, 3> c;
};

struct QVertexRing
{
    int vertex_slot = -1;
    /// outgoing halfedge slots around the vertex in cyclic order
    std::vector<int> he_ring;
    /// true for vertices whose link is a closed cycle (interior source vertex)
    bool interior = false;
};

struct QInput
{
    std::vector<QFace> faces;
    std::vector<QVertexRing> vertex_rings;
    /// source positions indexed by source vertex slot
    std::vector<std::array<double, 3>> vertex_pos;
    std::vector<unsigned char> vertex_known;
    /// transition per halfedge slot (indexed by halfedge index value)
    std::vector<Xf> trans;
    size_t fragment_budget = 0;
};

// ---------------------------------------------------------------------------
// Built recipe
// ---------------------------------------------------------------------------

/// A polygon vertex of a clipped fragment with its cached barycentric source
/// and its render-quotient key.
struct FV
{
    V2 uv{{0.0, 0.0}};
    std::array<double, 3> bary{{0.0, 0.0, 0.0}};

    /// render point key kind
    int key_kind = 0; /// 0: source vertex (key_a = vertex slot)
    /// 1: cut on a source edge (key_a = edge id, key_b = edge point cluster)
    /// 2: integer grid point inside one source face (key_a = face index,
    ///    key_b = packed (ix,iy))
    int key_a = -1;
    std::int64_t key_b = -1;

    double edge_t = 0.0; /// canonical parameter along a source edge (kind 1)

    int rnode = -1; /// assigned render node id
};

struct Fragment
{
    int id = -1;
    int face = -1;        /// index into QInput::faces
    int ci = 0;           /// unit cell lower-left x in the face UV frame
    int cj = 0;           /// unit cell lower-left y
    std::vector<FV> v;    /// polygon, CCW in UV space, de-duplicated
    double area = 0.0;    /// abs shoelace area (== local cell area contribution)
    int quad = -1;        /// owning output quad id
    int orient_sign = 1;  /// +1 when UV corner winding agrees with face ring
};

struct QuadCornerSource
{
    int face = -1; /// QInput::faces index (publicly reported as source face slot)
    std::array<double, 3> bary{{0.0, 0.0, 0.0}};
};

struct Quad
{
    /// compact quotient node ids for corners [BL, BR, TR, TL] of the
    /// canonical cell occurrence, in CCW order
    std::array<int, 4> node{{-1, -1, -1, -1}};
    std::vector<int> frags; /// fragment ids, deterministic order
    double area_sum = 0.0;
};

struct RenderNode
{
    int face = -1;                       /// representative source face index
    std::array<double, 3> bary{{0, 0, 0}}; /// cached barycentric source
};

struct RenderTri
{
    std::array<int, 3> node{{-1, -1, -1}}; /// render node ids, emission order
    std::array<V2, 3> uv;                  /// per-corner UV in source face frame
    int face = -1; /// source face index (owns the geometric normal)
    int quad = -1; /// output quad id
};

struct GridQuotient
{
    std::vector<Fragment> fragments;
    std::vector<Quad> quads;

    /// compact quotient grid nodes (quad_mesh vertices), deterministic order
    std::vector<QuadCornerSource> node_source;

    std::vector<RenderNode> render_nodes;
    std::vector<RenderTri> render_tris;

    /// source vertex slots per QInput face (for position/normal rebuilds)
    std::vector<std::array<int, 3>> face_vertices;
    /// construction-time pm face slot per QInput face (public source face id)
    std::vector<int> face_slots;

    /// number of successful partition+stitch builds (always 1 per session)
    size_t partition_build_count = 1;
};

/// Runs the full parameter partition and connection quotient.
/// Throws std::invalid_argument (with an explanatory message) on every
/// rejected input; on success returns a complete recipe ready for assembly.
GridQuotient build_grid_quotient(QInput const& input);

} // namespace polymesh::detail::grid_quotient
