// Tests for the skin-aware simplification mode of simplify_mesh().
//
// The checks rebuild the original per-pose plane quadrics, the merged
// cluster weights and the candidate sets independently, then replay the
// accepted collapse sequence record by record: weights, candidate
// legality (cumulative displacement + per-pose flips), cost and chosen
// rest position are all verified against the spec.

#include "task_support/check.h"
#include "src.cmd/Simplify.h"

#include <vector>
#include <array>
#include <map>
#include <set>
#include <cmath>
#include <cfloat>
#include <cstring>

using namespace Simplify;

namespace {

typedef std::array<double,3> V3;
typedef std::array<double,12> M34;

V3 v3(double x, double y, double z) { V3 v = {{x,y,z}}; return v; }
V3 vadd(V3 a, V3 b) { return v3(a[0]+b[0], a[1]+b[1], a[2]+b[2]); }
V3 vsub(V3 a, V3 b) { return v3(a[0]-b[0], a[1]-b[1], a[2]-b[2]); }
V3 vscale(V3 a, double s) { return v3(a[0]*s, a[1]*s, a[2]*s); }
V3 vcross(V3 a, V3 b) {
    return v3(a[1]*b[2]-a[2]*b[1], a[2]*b[0]-a[0]*b[2], a[0]*b[1]-a[1]*b[0]);
}
double vdot(V3 a, V3 b) { return a[0]*b[0]+a[1]*b[1]+a[2]*b[2]; }
double vlen(V3 a) { return std::sqrt(vdot(a,a)); }
double vdist(V3 a, V3 b) { return vlen(vsub(a,b)); }

M34 mat_identity() { M34 m; m.fill(0.0); m[0]=m[5]=m[10]=1.0; return m; }
M34 mat_translation(double x, double y, double z) {
    M34 m = mat_identity(); m[3]=x; m[7]=y; m[11]=z; return m;
}
M34 mat_rotz(double a) {
    M34 m = mat_identity();
    m[0]=std::cos(a); m[1]=-std::sin(a);
    m[4]=std::sin(a); m[5]= std::cos(a);
    return m;
}
M34 mat_rotx(double a) {
    M34 m = mat_identity();
    m[5]=std::cos(a); m[6]=-std::sin(a);
    m[9]=std::sin(a); m[10]=std::cos(a);
    return m;
}
V3 mat_apply(const M34 &m, V3 p) {
    return v3(m[0]*p[0]+m[1]*p[1]+m[2]*p[2]+m[3],
              m[4]*p[0]+m[5]*p[1]+m[6]*p[2]+m[7],
              m[8]*p[0]+m[9]*p[1]+m[10]*p[2]+m[11]);
}

Influence inf(int bone, double weight) { Influence i; i.bone=bone; i.weight=weight; return i; }

std::vector<Influence> canon(std::vector<Influence> w) {
    std::map<int,double> acc;
    for (size_t k=0;k<w.size();++k) acc[w[k].bone] += w[k].weight;
    std::vector<Influence> out;
    for (std::map<int,double>::iterator it=acc.begin(); it!=acc.end(); ++it)
        if (it->second != 0.0) out.push_back(inf(it->first, it->second));
    return out;
}

V3 skin_point(const std::vector<Influence> &w, const std::vector<M34> &pose, V3 p) {
    V3 r = v3(0,0,0);
    for (size_t k=0;k<w.size();++k) {
        V3 q = mat_apply(pose[w[k].bone], p);
        r = vadd(r, vscale(q, w[k].weight));
    }
    return r;
}

M34 affine_of(const std::vector<Influence> &w, const std::vector<M34> &pose) {
    M34 A; A.fill(0.0);
    for (size_t k=0;k<w.size();++k)
        for (int c=0;c<12;++c) A[c] += w[k].weight * pose[w[k].bone][c];
    return A;
}

// mass averaged merge (mass = member count)
std::vector<Influence> merge_w(const std::vector<Influence> &a, double ma,
                               const std::vector<Influence> &b, double mb) {
    std::map<int,double> acc;
    for (size_t k=0;k<a.size();++k) acc[a[k].bone] += a[k].weight * ma / (ma+mb);
    for (size_t k=0;k<b.size();++k) acc[b[k].bone] += b[k].weight * mb / (ma+mb);
    std::vector<Influence> out;
    for (std::map<int,double>::iterator it=acc.begin(); it!=acc.end(); ++it)
        if (it->second != 0.0) out.push_back(inf(it->first, it->second));
    return out;
}

bool weights_close(const std::vector<Influence> &a, const std::vector<Influence> &b, double tol) {
    if (a.size() != b.size()) return false;
    for (size_t k=0;k<a.size();++k)
        if (a[k].bone != b[k].bone || std::fabs(a[k].weight-b[k].weight) > tol) return false;
    return true;
}

// pull a posed 4x4 quadric back into rest space through affine A
SymetricMatrix pullback(const SymetricMatrix &Q, const M34 &A) {
    double q[4][4];
    q[0][0]=Q[0]; q[0][1]=q[1][0]=Q[1]; q[0][2]=q[2][0]=Q[2]; q[0][3]=q[3][0]=Q[3];
                   q[1][1]=Q[4]; q[1][2]=q[2][1]=Q[5]; q[1][3]=q[3][1]=Q[6];
                                  q[2][2]=Q[7]; q[2][3]=q[3][2]=Q[8];
                                                     q[3][3]=Q[9];
    double g[4][4];
    for (int c=0;c<3;++c) { g[c][0]=A[c]; g[c][1]=A[4+c]; g[c][2]=A[8+c]; g[c][3]=0.0; }
    g[3][0]=A[3]; g[3][1]=A[7]; g[3][2]=A[11]; g[3][3]=1.0;
    double qg[4][4];
    for (int c=0;c<4;++c)
        for (int r=0;r<4;++r)
            qg[c][r] = q[r][0]*g[c][0]+q[r][1]*g[c][1]+q[r][2]*g[c][2]+q[r][3]*g[c][3];
    static const int idx[4][4] = {{0,1,2,3},{1,4,5,6},{2,5,7,8},{3,6,8,9}};
    double tt[10];
    for (int k=0;k<10;++k) tt[k]=0.0;
    for (int r=0;r<4;++r)
        for (int c=r;c<4;++c)
            tt[idx[r][c]] += g[r][0]*qg[c][0]+g[r][1]*qg[c][1]+g[r][2]*qg[c][2]+g[r][3]*qg[c][3];
    return SymetricMatrix(tt[0],tt[1],tt[2],tt[3],tt[4],tt[5],tt[6],tt[7],tt[8],tt[9]);
}

void upload(const std::vector<V3> &pos, const std::vector<std::array<int,3> > &tris) {
    vertices.clear(); triangles.clear(); refs.clear();
    for (size_t i=0;i<pos.size();++i) {
        Vertex v = {}; v.p = vec3f(pos[i][0],pos[i][1],pos[i][2]); vertices.push_back(v);
    }
    for (size_t i=0;i<tris.size();++i) {
        Triangle t = {};
        t.v[0]=tris[i][0]; t.v[1]=tris[i][1]; t.v[2]=tris[i][2];
        t.attr=0; t.material=-1;
        triangles.push_back(t);
    }
}

void make_grid(int n, double zscale, std::vector<V3> &pos, std::vector<std::array<int,3> > &tris) {
    pos.clear(); tris.clear();
    for (int y=0;y<n;++y) for (int x=0;x<n;++x) {
        double fx = x-0.5*(n-1), fy = y-0.5*(n-1);
        pos.push_back(v3(x, y, zscale*(fx*fx+fy*fy)/(n-1)));
    }
    for (int y=0;y<n-1;++y) for (int x=0;x<n-1;++x) {
        int a=y*n+x, b=a+1, c=a+n, d=c+1;
        std::array<int,3> t1 = {{a,b,d}}; tris.push_back(t1);
        std::array<int,3> t2 = {{a,d,c}}; tris.push_back(t2);
    }
}

// ---------------------------------------------------------------------------
// Independent replay of the accepted collapse sequence.
// ---------------------------------------------------------------------------
struct Replay {
    std::vector<V3> rest;
    std::vector<std::array<int,3> > tris;
    std::vector<std::vector<Influence> > w0;
    std::vector<std::vector<M34> > poses;
    double maxd;
    size_t nposes;
    // derived originals
    std::vector<std::vector<V3> > posed;              // [s][m]
    std::vector<std::vector<SymetricMatrix> > quad;   // [m][s]
    // cluster state
    std::vector<std::vector<size_t> > cmem;
    std::vector<V3> cpos;
    std::vector<std::vector<Influence> > cw;
    std::vector<char> calive;
    std::vector<int> v2c;
    // mesh state (corners are cluster ids)
    std::vector<std::array<int,3> > ct;
    std::vector<char> talive;

