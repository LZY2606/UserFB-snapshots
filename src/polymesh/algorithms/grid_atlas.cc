#include <polymesh/algorithms/grid_atlas.hh>

#include <cmath>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>

#include <polymesh/assert.hh>

namespace polymesh
{

using namespace detail::grid_quotient;

namespace
{

bool finite_pos(std::array<double, 3> const& p)
{
    return std::isfinite(p[0]) && std::isfinite(p[1]) && std::isfinite(p[2]);
}

/// Oriented unit geometric normal of the triangle (a,b,c) in ring order.
std::array<double, 3> triangle_normal(std::array<double, 3> const& a,
                                     std::array<double, 3> const& b,
                                     std::array<double, 3> const& c)
{
    double e1x = b[0] - a[0], e1y = b[1] - a[1], e1z = b[2] - a[2];
    double e2x = c[0] - a[0], e2y = c[1] - a[1], e2z = c[2] - a[2];
    double nx = e1y * e2z - e1z * e2y;
    double ny = e1z * e2x - e1x * e2z;
    double nz = e1x * e2y - e1y * e2x;
    double len = std::sqrt(nx * nx + ny * ny + nz * nz);
    if (!(len > 0.0) || !std::isfinite(len))
        throw std::invalid_argument("grid_atlas: degenerate source triangle (zero geometric normal)");
    return {{nx / len, ny / len, nz / len}};
}

/// Non-degeneracy check with the mandated 1e-10 relative tolerance.
bool triangle_degenerate(std::array<double, 3> const& a,
                         std::array<double, 3> const& b,
                         std::array<double, 3> const& c)
{
    double e1x = b[0] - a[0], e1y = b[1] - a[1], e1z = b[2] - a[2];
    double e2x = c[0] - a[0], e2y = c[1] - a[1], e2z = c[2] - a[2];
    double nx = e1y * e2z - e1z * e2y;
    double ny = e1z * e2x - e1x * e2z;
    double nz = e1x * e2y - e1y * e2x;
    double cross_len = std::sqrt(nx * nx + ny * ny + nz * nz);
    double l1 = std::sqrt(e1x * e1x + e1y * e1y + e1z * e1z);
    double l2 = std::sqrt(e2x * e2x + e2y * e2y + e2z * e2z);
    return cross_len <= 1e-10 * std::max(1.0, l1 * l2);
}

std::array<double, 3> bary_position(detail::grid_quotient::QuadCornerSource const& src,
                                   std::array<int, 3> const& vertex_slots,
                                   std::vector<std::array<double, 3>> const& positions)
{
    std::array<double, 3> p{{0.0, 0.0, 0.0}};
    for (int k = 0; k < 3; ++k)
    {
        int slot = vertex_slots[k];
        if (slot < 0 || slot >= (int)positions.size())
            throw std::invalid_argument("grid_atlas: cached barycentric source has bad vertex slot");
        double w = src.bary[k];
        for (int d = 0; d < 3; ++d) p[d] += w * positions[slot][d];
    }
    if (!finite_pos(p)) throw std::invalid_argument("grid_atlas: non-finite updated position");
    return p;
}

/// Converts a native pm assertion into a catchable invalid_argument instead
/// of the default abort, so malformed quotients are rejected cleanly.
struct AssertionToInvalidArgument
{
    static void handler(detail::assertion_info const& info)
    {
        throw std::invalid_argument(std::string("grid_atlas: native mesh constraint violated: ") +
                                    info.expr);
    }
    AssertionToInvalidArgument() { set_assertion_handler(&AssertionToInvalidArgument::handler); }
    ~AssertionToInvalidArgument() { set_assertion_handler(nullptr); }
};

/// Assembles a fresh immutable result from the cached quotient recipe and the
/// current source positions. Never re-clips or re-stitches.
std::shared_ptr<grid_atlas_result> publish_result(GridQuotient const& q,
                                                  std::vector<std::array<double, 3>> const& positions)
{
    AssertionToInvalidArgument guard;
    auto r = std::make_shared<grid_atlas_result>();

    // ---------------- quad mesh -------------------------------------------
    std::vector<vertex_handle> quad_vertices(q.node_source.size());
    for (size_t n = 0; n < q.node_source.size(); ++n)
        quad_vertices[n] = r->quad_mesh.vertices().add();

    for (auto const& qd : q.quads)
    {
        r->quad_mesh.faces().add(quad_vertices[qd.node[0]], quad_vertices[qd.node[1]],
                                 quad_vertices[qd.node[2]], quad_vertices[qd.node[3]]);
    }
    r->quad_mesh.assert_consistency();

    r->quad_positions = r->quad_mesh.vertices().make_attribute<std::array<double, 3>>();
    for (size_t n = 0; n < q.node_source.size(); ++n)
    {
        auto const& src = q.node_source[n];
        r->quad_positions[quad_vertices[n]] =
            bary_position(src, q.face_vertices[src.face], positions);
    }

    r->quad_fragments.resize(q.quads.size());
    r->quad_corner_sources.resize(q.quads.size());
    for (size_t qi = 0; qi < q.quads.size(); ++qi)
    {
        auto const& qd = q.quads[qi];
        r->quad_fragments[qi].reserve(qd.frags.size());
        for (int fid : qd.frags)
        {
            Fragment const& fr = q.fragments[fid];
            grid_atlas_fragment_info info;
            info.source_face = q.face_slots[fr.face];
            info.area = fr.area;
            r->quad_fragments[qi].push_back(info);
        }
        // Report corner sources in the actual face-ring order observed through
        // the native Mesh (the stored ring start may rotate onto a boundary
        // halfedge after neighboring faces were added).
        face_handle qf = r->quad_mesh.handle_of(face_index(static_cast<int>(qi)));
        int k = 0;
        for (halfedge_handle h : qf.halfedges())
        {
            int node = h.vertex_to().idx.value; // pm vertex slot == compact node id
            QuadCornerSource const& src = q.node_source[node];
            grid_atlas_corner_source cs;
            cs.source_face = q.face_slots[src.face];
            cs.barycentric = src.bary;
            r->quad_corner_sources[qi][static_cast<size_t>(k)] = cs;
            ++k;
        }
    }

    // ---------------- render mesh -----------------------------------------
    std::vector<vertex_handle> render_vertices(q.render_nodes.size());
    for (size_t n = 0; n < q.render_nodes.size(); ++n)
        render_vertices[n] = r->render_mesh.vertices().add();

    std::vector<face_handle> render_faces(q.render_tris.size());
    for (size_t ti = 0; ti < q.render_tris.size(); ++ti)
    {
        RenderTri const& rt = q.render_tris[ti];
        render_faces[ti] = r->render_mesh.faces().add(render_vertices[rt.node[0]],
                                                      render_vertices[rt.node[1]],
                                                      render_vertices[rt.node[2]]);
    }
    r->render_mesh.assert_consistency();

    r->render_positions = r->render_mesh.vertices().make_attribute<std::array<double, 3>>();
    for (size_t n = 0; n < q.render_nodes.size(); ++n)
    {
        RenderNode const& rn = q.render_nodes[n];
        QuadCornerSource src;
        src.face = rn.face;
        src.bary = rn.bary;
        r->render_positions[render_vertices[n]] =
            bary_position(src, q.face_vertices[rn.face], positions);
    }

    r->render_uv = r->render_mesh.halfedges().make_attribute<std::array<double, 2>>();
    r->render_normals = r->render_mesh.halfedges().make_attribute<std::array<double, 3>>();
    r->render_quad = r->render_mesh.faces().make_attribute<std::size_t>();

    for (size_t ti = 0; ti < q.render_tris.size(); ++ti)
    {
        RenderTri const& rt = q.render_tris[ti];
        auto const& vs = q.face_vertices[rt.face];
        std::array<double, 3> n = triangle_normal(positions[vs[0]], positions[vs[1]], positions[vs[2]]);

        face_handle f = render_faces[ti];
        for (halfedge_handle h : f.halfedges())
        {
            // Map the ring corner back to the emission corner by vertex slot
            // (the native ring start can be rotated after neighbor insertion).
            int vn = h.vertex_to().idx.value; // pm render vertex slot == rnode id
            int k = 0;
            while (k < 3 && rt.node[k] != vn) ++k;
            if (k >= 3) throw std::invalid_argument("grid_atlas: render face corner mapping failed");
            r->render_uv[h] = rt.uv[k];
            r->render_normals[h] = n;
        }
        r->render_quad[f] = static_cast<std::size_t>(rt.quad);
    }
    r->render_mesh.assert_consistency();

    return r;
}

} // namespace

// ===========================================================================
// grid_atlas_session
// ===========================================================================

grid_atlas_session::grid_atlas_session(Mesh const& mesh,
                                       vertex_attribute<std::array<double, 3>> const& position,
                                       halfedge_attribute<std::array<double, 2>> const& uv,
                                       halfedge_attribute<std::array<int, 3>> const& transition,
                                       std::size_t fragment_budget)
{
    if (fragment_budget == 0)
        throw std::invalid_argument("grid_atlas_session: fragment budget must be greater than zero");

    QInput input;
    input.fragment_budget = fragment_budget;

    int max_vertex_slot = -1;
    int max_halfedge_slot = -1;
    for (vertex_handle v : mesh.vertices()) max_vertex_slot = std::max(max_vertex_slot, v.idx.value);
    for (halfedge_handle h : mesh.halfedges()) max_halfedge_slot = std::max(max_halfedge_slot, h.idx.value);

    input.vertex_pos.assign(static_cast<size_t>(max_vertex_slot + 1), std::array<double, 3>{{0, 0, 0}});
    input.vertex_known.assign(static_cast<size_t>(max_vertex_slot + 1), 0);
    for (vertex_handle v : mesh.vertices())
    {
        std::array<double, 3> p = position[v];
        if (!finite_pos(p)) throw std::invalid_argument("grid_atlas_session: non-finite source position");
        input.vertex_pos[v.idx.value] = p;
        input.vertex_known[v.idx.value] = 1;
    }

    input.trans.assign(static_cast<size_t>(max_halfedge_slot + 1), Xf{0, 0, 0});
    for (halfedge_handle h : mesh.halfedges())
    {
        std::array<int, 3> t = transition[h];
        input.trans[h.idx.value] = Xf{t[0], t[1], t[2]};
    }

    for (face_handle f : mesh.faces())
    {
        QFace qf;
        qf.face_slot = f.idx.value;
        int ring_count = 0;
        for (halfedge_handle h : f.halfedges())
        {
            if (ring_count >= 3)
                throw std::invalid_argument("grid_atlas_session: only triangular source faces are supported");
            qf.he[ring_count] = h.idx.value;
            vertex_handle vto = h.vertex_to();
            qf.c[ring_count].vertex_slot = vto.idx.value;
            qf.c[ring_count].uv = uv[h]; // corner identity is h.vertex_to()
            ++ring_count;
        }
        if (ring_count != 3)
            throw std::invalid_argument("grid_atlas_session: only triangular source faces are supported");
        input.faces.push_back(qf);
    }

    // cyclic outgoing-halfedge rings for interior-vertex holonomy checks
    for (vertex_handle v : mesh.vertices())
    {
        QVertexRing vr;
        vr.vertex_slot = v.idx.value;
        vr.interior = !v.is_boundary();
        if (!v.is_isolated())
        {
            halfedge_handle h0 = v.any_outgoing_halfedge();
            if (h0.is_valid())
            {
                halfedge_handle h = h0;
                int guard = 0;
                do
                {
                    vr.he_ring.push_back(h.idx.value);
                    h = h.opposite().next();
                    if (++guard > 100000)
                        throw std::invalid_argument("grid_atlas_session: vertex ring traversal did not close");
                } while (h != h0);
            }
        }
        input.vertex_rings.push_back(vr);
    }

    // initial positions must be finite and non-degenerate
    for (QFace const& qf : input.faces)
    {
        auto const& a = input.vertex_pos[qf.c[0].vertex_slot];
        auto const& b = input.vertex_pos[qf.c[1].vertex_slot];
        auto const& c = input.vertex_pos[qf.c[2].vertex_slot];
        if (triangle_degenerate(a, b, c))
            throw std::invalid_argument("grid_atlas_session: source triangle is degenerate");
    }

    // Partition + quotient (the only build that counts).
    m_quotient = std::make_unique<GridQuotient>(detail::grid_quotient::build_grid_quotient(input));
    m_source_positions = input.vertex_pos;
    m_vertex_known = input.vertex_known;
    m_partition_build_count = m_quotient->partition_build_count;

    // First published result; any assembly/consistency failure throws here and
    // no session is handed to the caller.
    m_result = publish_result(*m_quotient, m_source_positions);
}

grid_atlas_session::~grid_atlas_session() = default;

std::shared_ptr<grid_atlas_result const> grid_atlas_session::result() const { return m_result; }

std::size_t grid_atlas_session::quad_count() const { return m_quotient->quads.size(); }

std::size_t grid_atlas_session::partition_build_count() const { return m_partition_build_count; }

void grid_atlas_session::update_positions(std::vector<std::pair<int, std::array<double, 3>>> edits)
{
    if (!m_quotient) throw std::invalid_argument("grid_atlas_session: session has no quotient");

    std::vector<std::array<double, 3>> next = m_source_positions;
    for (auto const& edit : edits)
    {
        int slot = edit.first;
        std::array<double, 3> const& p = edit.second;
        if (slot < 0 || slot >= (int)m_vertex_known.size() || !m_vertex_known[slot])
            throw std::invalid_argument("grid_atlas_session: update_positions references unknown source vertex slot");
        if (!finite_pos(p))
            throw std::invalid_argument("grid_atlas_session: update_positions contains a non-finite position");
        next[slot] = p; // sequential assignment makes the last duplicate win
    }

    // Validate the whole edited surface before publishing anything.
    for (auto const& vs : m_quotient->face_vertices)
    {
        if (triangle_degenerate(next[vs[0]], next[vs[1]], next[vs[2]]))
            throw std::invalid_argument("grid_atlas_session: edited positions make a source triangle degenerate");
    }

    // Build the replacement result from the cached recipe only. If assembly
    // throws, m_source_positions and m_result are left untouched.
    std::shared_ptr<grid_atlas_result> fresh = publish_result(*m_quotient, next);

    m_source_positions.swap(next);
    m_result = std::move(fresh);
}

} // namespace polymesh
