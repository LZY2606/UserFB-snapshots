// Minimal offline multi-resolution editing example.
//
// Builds a two-level multiresolution session on a closed, irregular-valence
// triangle mesh, analyzes a non-trivially deformed fine geometry (which
// produces non-zero tangential and normal details), edits the coarse level,
// and saves the resulting finest mesh through the ordinary Trimesh OBJ entry
// point.
//
// Usage: multires_detail_example <output.obj>
//
#include <cinolib/multires_detail.h>
#include <cinolib/icosphere.h>

#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <vector>

using namespace cinolib;

int main(int argc, char ** argv)
{
    if(argc!=2)
    {
        std::fprintf(stderr, "usage: %s <output.obj>\n", argv[0]);
        return 2;
    }

    // Closed, irregular-valence base mesh (regular icosahedron).
    std::vector<double> flat;
    std::vector<uint>   tris;
    icosphere(1.0f, 0, flat, tris);

    std::vector<vec3d> verts;
    for(std::size_t i=0; i<flat.size(); i+=3) verts.push_back(vec3d(flat[i],flat[i+1],flat[i+2]));
    std::vector<std::vector<uint>> polys;
    for(std::size_t i=0; i<tris.size(); i+=3) polys.push_back({tris[i],tris[i+1],tris[i+2]});

    Trimesh<> source(verts, polys);

    // Two refinement levels: 80 -> 320 -> 1280 triangles.
    MultiresDetail session(source, 2);
    if(session.factorization_count()!=2)
    {
        std::fprintf(stderr, "unexpected factorization count\n");
        return 3;
    }

    // Deform the rest finest geometry with both normal and tangential motion,
    // so that the analysis stores genuine non-zero local details.
    std::vector<vec3d> fine = session.result()->vector_verts();
    std::vector<vec3d> fine_normals = session.result()->vector_vert_normals();
    for(std::size_t i=0; i<fine.size(); ++i)
    {
        vec3d p = fine[i];
        vec3d n = fine_normals[i];
        vec3d tangent = n.cross((std::abs(n.x())<0.9) ? vec3d(1,0,0) : vec3d(0,1,0));
        tangent.normalize();
        fine[i] = p + n*(0.06*std::sin(4.0*p.x()+2.0*p.y()))
                    + tangent*(0.04*std::cos(3.0*p.y()-p.z()));
    }

    session.analyze(fine);

    // The analyzed details must be non-zero and reconstruct the input.
    bool has_normal = false, has_tangential = false;
    for(uint l=1; l<=2; ++l)
    {
        for(const vec3d & d : session.details(l))
        {
            if(std::abs(d.z())>1e-6) has_normal = true;
            if(std::abs(d.x())>1e-6 || std::abs(d.y())>1e-6) has_tangential = true;
        }
    }
    if(!has_normal || !has_tangential)
    {
        std::fprintf(stderr, "expected non-zero tangential and normal details\n");
        return 4;
    }

    std::vector<vec3d> reconstructed = session.result()->vector_verts();
    double err = 0.0;
    for(std::size_t i=0; i<fine.size(); ++i) err = std::max(err,(reconstructed[i]-fine[i]).norm());
    if(err>1e-9)
    {
        std::fprintf(stderr, "analysis reconstruction error too large: %g\n", err);
        return 5;
    }

    // Edit the coarse level (a real, non-rigid deformation) and re-synthesize.
    std::vector<vec3d> coarse = session.coarse_positions();
    for(std::size_t i=0; i<coarse.size(); ++i)
    {
        coarse[i].z() += 0.15*std::sin(2.0*coarse[i].x()+coarse[i].y());
        coarse[i].x() += 0.05*std::cos(3.0*coarse[i].y());
    }
    session.set_coarse(coarse);

    // Save the current finest result through the ordinary OBJ entry point.
    session.result()->save(argv[1]);

    std::printf("MULTIRES_EXAMPLE levels=%u factorization_count=%zu\n",
                 session.num_levels(), session.factorization_count());
    return 0;
}
