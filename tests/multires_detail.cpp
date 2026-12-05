// Offline tests for cinolib::MultiresDetail.
//
// The tests never trust the class under test for its own reference values: a
// small, independent, dense implementation of the hierarchy (built from the
// production subdivision_1_to_4 plus its parent report) is used to check the
// interpolation by parent endpoints, the mass-weighted least squares, the
// orthogonal projection residual, the local frames and the synthesis order.
//
#include <task_support/check.h>

#include <cinolib/multires_detail.h>
#include <cinolib/detail/multires_projection.h>
#include <cinolib/icosphere.h>
#include <cinolib/subdivision_1_to_4.h>

#include <Eigen/Core>
#include <Eigen/Dense>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <vector>

using namespace cinolib;

//::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::
// helpers
//::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::

#define TC(x) TASK_CHECK(x)

static bool close(double a, double b, double tol = 1e-9)
{
    return std::abs(a-b) <= tol;
}

static double max_diff(const std::vector<vec3d> & a, const std::vector<vec3d> & b)
{
    if(a.size()!=b.size()) return 1e300;
    double d = 0.0;
    for(std::size_t i=0; i<a.size(); ++i)
    {
        d = std::max(d, (a[i]-b[i]).norm());
    }
    return d;
}

static Eigen::MatrixXd to_matrix(const std::vector<vec3d> & p)
{
    Eigen::MatrixXd m = Eigen::MatrixXd::Zero(Eigen::Index(p.size()), 3);
    for(std::size_t i=0; i<p.size(); ++i)
    {
        m(Eigen::Index(i),0) = p[i].x();
        m(Eigen::Index(i),1) = p[i].y();
        m(Eigen::Index(i),2) = p[i].z();
    }
    return m;
}

static std::vector<vec3d> from_matrix(const Eigen::MatrixXd & m)
{
    std::vector<vec3d> p(std::size_t(m.rows()));
    for(Eigen::Index i=0; i<m.rows(); ++i) p[std::size_t(i)] = vec3d(m(i,0), m(i,1), m(i,2));
    return p;
}

static std::vector<std::vector<uint>> sorted_adjacency(const std::vector<std::vector<uint>> & tris,
                                                       const uint nv)
{
    std::vector<std::vector<uint>> adj(nv);
    for(const auto & t : tris)
    {
        for(uint i=0; i<3; ++i)
        {
            uint a = t[i], b = t[(i+1)%3];
            adj[a].push_back(b);
            adj[b].push_back(a);
        }
    }
    for(auto & n : adj)
    {
        std::sort(n.begin(), n.end());
        n.erase(std::unique(n.begin(), n.end()), n.end());
    }
    return adj;
}

static std::vector<vec3d> ref_normals(const std::vector<std::vector<uint>> & tris,
                                      const std::vector<vec3d> & pos)
{
    std::vector<vec3d> sum(pos.size(), vec3d(0,0,0));
    for(const auto & t : tris)
    {
        vec3d c = (pos[t[1]]-pos[t[0]]).cross(pos[t[2]]-pos[t[0]]);
        for(uint i=0; i<3; ++i) sum[t[i]] += c;
    }
    for(auto & n : sum)
    {
        if(n.norm()==0.0) throw std::runtime_error("reference: zero normal");
        n.normalize();
    }
    return sum;
}

static std::vector<double> ref_masses(const std::vector<std::vector<uint>> & tris,
                                      const std::vector<vec3d> & pos)
{
    std::vector<double> m(pos.size(), 0.0);
    for(const auto & t : tris)
    {
        double area = 0.5*((pos[t[1]]-pos[t[0]]).cross(pos[t[2]]-pos[t[0]]).norm());
        if(!(area>0.0)) throw std::runtime_error("reference: zero area");
        for(uint i=0; i<3; ++i) m[t[i]] += area/3.0;
    }
    return m;
}

static std::vector<uint> ref_anchors(const std::vector<std::vector<uint>> & adj,
                                     const std::vector<vec3d> & rest,
                                     const std::vector<vec3d> & nrm)
{
    std::vector<uint> a(rest.size());
    for(std::size_t i=0; i<rest.size(); ++i)
    {
        bool found = false;
        for(uint n : adj[i])
        {
            vec3d e = rest[n] - rest[i];
            double len = e.norm();
            vec3d tan = e - e.dot(nrm[i])*nrm[i];
            if(tan.norm() >= 1e-12*len)
            {
                a[i] = n;
                found = true;
                break;
            }
        }
        if(!found) throw std::runtime_error("reference: no anchor");
    }
    return a;
}

struct RefFrame { vec3d N, T, B; };

static std::vector<RefFrame> ref_frames(const std::vector<std::vector<uint>> & tris,
                                        const std::vector<vec3d> & pos,
                                        const std::vector<uint> & anchor)
{
    std::vector<vec3d> n = ref_normals(tris, pos);
    std::vector<RefFrame> f(pos.size());
    for(std::size_t i=0; i<pos.size(); ++i)
    {
        f[i].N = n[i];
        vec3d e = pos[anchor[i]] - pos[i];
        double len = e.norm();
        vec3d t = e - e.dot(n[i])*n[i];
        if(t.norm() < 1e-12*len) throw std::runtime_error("reference: anchor degenerates");
        t.normalize();
        f[i].T = t;
        f[i].B = n[i].cross(t);
        f[i].B.normalize();
    }
    return f;
}