    void init(const std::vector<V3> &rest_, const std::vector<std::array<int,3> > &tris_,
              const std::vector<std::vector<Influence> > &w0_,
              const std::vector<std::vector<M34> > &poses_, double maxd_) {
        rest=rest_; tris=tris_; w0=w0_; poses=poses_; maxd=maxd_;
        nposes = poses.size();
        size_t n = rest.size();
        for (size_t i=0;i<w0.size();++i) w0[i] = canon(w0[i]);
        posed.assign(nposes, std::vector<V3>(n));
        for (size_t s=0;s<nposes;++s)
            for (size_t m=0;m<n;++m)
                posed[s][m] = skin_point(w0[m], poses[s], rest[m]);
        quad.assign(n, std::vector<SymetricMatrix>(nposes, SymetricMatrix(0.0)));
        for (size_t i=0;i<tris.size();++i) {
            for (size_t s=0;s<nposes;++s) {
                V3 q0=posed[s][tris[i][0]], q1=posed[s][tris[i][1]], q2=posed[s][tris[i][2]];
                V3 nn = vcross(vsub(q1,q0), vsub(q2,q0));
                double l = vlen(nn);
                nn = vscale(nn, 1.0/l);
                SymetricMatrix Q(nn[0],nn[1],nn[2],-vdot(nn,q0));
                for (int j=0;j<3;++j) quad[tris[i][j]][s] = quad[tris[i][j]][s] + Q;
            }
        }
        cmem.assign(n, std::vector<size_t>());
        cpos.assign(n, v3(0,0,0));
        cw.assign(n, std::vector<Influence>());
        calive.assign(n, 1);
        v2c.assign(n, 0);
        for (size_t i=0;i<n;++i) {
            cmem[i].push_back(i); cpos[i]=rest[i]; cw[i]=w0[i]; v2c[i]=(int)i;
        }
        ct = tris;
        talive.assign(tris.size(), 1);
    }

    bool admissible(V3 cand, const std::vector<Influence> &mw, int A, int B) const {
        double limit = maxd + 1e-9*(1.0+maxd);
        std::vector<M34> aff(nposes);
        for (size_t s=0;s<nposes;++s) aff[s] = affine_of(mw, poses[s]);
        for (int e=0;e<2;++e) {
            int c = e?B:A;
            for (size_t k=0;k<cmem[c].size();++k)
                for (size_t s=0;s<nposes;++s)
                    if (vdist(mat_apply(aff[s],cand), posed[s][cmem[c][k]]) > limit) return false;
        }
        for (size_t t=0;t<ct.size();++t) {
            if (!talive[t]) continue;
            bool hasA=false, hasB=false;
            for (int j=0;j<3;++j) {
                if (ct[t][j]==A) hasA=true;
                if (ct[t][j]==B) hasB=true;
            }
            if (!((hasA||hasB) && !(hasA&&hasB))) continue;
            for (size_t s=0;s<nposes;++s) {
                V3 q[3];
                for (int j=0;j<3;++j) q[j] = skin_point(cw[ct[t][j]], poses[s], cpos[ct[t][j]]);
                V3 n0 = vcross(vsub(q[1],q[0]), vsub(q[2],q[0]));
                for (int j=0;j<3;++j)
                    if (ct[t][j]==A || ct[t][j]==B) q[j] = mat_apply(aff[s], cand);
                V3 n1 = vcross(vsub(q[1],q[0]), vsub(q[2],q[0]));
                if (!(vlen(n1) > 0.0)) return false;
                if (!(vdot(n0,n1) > 0.0)) return false;
            }
        }
        return true;
    }

