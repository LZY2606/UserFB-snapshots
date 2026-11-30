#include "task_support/check.h"

#include <cmath>
#include <cstddef>
#include <set>
#include <utility>
#include <vector>

#include "delaunator_periodic.hpp"

namespace {

const double kWidth = 8.0;

// Deterministic sample set spanning the fundamental domain, with points
// close to both sides of the seam. All coordinates are dyadic so that
// shifting by whole periods is exact in floating point.
std::vector<double> base_coords() {
    return std::vector<double>{
        0.5, 1.0,  2.0, 0.5,  4.5, 1.5,  7.0, 0.75,
        1.0, 3.0,  3.5, 2.5,  6.0, 3.5,  7.5, 2.0,
        0.25, 5.0, 2.5, 4.5,  5.0, 5.5,  7.0, 4.0,
        1.5, 6.5,  4.0, 7.0,  6.5, 6.0
    };
}

std::size_t next_halfedge(std::size_t h) {
    return 3 * (h / 3) + (h + 1) % 3;
}

void corner_position(const delaunator::PeriodicDelaunator& d, std::size_t h, double& x, double& y) {
    const std::size_t v = d.triangles[h];
    x = d.normalized[2 * v] + static_cast<double>(d.triangle_shifts[h]) * d.period;
    y = d.normalized[2 * v + 1];
}

bool same_mesh(const delaunator::PeriodicDelaunator& a, const delaunator::PeriodicDelaunator& b) {
    return a.triangles == b.triangles &&
           a.halfedges == b.halfedges &&
           a.triangle_shifts == b.triangle_shifts &&
           a.halfedge_shifts == b.halfedge_shifts;
}

// Every linked halfedge pair must reference the same two vertices in
// opposite directions and provide cancelling frame translations.
bool twins_consistent(const delaunator::PeriodicDelaunator& d) {
    for (std::size_t h = 0; h < d.halfedges.size(); ++h) {
        const std::size_t h2 = d.halfedges[h];
        if (h2 == delaunator::INVALID_INDEX) continue;
        if (h2 >= d.halfedges.size() || d.halfedges[h2] != h) return false;
        const std::size_t nh = next_halfedge(h);
        const std::size_t nh2 = next_halfedge(h2);
        if (d.triangles[h] != d.triangles[nh2]) return false;
        if (d.triangles[nh] != d.triangles[h2]) return false;
        if (d.halfedge_shifts[h] + d.halfedge_shifts[h2] != 0) return false;
        if (d.halfedge_shifts[h] != d.triangle_shifts[h] - d.triangle_shifts[nh2]) return false;
        if (d.halfedge_shifts[h] != d.triangle_shifts[nh] - d.triangle_shifts[h2]) return false;
    }
    return true;
}

// Rebuild every edge from both incident faces; after applying the halfedge
// translation both reconstructions must coincide.
bool edges_reconstruct(const delaunator::PeriodicDelaunator& d) {
    for (std::size_t h = 0; h < d.halfedges.size(); ++h) {
        const std::size_t h2 = d.halfedges[h];
        if (h2 == delaunator::INVALID_INDEX) continue;
        double ax, ay, bx, by, cx, cy, ex, ey;
        corner_position(d, h, ax, ay);
        corner_position(d, next_halfedge(h), bx, by);
        corner_position(d, next_halfedge(h2), cx, cy);
        corner_position(d, h2, ex, ey);
        const double t = static_cast<double>(d.halfedge_shifts[h]) * d.period;
        if (ax != cx + t || ay != cy) return false;
        if (bx != ex + t || by != ey) return false;
    }
    return true;
}

// Open edges are only allowed on the top/bottom boundary of the cylinder:
// every boundary halfedge must be a hull edge of the unfolded periodic
// point set (all unfolded copies on one common side of the edge).
bool boundary_on_hull(const delaunator::PeriodicDelaunator& d) {
    std::set<std::pair<double, double> > seen;
    std::vector<std::pair<double, double> > pts;
    for (std::size_t i = 0; i + 1 < d.normalized.size(); i += 2) {
        const std::pair<double, double> p(d.normalized[i], d.normalized[i + 1]);
        if (seen.insert(p).second) pts.push_back(p);
    }
    std::size_t boundary = 0;
    for (std::size_t h = 0; h < d.halfedges.size(); ++h) {
        if (d.halfedges[h] != delaunator::INVALID_INDEX) continue;
        ++boundary;
        if (d.halfedge_shifts[h] != 0) return false;
        double ax, ay, bx, by;
        corner_position(d, h, ax, ay);
        corner_position(d, next_halfedge(h), bx, by);
        bool above = false, below = false;
        for (std::size_t p = 0; p < pts.size(); ++p) {
            for (int c = -2; c <= 2; ++c) {
                const double qx = pts[p].first + static_cast<double>(c) * d.period;
                const double qy = pts[p].second;
                const double cross = (bx - ax) * (qy - ay) - (by - ay) * (qx - ax);
                if (cross > 1e-9) above = true;
                if (cross < -1e-9) below = true;
            }
        }
        if (above && below) return false;
    }
    return boundary > 0;
}

// No two faces may be periodic translates of each other.
bool faces_unique(const delaunator::PeriodicDelaunator& d) {
    std::set<std::vector<std::size_t> > seen;
    for (std::size_t f = 0; f < d.triangles.size() / 3; ++f) {
        std::size_t k = 0;
        for (std::size_t j = 1; j < 3; ++j) {
            if (d.triangles[3 * f + j] < d.triangles[3 * f + k]) k = j;
        }
        const long long s0 = d.triangle_shifts[3 * f + k];
        std::vector<std::size_t> key;
        for (std::size_t j = 0; j < 3; ++j) key.push_back(d.triangles[3 * f + (k + j) % 3]);
        for (std::size_t j = 1; j < 3; ++j) {
            key.push_back(static_cast<std::size_t>(
                static_cast<long long>(d.triangle_shifts[3 * f + (k + j) % 3]) - s0 + 8));
        }
        if (!seen.insert(key).second) return false;
    }
    return true;
}

// Cylinder topology: V - E + F == 0.
bool euler_cylinder(const delaunator::PeriodicDelaunator& d) {
    const std::size_t fcount = d.triangles.size() / 3;
    if (fcount == 0) return false;
    std::set<std::size_t> verts(d.triangles.begin(), d.triangles.end());
    std::size_t boundary = 0;
    for (std::size_t h = 0; h < d.halfedges.size(); ++h) {
        if (d.halfedges[h] == delaunator::INVALID_INDEX) ++boundary;
    }
    const std::size_t edge_sides = 3 * fcount + boundary;
    if (edge_sides % 2 != 0) return false;
    const std::size_t edges = edge_sides / 2;
    return verts.size() + fcount == edges;
}

std::size_t count_seam_translations(const delaunator::PeriodicDelaunator& d) {
    std::size_t count = 0;
    for (std::size_t h = 0; h < d.halfedge_shifts.size(); ++h) {
        if (d.halfedge_shifts[h] != 0) ++count;
    }
    return count;
}

std::vector<double> shifted_coords(const std::vector<double>& coords, int periods) {
    std::vector<double> out = coords;
    const double dx = static_cast<double>(periods) * kWidth;
    for (std::size_t i = 0; i < out.size(); i += 2) out[i] += dx;
    return out;
}

} // namespace