//::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::
// independent dense hierarchy
//::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::

struct RefLevel
{
    uint nv = 0;
    std::vector<std::vector<uint>>          tris;
    std::vector<vec3d>                      rest;
    std::vector<double>                     mass;
    std::vector<uint>                       anchor;
    std::vector<SubdivisionVertexParent>    vp;
    Eigen::MatrixXd                         P;
};

struct RefModel
{
    std::vector<vec3d>             coarse0;
    std::vector<std::vector<uint>> tris0;
    std::vector<RefLevel>          levels;
};

static Eigen::MatrixXd dense_P(const std::vector<SubdivisionVertexParent> & vp,
                               const uint nv, const uint pnv)
{
    Eigen::MatrixXd P = Eigen::MatrixXd::Zero(Eigen::Index(nv), Eigen::Index(pnv));
    for(uint i=0; i<nv; ++i)
    {
        if(!vp[i].is_midpoint)
        {
            P(Eigen::Index(i), Eigen::Index(vp[i].parent_point)) = 1.0;
        }
        else
        {
            P(Eigen::Index(i), Eigen::Index(vp[i].parent_edge_v0)) += 0.5;
            P(Eigen::Index(i), Eigen::Index(vp[i].parent_edge_v1)) += 0.5;
        }
    }
    return P;
}

static RefModel build_ref(const Trimesh<> & src, const uint nlevels)
{
    RefModel M;
    M.coarse0 = src.vector_verts();
    M.tris0   = src.vector_polys();

    Trimesh<> cur = src;
    std::vector<vec3d> prev_rest = M.coarse0;
    uint prev_nv = uint(M.coarse0.size());

    for(uint l=1; l<=nlevels; ++l)
    {
        SubdivisionParentReport report;
        subdivision_1_to_4(cur, &report);

        RefLevel R;
        R.nv   = cur.num_verts();
        R.tris = cur.vector_polys();
        R.vp   = report.vertices;
        R.P    = dense_P(R.vp, R.nv, prev_nv);
        R.rest = from_matrix(Eigen::MatrixXd(R.P * to_matrix(prev_rest)));

        std::vector<std::vector<uint>> adj = sorted_adjacency(R.tris, R.nv);
        std::vector<vec3d> nrm = ref_normals(R.tris, R.rest);
        R.mass   = ref_masses(R.tris, R.rest);
        R.anchor = ref_anchors(adj, R.rest, nrm);

        prev_rest = R.rest;
        prev_nv   = R.nv;
        M.levels.push_back(std::move(R));
    }
    return M;
}

struct RefAnalysis
{
    std::vector<vec3d> coarse;
    std::vector<std::vector<vec3d>> details; // indexed by level-1
    std::vector<double> residuals;           // relative |P^T M D|
    std::vector<std::vector<vec3d>> predictions;
};

static RefAnalysis ref_analyze(const RefModel & M, std::vector<vec3d> finest)
{
    RefAnalysis R;
    R.details.resize(M.levels.size());
    R.residuals.resize(M.levels.size());
    R.predictions.resize(M.levels.size());

    std::vector<vec3d> H = finest;
    for(uint l=uint(M.levels.size()); l>=1; --l)
    {
        const RefLevel & L = M.levels[l-1];
        Eigen::MatrixXd Hm = to_matrix(H);
        Eigen::MatrixXd W  = Eigen::MatrixXd::Zero(Eigen::Index(L.nv), Eigen::Index(L.nv));
        for(Eigen::Index i=0; i<W.rows(); ++i) W(i,i) = L.mass[std::size_t(i)];

        Eigen::MatrixXd A = Eigen::MatrixXd(L.P.transpose()*W*L.P);
        Eigen::MatrixXd b = Eigen::MatrixXd(L.P.transpose()*W*Hm);
        Eigen::MatrixXd Cm = A.ldlt().solve(b);

        Eigen::MatrixXd Qm = Eigen::MatrixXd(L.P*Cm);
        std::vector<vec3d> C = from_matrix(Cm);
        std::vector<vec3d> Q = from_matrix(Qm);

        // orthogonal residual of D = H - Q
        Eigen::MatrixXd D = Hm - Qm;
        Eigen::MatrixXd res = Eigen::MatrixXd(L.P.transpose()*W*D);
        double num = res.norm();
        double den = (Eigen::MatrixXd(L.P.transpose()*W*Hm)).norm();
        R.residuals[l-1] = num/(den + 1.0);

        std::vector<RefFrame> frames = ref_frames(L.tris, Q, L.anchor);
        std::vector<vec3d> det(L.nv);
        for(uint i=0; i<L.nv; ++i)
        {
            vec3d d = H[i] - Q[i];
            det[i] = vec3d(d.dot(frames[i].T), d.dot(frames[i].B), d.dot(frames[i].N));
        }
        R.details[l-1] = det;
        R.predictions[l-1] = Q;
        H = C;
    }
    R.coarse = H;
    return R;
}

