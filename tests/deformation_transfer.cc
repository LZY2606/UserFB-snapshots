/*
tests/deformation_transfer.cc
Task tests for trimesh::DeformationTransfer.  No main() here; the
cases are registered through task_cases/task_case_count and run by
task_support/driver.c.

The triangle frames, per-face deformation gradients and the
constrained dense system for

    E = sum_corr A_target * weight *
        || sum_i x_i g_i^T - S_source P_target ||_F^2

are constructed independently here (straight from the documented
convention) and checked against the library on non-coplanar,
hetero-topology models.
*/

#include "task_support/check.h"

#include "DeformationTransfer.h"
#include "TriMesh.h"
#include "XForm.h"
#include <cmath>
#include <vector>
#include <stdexcept>

using namespace trimesh;

namespace {

typedef Vec<3,double> dvec3;
typedef DeformationTransfer::Correspondence Corr;

static dvec3 D(const point &p)
{
	return dvec3((double) p[0], (double) p[1], (double) p[2]);
}

static double dmax(double a, double b) { return a > b ? a : b; }

// ------------------------------------------------------------------
// Independent geometry: frames, deformation gradients, face data
// ------------------------------------------------------------------

// S per source face (three rows), from the fixed convention:
// F = [e1, e2, a/sqrt(|a|)], S = F_current F_rest^-1.
static void source_gradients(const TriMesh &rest,
			     const ::std::vector<point> &cur,
			     ::std::vector<dvec3> &S)
{
	size_t nf = rest.faces.size();
	S.assign(3 * nf, dvec3(0.0, 0.0, 0.0));
	for (size_t f = 0; f < nf; f++) {
		const TriMesh::Face &fc = rest.faces[f];
		dvec3 p0 = D(rest.vertices[fc[0]]);
		dvec3 p1 = D(rest.vertices[fc[1]]);
		dvec3 p2 = D(rest.vertices[fc[2]]);
		dvec3 e1 = p1 - p0, e2 = p2 - p0;
		dvec3 a = cross(e1, e2);
		dvec3 c2 = a * (1.0 / std::sqrt(len(a)));
		double det = dot(e1, cross(e2, c2));
		dvec3 r0 = cross(e2, c2) * (1.0 / det);
		dvec3 r1 = cross(c2, e1) * (1.0 / det);
		dvec3 r2 = cross(e1, e2) * (1.0 / det);
		dvec3 q0 = D(cur[fc[0]]), q1 = D(cur[fc[1]]), q2 = D(cur[fc[2]]);
		dvec3 f1 = q1 - q0, f2 = q2 - q0;
		dvec3 b = cross(f1, f2);
		dvec3 d2 = b * (1.0 / std::sqrt(len(b)));
		for (int al = 0; al < 3; al++)
			for (int be = 0; be < 3; be++)
				S[3*f+al][be] = f1[al]*r0[be] +
						f2[al]*r1[be] +
						d2[al]*r2[be];
	}
}

// Barycentric basis gradients, unit normal, area of a rest face.
static void face_geom(const dvec3 &p0, const dvec3 &p1, const dvec3 &p2,
		      dvec3 *g, dvec3 &n, double &A)
{
	dvec3 a = cross(p1 - p0, p2 - p0);
	double na = len(a);
	n = a * (1.0 / na);
	A = 0.5 * na;
	g[0] = cross(n, p2 - p1) * (1.0 / na);
	g[1] = cross(n, p0 - p2) * (1.0 / na);
	g[2] = cross(n, p1 - p0) * (1.0 / na);
}

struct DenseResult {
	::std::vector<dvec3> x;   // all target vertices
	double energy;
	double residual;
};

// Dense assembly and solution of the constrained system for the
// documented energy.  Used as the ground truth for the library.
static DenseResult dense_reference(
	const TriMesh &tgt,
	const ::std::vector<Corr> &corr,
	const ::std::vector<int> &anchors,
	const ::std::vector<dvec3> &S,          // per source face
	const ::std::vector<dvec3> &anchor_pos)
{
	int nv = (int) tgt.vertices.size();
	int nf = (int) tgt.faces.size();

	::std::vector<dvec3> g(3 * nf), nrm(nf);
	::std::vector<double> area(nf);
	for (int f = 0; f < nf; f++) {
		const TriMesh::Face &fc = tgt.faces[f];
		face_geom(D(tgt.vertices[fc[0]]), D(tgt.vertices[fc[1]]),
			  D(tgt.vertices[fc[2]]), &g[3*f], nrm[f], area[f]);
	}

	// Full quadratic form, then elimination of the anchors.
	::std::vector< ::std::vector<double> > H(
		nv, ::std::vector<double>(nv, 0.0));
	for (size_t c = 0; c < corr.size(); c++) {
		const Corr &cc = corr[c];
		const TriMesh::Face &fc = tgt.faces[cc.target_face];
		double wa = cc.weight * area[cc.target_face];
		for (int i = 0; i < 3; i++)
			for (int j = 0; j < 3; j++)
				H[fc[i]][fc[j]] += wa *
					dot(g[3*cc.target_face+i],
					    g[3*cc.target_face+j]);
	}

	::std::vector<int> free_of(nv, -1);
	int nfr = 0;
	for (int v = 0; v < nv; v++) {
		bool is_anchor = false;
		for (size_t k = 0; k < anchors.size(); k++)
			if (anchors[k] == v)
				is_anchor = true;
		if (!is_anchor)
			free_of[v] = nfr++;
	}

	// Right-hand side: gradient term plus anchor elimination.
	::std::vector< ::std::vector<double> > B(
		nfr, ::std::vector<double>(3, 0.0));
	for (size_t c = 0; c < corr.size(); c++) {
		const Corr &cc = corr[c];
		const TriMesh::Face &fc = tgt.faces[cc.target_face];
		double wa = cc.weight * area[cc.target_face];
		const dvec3 *Sr = &S[3 * cc.source_face];
		for (int i = 0; i < 3; i++) {
			int fi = free_of[fc[i]];
			if (fi < 0)
				continue;
			const dvec3 &gi = g[3*cc.target_face+i];
			for (int al = 0; al < 3; al++)
				B[fi][al] += wa * dot(Sr[al], gi);
		}
	}
	for (int v = 0; v < nv; v++) {
		int fi = free_of[v];
		if (fi < 0)
			continue;
		for (size_t k = 0; k < anchors.size(); k++) {
			int a = anchors[k];
			if (H[v][a] == 0.0)
				continue;
			for (int al = 0; al < 3; al++)
				B[fi][al] -= H[v][a] * anchor_pos[k][al];
		}
	}

	// Dense reduced system, Gaussian elimination with pivoting.
	::std::vector< ::std::vector<double> > A(
		nfr, ::std::vector<double>(nfr, 0.0));
	for (int v = 0; v < nv; v++) {
		int fi = free_of[v];
		if (fi < 0)
			continue;
		for (int w = 0; w < nv; w++)
			if (free_of[w] >= 0)
				A[fi][free_of[w]] = H[v][w];
	}
	::std::vector< ::std::vector<double> > X = B;
	for (int col = 0; col < nfr; col++) {
		int piv = col;
		for (int r = col + 1; r < nfr; r++)
			if (std::fabs(A[r][col]) > std::fabs(A[piv][col]))
				piv = r;
		::std::swap(A[piv], A[col]);
		::std::swap(X[piv], X[col]);
		double dv = A[col][col];
		for (int r = col + 1; r < nfr; r++) {
			double f = A[r][col] / dv;
			if (f == 0.0)
				continue;
			for (int c2 = col; c2 < nfr; c2++)
				A[r][c2] -= f * A[col][c2];
			for (int c2 = 0; c2 < 3; c2++)
				X[r][c2] -= f * X[col][c2];
		}
	}
	for (int col = nfr - 1; col >= 0; col--) {
		for (int c2 = 0; c2 < 3; c2++) {
			double s = X[col][c2];
			for (int c3 = col + 1; c3 < nfr; c3++)
				s -= A[col][c3] * X[c3][c2];
			X[col][c2] = s / A[col][col];
		}
	}

	// Free-row residual of the dense solve, from the untouched H.
	::std::vector<dvec3> x(nv, dvec3(0.0, 0.0, 0.0));
	for (int v = 0; v < nv; v++) {
		int fi = free_of[v];
		if (fi >= 0)
			x[v] = dvec3(X[fi][0], X[fi][1], X[fi][2]);
	}
	for (size_t k = 0; k < anchors.size(); k++)
		x[anchors[k]] = anchor_pos[k];

	double maxr = 0.0, maxb = 0.0;
	for (int v = 0; v < nv; v++) {
		int fi = free_of[v];
		if (fi < 0)
			continue;
		for (int al = 0; al < 3; al++) {
			// Reduced-system residual H_ff x - b, matching
			// the convention reported by the library.
			double s = -B[fi][al];
			for (int w = 0; w < nv; w++)
				if (free_of[w] >= 0)
					s += H[v][w] * x[w][al];
			maxr = dmax(maxr, std::fabs(s));
			maxb = dmax(maxb, std::fabs(B[fi][al]));
		}
	}

	// Energy of the dense solution, direct evaluation.
	double E = 0.0;
	for (size_t c = 0; c < corr.size(); c++) {
		const Corr &cc = corr[c];
		const TriMesh::Face &fc = tgt.faces[cc.target_face];
		double wa = cc.weight * area[cc.target_face];
		const dvec3 *Sr = &S[3 * cc.source_face];
		const dvec3 &n = nrm[cc.target_face];
		dvec3 Sn(dot(Sr[0], n), dot(Sr[1], n), dot(Sr[2], n));
		for (int al = 0; al < 3; al++)
			for (int be = 0; be < 3; be++) {
				double gx = 0.0;
				for (int i = 0; i < 3; i++)
					gx += x[fc[i]][al] *
					      g[3*cc.target_face+i][be];
				double m = Sr[al][be] - Sn[al] * n[be];
				E += wa * (gx - m) * (gx - m);
			}
	}

	DenseResult out;
	out.x = x;
	out.energy = E;
	out.residual = maxr / dmax(1.0, maxb);
	return out;
}

// ------------------------------------------------------------------
// Mesh builders
// ------------------------------------------------------------------

static TriMesh make_tetra()
{
	TriMesh m;
	m.vertices.push_back(point(0, 0, 0));
	m.vertices.push_back(point(1, 0, 0));
	m.vertices.push_back(point(0, 1, 0));
	m.vertices.push_back(point(0, 0, 1));
	m.faces.push_back(TriMesh::Face(0, 2, 1));
	m.faces.push_back(TriMesh::Face(0, 1, 3));
	m.faces.push_back(TriMesh::Face(1, 2, 3));
	m.faces.push_back(TriMesh::Face(2, 0, 3));
	return m;
}

static TriMesh make_pyramid()
{
	TriMesh m;
	m.vertices.push_back(point(-1, -1, 0));
	m.vertices.push_back(point( 1, -1, 0));
	m.vertices.push_back(point( 1,  1, 0));
	m.vertices.push_back(point(-1,  1, 0));
	m.vertices.push_back(point( 0,  0, 1.5f));
	m.faces.push_back(TriMesh::Face(0, 2, 1));
	m.faces.push_back(TriMesh::Face(0, 3, 2));
	m.faces.push_back(TriMesh::Face(0, 1, 4));
	m.faces.push_back(TriMesh::Face(1, 2, 4));
	m.faces.push_back(TriMesh::Face(2, 3, 4));
	m.faces.push_back(TriMesh::Face(3, 0, 4));
	return m;
}

static TriMesh make_grid(int n, double step, bool flip)
{
	TriMesh m;
	for (int j = 0; j < n; j++)
		for (int i = 0; i < n; i++)
			m.vertices.push_back(
				point((float) (i * step),
				      (float) (j * step), 0.0f));
	for (int j = 0; j < n - 1; j++)
		for (int i = 0; i < n - 1; i++) {
			int v00 = j*n+i, v10 = j*n+i+1;
			int v01 = (j+1)*n+i, v11 = (j+1)*n+i+1;
			if (!flip) {
				m.faces.push_back(
					TriMesh::Face(v00, v10, v11));
				m.faces.push_back(
					TriMesh::Face(v00, v11, v01));
			} else {
				m.faces.push_back(
					TriMesh::Face(v00, v10, v01));
				m.faces.push_back(
					TriMesh::Face(v10, v11, v01));
			}
		}
	return m;
}

static void append_mesh(TriMesh &m, const TriMesh &add, const point &offset)
{
	int base = (int) m.vertices.size();
	for (size_t i = 0; i < add.vertices.size(); i++)
		m.vertices.push_back(add.vertices[i] + offset);
	for (size_t f = 0; f < add.faces.size(); f++)
		m.faces.push_back(TriMesh::Face(add.faces[f][0] + base,
						add.faces[f][1] + base,
						add.faces[f][2] + base));
}

static point face_centroid(const TriMesh &m, int f)
{
	const TriMesh::Face &fc = m.faces[f];
	return (1.0f / 3.0f) *
		(m.vertices[fc[0]] + m.vertices[fc[1]] + m.vertices[fc[2]]);
}

// One correspondence per target face, to the rest-nearest source face.
static ::std::vector<Corr> nearest_corr(const TriMesh &src, const TriMesh &tgt,
					double w)
{
	::std::vector<Corr> out;
	for (size_t tf = 0; tf < tgt.faces.size(); tf++) {
		point c = face_centroid(tgt, (int) tf);
		int best = 0;
		float bd = 0.0f;
		for (size_t sf = 0; sf < src.faces.size(); sf++) {
			float d = dist2(c, face_centroid(src, (int) sf));
			if (sf == 0 || d < bd) {
				best = (int) sf;
				bd = d;
			}
		}
		out.push_back(Corr(best, (int) tf, w));
	}
	return out;
}

static ::std::vector<point> apply(const TriMesh &m, const xform &xf)
{
	::std::vector<point> out(m.vertices.size());
	for (size_t i = 0; i < m.vertices.size(); i++)
		out[i] = xf * m.vertices[i];
	return out;
}

static double mesh_scale(const TriMesh &m)
{
	double s = 1.0;
	for (size_t i = 0; i < m.vertices.size(); i++)
		for (int k = 0; k < 3; k++)
			s = dmax(s, (double) std::fabs(m.vertices[i][k]));
	return s;
}

static double max_pos_err(const TriMesh *m, const ::std::vector<dvec3> &expect)
{
	double e = 0.0;
	for (size_t i = 0; i < expect.size(); i++)
		for (int k = 0; k < 3; k++)
			e = dmax(e, std::fabs((double) m->vertices[i][k] -
					      expect[i][k]));
	return e;
}

static ::std::vector<dvec3> to_dvec(const ::std::vector<point> &v)
{
	::std::vector<dvec3> out(v.size());
	for (size_t i = 0; i < v.size(); i++)
		out[i] = D(v[i]);
	return out;
}

template <class F>
static bool throws_invalid(F f)
{
	try {
		f();
	} catch (const ::std::invalid_argument &) {
		return true;
	} catch (...) {
	}
	return false;
}

// Shared tetra -> pyramid problem: non-coplanar, different topology,
// one many-to-one target face with unequal weights.
static void tetra_pyr_problem(TriMesh &src, TriMesh &tgt,
			      ::std::vector<Corr> &corr,
			      ::std::vector<int> &anchors)
{
	src = make_tetra();
	tgt = make_pyramid();
	corr.clear();
	corr.push_back(Corr(0, 0, 1.0));
	corr.push_back(Corr(0, 1, 0.7));
	corr.push_back(Corr(1, 2, 2.0));
	corr.push_back(Corr(2, 3, 1.5));
	corr.push_back(Corr(3, 4, 1.0));
	corr.push_back(Corr(1, 5, 0.5));   // many-to-one ...
	corr.push_back(Corr(2, 5, 2.5));   // ... unequal weights
	anchors.clear();
	anchors.push_back(0);
	anchors.push_back(4);
}

} // namespace

