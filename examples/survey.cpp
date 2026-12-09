// Field-survey style point sets: times the triangulation and optionally dumps a mesh
// for scripts/check_mesh.py.
//   survey time <set> <n>
//   survey dump <set> <n> <out.bin>
// sets: scatter, ring, oval, transect
#include <delaunator.hpp>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>
#include <vector>
#include <sys/resource.h>

static double cpu_now() {
    rusage r;
    getrusage(RUSAGE_SELF, &r);
    return static_cast<double>(r.ru_utime.tv_sec) + static_cast<double>(r.ru_utime.tv_usec) * 1e-6;
}

static std::vector<double> make(const std::string& set, std::size_t n) {
    std::mt19937_64 g(2024);
    std::uniform_real_distribution<double> U(0.0, 1.0);
    std::vector<double> c;
    const double two_pi = 6.283185307179586;
    for (std::size_t i = 0; i < n; i++) {
        double x, y;
        if (set == "scatter") {          // stations scattered over a 10 km block
            x = 5.1e5 + U(g) * 1e4;
            y = 4.3e6 + U(g) * 1e4;
        } else if (set == "ring") {      // stations around a circular site, projected metres
            const double a = U(g) * two_pi;
            x = 2.9e6 + 8e5 * std::cos(a);
            y = 5.2e6 + 8e5 * std::sin(a);
        } else if (set == "oval") {      // stations around an elliptical basin rim
            const double a = U(g) * two_pi;
            x = 4.1e6 + 3e5 * std::cos(a);
            y = 6.2e5 + 1.1e5 * std::sin(a);
        } else if (set == "transect") {  // stations along a straight survey line, plus 2 off-line benchmarks
            const double t = U(g) * 800.0;
            x = 3.0e2 + t;
            y = 0.41 * t;
        } else {
            fprintf(stderr, "unknown set %s\n", set.c_str());
            exit(2);
        }
        c.push_back(x);
        c.push_back(y);
    }
    if (set == "transect") {
        c.push_back(600.0); c.push_back(450.0);
        c.push_back(700.0); c.push_back(-120.0);
    }
    return c;
}

int main(int argc, char** argv) {
    if (argc < 4) {
        fprintf(stderr, "usage: survey time|dump <set> <n> [out.bin]\n");
        return 2;
    }
    const std::string mode = argv[1];
    const std::vector<double> c = make(argv[2], std::strtoul(argv[3], nullptr, 10));
    if (mode == "time") {
        const double t0 = cpu_now();
        delaunator::Delaunator d(c);
        printf("%-9s %7zu points  %7zu triangles  %8.3f s CPU\n", argv[2], c.size() / 2, d.triangles.size() / 3, cpu_now() - t0);
        return 0;
    }
    if (argc < 5) return 2;
    FILE* f = fopen(argv[4], "wb");
    if (!f) return 3;
    auto put = [&](const std::vector<std::size_t>& v) {
        std::vector<unsigned long long> w(v.begin(), v.end());
        fwrite(w.data(), 8, w.size(), f);
    };
    std::size_t m = c.size();
    fwrite(&m, 8, 1, f);
    fwrite(c.data(), 8, m, f);
    delaunator::Delaunator d(c);
    std::size_t t = d.triangles.size();
    fwrite(&t, 8, 1, f);
    put(d.triangles);
    put(d.halfedges);
    std::size_t hn = d.hull_next.size();
    fwrite(&hn, 8, 1, f);
    put(d.hull_next);
    put(d.hull_prev);
    put(d.hull_tri);
    unsigned long long hs = d.hull_start;
    fwrite(&hs, 8, 1, f);
    double area = d.get_hull_area();
    fwrite(&area, 8, 1, f);
    fclose(f);
    return 0;
}