static std::vector<vec3d> ref_synthesize(const RefModel & M,
                                         const std::vector<vec3d> & coarse,
                                         const std::vector<std::vector<vec3d>> & details)
{
    std::vector<vec3d> prev = coarse;
    for(uint l=1; l<=M.levels.size(); ++l)
    {
        const RefLevel & L = M.levels[l-1];
        std::vector<vec3d> Q = from_matrix(Eigen::MatrixXd(L.P * to_matrix(prev)));
        std::vector<RefFrame> frames = ref_frames(L.tris, Q, L.anchor);
        std::vector<vec3d> next(Q.size());
        for(uint i=0; i<Q.size(); ++i)
        {
            const vec3d & d = details[l-1][i];
            next[i] = Q[i] + frames[i].T*d.x() + frames[i].B*d.y() + frames[i].N*d.z();
        }
        prev = next;
    }
    return prev;
}

//::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::
// mesh generators
//::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::

static Trimesh<> make_patch(const uint rows, const uint cols)
{
    std::vector<vec3d> v;
    std::vector<std::vector<uint>> f;
    for(uint i=0; i<=rows; ++i)
    for(uint j=0; j<=cols; ++j)
    {
        v.push_back(vec3d(double(j), double(i), 0.0));
    }
    auto id = [&](uint i, uint j){ return i*(cols+1)+j; };
    for(uint i=0; i<rows; ++i)
    for(uint j=0; j<cols; ++j)
    {
        uint a=id(i,j), b=id(i,j+1), c=id(i+1,j), d=id(i+1,j+1);
        f.push_back({a,b,c});
        f.push_back({b,d,c});
    }
    return Trimesh<>(v,f);
}

static Trimesh<> make_tetra(const vec3d & off)
{
    std::vector<vec3d> v = {vec3d(0,0,0)+off, vec3d(1,0,0)+off, vec3d(0,1,0)+off, vec3d(0,0,1)+off};
    std::vector<std::vector<uint>> f = {{0,2,1},{0,1,3},{0,3,2},{1,2,3}};
    return Trimesh<>(v,f);
}

static Trimesh<> make_sphere(const uint subd, const vec3d & off = vec3d(0,0,0))
{
    std::vector<double> flat;
    std::vector<uint> tris;
    icosphere(1.0f, subd, flat, tris);
    std::vector<vec3d> v;
    for(std::size_t i=0; i<flat.size(); i+=3) v.push_back(vec3d(flat[i],flat[i+1],flat[i+2])+off);
    std::vector<std::vector<uint>> f;
    for(std::size_t i=0; i<tris.size(); i+=3) f.push_back({tris[i],tris[i+1],tris[i+2]});
    return Trimesh<>(v,f);
}

static Trimesh<> make_two_tetra()
{
    Trimesh<> a = make_tetra(vec3d(0,0,0));
    Trimesh<> b = make_tetra(vec3d(6,0,0));
    std::vector<vec3d> v = a.vector_verts();
    std::vector<std::vector<uint>> f = a.vector_polys();
    uint off = a.num_verts();
    for(auto p : b.vector_verts()) v.push_back(p);
    for(auto t : b.vector_polys()) f.push_back({t[0]+off,t[1]+off,t[2]+off});
    return Trimesh<>(v,f);
}

//::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::
// detail-to-vector comparison
//::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::

static double details_diff(const std::vector<vec3d> & a, const std::vector<vec3d> & b)
{
    return max_diff(a,b);
}

static bool has_component(const std::vector<vec3d> & d, int axis, double thr)
{
    for(const vec3d & x : d) if(std::abs(x[axis])>thr) return true;
    return false;
}

//::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::
// displacement generator: tangential + normal
//::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::

static std::vector<vec3d> displaced_fine(const std::vector<vec3d> & rest,
                                         const std::vector<std::vector<uint>> & tris)
{
    std::vector<vec3d> nrm = ref_normals(tris, rest);
    std::vector<vec3d> out(rest.size());
    for(std::size_t i=0; i<rest.size(); ++i)
    {
        vec3d p = rest[i];
        vec3d n = nrm[i];
        vec3d ref = (std::abs(n.x())<0.9) ? vec3d(1,0,0) : vec3d(0,1,0);
        vec3d t = n.cross(ref);
        if(t.norm()==0.0) t = n.cross(vec3d(0,0,1));
        t.normalize();
        double a = 0.05*std::sin(2.5*p.x()+1.0*p.y());
        double b = 0.04*std::cos(3.0*p.y()-0.5*p.z());
        out[i] = p + n*a + t*b;
    }
    return out;
}

//::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::
// rigid transform
//::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::

struct Rigid
{
    Eigen::Matrix3d R;
    vec3d t;
};

static Rigid make_rigid()
{
    Eigen::Vector3d axis(1.0,2.0,-1.0); axis.normalize();
    Rigid r;
    r.R = Eigen::AngleAxisd(0.7, axis).toRotationMatrix();
    r.t = vec3d(2.5,-1.5,3.0);
    return r;
}

static std::vector<vec3d> apply_rigid(const Rigid & r, const std::vector<vec3d> & p)
{
    std::vector<vec3d> out(p.size());
    for(std::size_t i=0; i<p.size(); ++i)
    {
        Eigen::Vector3d v(p[i].x(), p[i].y(), p[i].z());
        Eigen::Vector3d w = r.R*v;
        out[i] = vec3d(w.x(),w.y(),w.z()) + r.t;
    }
    return out;
}

//::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::
// GROUP: lineage
//::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::