// ------------------------------------------------------------------
// gradients group
// ------------------------------------------------------------------

// Single-triangle transfer under a general affine source map:
// the recovered target must equal q0 + S (p_i - p_0) with S built
// from the documented frame convention, and a global translation of
// the source must not change anything.
static int case_triangle_frame_affine()
{
	TriMesh src;
	src.vertices.push_back(point(0, 0, 0));
	src.vertices.push_back(point(2, 0, 0));
	src.vertices.push_back(point(0, 1, 0));
	src.faces.push_back(TriMesh::Face(0, 1, 2));
	TriMesh tgt;
	tgt.vertices.push_back(point(0, 0, 0));
	tgt.vertices.push_back(point(1, 0, 0));
	tgt.vertices.push_back(point(0, 0.5f, 0.8f));
	tgt.faces.push_back(TriMesh::Face(0, 1, 2));

	::std::vector<Corr> corr(1, Corr(0, 0, 1.3));
	::std::vector<int> anchors(1, 0);
	DeformationTransfer dt(src, tgt, corr, anchors);
	TASK_CHECK(dt.operator_builds() == 1);

	// Anisotropic in-plane stretch plus rotation of the source.
	xform A = xform::rot(0.9, vec(0, 0, 1)) *
		  xform::scale(2.0, 0.5, 1.0);
	::std::vector<point> cur = apply(src, A);
	::std::vector<point> anch(1, point(1.0f, -0.5f, 2.0f));

	double E = -1.0, r = -1.0;
	TriMesh *out = dt.solve(cur, anch, E, r);
	TASK_CHECK(out != 0);
	TASK_CHECK(dt.successful_solves() == 1);
	TASK_CHECK(r >= 0.0 && r <= 1e-8);
	TASK_CHECK(std::fabs(E) <= 1e-12);

	// Independent prediction: x_i = q0 + S (p_i - p_0).
	::std::vector<dvec3> S;
	source_gradients(src, cur, S);
	::std::vector<dvec3> expect(3);
	for (int i = 0; i < 3; i++) {
		dvec3 p = D(tgt.vertices[i]) - D(tgt.vertices[0]);
		expect[i] = D(anch[0]) + dvec3(
			S[0][0]*p[0] + S[0][1]*p[1] + S[0][2]*p[2],
			S[1][0]*p[0] + S[1][1]*p[1] + S[1][2]*p[2],
			S[2][0]*p[0] + S[2][1]*p[1] + S[2][2]*p[2]);
	}
	TASK_CHECK(max_pos_err(out, expect) <= 3e-5 * mesh_scale(tgt));

	// Translating the whole source must not enter the gradient.
	::std::vector<point> cur2 = cur;
	for (size_t i = 0; i < cur2.size(); i++)
		cur2[i] += point(5.0f, -3.0f, 2.0f);
	double E2 = -1.0, r2 = -1.0;
	TriMesh *out2 = dt.solve(cur2, anch, E2, r2);
	TASK_CHECK(out2 != 0);
	TASK_CHECK(dt.successful_solves() == 2);
	TASK_CHECK(dt.operator_builds() == 1);
	double shift_err = 0.0;
	for (int i = 0; i < 3; i++)
		shift_err = dmax(shift_err,
			(double) dist(out->vertices[i], out2->vertices[i]));
	TASK_CHECK(shift_err <= 1e-5);
	delete out;
	delete out2;
	return 0;
}

