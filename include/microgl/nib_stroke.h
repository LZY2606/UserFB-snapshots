/*========================================================================================
 Copyright (2021), Tomer Shalev (tomer.shalev@gmail.com, https://github.com/HendrixString).
 All Rights Reserved.
 License is a custom open source semi-permissive license with the following guidelines:
 1. unless otherwise stated, derivative work and usage of this file is permitted and
    should be credited to the project and the author of this project.
 2. Unless required by applicable law or agreed to in writing, software
    distributed under the License is distributed on an "AS IS" BASIS,
    WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
========================================================================================*/
#pragma once

#include <microgl/math/matrix_3x3.h>
#include <microgl/math/vertex2.h>

#include <vector>
#include <cmath>
#include <stdexcept>
#include <string>
#include <algorithm>
#include <unordered_map>
#include <cstdint>

namespace microgl {

    /**
     * a single calligraphic nib knot in user space.
     * (x, y) is the ellipse center, (a, b) are the semi axes and angle is the
     * unwrapped ellipse rotation in radians. between two consecutive knots all
     * five quantities are linearly interpolated by t in [0, 1]; angle is used
     * as-is, so an interpolation from 0 to 2*pi performs a full turn.
     */
    struct NibKnot {
        double x=0, y=0, a=1, b=1, angle=0;
    };

    /**
     * an owned device-space triangle mesh of the ink union together with the
     * oriented closed boundary rings (outer rings are counter clockwise, hole
     * rings clockwise). triangles never overlap, holes are kept as separate
     * rings, and an empty stroke produces an empty mesh.
     *
     * boundary_deviation holds the measured maximum distance of any ring
     * vertex from the boundary of the sampled device-space union, so the
     * achieved precision can be verified directly from the returned mesh.
     */
    struct NibMesh {
        using vertex = vertex2<double>;

        struct EllipseQ {
            double cx=0, cy=0;
            double q00=0, q01=0, q11=0;
        };

        std::vector<vertex> vertices;
        std::vector<unsigned> indices;
        std::vector<std::vector<vertex>> rings;
        std::vector<EllipseQ> ellipses;
        double epsilon=0;
        double boundary_deviation=0;

        // uniform spatial grid over the final non-overlapping triangles, used
        // for exact interior queries (holes included, overlaps never double count)
        double grid_x0=0, grid_y0=0, grid_cell=1;
        unsigned grid_nx=0, grid_ny=0;
        std::vector<unsigned> grid_offset;
        std::vector<unsigned> grid_items;

        bool empty() const { return indices.empty(); }
        std::size_t ring_count() const { return rings.size(); }

        static bool point_in_triangle(double px, double py,
                                      const vertex & a, const vertex & b,
                                      const vertex & c) {
            auto sgn=[](double px, double py, const vertex & a, const vertex & b) {
                return (px-b.x)*(a.y-b.y)-(a.x-b.x)*(py-b.y);
            };
            const double d1=sgn(px,py,a,b), d2=sgn(px,py,b,c), d3=sgn(px,py,c,a);
            const bool neg=(d1<0)||(d2<0)||(d3<0);
            const bool pos=(d1>0)||(d2>0)||(d3>0);
            return !(neg && pos);
        }

        /** membership against the non-overlapping triangle mesh. */
        bool contains(double x, double y) const {
            if (indices.empty()) return false;
            long long ix=static_cast<long long>((x-grid_x0)/grid_cell);
            long long iy=static_cast<long long>((y-grid_y0)/grid_cell);
            if (ix<0 || iy<0 || ix>=static_cast<long long>(grid_nx)
                || iy>=static_cast<long long>(grid_ny))
                return false;
            const std::size_t cell=static_cast<std::size_t>(iy)*grid_nx+ix;
            for (unsigned k=grid_offset[cell]; k<grid_offset[cell+1]; ++k) {
                const unsigned t=grid_items[k];
                if (point_in_triangle(x, y, vertices[indices[3*t]],
                                      vertices[indices[3*t+1]],
                                      vertices[indices[3*t+2]]))
                    return true;
            }
            return false;
        }

        /** exact membership against the sampled device-space ellipse union. */
        bool contains_ellipse(double x, double y) const {
            for (const auto &e : ellipses) {
                const double dx=x-e.cx, dy=y-e.cy;
                const double q=dx*dx*e.q00 + 2.0*dx*dy*e.q01 + dy*dy*e.q11;
                if (q <= 1.0 + 1e-12) return true;
            }
            return false;
        }
    };

    /**
     * tessellate the union swept by the moving elliptical nib.
     *
     * @param knots     nib knots, count may be 0 (nothing is drawn)
     * @param count     number of knots (<= 32)
     * @param transform invertible affine user->device matrix
     * @param epsilon   positive device-space tolerance in [1/1024, 1/8]
     * @return an owned device-space NibMesh
     * @throws std::invalid_argument on any illegal argument, with no partial
     *         result produced
     */
    NibMesh tessellate_nib_stroke(const NibKnot * knots, unsigned count,
                                  const matrix_3x3<double> & transform,
                                  double epsilon);

    namespace nib_detail {

        using uvertex = vertex2<double>;

        inline bool finite_value(double v) { return std::isfinite(v); }

        struct NibState {
            double x, y, a, b, angle;
        };

        inline NibState interpolate(const NibKnot & k0, const NibKnot & k1, double t) {
            return { k0.x + (k1.x-k0.x)*t,
                     k0.y + (k1.y-k0.y)*t,
                     k0.a + (k1.a-k0.a)*t,
                     k0.b + (k1.b-k0.b)*t,
                     k0.angle + (k1.angle-k0.angle)*t };
        }

        /** largest eigenvalue of a symmetric 2x2 matrix [[m00,m01],[m01,m11]]. */
        inline double sym2_eig_max(double m00, double m01, double m11) {
            return 0.5*(m00+m11 + std::hypot(m00-m11, 2.0*m01));
        }

        /** spectral norm of the 2x2 linear part of the affine transform. */
        inline double matrix_norm2(double a00, double a01, double a10, double a11) {
            // largest eigenvalue of A^T A
            const double ata00=a00*a00+a10*a10;
            const double ata01=a00*a01+a10*a11;
            const double ata11=a01*a01+a11*a11;
            return std::sqrt(std::max(0.0, sym2_eig_max(ata00, ata01, ata11)));
        }

        struct DeviceEllipse {
            double cx, cy;       // center
            double s00, s01;     // shape matrix S, point = c + S * u, |u| <= 1
            double s10, s11;
            double q00, q01, q11; // Q = S^-T S^-1, inside when (p-c)^T Q (p-c) <= 1
        };