    // locate the two alive clusters whose union is src
    int find_subs(const std::vector<size_t> &src, int &A, int &B) const {
        int n = 0;
        for (size_t c=0;c<cmem.size();++c) {
            if (!calive[c] || cmem[c].empty()) continue;
            bool allin = true;
            for (size_t k=0;k<cmem[c].size();++k)
                if (!std::binary_search(src.begin(), src.end(), cmem[c][k])) { allin=false; break; }
            if (allin) { if (n==0) A=(int)c; else if (n==1) B=(int)c; ++n; }
        }
        return n;
    }

    // full independent verification of one accepted record
    int check_record(const SkinCollapse &rc) {
        TASK_CHECK(!rc.sources.empty());
        for (size_t k=1;k<rc.sources.size();++k)
            TASK_CHECK(rc.sources[k-1] < rc.sources[k]); // ascending, unique
        for (int j=0;j<3;++j) TASK_CHECK(std::isfinite(rc.rest_position[j]));
        TASK_CHECK(std::isfinite(rc.cost));
        int A=-1, B=-1;
        TASK_CHECK(find_subs(rc.sources, A, B) == 2);
        TASK_CHECK(cmem[A].size()+cmem[B].size() == rc.sources.size());
        std::vector<Influence> mw = merge_w(cw[A], (double)cmem[A].size(),
                                            cw[B], (double)cmem[B].size());
        // merged weights must equal the plain mass average over sources
        {
            std::map<int,double> acc;
            for (size_t k=0;k<rc.sources.size();++k) {
                const std::vector<Influence> &w = w0[rc.sources[k]];
                for (size_t j=0;j<w.size();++j) acc[w[j].bone] += w[j].weight;
            }
            std::vector<Influence> avg;
            double inv = 1.0/(double)rc.sources.size();
            for (std::map<int,double>::iterator it=acc.begin(); it!=acc.end(); ++it)
                if (it->second != 0.0) avg.push_back(inf(it->first, it->second*inv));
            TASK_CHECK(weights_close(mw, avg, 1e-12));
        }
        // total pulled-back quadric from the original per-vertex terms
        SymetricMatrix T(0.0);
        for (size_t s=0;s<nposes;++s) {
            SymetricMatrix Qs(0.0);
            for (size_t k=0;k<rc.sources.size();++k)
                Qs = Qs + quad[rc.sources[k]][s];
            T = T + pullback(Qs, affine_of(mw, poses[s]));
        }
        double cost = vertex_error(T, rc.rest_position[0], rc.rest_position[1], rc.rest_position[2]);
        TASK_CHECK(std::fabs(cost - rc.cost) <= 1e-9*(1.0+std::fabs(rc.cost)));
        // candidate set
        std::vector<V3> cands;
        cands.push_back(cpos[A]);
        cands.push_back(cpos[B]);
        cands.push_back(vscale(vadd(cpos[A],cpos[B]), 0.5));
        double ascale = std::fabs(T[0])+std::fabs(T[4])+std::fabs(T[7]) + 1.0;
        double det = T.det(0,1,2,1,4,5,2,5,7);
        bool singular = (det == 0.0) || (std::fabs(det) <= 1e-12*ascale*ascale*ascale);
        V3 opt = v3(0,0,0);
        if (!singular) {
            opt[0] = -1/det*(T.det(1,2,3,4,5,6,5,7,8));
            opt[1] =  1/det*(T.det(0,2,3,1,5,6,2,7,8));
            opt[2] = -1/det*(T.det(0,1,3,1,4,6,2,5,8));
            cands.push_back(opt);
        }
        // the record's position must be admissible itself
        V3 rp = v3(rc.rest_position[0], rc.rest_position[1], rc.rest_position[2]);
        TASK_CHECK(admissible(rp, mw, A, B));
        // and (near) optimal among the admissible candidates
        double best = DBL_MAX;
        bool any = false;
        for (size_t k=0;k<cands.size();++k) {
            if (!admissible(cands[k], mw, A, B)) continue;
            any = true;
            double e = vertex_error(T, cands[k][0], cands[k][1], cands[k][2]);
            if (e < best) best = e;
        }
        TASK_CHECK(any);
        TASK_CHECK(rc.cost <= best + 1e-9*(1.0+std::fabs(best)));
        // and it must be one of the candidate positions: either an
        // endpoint/midpoint (compared exactly), or the unique minimizer,
        // which we verify through the residual of the 3x3 system to stay
        // robust to ill-conditioned determinants
        {
            bool found = false;
            size_t nend = (cands.size() == 4) ? 3 : cands.size();
            for (size_t k=0;k<nend;++k)
                if (vdist(rp, cands[k]) <= 1e-9) found = true;
            if (!found) {
                TASK_CHECK(!singular);
                double r0 = T[0]*rp[0] + T[1]*rp[1] + T[2]*rp[2] + T[3];
                double r1 = T[1]*rp[0] + T[4]*rp[1] + T[5]*rp[2] + T[6];
                double r2 = T[2]*rp[0] + T[5]*rp[1] + T[7]*rp[2] + T[8];
                double rn = std::sqrt(r0*r0+r1*r1+r2*r2);
                TASK_CHECK(rn <= 1e-9 * ascale * (1.0 + vlen(rp)));
            }
        }
        return 0;
    }

    void apply_record(const SkinCollapse &rc) {
        int A=-1, B=-1;
        if (find_subs(rc.sources, A, B) != 2) return; // already reported by check_record
        std::vector<Influence> mw = merge_w(cw[A], (double)cmem[A].size(),
                                            cw[B], (double)cmem[B].size());
        std::vector<size_t> oldB = cmem[B];
        cmem[A] = rc.sources;
        cpos[A] = v3(rc.rest_position[0], rc.rest_position[1], rc.rest_position[2]);
        cw[A] = mw;
        calive[B] = 0;
        for (size_t k=0;k<oldB.size();++k) v2c[oldB[k]] = A;
        for (size_t t=0;t<ct.size();++t) {
            if (!talive[t]) continue;
            bool touch = false;
            for (int j=0;j<3;++j) {
                if (ct[t][j]==B) { ct[t][j]=A; touch=true; }
                if (ct[t][j]==A) touch=true;
            }
            if (!touch) continue;
            if (ct[t][0]==ct[t][1] || ct[t][1]==ct[t][2] || ct[t][0]==ct[t][2])
                talive[t] = 0; // face eliminated by the collapse
        }
    }

    int replay_all(const std::vector<SkinCollapse> &accepted) {
        for (size_t k=0;k<accepted.size();++k) {
            if (check_record(accepted[k])) return 1;
            apply_record(accepted[k]);
        }
        return 0;
    }