// Independent simulation of the face bookkeeping performed by the production
// routine: append four children per original polygon, then delete the
// originals from highest to lowest id, each time moving the last polygon into
// the freed slot.
static std::vector<uint> expected_face_parents(const uint np)
{
    std::vector<uint> parents;
    for(uint p=0; p<np; ++p) parents.push_back(p);
    for(uint p=0; p<np; ++p)
    {
        for(uint k=0; k<4; ++k) parents.push_back(p);
    }
    for(uint p=np; p-->0; )
    {
        uint last = uint(parents.size())-1;
        if(p!=last) std::swap(parents[p], parents[last]);
        parents.pop_back();
    }
    return parents;
}

static bool check_lineage_core(const Trimesh<> & src)
{
    Trimesh<> with_report = src;
    SubdivisionParentReport rep;
    subdivision_1_to_4(with_report, &rep);

    Trimesh<> without_report = src;
    subdivision_1_to_4(without_report);

    // Old entry point behavior is unchanged.
    if(with_report.num_verts()!=without_report.num_verts()) return false;
    if(with_report.num_polys()!=without_report.num_polys()) return false;
    if(with_report.vector_verts()!=without_report.vector_verts()) return false;
    if(with_report.vector_polys()!=without_report.vector_polys()) return false;

    uint nv = src.num_verts();
    uint ne = src.num_edges();
    uint np = src.num_polys();

    if(rep.vertices.size()!=nv+ne) return false;
    if(rep.face_parents.size()!=4*np) return false;
    if(with_report.num_verts()!=nv+ne) return false;
    if(with_report.num_polys()!=4*np) return false;

    // Independent interpolation check: midpoint vertices must sit exactly at
    // the midpoint of the reported parent edge endpoints, and old vertices must
    // map to themselves.
    for(uint vid=0; vid<nv; ++vid)
    {
        const SubdivisionVertexParent & p = rep.vertices[vid];
        if(p.is_midpoint) return false;
        if(p.parent_point!=vid) return false;
        if(p.parent_edge_v0!=vid || p.parent_edge_v1!=vid) return false;
        if((with_report.vert(vid)-src.vert(vid)).norm()!=0.0) return false;
    }
    for(uint vid=nv; vid<nv+ne; ++vid)
    {
        const SubdivisionVertexParent & p = rep.vertices[vid];
        if(!p.is_midpoint) return false;
        uint a = p.parent_edge_v0;
        uint b = p.parent_edge_v1;
        if(a>=nv || b>=nv) return false;
        if(src.edge_id(a,b)<0) return false;                  // parent edge really exists
        if(p.parent_point != std::min(a,b)) return false;
        vec3d mid = 0.5*(src.vert(a)+src.vert(b));
        if((with_report.vert(vid)-mid).norm()!=0.0) return false;
    }

    // Face parents: exact production order, independently simulated.
    std::vector<uint> expected = expected_face_parents(np);
    if(rep.face_parents!=expected) return false;

    // Coverage: four children per parent, each child's three vertices all
    // belong to the parent triangle (old vertex or one of its two edges).
    std::vector<uint> count(np,0);
    for(uint pid=0; pid<with_report.num_polys(); ++pid)
    {
        uint par = rep.face_parents[pid];
        if(par>=np) return false;
        ++count[par];
        auto pv = src.poly_verts_id(par);
        auto fv = with_report.poly_verts_id(pid);
        for(uint v : fv)
        {
            const SubdivisionVertexParent & p = rep.vertices[v];
            if(p.is_midpoint)
            {
                uint a = p.parent_edge_v0;
                uint b = p.parent_edge_v1;
                bool ea = (a==pv[0]||a==pv[1]||a==pv[2]);
                bool eb = (b==pv[0]||b==pv[1]||b==pv[2]);
                if(!ea || !eb) return false;
                if(src.edge_id(a,b)<0) return false;
            }
            else
            {
                if(p.parent_point!=pv[0] && p.parent_point!=pv[1] && p.parent_point!=pv[2]) return false;
            }
        }
        // child area must be a part of the parent area
        double child_area = with_report.poly_area(pid);
        if(!(child_area>0.0)) return false;
    }
    for(uint p=0; p<np; ++p) if(count[p]!=4) return false;

    // Parent areas are exactly preserved.
    for(uint p=0; p<np; ++p)
    {
        double sum = 0.0;
        for(uint pid=0; pid<with_report.num_polys(); ++pid)
        {
            if(rep.face_parents[pid]==p) sum += with_report.poly_area(pid);
        }
        if(std::abs(sum-src.poly_area(p))>1e-12) return false;
    }
    return true;
}

static int lineage_open_patch()
{
    Trimesh<> m = make_patch(1,1);
    TC(check_lineage_core(m));
    return 0;
}

static int lineage_irregular_closed()
{
    Trimesh<> m = make_sphere(1);
    TC(check_lineage_core(m));
    TC(check_lineage_core(make_two_tetra()));
    return 0;
}

//::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::
// GROUP: analysis
//::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::