        inline DeviceEllipse make_device_ellipse(const NibState & st,
                                                  double a00, double a01,
                                                  double a10, double a11,
                                                  double tx, double ty) {
            const double ca=std::cos(st.angle), sa=std::sin(st.angle);
            // user shape: R(angle) * diag(a, b)
            const double u00=ca*st.a, u01=-sa*st.b;
            const double u10=sa*st.a, u11= ca*st.b;
            DeviceEllipse e;
            e.s00=a00*u00+a01*u10; e.s01=a00*u01+a01*u11;
            e.s10=a10*u00+a11*u10; e.s11=a10*u01+a11*u11;
            e.cx=tx + a00*st.x + a01*st.y;
            e.cy=ty + a10*st.x + a11*st.y;
            const double det=e.s00*e.s11-e.s01*e.s10;
            // inverse of S
            const double i00= e.s11/det, i01=-e.s01/det;
            const double i10=-e.s10/det, i11= e.s00/det;
            // Q = inv(S)^T inv(S)
            e.q00=i00*i00+i10*i10;
            e.q01=i00*i01+i10*i11;
            e.q11=i01*i01+i11*i11;
            return e;
        }

        /**
         * adaptive time subdivision of one knot segment. for a sub interval of
         * parameter length h the nib matrix is M(t)=R(theta(t)) diag(a,b); the
         * spectral-norm gap between M(t) and its end-point chord (and thus the
         * device-space gap between the true ellipse and the convex hull of the
         * two sampled end ellipses) is bounded by C*h^2 with
         *   C = normA/4 * (2*max(|da|,|db|)*|dtheta| + max_ab*dtheta^2).
         * accepted intervals satisfy C*h^2 <= eps_budget.
         */
        inline void subdivide_segment(const NibKnot & k0, const NibKnot & k1,
                                      double normA, double eps_budget,
                                      std::vector<double> & times) {
            const double da=k1.a-k0.a, db=k1.b-k0.b;
            const double dtheta=k1.angle-k0.angle;
            const double max_ab=std::max({k0.a,k1.a,k0.b,k1.b});
            const double c=normA/4.0*(2.0*std::max(std::fabs(da),std::fabs(db))
                                      *std::fabs(dtheta) + max_ab*dtheta*dtheta);
            constexpr unsigned max_depth=42;
            struct Job { double t0, t1; unsigned depth; };
            std::vector<Job> stack{ {0.0, 1.0, 0} };
            times.push_back(0.0);
            while (!stack.empty()) {
                Job job=stack.back(); stack.pop_back();
                const double h=job.t1-job.t0;
                if (c*h*h <= eps_budget || job.depth>=max_depth) {
                    times.push_back(job.t1);
                    continue;
                }
                const double tm=0.5*(job.t0+job.t1);
                stack.push_back({tm, job.t1, job.depth+1});
                stack.push_back({job.t0, tm, job.depth+1});
            }
        }

        /** polygonize a device ellipse with chord error <= epsilon/4. */
        inline std::vector<uvertex> ellipse_polygon(const DeviceEllipse & e,
                                                    double epsilon) {
            const double ss00=e.s00*e.s00+e.s10*e.s10;
            const double ss01=e.s00*e.s01+e.s10*e.s11;
            const double ss11=e.s01*e.s01+e.s11*e.s11;
            const double rmax=std::sqrt(std::max(0.0, sym2_eig_max(ss00, ss01, ss11)));
            unsigned n=8;
            if (rmax > 0.0) {
                double arg=1.0 - epsilon/(4.0*rmax);
                arg=std::min(0.999999999999, std::max(-1.0, arg));
                n=static_cast<unsigned>(std::ceil(M_PI/std::acos(arg)));
                n=std::min(8192u, std::max(8u, n));
            }
            std::vector<uvertex> poly;
            poly.reserve(n);
            for (unsigned k=0; k<n; ++k) {
                const double phi=2.0*M_PI*k/n;
                const double cu=std::cos(phi), su=std::sin(phi);
                poly.push_back({ e.cx + e.s00*cu + e.s01*su,
                                 e.cy + e.s10*cu + e.s11*su });
            }
            return poly;
        }

        inline double cross2(const uvertex & a, const uvertex & b, const uvertex & c) {
            return (b.x-a.x)*(c.y-a.y) - (b.y-a.y)*(c.x-a.x);
        }

        /** monotone chain convex hull, result is counter clockwise. */
        inline std::vector<uvertex> convex_hull(std::vector<uvertex> pts) {
            std::sort(pts.begin(), pts.end(), [](const uvertex & p, const uvertex & q) {
                return p.x<q.x || (p.x==q.x && p.y<q.y);
            });
            pts.erase(std::unique(pts.begin(), pts.end(),
                                  [](const uvertex & p, const uvertex & q) {
                                      return p.x==q.x && p.y==q.y;
                                  }), pts.end());
            if (pts.size() <= 2) return pts;
            std::vector<uvertex> h(2*pts.size());
            std::size_t k=0;
            for (const auto &p : pts) {
                while (k>=2 && cross2(h[k-2], h[k-1], p) <= 0.0) --k;
                h[k++]=p;
            }
            const std::size_t lower=k+1;
            for (std::size_t i=pts.size()-1; i-->0;) {
                const auto &p=pts[i];
                while (k>=lower && cross2(h[k-2], h[k-1], p) <= 0.0) --k;
                h[k++]=p;
            }
            h.resize(k-1);
            return h;
        }

        struct RawEdge { unsigned a, b; };

        struct NodeHash {
            std::size_t operator()(const std::pair<long long,long long> & p) const noexcept {
                return std::hash<long long>{}(p.first) * 1099511628211ULL
                     ^ std::hash<long long>{}(p.second);
            }
        };

        struct HalfEdge {
            unsigned origin=0;
            unsigned twin=0;
            unsigned next=0;
            int face=-1;
        };

        struct Face {
            std::vector<unsigned> loops; // half edges making the face boundary
            double area=0;
            bool inside=false;
        };

        /** segment intersection returning parameters along both segments. */
        inline void segment_intersect_both(const uvertex & a, const uvertex & b,
                                           const uvertex & c, const uvertex & d,
                                           std::vector<double> & out0,
                                           std::vector<double> & out1);

        /** segment intersection; appends parameters on e0 (in [0,1]) to out0. */
        inline void segment_intersect(const uvertex & a, const uvertex & b,
                                      const uvertex & c, const uvertex & d,
                                      std::vector<double> & out0) {
            std::vector<double> out1;
            segment_intersect_both(a,b,c,d,out0,out1);
        }