// The normal column of the frame uses the sqrt(|a|) scale, not a
// unit normal: stretching the source x by 2 must push the target
// (which lies in a different plane) by sqrt(2) along its z extent.
static int case_normal_extension_scale()
{
	TriMesh src;
	src.vertices.push_back(point(0, 0, 0));
	src.vertices.push_back(point(1, 0, 0));
	src.vertices.push_back(point(0, 1, 0));
	src.faces.push_back(TriMesh::Face(0, 1, 2));
	TriMesh tgt;
	tgt.vertices.push_back(point(0, 0, 0));
	tgt.vertices.push_back(point(1, 0, 0));
	tgt.vertices.push_back(point(0, 0, 1));
	tgt.faces.push_back(TriMesh::Face(0, 1, 2));

	::std::vector<Corr> corr(1, Corr(0, 0, 1.0));
	::std::vector<int> anchors(1, 0);
	DeformationTransfer dt(src, tgt, corr, anchors);

	::std::vector<point> cur;
	cur.push_back(point(0, 0, 0));
	cur.push_back(point(2, 0, 0));   // x stretched by 2
	cur.push_back(point(0, 1, 0));
	::std::vector<point> anch(1, point(0.5f, 0.5f, 0.5f));

	double E = -1.0, r = -1.0;
	TriMesh *out = dt.solve(cur, anch, E, r);
	TASK_CHECK(out != 0);
	TASK_CHECK(r >= 0.0 && r <= 1e-8);
	TASK_CHECK(std::fabs(E) <= 1e-12);
	// S = diag(2, 1, sqrt(2)) under the sqrt-area convention.
	double s2 = std::sqrt(2.0);
	TASK_CHECK(std::fabs(out->vertices[1][0] - 2.5) <= 1e-5);
	TASK_CHECK(std::fabs(out->vertices[1][1] - 0.5) <= 1e-5);
	TASK_CHECK(std::fabs(out->vertices[1][2] - 0.5) <= 1e-5);
	TASK_CHECK(std::fabs(out->vertices[2][0] - 0.5) <= 1e-5);
	TASK_CHECK(std::fabs(out->vertices[2][1] - 0.5) <= 1e-5);
	TASK_CHECK(std::fabs(out->vertices[2][2] - (0.5 + s2)) <= 1e-5);
	delete out;
	return 0;
}