    // verify original_to_vertex and the rewritten per-vertex weights
    int check_final(const SkinContext &ctx) {
        TASK_CHECK(ctx.original_to_vertex.size() == rest.size());
        TASK_CHECK(ctx.weights.size() == vertices.size());
        std::vector<char> has(cmem.size(), 0);
        for (size_t t=0;t<ct.size();++t)
            if (talive[t])
                for (int j=0;j<3;++j) has[ct[t][j]] = 1;
        std::vector<int> cmap(cmem.size(), -2);
        std::set<int> used;
        for (size_t m=0;m<rest.size();++m) {
            int c = v2c[m];
            int mv = ctx.original_to_vertex[m];
            if (!has[c]) {
                TASK_CHECK(mv == -1);
                continue;
            }
            TASK_CHECK(mv >= 0 && (size_t)mv < vertices.size());
            if (cmap[c] == -2) cmap[c] = mv;
            else TASK_CHECK(cmap[c] == mv); // one cluster -> one vertex
            used.insert(mv);
            // final rest position and weights come from this cluster
            V3 fp = v3(vertices[mv].p.x, vertices[mv].p.y, vertices[mv].p.z);
            TASK_CHECK(vdist(fp, cpos[c]) <= 1e-9);
            TASK_CHECK(weights_close(ctx.weights[mv], cw[c], 1e-12));
        }
        TASK_CHECK(used.size() == vertices.size());
        for (size_t k=0;k<ctx.weights.size();++k) {
            double sum = 0.0;
            for (size_t j=0;j<ctx.weights[k].size();++j) {
                TASK_CHECK(ctx.weights[k][j].weight > 0.0);
                if (j) TASK_CHECK(ctx.weights[k][j-1].bone < ctx.weights[k][j].bone);
                sum += ctx.weights[k][j].weight;
            }
            TASK_CHECK(std::fabs(sum-1.0) <= 1e-9);
        }
        return 0;
    }
};

V3 solve3(SymetricMatrix T) {
    double det = T.det(0,1,2,1,4,5,2,5,7);
    V3 p;
    p[0] = -1/det*(T.det(1,2,3,4,5,6,5,7,8));
    p[1] =  1/det*(T.det(0,2,3,1,5,6,2,7,8));
    p[2] = -1/det*(T.det(0,1,3,1,4,6,2,5,8));
    return p;
}

// ---------------------------------------------------------------------------
// objective group
// ---------------------------------------------------------------------------

// Mixed bone weights with a nonsingular 3x3 system: the pulled-back
// optimum must differ from the static QEM optimum and be the chosen one.
int case_quadric_pullback() {
    std::vector<V3> pos;
    pos.push_back(v3( 1,0,0)); pos.push_back(v3(-1,0,0));
    pos.push_back(v3(0, 1,0)); pos.push_back(v3(0,-1,0));
    pos.push_back(v3(0,0, 1)); pos.push_back(v3(0,0,-1));
    std::vector<std::array<int,3> > tris;
    int T8[8][3] = {{0,2,4},{2,1,4},{1,3,4},{3,0,4},{2,0,5},{1,2,5},{3,1,5},{0,3,5}};
    for (int i=0;i<8;++i) {
        std::array<int,3> t = {{T8[i][0],T8[i][1],T8[i][2]}};
        tris.push_back(t);
    }
    std::vector<std::vector<Influence> > weights(6);
    for (int i=0;i<6;++i) {
        double w1 = 0.2*i; // every vertex blends the bones differently
        if (w1 <= 0.0)      weights[i].push_back(inf(0,1.0));
        else if (w1 >= 1.0) weights[i].push_back(inf(1,1.0));
        else { weights[i].push_back(inf(0,1.0-w1)); weights[i].push_back(inf(1,w1)); }
    }
    std::vector<M34> pose0(2, mat_identity());
    std::vector<M34> pose1(2, mat_identity());
    pose1[1] = mat_rotx(0.9);
    std::vector<std::vector<M34> > poses;
    poses.push_back(pose0); poses.push_back(pose1);

    upload(pos, tris);
    SkinContext ctx;
    ctx.weights = weights;
    ctx.poses = poses;
    ctx.max_displacement = 10.0;
    simplify_mesh(6, 7, false, &ctx);

    TASK_CHECK(ctx.accepted.size() >= 1);
    Replay rp;
    rp.init(pos, tris, weights, poses, 10.0);
    TASK_CHECK(rp.replay_all(ctx.accepted) == 0);
    TASK_CHECK(rp.check_final(ctx) == 0);

    // first record: nonsingular system, optimum must be the pulled-back
    // solve and must differ from the static (rest-only) optimum
    const SkinCollapse &rc = ctx.accepted[0];
    std::vector<Influence> mw;
    {
        std::map<int,double> acc;
        for (size_t k=0;k<rc.sources.size();++k)
            for (size_t j=0;j<weights[rc.sources[k]].size();++j)
                acc[weights[rc.sources[k]][j].bone] += weights[rc.sources[k]][j].weight;
        double inv = 1.0/(double)rc.sources.size();
        for (std::map<int,double>::iterator it=acc.begin(); it!=acc.end(); ++it)
            mw.push_back(inf(it->first, it->second*inv));
    }
    TASK_CHECK(mw.size() == 2); // genuinely mixed bone weights
    Replay rp2;
    rp2.init(pos, tris, weights, poses, 10.0);
    SymetricMatrix T(0.0), Tstatic(0.0);
    for (size_t s=0;s<poses.size();++s) {
        SymetricMatrix Qs(0.0);
        for (size_t k=0;k<rc.sources.size();++k)
            Qs = Qs + rp2.quad[rc.sources[k]][s];
        T = T + pullback(Qs, affine_of(mw, poses[s]));
        if (s == 0) Tstatic = Qs; // pose 0 is the explicitly supplied bind pose
    }
    double det = T.det(0,1,2,1,4,5,2,5,7);
    TASK_CHECK(det != 0.0);
    V3 skin_opt = solve3(T);
    V3 static_opt = solve3(Tstatic);
    TASK_CHECK(vdist(skin_opt, static_opt) > 1e-6); // distinguishes pull-back solve
    V3 rp3 = v3(rc.rest_position[0], rc.rest_position[1], rc.rest_position[2]);
    TASK_CHECK(vdist(rp3, skin_opt) <= 1e-9);       // and it was selected
    return 0;
}

// Flat plane with a single (bind) pose: the pulled-back 3x3 system is
// singular, so the choice must fall back to endpoints/midpoint with the
// rest x/y/z lexicographic tie-break at equal cost.
int case_singular_fallback() {
    std::vector<V3> pos;
    std::vector<std::array<int,3> > tris;
    make_grid(4, 0.0, pos, tris); // 16 vertices, 18 triangles, all z=0
    std::vector<Influence> w;
    w.push_back(inf(0,1.0));
    std::vector<std::vector<Influence> > weights(pos.size(), w);
    std::vector<M34> pose0(1, mat_identity());
    std::vector<std::vector<M34> > poses(1, pose0);

    upload(pos, tris);
    SkinContext ctx;
    ctx.weights = weights;
    ctx.poses = poses;
    ctx.max_displacement = 10.0;
    simplify_mesh(4, 7, false, &ctx);

    TASK_CHECK(ctx.accepted.size() >= 1);
    TASK_CHECK(triangles.size() < 18);
    Replay rp;
    rp.init(pos, tris, weights, poses, 10.0);
    TASK_CHECK(rp.replay_all(ctx.accepted) == 0);
    TASK_CHECK(rp.check_final(ctx) == 0);

    // replay again to check the singular fallback explicitly
    Replay rp3;
    rp3.init(pos, tris, weights, poses, 10.0);
    int singular_records = 0;
    for (size_t k=0;k<ctx.accepted.size();++k) {
        const SkinCollapse &rc = ctx.accepted[k];
        int A=-1,B=-1;
        TASK_CHECK(rp3.find_subs(rc.sources, A, B) == 2);
        std::vector<Influence> mw = merge_w(rp3.cw[A], (double)rp3.cmem[A].size(),
                                            rp3.cw[B], (double)rp3.cmem[B].size());
        SymetricMatrix T(0.0);
        for (size_t s=0;s<poses.size();++s) {
            SymetricMatrix Qs(0.0);
            for (size_t j=0;j<rc.sources.size();++j)
                Qs = Qs + rp3.quad[rc.sources[j]][s];
            T = T + pullback(Qs, affine_of(mw, poses[s]));
        }
        double det = T.det(0,1,2,1,4,5,2,5,7);
        TASK_CHECK(det == 0.0); // planar: system must be singular
        ++singular_records;
        // all candidates share cost 0 -> lexicographically smallest rest wins
        std::vector<V3> cands;
        cands.push_back(rp3.cpos[A]);
        cands.push_back(rp3.cpos[B]);
        cands.push_back(vscale(vadd(rp3.cpos[A],rp3.cpos[B]),0.5));
        V3 best = v3(DBL_MAX,DBL_MAX,DBL_MAX);
        for (size_t j=0;j<cands.size();++j) {
            if (!rp3.admissible(cands[j], mw, A, B)) continue;
            TASK_CHECK(std::fabs(vertex_error(T,cands[j][0],cands[j][1],cands[j][2])) <= 1e-12);
            if (cands[j][0]<best[0] || (cands[j][0]==best[0] &&
               (cands[j][1]<best[1] || (cands[j][1]==best[1] && cands[j][2]<best[2]))))
                best = cands[j];
        }
        V3 rp4 = v3(rc.rest_position[0], rc.rest_position[1], rc.rest_position[2]);
        TASK_CHECK(vdist(rp4, best) <= 1e-12);
        rp3.apply_record(rc);
    }
    TASK_CHECK(singular_records >= 1);
    return 0;
}

// ---------------------------------------------------------------------------
// deformation group
// ---------------------------------------------------------------------------

// A collapse that is legal in the bind pose but flips a surviving face
// in a later pose must be rejected, while simplification continues elsewhere.
int case_pose_flip_rejected() {
    std::vector<V3> pos;
    pos.push_back(v3(0,0,0)); pos.push_back(v3(0,2,0)); pos.push_back(v3(1,1,0));
    pos.push_back(v3(1,0,0)); pos.push_back(v3(1,2,0));
    std::vector<std::array<int,3> > tris;
    { std::array<int,3> t = {{2,3,0}}; tris.push_back(t); }
    { std::array<int,3> t = {{0,1,2}}; tris.push_back(t); }
    { std::array<int,3> t = {{2,1,4}}; tris.push_back(t); }
    std::vector<std::vector<Influence> > weights(5, std::vector<Influence>(1, inf(0,1.0)));
    weights[3][0] = inf(1,1.0);
    std::vector<M34> pose0(2, mat_identity());
    std::vector<M34> pose1 = pose0;
    pose1[1] = mat_translation(-3,0,0);
    std::vector<std::vector<M34> > poses;
    poses.push_back(pose0); poses.push_back(pose1);

    // run A: bind + deforming pose -> edge (2,3) flips in pose 1 and
    // must never be collapsed, but other legal collapses still happen
    upload(pos, tris);
    SkinContext ctxA;
    ctxA.weights = weights;
    ctxA.poses = poses;
    ctxA.max_displacement = 2.0;
    simplify_mesh(2, 7, false, &ctxA);
    TASK_CHECK(!ctxA.accepted.empty()); // legal edges were found, mesh not locked
    for (size_t k=0;k<ctxA.accepted.size();++k) {
        const std::vector<size_t> &s = ctxA.accepted[k].sources;
        bool has2 = std::binary_search(s.begin(), s.end(), (size_t)2);
        bool has3 = std::binary_search(s.begin(), s.end(), (size_t)3);
        TASK_CHECK(!(has2 && has3)); // the flipping pair never merged
    }
    TASK_CHECK(triangles.size() <= 2);
    Replay rpA;
    rpA.init(pos, tris, weights, poses, 2.0);
    TASK_CHECK(rpA.replay_all(ctxA.accepted) == 0);
    TASK_CHECK(rpA.check_final(ctxA) == 0);

    // run B: bind pose only -> the same edge is legal and collapses
    std::vector<std::vector<M34> > posesB(1, pose0);
    upload(pos, tris);
    SkinContext ctxB;
    ctxB.weights = weights;
    ctxB.poses = posesB;
    ctxB.max_displacement = 2.0;
    simplify_mesh(2, 7, false, &ctxB);
    bool found = false;
    for (size_t k=0;k<ctxB.accepted.size();++k) {
        const std::vector<size_t> &s = ctxB.accepted[k].sources;
        if (s.size()==2 && s[0]==2 && s[1]==3) found = true;
    }
    TASK_CHECK(found);
    Replay rpB;
    rpB.init(pos, tris, weights, posesB, 2.0);
    TASK_CHECK(rpB.replay_all(ctxB.accepted) == 0);
    TASK_CHECK(rpB.check_final(ctxB) == 0);
    return 0;
}

// Many small moves, each fine on its own, must be rejected once the
// cumulative displacement from the original skinned positions exceeds
// max_displacement. A per-step check would wrongly keep merging.
int case_cumulative_displacement() {
    std::vector<V3> pos;
    std::vector<std::array<int,3> > tris;
    for (int i=0;i<9;++i) pos.push_back(v3(i,0,0)); // bottom row 0..8
    for (int i=0;i<9;++i) pos.push_back(v3(i,1,0)); // top row 9..17
    for (int i=0;i<8;++i) {
        std::array<int,3> t1 = {{i, i+1, 9+i+1}}; tris.push_back(t1);
        std::array<int,3> t2 = {{i, 9+i+1, 9+i}}; tris.push_back(t2);
    }
    std::vector<Influence> w(1, inf(0,1.0));
    std::vector<std::vector<Influence> > weights(pos.size(), w);
    std::vector<M34> pose0(1, mat_identity());
    std::vector<M34> pose1(1, mat_translation(0.3,0,0));
    std::vector<std::vector<M34> > poses;
    poses.push_back(pose0); poses.push_back(pose1);

    upload(pos, tris);
    SkinContext ctx;
    ctx.weights = weights;
    ctx.poses = poses;
    ctx.max_displacement = 1.5;
    simplify_mesh(0, 7, false, &ctx);

    TASK_CHECK(ctx.accepted.size() >= 6); // a chain of small moves happened
    Replay rp;
    rp.init(pos, tris, weights, poses, 1.5);
    TASK_CHECK(rp.replay_all(ctx.accepted) == 0); // cumulative limit held per record

    // connected components of merged sources: with a 1.5 cap no cluster
    // may span more than 2*maxd in x, so 9 columns need >= 3 components
    std::vector<int> uf(pos.size());
    for (size_t i=0;i<pos.size();++i) uf[i]=(int)i;
    for (size_t k=0;k<ctx.accepted.size();++k) {
        const std::vector<size_t> &s = ctx.accepted[k].sources;
        for (size_t j=1;j<s.size();++j) {
            int a=s[0], b=s[j];
            while (uf[a]!=a) a=uf[a];
            while (uf[b]!=b) b=uf[b];
            if (a!=b) uf[a]=b;
        }
    }
    std::map<int, std::vector<size_t> > comp;
    for (size_t i=0;i<pos.size();++i) {
        int r=(int)i; while (uf[r]!=r) r=uf[r];
        comp[r].push_back(i);
    }
    TASK_CHECK(comp.size() >= 3);
    for (std::map<int, std::vector<size_t> >::iterator it=comp.begin(); it!=comp.end(); ++it) {
        double lo = pos[it->second[0]][0], hi = lo;
        for (size_t j=0;j<it->second.size();++j) {
            if (pos[it->second[j]][0] < lo) lo = pos[it->second[j]][0];
            if (pos[it->second[j]][0] > hi) hi = pos[it->second[j]][0];
        }
        TASK_CHECK(hi - lo <= 2.0*1.5 + 1e-6);
    }
    return 0;
}

// ---------------------------------------------------------------------------
// sequence group
// ---------------------------------------------------------------------------

// 17x17 gently curved character patch with two bone transforms:
// simplify 512 -> <=256 faces with max_displacement 3.0, verify the
// collapse sequence, the final source mapping, unreferenced vertices,
// posed positions recomputed from the output, and context reuse.
int case_grid_lod_17() {
    std::vector<V3> pos;
    std::vector<std::array<int,3> > tris;
    make_grid(17, 0.05, pos, tris); // 289 vertices, 512 triangles
    pos.push_back(v3(50,50,50));    // unreferenced vertices
    pos.push_back(v3(51,50,50));
    pos.push_back(v3(52,50,50));
    std::vector<std::vector<Influence> > weights(pos.size());
    for (size_t i=0;i<pos.size();++i) {
        double x = pos[i][0];
        double w1 = (x-4.0)/8.0;
        if (w1 < 0.0) w1 = 0.0;
        if (w1 > 1.0) w1 = 1.0;
        std::vector<Influence> w;
        if (w1 <= 0.0)      w.push_back(inf(0,1.0));
        else if (w1 >= 1.0) w.push_back(inf(1,1.0));
        else { w.push_back(inf(0,1.0-w1)); w.push_back(inf(1,w1)); }
        weights[i] = w;
    }
    std::vector<M34> pose0(2, mat_identity());
    std::vector<M34> pose1(2, mat_identity());
    pose1[1] = mat_rotz(0.4);
    std::vector<std::vector<M34> > poses;
    poses.push_back(pose0); poses.push_back(pose1);

    upload(pos, tris);
    SkinContext ctx;
    ctx.weights = weights;
    ctx.poses = poses;
    ctx.max_displacement = 3.0;
    simplify_mesh(256, 7, false, &ctx);

    TASK_CHECK(!triangles.empty());
    TASK_CHECK(triangles.size() <= 256);
    TASK_CHECK(ctx.accepted.size() >= 64); // many collapses happened
    TASK_CHECK(ctx.original_to_vertex.size() == pos.size());
    // unreferenced vertices map to -1
    TASK_CHECK(ctx.original_to_vertex[289] == -1);
    TASK_CHECK(ctx.original_to_vertex[290] == -1);
    TASK_CHECK(ctx.original_to_vertex[291] == -1);

    Replay rp;
    rp.init(pos, tris, weights, poses, 3.0);
    TASK_CHECK(rp.replay_all(ctx.accepted) == 0);
    TASK_CHECK(rp.check_final(ctx) == 0);

    // posed positions independently recomputed from output rest + weights
    {
        double limit = 3.0 + 1e-9*(1.0+3.0);
        std::vector<std::vector<size_t> > mem(vertices.size());
        for (size_t m=0;m<pos.size();++m)
            if (ctx.original_to_vertex[m] >= 0)
                mem[ctx.original_to_vertex[m]].push_back(m);
        for (size_t k=0;k<vertices.size();++k) {
            V3 rest_k = v3(vertices[k].p.x, vertices[k].p.y, vertices[k].p.z);
            for (size_t s=0;s<poses.size();++s) {
                V3 sk = skin_point(ctx.weights[k], poses[s], rest_k);
                for (size_t j=0;j<mem[k].size();++j) {
                    V3 orig = skin_point(weights[mem[k][j]], poses[s], pos[mem[k][j]]);
                    TASK_CHECK(vdist(sk, orig) <= limit + 1e-9);
                }
            }
        }
    }

    // context swap: a fresh context on the simplified mesh must not
    // inherit any state from the previous call
    size_t vbefore = vertices.size();
    size_t accepted_before = ctx.accepted.size();
    SkinContext ctx2;
    ctx2.weights = ctx.weights; // output of call 1 is the input of call 2
    ctx2.poses = poses;
    ctx2.max_displacement = 3.0;
    simplify_mesh(128, 7, false, &ctx2);
    TASK_CHECK(ctx2.original_to_vertex.size() == vbefore);
    TASK_CHECK(ctx2.weights.size() == vertices.size());
    for (size_t k=0;k<ctx2.weights.size();++k) {
        double sum = 0.0;
        for (size_t j=0;j<ctx2.weights[k].size();++j) sum += ctx2.weights[k][j].weight;
        TASK_CHECK(std::fabs(sum-1.0) <= 1e-9);
    }
    for (size_t m=0;m<ctx2.original_to_vertex.size();++m)
        TASK_CHECK(ctx2.original_to_vertex[m] >= -1 &&
                   (size_t)ctx2.original_to_vertex[m] < vertices.size() + 1);
    // first context untouched by the second call
    TASK_CHECK(ctx.accepted.size() == accepted_before);
    TASK_CHECK(ctx.original_to_vertex.size() == pos.size());
    return 0;
}

// max_displacement = 0 is valid input; on a curved grid no collapse can
// keep every original skinned position, and the mapping must still be
// correct when nothing was collapsed.
int case_zero_limit() {
    std::vector<V3> pos;
    std::vector<std::array<int,3> > tris;
    make_grid(17, 0.05, pos, tris);
    pos.push_back(v3(50,50,50));
    pos.push_back(v3(51,50,50));
    pos.push_back(v3(52,50,50));
    std::vector<std::vector<Influence> > weights(pos.size());
    for (size_t i=0;i<pos.size();++i) {
        double x = pos[i][0];
        double w1 = (x-4.0)/8.0;
        if (w1 < 0.0) w1 = 0.0;
        if (w1 > 1.0) w1 = 1.0;
        std::vector<Influence> w;
        if (w1 <= 0.0)      w.push_back(inf(0,1.0));
        else if (w1 >= 1.0) w.push_back(inf(1,1.0));
        else { w.push_back(inf(0,1.0-w1)); w.push_back(inf(1,w1)); }
        weights[i] = w;
    }
    std::vector<M34> pose0(2, mat_identity());
    std::vector<M34> pose1(2, mat_identity());
    pose1[1] = mat_rotz(0.4);
    std::vector<std::vector<M34> > poses;
    poses.push_back(pose0); poses.push_back(pose1);

    upload(pos, tris);
    SkinContext ctx;
    ctx.weights = weights;
    ctx.poses = poses;
    ctx.max_displacement = 0.0;
    simplify_mesh(256, 7, false, &ctx);

    TASK_CHECK(ctx.accepted.empty());
    TASK_CHECK(triangles.size() == 512);
    // no collapses: mapping is still correct
    TASK_CHECK(ctx.original_to_vertex.size() == pos.size());
    TASK_CHECK(vertices.size() == 289);
    for (size_t i=0;i<289;++i) TASK_CHECK(ctx.original_to_vertex[i] >= 0);
    for (size_t i=289;i<pos.size();++i) TASK_CHECK(ctx.original_to_vertex[i] == -1);
    TASK_CHECK(ctx.weights.size() == vertices.size());
    for (size_t k=0;k<ctx.weights.size();++k) {
        double sum = 0.0;
        for (size_t j=0;j<ctx.weights[k].size();++j) sum += ctx.weights[k][j].weight;
        TASK_CHECK(std::fabs(sum-1.0) <= 1e-9);
    }
    // every accepted record (none) trivially respects the zero cap; also
    // verify directly that no final vertex moved
    for (size_t m=0;m<289;++m) {
        int mv = ctx.original_to_vertex[m];
        V3 d = vsub(v3(vertices[mv].p.x, vertices[mv].p.y, vertices[mv].p.z), pos[m]);
        TASK_CHECK(vlen(d) <= 1e-9);
    }
    return 0;
}

// ---------------------------------------------------------------------------
// compatibility group
// ---------------------------------------------------------------------------

// Invalid structures, non-finite values, invalid poses/weights and a
// negative displacement cap must throw std::invalid_argument before the
// public mesh or the context are modified.
int case_invalid_input_unchanged() {
    std::vector<V3> pos;
    std::vector<std::array<int,3> > tris;
    make_grid(3, 0.05, pos, tris); // 9 vertices, 8 triangles

    std::vector<Influence> w1(1, inf(0,1.0));
    std::vector<std::vector<Influence> > wgood(pos.size(), w1);
    std::vector<M34> pose0(1, mat_identity());
    std::vector<M34> pose1(1, mat_translation(0.1,0,0));
    std::vector<std::vector<M34> > poses_good;
    poses_good.push_back(pose0); poses_good.push_back(pose1);

    int failures = 0;
    for (int variant=0; variant<14; ++variant) {
        upload(pos, tris);
        SkinContext ctx;
        ctx.weights = wgood;
        ctx.poses = poses_good;
        ctx.max_displacement = 1.0;
        switch (variant) {
        case 0: ctx.weights.pop_back(); break;                    // weights size mismatch
        case 1: ctx.poses.clear(); break;                         // 0 poses
        case 2: ctx.poses.assign(9, pose0); break;                // 9 poses
        case 3: ctx.poses[0].clear(); break;                      // 0 bones
        case 4: ctx.poses[0].assign(65, mat_identity());
                ctx.poses[1].assign(65, mat_identity()); break;   // 65 bones
        case 5: ctx.poses[1].assign(2, mat_identity()); break;    // bone count mismatch
        case 6: ctx.weights[0][0].weight = 0.5; break;            // sum != 1
        case 7: ctx.weights[0].clear();
                ctx.weights[0].push_back(inf(0,-0.5));
                ctx.weights[0].push_back(inf(0, 1.5)); break;     // negative weight
        case 8: ctx.weights[0][0] = inf(5,1.0); break;            // bone out of range
        case 9: ctx.poses[0][0][3] = NAN; break;                  // non-finite matrix
        case 10: ctx.poses[0][0].fill(0.0); break;                // singular matrix
        case 11: ctx.max_displacement = -1.0; break;              // negative cap
        case 12: ctx.max_displacement = NAN; break;               // non-finite cap
        case 13: vertices[3].p.x = NAN; break;                    // non-finite vertex
        }
        // snapshot public state
        std::vector<V3> vpos;
        for (size_t i=0;i<vertices.size();++i)
            vpos.push_back(v3(vertices[i].p.x, vertices[i].p.y, vertices[i].p.z));
        size_t ntri = triangles.size();
        std::vector<std::vector<Influence> > wbefore = ctx.weights;
        bool threw = false;
        try {
            simplify_mesh(2, 7, false, &ctx);
        } catch (const std::invalid_argument &) {
            threw = true;
        }
        if (!threw) { TASK_CHECK(false); return 1; }
        ++failures;
        // mesh and context untouched
        TASK_CHECK(vertices.size() == vpos.size());
        for (size_t i=0;i<vertices.size();++i) {
            V3 p = v3(vertices[i].p.x, vertices[i].p.y, vertices[i].p.z);
            if (variant == 13 && i == 3) { TASK_CHECK(std::isnan(p[0])); continue; }
            TASK_CHECK(vdist(p, vpos[i]) == 0.0);
        }
        TASK_CHECK(triangles.size() == ntri);
        TASK_CHECK(ctx.accepted.empty());
        TASK_CHECK(ctx.original_to_vertex.empty());
        TASK_CHECK(ctx.weights.size() == wbefore.size());
    }
    TASK_CHECK(failures == 14);

    // after all the rejections a valid call still works
    upload(pos, tris);
    SkinContext ctx;
    ctx.weights = wgood;
    ctx.poses = poses_good;
    ctx.max_displacement = 1.0;
    simplify_mesh(4, 7, false, &ctx);
    TASK_CHECK(triangles.size() <= 4);
    TASK_CHECK(ctx.original_to_vertex.size() == pos.size());
    return 0;
}

// The static path (no context, or an explicit nullptr) and the lossless
// entry point keep their previous behavior.
int case_static_path_preserved() {
    std::vector<V3> pos;
    std::vector<std::array<int,3> > tris;
    make_grid(9, 0.05, pos, tris); // 81 vertices, 128 triangles

    upload(pos, tris);
    simplify_mesh(48, 7, false);
    TASK_CHECK(triangles.size() <= 48 && triangles.size() >= 4);
    upload(pos, tris);
    simplify_mesh(48, 7, false, (SkinContext*)nullptr);
    TASK_CHECK(triangles.size() <= 48 && triangles.size() >= 4);
    for (size_t i=0;i<triangles.size();++i) {
        Triangle &t = triangles[i];
        vec3f n; n.cross(vertices[t.v[1]].p-vertices[t.v[0]].p,
                         vertices[t.v[2]].p-vertices[t.v[0]].p);
        TASK_CHECK(n.length() > 1e-10);
    }

    upload(pos, tris);
    simplify_mesh_lossless(false);
    TASK_CHECK(!triangles.empty() && triangles.size() <= 128);
    for (size_t i=0;i<triangles.size();++i) {
        Triangle &t = triangles[i];
        for (int k=0;k<3;++k)
            TASK_CHECK(t.v[k] >= 0 && (size_t)t.v[k] < vertices.size());
    }
    return 0;
}

// Materials and per-corner UVs keep flowing through the existing path
// when the skin mode is active.
int case_attributes_preserved() {
    std::vector<V3> pos;
    std::vector<std::array<int,3> > tris;
    make_grid(4, 0.05, pos, tris);
    upload(pos, tris);
    for (size_t i=0;i<triangles.size();++i) {
        Triangle &t = triangles[i];
        t.attr |= TEXCOORD;
        t.material = (int)(i % 3);
        for (int j=0;j<3;++j)
            t.uvs[j] = vec3f(0.1*j + 0.01*i, 0.2*j, 0.0);
    }
    std::vector<Influence> w(1, inf(0,1.0));
    SkinContext ctx;
    ctx.weights.assign(pos.size(), w);
    ctx.poses.assign(1, std::vector<M34>(1, mat_identity()));
    ctx.max_displacement = 10.0;
    simplify_mesh(6, 7, false, &ctx);
    TASK_CHECK(!triangles.empty() && triangles.size() <= 6);
    for (size_t i=0;i<triangles.size();++i) {
        Triangle &t = triangles[i];
        TASK_CHECK(t.material >= 0 && t.material <= 2);
        TASK_CHECK((t.attr & TEXCOORD) == TEXCOORD);
        for (int j=0;j<3;++j) {
            TASK_CHECK(std::isfinite(t.uvs[j].x) && std::isfinite(t.uvs[j].y));
            TASK_CHECK(t.uvs[j].x >= -0.5 && t.uvs[j].x <= 1.5);
        }
    }
    return 0;
}

} // namespace

const struct task_case task_cases[] = {
    {"objective", "quadric_pullback", case_quadric_pullback},
    {"objective", "singular_fallback", case_singular_fallback},
    {"deformation", "pose_flip_rejected", case_pose_flip_rejected},
    {"deformation", "cumulative_displacement", case_cumulative_displacement},
    {"sequence", "grid_lod_17", case_grid_lod_17},
    {"sequence", "zero_limit", case_zero_limit},
    {"compatibility", "invalid_input_unchanged", case_invalid_input_unchanged},
    {"compatibility", "static_path_preserved", case_static_path_preserved},
    {"compatibility", "attributes_preserved", case_attributes_preserved},
};
const size_t task_case_count = sizeof(task_cases)/sizeof(task_cases[0]);