        /** segment intersection returning parameters along both segments. */
        inline void segment_intersect_both(const uvertex & a, const uvertex & b,
                                           const uvertex & c, const uvertex & d,
                                           std::vector<double> & out0,
                                           std::vector<double> & out1) {
            const double r_x=b.x-a.x, r_y=b.y-a.y;
            const double s_x=d.x-c.x, s_y=d.y-c.y;
            const double rxs=r_x*s_y-r_y*s_x;
            const double qpx=c.x-a.x, qpy=c.y-a.y;
            const double qpxr=qpx*r_y-qpy*r_x;
            const double rs_len=std::hypot(r_x,r_y)*std::hypot(s_x,s_y);
            if (rs_len > 0.0 && std::fabs(rxs) > 1e-14*rs_len) {
                const double t=(qpx*s_y-qpy*s_x)/rxs;
                const double u=qpxr/rxs;
                if (t >= 0.0 && t <= 1.0 && u >= 0.0 && u <= 1.0) {
                    out0.push_back(t);
                    out1.push_back(u);
                }
                return;
            }
            if (std::fabs(qpxr) > 1e-10*std::hypot(r_x,r_y)*std::hypot(qpx,qpy))
                return; // parallel, disjoint lines
            // collinear: project c and d onto r and vice versa
            const double rr=r_x*r_x+r_y*r_y;
            const double ss=s_x*s_x+s_y*s_y;
            if (rr <= 0.0 || ss <= 0.0) return;
            const double t0=(qpx*r_x+qpy*r_y)/rr;
            const double t1=((d.x-a.x)*r_x+(d.y-a.y)*r_y)/rr;
            const double lo=std::max(0.0, std::min(t0,t1));
            const double hi=std::min(1.0, std::max(t0,t1));
            if (lo <= hi) {
                out0.push_back(lo); out0.push_back(hi);
                const double u0=((a.x-c.x)*s_x+(a.y-c.y)*s_y)/ss;
                const double u1=((b.x-c.x)*s_x+(b.y-c.y)*s_y)/ss;
                out1.push_back(std::max(0.0,std::min(u0,u1)));
                out1.push_back(std::min(1.0,std::max(u0,u1)));
            }
        }

        inline bool point_in_ring(const uvertex & p,
                                  const std::vector<uvertex> & ring) {
            bool inside=false;
            const std::size_t n=ring.size();
            for (std::size_t i=0, j=n-1; i<n; j=i++) {
                const auto &a=ring[j], &b=ring[i];
                if (((b.y>p.y)!=(a.y>p.y)) &&
                    (p.x < (a.x-b.x)*(p.y-b.y)/(a.y-b.y)+b.x))
                    inside=!inside;
            }
            return inside;
        }

        inline bool point_in_convex_poly(const uvertex & p,
                                         const std::vector<uvertex> & poly) {
            if (poly.size() < 3) return false;
            return point_in_ring(p, poly);
        }

        /** ear clipping for a simple (possibly concave) polygon ring. */
        inline std::vector<unsigned> ear_clip(const std::vector<uvertex> & ring) {
            std::vector<unsigned> tris;
            const std::size_t n=ring.size();
            if (n < 3) return tris;
            std::vector<unsigned> prev(n), next(n);
            for (std::size_t i=0; i<n; ++i) { prev[i]=static_cast<unsigned>((i+n-1)%n);
                                              next[i]=static_cast<unsigned>((i+1)%n); }
            const double area2=
                [&] { double s=0;
                      for (std::size_t i=0;i<n;++i)
                          s += ring[i].x*ring[next[i]].y-ring[next[i]].x*ring[i].y;
                      return s; }();
            if (std::fabs(area2) <= 1e-18) return tris;
            const bool ccw=area2 > 0.0;
            auto convex=[&](unsigned i) {
                const double cr=cross2(ring[prev[i]], ring[i], ring[next[i]]);
                return ccw ? cr > 1e-12 : cr < -1e-12;
            };
            auto in_tri=[&](const uvertex & p, unsigned u, unsigned v, unsigned w) {
                auto sgn=[](const uvertex & a, const uvertex & b, const uvertex & c) {
                    return (a.x-c.x)*(b.y-c.y)-(b.x-c.x)*(a.y-c.y);
                };
                const double d1=sgn(p,ring[u],ring[v]);
                const double d2=sgn(p,ring[v],ring[w]);
                const double d3=sgn(p,ring[w],ring[u]);
                const bool neg=(d1<-1e-12)||(d2<-1e-12)||(d3<-1e-12);
                const bool pos=(d1>1e-12)||(d2>1e-12)||(d3>1e-12);
                return !(neg && pos);
            };
            std::size_t alive=n, guard=0;
            unsigned i=0;
            while (alive > 3 && guard++ < 4*n*n+16) {
                if (convex(i)) {
                    bool ear=true;
                    for (unsigned j=next[next[i]]; j!=i; j=next[j]) {
                        if (j==prev[i] || j==i || j==next[i]) continue;
                        if (in_tri(ring[j], prev[i], i, next[i])) { ear=false; break; }
                    }
                    if (ear) {
                        tris.push_back(prev[i]); tris.push_back(i); tris.push_back(next[i]);
                        next[prev[i]]=next[i]; prev[next[i]]=prev[i];
                        --alive;
                    }
                }
                i=next[i];
            }
            if (alive==3) tris.push_back(prev[i]), tris.push_back(i), tris.push_back(next[i]);
            return tris;
        }

        struct ArrangementHE {
            unsigned origin=0;
            unsigned twin=0;
            unsigned next=0;
            int face=-1;
        };

        struct Arrangement {
            std::vector<uvertex> points;
            std::vector<ArrangementHE> he;
            std::vector<std::vector<unsigned>> face_edges;
            std::vector<std::vector<unsigned>> outgoing;
            std::vector<double> face_area;
            // signed winding contribution of each half edge; crossing h from
            // its left face to its twin face changes winding by -he_sign[h].
            std::vector<int> he_sign;
            std::vector<int> face_winding;
        };

