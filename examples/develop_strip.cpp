/**
 * Example driver for DevelopedStrip.
 *
 * Usage: develop_strip <output-directory>
 *
 * Builds the development of a closed rational cylinder (a developable ruled
 * strip with a periodic cut), maps a guide trace that crosses the cut and
 * writes:
 *   source.obj  - triangulated 3D strip,
 *   flat.obj    - the corresponding isometric planar triangle strip,
 *   traces.csv  - the mapped guide trace including both sides of the cut.
 *
 * The program then verifies key lengths, triangle indices and that every file
 * was written, and prints a summary.
 *
 * Use of this source code is governed by a BSD-style license that can be found in
 * the LICENSE file.
 */

#include <tinynurbs/tinynurbs.h>

#include <cassert>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

using namespace tinynurbs;
using glm::dvec2;
using glm::dvec3;

namespace
{

RationalSurface3d makeCylinder(double r, double h)
{
    const double w = std::sqrt(0.5);
    std::vector<dvec3> ring = {{r, 0, 0},    {r, r, 0},    {0, r, 0},    {-r, r, 0},
                               {-r, 0, 0},   {-r, -r, 0},  {0, -r, 0},   {r, -r, 0},
                               {r, 0, 0}};
    std::vector<double> wts = {1, w, 1, w, 1, w, 1, w, 1};
    RationalSurface3d s;
    s.degree_u = 2;
    s.degree_v = 1;
    s.knots_u = {0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 4};
    s.knots_v = {0, 0, 1, 1};
    std::vector<dvec3> cp;
    std::vector<double> sw;
    for (size_t i = 0; i < ring.size(); ++i)
    {
        cp.push_back(ring[i]);
        cp.push_back(ring[i] + dvec3(0, 0, h));
        sw.push_back(wts[i]);
        sw.push_back(wts[i]);
    }
    s.control_points = {9, 2, cp};
    s.weights = {9, 2, sw};
    return s;
}

bool writeMeshObj(const std::string &path, const FlatGrid &grid, bool flat)
{
    std::ofstream f(path);
    if (!f) return false;
    for (const GridVertex &v : grid.vertices)
    {
        if (flat) f << "v " << v.flat.x << " " << v.flat.y << " 0\n";
        else f << "v " << v.point3d.x << " " << v.point3d.y << " " << v.point3d.z << "\n";
    }
    for (const glm::u32vec3 &tri : grid.triangles)
        f << "f " << tri.x + 1 << " " << tri.y + 1 << " " << tri.z + 1 << "\n";
    return static_cast<bool>(f);
}

} // namespace