// ------------------------------------------------------------------
// integration group
// ------------------------------------------------------------------

// Dense comparison on non-coplanar hetero-topology models with a
// non-integrable (nonzero-energy) deformation and unequal
// many-to-one weights.
static int case_dense_compare()
{
	TriMesh src, tgt;
	::std::vector<Corr> corr;
	::std::vector<int> anchors;
	tetra_pyr_problem(src, tgt, corr, anchors);
	DeformationTransfer dt(src, tgt, corr, anchors);

	// Non-affine source deformation: global rotation/translation
	// plus an extra displacement of the apex.
	xform R = xform::rot(0.35, vec(1, 2, 3));
	::std::vector<point> cur = apply(src, R);
	for (size_t i = 0; i < cur.size(); i++)
		cur[i] += point(0.3f, -0.2f, 0.1f);
	cur[3] += point(0.4f, 0.25f, -0.35f);

	::std::vector<point> anch;
	anch.push_back(point(0.2f, -0.4f, 0.3f));
	anch.push_back(point(0.1f, 0.2f, 2.0f));

	double E = -1.0, r = -1.0;
	TriMesh *out = dt.solve(cur, anch, E, r);
	TASK_CHECK(out != 0);
	TASK_CHECK(r >= 0.0 && r <= 1e-8);

	::std::vector<dvec3> S;
	source_gradients(src, cur, S);
	DenseResult ref = dense_reference(tgt, corr, anchors, S,
					  to_dvec(anch));
	// The deformation cannot be integrated exactly: E stays > 0.
	TASK_CHECK(E > 1e-6);
	TASK_CHECK(ref.energy > 1e-6);
	TASK_CHECK(std::fabs(E - ref.energy) <= 1e-8 * dmax(1.0, ref.energy));
	TASK_CHECK(ref.residual <= 1e-8);
	TASK_CHECK(max_pos_err(out, ref.x) <= 3e-5 * mesh_scale(tgt));
	// Anchors exactly as given.
	TASK_CHECK(dist(out->vertices[0], anch[0]) == 0.0f);
	TASK_CHECK(dist(out->vertices[4], anch[1]) == 0.0f);
	delete out;
	return 0;
}

