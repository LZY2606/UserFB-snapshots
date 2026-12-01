/********************************************************************************
*  This file is part of CinoLib                                                 *
*  Copyright(C) 2024: Marco Livesu                                              *
*                                                                               *
*  The MIT License                                                              *
*                                                                               *
*  Permission is hereby granted, free of charge, to any person obtaining a      *
*  copy of this software and associated documentation files (the "Software"),   *
*  to deal in the Software without restriction, including without limitation    *
*  the rights to use, copy, modify, merge, publish, distribute, sublicense,     *
*  and/or sell copies of the Software, and to permit persons to whom the        *
*  Software is furnished to do so, subject to the following conditions:         *
*                                                                               *
*  The above copyright notice and this permission notice shall be included in   *
*  all copies or substantial portions of the Software.                          *
*                                                                               *
*  THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR   *
*  IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,     *
*  FITNESS FOR A PARTICULAR PURPOSE AND NON INFRINGEMENT. IN NO EVENT SHALL THE *
*  AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER       *
*  LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING      *
*  FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS *
*  IN THE SOFTWARE.                                                             *
*                                                                               *
*********************************************************************************/
// Offline multiresolution editing session: builds a two-level hierarchy from an
// open triangulated sheet, analyzes a sculpted high-resolution model (producing
// non zero local detail), pulls the coarse shape into a bent pose and exports
// the transported fine result through the standard OBJ writer.
#include <cinolib/multires_detail.h>
#include <cinolib/meshes/trimesh.h>

#include <cmath>
#include <iostream>

using namespace cinolib;

namespace
{

// Open, regularly triangulated (nx+1) x (ny+1) grid sheet.
Trimesh<> make_grid(uint nx, uint ny, double sx, double sy)
{
    std::vector<vec3d> verts;
    for(uint j = 0; j <= ny; ++j)
        for(uint i = 0; i <= nx; ++i)
            verts.emplace_back(sx * double(i) / double(nx) - 0.5 * sx,
                               sy * double(j) / double(ny) - 0.5 * sy,
                               0.0);

    std::vector<std::vector<uint>> polys;
    auto vid = [&](uint i, uint j) { return j * (nx + 1) + i; };
    for(uint j = 0; j < ny; ++j)
        for(uint i = 0; i < nx; ++i)
        {
            polys.push_back({ vid(i, j), vid(i + 1, j),     vid(i + 1, j + 1) });
            polys.push_back({ vid(i, j), vid(i + 1, j + 1), vid(i,     j + 1) });
        }
    return Trimesh<>(verts, polys);
}

} // anonymous namespace

int main(int argc, char * argv[])
{
    if(argc < 2)
    {
        std::cerr << "usage: " << argv[0] << " output.obj\n";
        return 1;
    }

    Trimesh<> coarse = make_grid(8, 6, 2.0, 1.5);

    // two-level offline session; the source mesh is no longer needed afterwards
    MultiresDetail session(coarse, 2);

    // sculpt a high-resolution model on the finest level: a normal bump plus a
    // tangential wiggle that the coarse mesh cannot represent exactly
    std::vector<vec3d> rest = session.result()->vector_verts();
    std::vector<vec3d> high(rest.size());
    for(uint i = 0; i < rest.size(); ++i)
    {
        const vec3d & p = rest[i];
        double bump  = 0.12 * std::cos(3.0 * p.x()) * std::sin(2.5 * p.y());
        double slide = 0.05 * std::sin(4.0 * p.y());
        high[i] = p + vec3d(slide, 0.0, bump);
    }
    session.analyze(high);

    double max_detail = 0.0;
    for(uint l = 1; l <= session.num_levels(); ++l)
        for(const vec3d & d : session.details(l))
            max_detail = std::max(max_detail, d.norm());
    if(max_detail <= 0.0)
    {
        std::cerr << "analysis produced no detail\n";
        return 2;
    }
    std::cout << "analyzed " << session.num_fine_verts()
              << " fine vertices, max local detail = " << max_detail << "\n";

    // pull the coarse shape into a bent pose; the stored detail rides along
    std::vector<vec3d> pulled = session.coarse_positions();
    for(vec3d & p : pulled)
        p.z() += 0.35 * p.x() * p.x();
    session.set_coarse(pulled);

    std::shared_ptr<const Trimesh<>> fine = session.result();
    std::cout << "fine result: " << fine->num_verts() << " vertices, "
              << fine->num_polys() << " triangles, factorizations = "
              << session.factorization_count() << "\n";

    fine->save(argv[1]); // standard OBJ entry point
    std::cout << "wrote " << argv[1] << "\n";
    return 0;
}