int case_translation_invariance() {
    const std::vector<double> base = base_coords();
    const delaunator::PeriodicDelaunator d0(base, kWidth);
    TASK_CHECK(!d0.triangles.empty());
    const int shifts[] = {1, -3, 7};
    for (std::size_t i = 0; i < sizeof(shifts) / sizeof(shifts[0]); ++i) {
        const delaunator::PeriodicDelaunator dk(shifted_coords(base, shifts[i]), kWidth);
        TASK_CHECK(same_mesh(d0, dk));
        TASK_CHECK(d0.normalized == dk.normalized);
    }
    return 0;
}

int case_unfolded_collinearity() {
    // Samples on a diagonal of the fundamental domain: collinear after
    // wrapping, but not in the unfolded domain, so faces must exist.
    const std::vector<double> diagonal{0.0, 0.0, kWidth / 3.0, 1.0, 2.0 * kWidth / 3.0, 2.0};
    const delaunator::PeriodicDelaunator dd(diagonal, kWidth);
    TASK_CHECK(!dd.triangles.empty());
    TASK_CHECK(twins_consistent(dd));

    // Collinear in the unfolded domain as well: no faces.
    const std::vector<double> horizontal{0.5, 0.0, 2.5, 0.0, 4.5, 0.0};
    const delaunator::PeriodicDelaunator dh(horizontal, kWidth);
    TASK_CHECK(dh.triangles.empty());
    TASK_CHECK(dh.halfedges.empty());

    const std::vector<double> two{1.0, 1.0, 3.0, 2.0};
    const delaunator::PeriodicDelaunator d2(two, kWidth);
    TASK_CHECK(d2.triangles.empty());

    const std::vector<double> dup{1.0, 1.0, 1.0 + kWidth, 1.0, 1.0 + 2.0 * kWidth, 1.0};
    const delaunator::PeriodicDelaunator d1(dup, kWidth);
    TASK_CHECK(d1.triangles.empty());
    return 0;
}