// A global similarity of the source must be reproduced on the
// target through the anchors alone, with (near-)zero energy.
static int case_rigid_scale_recovery()
{
	TriMesh src = make_grid(4, 0.5, false);
	TriMesh tgt = make_grid(5, 0.4, true);
	::std::vector<Corr> corr = nearest_corr(src, tgt, 1.0);
	::std::vector<int> anchors;
	anchors.push_back(0);
	anchors.push_back(4);
	anchors.push_back(20);
	anchors.push_back(24);
	DeformationTransfer dt(src, tgt, corr, anchors);

	xform xf = xform::trans(2, -1, 0.5) *
		   xform::rot(0.4, vec(1, 2, 3)) * xform::scale(1.7);
	::std::vector<point> cur = apply(src, xf);
	::std::vector<point> anch(anchors.size());
	for (size_t k = 0; k < anchors.size(); k++)
		anch[k] = xf * tgt.vertices[anchors[k]];

	double E = -1.0, r = -1.0;
	TriMesh *out = dt.solve(cur, anch, E, r);
	TASK_CHECK(out != 0);
	TASK_CHECK(r >= 0.0 && r <= 1e-8);
	TASK_CHECK(std::fabs(E) <= 1e-9);
	TASK_CHECK(max_pos_err(out, to_dvec(apply(tgt, xf))) <=
		   3e-5 * mesh_scale(tgt));
	delete out;
	return 0;
}

// Two disconnected components, one anchor each; both must follow
// the source similarity.  A component without an anchor is rejected.
static int case_independent_components()
{
	TriMesh src = make_tetra();
	append_mesh(src, make_tetra(), point(6, 0, 0));
	TriMesh tgt = make_pyramid();
	append_mesh(tgt, make_pyramid(), point(0, 6, 0));

	::std::vector<Corr> corr;
	int cmap[6] = { 0, 0, 1, 2, 3, 3 };
	for (int f = 0; f < 6; f++) {
		corr.push_back(Corr(cmap[f], f, 1.0));
		corr.push_back(Corr(4 + cmap[f], 6 + f, 1.0));
	}
	::std::vector<int> anchors;
	anchors.push_back(0);
	anchors.push_back(5);

	// Missing anchor on the second component must throw.
	{
		::std::vector<int> bad(1, 0);
		TASK_CHECK(throws_invalid([&]() {
			DeformationTransfer dt(src, tgt, corr, bad);
		}));
	}

	DeformationTransfer dt(src, tgt, corr, anchors);
	xform xf = xform::trans(1, 2, 3) *
		   xform::rot(0.9, vec(0, 1, 1)) * xform::scale(1.3);
	::std::vector<point> cur = apply(src, xf);
	::std::vector<point> anch(anchors.size());
	for (size_t k = 0; k < anchors.size(); k++)
		anch[k] = xf * tgt.vertices[anchors[k]];

	double E = -1.0, r = -1.0;
	TriMesh *out = dt.solve(cur, anch, E, r);
	TASK_CHECK(out != 0);
	TASK_CHECK(r >= 0.0 && r <= 1e-8);
	TASK_CHECK(std::fabs(E) <= 1e-9);
	TASK_CHECK(max_pos_err(out, to_dvec(apply(tgt, xf))) <=
		   3e-5 * mesh_scale(tgt));
	delete out;
	return 0;
}

// A sequence of poses on one object: the operator is built once and
// every frame only updates the right-hand side.
static int case_sequential_poses()
{
	TriMesh src, tgt;
	::std::vector<Corr> corr;
	::std::vector<int> anchors;
	tetra_pyr_problem(src, tgt, corr, anchors);
	DeformationTransfer dt(src, tgt, corr, anchors);

	for (int frame = 0; frame < 3; frame++) {
		double t = 0.4 * (double) frame;
		xform R = xform::rot(0.2 + t, vec(1, 2, 3));
		::std::vector<point> cur = apply(src, R);
		for (size_t i = 0; i < cur.size(); i++)
			cur[i] += point((float) t, 0.0f, (float) (0.5 * t));
		cur[3] += point((float) (0.3 * t), (float) (0.2 * t), 0.0f);
		::std::vector<point> anch;
		anch.push_back(point((float) (0.2 + t), -0.4f, 0.3f));
		anch.push_back(point(0.1f, 0.2f, (float) (2.0 + t)));

		double E = -1.0, r = -1.0;
		TriMesh *out = dt.solve(cur, anch, E, r);
		TASK_CHECK(out != 0);
		TASK_CHECK(r >= 0.0 && r <= 1e-8);
		TASK_CHECK(dt.successful_solves() == frame + 1);
		TASK_CHECK(dt.operator_builds() == 1);

		::std::vector<dvec3> S;
		source_gradients(src, cur, S);
		DenseResult ref = dense_reference(tgt, corr, anchors, S,
						  to_dvec(anch));
		TASK_CHECK(std::fabs(E - ref.energy) <=
			   1e-8 * dmax(1.0, ref.energy));
		TASK_CHECK(max_pos_err(out, ref.x) <= 3e-5 * mesh_scale(tgt));
		delete out;
	}
	return 0;
}

