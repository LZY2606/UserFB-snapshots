// grid_atlas example: builds a small surface with a chart seam that carries a
// 90 degree rotation plus an integer translation, constructs a grid atlas
// session, moves a source vertex through the cached barycentric sources, and
// writes the crease-preserving render mesh to the OBJ path given in argv[1].
//
// Build (see task_support/link.sh):
//   c++ -std=c++17 -I. -Isrc -Ivendor/clean-core/src \
//     examples/grid_atlas.cpp .task-build/{mesh,assert,debug,obj,grid,quotient}.o \
//     -o .task-build/example
//   .task-build/example .task-build/grid.obj

#include <polymesh/algorithms/grid_atlas.hh>
#include <polymesh/formats/obj.hh>
#include <polymesh/Mesh.hh>

#include <array>
#include <cmath>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace pm = polymesh;
using Vec3 = std::array<double, 3>;
using Vec2 = std::array<double, 2>;
using Xf = std::array<int, 3>; // {r, tx, ty}

namespace
{
double rot_component(int r, double x, double y, bool x_out)
{
    switch (r & 3)
    {
    case 0: return x_out ? x : y;
    case 1: return x_out ? -y : x;  // R_1(x,y) = (-y, x)
    case 2: return x_out ? -x : -y;
    default: return x_out ? y : -x; // R_3(x,y) = (y, -x)
    }
}

Vec2 apply_xf(Xf const& t, Vec2 p)
{
    return {{rot_component(t[0], p[0], p[1], true) + t[1],
             rot_component(t[0], p[0], p[1], false) + t[2]}};
}

bool near_int(double v, int& out)
{
    double n = std::round(v);
    if (std::abs(v - n) > 1e-9) return false;
    out = static_cast<int>(n);
    return true;
}

// Solves the integer grid transform T mapping the opposite face UV endpoints
// (b_to, b_from) onto this halfedge's endpoints (a_from, a_to):
//   T(b_to)   == a_from   (shared vertex at h.vertex_from)
//   T(b_from) == a_to     (shared vertex at h.vertex_to)
bool solve_transition(Vec2 a_to, Vec2 a_from, Vec2 b_to, Vec2 b_from, Xf& out)
{
    for (int r = 0; r < 4; ++r)
    {
        Xf cand{r, 0, 0};
        Vec2 rb = apply_xf(cand, b_to);
        int tx, ty;
        if (!near_int(a_from[0] - rb[0], tx) || !near_int(a_from[1] - rb[1], ty)) continue;
        cand[1] = tx;
        cand[2] = ty;
        Vec2 c1 = apply_xf(cand, b_from);
        if (std::abs(c1[0] - a_to[0]) > 1e-9 || std::abs(c1[1] - a_to[1]) > 1e-9) continue;
        out = cand;
        return true;
    }
    return false;
}

struct ExampleSurface
{
    pm::Mesh mesh;
    pm::vertex_attribute<Vec3> position = mesh.vertices().make_attribute<Vec3>();
    pm::halfedge_attribute<Vec2> uv = mesh.halfedges().make_attribute<Vec2>();
    pm::halfedge_attribute<Xf> transition = mesh.halfedges().make_attribute<Xf>(Xf{{0, 0, 0}});

    std::vector<Vec3> positions;

    int add_vertex(Vec3 p)
    {
        auto h = mesh.vertices().add();
        position[h] = p;
        positions.push_back(p);
        return h.idx.value;
    }

    void add_triangle(int v0, int v1, int v2, Vec2 u0, Vec2 u1, Vec2 u2)
    {
        mesh.faces().add(mesh.handle_of(pm::vertex_index(v0)),
                         mesh.handle_of(pm::vertex_index(v1)),
                         mesh.handle_of(pm::vertex_index(v2)));
        // UVs are assigned after all faces exist, keyed by each halfedge's
        // destination vertex (the native ring start may rotate).
        face_verts.push_back({v0, v1, v2});
        face_uvs.push_back({u0, u1, u2});
    }

    std::vector<std::array<int, 3>> face_verts;
    std::vector<std::array<Vec2, 3>> face_uvs;