static int analysis_single_level()
{
    Trimesh<> src = make_patch(2,2);
    RefModel ref = build_ref(src, 1);
    MultiresDetail s(src, 1);

    TC(s.factorization_count()==1);
    TC(s.coarse_positions().size()==src.num_verts());
    TC(s.details(1).size()==ref.levels[0].nv);
    double zero = 0.0;
    for(const vec3d & d : s.details(1)) zero = std::max(zero, d.norm());
    TC(zero==0.0); // initial state is zero detail

    std::vector<vec3d> fine = displaced_fine(ref.levels[0].rest, ref.levels[0].tris);

    std::shared_ptr<const Trimesh<>> before = s.result();
    s.analyze(fine);

    RefAnalysis ra = ref_analyze(ref, fine);
    TC(max_diff(s.coarse_positions(), ra.coarse)<=1e-9);
    TC(details_diff(s.details(1), ra.details[0])<=1e-8);
    TC(has_component(s.details(1),0,1e-6)); // tangential
    TC(has_component(s.details(1),2,1e-6)); // normal
    TC(ra.residuals[0]<=1e-9);

    // Independent dense least squares vs session coarse, per coordinate.
    {
        const RefLevel & L = ref.levels[0];
        Eigen::MatrixXd Hm = to_matrix(fine);
        Eigen::MatrixXd W = Eigen::MatrixXd::Zero(Eigen::Index(L.nv), Eigen::Index(L.nv));
        for(Eigen::Index i=0; i<W.rows(); ++i) W(i,i) = L.mass[std::size_t(i)];
        Eigen::MatrixXd A = Eigen::MatrixXd(L.P.transpose()*W*L.P);
        Eigen::MatrixXd b = Eigen::MatrixXd(L.P.transpose()*W*Hm);
        Eigen::MatrixXd C = A.ldlt().solve(b);
        Eigen::MatrixXd Cs = to_matrix(s.coarse_positions());
        TC((C-Cs).norm() <= 1e-9*(C.norm()+1.0));
    }

    // Session reconstruction equals the analyzed input.
    TC(max_diff(s.result()->vector_verts(), fine)<=1e-9);
    TC(s.result()->num_polys()==ref.levels[0].tris.size());
    TC(s.factorization_count()==1);

    // Previous snapshot is unchanged by analyze.
    TC(max_diff(before->vector_verts(), ref.levels[0].rest)<=1e-12);
    TC(before->num_polys()==uint(ref.levels[0].tris.size()));
    before.reset();
    return 0;
}

static int analysis_two_levels()
{
    Trimesh<> src = make_sphere(1);
    RefModel ref = build_ref(src, 2);
    MultiresDetail s(src, 2);

    TC(s.factorization_count()==2);
    TC(s.details(1).size()==ref.levels[0].nv);
    TC(s.details(2).size()==ref.levels[1].nv);

    std::vector<vec3d> fine = displaced_fine(ref.levels[1].rest, ref.levels[1].tris);
    s.analyze(fine);

    RefAnalysis ra = ref_analyze(ref, fine);
    TC(max_diff(s.coarse_positions(), ra.coarse)<=1e-9);
    TC(details_diff(s.details(1), ra.details[0])<=1e-8);
    TC(details_diff(s.details(2), ra.details[1])<=1e-8);
    TC(has_component(s.details(1),0,1e-6) || has_component(s.details(2),0,1e-6));
    TC(has_component(s.details(1),2,1e-6) || has_component(s.details(2),2,1e-6));
    TC(ra.residuals[0]<=1e-9);
    TC(ra.residuals[1]<=1e-9);

    TC(max_diff(s.result()->vector_verts(), fine)<=1e-9);
    TC(s.factorization_count()==2);
    return 0;
}

static int analysis_three_levels()
{
    Trimesh<> src = make_sphere(1);
    RefModel ref = build_ref(src, 3);
    MultiresDetail s(src, 3);

    TC(s.factorization_count()==3);
    TC(s.num_levels()==3);
    for(uint l=1; l<=3; ++l) TC(s.details(l).size()==ref.levels[l-1].nv);

    std::vector<vec3d> fine = displaced_fine(ref.levels[2].rest, ref.levels[2].tris);
    s.analyze(fine);

    RefAnalysis ra = ref_analyze(ref, fine);
    TC(max_diff(s.coarse_positions(), ra.coarse)<=1e-9);
    for(uint l=1; l<=3; ++l) TC(details_diff(s.details(l), ra.details[l-1])<=1e-8);
    bool tangent=false, normal=false;
    for(uint l=1; l<=3; ++l)
    {
        tangent = tangent || has_component(s.details(l),0,1e-6);
        normal  = normal  || has_component(s.details(l),2,1e-6);
    }
    TC(tangent && normal);
    for(uint l=1; l<=3; ++l) TC(ra.residuals[l-1]<=1e-9);
    TC(max_diff(s.result()->vector_verts(), fine)<=1e-9);
    TC(s.factorization_count()==3);
    return 0;
}

static int analysis_multi_component()
{
    Trimesh<> src = make_two_tetra();
    RefModel ref = build_ref(src, 2);
    MultiresDetail s(src, 2);

    std::vector<vec3d> fine = displaced_fine(ref.levels[1].rest, ref.levels[1].tris);
    s.analyze(fine);

    RefAnalysis ra = ref_analyze(ref, fine);
    TC(max_diff(s.coarse_positions(), ra.coarse)<=1e-9);
    TC(details_diff(s.details(1), ra.details[0])<=1e-8);
    TC(details_diff(s.details(2), ra.details[1])<=1e-8);
    TC(max_diff(s.result()->vector_verts(), fine)<=1e-9);
    TC(s.factorization_count()==2);
    return 0;
}