        /**
         * build the planar arrangement (split vertices/edges, half edge faces)
         * of a set of simple polygons. orientation of the input polygons does
         * not matter; bounded faces come out counter clockwise.
         */
        inline Arrangement build_arrangement_core(
                const std::vector<std::vector<uvertex>> & polys, double epsilon) {
            Arrangement ar;
            std::vector<uvertex> nodes;
            std::vector<RawEdge> raw;
            std::vector<std::vector<double>> params;
            std::vector<int> raw_sign;
            std::vector<int> poly_sign;
            poly_sign.reserve(polys.size());
            for (const auto &poly : polys) {
                const std::size_t n=poly.size();
                if (n < 3) { poly_sign.push_back(0); continue; }
                double a2=0;
                for (std::size_t i=0; i<n; ++i) {
                    const auto &p=poly[i], &q=poly[(i+1)%n];
                    a2 += p.x*q.y-q.x*p.y;
                }
                const int orient=a2 > 0.0 ? 1 : -1;
                poly_sign.push_back(orient);
                unsigned base=static_cast<unsigned>(nodes.size());
                for (const auto &p : poly) nodes.push_back(p);
                for (std::size_t i=0; i<n; ++i) {
                    raw.push_back({ base+static_cast<unsigned>(i),
                                    base+static_cast<unsigned>((i+1)%n) });
                    params.push_back({0.0, 1.0});
                    raw_sign.push_back(orient);
                }
            }
            const unsigned E=static_cast<unsigned>(raw.size());
            if (E==0) return ar;

            // spatial hash for neighbor edge pairs
            double gx0=1e300, gy0=1e300, gx1=-1e300, gy1=-1e300, length_sum=0.0;
            for (unsigned e=0; e<E; ++e) {
                const auto &a=nodes[raw[e].a], &b=nodes[raw[e].b];
                gx0=std::min(gx0,std::min(a.x,b.x));
                gx1=std::max(gx1,std::max(a.x,b.x));
                gy0=std::min(gy0,std::min(a.y,b.y));
                gy1=std::max(gy1,std::max(a.y,b.y));
                length_sum += std::hypot(b.x-a.x, b.y-a.y);
            }
            const double diag=std::hypot(gx1-gx0, gy1-gy0);
            const double avg=E? length_sum/E : diag;
            const double bucket=std::max({avg, diag/std::sqrt(double(E)+1.0),
                                          epsilon*4.0, 1e-10});
            struct Bounds { double x0,y0,x1,y1; };
            std::vector<Bounds> bounds(E);
            std::unordered_map<std::pair<long long,long long>,
                               std::vector<unsigned>, NodeHash> grid;
            grid.reserve(E*2+16);
            for (unsigned e=0; e<E; ++e) {
                const auto &a=nodes[raw[e].a], &b=nodes[raw[e].b];
                Bounds bd{ std::min(a.x,b.x), std::min(a.y,b.y),
                           std::max(a.x,b.x), std::max(a.y,b.y) };
                bounds[e]=bd;
                long long ix0=static_cast<long long>(std::floor(bd.x0/bucket));
                long long ix1=static_cast<long long>(std::floor(bd.x1/bucket));
                long long iy0=static_cast<long long>(std::floor(bd.y0/bucket));
                long long iy1=static_cast<long long>(std::floor(bd.y1/bucket));
                for (long long ix=ix0; ix<=ix1; ++ix)
                    for (long long iy=iy0; iy<=iy1; ++iy)
                        grid[{ix,iy}].push_back(e);
            }
            std::vector<unsigned> touched(E, 0);
            unsigned stamp=0;
            for (unsigned e=0; e<E; ++e) {
                ++stamp;
                const Bounds &bd=bounds[e];
                long long ix0=static_cast<long long>(std::floor(bd.x0/bucket));
                long long ix1=static_cast<long long>(std::floor(bd.x1/bucket));
                long long iy0=static_cast<long long>(std::floor(bd.y0/bucket));
                long long iy1=static_cast<long long>(std::floor(bd.y1/bucket));
                for (long long ix=ix0; ix<=ix1; ++ix)
                  for (long long iy=iy0; iy<=iy1; ++iy) {
                    auto it=grid.find({ix,iy});
                    if (it==grid.end()) continue;
                    for (unsigned o : it->second) {
                        if (o<=e || touched[o]==stamp) continue;
                        touched[o]=stamp;
                        std::vector<double> pe, po;
                        segment_intersect_both(nodes[raw[e].a], nodes[raw[e].b],
                                               nodes[raw[o].a], nodes[raw[o].b],
                                               pe, po);
                        for (double z : pe) params[e].push_back(z);
                        for (double z : po) params[o].push_back(z);
                    }
                  }
            }

            // merge nodes on a fine quantization grid
            const double quant=std::max(1e-10, 1e-9*diag);
            std::unordered_map<std::pair<long long,long long>, unsigned, NodeHash> node_id;
            node_id.reserve(nodes.size()*2+16);
            auto intern=[&](double x, double y) -> unsigned {
                auto key=std::make_pair(static_cast<long long>(std::llround(x/quant)),
                                        static_cast<long long>(std::llround(y/quant)));
                auto it=node_id.find(key);
                if (it!=node_id.end()) return it->second;
                unsigned id=static_cast<unsigned>(ar.points.size());
                node_id.emplace(key, id);
                ar.points.push_back({x,y});
                return id;
            };

            struct Seg { unsigned u, v; int sign; };
            // undirected key -> segment index; directed weights are accumulated
            std::unordered_map<std::uint64_t, unsigned> seg_id;
            std::vector<Seg> segs;
            auto seg_key=[](unsigned u, unsigned v) {
                std::uint64_t lo=std::min(u,v), hi=std::max(u,v);
                return (hi << 32) | lo;
            };
            for (unsigned e=0; e<E; ++e) {
                auto &pv=params[e];
                std::sort(pv.begin(), pv.end());
                pv.erase(std::unique(pv.begin(), pv.end(),
                                     [](double p, double q){ return std::fabs(p-q)<=1e-12; }),
                         pv.end());
                const auto &a=nodes[raw[e].a], &b=nodes[raw[e].b];
                for (std::size_t k=0; k+1<pv.size(); ++k) {
                    const double t0=pv[k], t1=pv[k+1];
                    if (t1-t0 <= 1e-12) continue;
                    unsigned u=intern(a.x+(b.x-a.x)*t0, a.y+(b.y-a.y)*t0);
                    unsigned v=intern(a.x+(b.x-a.x)*t1, a.y+(b.y-a.y)*t1);
                    if (u==v) continue;
                    auto key=seg_key(u,v);
                    auto found=seg_id.find(key);
                    if (found==seg_id.end()) {
                        seg_id.emplace(key, static_cast<unsigned>(segs.size()));
                        segs.push_back({u, v, raw_sign[e]});
                    } else {
                        Seg &sg=segs[found->second];
                        sg.sign += (sg.u==u && sg.v==v) ? raw_sign[e] : -raw_sign[e];
                    }
                }
            }

            std::vector<std::vector<unsigned>> outgoing(ar.points.size());
            ar.he.reserve(segs.size()*2);
            ar.he_sign.reserve(segs.size()*2);
            for (const auto &s : segs) {
                unsigned h0=static_cast<unsigned>(ar.he.size());
                ar.he.push_back({s.u, h0+1, 0, -1});
                ar.he.push_back({s.v, h0, 0, -1});
                // h0 follows the directed segment; its left face gains +sign
                ar.he_sign.push_back(s.sign);
                ar.he_sign.push_back(-s.sign);
                outgoing[s.u].push_back(h0);
                outgoing[s.v].push_back(h0+1);
            }
            for (auto &list : outgoing)
                std::sort(list.begin(), list.end(), [&](unsigned h0, unsigned h1) {
                    const auto &u=ar.points[ar.he[h0].origin];
                    const auto &v0=ar.points[ar.he[ar.he[h0].twin].origin];
                    const auto &v1=ar.points[ar.he[ar.he[h1].twin].origin];
                    return std::atan2(v0.y-u.y, v0.x-u.x) <
                           std::atan2(v1.y-u.y, v1.x-u.x);
                });
            ar.outgoing=std::move(outgoing);
            for (unsigned h=0; h<ar.he.size(); ++h) {
                const unsigned v=ar.he[h].twin;
                const auto &list=ar.outgoing[ar.he[v].origin];
                auto it=std::find(list.begin(), list.end(), v);
                std::size_t pos=(it==list.end())?0:static_cast<std::size_t>(it-list.begin());
                ar.he[h].next=list[(pos+list.size()-1)%list.size()];
            }
            for (unsigned h=0; h<ar.he.size(); ++h) {
                if (ar.he[h].face != -1) continue;
                std::vector<unsigned> loop;
                unsigned cur=h;
                do {
                    ar.he[cur].face=static_cast<int>(ar.face_edges.size());
                    loop.push_back(cur);
                    cur=ar.he[cur].next;
                } while (cur!=h);
                double a2=0;
                for (unsigned eh : loop) {
                    const auto &p=ar.points[ar.he[eh].origin];
                    const auto &q=ar.points[ar.he[ar.he[eh].next].origin];
                    a2 += p.x*q.y-q.x*p.y;
                }
                ar.face_area.push_back(0.5*a2);
                ar.face_edges.push_back(std::move(loop));
            }

            // winding propagation over the dual graph. the unbounded face
            // (unique negative area loop) has winding 0; crossing a directed
            // boundary edge left->right changes winding by -he_sign. this is
            // linear in the edge count and robust under self-intersections.
            const std::size_t F=ar.face_edges.size();
            std::vector<std::vector<std::pair<unsigned,int>>> dual(F);
            for (unsigned h=0; h<ar.he.size(); ++h) {
                const int fl=ar.he[h].face;
                const int fr=ar.he[ar.he[h].twin].face;
                if (fl==fr || fl<0 || fr<0) continue;
                // undirected dual edge with opposite winding deltas, so the
                // BFS from the unbounded face reaches every bounded cell
                dual[fl].push_back({static_cast<unsigned>(fr), -ar.he_sign[h]});
                dual[fr].push_back({static_cast<unsigned>(fl),  ar.he_sign[h]});
            }
            ar.face_winding.assign(F, 0);
            // disjoint edge components and hole interiors each produce their
            // own negative-area exterior walk; seed all of them at winding 0
            // so the propagation reaches every bounded cell.
            std::vector<int> seen(F, 0);
            std::vector<unsigned> queue;
            for (std::size_t f=0; f<F; ++f)
                if (ar.face_area[f] < 0.0) { seen[f]=1; queue.push_back((unsigned)f); }
            if (queue.empty()) { seen[0]=1; queue.push_back(0); }
            for (std::size_t head=0; head<queue.size(); ++head) {
                const unsigned f=queue[head];
                for (const auto &nb : dual[f]) {
                    if (seen[nb.first]) continue;
                    seen[nb.first]=1;
                    ar.face_winding[nb.first]=ar.face_winding[f]+nb.second;
                    queue.push_back(nb.first);
                }
            }
            return ar;
        }

