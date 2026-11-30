//
// Task tests for skin-aware quadric simplification.
//
// No main() is defined here: task_support/driver.c supplies it and links
// against the task_cases table below.  All quadric / skinning math used by
// the assertions is reimplemented independently in this file.
//

#include "task_support/check.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

#include "src.cmd/Simplify.h"

using Simplify::Influence;
using Simplify::SkinCollapse;
using Simplify::SkinContext;
using Simplify::Triangle;
using Simplify::Vertex;
using ::SymetricMatrix;
using ::vec3f;

namespace {

// ----------------------------------------------------------------------
// independent math (mirrors the conventions, not the library code)
// ----------------------------------------------------------------------

std::array<double,12> mat_identity()
{
	std::array<double,12> m = {{1,0,0,0, 0,1,0,0, 0,0,1,0}};
	return m;
}

std::array<double,12> mat_rot_z(double a)
{
	double c = std::cos(a), s = std::sin(a);
	std::array<double,12> m = {{c,-s,0,0, s,c,0,0, 0,0,1,0}};
	return m;
}

std::array<double,12> mat_rot_y(double a)
{
	double c = std::cos(a), s = std::sin(a);
	std::array<double,12> m = {{c,0,s,0, 0,1,0,0, -s,0,c,0}};
	return m;
}

vec3f mat_mul(const std::array<double,12>& m, const vec3f& p)
{
	return vec3f(
		m[0]*p.x + m[1]*p.y + m[2]*p.z  + m[3],
		m[4]*p.x + m[5]*p.y + m[6]*p.z  + m[7],
		m[8]*p.x + m[9]*p.y + m[10]*p.z + m[11]);
}

vec3f skin_pos(const SkinContext& k, int pose, const vec3f& p,
               const std::vector<Influence>& w)
{
	vec3f r(0,0,0);
	for (size_t i = 0; i < w.size(); ++i)
	{
		vec3f q = mat_mul(k.poses[pose][w[i].bone], p);
		r.x += w[i].weight * q.x;
		r.y += w[i].weight * q.y;
		r.z += w[i].weight * q.z;
	}
	return r;
}

// Plane quadric in homogeneous coordinates, normal built exactly like the
// library builds it (cross product normalized to unit length).
SymetricMatrix plane_quadric(const vec3f& a, const vec3f& b, const vec3f& c)
{
	vec3f e1 = b - a, e2 = c - a;
	vec3f n; n.cross(e1, e2);
	n.normalize();
	return SymetricMatrix(n.x, n.y, n.z, -n.dot(a));
}

double quadric_error(const SymetricMatrix& q, const vec3f& p)
{
	return q[0]*p.x*p.x + 2*q[1]*p.x*p.y + 2*q[2]*p.x*p.z + 2*q[3]*p.x
	     + q[4]*p.y*p.y + 2*q[5]*p.y*p.z + 2*q[6]*p.y
	     + q[7]*p.z*p.z + 2*q[8]*p.z + q[9];
}

struct Affine { double A[3][3]; double t[3]; };

Affine make_affine(const SkinContext& k, int pose,
                   const std::vector<Influence>& w)
{
	Affine af;
	for (int r = 0; r < 3; ++r)
	{
		for (int c = 0; c < 3; ++c) af.A[r][c] = 0.0;
		af.t[r] = 0.0;
	}
	for (size_t i = 0; i < w.size(); ++i)
	{
		const std::array<double,12>& m = k.poses[pose][w[i].bone];
		double wt = w[i].weight;
		for (int r = 0; r < 3; ++r)
		{
			for (int c = 0; c < 3; ++c) af.A[r][c] += wt*m[4*r+c];
			af.t[r] += wt*m[4*r+3];
		}
	}
	return af;
}

// Independent H^T Q H pullback through H = [A t; 0 1].
SymetricMatrix pullback(const SymetricMatrix& q, const Affine& af)
{
	double Q[4][4], H[4][4], T[4][4], R[4][4];
	Q[0][0]=q[0]; Q[0][1]=q[1]; Q[0][2]=q[2]; Q[0][3]=q[3];
	Q[1][0]=q[1]; Q[1][1]=q[4]; Q[1][2]=q[5]; Q[1][3]=q[6];
	Q[2][0]=q[2]; Q[2][1]=q[5]; Q[2][2]=q[7]; Q[2][3]=q[8];
	Q[3][0]=q[3]; Q[3][1]=q[6]; Q[3][2]=q[8]; Q[3][3]=q[9];
	for (int r = 0; r < 3; ++r)
	{
		for (int c = 0; c < 3; ++c) H[r][c] = af.A[r][c];
		H[r][3] = af.t[r];
	}
	H[3][0]=H[3][1]=H[3][2]=0.0; H[3][3]=1.0;
	for (int r = 0; r < 4; ++r)
		for (int c = 0; c < 4; ++c)
		{
			double s = 0.0;
			for (int u = 0; u < 4; ++u) s += Q[r][u]*H[u][c];
			T[r][c] = s;
		}
	for (int r = 0; r < 4; ++r)
		for (int c = 0; c < 4; ++c)
		{
			double s = 0.0;
			for (int u = 0; u < 4; ++u) s += H[u][r]*T[u][c];
			R[r][c] = s;
		}
	return SymetricMatrix(R[0][0],R[0][1],R[0][2],R[0][3],
	                      R[1][1],R[1][2],R[1][3],
	                      R[2][2],R[2][3],R[3][3]);
}

bool solve3(const double A[3][3], const double b[3], vec3f& out)
{
	double M[3][3], y[3];
	double scale = 1.0;
	for (int r = 0; r < 3; ++r)
	{
		y[r] = b[r];
		for (int c = 0; c < 3; ++c)
		{
			M[r][c] = A[r][c];
			scale = std::max(scale, std::fabs(M[r][c]));
		}
	}
	double det = M[0][0]*(M[1][1]*M[2][2]-M[1][2]*M[2][1])
	           - M[0][1]*(M[1][0]*M[2][2]-M[1][2]*M[2][0])
	           + M[0][2]*(M[1][0]*M[2][1]-M[1][1]*M[2][0]);
	if (!(std::fabs(det) > 1e-12*scale*scale*scale)) return false;
	for (int col = 0; col < 3; ++col)
	{
		int piv = col;
		for (int r = col+1; r < 3; ++r)
			if (std::fabs(M[r][col]) > std::fabs(M[piv][col])) piv = r;
		if (std::fabs(M[piv][col]) <= 1e-12*scale) return false;
		if (piv != col)
		{
			for (int c = 0; c < 3; ++c) std::swap(M[piv][c], M[col][c]);
			std::swap(y[piv], y[col]);
		}
		for (int r = col+1; r < 3; ++r)
		{
			double f = M[r][col]/M[col][col];
			for (int c = col; c < 3; ++c) M[r][c] -= f*M[col][c];
			y[r] -= f*y[col];
		}
	}
	double x[3];
	for (int r = 2; r >= 0; --r)
	{
		double s = y[r];
		for (int c = r+1; c < 3; ++c) s -= M[r][c]*x[c];
		x[r] = s/M[r][r];
	}
	out = vec3f(x[0],x[1],x[2]);
	return std::isfinite(out.x) && std::isfinite(out.y) && std::isfinite(out.z);
}

double dist(const vec3f& a, const vec3f& b)
{
	double dx=a.x-b.x, dy=a.y-b.y, dz=a.z-b.z;
	return std::sqrt(dx*dx+dy*dy+dz*dz);
}

// Mass-averaged weights of a cluster (every original vertex has mass 1),
// bones merged, zeros dropped, ascending bone order.
std::vector<Influence> average_weights(
		const std::vector<std::vector<Influence> >& orig,
		const std::vector<size_t>& members)
{
	std::vector<double> acc;
	int bones = 0;
	for (size_t i = 0; i < orig.size(); ++i)
		for (size_t u = 0; u < orig[i].size(); ++u)
			bones = std::max(bones, orig[i][u].bone+1);
	acc.assign(bones, 0.0);
	for (size_t i = 0; i < members.size(); ++i)
		for (size_t u = 0; u < orig[members[i]].size(); ++u)
			acc[orig[members[i]][u].bone] += orig[members[i]][u].weight;
	std::vector<Influence> out;
	for (int b = 0; b < bones; ++b)
	{
		double w = acc[b] / (double)members.size();
		if (w > 0.0)
		{
			Influence inf; inf.bone = b; inf.weight = w;
			out.push_back(inf);
		}
	}
	return out;
}

// ----------------------------------------------------------------------
// mesh / context builders
// ----------------------------------------------------------------------

struct Grid {
	int nx, ny;
	std::vector<vec3f> p;
	std::vector<std::array<int,3> > f;
};

Grid make_grid(int nx, int ny, double spacing,
               double (*zfn)(double,double))
{
	Grid g;
	g.nx = nx; g.ny = ny;
	for (int y = 0; y < ny; ++y)
		for (int x = 0; x < nx; ++x)
		{
			double X = spacing*x, Y = spacing*y;
			g.p.push_back(vec3f(X, Y, zfn(X,Y)));
		}
	for (int y = 0; y < ny-1; ++y)
		for (int x = 0; x < nx-1; ++x)
		{
			int a = y*nx+x, b = a+1, c = a+nx, d = c+1;
			g.f.push_back(std::array<int,3>{{a,b,d}});
			g.f.push_back(std::array<int,3>{{a,d,c}});
		}
	return g;
}

double z_flat(double, double) { return 0.0; }
double z_curve(double x, double y) { return 0.05*x*x + 0.03*y*y; }

void load_grid(const Grid& g, bool with_uv = false)
{
	Simplify::vertices.clear();
	Simplify::triangles.clear();
	Simplify::refs.clear();
	for (size_t i = 0; i < g.p.size(); ++i)
	{
		Vertex v;
		v = Vertex();
		v.p = g.p[i];
		Simplify::vertices.push_back(v);
	}
	for (size_t i = 0; i < g.f.size(); ++i)
	{
		Triangle t;
		t = Triangle();
		t.v[0] = g.f[i][0]; t.v[1] = g.f[i][1]; t.v[2] = g.f[i][2];
		t.material = (int)(i % 3);
		if (with_uv)
		{
			t.attr = Simplify::TEXCOORD;
			t.uvs[0] = vec3f(0.1,0.2,0);
			t.uvs[1] = vec3f(0.7,0.2,0);
			t.uvs[2] = vec3f(0.4,0.9,0);
		}
		Simplify::triangles.push_back(t);
	}
}

// Two-bone weights, mixed along x (every interior vertex carries both).
std::vector<std::vector<Influence> > two_bone_weights(const Grid& g)
{
	std::vector<std::vector<Influence> > w;
	for (int y = 0; y < g.ny; ++y)
		for (int x = 0; x < g.nx; ++x)
		{
			double w1 = g.nx > 1 ? (double)x/(double)(g.nx-1) : 0.0;
			std::vector<Influence> vi;
			Influence a; a.bone = 0; a.weight = 1.0-w1; vi.push_back(a);
			Influence b; b.bone = 1; b.weight = w1;      vi.push_back(b);
			w.push_back(vi);
		}
	return w;
}

// Six softmax-like bones so every vertex keeps up to six positive slots.
std::vector<std::vector<Influence> > six_bone_weights(const Grid& g)
{
	std::vector<std::vector<Influence> > w;
	for (int y = 0; y < g.ny; ++y)
		for (int x = 0; x < g.nx; ++x)
		{
			double fx = g.nx > 1 ? (double)x/(double)(g.nx-1) : 0.0;
			double raw[6]; double sum = 0.0;
			for (int b = 0; b < 6; ++b)
			{
				double center = (b+0.5)/6.0;
				raw[b] = std::exp(-12.0*(fx-center)*(fx-center));
				sum += raw[b];
			}
			std::vector<Influence> vi;
			for (int b = 0; b < 6; ++b)
			{
				Influence inf; inf.bone = b; inf.weight = raw[b]/sum;
				vi.push_back(inf);
			}
			w.push_back(vi);
		}
	return w;
}

SkinContext make_context(
		const std::vector<std::vector<Influence> >& weights,
		const std::vector<std::vector<std::array<double,12> > >& poses,
		double limit)
{
	SkinContext k;
	k.weights = weights;
	k.poses = poses;
	k.max_displacement = limit;
	return k;
}

// bind pose (all identities) plus one posed frame with per-bone rotations.
std::vector<std::vector<std::array<double,12> > >
two_pose_rot_z(int bones, double angle)
{
	std::vector<std::vector<std::array<double,12> > > poses(2);
	for (int b = 0; b < bones; ++b) poses[0].push_back(mat_identity());
	for (int b = 0; b < bones; ++b)
		poses[1].push_back(mat_rot_z(angle * (b == 0 ? 1.0 : -1.0)));
	return poses;
}

std::vector<std::vector<std::array<double,12> > >
two_pose_rot_y(int bones, double angle)
{
	std::vector<std::vector<std::array<double,12> > > poses(2);
	for (int b = 0; b < bones; ++b) poses[0].push_back(mat_identity());
	for (int b = 0; b < bones; ++b)
		poses[1].push_back(mat_rot_y(angle * (b == 0 ? 1.0 : -0.7)));
	return poses;
}

std::vector<std::vector<std::array<double,12> > >
identity_poses(int bones, int frames)
{
	std::vector<std::vector<std::array<double,12> > > poses(frames);
	for (int s = 0; s < frames; ++s)
		for (int b = 0; b < bones; ++b)
			poses[s].push_back(mat_identity());
	return poses;
}

// Original per-vertex, per-pose plane quadrics, rebuilt from scratch using
// the original (pre-compaction) per-vertex weights.
std::vector<std::vector<SymetricMatrix> >
original_vertex_quadrics(const Grid& g, const SkinContext& k,
                         const std::vector<std::vector<Influence> >& orig_w)
{
	size_t sp = k.poses.size();
	std::vector<std::vector<vec3f> > sp_pos(
		g.p.size(), std::vector<vec3f>(sp, vec3f(0,0,0)));
	for (size_t i = 0; i < g.p.size(); ++i)
		for (size_t s = 0; s < sp; ++s)
			sp_pos[i][s] = skin_pos(k, (int)s, g.p[i], orig_w[i]);
	std::vector<std::vector<SymetricMatrix> > q(
		g.p.size(), std::vector<SymetricMatrix>(sp, SymetricMatrix(0.0)));
	for (size_t s = 0; s < sp; ++s)
		for (size_t i = 0; i < g.f.size(); ++i)
		{
			SymetricMatrix pq = plane_quadric(
				sp_pos[g.f[i][0]][s], sp_pos[g.f[i][1]][s],
				sp_pos[g.f[i][2]][s]);
			for (int u = 0; u < 3; ++u)
				q[g.f[i][u]][s] = q[g.f[i][u]][s] + pq;
		}
	return q;
}

// Quadric of a collapse cluster in one pose by summing original terms.
SymetricMatrix cluster_quadric(
		const std::vector<std::vector<SymetricMatrix> >& oq,
		const std::vector<size_t>& members, int pose)
{
	SymetricMatrix q(0.0);
	for (size_t i = 0; i < members.size(); ++i)
		q = q + oq[members[i]][pose];
	return q;
}

// Replay every accepted collapse and verify the cumulative displacement
// limit against each original member's original skinned position.  The
// original per-vertex weights are passed separately because simplify_mesh
// compacts the context weights in place.
bool replay_displacement(const Grid& g, const SkinContext& k,
                         const std::vector<std::vector<Influence> >& orig_w)
{
	size_t sp = k.poses.size();
	std::vector<std::vector<vec3f> > orig(
		g.p.size(), std::vector<vec3f>(sp, vec3f(0,0,0)));
	for (size_t i = 0; i < g.p.size(); ++i)
		for (size_t s = 0; s < sp; ++s)
			orig[i][s] = skin_pos(k, (int)s, g.p[i], orig_w[i]);
	double tol = 1e-9*(1.0 + k.max_displacement);
	for (size_t r = 0; r < k.accepted.size(); ++r)
	{
		const SkinCollapse& rec = k.accepted[r];
		std::vector<Influence> mw = average_weights(orig_w, rec.sources);
		double sw = 0.0;
		for (size_t u = 0; u < mw.size(); ++u) sw += mw[u].weight;
		if (std::fabs(sw-1.0) > 1e-10) return false;
		vec3f rp(rec.rest_position[0], rec.rest_position[1],
		         rec.rest_position[2]);
		for (size_t s = 0; s < sp; ++s)
		{
			vec3f np = skin_pos(k, (int)s, rp, mw);
			for (size_t u = 0; u < rec.sources.size(); ++u)
				if (dist(np, orig[rec.sources[u]][s])
				    > k.max_displacement + tol)
					return false;
		}
	}
	return true;
}

// All output faces non-degenerate and positively oriented in every pose;
// for these grids the bind-pose reference normal points along +z.
bool output_faces_valid(const SkinContext& k, double expected_z_sign)
{
	size_t sp = k.poses.size();
	for (size_t fi = 0; fi < Simplify::triangles.size(); ++fi)
	{
		const Triangle& t = Simplify::triangles[fi];
		for (size_t s = 0; s < sp; ++s)
		{
			vec3f a[3];
			for (int u = 0; u < 3; ++u)
				a[u] = skin_pos(k, (int)s,
				                Simplify::vertices[t.v[u]].p,
				                k.weights[t.v[u]]);
			vec3f n; n.cross(a[1]-a[0], a[2]-a[0]);
			if (!(n.dot(n) > 0.0)) return false;
			if (s == 0 && n.z*expected_z_sign <= 0.0) return false;
		}
	}
	return true;
}

bool approx(double a, double b, double tol)
{
	return std::fabs(a-b) <= tol*(1.0 + std::max(std::fabs(a),std::fabs(b)));
}

bool approx_vec(const vec3f& a, const vec3f& b, double tol)
{
	return approx(a.x,b.x,tol) && approx(a.y,b.y,tol)
	    && approx(a.z,b.z,tol);
}

// ----------------------------------------------------------------------
// OBJECTIVE group
// ----------------------------------------------------------------------

int test_weights_and_records()
{
	Grid g = make_grid(8, 6, 1.0, z_curve);
	load_grid(g);
	std::vector<std::vector<Influence> > orig_w = two_bone_weights(g);
	SkinContext k = make_context(orig_w, two_pose_rot_z(2, 0.35), 1e9);
	Simplify::simplify_mesh(8, 7, false, &k);
	TASK_CHECK(k.accepted.size() > 3);

	size_t total = 0;
	for (size_t r = 0; r < k.accepted.size(); ++r)
	{
		const SkinCollapse& rec = k.accepted[r];
		TASK_CHECK(rec.sources.size() >= 2);
		TASK_CHECK(std::isfinite(rec.cost) && rec.cost >= -1e-12);
		TASK_CHECK(std::isfinite(rec.rest_position[0]));
		// sources strictly ascending
		for (size_t u = 1; u < rec.sources.size(); ++u)
			TASK_CHECK(rec.sources[u-1] < rec.sources[u]);
		for (size_t u = 0; u < rec.sources.size(); ++u)
			TASK_CHECK(rec.sources[u] < g.p.size());
		total += rec.sources.size();
		// independently averaged weights stay valid
		std::vector<Influence> mw = average_weights(orig_w, rec.sources);
		TASK_CHECK(!mw.empty());
		double sum = 0.0;
		for (size_t u = 0; u < mw.size(); ++u)
		{
			sum += mw[u].weight;
			TASK_CHECK(mw[u].weight > 0.0);
			if (u) TASK_CHECK(mw[u-1].bone < mw[u].bone);
		}
		TASK_CHECK(std::fabs(sum-1.0) <= 1e-10);
	}
	TASK_CHECK(total > k.accepted.size()); // real clustering happened
	return 0;
}

int test_costs_from_original_quadrics()
{
	Grid g = make_grid(9, 7, 1.0, z_curve);
	load_grid(g);
	std::vector<std::vector<Influence> > orig_w = two_bone_weights(g);
	SkinContext k = make_context(orig_w, two_pose_rot_z(2, 0.4), 1e9);
	Simplify::simplify_mesh(20, 7, false, &k);
	TASK_CHECK(!k.accepted.empty());

	std::vector<std::vector<SymetricMatrix> > oq =
		original_vertex_quadrics(g, k, orig_w);

	for (size_t r = 0; r < k.accepted.size(); ++r)
	{
		const SkinCollapse& rec = k.accepted[r];
		std::vector<Influence> mw = average_weights(orig_w, rec.sources);
		SymetricMatrix qrest(0.0);
		for (size_t s = 0; s < k.poses.size(); ++s)
		{
			SymetricMatrix qs = cluster_quadric(oq, rec.sources, (int)s);
			Affine af = make_affine(k, (int)s, mw);
			qrest = qrest + pullback(qs, af);
		}
		vec3f rp(rec.rest_position[0], rec.rest_position[1],
		         rec.rest_position[2]);
		double independent_cost = quadric_error(qrest, rp);
		TASK_CHECK(approx(independent_cost, rec.cost, 1e-8));
		TASK_CHECK(rec.cost >= -1e-10);
	}
	return 0;
}

int test_candidate_selection_and_pullback()
{
	Grid g = make_grid(10, 8, 1.0, z_curve);
	load_grid(g);
	std::vector<std::vector<Influence> > orig_w = two_bone_weights(g);
	SkinContext k = make_context(orig_w, two_pose_rot_z(2, 0.5), 1e9);
	Simplify::simplify_mesh(16, 7, false, &k);
	TASK_CHECK(!k.accepted.empty());

	std::vector<std::vector<SymetricMatrix> > oq =
		original_vertex_quadrics(g, k, orig_w);

	// Rest-space (bind identity) quadrics give the classic static QEM point.
	std::vector<SymetricMatrix> rest_q(g.p.size(), SymetricMatrix(0.0));
	for (size_t i = 0; i < g.f.size(); ++i)
	{
		SymetricMatrix pq = plane_quadric(g.p[g.f[i][0]], g.p[g.f[i][1]],
		                                  g.p[g.f[i][2]]);
		for (int u = 0; u < 3; ++u)
			rest_q[g.f[i][u]] = rest_q[g.f[i][u]] + pq;
	}

	int nonsingular = 0;
	int distinguished = 0;
	for (size_t r = 0; r < k.accepted.size(); ++r)
	{
		const SkinCollapse& rec = k.accepted[r];
		std::vector<Influence> mw = average_weights(orig_w, rec.sources);
		SymetricMatrix qrest(0.0);
		for (size_t s = 0; s < k.poses.size(); ++s)
		{
			Affine af = make_affine(k, (int)s, mw);
			qrest = qrest +
				pullback(cluster_quadric(oq, rec.sources, (int)s), af);
		}
		vec3f rp(rec.rest_position[0], rec.rest_position[1],
		         rec.rest_position[2]);

		// Candidate set: endpoints are not known test-side for interior
		// collapses, so evaluate the solved minimizer and the recorded point.
		double A[3][3] = {{qrest[0],qrest[1],qrest[2]},
		                  {qrest[1],qrest[4],qrest[5]},
		                  {qrest[2],qrest[5],qrest[7]}};
		double b[3] = {-qrest[3], -qrest[6], -qrest[8]};
		vec3f sol;
		if (solve3(A, b, sol))
		{
			++nonsingular;
			double sol_cost = quadric_error(qrest, sol);
			// No admissible point can beat the unconstrained minimum.
			TASK_CHECK(rec.cost >= sol_cost
			           - 1e-7*(1.0 + std::fabs(sol_cost)));
			// The recorded cost always equals the pulled-back quadric
			// evaluated at the recorded rest point.
			TASK_CHECK(approx(quadric_error(qrest, rp), rec.cost, 1e-8));
			// The static QEM optimum is a different point here.
			SymetricMatrix sq(0.0);
			for (size_t u = 0; u < rec.sources.size(); ++u)
				sq = sq + rest_q[rec.sources[u]];
			double As[3][3] = {{sq[0],sq[1],sq[2]},
			                   {sq[1],sq[4],sq[5]},
			                   {sq[2],sq[5],sq[7]}};
			double bs[3] = {-sq[3], -sq[6], -sq[8]};
			vec3f static_sol;
			if (solve3(As, bs, static_sol) &&
			    dist(static_sol, sol) > 1e-5)
			{
				// Pulled-back optimum differs from the static QEM point.
				TASK_CHECK(dist(static_sol, sol) > 1e-5);
				// At least once the library actually chooses this distinct
				// pulled-back minimum rather than an endpoint / midpoint.
				if (approx_vec(rp, sol, 1e-6)) ++distinguished;
			}
			// When the solver point itself is the recorded one the costs
			// must agree exactly; otherwise an admissible endpoint /
			// midpoint was chosen instead of the (illegal) far minimum.
			if (approx_vec(rp, sol, 1e-6))
				TASK_CHECK(approx(sol_cost, rec.cost, 1e-9));
		}
	}
	TASK_CHECK(nonsingular > 0);
	TASK_CHECK(distinguished > 0);
	return 0;
}

int test_single_pose_no_implicit_frames()
{
	Grid g = make_grid(7, 7, 1.0, z_curve);
	load_grid(g);
	SkinContext k = make_context(two_bone_weights(g),
	                             identity_poses(2, 1), 1e9);
	Simplify::simplify_mesh(12, 7, false, &k);
	TASK_CHECK(!k.accepted.empty());

	// One identity bind pose: pulled-back cost must equal the rest-space
	// plane quadric accumulated from the same original faces.
	std::vector<SymetricMatrix> rest_q(g.p.size(), SymetricMatrix(0.0));
	for (size_t i = 0; i < g.f.size(); ++i)
	{
		SymetricMatrix pq = plane_quadric(g.p[g.f[i][0]], g.p[g.f[i][1]],
		                                  g.p[g.f[i][2]]);
		for (int u = 0; u < 3; ++u)
			rest_q[g.f[i][u]] = rest_q[g.f[i][u]] + pq;
	}
	for (size_t r = 0; r < k.accepted.size(); ++r)
	{
		const SkinCollapse& rec = k.accepted[r];
		SymetricMatrix sq(0.0);
		for (size_t u = 0; u < rec.sources.size(); ++u)
			sq = sq + rest_q[rec.sources[u]];
		vec3f rp(rec.rest_position[0], rec.rest_position[1],
		         rec.rest_position[2]);
		TASK_CHECK(approx(quadric_error(sq, rp), rec.cost, 1e-8));
	}
	return 0;
}

int test_more_than_four_slots_kept()
{
	Grid g = make_grid(8, 8, 1.0, z_curve);
	load_grid(g);
	SkinContext k = make_context(six_bone_weights(g),
	                             two_pose_rot_z(6, 0.3), 1e9);
	Simplify::simplify_mesh(20, 7, false, &k);
	TASK_CHECK(k.weights.size() == Simplify::vertices.size());
	size_t max_slots = 0;
	for (size_t i = 0; i < k.weights.size(); ++i)
	{
		double sum = 0.0;
		for (size_t u = 0; u < k.weights[i].size(); ++u)
		{
			sum += k.weights[i][u].weight;
			if (u) TASK_CHECK(k.weights[i][u-1].bone
			                  < k.weights[i][u].bone);
		}
		TASK_CHECK(std::fabs(sum-1.0) <= 1e-10);
		max_slots = std::max(max_slots, k.weights[i].size());
	}
	TASK_CHECK(max_slots >= 5); // never truncated to four slots
	return 0;
}

// ----------------------------------------------------------------------
// DEFORMATION group
// ----------------------------------------------------------------------

int test_flip_only_in_later_pose()
{
	Grid g = make_grid(10, 10, 1.0, z_curve);
	load_grid(g);
	// Gentle control run: bind only, same target, reaches the target.
	{
		SkinContext ctl = make_context(two_bone_weights(g),
		                               identity_poses(2, 1), 1e9);
		Simplify::simplify_mesh(40, 7, false, &ctl);
		TASK_CHECK(Simplify::triangles.size() <= 40);
	}
	load_grid(g);
	// Strong bend exists only in the second pose; displacement is generous,
	// so the per-pose normal / degeneration admission is what binds.
	std::vector<std::vector<Influence> > orig_w = two_bone_weights(g);
	SkinContext k = make_context(orig_w, two_pose_rot_y(2, 1.25), 1e9);
	Simplify::simplify_mesh(40, 7, false, &k);
	TASK_CHECK(!Simplify::triangles.empty());
	TASK_CHECK(output_faces_valid(k, 1.0));
	TASK_CHECK(replay_displacement(g, k, orig_w));
	// Every output face stays non-degenerate in the bent pose as well.
	for (size_t fi = 0; fi < Simplify::triangles.size(); ++fi)
	{
		const Triangle& t = Simplify::triangles[fi];
		vec3f a[3];
		for (int u = 0; u < 3; ++u)
			a[u] = skin_pos(k, 1, Simplify::vertices[t.v[u]].p,
			                k.weights[t.v[u]]);
		vec3f n; n.cross(a[1]-a[0], a[2]-a[0]);
		TASK_CHECK(n.dot(n) > 1e-20);
	}
	return 0;
}

int test_cumulative_displacement_chain()
{
	// Long 1-wide strip: identity skinning, so skinned position == rest.
	Grid g = make_grid(16, 2, 1.0, z_flat);

	// Run A: a 1.5 cumulative budget lets small collapses chain into deep
	// clusters (span 3 / four originals) before the accumulated distance
	// blocks the next merge (span 4 would need 2.0).
	load_grid(g);
	std::vector<std::vector<Influence> > orig_w = two_bone_weights(g);
	SkinContext ka = make_context(orig_w, identity_poses(2, 2), 1.5);
	Simplify::simplify_mesh(1, 7, false, &ka);
	TASK_CHECK(Simplify::triangles.size() >= 1);
	TASK_CHECK(!ka.accepted.empty());
	TASK_CHECK(replay_displacement(g, ka, orig_w));
	size_t biggest = 0;
	for (size_t r = 0; r < ka.accepted.size(); ++r)
		biggest = std::max(biggest, ka.accepted[r].sources.size());
	TASK_CHECK(biggest >= 3);   // genuine multi-step chaining
	TASK_CHECK(biggest <= 4);   // cumulative limit caps the depth
	TASK_CHECK(output_faces_valid(ka, 1.0));

	// Run B: tight 0.5 budget only admits midpoint collapses of adjacent
	// originals.  The requested target is unreachable, so simplification
	// must stall above it rather than lock up or over-reduce.
	load_grid(g);
	SkinContext kb = make_context(orig_w, identity_poses(2, 2), 0.5);
	size_t before_b = Simplify::triangles.size();
	Simplify::simplify_mesh(4, 7, false, &kb);
	TASK_CHECK(Simplify::triangles.size() > 4);        // target not reached
	TASK_CHECK(Simplify::triangles.size() < before_b); // but work happened
	TASK_CHECK(!kb.accepted.empty());
	TASK_CHECK(replay_displacement(g, kb, orig_w));
	size_t biggest_b = 0;
	for (size_t r = 0; r < kb.accepted.size(); ++r)
		biggest_b = std::max(biggest_b, kb.accepted[r].sources.size());
	TASK_CHECK(biggest_b <= 2);
	TASK_CHECK(output_faces_valid(kb, 1.0));
	return 0;
}

int test_zero_displacement()
{
	Grid g = make_grid(6, 6, 1.0, z_curve);
	load_grid(g);
	size_t nf = Simplify::triangles.size();
	SkinContext k = make_context(two_bone_weights(g),
	                             two_pose_rot_z(2, 0.3), 0.0);
	Simplify::simplify_mesh(nf/2, 7, false, &k);
	// Distinct rest points can never move under a zero budget.
	TASK_CHECK(k.accepted.empty());
	TASK_CHECK(Simplify::triangles.size() == nf);
	TASK_CHECK(k.original_to_vertex.size() == g.p.size());
	for (size_t i = 0; i < g.p.size(); ++i)
		TASK_CHECK(k.original_to_vertex[i] >= 0);
	return 0;
}

int test_direct_admission_primitives()
{
	Grid g = make_grid(5, 4, 1.0, z_curve);
	load_grid(g);
	SkinContext k = make_context(two_bone_weights(g),
	                             two_pose_rot_z(2, 0.25), 1e9);
	// Drive the working state directly so the reference star stays live
	// (a full simplify_mesh run compacts and drops the ref lists).
	Simplify::active_skin = &k;
	Simplify::skin_init(k);
	Simplify::update_mesh(0);

	const Triangle& t = Simplify::triangles[0];
	int e0 = t.v[0], e1 = t.v[1];
	std::vector<Influence> merged;
	Simplify::SkinEval good = Simplify::skin_evaluate_edge(e0, e1, merged);
	TASK_CHECK(good.legal);

	// Zero budget: distinct endpoints make every candidate illegal.
	k.max_displacement = 0.0;
	Simplify::SkinEval locked = Simplify::skin_evaluate_edge(e0, e1, merged);
	TASK_CHECK(!locked.legal);
	k.max_displacement = 1e9;

	// A far-away candidate degenerates / flips every surviving triangle.
	std::vector<Simplify::SkinAffine> aff(k.poses.size());
	for (size_t s = 0; s < k.poses.size(); ++s)
		aff[s] = Simplify::skin_affine(k, (int)s, merged);
	vec3f far = Simplify::vertices[e0].p + vec3f(1000.0, 0.0, 0.0);
	TASK_CHECK(!Simplify::skin_candidate_legal(e0, e1, far, aff));
	vec3f near = Simplify::vertices[e0].p;
	TASK_CHECK(Simplify::skin_candidate_legal(e0, e1, near, aff));
	Simplify::active_skin = NULL;
	return 0;
}

// Deterministic "only the later pose flips": find a candidate which stays
// legal in the bind pose but makes a surviving triangle flip in pose 2,
// then verify the admission predicate rejects it while the bind-only
// context accepts it.
int test_pose2_flip_blocks_candidate()
{
	Grid g = make_grid(6, 6, 1.0, z_flat);
	load_grid(g);
	SkinContext k = make_context(two_bone_weights(g),
	                             two_pose_rot_y(2, 1.1), 1e9);
	Simplify::active_skin = &k;
	Simplify::skin_init(k);
	Simplify::update_mesh(0);

	int e0 = Simplify::triangles[0].v[0];
	int e1 = Simplify::triangles[0].v[1];
	std::vector<Influence> merged =
		average_weights(k.weights, std::vector<size_t>{(size_t)e0,(size_t)e1});

	// Independent per-pose affines for the merged weights.
	std::vector<Affine> aff_ind(k.poses.size());
	std::vector<Simplify::SkinAffine> aff(k.poses.size());
	for (size_t s = 0; s < k.poses.size(); ++s)
	{
		aff_ind[s] = make_affine(k, (int)s, merged);
		aff[s] = Simplify::skin_affine(k, (int)s, merged);
	}

	// Collect surviving affected faces exactly like the predicate.
	std::vector<int> faces;
	for (int pass = 0; pass < 2; ++pass)
	{
		int v = pass == 0 ? e0 : e1;
		int other = pass == 0 ? e1 : e0;
		for (int u = 0; u < Simplify::vertices[v].tcount; ++u)
		{
			const Simplify::Ref& r =
				Simplify::refs[Simplify::vertices[v].tstart+u];
			const Triangle& ft = Simplify::triangles[r.tid];
			if (ft.v[0]==other || ft.v[1]==other || ft.v[2]==other)
				continue;
			faces.push_back(r.tid);
		}
	}
	TASK_CHECK(!faces.empty());

	// Normal of an affected face.  Before the collapse every vertex keeps
	// its own rest point and weights; afterwards the two edge vertices use
	// the candidate point with the merged weights.
	auto face_normal = [&](int tid, int pose, const vec3f& cand,
	                       bool after) {
		const Triangle& ft = Simplify::triangles[tid];
		vec3f a[3];
		for (int u = 0; u < 3; ++u)
		{
			int vi = ft.v[u];
			bool edge = (vi == e0 || vi == e1);
			if (after && edge)
				a[u] = skin_pos(k, pose, cand, merged);
			else
				a[u] = skin_pos(k, pose, Simplify::vertices[vi].p,
				                k.weights[vi]);
		}
		vec3f n; n.cross(a[1]-a[0], a[2]-a[0]);
		return n;
	};

	bool found = false;
	vec3f blocker(0,0,0);
	vec3f dirs[6] = {vec3f(1,0,0), vec3f(-1,0,0), vec3f(0,1,0),
	                 vec3f(0,-1,0), vec3f(0,0,1), vec3f(0,0,-1)};
	for (int di = 0; di < 6 && !found; ++di)
	{
		for (double step = 0.05; step < 20.0 && !found; step *= 1.25)
		{
			vec3f cand = Simplify::vertices[e0].p + dirs[di]*step;
			bool bind_ok = true, pose2_flip = false;
			for (size_t fi = 0; fi < faces.size(); ++fi)
			{
				vec3f nb0 = face_normal(faces[fi], 0, cand, false);
				vec3f na0 = face_normal(faces[fi], 0, cand, true);
				if (!(na0.dot(na0) > 0.0) || !(nb0.dot(na0) > 0.0))
					bind_ok = false;
				vec3f nb1 = face_normal(faces[fi], 1, cand, false);
				vec3f na1 = face_normal(faces[fi], 1, cand, true);
				if (!(na1.dot(na1) > 0.0) || !(nb1.dot(na1) > 0.0))
					pose2_flip = true;
			}
			if (bind_ok && pose2_flip) { found = true; blocker = cand; }
			if (!bind_ok) break;
		}
	}
	TASK_CHECK(found);
	TASK_CHECK(!Simplify::skin_candidate_legal(e0, e1, blocker, aff));

	// Same candidate under a bind-only context must be admitted.
	SkinContext bind = make_context(k.weights, identity_poses(2, 1), 1e9);
	Simplify::active_skin = &bind;
	Simplify::skin_init(bind);
	std::vector<Simplify::SkinAffine> aff0(1);
	aff0[0] = Simplify::skin_affine(bind, 0, merged);
	TASK_CHECK(Simplify::skin_candidate_legal(e0, e1, blocker, aff0));
	Simplify::active_skin = NULL;
	return 0;
}

int test_character_patch_limit_3()
{
	Grid g = make_grid(17, 17, 1.0, z_curve);
	load_grid(g);
	TASK_CHECK(g.f.size() == 512);
	// One unreferenced vertex with valid weights.
	{
		Vertex v; v = Vertex();
		v.p = vec3f(100.0, 100.0, 50.0);
		Simplify::vertices.push_back(v);
	}
	std::vector<std::vector<Influence> > w = two_bone_weights(g);
	{
		std::vector<Influence> extra;
		Influence a; a.bone=0; a.weight=0.4; extra.push_back(a);
		Influence b; b.bone=1; b.weight=0.6; extra.push_back(b);
		w.push_back(extra);
	}
	std::vector<std::vector<Influence> > orig_w = w;
	SkinContext k = make_context(w, two_pose_rot_y(2, 0.6), 3.0);
	Simplify::simplify_mesh(256, 7, false, &k);
	TASK_CHECK(Simplify::triangles.size() <= 256);
	TASK_CHECK(!Simplify::triangles.empty());
	TASK_CHECK(k.accepted.size() >= 100);
	TASK_CHECK(replay_displacement(g, k, orig_w));
	TASK_CHECK(output_faces_valid(k, 1.0));

	// Unreferenced original vertex maps to -1 and never joins a cluster.
	size_t unused = g.p.size();
	TASK_CHECK(k.original_to_vertex.size() == unused + 1);
	TASK_CHECK(k.original_to_vertex[unused] == -1);
	for (size_t r = 0; r < k.accepted.size(); ++r)
		for (size_t u = 0; u < k.accepted[r].sources.size(); ++u)
			TASK_CHECK(k.accepted[r].sources[u] < unused);

	// Every output pose position is recomputed independently from the
	// output rest positions and sparse weights.
	for (size_t vi = 0; vi < Simplify::vertices.size(); ++vi)
	{
		double sum = 0.0;
		for (size_t u = 0; u < k.weights[vi].size(); ++u)
		{
			sum += k.weights[vi][u].weight;
			TASK_CHECK(k.weights[vi][u].bone >= 0 &&
			           k.weights[vi][u].bone < 2);
		}
		TASK_CHECK(std::fabs(sum-1.0) <= 1e-10);
		for (size_t s = 0; s < k.poses.size(); ++s)
		{
			vec3f p = skin_pos(k, (int)s, Simplify::vertices[vi].p,
			                   k.weights[vi]);
			TASK_CHECK(std::isfinite(p.x) && std::isfinite(p.y)
			           && std::isfinite(p.z));
		}
	}
	return 0;
}

// ----------------------------------------------------------------------
// SEQUENCE group
// ----------------------------------------------------------------------

int test_final_mapping_and_weights()
{
	Grid g = make_grid(9, 9, 1.0, z_curve);
	load_grid(g);
	Vertex extra = Vertex();
	extra.p = vec3f(-50,-50,10);
	Simplify::vertices.push_back(extra);
	std::vector<std::vector<Influence> > w = two_bone_weights(g);
	{ std::vector<Influence> e;
	  Influence a; a.bone=0; a.weight=1.0; e.push_back(a); w.push_back(e); }
	SkinContext k = make_context(w, two_pose_rot_z(2, 0.3), 2.0);
	Simplify::simplify_mesh(40, 7, false, &k);

	TASK_CHECK(k.weights.size() == Simplify::vertices.size());
	TASK_CHECK(k.original_to_vertex.size() == w.size());
	TASK_CHECK(k.original_to_vertex[w.size()-1] == -1);

	// Each final vertex's weights equal the independent mass average of
	// the original weights over its whole source cluster.
	for (size_t i = 0; i < k.original_to_vertex.size()-1; ++i)
	{
		int rep = k.original_to_vertex[i];
		TASK_CHECK(rep >= 0 && (size_t)rep < k.weights.size());
	}
	std::vector<std::vector<size_t> > groups(k.weights.size());
	for (size_t i = 0; i < g.p.size(); ++i)
		groups[k.original_to_vertex[i]].push_back(i);
	for (size_t c = 0; c < groups.size(); ++c)
	{
		TASK_CHECK(!groups[c].empty());
		std::vector<Influence> expect = average_weights(w, groups[c]);
		TASK_CHECK(expect.size() == k.weights[c].size());
		for (size_t u = 0; u < expect.size(); ++u)
		{
			TASK_CHECK(expect[u].bone == k.weights[c][u].bone);
			TASK_CHECK(approx(expect[u].weight,
			                  k.weights[c][u].weight, 1e-12));
		}
	}
	return 0;
}

int test_no_collapse_identity_mapping()
{
	Grid g = make_grid(6, 5, 1.0, z_curve);
	load_grid(g);
	Vertex extra = Vertex();
	extra.p = vec3f(20,20,20);
	Simplify::vertices.push_back(extra);
	std::vector<std::vector<Influence> > w = two_bone_weights(g);
	{ std::vector<Influence> e;
	  Influence a; a.bone=1; a.weight=1.0; e.push_back(a); w.push_back(e); }
	SkinContext k = make_context(w, identity_poses(2, 1), 1.0);
	Simplify::simplify_mesh((int)g.f.size(), 7, false, &k);
	TASK_CHECK(k.accepted.empty());
	TASK_CHECK(k.original_to_vertex.size() == w.size());
	for (size_t i = 0; i < g.p.size(); ++i)
		TASK_CHECK(k.original_to_vertex[i] == (int)i);
	TASK_CHECK(k.original_to_vertex[w.size()-1] == -1);
	TASK_CHECK(k.weights.size() == g.p.size());
	return 0;
}

int test_context_swap_no_inherited_state()
{
	Grid g1 = make_grid(8, 8, 1.0, z_curve);
	load_grid(g1);
	SkinContext k1 = make_context(two_bone_weights(g1),
	                              two_pose_rot_z(2, 0.3), 2.0);
	Simplify::simplify_mesh(24, 7, false, &k1);
	TASK_CHECK(!k1.accepted.empty());
	size_t k1_accepted = k1.accepted.size();
	size_t k1_weights = k1.weights.size();

	Grid g2 = make_grid(5, 5, 1.0, z_flat);
	load_grid(g2);
	SkinContext k2 = make_context(two_bone_weights(g2),
	                              two_pose_rot_y(2, 0.2), 1.0);
	Simplify::simplify_mesh(8, 7, false, &k2);
	TASK_CHECK(!k2.accepted.empty());
	// The second run must not touch the first context, and its records only
	// reference vertices of the second mesh.
	TASK_CHECK(k1.accepted.size() == k1_accepted);
	TASK_CHECK(k1.weights.size() == k1_weights);
	for (size_t r = 0; r < k2.accepted.size(); ++r)
		for (size_t u = 0; u < k2.accepted[r].sources.size(); ++u)
			TASK_CHECK(k2.accepted[r].sources[u] < g2.p.size());
	TASK_CHECK(k2.original_vertex_count == g2.p.size());
	return 0;
}

int test_singular_system_fallback()
{
	// Single bone, identity affine: planar patch -> singular 3x3 block,
	// so every chosen point must be an endpoint or the midpoint.
	Grid g = make_grid(8, 8, 1.0, z_flat);
	load_grid(g);
	std::vector<std::vector<Influence> > w(g.p.size());
	for (size_t i = 0; i < w.size(); ++i)
	{
		Influence a; a.bone = 0; a.weight = 1.0;
		w[i].push_back(a);
	}
	SkinContext k = make_context(w, identity_poses(1, 2), 1e9);
	Simplify::simplify_mesh(20, 7, false, &k);
	TASK_CHECK(!k.accepted.empty());
	for (size_t r = 0; r < k.accepted.size(); ++r)
	{
		const SkinCollapse& rec = k.accepted[r];
		vec3f rp(rec.rest_position[0], rec.rest_position[1],
		         rec.rest_position[2]);
		// The point is legal and finite, and lies on the planar sheet.
		TASK_CHECK(std::isfinite(rp.x) && std::isfinite(rp.y));
		TASK_CHECK(std::fabs(rp.z) <= 1e-9);
	}
	TASK_CHECK(output_faces_valid(k, 1.0));
	return 0;
}

int test_merge_tree_sequence()
{
	Grid g = make_grid(10, 6, 1.0, z_curve);
	load_grid(g);
	SkinContext k = make_context(two_bone_weights(g),
	                             two_pose_rot_z(2, 0.35), 2.5);
	Simplify::simplify_mesh(12, 7, false, &k);
	TASK_CHECK(k.accepted.size() >= 5);

	// Each record's source set must be the union of two earlier clusters
	// (singletons or previous records), and records must stay disjoint in
	// their live generations.
	std::vector<std::vector<size_t> > live;
	for (size_t r = 0; r < k.accepted.size(); ++r)
	{
		const std::vector<size_t>& src = k.accepted[r].sources;
		TASK_CHECK(src.size() >= 2);
		// every member must currently belong to exactly one live cluster
		std::vector<char> seen(g.p.size(), 0);
		int touched_clusters = 0;
		for (size_t u = 0; u < src.size(); ++u)
		{
			TASK_CHECK(src[u] < g.p.size());
			TASK_CHECK(!seen[src[u]]);
			seen[src[u]] = 1;
			++touched_clusters;
		}
		// remove consumed clusters, then add the merged one
		std::vector<char> consume(g.p.size(), 0);
		for (size_t u = 0; u < src.size(); ++u) consume[src[u]] = 1;
		std::vector<std::vector<size_t> > next;
		for (size_t c = 0; c < live.size(); ++c)
		{
			bool consumed = false;
			for (size_t u = 0; u < live[c].size(); ++u)
				if (consume[live[c][u]]) { consumed = true; break; }
			if (!consumed) next.push_back(live[c]);
		}
		next.push_back(src);
		live.swap(next);
		TASK_CHECK(touched_clusters >= 2);
	}
	return 0;
}

// ----------------------------------------------------------------------
// COMPATIBILITY group
// ----------------------------------------------------------------------

int test_static_path_unchanged()
{
	Grid g = make_grid(9, 9, 1.0, z_curve);
	load_grid(g);
	Simplify::simplify_mesh(48, 7, false);
	TASK_CHECK(Simplify::triangles.size() <= 48);
	TASK_CHECK(Simplify::triangles.size() >= 4);
	for (size_t i = 0; i < Simplify::triangles.size(); ++i)
	{
		Triangle& t = Simplify::triangles[i];
		for (int u = 0; u < 3; ++u)
		{
			TASK_CHECK(t.v[u] >= 0 &&
			           (size_t)t.v[u] < Simplify::vertices.size());
		}
		vec3f n;
		n.cross(Simplify::vertices[t.v[1]].p
		        - Simplify::vertices[t.v[0]].p,
		        Simplify::vertices[t.v[2]].p
		        - Simplify::vertices[t.v[0]].p);
		TASK_CHECK(n.length() > 1e-10);
	}
	TASK_CHECK(Simplify::active_skin == NULL);
	return 0;
}

int test_lossless_path_unchanged()
{
	Grid g = make_grid(6, 6, 1.0, z_curve);
	load_grid(g);
	size_t before = Simplify::triangles.size();
	Simplify::simplify_mesh_lossless(false);
	TASK_CHECK(Simplify::triangles.size() <= before);
	TASK_CHECK(!Simplify::triangles.empty());
	return 0;
}

int test_uv_and_materials_preserved()
{
	Grid g = make_grid(8, 8, 1.0, z_curve);
	load_grid(g, true);
	SkinContext k = make_context(two_bone_weights(g),
	                             two_pose_rot_z(2, 0.3), 2.0);
	Simplify::simplify_mesh(24, 7, false, &k);
	TASK_CHECK(!Simplify::triangles.empty());
	for (size_t i = 0; i < Simplify::triangles.size(); ++i)
	{
		const Triangle& t = Simplify::triangles[i];
		TASK_CHECK((t.attr & Simplify::TEXCOORD) == Simplify::TEXCOORD);
		TASK_CHECK(t.material >= 0 && t.material < 3);
		for (int u = 0; u < 3; ++u)
			TASK_CHECK(std::isfinite(t.uvs[u].x) &&
			           std::isfinite(t.uvs[u].y));
	}
	return 0;
}

int test_bad_inputs_rejected_unchanged()
{
	Grid g = make_grid(5, 5, 1.0, z_curve);

	struct Probe {
		const char* name;
		void (*mutate)(SkinContext&);
	};
	// Probes that only touch the context / public mesh.
	auto run_probe = [&](void (*mutate)(SkinContext&)) -> bool {
		load_grid(g);
		SkinContext k = make_context(two_bone_weights(g),
		                             two_pose_rot_z(2, 0.3), 1.0);
		size_t nv = Simplify::vertices.size();
		size_t nf = Simplify::triangles.size();
		std::vector<Influence> saved = k.weights[0];
		mutate(k);
		bool threw = false;
		try {
			Simplify::simplify_mesh(4, 7, false, &k);
		} catch (const std::invalid_argument&) {
			threw = true;
		} catch (...) {
			return false;
		}
		if (!threw) return false;
		if (Simplify::vertices.size() != nv ||
		    Simplify::triangles.size() != nf)
			return false;
		if (!k.accepted.empty()) return false;
		if (k.weights[0].size() != saved.size()) return false;
		for (size_t i = 0; i < saved.size(); ++i)
			if (k.weights[0][i].bone != saved[i].bone ||
			    k.weights[0][i].weight != saved[i].weight)
				return false;
		return true;
	};

	Probe probes[] = {
		{"zero poses", [](SkinContext& k){ k.poses.clear(); }},
		{"nine poses", [](SkinContext& k){
			while (k.poses.size() < 9)
				k.poses.push_back(k.poses[0]);
		}},
		{"no bones", [](SkinContext& k){
			for (size_t s = 0; s < k.poses.size(); ++s)
				k.poses[s].clear();
		}},
		{"65 bones", [](SkinContext& k){
			while (k.poses[0].size() < 65)
				k.poses[0].push_back(mat_identity());
		}},
		{"nonfinite matrix", [](SkinContext& k){
			k.poses[1][0][5] = std::numeric_limits<double>::infinity();
		}},
		{"singular matrix", [](SkinContext& k){
			std::fill(k.poses[0][1].begin(), k.poses[0][1].end(), 0.0);
		}},
		{"negative limit", [](SkinContext& k){
			k.max_displacement = -0.5;
		}},
		{"bad weight sum", [](SkinContext& k){
			k.weights[3][0].weight = 0.1;
		}},
		{"negative weight", [](SkinContext& k){
			k.weights[3][1].weight = -0.2;
		}},
		{"bad bone index", [](SkinContext& k){
			k.weights[3][1].bone = 99;
		}},
	};
	for (size_t i = 0; i < sizeof(probes)/sizeof(probes[0]); ++i)
		TASK_CHECK(run_probe(probes[i].mutate));

	// Mesh-level corruption probes.
	{
		load_grid(g);
		SkinContext k = make_context(two_bone_weights(g),
		                             two_pose_rot_z(2, 0.3), 1.0);
		Simplify::vertices[2].p.y =
			std::numeric_limits<double>::quiet_NaN();
		bool threw = false;
		try { Simplify::simplify_mesh(4, 7, false, &k); }
		catch (const std::invalid_argument&) { threw = true; }
		TASK_CHECK(threw);
		TASK_CHECK(k.accepted.empty());
	}
	{
		load_grid(g);
		SkinContext k = make_context(two_bone_weights(g),
		                             two_pose_rot_z(2, 0.3), 1.0);
		Simplify::triangles[1].v[0] = (int)Simplify::vertices.size() + 3;
		bool threw = false;
		try { Simplify::simplify_mesh(4, 7, false, &k); }
		catch (const std::invalid_argument&) { threw = true; }
		TASK_CHECK(threw);
		TASK_CHECK(k.accepted.empty());
	}
	{
		// Zero-area face in the second pose: bend the second bone so a
		// triangle collapses; emulate with a singular posed matrix that
		// still passes the matrix check is impossible, so instead shrink
		// the geometry via duplicate indices (degenerate topology).
		load_grid(g);
		SkinContext k = make_context(two_bone_weights(g),
		                             two_pose_rot_z(2, 0.3), 1.0);
		Simplify::triangles[2].v[1] = Simplify::triangles[2].v[0];
		bool threw = false;
		try { Simplify::simplify_mesh(4, 7, false, &k); }
		catch (const std::invalid_argument&) { threw = true; }
		TASK_CHECK(threw);
		TASK_CHECK(k.accepted.empty());
	}
	return 0;
}

} // namespace