    void finalize_uv_and_transitions()
    {
        std::size_t fi = 0;
        for (auto f : mesh.faces())
        {
            for (auto h : f.halfedges())
            {
                int vs = h.vertex_to().idx.value;
                int k = 0;
                while (k < 3 && face_verts[fi][static_cast<std::size_t>(k)] != vs) ++k;
                if (k >= 3) throw std::runtime_error("corner vertex not found in triangle");
                uv[h] = face_uvs[fi][static_cast<std::size_t>(k)];
            }
            ++fi;
        }

        // Fill transition[h] for every interior halfedge from UV correspondence.
        for (auto h : mesh.halfedges())
        {
            if (!h.face().is_valid() || !h.opposite().face().is_valid())
            {
                transition[h] = Xf{{0, 0, 0}}; // boundary terms are ignored
                continue;
            }
            auto hp = h.prev();
            auto ho = h.opposite();
            auto hop = ho.prev();
            Vec2 a_to = uv[h];          // UV at h.vertex_to, in h.face() frame
            Vec2 a_from = uv[hp];       // UV at h.vertex_from
            Vec2 b_to = uv[ho];         // UV at the same vertex in opposite frame
            Vec2 b_from = uv[hop];
            Xf t;
            if (!solve_transition(a_to, a_from, b_to, b_from, t))
                throw std::runtime_error("failed to derive integer chart transition");
            transition[h] = t;
        }
        mesh.assert_consistency();
    }
};

} // namespace

int main(int argc, char** argv)
{
    try
    {
        std::string obj_path = (argc > 1) ? argv[1] : "grid_atlas_render.obj";

        ExampleSurface s;

        // A 2x1 strip in 3D: two quad cells sharing the edge V10--V11.
        // Vertex slots are insertion order 0..5.
        int v00 = s.add_vertex({{0.0, 0.0, 0.0}});
        int v10 = s.add_vertex({{1.0, 0.0, 0.0}});
        int v20 = s.add_vertex({{2.0, 0.0, 0.0}});
        int v01 = s.add_vertex({{0.0, 1.0, 0.0}});
        int v11 = s.add_vertex({{1.0, 1.0, 0.15}}); // slight fold along the seam
        int v21 = s.add_vertex({{2.0, 1.0, 0.0}});
        (void)v00; (void)v20; (void)v01; (void)v21;

        // Chart A (left quad) uses the plain unit cell [0,1]^2.
        // Q0 = (V00, V10, V11, V01), triangulated as (V00,V10,V11)+(V00,V11,V01).
        s.add_triangle(v00, v10, v11, {{0.0, 0.0}}, {{1.0, 0.0}}, {{1.0, 1.0}});
        s.add_triangle(v00, v11, v01, {{0.0, 0.0}}, {{1.0, 1.0}}, {{0.0, 1.0}});

        // Chart B (right quad) is placed in a rotated/translated UV frame:
        // P(p) = R_1(p) + (2,0), giving corner UVs
        //   BL=V10 (2,0), BR=V20 (2,1), TR=V21 (1,1), TL=V11 (1,0).
        // Across the shared seam the derived transition is R_3 + (1,2).
        // Q1 = (V10, V20, V21, V11), triangulated as (V10,V20,V21)+(V10,V21,V11).
        s.add_triangle(v10, v20, v21, {{2.0, 0.0}}, {{2.0, 1.0}}, {{1.0, 1.0}});
        s.add_triangle(v10, v21, v11, {{2.0, 0.0}}, {{1.0, 1.0}}, {{1.0, 0.0}});

        s.finalize_uv_and_transitions();

        pm::grid_atlas_session session(s.mesh, s.position, s.uv, s.transition, 100000);
        auto result = session.result();
        std::cout << "grid_atlas example: quads=" << session.quad_count()
                  << " partition_builds=" << session.partition_build_count()
                  << " render_triangles=" << result->render_mesh.faces().size()
                  << " render_vertices=" << result->render_mesh.vertices().size() << "\n";

        // Two position edits along cached barycentric sources. The seam fold
        // is deepened and the far corner lifted; topology and numbering stay.
        session.update_positions({{0, Vec3{{0.0, 0.0, 0.35}}},
                                  {4, Vec3{{1.0, 1.0, 0.40}}},
                                  {5, Vec3{{2.0, 1.0, 0.25}}}});
        auto updated = session.result();
        updated->render_mesh.assert_consistency();
        std::cout << "after update: quads=" << session.quad_count()
                  << " builds=" << session.partition_build_count()
                  << " seam vertex z=" << updated->render_positions[updated->render_mesh.handle_of(pm::vertex_index(4))][2] << "\n";

        std::ofstream out(obj_path);
        if (!out.good())
        {
            std::cerr << "cannot open OBJ output: " << obj_path << "\n";
            return 1;
        }
        pm::obj_writer<double> writer(out);
        writer.write_mesh(updated->render_positions);
        out.close();
        std::cout << "wrote render_mesh OBJ: " << obj_path << "\n";
        return 0;
    }
    catch (std::exception const& e)
    {
        std::cerr << "grid_atlas example failed: " << e.what() << "\n";
        return 1;
    }
}