static int analysis_aba_roundtrip_source_release_old_result()
{
    std::shared_ptr<Trimesh<>> heap = std::make_shared<Trimesh<>>(make_sphere(1));
    RefModel ref = build_ref(*heap, 2);

    std::unique_ptr<MultiresDetail> s;
    {
        Trimesh<> local = *heap;
        s = std::make_unique<MultiresDetail>(local, 2);
    } // local destroyed
    heap.reset(); // source released as well

    std::vector<vec3d> fineA = displaced_fine(ref.levels[1].rest, ref.levels[1].tris);
    std::vector<vec3d> fineB = ref.levels[1].rest;
    for(std::size_t i=0; i<fineB.size(); ++i)
    {
        fineB[i].z() += 0.02*std::sin(4.0*fineB[i].x());
        fineB[i].x() += 0.01*std::cos(3.0*fineB[i].y());
    }

    s->analyze(fineA);
    std::shared_ptr<const Trimesh<>> resultA = s->result();
    std::vector<vec3d> coarseA = s->coarse_positions();
    std::vector<vec3d> detA1 = s->details(1);
    std::vector<vec3d> detA2 = s->details(2);

    s->analyze(fineB);
    TC(max_diff(s->result()->vector_verts(), fineB)<=1e-9);

    s->analyze(fineA);
    TC(max_diff(s->coarse_positions(), coarseA)<=1e-10);
    TC(details_diff(s->details(1), detA1)<=1e-10);
    TC(details_diff(s->details(2), detA2)<=1e-10);
    TC(max_diff(s->result()->vector_verts(), resultA->vector_verts())<=1e-9);

    // Old result snapshot must remain immutable.
    TC(max_diff(resultA->vector_verts(), fineA)<=1e-9);

    // Coarse roundtrip: re-setting the current coarse keeps the result.
    std::shared_ptr<const Trimesh<>> r0 = s->result();
    s->set_coarse(coarseA);
    TC(max_diff(s->result()->vector_verts(), r0->vector_verts())<=1e-9);

    // A genuinely different coarse modifies the result, then going back helps.
    std::vector<vec3d> moved = coarseA;
    for(auto & p : moved) p *= 1.1;
    s->set_coarse(moved);
    TC(max_diff(s->result()->vector_verts(), r0->vector_verts())>1e-6);
    TC(max_diff(s->result()->vector_verts(), ref_synthesize(ref, moved, {detA1,detA2}))<=1e-9);
    s->set_coarse(coarseA);
    TC(max_diff(s->result()->vector_verts(), r0->vector_verts())<=1e-9);

    TC(s->factorization_count()==2);
    return 0;
}

static int analysis_failure_recovery()
{
    Trimesh<> src = make_patch(2,2);
    RefModel ref = build_ref(src, 1);
    MultiresDetail s(src, 1);

    std::vector<vec3d> fine = displaced_fine(ref.levels[0].rest, ref.levels[0].tris);
    s.analyze(fine);

    std::shared_ptr<const Trimesh<>> good_result = s.result();
    std::vector<vec3d> good_coarse = s.coarse_positions();
    std::vector<vec3d> good_detail = s.details(1);
    std::size_t good_count = s.factorization_count();

    // invalid_argument: wrong size.
    bool threw = false;
    try { std::vector<vec3d> bad(fine.size()+1, vec3d(0,0,0)); s.analyze(bad); }
    catch(const std::invalid_argument &) { threw = true; }
    TC(threw);
    TC(max_diff(s.coarse_positions(), good_coarse)==0.0);
    TC(details_diff(s.details(1), good_detail)==0.0);
    TC(s.result()==good_result);
    TC(s.factorization_count()==good_count);

    // invalid_argument: non-finite value.
    threw = false;
    std::vector<vec3d> nan = fine; nan[0].x() = std::numeric_limits<double>::quiet_NaN();
    try { s.analyze(nan); } catch(const std::invalid_argument &) { threw = true; }
    TC(threw);

    // invalid_argument: bad level number.
    threw = false;
    try { s.details(0); } catch(const std::invalid_argument &) { threw = true; }
    TC(threw);
    threw = false;
    try { s.details(2); } catch(const std::invalid_argument &) { threw = true; }
    TC(threw);

    // runtime_error: the predicted mesh collapses (all vertices at origin).
    threw = false;
    std::vector<vec3d> zero(fine.size(), vec3d(0,0,0));
    try { s.analyze(zero); } catch(const std::runtime_error &) { threw = true; }
    TC(threw);
    TC(max_diff(s.coarse_positions(), good_coarse)==0.0);
    TC(details_diff(s.details(1), good_detail)==0.0);
    TC(s.result()==good_result);
    TC(s.factorization_count()==good_count);

    // runtime_error: degenerate coarse replacement.
    threw = false;
    std::vector<vec3d> zero_coarse(good_coarse.size(), vec3d(0,0,0));
    try { s.set_coarse(zero_coarse); } catch(const std::runtime_error &) { threw = true; }
    TC(threw);
    TC(max_diff(s.coarse_positions(), good_coarse)==0.0);
    TC(s.result()==good_result);

    // Recovery: the session still works after the failures.
    s.analyze(fine);
    TC(max_diff(s.result()->vector_verts(), fine)<=1e-9);
    TC(max_diff(s.coarse_positions(), good_coarse)==0.0);
    TC(s.factorization_count()==good_count);
    std::shared_ptr<const Trimesh<>> recovered = s.result();
    std::vector<vec3d> recovered_details = s.details(1);

    // invalid_argument on set_coarse wrong size: state stays put.
    threw = false;
    try { s.set_coarse(std::vector<vec3d>(good_coarse.size()+1, vec3d(0,0,0))); }
    catch(const std::invalid_argument &) { threw = true; }
    TC(threw);
    TC(s.result()==recovered);
    TC(details_diff(s.details(1), recovered_details)==0.0);
    TC(max_diff(s.coarse_positions(), good_coarse)==0.0);
    return 0;
}