// ------------------------------------------------------------------
// state group
// ------------------------------------------------------------------

// The object owns its rest data: clearing both input meshes after
// construction must not affect solving, and every successful solve
// returns an independent mesh.
static int case_source_release()
{
	TriMesh src, tgt;
	::std::vector<Corr> corr;
	::std::vector<int> anchors;
	tetra_pyr_problem(src, tgt, corr, anchors);
	::std::vector<dvec3> tgt_rest = to_dvec(tgt.vertices);
	TriMesh tgt_dense = tgt;

	DeformationTransfer dt(src, tgt, corr, anchors);
	// Destroy the originals in every way available.
	src.clear();
	tgt.clear();

	xform R = xform::rot(0.5, vec(3, 1, 2));
	TriMesh src2 = make_tetra();
	::std::vector<point> cur = apply(src2, R);
	::std::vector<point> anch;
	anch.push_back(point(0.1f, 0.0f, -0.2f));
	anch.push_back(point(0.0f, 0.1f, 1.8f));

	double E = -1.0, r = -1.0;
	TriMesh *out = dt.solve(cur, anch, E, r);
	TASK_CHECK(out != 0);
	TASK_CHECK(r >= 0.0 && r <= 1e-8);

	::std::vector<dvec3> S;
	source_gradients(src2, cur, S);
	DenseResult ref = dense_reference(tgt_dense, corr, anchors, S,
					  to_dvec(anch));
	TASK_CHECK(std::fabs(E - ref.energy) <= 1e-8 * dmax(1.0, ref.energy));
	TASK_CHECK(max_pos_err(out, ref.x) <=
		   3e-5 * dmax(1.0, len(tgt_rest[4])));

	// A second solve must not disturb the first output.
	::std::vector<point> saved = out->vertices;
	::std::vector<point> cur2 = cur;
	for (size_t i = 0; i < cur2.size(); i++)
		cur2[i] += point(0.0f, 0.0f, 0.4f);
	double E2 = -1.0, r2 = -1.0;
	TriMesh *out2 = dt.solve(cur2, anch, E2, r2);
	TASK_CHECK(out2 != 0);
	TASK_CHECK(out2 != out);
	bool same = saved.size() == out->vertices.size();
	for (size_t i = 0; i < saved.size() && same; i++)
		same = (dist(saved[i], out->vertices[i]) == 0.0f);
	TASK_CHECK(same);
	delete out;
	delete out2;
	return 0;
}

// Failures are explicit and non-destructive: degenerate or
// non-finite current source data returns 0, the object stays
// usable, and earlier outputs are untouched.
static int case_failure_resume()
{
	TriMesh src, tgt;
	::std::vector<Corr> corr;
	::std::vector<int> anchors;
	tetra_pyr_problem(src, tgt, corr, anchors);
	DeformationTransfer dt(src, tgt, corr, anchors);

	xform R = xform::rot(0.3, vec(1, 0, 1));
	::std::vector<point> cur = apply(src, R);
	::std::vector<point> anch;
	anch.push_back(point(0.2f, -0.4f, 0.3f));
	anch.push_back(point(0.1f, 0.2f, 2.0f));

	double E = -1.0, r = -1.0;
	TriMesh *good = dt.solve(cur, anch, E, r);
	TASK_CHECK(good != 0);
	TASK_CHECK(dt.successful_solves() == 1);
	::std::vector<point> good_verts = good->vertices;

	// Degenerate current source: collapse source face 0.
	::std::vector<point> bad = cur;
	bad[1] = bad[0];
	bad[2] = bad[0];
	double E2 = -1.0, r2 = -1.0;
	TASK_CHECK(dt.solve(bad, anch, E2, r2) == 0);
	TASK_CHECK(dt.successful_solves() == 1);

	// Non-finite source coordinates.
	::std::vector<point> nan_cur = cur;
	nan_cur[1] = point(0.0f / 0.0f, 0.0f, 0.0f);
	TASK_CHECK(dt.solve(nan_cur, anch, E2, r2) == 0);
	TASK_CHECK(dt.successful_solves() == 1);

	// Non-finite anchor coordinates.
	::std::vector<point> nan_anch = anch;
	nan_anch[0] = point(0.0f, 1.0f / 0.0f, 0.0f);
	TASK_CHECK(dt.solve(cur, nan_anch, E2, r2) == 0);
	TASK_CHECK(dt.successful_solves() == 1);

	// Size mismatches are contract violations.
	TASK_CHECK(throws_invalid([&]() {
		::std::vector<point> short_src(3, point(0, 0, 0));
		dt.solve(short_src, anch, E2, r2);
	}));
	TASK_CHECK(throws_invalid([&]() {
		::std::vector<point> short_anch(1, point(0, 0, 0));
		dt.solve(cur, short_anch, E2, r2);
	}));

	// The earlier output is untouched.
	bool same = good_verts.size() == good->vertices.size();
	for (size_t i = 0; i < good_verts.size() && same; i++)
		same = (dist(good_verts[i], good->vertices[i]) == 0.0f);
	TASK_CHECK(same);

	// The next valid frame solves again, identically.
	double E3 = -1.0, r3 = -1.0;
	TriMesh *again = dt.solve(cur, anch, E3, r3);
	TASK_CHECK(again != 0);
	TASK_CHECK(dt.successful_solves() == 2);
	TASK_CHECK(dt.operator_builds() == 1);
	TASK_CHECK(std::fabs(E3 - E) <= 1e-12 * dmax(1.0, std::fabs(E)));
	double err = 0.0;
	for (size_t i = 0; i < good_verts.size(); i++)
		err = dmax(err, (double) dist(again->vertices[i],
					      good_verts[i]));
	TASK_CHECK(err <= 1e-6);
	delete good;
	delete again;
	return 0;
}