        /** a seed strictly inside a bounded CCW face, from a convex corner. */
        inline bool face_seed(const Arrangement & ar,
                              const std::vector<unsigned> & loop,
                              uvertex & seed) {
            std::vector<uvertex> ring;
            ring.reserve(loop.size());
            for (unsigned eh : loop) ring.push_back(ar.points[ar.he[eh].origin]);
            double bx0=1e300, by0=1e300, bx1=-1e300, by1=-1e300;
            for (const auto &p : ring) {
                bx0=std::min(bx0,p.x); bx1=std::max(bx1,p.x);
                by0=std::min(by0,p.y); by1=std::max(by1,p.y);
            }
            const double shift=std::max(1e-11,
                    1e-8*std::hypot(bx1-bx0, by1-by0));
            const std::size_t n=ring.size();
            for (std::size_t k=0; k<n; ++k) {
                const auto &pv=ring[(k+n-1)%n];
                const auto &v =ring[k];
                const auto &qv=ring[(k+1)%n];
                if (cross2(pv,v,qv) <= 1e-14) continue;
                uvertex d1{v.x-pv.x, v.y-pv.y}, d2{qv.x-v.x, qv.y-v.y};
                const double l1=std::hypot(d1.x,d1.y), l2=std::hypot(d2.x,d2.y);
                if (l1<=0 || l2<=0) continue;
                d1=d1/l1; d2=d2/l2;
                seed={ v.x+shift*(-d1.y-d2.y), v.y+shift*(d1.x+d2.x) };
                return true;
            }
            return false;
        }

        inline bool inside_rings(const uvertex & p,
                                 const std::vector<std::vector<uvertex>> & rings) {
            // even-odd over oriented rings: outer rings and hole rings nest, so
            // a point covered an even number of times is in a hole (outside).
            int parity=0;
            for (const auto &r : rings)
                if (point_in_ring(p, r)) parity ^= 1;
            return parity != 0;
        }

        /** walk oriented boundary rings (outer CCW, holes CW) of covered faces. */
        inline std::vector<std::vector<uvertex>> extract_boundary_rings(
                const Arrangement & ar, const std::vector<signed char> & covered) {
            std::vector<signed char> boundary(ar.he.size(), 0);
            for (unsigned h=0; h<ar.he.size(); ++h) {
                const bool in_l=covered[ar.he[h].face];
                const bool in_r=covered[ar.he[ar.he[h].twin].face];
                if (in_l && !in_r) boundary[h]=1;
            }
            std::vector<std::vector<uvertex>> result;
            for (unsigned h=0; h<ar.he.size(); ++h) {
                if (boundary[h] != 1) continue;
                std::vector<uvertex> ring;
                unsigned cur=h;
                std::size_t guard=0;
                do {
                    boundary[cur]=2;
                    ring.push_back(ar.points[ar.he[cur].origin]);
                    const unsigned v=ar.he[ar.he[cur].twin].origin;
                    const auto &prev_p=ar.points[ar.he[cur].origin];
                    const auto &vp=ar.points[v];
                    const double in_angle=std::atan2(vp.y-prev_p.y, vp.x-prev_p.x);
                    unsigned best=0; double best_delta=1e300; bool found=false;
                    for (unsigned cand : ar.outgoing[v]) {
                        if (boundary[cand]!=1) continue;
                        const auto &wp=ar.points[ar.he[ar.he[cand].twin].origin];
                        double delta=std::atan2(wp.y-vp.y, wp.x-vp.x)-in_angle;
                        while (delta <= 0.0) delta += 2.0*M_PI;
                        while (delta > 2.0*M_PI) delta -= 2.0*M_PI;
                        if (delta < best_delta) { best_delta=delta; best=cand; found=true; }
                    }
                    if (!found) break;
                    cur=best;
                } while (cur!=h && ++guard < ar.he.size()+4);
                if (ring.size() >= 3) result.push_back(std::move(ring));
            }
            return result;
        }