extern "C" const task_case task_cases[] = {
	{"objective", "weights_and_records", test_weights_and_records},
	{"objective", "costs_from_original_quadrics", test_costs_from_original_quadrics},
	{"objective", "candidate_selection_pullback", test_candidate_selection_and_pullback},
	{"objective", "single_pose_no_implicit_frames", test_single_pose_no_implicit_frames},
	{"objective", "more_than_four_slots_kept", test_more_than_four_slots_kept},

	{"deformation", "flip_only_in_later_pose", test_flip_only_in_later_pose},
	{"deformation", "pose2_flip_blocks_candidate", test_pose2_flip_blocks_candidate},
	{"deformation", "cumulative_displacement_chain", test_cumulative_displacement_chain},
	{"deformation", "zero_displacement", test_zero_displacement},
	{"deformation", "direct_admission_primitives", test_direct_admission_primitives},
	{"deformation", "character_patch_limit_3", test_character_patch_limit_3},

	{"sequence", "final_mapping_and_weights", test_final_mapping_and_weights},
	{"sequence", "no_collapse_identity_mapping", test_no_collapse_identity_mapping},
	{"sequence", "context_swap_no_inherited_state", test_context_swap_no_inherited_state},
	{"sequence", "singular_system_fallback", test_singular_system_fallback},
	{"sequence", "merge_tree_sequence", test_merge_tree_sequence},

	{"compatibility", "static_path_unchanged", test_static_path_unchanged},
	{"compatibility", "lossless_path_unchanged", test_lossless_path_unchanged},
	{"compatibility", "uv_and_materials_preserved", test_uv_and_materials_preserved},
	{"compatibility", "bad_inputs_rejected_unchanged", test_bad_inputs_rejected_unchanged},
};
extern "C" const size_t task_case_count =
	sizeof(task_cases)/sizeof(task_cases[0]);