// Output meshes carry the target's faces and attributes, keep the
// topological adjacency, and have their geometric caches invalidated
// so that need_* recomputes from the new positions.
static int case_cache_rebuild()
{
	TriMesh src, tgt;
	::std::vector<Corr> corr;
	::std::vector<int> anchors;
	tetra_pyr_problem(src, tgt, corr, anchors);
	tgt.colors.assign(tgt.vertices.size(), Color(0.2f, 0.4f, 0.6f));
	tgt.confidences.assign(tgt.vertices.size(), 0.7f);
	tgt.flags.assign(tgt.vertices.size(), 42u);
	tgt.need_neighbors();
	tgt.need_adjacentfaces();

	DeformationTransfer dt(src, tgt, corr, anchors);
	xform xf = xform::trans(1, 2, 3) *
		   xform::rot(0.6, vec(1, 1, 0)) * xform::scale(1.4);
	::std::vector<point> cur = apply(src, xf);
	::std::vector<point> anch;
	anch.push_back(xf * tgt.vertices[0]);
	anch.push_back(xf * tgt.vertices[4]);

	double E = -1.0, r = -1.0;
	TriMesh *out = dt.solve(cur, anch, E, r);
	TASK_CHECK(out != 0);

	// Topology and attributes from the target.
	TASK_CHECK(out->faces.size() == tgt.faces.size());
	TASK_CHECK(out->faces[3] == tgt.faces[3]);
	TASK_CHECK(out->colors.size() == tgt.colors.size());
	TASK_CHECK(dist(out->colors[0], Color(0.2f, 0.4f, 0.6f)) == 0.0f);
	TASK_CHECK(out->confidences.size() == tgt.confidences.size());
	TASK_CHECK(out->confidences[2] == 0.7f);
	TASK_CHECK(out->flags.size() == tgt.flags.size());
	TASK_CHECK(out->flags[1] == 42u);
	// Topological adjacency may be preserved ...
	TASK_CHECK(out->neighbors.size() == tgt.vertices.size());
	TASK_CHECK(out->adjacentfaces.size() == tgt.vertices.size());
	// ... but geometric caches must be invalidated.
	TASK_CHECK(out->normals.empty());
	TASK_CHECK(out->pointareas.empty());
	TASK_CHECK(out->cornerareas.empty());
	TASK_CHECK(!out->bbox.valid);
	TASK_CHECK(!out->bsphere.valid);

	// Recomputed caches agree with the new positions.
	point lo = out->vertices[0], hi = out->vertices[0];
	for (size_t i = 1; i < out->vertices.size(); i++)
		for (int k = 0; k < 3; k++) {
			if (out->vertices[i][k] < lo[k]) lo[k] = out->vertices[i][k];
			if (out->vertices[i][k] > hi[k]) hi[k] = out->vertices[i][k];
		}
	out->need_bbox();
	TASK_CHECK(out->bbox.valid);
	TASK_CHECK(dist(out->bbox.min, lo) <= 1e-6);
	TASK_CHECK(dist(out->bbox.max, hi) <= 1e-6);

	double area = 0.0;
	for (size_t f = 0; f < out->faces.size(); f++) {
		const TriMesh::Face &fc = out->faces[f];
		area += 0.5 * (double) len((out->vertices[fc[1]] -
					    out->vertices[fc[0]]) CROSS
					   (out->vertices[fc[2]] -
					    out->vertices[fc[0]]));
	}
	out->need_pointareas();
	double sum = 0.0;
	for (size_t i = 0; i < out->pointareas.size(); i++)
		sum += out->pointareas[i];
	TASK_CHECK(std::fabs(sum - area) <= 1e-5 * area);

	out->need_normals();
	TASK_CHECK(out->normals.size() == out->vertices.size());
	double worst = 0.0;
	for (size_t i = 0; i < out->normals.size(); i++)
		worst = dmax(worst,
			     std::fabs((double) len(out->normals[i]) - 1.0));
	TASK_CHECK(worst <= 1e-5);
	delete out;
	return 0;
}

// A larger surface: storage stays sparse, the operator is built
// once, and repeated solves only update the right-hand side.
static int case_sparse_operator()
{
	const int n = 41;
	TriMesh src = make_grid(n, 0.05, false);
	TriMesh tgt = make_grid(n, 0.05, true);
	::std::vector<Corr> corr = nearest_corr(src, tgt, 1.0);
	::std::vector<int> anchors;
	anchors.push_back(0);
	anchors.push_back(n - 1);
	anchors.push_back(n * (n - 1));
	anchors.push_back(n * n - 1);
	DeformationTransfer dt(src, tgt, corr, anchors);

	size_t nfree = (size_t) (n * n) - anchors.size();
	TASK_CHECK(dt.operator_nonzeros() > 0);
	// Quadratic storage would be nfree^2; sparse must be far below.
	TASK_CHECK(dt.operator_nonzeros() * 100 < nfree * nfree);

	for (int frame = 0; frame < 3; frame++) {
		xform xf = xform::trans((float) frame, 1, -2) *
			   xform::rot(0.3 + 0.2 * frame, vec(1, 2, 3)) *
			   xform::scale(1.0 + 0.25 * frame);
		::std::vector<point> cur = apply(src, xf);
		::std::vector<point> anch(anchors.size());
		for (size_t k = 0; k < anchors.size(); k++)
			anch[k] = xf * tgt.vertices[anchors[k]];
		double E = -1.0, r = -1.0;
		TriMesh *out = dt.solve(cur, anch, E, r);
		TASK_CHECK(out != 0);
		TASK_CHECK(r >= 0.0 && r <= 1e-8);
		TASK_CHECK(std::fabs(E) <= 1e-8);
		TASK_CHECK(max_pos_err(out, to_dvec(apply(tgt, xf))) <=
			   3e-5 * mesh_scale(tgt));
		delete out;
	}
	TASK_CHECK(dt.operator_builds() == 1);
	TASK_CHECK(dt.successful_solves() == 3);
	return 0;
}