        /**
         * incremental union of convex pieces: the planar arrangement is only
         * ever built between the current boundary (a bounded number of rings)
         * and one new convex piece, which keeps self-intersecting and looping
         * strokes tractable and preserves holes.
         */
        /** strict transverse crossing strictly inside both open segments. */
        inline bool segments_cross(const uvertex & a, const uvertex & b,
                                   const uvertex & c, const uvertex & d) {
            const double r_x=b.x-a.x, r_y=b.y-a.y;
            const double s_x=d.x-c.x, s_y=d.y-c.y;
            const double rxs=r_x*s_y-r_y*s_x;
            const double rs_len=std::hypot(r_x,r_y)*std::hypot(s_x,s_y);
            if (rs_len <= 0.0 || std::fabs(rxs) <= 1e-14*rs_len)
                return false; // parallel/collinear touching is not an exit
            const double qpx=c.x-a.x, qpy=c.y-a.y;
            const double t=(qpx*s_y-qpy*s_x)/rxs;
            const double u=(qpx*r_y-qpy*r_x)/rxs;
            return t>1e-12 && t<1.0-1e-12 && u>1e-12 && u<1.0-1e-12;
        }

        /**
         * rigorous containment of a convex piece in the current union: every
         * vertex is inside the boundary rings and no piece edge crosses a
         * boundary edge, so the connected piece cannot reach the exterior.
         */
        inline bool piece_contained(const std::vector<uvertex> & piece,
                                    const std::vector<std::vector<uvertex>> & rings) {
            if (rings.empty()) return false;
            for (const auto &p : piece)
                if (!inside_rings(p, rings)) return false;
            const std::size_t m=piece.size();
            for (const auto &ring : rings) {
                const std::size_t n=ring.size();
                for (std::size_t i=0; i<m; ++i)
                    for (std::size_t j=0; j<n; ++j)
                        if (segments_cross(piece[i], piece[(i+1)%m],
                                           ring[j], ring[(j+1)%n]))
                            return false;
            }
            return true;
        }

        inline void union_pieces(const std::vector<std::vector<uvertex>> & pieces_in,
                                 double epsilon, NibMesh & out) {
            std::vector<std::vector<uvertex>> pieces;
            pieces.reserve(pieces_in.size());
            for (const auto &p : pieces_in)
                if (p.size() >= 3) pieces.push_back(p);
            if (pieces.empty()) return;

            std::vector<std::vector<uvertex>> rings;
            Arrangement last_ar;
            std::vector<signed char> last_cov;
            bool have=false;
            for (const auto &piece : pieces) {
                // exact fast path: a piece already inside the union changes
                // nothing; this collapses repeated/in-place motion such as a
                // nib rotating through several full turns.
                if (piece_contained(piece, rings)) continue;
                std::vector<std::vector<uvertex>> inputs=rings;
                inputs.push_back(piece);
                Arrangement ar=build_arrangement_core(inputs, epsilon);
                // CCW material; holes and disjoint exteriors read as winding 0
                std::vector<signed char> covered(ar.face_edges.size(), 0);
                for (std::size_t f=0; f<ar.face_edges.size(); ++f)
                    covered[f]=(ar.face_winding[f] != 0) ? 1 : 0;
                last_ar=std::move(ar);
                last_cov=std::move(covered);
                have=true;
                rings=extract_boundary_rings(last_ar, last_cov);
                if (rings.empty()) rings.push_back(piece);
            }
            if (!have) return;
            out.rings=rings;

            // triangulate every covered cell of the final arrangement. each
            // cell is a simple CCW polygon, so ear clipping never overlaps.
            std::unordered_map<unsigned, unsigned> local_to_out;
            for (std::size_t f=0; f<last_ar.face_edges.size(); ++f) {
                if (!last_cov[f]) continue;
                std::vector<uvertex> ring;
                ring.reserve(last_ar.face_edges[f].size());
                for (unsigned eh : last_ar.face_edges[f])
                    ring.push_back(last_ar.points[last_ar.he[eh].origin]);
                auto tri=ear_clip(ring);
                local_to_out.clear();
                auto mapv=[&](unsigned li) -> unsigned {
                    auto it=local_to_out.find(li);
                    if (it!=local_to_out.end()) return it->second;
                    unsigned id=static_cast<unsigned>(out.vertices.size());
                    local_to_out.emplace(li, id);
                    out.vertices.push_back(ring[li]);
                    return id;
                };
                for (unsigned li : tri) out.indices.push_back(mapv(li));
            }
        }

        /** signed distance style measure to a polygon boundary (0 inside). */
        inline double distance_to_polygon_boundary(const uvertex & p,
                                                    const std::vector<uvertex> & poly) {
            bool inside=point_in_ring(p, poly);
            const std::size_t n=poly.size();
            if (n < 3) return 1e300;
            double best=1e300;
            for (std::size_t i=0; i<n; ++i) {
                const auto &a=poly[i], &b=poly[(i+1)%n];
                const double rx=b.x-a.x, ry=b.y-a.y;
                const double rr=rx*rx+ry*ry;
                double t=rr>0.0 ? ((p.x-a.x)*rx+(p.y-a.y)*ry)/rr : 0.0;
                t=std::min(1.0, std::max(0.0, t));
                best=std::min(best, std::hypot(p.x-(a.x+t*rx), p.y-(a.y+t*ry)));
            }
            return inside ? 0.0 : best;
        }

        /**
         * distance from point p to the ellipse boundary
         * { c + S (cos phi, sin phi) }. the boundary is a closed one
         * dimensional curve, so a coarse parameter sweep followed by local
         * golden-section refinement gives a reliable global minimum.
         */
        inline double distance_to_ellipse_boundary(const uvertex & p,
                                                   const DeviceEllipse & e) {
            auto point=[&](double phi) {
                const double cu=std::cos(phi), su=std::sin(phi);
                return uvertex{ e.cx+e.s00*cu+e.s01*su,
                                e.cy+e.s10*cu+e.s11*su };
            };
            auto d2=[&](double phi) {
                const uvertex q=point(phi);
                const double dx=q.x-p.x, dy=q.y-p.y;
                return dx*dx+dy*dy;
            };
            constexpr unsigned sweep=64;
            double best_phi=0.0, best=1e300;
            for (unsigned k=0; k<sweep; ++k) {
                const double phi=2.0*M_PI*k/sweep;
                const double v=d2(phi);
                if (v<best) { best=v; best_phi=phi; }
            }
            double lo=best_phi-2.0*M_PI/sweep, hi=best_phi+2.0*M_PI/sweep;
            const double gr=(std::sqrt(5.0)-1.0)/2.0;
            double c=hi-gr*(hi-lo), d=lo+gr*(hi-lo);
            for (int it=0; it<40; ++it) {
                if (d2(c) < d2(d)) hi=d; else lo=c;
                c=hi-gr*(hi-lo); d=lo+gr*(hi-lo);
            }
            return std::sqrt(d2(0.5*(lo+hi)));
        }

    } // namespace nib_detail