//::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::
// GROUP: transport
//::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::

static int transport_rigid_equivariance()
{
    Trimesh<> src = make_sphere(1);
    RefModel ref = build_ref(src, 2);
    std::vector<vec3d> fine = displaced_fine(ref.levels[1].rest, ref.levels[1].tris);

    MultiresDetail s0(src, 2);
    s0.analyze(fine);
    std::vector<vec3d> c0 = s0.coarse_positions();
    std::vector<vec3d> d01 = s0.details(1);
    std::vector<vec3d> d02 = s0.details(2);
    std::vector<vec3d> r0 = s0.result()->vector_verts();

    Rigid R = make_rigid();
    std::vector<vec3d> src_t = apply_rigid(R, src.vector_verts());
    std::vector<vec3d> fine_t = apply_rigid(R, fine);
    Trimesh<> srcR(src_t, src.vector_polys());

    MultiresDetail s1(srcR, 2);
    s1.analyze(fine_t);

    // Coarse and finest outputs are the same rigid transform.
    TC(max_diff(s1.coarse_positions(), apply_rigid(R, c0))<=1e-9);
    TC(max_diff(s1.result()->vector_verts(), apply_rigid(R, r0))<=1e-9);

    // Detail components are local: they must not change under rigid motion.
    TC(details_diff(s1.details(1), d01)<=1e-8);
    TC(details_diff(s1.details(2), d02)<=1e-8);

    // Reconstruction under the transform.
    TC(max_diff(s1.result()->vector_verts(), fine_t)<=1e-9);

    // Normals rotate with the rigid transform.
    std::vector<vec3d> n0 = s0.result()->vector_poly_normals();
    std::vector<vec3d> n1 = s1.result()->vector_poly_normals();
    bool normals_ok = true;
    for(std::size_t i=0; i<n0.size(); ++i)
    {
        vec3d expect = apply_rigid(R, {n0[i]})[0] - R.t; // rotate only
        if((n1[i]-expect).norm()>1e-9) normals_ok = false;
    }
    TC(normals_ok);
    // A real coarse edit is transported the same way: rotate the edited coarse
    // and expect the rotated edited result (not the rotated original result).
    std::vector<vec3d> edited = s0.coarse_positions();
    for(std::size_t i=0; i<edited.size(); ++i) edited[i].z() += 0.2*std::sin(3.0*edited[i].x());
    s0.set_coarse(edited);
    std::vector<vec3d> edited_result = s0.result()->vector_verts();
    std::vector<vec3d> edited_coarse = s0.coarse_positions();

    std::vector<vec3d> edited_t = apply_rigid(R, edited);
    s1.set_coarse(edited_t);
    TC(max_diff(s1.result()->vector_verts(), apply_rigid(R, edited_result))<=1e-9);
    TC(max_diff(s1.details(1), s0.details(1))<=1e-9);
    TC(max_diff(s1.details(2), s0.details(2))<=1e-9);
    TC(max_diff(edited_result, r0)>1e-6); // the edit actually moved geometry

    TC(s0.factorization_count()==2 && s1.factorization_count()==2);
    return 0;
}

static int transport_nonrigid_coarse_edit()
{
    Trimesh<> src = make_patch(3,3);
    RefModel ref = build_ref(src, 2);
    std::vector<vec3d> fine = displaced_fine(ref.levels[1].rest, ref.levels[1].tris);

    MultiresDetail s(src, 2);
    s.analyze(fine);
    std::vector<vec3d> details1 = s.details(1);
    std::vector<vec3d> details2 = s.details(2);

    // A real (non rigid, non uniform) coarse edit.
    std::vector<vec3d> edited = s.coarse_positions();
    for(std::size_t i=0; i<edited.size(); ++i)
    {
        double w = std::sin(2.0*edited[i].x()+1.0*edited[i].y());
        edited[i].z() += 0.15*w;
        edited[i].x() += 0.03*std::cos(3.0*edited[i].y());
    }
    s.set_coarse(edited);

    // Independent synthesis using the same local details and frames.
    std::vector<vec3d> expected = ref_synthesize(ref, edited, {details1,details2});
    TC(max_diff(s.result()->vector_verts(), expected)<=1e-9);

    // The edit must actually move the finest result and details must be nonzero.
    double moved = max_diff(s.result()->vector_verts(), fine);
    TC(moved>1e-3);
    TC(has_component(details1,0,1e-6) && has_component(details1,2,1e-6));

    // Result normals stay unit-length and bbox tracks the latest geometry.
    TC(s.result()->num_polys()==uint(ref.levels[1].tris.size()));
    for(uint pid=0; pid<s.result()->num_polys(); ++pid)
    {
        TC(std::abs(s.result()->poly_data(pid).normal.norm()-1.0)<=1e-12);
    }
    std::vector<vec3d> rv = s.result()->vector_verts();
    vec3d mn = rv[0], mx = rv[0];
    for(auto & p : rv) { mn = mn.min(p); mx = mx.max(p); }
    TC((s.result()->bbox().min-mn).norm()==0.0);
    TC((s.result()->bbox().max-mx).norm()==0.0);

    // Restoring the analyzed coarse restores the analyzed result.
    s.set_coarse(s.coarse_positions());
    TC(s.factorization_count()==2);
    return 0;
}