// Invalid indices, coverage, weights, anchors or meshes must throw
// std::invalid_argument at construction time.
static int case_validation()
{
	TriMesh src, tgt;
	::std::vector<Corr> corr;
	::std::vector<int> anchors;
	tetra_pyr_problem(src, tgt, corr, anchors);

	// Baseline is valid.
	TASK_CHECK(!throws_invalid([&]() {
		DeformationTransfer dt(src, tgt, corr, anchors);
	}));

	// Face indices out of range.
	TASK_CHECK(throws_invalid([&]() {
		::std::vector<Corr> c = corr;
		c[0].source_face = (int) src.faces.size();
		DeformationTransfer dt(src, tgt, c, anchors);
	}));
	TASK_CHECK(throws_invalid([&]() {
		::std::vector<Corr> c = corr;
		c[1].source_face = -1;
		DeformationTransfer dt(src, tgt, c, anchors);
	}));
	TASK_CHECK(throws_invalid([&]() {
		::std::vector<Corr> c = corr;
		c[2].target_face = (int) tgt.faces.size();
		DeformationTransfer dt(src, tgt, c, anchors);
	}));

	// Non-positive or non-finite weights.
	TASK_CHECK(throws_invalid([&]() {
		::std::vector<Corr> c = corr;
		c[0].weight = 0.0;
		DeformationTransfer dt(src, tgt, c, anchors);
	}));
	TASK_CHECK(throws_invalid([&]() {
		::std::vector<Corr> c = corr;
		c[3].weight = -1.5;
		DeformationTransfer dt(src, tgt, c, anchors);
	}));
	TASK_CHECK(throws_invalid([&]() {
		::std::vector<Corr> c = corr;
		c[4].weight = 0.0 / 0.0;
		DeformationTransfer dt(src, tgt, c, anchors);
	}));
	TASK_CHECK(throws_invalid([&]() {
		::std::vector<Corr> c = corr;
		c[5].weight = 1.0 / 0.0;
		DeformationTransfer dt(src, tgt, c, anchors);
	}));

	// Coverage: every target face must be covered.
	TASK_CHECK(throws_invalid([&]() {
		::std::vector<Corr> c = corr;
		c.pop_back();
		c.pop_back();           // target face 5 uncovered
		DeformationTransfer dt(src, tgt, c, anchors);
	}));
	TASK_CHECK(throws_invalid([&]() {
		::std::vector<Corr> c;
		DeformationTransfer dt(src, tgt, c, anchors);
	}));

	// Anchor indices.
	TASK_CHECK(throws_invalid([&]() {
		::std::vector<int> a = anchors;
		a.push_back((int) tgt.vertices.size());
		DeformationTransfer dt(src, tgt, corr, a);
	}));
	TASK_CHECK(throws_invalid([&]() {
		::std::vector<int> a = anchors;
		a.push_back(anchors[0]);        // duplicate
		DeformationTransfer dt(src, tgt, corr, a);
	}));
	TASK_CHECK(throws_invalid([&]() {
		::std::vector<int> a;
		DeformationTransfer dt(src, tgt, corr, a);
	}));

	// Unused vertex in the target.
	TASK_CHECK(throws_invalid([&]() {
		TriMesh t2 = tgt;
		t2.vertices.push_back(point(9, 9, 9));
		DeformationTransfer dt(src, t2, corr, anchors);
	}));

	// Degenerate rest face.
	TASK_CHECK(throws_invalid([&]() {
		TriMesh t2 = tgt;
		t2.vertices[1] = point(2, 2, 0);   // collinear base
		t2.vertices[0] = point(0, 0, 0);
		t2.vertices[2] = point(1, 1, 0);
		t2.vertices[3] = point(-1, -1, 0);
		DeformationTransfer dt(src, t2, corr, anchors);
	}));

	// Inconsistent orientation.
	TASK_CHECK(throws_invalid([&]() {
		TriMesh t2 = tgt;
		::std::swap(t2.faces[2][1], t2.faces[2][2]);
		DeformationTransfer dt(src, t2, corr, anchors);
	}));

	// Non-finite rest vertex.
	TASK_CHECK(throws_invalid([&]() {
		TriMesh s2 = src;
		s2.vertices[0] = point(0.0f / 0.0f, 0.0f, 0.0f);
		DeformationTransfer dt(s2, tgt, corr, anchors);
	}));

	// Empty meshes.
	TASK_CHECK(throws_invalid([&]() {
		TriMesh empty;
		DeformationTransfer dt(empty, tgt, corr, anchors);
	}));
	return 0;
}

const task_case task_cases[] = {
	{ "gradients", "triangle_frame_affine", &case_triangle_frame_affine },
	{ "gradients", "normal_extension_scale", &case_normal_extension_scale },
	{ "integration", "dense_compare", &case_dense_compare },
	{ "integration", "rigid_scale_recovery", &case_rigid_scale_recovery },
	{ "integration", "independent_components", &case_independent_components },
	{ "integration", "sequential_poses", &case_sequential_poses },
	{ "state", "source_release", &case_source_release },
	{ "state", "failure_resume", &case_failure_resume },
	{ "state", "cache_rebuild", &case_cache_rebuild },
	{ "state", "sparse_operator", &case_sparse_operator },
	{ "state", "validation", &case_validation },
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