int case_duplicates_first_occurrence() {
    const std::vector<double> base = base_coords();
    std::vector<double> coords = base;
    coords.push_back(base[0] + kWidth);       // duplicate of point 0 one period over
    coords.push_back(base[1]);
    coords.push_back(base[2] + 2 * kWidth);   // duplicate of point 1 two periods over
    coords.push_back(base[3]);
    coords.push_back(base[4]);                // exact duplicate of point 2
    coords.push_back(base[5]);
    const delaunator::PeriodicDelaunator d(coords, kWidth);
    const delaunator::PeriodicDelaunator d0(base, kWidth);
    TASK_CHECK(same_mesh(d, d0));
    TASK_CHECK(d.normalized.size() == coords.size());
    for (std::size_t i = 0; i < d.triangles.size(); ++i) {
        TASK_CHECK(d.triangles[i] < base.size() / 2);
    }
    return 0;
}

int case_face_uniqueness() {
    const std::vector<double> base = base_coords();
    const delaunator::PeriodicDelaunator d(base, kWidth);
    TASK_CHECK(!d.triangles.empty());
    TASK_CHECK(faces_unique(d));
    return 0;
}

int case_twin_translations() {
    const std::vector<double> base = base_coords();
    const delaunator::PeriodicDelaunator d(base, kWidth);
    TASK_CHECK(twins_consistent(d));
    // The sample set wraps around the seam, so some halfedges must carry a
    // non-zero translation.
    TASK_CHECK(count_seam_translations(d) > 0);
    return 0;
}

int case_edge_reconstruction() {
    const std::vector<double> base = base_coords();
    const delaunator::PeriodicDelaunator d(base, kWidth);
    TASK_CHECK(!d.halfedges.empty());
    TASK_CHECK(edges_reconstruct(d));
    return 0;
}

int case_euler_characteristic() {
    const std::vector<double> base = base_coords();
    const delaunator::PeriodicDelaunator d(base, kWidth);
    TASK_CHECK(euler_cylinder(d));
    return 0;
}

int case_open_edges_top_bottom() {
    const std::vector<double> base = base_coords();
    const delaunator::PeriodicDelaunator d(base, kWidth);
    TASK_CHECK(boundary_on_hull(d));
    return 0;
}

int case_multi_period_scatter() {
    const std::vector<double> base = base_coords();
    std::vector<double> scattered = base;
    for (std::size_t i = 0; i < scattered.size() / 2; ++i) {
        const int k = static_cast<int>((i * 5) % 7) - 3; // -3..3 periods per point
        scattered[2 * i] += static_cast<double>(k) * kWidth;
    }
    const delaunator::PeriodicDelaunator d0(base, kWidth);
    const delaunator::PeriodicDelaunator ds(scattered, kWidth);
    const delaunator::PeriodicDelaunator ds2(scattered, kWidth);
    TASK_CHECK(same_mesh(d0, ds));
    TASK_CHECK(same_mesh(ds, ds2));
    TASK_CHECK(twins_consistent(ds));
    TASK_CHECK(boundary_on_hull(ds));
    return 0;
}