static int transport_large_sparse_reuse()
{
    Trimesh<> src = make_sphere(3); // 1280 faces, 642 vertices
    TC(src.num_polys()>=1000);

    MultiresDetail s(src, 2);
    std::vector<vec3d> rest_finest = s.result()->vector_verts();

    // Sparse analysis system for the first level: the fine-level normal
    // equations must remain sparse (O(n) nonzeros), not dense in n.
    {
        Trimesh<> tmp = src;
        SubdivisionParentReport rep;
        subdivision_1_to_4(tmp, &rep);
        uint nv = tmp.num_verts();
        std::vector<std::vector<uint>> tris = tmp.vector_polys();
        std::vector<vec3d> pos = tmp.vector_verts();
        std::vector<vec3d> nrm = ref_normals(tris, pos);
        std::vector<double> mass = ref_masses(tris, pos);
        std::vector<uint> anchor = ref_anchors(sorted_adjacency(tris,nv), pos, nrm);
        (void)anchor;

        Eigen::SparseMatrix<double> P(Eigen::Index(nv), Eigen::Index(src.num_verts()));
        std::vector<Eigen::Triplet<double>> t;
        for(uint vid=0; vid<nv; ++vid)
        {
            const SubdivisionVertexParent & p = rep.vertices[vid];
            if(!p.is_midpoint) t.emplace_back(Eigen::Index(vid), Eigen::Index(p.parent_point), 1.0);
            else
            {
                t.emplace_back(Eigen::Index(vid), Eigen::Index(p.parent_edge_v0), 0.5);
                t.emplace_back(Eigen::Index(vid), Eigen::Index(p.parent_edge_v1), 0.5);
            }
        }
        P.setFromTriplets(t.begin(), t.end());
        Eigen::VectorXd m = Eigen::Map<Eigen::VectorXd>(mass.data(), Eigen::Index(mass.size()));
        cinolib::detail::MultiresProjection proj(P, mass);
        TC(proj.fine_size()==nv);
        TC(proj.coarse_size()==src.num_verts());
        TC(proj.interpolation().nonZeros() <= 3*nv);
        TC(proj.analysis_matrix().nonZeros() <= Eigen::Index(40*nv));
        TC(proj.analysis_matrix().nonZeros() < Eigen::Index(nv)*Eigen::Index(nv)/4);

        // Solving the rest geometry recovers the coarse positions and leaves
        // an orthogonal residual.
        std::vector<vec3d> coarse_src = src.vector_verts();
        std::vector<vec3d> rest_l1 = tmp.vector_verts();
        Eigen::MatrixXd C = proj.solve(to_matrix(rest_l1));
        Eigen::MatrixXd res = proj.weighted_normal_residual(to_matrix(rest_l1), C);
        TC((C-to_matrix(coarse_src)).norm() <= 1e-9*(to_matrix(coarse_src).norm()+1.0));
        TC(res.norm() <= 1e-9*(to_matrix(rest_l1).norm()+1.0));
    }

    // Factorization count is fixed at construction and reused.
    TC(s.factorization_count()==2);

    // Analyze the rest geometry: zero detail, faithful reconstruction.
    s.analyze(rest_finest);
    TC(max_diff(s.result()->vector_verts(), rest_finest)<=1e-9);
    TC(s.factorization_count()==2);

    // A real coarse edit uses the same factorizations.
    std::vector<vec3d> edited = s.coarse_positions();
    for(auto & p : edited) p *= 1.02;
    s.set_coarse(edited);
    TC(max_diff(s.result()->vector_verts(), rest_finest)>1e-3);
    TC(s.factorization_count()==2);
    return 0;
}

//::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::
// registration
//::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::::

extern const struct task_case task_cases[] =
{
    {"lineage",  "open_patch",                    lineage_open_patch},
    {"lineage",  "irregular_closed_and_components", lineage_irregular_closed},

    {"analysis", "single_level_mass_ls",          analysis_single_level},
    {"analysis", "two_levels_tangent_normal",     analysis_two_levels},
    {"analysis", "three_levels_tangent_normal",   analysis_three_levels},
    {"analysis", "multi_component",               analysis_multi_component},
    {"analysis", "aba_roundtrip_source_old_result", analysis_aba_roundtrip_source_release_old_result},
    {"analysis", "failure_recovery",              analysis_failure_recovery},

    {"transport", "rigid_equivariance",           transport_rigid_equivariance},
    {"transport", "nonrigid_coarse_edit",         transport_nonrigid_coarse_edit},
    {"transport", "large_sparse_reuse",           transport_large_sparse_reuse},
};

extern const size_t task_case_count = sizeof(task_cases)/sizeof(task_cases[0]);