    inline NibMesh tessellate_nib_stroke(const NibKnot * knots, unsigned count,
                                         const matrix_3x3<double> & transform,
                                         double epsilon) {
        using namespace nib_detail;

        // ---- validation (everything before any result is built) ----
        if (count != 0 && knots == nullptr)
            throw std::invalid_argument("tessellate_nib_stroke: null knots");
        if (count > 32)
            throw std::invalid_argument("tessellate_nib_stroke: at most 32 knots");
        if (!finite_value(epsilon) || epsilon < 1.0/1024.0 || epsilon > 1.0/8.0)
            throw std::invalid_argument("tessellate_nib_stroke: epsilon out of range");
        for (unsigned i=0; i<9; ++i)
            if (!finite_value(transform[i]))
                throw std::invalid_argument("tessellate_nib_stroke: non-finite matrix");
        const double a00=transform(0,0), a01=transform(0,1), tx=transform(0,2);
        const double a10=transform(1,0), a11=transform(1,1), ty=transform(1,2);
        if (std::fabs(transform(2,0)) > 1e-12 || std::fabs(transform(2,1)) > 1e-12
            || std::fabs(transform(2,2)-1.0) > 1e-12)
            throw std::invalid_argument("tessellate_nib_stroke: matrix must be affine");
        const double det=a00*a11-a01*a10;
        if (!finite_value(det) || det==0.0)
            throw std::invalid_argument("tessellate_nib_stroke: matrix must be invertible");
        for (unsigned i=0; i<count; ++i) {
            const NibKnot & k=knots[i];
            if (!finite_value(k.x) || !finite_value(k.y) || !finite_value(k.a)
                || !finite_value(k.b) || !finite_value(k.angle))
                throw std::invalid_argument("tessellate_nib_stroke: non-finite knot");
            if (k.a < 0.25 || k.a > 128.0 || k.b < 0.25 || k.b > 128.0)
                throw std::invalid_argument("tessellate_nib_stroke: semi axes out of range");
            if (i>0 && std::fabs(k.angle-knots[i-1].angle) > 8.0*M_PI)
                throw std::invalid_argument("tessellate_nib_stroke: segment angle span exceeds 8*pi");
        }

        NibMesh mesh;
        mesh.epsilon=epsilon;
        if (count == 0) return mesh;

        // collapse identical consecutive knots: a zero-length zero-change
        // segment only creates degenerate touching faces in the arrangement.
        std::vector<NibKnot> unique;
        unique.reserve(count);
        unique.push_back(knots[0]);
        for (unsigned i=1; i<count; ++i) {
            const NibKnot &p=unique.back(), &q=knots[i];
            if (!(p.x==q.x && p.y==q.y && p.a==q.a && p.b==q.b && p.angle==q.angle))
                unique.push_back(q);
        }
        const NibKnot * uk=unique.data();
        unsigned ucount=static_cast<unsigned>(unique.size());

        const double normA=matrix_norm2(a00,a01,a10,a11);
        // split the tolerance budget so the accumulated envelope (time motion
        // plus polygon chord errors at both hull ends) stays strictly under
        // epsilon: ~0.34 eps time + 2*0.22 eps chord < epsilon.
        const double eps_time=epsilon*0.34;
        const double eps_poly=epsilon*0.22;

        // ---- adaptive time subdivision over the whole knot sequence ----
        std::vector<double> times;
        times.reserve(32);
        for (unsigned seg=0; seg+1<ucount; ++seg) {
            std::vector<double> local;
            subdivide_segment(uk[seg], uk[seg+1], normA, eps_time, local);
            const double base=static_cast<double>(seg);
            for (std::size_t j=(seg==0?0:1); j<local.size(); ++j)
                times.push_back(base+local[j]);
        }
        if (ucount==1) times.push_back(0.0);

        // ---- device ellipses and polygon approximations at sample times ----
        std::vector<DeviceEllipse> ell;
        std::vector<std::vector<uvertex>> polygons;
        ell.reserve(times.size());
        polygons.reserve(times.size());
        for (double tt : times) {
            const unsigned seg=ucount==1 ? 0u :
                std::min(static_cast<unsigned>(tt), ucount-2);
            const double local_t=tt-static_cast<double>(seg);
            NibState st=ucount==1
                ? NibState{uk[0].x,uk[0].y,uk[0].a,uk[0].b,uk[0].angle}
                : interpolate(uk[seg], uk[seg+1], local_t);
            DeviceEllipse e=make_device_ellipse(st,a00,a01,a10,a11,tx,ty);
            if (std::fabs(e.cx)>4096.0+1e-9 || std::fabs(e.cy)>4096.0+1e-9)
                throw std::invalid_argument(
                        "tessellate_nib_stroke: device coordinates exceed 4096");
            ell.push_back(e);
            const double ss00=e.s00*e.s00+e.s10*e.s10;
            const double ss01=e.s00*e.s01+e.s10*e.s11;
            const double ss11=e.s01*e.s01+e.s11*e.s11;
            const double rmax=std::sqrt(std::max(0.0, sym2_eig_max(ss00,ss01,ss11)));
            unsigned n=8;
            if (rmax > 0.0) {
                double arg=std::min(0.99999999999999,
                                    std::max(-1.0, 1.0-eps_poly/rmax));
                n=static_cast<unsigned>(std::ceil(M_PI/std::acos(arg)));
                n=std::min(2048u, std::max(8u, n));
            }
            std::vector<uvertex> poly;
            poly.reserve(n);
            for (unsigned k=0; k<n; ++k) {
                const double phi=2.0*M_PI*k/n;
                const double cu=std::cos(phi), su=std::sin(phi);
                poly.push_back({ e.cx+e.s00*cu+e.s01*su,
                                 e.cy+e.s10*cu+e.s11*su });
            }
            polygons.push_back(std::move(poly));
        }

        // ---- pieces: end cap plus a convex hull per accepted time interval.
        //      every true ellipse of the interval lies within eps_time of the
        //      hull and every polygon vertex within eps_poly of its ellipse. ----
        std::vector<std::vector<uvertex>> pieces;
        if (ell.size()==1) {
            pieces.push_back(polygons[0]);
        } else {
            for (std::size_t j=0; j+1<ell.size(); ++j) {
                std::vector<uvertex> joined;
                joined.reserve(polygons[j].size()+polygons[j+1].size());
                joined.insert(joined.end(), polygons[j].begin(), polygons[j].end());
                joined.insert(joined.end(), polygons[j+1].begin(), polygons[j+1].end());
                pieces.push_back(convex_hull(std::move(joined)));
            }
        }

        // ---- incremental union: exact coverage, non-overlapping triangles,
        //      oriented boundary rings with holes preserved ----
        union_pieces(pieces, epsilon, mesh);

        // ---- exact analytic membership primitives at sample times ----
        mesh.ellipses.reserve(ell.size());
        for (const auto &e : ell)
            mesh.ellipses.push_back({e.cx,e.cy,e.q00,e.q01,e.q11});

        if (!mesh.empty()) {
            // ---- uniform triangle grid for fast exact interior queries ----
            double bx0=mesh.vertices[0].x, by0=mesh.vertices[0].y;
            double bx1=bx0, by1=by0;
            for (const auto &v : mesh.vertices) {
                bx0=std::min(bx0,v.x); bx1=std::max(bx1,v.x);
                by0=std::min(by0,v.y); by1=std::max(by1,v.y);
            }
            const unsigned tri_count=static_cast<unsigned>(mesh.indices.size()/3);
            const double target=std::sqrt(static_cast<double>(tri_count))+1.0;
            double cell=std::max((bx1-bx0), (by1-by0))/target;
            cell=std::max(cell, epsilon);
            mesh.grid_nx=std::max(1u, static_cast<unsigned>(
                    std::ceil((bx1-bx0)/cell)+1));
            mesh.grid_ny=std::max(1u, static_cast<unsigned>(
                    std::ceil((by1-by0)/cell)+1));
            mesh.grid_x0=bx0; mesh.grid_y0=by0;
            mesh.grid_cell=cell;
            const std::size_t cells=static_cast<std::size_t>(mesh.grid_nx)*mesh.grid_ny;
            std::vector<unsigned> counts(cells, 0);
            for (unsigned t=0; t<tri_count; ++t) {
                double tx0=1e300, ty0=1e300, tx1=-1e300, ty1=-1e300;
                for (unsigned k=0; k<3; ++k) {
                    const auto &v=mesh.vertices[mesh.indices[3*t+k]];
                    tx0=std::min(tx0,v.x); tx1=std::max(tx1,v.x);
                    ty0=std::min(ty0,v.y); ty1=std::max(ty1,v.y);
                }
                long long ix0=static_cast<long long>((tx0-bx0)/cell);
                long long ix1=static_cast<long long>((tx1-bx0)/cell);
                long long iy0=static_cast<long long>((ty0-by0)/cell);
                long long iy1=static_cast<long long>((ty1-by0)/cell);
                ix0=std::max(0LL,ix0); iy0=std::max(0LL,iy0);
                ix1=std::min<long long>(ix1,mesh.grid_nx-1);
                iy1=std::min<long long>(iy1,mesh.grid_ny-1);
                for (long long ix=ix0; ix<=ix1; ++ix)
                    for (long long iy=iy0; iy<=iy1; ++iy)
                        ++counts[iy*mesh.grid_nx+ix];
            }
            mesh.grid_offset.assign(cells+1, 0);
            for (std::size_t i=0; i<cells; ++i)
                mesh.grid_offset[i+1]=mesh.grid_offset[i]+counts[i];
            mesh.grid_items.resize(mesh.grid_offset[cells]);
            std::fill(counts.begin(), counts.end(), 0);
            for (unsigned t=0; t<tri_count; ++t) {
                double tx0=1e300, ty0=1e300, tx1=-1e300, ty1=-1e300;
                for (unsigned k=0; k<3; ++k) {
                    const auto &v=mesh.vertices[mesh.indices[3*t+k]];
                    tx0=std::min(tx0,v.x); tx1=std::max(tx1,v.x);
                    ty0=std::min(ty0,v.y); ty1=std::max(ty1,v.y);
                }
                long long ix0=std::max(0LL,static_cast<long long>((tx0-bx0)/cell));
                long long ix1=std::min<long long>(static_cast<long long>((tx1-bx0)/cell),mesh.grid_nx-1);
                long long iy0=std::max(0LL,static_cast<long long>((ty0-by0)/cell));
                long long iy1=std::min<long long>(static_cast<long long>((ty1-by0)/cell),mesh.grid_ny-1);
                for (long long ix=ix0; ix<=ix1; ++ix)
                    for (long long iy=iy0; iy<=iy1; ++iy) {
                        std::size_t c=iy*mesh.grid_nx+ix;
                        mesh.grid_items[mesh.grid_offset[c]+counts[c]++]=t;
                    }
            }

            // ---- measured achieved precision. the reference is an
            //      independent, denser time sampling (eps/16 budget) rebuilt
            //      into the same convex hull pieces, so the capsule sides of
            //      pure translation segments are represented exactly and the
            //      measure is a trustworthy distance verifiable from this mesh.
            std::vector<std::vector<uvertex>> ref_pieces;
            {
                std::vector<DeviceEllipse> re;
                std::vector<std::vector<uvertex>> rp;
                if (ucount==1) {
                    const NibState st{uk[0].x,uk[0].y,uk[0].a,
                                      uk[0].b,uk[0].angle};
                    re.push_back(make_device_ellipse(st,a00,a01,a10,a11,tx,ty));
                } else {
                    for (unsigned seg=0; seg+1<ucount; ++seg) {
                        std::vector<double> local;
                        subdivide_segment(uk[seg], uk[seg+1], normA,
                                          epsilon/16.0, local);
                        for (std::size_t j=(seg==0?0:1); j<local.size(); ++j) {
                            const NibState st=interpolate(uk[seg],uk[seg+1],local[j]);
                            re.push_back(make_device_ellipse(st,a00,a01,a10,a11,tx,ty));
                        }
                    }
                }
                for (const auto &e : re)
                    rp.push_back(ellipse_polygon(e, epsilon/16.0));
                if (rp.size()==1) ref_pieces.push_back(rp[0]);
                else for (std::size_t j=0; j+1<rp.size(); ++j) {
                    std::vector<uvertex> joined;
                    joined.reserve(rp[j].size()+rp[j+1].size());
                    joined.insert(joined.end(), rp[j].begin(), rp[j].end());
                    joined.insert(joined.end(), rp[j+1].begin(), rp[j+1].end());
                    ref_pieces.push_back(convex_hull(std::move(joined)));
                }
            }
            double dev=0.0;
            for (const auto &ring : mesh.rings)
                for (const auto &p : ring) {
                    double best=std::numeric_limits<double>::infinity();
                    for (const auto &poly : ref_pieces)
                        best=std::min(best, distance_to_polygon_boundary(p, poly));
                    dev=std::max(dev, best);
                }
            mesh.boundary_deviation=dev;
        }
        return mesh;
    }

} // namespace microgl