int case_cocircular_stable() {
    // Twelve points exactly on a circle of radius 2.5 around (4, 3).
    std::vector<double> coords;
    const double cx = 4.0, cy = 3.0;
    const double axis[4][2] = {{2.5, 0.0}, {-2.5, 0.0}, {0.0, 2.5}, {0.0, -2.5}};
    const double diag[8][2] = {
        {1.5, 2.0}, {1.5, -2.0}, {-1.5, 2.0}, {-1.5, -2.0},
        {2.0, 1.5}, {2.0, -1.5}, {-2.0, 1.5}, {-2.0, -1.5}
    };
    for (int i = 0; i < 4; ++i) { coords.push_back(cx + axis[i][0]); coords.push_back(cy + axis[i][1]); }
    for (int i = 0; i < 8; ++i) { coords.push_back(cx + diag[i][0]); coords.push_back(cy + diag[i][1]); }

    const delaunator::PeriodicDelaunator d1(coords, kWidth);
    const delaunator::PeriodicDelaunator d2(coords, kWidth);
    TASK_CHECK(!d1.triangles.empty());
    TASK_CHECK(same_mesh(d1, d2));
    TASK_CHECK(twins_consistent(d1));
    TASK_CHECK(edges_reconstruct(d1));
    TASK_CHECK(boundary_on_hull(d1));
    TASK_CHECK(faces_unique(d1));
    return 0;
}