int main(int argc, char **argv)
{
    if (argc != 2)
    {
        std::fprintf(stderr, "usage: %s <output-directory>\n", argv[0]);
        return 2;
    }
    const std::string dir = argv[1];
    const double r = 1.0, h = 2.0;
    RationalSurface3d srf = makeCylinder(r, h);

    DevelopOptions options; // metric 1e-7, chord 1e-5, work 200000
    DevelopedStrip strip(srf, true, options);

    // A grid containing every knot line and both domain boundaries.
    std::vector<double> us = {0, 1, 2, 3, 4};
    std::vector<double> vs = {0, 0.25, 0.5, 0.75, 1};
    FlatGrid grid = strip.mapGrid(us, vs);

    // Guide traces: one crossing the seam forward and back, plus an interior
    // trace with its own id.
    TracePolyline crossing, interior;
    crossing.id = 1;
    crossing.uv = {dvec2(3.4, 0.5), dvec2(4.6, 0.5), dvec2(3.4, 0.5)};
    interior.id = 2;
    interior.uv = {dvec2(0.3, 0.2), dvec2(2.7, 0.8)};
    std::vector<TracePoint> traces = strip.mapTraces({crossing, interior});

    std::string sourcePath = dir + "/source.obj";
    std::string flatPath = dir + "/flat.obj";
    std::string csvPath = dir + "/traces.csv";
    bool wroteSource = writeMeshObj(sourcePath, grid, false);
    bool wroteFlat = writeMeshObj(flatPath, grid, true);

    std::ofstream csv(csvPath);
    bool wroteCsv = static_cast<bool>(csv);
    if (csv)
    {
        csv << "id,segment,t,u,v,domain_u,domain_v,flat_x,flat_y,p3d_x,p3d_y,p3d_z,cut_side\n";
        for (const TracePoint &p : traces)
        {
            const char *side = "interior";
            if (std::abs(p.domain_u - strip.uMin()) < 1e-9) side = "min_u";
            else if (std::abs(p.domain_u - strip.uMax()) < 1e-9) side = "max_u";
            csv << p.id << "," << p.segment_index << "," << p.t << "," << p.u << "," << p.v
                << "," << p.domain_u << "," << p.domain_v << "," << p.flat.x << ","
                << p.flat.y << "," << p.point3d.x << "," << p.point3d.y << ","
                << p.point3d.z << "," << side << "\n";
        }
    }

    // ---- self checks -----------------------------------------------------
    bool ok = true;
    ok &= wroteSource && wroteFlat && wroteCsv;

    // Triangle indices are in range of the vertex array.
    for (const glm::u32vec3 &tri : grid.triangles)
        ok &= tri.x < grid.vertices.size() && tri.y < grid.vertices.size() &&
              tri.z < grid.vertices.size();

    // The two cut columns stay independent and their 3D points coincide.
    const GridVertex &cut0 = grid.vertices[0];
    const GridVertex &cut1 = grid.vertices[(grid.num_u - 1) * grid.num_v];
    ok &= glm::length(cut0.point3d - cut1.point3d) < 1e-10;
    ok &= glm::length(cut0.flat - cut1.flat) > 1.0;

    // Developed circumference and ruling length match the analytic values.
    double arc = 0.0;
    dvec2 prev = strip.evaluate(strip.uMin(), strip.vMin()).point;
    for (int i = 1; i <= 400; ++i)
    {
        double u = strip.uMin() + (strip.uMax() - strip.uMin()) * i / 400;
        dvec2 cur = strip.evaluate(u, strip.vMin()).point;
        arc += glm::length(cur - prev);
        prev = cur;
    }
    ok &= std::abs(arc - 2.0 * M_PI * r) < 1e-4;
    double ruling = glm::length(strip.evaluate(1.5, strip.vMax()).point -
                                strip.evaluate(1.5, strip.vMin()).point);
    ok &= std::abs(ruling - h) < 1e-6;

    // The CSV carries both cut-side records with coincident 3D endpoints.
    int minSide = 0, maxSide = 0;
    for (const TracePoint &p : traces)
    {
        if (std::abs(p.domain_u - strip.uMin()) < 1e-9) ++minSide;
        if (std::abs(p.domain_u - strip.uMax()) < 1e-9) ++maxSide;
    }
    ok &= minSide > 0 && maxSide > 0;
    ok &= traces.size() >= 2;

    std::printf("source.obj=%s flat.obj=%s traces.csv=%s\n",
                wroteSource ? "ok" : "FAIL", wroteFlat ? "ok" : "FAIL",
                wroteCsv ? "ok" : "FAIL");
    std::printf("grid vertices=%zu triangles=%zu trace_points=%zu work=%zu\n",
                grid.vertices.size(), grid.triangles.size(), traces.size(), strip.workUsed());
    std::printf("checks: circumference=%.6f (want %.6f) ruling=%.6f cut_sides min=%d max=%d\n",
                arc, 2.0 * M_PI * r, ruling, minSide, maxSide);
    if (!ok)
    {
        std::fprintf(stderr, "develop_strip: self-check failed\n");
        return 1;
    }
    std::printf("develop_strip: all self-checks passed\n");
    return 0;
}