int case_seam_height_interpolation() {
    const std::vector<double> coords = base_coords();
    const delaunator::PeriodicDelaunator d(coords, kWidth);
    TASK_CHECK(!d.triangles.empty());

    const std::size_t n = coords.size() / 2;
    std::vector<double> height(n);
    for (std::size_t i = 0; i < n; ++i) {
        const double x = d.normalized[2 * i];
        const double y = d.normalized[2 * i + 1];
        height[i] = 1.5 + 0.4 * x - 0.2 * y + 0.05 * x * y;
    }

    // Independent reference: triangulate the unfolded periodic copies with
    // the plain Delaunator and interpolate the same periodic height field
    // there. The periodic mesh must reproduce this field everywhere,
    // including across the seam.
    std::vector<std::size_t> canon_input; // canonical point -> first input index
    {
        std::set<std::pair<double, double> > seen;
        for (std::size_t i = 0; i < n; ++i) {
            const std::pair<double, double> p(d.normalized[2 * i], d.normalized[2 * i + 1]);
            if (seen.insert(p).second) canon_input.push_back(i);
        }
    }
    const std::size_t m = canon_input.size();
    std::vector<double> unfolded;
    std::vector<double> unfolded_height;
    for (int c = -2; c <= 2; ++c) {
        for (std::size_t p = 0; p < m; ++p) {
            unfolded.push_back(d.normalized[2 * canon_input[p]] + static_cast<double>(c) * kWidth);
            unfolded.push_back(d.normalized[2 * canon_input[p] + 1]);
            unfolded_height.push_back(height[canon_input[p]]);
        }
    }
    const delaunator::Delaunator du(unfolded);

    // Locate on the periodic mesh: try the query and its translates by one
    // period until a covering face is found, then interpolate.
    struct PeriodicQuery {
        const delaunator::PeriodicDelaunator* d;
        const std::vector<double>* height;
        bool eval(double qx, double qy, double& value, std::size_t& face) const {
            for (int lift = -1; lift <= 1; ++lift) {
                const double lx = qx + static_cast<double>(lift) * d->period;
                for (std::size_t f = 0; f < d->triangles.size() / 3; ++f) {
                    double x[3], y[3];
                    for (std::size_t k = 0; k < 3; ++k) {
                        corner_position(*d, 3 * f + k, x[k], y[k]);
                    }
                    const double det = (y[1] - y[2]) * (x[0] - x[2]) + (x[2] - x[1]) * (y[0] - y[2]);
                    if (det == 0.0) continue;
                    const double w0 = ((y[1] - y[2]) * (lx - x[2]) + (x[2] - x[1]) * (qy - y[2])) / det;
                    const double w1 = ((y[2] - y[0]) * (lx - x[2]) + (x[0] - x[2]) * (qy - y[2])) / det;
                    const double w2 = 1.0 - w0 - w1;
                    if (w0 < -1e-9 || w1 < -1e-9 || w2 < -1e-9) continue;
                    value = w0 * (*height)[d->triangles[3 * f]] +
                            w1 * (*height)[d->triangles[3 * f + 1]] +
                            w2 * (*height)[d->triangles[3 * f + 2]];
                    face = f;
                    return true;
                }
            }
            return false;
        }
    } pq{&d, &height};

    // Vertices shared by faces on both sides of the seam: every incident
    // face must reproduce the vertex height at the vertex position.
    std::set<std::size_t> seam_vertices;
    for (std::size_t f = 0; f < d.triangles.size() / 3; ++f) {
        const int s0 = d.triangle_shifts[3 * f];
        const int s1 = d.triangle_shifts[3 * f + 1];
        const int s2 = d.triangle_shifts[3 * f + 2];
        if (s0 == s1 && s1 == s2) continue;
        for (std::size_t k = 0; k < 3; ++k) seam_vertices.insert(d.triangles[3 * f + k]);
    }
    TASK_CHECK(seam_vertices.size() >= 2);
    for (std::set<std::size_t>::const_iterator it = seam_vertices.begin(); it != seam_vertices.end(); ++it) {
        const std::size_t v = *it;
        for (std::size_t h = 0; h < d.triangles.size(); ++h) {
            if (d.triangles[h] != v) continue;
            double px, py, value;
            std::size_t face;
            corner_position(d, h, px, py);
            TASK_CHECK(pq.eval(px, py, value, face));
            TASK_CHECK(std::fabs(value - height[v]) <= 1e-9);
        }
    }

    // Compare against the unfolded reference triangulation across the whole
    // fundamental domain; queries whose covering face crosses the seam must
    // agree as well.
    std::size_t compared = 0;
    std::size_t seam_faces = 0;
    for (int i = 0; i < 25; ++i) {
        for (int j = 0; j < 25; ++j) {
            const double qx = 0.13 + 0.31 * static_cast<double>(i);
            const double qy = 0.07 + 0.27 * static_cast<double>(j);
            double vp, vu;
            std::size_t fp, fu;
            const bool foundp = pq.eval(qx, qy, vp, fp);
            // reference: interpolate in the plain unfolded triangulation
            bool foundu = false;
            double value_u = 0.0;
            const double rx = qx + kWidth;
            for (std::size_t f = 0; f < du.triangles.size() / 3 && !foundu; ++f) {
                double x[3], y[3];
                std::size_t v[3];
                for (std::size_t k = 0; k < 3; ++k) {
                    v[k] = du.triangles[3 * f + k];
                    x[k] = unfolded[2 * v[k]];
                    y[k] = unfolded[2 * v[k] + 1];
                }
                const double det = (y[1] - y[2]) * (x[0] - x[2]) + (x[2] - x[1]) * (y[0] - y[2]);
                if (det == 0.0) continue;
                const double w0 = ((y[1] - y[2]) * (rx - x[2]) + (x[2] - x[1]) * (qy - y[2])) / det;
                const double w1 = ((y[2] - y[0]) * (rx - x[2]) + (x[0] - x[2]) * (qy - y[2])) / det;
                const double w2 = 1.0 - w0 - w1;
                if (w0 < -1e-9 || w1 < -1e-9 || w2 < -1e-9) continue;
                value_u = w0 * unfolded_height[v[0]] + w1 * unfolded_height[v[1]] + w2 * unfolded_height[v[2]];
                fu = f;
                foundu = true;
            }
            vu = value_u;
            TASK_CHECK(foundp == foundu);
            if (!foundp) continue;
            TASK_CHECK(std::fabs(vp - vu) <= 1e-9);
            ++compared;
            const int s0 = d.triangle_shifts[3 * fp];
            const int s1 = d.triangle_shifts[3 * fp + 1];
            const int s2 = d.triangle_shifts[3 * fp + 2];
            if (s0 != s1 || s1 != s2) ++seam_faces;
        }
    }
    TASK_CHECK(compared > 100);
    TASK_CHECK(seam_faces > 0);
    return 0;
}

const struct task_case task_cases[] = {
    {"periodic_geometry", "translation_invariance", case_translation_invariance},
    {"periodic_geometry", "unfolded_collinearity", case_unfolded_collinearity},
    {"periodic_geometry", "duplicates_first_occurrence", case_duplicates_first_occurrence},
    {"periodic_geometry", "face_uniqueness", case_face_uniqueness},
    {"halfedge", "twin_translations", case_twin_translations},
    {"halfedge", "edge_reconstruction", case_edge_reconstruction},
    {"halfedge", "euler_characteristic", case_euler_characteristic},
    {"boundaries", "open_edges_top_bottom", case_open_edges_top_bottom},
    {"boundaries", "multi_period_scatter", case_multi_period_scatter},
    {"boundaries", "cocircular_stable", case_cocircular_stable},
    {"boundaries", "seam_height_interpolation", case_seam_height_interpolation},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
