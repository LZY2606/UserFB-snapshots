/*
seam_stitch.cc
Task tests for stitch_boundary_loops().  Expected geometry, partitions and
attribute values are recomputed here from the input polylines and original
faces, never inferred from the returned mapping or face counts.
*/

#include "TriMesh.h"
#include "TriMesh_algo.h"
#include "task_support/check.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <utility>
#include <vector>

using namespace trimesh;
using namespace std;

namespace {

typedef TriMesh::Face Face;

const float GEOM_EPS = 1e-4f;

// Append a triangle fan over an ordered boundary loop.  Faces use the
// directed edge (i, i+1), so the loop order is the face-induced boundary
// direction.
int add_cap(TriMesh *m, const vector<point> &loop, const point &apex)
{
	int base = (int)m->vertices.size();
	int n = (int)loop.size();
	for (int i = 0; i < n; i++)
		m->vertices.push_back(loop[i]);
	int ap = (int)m->vertices.size();
	m->vertices.push_back(apex);
	for (int i = 0; i < n; i++)
		m->faces.push_back(Face(base + i, base + (i + 1) % n, ap));
	return base;
}

// Distance from q to segment (a,b), with projection parameter in [0,1]
float seg_dist(const point &q, const point &a, const point &b, float &u)
{
	vec ab = b - a, aq = q - a;
	float l2 = ab DOT ab;
	u = l2 > 0.0f ? (aq DOT ab) / l2 : 0.0f;
	u = clamp(u, 0.0f, 1.0f);
	point proj = a + u * ab;
	return dist(q, proj);
}

// Closest distance from q to a closed polyline, and the arc-length parameter
// of the closest point along the loop.
float polyline_locate(const vector<point> &loop, const point &q, float &arc)
{
	float best = 1e30f, acc = 0.0f, bestarc = 0.0f;
	int n = (int)loop.size();
	for (int i = 0; i < n; i++) {
		const point &a = loop[i];
		const point &b = loop[(i + 1) % n];
		float u, d = seg_dist(q, a, b, u);
		if (d < best) {
			best = d;
			bestarc = acc + u * dist(a, b);
		}
		acc += dist(a, b);
	}
	arc = bestarc;
	return best;
}

// Independently compute the common seam partition: every sample position of
// either loop, ordered by arc length along loop A, duplicates merged.
vector<point> expected_partition(const vector<point> &A,
                                 const vector<point> &B, float tol)
{
	struct Marked {
		float arc;
		point p;
	};
	vector<Marked> allpts;
	float acc = 0.0f;
	for (int i = 0; i < (int)A.size(); i++) {
		allpts.push_back(Marked{acc, A[i]});
		acc += dist(A[i], A[(i + 1) % A.size()]);
	}
	for (int i = 0; i < (int)B.size(); i++) {
		float arc;
		polyline_locate(A, B[i], arc);
		allpts.push_back(Marked{arc, B[i]});
	}
	sort(allpts.begin(), allpts.end(),
	     [](const Marked &x, const Marked &y) { return x.arc < y.arc; });
	vector<point> out;
	for (int i = 0; i < (int)allpts.size(); i++) {
		if (!out.empty() && dist(out.back(), allpts[i].p) <= tol)
			continue;
		out.push_back(allpts[i].p);
	}
	// Merge a point wrapped onto arc 0 with the closing partition point.
	if (out.size() > 1 && dist(out.front(), out.back()) <= tol)
		out.pop_back();
	return out;
}

// Find the output vertex closest to p.
int nearest_vertex(const TriMesh *m, const point &p)
{
	int best = -1;
	float bestd = 1e30f;
	for (int i = 0; i < (int)m->vertices.size(); i++) {
		float d = dist(m->vertices[i], p);
		if (d < bestd) { bestd = d; best = i; }
	}
	return best;
}

// Undirected edge key
pair<int,int> ekey(int a, int b)
{
	return make_pair(min(a, b), max(a, b));
}

// Barycentric coordinates of q in triangle (p0,p1,p2)
void barycentric(const point &p0, const point &p1, const point &p2,
                 const point &q, float b[3])
{
	vec n = (p1 - p0) CROSS (p2 - p0);
	float n2 = n DOT n;
	b[0] = (((p2 - p1) CROSS (q - p1)) DOT n) / n2;
	b[1] = (((p0 - p2) CROSS (q - p2)) DOT n) / n2;
	b[2] = 1.0f - b[0] - b[1];
}

// Collect incidence of every undirected output edge and every directed edge
void build_edge_maps(const TriMesh *m,
                     map<pair<int,int>, vector<int> > &inc,
                     map<pair<int,int>, bool> &directed)
{
	for (int f = 0; f < (int)m->faces.size(); f++) {
		const Face &fc = m->faces[f];
		for (int j = 0; j < 3; j++) {
			int a = fc[j], b = fc[NEXT_MOD3(j)];
			inc[ekey(a, b)].push_back(f);
			directed[make_pair(a, b)] = true;
		}
	}
}

// Return the mesh bounding-box diagonal
float mesh_diagonal(const TriMesh *m)
{
	point bmin = m->vertices[0], bmax = m->vertices[0];
	for (size_t i = 1; i < m->vertices.size(); i++)
		for (int k = 0; k < 3; k++) {
			bmin[k] = min(bmin[k], m->vertices[i][k]);
			bmax[k] = max(bmax[k], m->vertices[i][k]);
		}
	return len(bmax - bmin);
}

// Check that the sub-faces attributed to each original face exactly cover
// it, keep its winding, and stay inside it.
bool check_coverage(const TriMesh *out, const vector<point> &oldverts,
                    const vector<Face> &oldfaces,
                    const SeamStitchResult &res)
{
	map<int, vector<int> > subs;
	for (int i = 0; i < (int)res.face_source.size(); i++)
		subs[res.face_source[i]].push_back(i);
	if ((int)subs.size() != (int)oldfaces.size())
		return false;

	for (int f = 0; f < (int)oldfaces.size(); f++) {
		map<int, vector<int> >::iterator it = subs.find(f);
		if (it == subs.end() || it->second.empty())
			return false;
		const Face &of = oldfaces[f];
		point p0 = oldverts[of[0]], p1 = oldverts[of[1]],
		      p2 = oldverts[of[2]];
		vec onorm = trinorm(p0, p1, p2);
		float oldarea = 0.5f * len(onorm);
		float sumarea = 0.0f;
		for (size_t k = 0; k < it->second.size(); k++) {
			const Face &sf = out->faces[it->second[k]];
			vec sn = trinorm(out->vertices[sf[0]],
			                 out->vertices[sf[1]],
			                 out->vertices[sf[2]]);
			if (len2(sn) <= 0.0f)
				return false;   // zero-area sub-face
			if ((sn DOT onorm) <= 0.0f)
				return false;   // winding changed
			point c = (1.0f / 3.0f) *
			         (out->vertices[sf[0]] + out->vertices[sf[1]] +
			          out->vertices[sf[2]]);
			float b[3];
			barycentric(p0, p1, p2, c, b);
			if (b[0] < -GEOM_EPS || b[1] < -GEOM_EPS ||
			    b[2] < -GEOM_EPS)
				return false;
			sumarea += 0.5f * len(sn);
		}
		if (fabsf(sumarea - oldarea) > 1e-4f * max(1.0f, oldarea))
			return false;
	}
	return true;
}

// Generic checks shared by the refinement cases: real seam edges, no
// T-junctions, manifold output, mapping groups and compact ordering.
bool check_seam_topology(TriMesh *m, const vector<point> &A,
                         const vector<point> &B,
                         const vector<int> &loopA, const vector<int> &loopB,
                         const SeamStitchResult &res)
{
	float tol = 1e-6f * mesh_diagonal(m);
	vector<point> part = expected_partition(A, B, tol);
	int npart = (int)part.size();
	if (npart < 3)
		return false;

	map<pair<int,int>, vector<int> > inc;
	map<pair<int,int>, bool> directed;
	build_edge_maps(m, inc, directed);

	// Every expected partition sub-segment is a real edge: two incident
	// faces, one in each directed orientation.
	vector<int> pid(npart);
	for (int i = 0; i < npart; i++) {
		pid[i] = nearest_vertex(m, part[i]);
		if (dist(m->vertices[pid[i]], part[i]) > tol)
			return false;
	}
	for (int i = 0; i < npart; i++) {
		pair<int,int> k = ekey(pid[i], pid[(i + 1) % npart]);
		if (inc[k].size() != 2)
			return false;
		if (!directed.count(make_pair(pid[i], pid[(i+1)%npart])) ||
		    !directed.count(make_pair(pid[(i+1)%npart], pid[i])))
			return false;
	}

	// No T-junction: any output edge whose endpoints both lie on the seam
	// polyline must be exactly one of the expected partition edges.
	map<pair<int,int>, bool> expected_edges;
	for (int i = 0; i < npart; i++)
		expected_edges[ekey(pid[i], pid[(i + 1) % npart])] = true;
	for (map<pair<int,int>, vector<int> >::iterator it = inc.begin();
	     it != inc.end(); ++it) {
		const point &pa = m->vertices[it->first.first];
		const point &pb = m->vertices[it->first.second];
		float da, db;
		polyline_locate(part, pa, da);
		polyline_locate(part, pb, db);
		if (da <= tol && db <= tol) {
			if (!expected_edges.count(it->first))
				return false;
		}
	}

	// Manifold: no edge used by more than two faces.
	for (map<pair<int,int>, vector<int> >::iterator it = inc.begin();
	     it != inc.end(); ++it) {
		if (it->second.size() > 2)
			return false;
	}

	// old_to_new: coincident loop vertices weld together, distinct seam
	// positions stay distinct, non-loop vertices are never merged.
	map<int, vector<int> > reverse;
	for (int v = 0; v < (int)res.old_to_new.size(); v++)
		reverse[res.old_to_new[v]].push_back(v);
	vector<char> inloop(res.old_to_new.size(), 0);
	for (size_t i = 0; i < loopA.size(); i++) inloop[loopA[i]] = 1;
	for (size_t i = 0; i < loopB.size(); i++) inloop[loopB[i]] = 1;
	for (map<int, vector<int> >::iterator it = reverse.begin();
	     it != reverse.end(); ++it) {
		for (size_t k = 0; k < it->second.size(); k++) {
			// A non-loop vertex must never be welded to anything
			if (!inloop[it->second[k]] && it->second.size() != 1)
				return false;
		}
	}
	// Welded groups must match the partition positions
	for (int i = 0; i < npart; i++) {
		vector<int> group;
		for (size_t k = 0; k < loopA.size(); k++) {
			int v = loopA[k];
			if (dist(m->vertices[res.old_to_new[v]], part[i]) <= tol)
				group.push_back(v);
		}
		for (size_t k = 0; k < loopB.size(); k++) {
			int v = loopB[k];
			if (dist(m->vertices[res.old_to_new[v]], part[i]) <= tol)
				group.push_back(v);
		}
		if (group.empty())
			return false;
		int common = res.old_to_new[group[0]];
		for (size_t k = 1; k < group.size(); k++) {
			if (res.old_to_new[group[k]] != common)
				return false;
		}
		if (common != pid[i])
			return false;
	}

	// Compact output, ordered by smallest source index
	int prevmin = -1;
	for (int i = 0; i < (int)m->vertices.size(); i++) {
		int minsrc = (int)res.old_to_new.size();
		for (int v = 0; v < (int)res.old_to_new.size(); v++) {
			if (res.old_to_new[v] == i)
				minsrc = min(minsrc, v);
		}
		if (minsrc <= prevmin)
			return false;
		prevmin = minsrc;
	}
	return true;
}

// ---------------------------------------------------------------------------
// Shared geometry: a skew quadrilateral seam polyline
// ---------------------------------------------------------------------------
const point C0(0, 0, 0), C1(4, 0, 0), C2(4, 3, 0), C3(0, 3, 2);
const point APEX_UP(2, 1.5f, 6), APEX_LO(2, 1.5f, -5);

vector<point> sideA_loop()
{
	vector<point> p;
	p.push_back(C0);
	p.push_back(C1);
	p.push_back(point(4, 1.5f, 0));   // extra sample on C1-C2
	p.push_back(C2);
	p.push_back(C3);
	return p;
}

vector<point> sideB_loop()
{
	// Reverse geometric direction, cyclic start at C2, extra samples on
	// different segments than side A.
	vector<point> p;
	p.push_back(C2);
	p.push_back(C1);
	p.push_back(point(3, 0, 0));
	p.push_back(point(1, 0, 0));
	p.push_back(C0);
	p.push_back(point(0, 1.5f, 1));
	p.push_back(C3);
	return p;
}

// ===========================================================================
// refinement group
// ===========================================================================

int refinement_dense()
{
	TriMesh m;
	vector<point> A = sideA_loop(), B = sideB_loop();
	int baseA = add_cap(&m, A, APEX_UP);
	int baseB = add_cap(&m, B, APEX_LO);
	vector<int> first(A.size()), second(B.size());
	for (int i = 0; i < (int)A.size(); i++) first[i] = baseA + i;
	for (int i = 0; i < (int)B.size(); i++) second[i] = baseB + i;

	vector<point> oldverts = m.vertices;
	vector<Face> oldfaces = m.faces;
	int old_nv = (int)m.vertices.size(), old_nf = (int)m.faces.size();

	SeamStitchResult res;
	TASK_CHECK(stitch_boundary_loops(&m, first, second, res));
	TASK_CHECK((int)res.old_to_new.size() == old_nv);
	TASK_CHECK((int)res.face_source.size() == (int)m.faces.size());

	TASK_CHECK(check_seam_topology(&m, A, B, first, second, res));
	TASK_CHECK(check_coverage(&m, oldverts, oldfaces, res));

	// Every original face survives in face_source
	vector<char> seenface(old_nf, 0);
	for (size_t i = 0; i < res.face_source.size(); i++) {
		TASK_CHECK(res.face_source[i] >= 0 &&
		           res.face_source[i] < old_nf);
		seenface[res.face_source[i]] = 1;
	}
	for (int i = 0; i < old_nf; i++)
		TASK_CHECK(seenface[i]);

	// Non-seam connectivity is preserved: every original edge that is not
	// on either loop still exists (remapped) in the output.
	map<pair<int,int>, vector<int> > inc;
	map<pair<int,int>, bool> directed;
	build_edge_maps(&m, inc, directed);
	vector<char> isloop(old_nv, 0);
	for (size_t i = 0; i < first.size(); i++) isloop[first[i]] = 1;
	for (size_t i = 0; i < second.size(); i++) isloop[second[i]] = 1;
	for (int f = 0; f < old_nf; f++) {
		for (int j = 0; j < 3; j++) {
			int a = oldfaces[f][j], b = oldfaces[f][NEXT_MOD3(j)];
			if (isloop[a] && isloop[b])
				continue;
			TASK_CHECK(inc.count(ekey(res.old_to_new[a],
			                          res.old_to_new[b])));
		}
	}

	// The two caps now form a closed shell: no boundary edges
	m.need_across_edge();
	int nbdy = 0;
	for (size_t f = 0; f < m.across_edge.size(); f++)
		for (int j = 0; j < 3; j++)
			if (m.across_edge[f][j] < 0)
				nbdy++;
	TASK_CHECK(nbdy == 0);

	// Welded seam positions come from the smallest contributing index
	for (size_t i = 0; i < first.size(); i++) {
		int v = first[i];
		int nv2 = res.old_to_new[v];
		// Find smallest original index at this seam position
		int smallest = v;
		for (size_t k = 0; k < second.size(); k++) {
			if (dist(oldverts[second[k]], oldverts[v]) <=
			    1e-6f * mesh_diagonal(&m) + GEOM_EPS)
				smallest = min(smallest, second[k]);
		}
		TASK_CHECK(dist(m.vertices[nv2], oldverts[smallest]) <= GEOM_EPS);
	}
	return 0;
}

int refinement_three_edge_split()
{
	// Side 1 is a single triangle whose three edges all lie on the seam;
	// side 2 is a denser fan over the same triangle.
	TriMesh m;
	point X(0, 0, 0), Y(6, 0, 0), Z(0, 5, 0);
	vector<point> A;
	A.push_back(X); A.push_back(Y); A.push_back(Z);
	int baseA = (int)m.vertices.size();
	m.vertices.push_back(X);
	m.vertices.push_back(Y);
	m.vertices.push_back(Z);
	m.faces.push_back(Face(baseA, baseA + 1, baseA + 2));
	vector<int> first;
	first.push_back(baseA);
	first.push_back(baseA + 1);
	first.push_back(baseA + 2);

	vector<point> B;
	B.push_back(Z);
	B.push_back(point(3, 2.5f, 0));
	B.push_back(Y);
	B.push_back(point(3, 0, 0));
	B.push_back(X);
	B.push_back(point(0, 2.5f, 0));
	int baseB = add_cap(&m, B, point(2, 1.7f, -4));
	vector<int> second(B.size());
	for (int i = 0; i < (int)B.size(); i++) second[i] = baseB + i;

	vector<point> oldverts = m.vertices;
	vector<Face> oldfaces = m.faces;

	SeamStitchResult res;
	TASK_CHECK(stitch_boundary_loops(&m, first, second, res));
	TASK_CHECK(check_seam_topology(&m, A, B, first, second, res));
	TASK_CHECK(check_coverage(&m, oldverts, oldfaces, res));

	// The single original triangle must have been split into several
	// sub-triangles, one per seam sub-segment on its boundary.
	int nsub = 0;
	for (size_t i = 0; i < res.face_source.size(); i++)
		if (res.face_source[i] == 0)
			nsub++;
	TASK_CHECK(nsub >= 4);

	// All three original edges got split: none survives as a single edge
	map<pair<int,int>, vector<int> > inc;
	map<pair<int,int>, bool> directed;
	build_edge_maps(&m, inc, directed);
	for (int j = 0; j < 3; j++) {
		int a = res.old_to_new[oldfaces[0][j]];
		int b = res.old_to_new[oldfaces[0][NEXT_MOD3(j)]];
		TASK_CHECK(!inc.count(ekey(a, b)));
	}
	return 0;
}

int refinement_unrelated_coincident()
{
	TriMesh m;
	vector<point> A = sideA_loop(), B = sideB_loop();
	int baseA = add_cap(&m, A, APEX_UP);
	int baseB = add_cap(&m, B, APEX_LO);
	vector<int> first(A.size()), second(B.size());
	for (int i = 0; i < (int)A.size(); i++) first[i] = baseA + i;
	for (int i = 0; i < (int)B.size(); i++) second[i] = baseB + i;

	// Separate component with vertices coincident with seam points
	int q0 = (int)m.vertices.size();
	m.vertices.push_back(C0);                 // coincides with a seam corner
	m.vertices.push_back(point(0, 0, 1));
	m.vertices.push_back(point(-1, -1, 0));
	int qf = (int)m.faces.size();
	m.faces.push_back(Face(q0, q0 + 1, q0 + 2));
	int nv_before = (int)m.vertices.size();

	SeamStitchResult res;
	TASK_CHECK(stitch_boundary_loops(&m, first, second, res));
	TASK_CHECK((int)res.old_to_new.size() == nv_before);

	// The coincident-but-unrelated vertex is not welded to the seam one
	int seam_id = res.old_to_new[first[0]];
	TASK_CHECK(res.old_to_new[q0] != seam_id);
	TASK_CHECK(dist(m.vertices[res.old_to_new[q0]], C0) <= GEOM_EPS);
	TASK_CHECK(dist(m.vertices[seam_id], C0) <= GEOM_EPS);

	// Its face is preserved untouched
	bool found = false;
	for (int f = 0; f < (int)m.faces.size(); f++) {
		if (res.face_source[f] != qf)
			continue;
		found = true;
		const Face &fc = m.faces[f];
		TASK_CHECK(fc[0] == res.old_to_new[q0]);
		TASK_CHECK(fc[1] == res.old_to_new[q0 + 1]);
		TASK_CHECK(fc[2] == res.old_to_new[q0 + 2]);
	}
	TASK_CHECK(found);
	return 0;
}

// Two boundary mouths of a single connected component.  The mouths trace the
// same curve in opposite directions and are connected by an open tube made
// from two dense interior rings and three triangulated bands.
int refinement_same_component()
{
	vector<point> A = sideA_loop(), B = sideB_loop();
	float diag = len(C3 - C0) + 3.0f;
	float tol0 = 1e-6f * diag;
	vector<point> Q = expected_partition(A, B, tol0);
	int k = (int)Q.size();
	TASK_CHECK(k >= 5);
	point nrm(0, 0, 1);
	float h = 2.0f;

	TriMesh m;
	// Two dense interior rings, one vertex per common partition position
	int r1base = (int)m.vertices.size();
	for (int i = 0; i < k; i++)
		m.vertices.push_back(Q[i] + h * nrm);
	int r2base = (int)m.vertices.size();
	for (int i = 0; i < k; i++)
		m.vertices.push_back(Q[i] + 2.0f * h * nrm);
	// Mouth A (sparse samples, direction matching Q)
	int abase = (int)m.vertices.size();
	for (int i = 0; i < (int)A.size(); i++)
		m.vertices.push_back(A[i]);
	// Mouth B (sparse samples, opposite direction)
	int bbase = (int)m.vertices.size();
	for (int i = 0; i < (int)B.size(); i++)
		m.vertices.push_back(B[i]);

	auto qindex = [&](const point &p) -> int {
		for (int i = 0; i < k; i++)
			if (dist(Q[i], p) <= tol0)
				return i;
		return -1;
	};

	// Band between a sparse mouth chain L and a dense ring R.  dir is +1
	// when the mouth follows Q's order, -1 when it is reversed.  Every
	// boundary directed edge (l_i -> l_{i+1}) is used by an emitted face,
	// so the mouth order is its face-induced boundary direction.
	auto build_band = [&](int lbase, const vector<point> &L,
	                      int rbase, int dir) {
		int n = (int)L.size();
		for (int i = 0; i < n; i++) {
			int p = qindex(L[i]);
			int q = qindex(L[(i + 1) % n]);
			TASK_CHECK(p >= 0 && q >= 0);
			int li = lbase + i;
			int ln = lbase + (i + 1) % n;
			int steps = dir > 0 ? (q - p + k) % k : (p - q + k) % k;
			TASK_CHECK(steps >= 1);
			for (int r = 0; r < steps; r++) {
				int mr = rbase + (dir > 0 ? (p + r) % k
				                          : (p - r + k) % k);
				int mn = rbase + (dir > 0 ? (p + r + 1) % k
				                          : (p - r - 1 + k) % k);
				m.faces.push_back(Face(li, mn, mr));
			}
			m.faces.push_back(Face(li, ln, rbase + q));
		}
		return 0;
	};
	build_band(abase, A, r1base, +1);
	// Middle band joining the two interior rings
	for (int i = 0; i < k; i++) {
		int a = r1base + i, ap = r1base + (i + 1) % k;
		int b = r2base + i, bp = r2base + (i + 1) % k;
		m.faces.push_back(Face(a, ap, b));
		m.faces.push_back(Face(ap, bp, b));
	}
	build_band(bbase, B, r2base, -1);

	vector<int> first(A.size()), second(B.size());
	for (int i = 0; i < (int)A.size(); i++) first[i] = abase + i;
	for (int i = 0; i < (int)B.size(); i++) second[i] = bbase + i;

	vector<point> oldverts = m.vertices;
	vector<Face> oldfaces = m.faces;

	// One connected component before stitching, with two boundary loops
	vector<int> comps, compsizes;
	find_comps(&m, comps, compsizes, false);
	TASK_CHECK(compsizes.size() == 1);

	SeamStitchResult res;
	TASK_CHECK(stitch_boundary_loops(&m, first, second, res));
	TASK_CHECK(check_seam_topology(&m, A, B, first, second, res));
	TASK_CHECK(check_coverage(&m, oldverts, oldfaces, res));

	// Still one component, and both mouths are now sealed (no boundary)
	find_comps(&m, comps, compsizes, false);
	TASK_CHECK(compsizes.size() == 1);
	m.need_across_edge();
	for (size_t f = 0; f < m.across_edge.size(); f++)
		for (int j = 0; j < 3; j++)
			TASK_CHECK(m.across_edge[f][j] >= 0);
	return 0;
}

// Equal sampling on both sides with a cyclic start shift: every seam point is
// an exact corner on both sides, so this exercises pure welding with no edge
// subdivision at all.
int refinement_equal_density()
{
	TriMesh m;
	vector<point> A = sideA_loop();
	int n = (int)A.size();
	// Geometrically reversed and cyclically shifted copy of A
	int shift = 2;
	vector<point> B(n);
	for (int i = 0; i < n; i++)
		B[i] = A[(n - 1 - i + shift + n) % n];

	int baseA = add_cap(&m, A, APEX_UP);
	int baseB = add_cap(&m, B, APEX_LO);
	vector<int> first(n), second(n);
	for (int i = 0; i < n; i++) first[i] = baseA + i;
	for (int i = 0; i < n; i++) second[i] = baseB + i;

	int old_nf = (int)m.faces.size();
	vector<point> oldverts = m.vertices;
	vector<Face> oldfaces = m.faces;

	SeamStitchResult res;
	TASK_CHECK(stitch_boundary_loops(&m, first, second, res));

	// No edge was subdivided: every original face survives exactly once
	TASK_CHECK((int)res.face_source.size() == old_nf);
	vector<char> seenface(old_nf, 0);
	for (size_t i = 0; i < res.face_source.size(); i++) {
		TASK_CHECK(res.face_source[i] >= 0 &&
		           res.face_source[i] < old_nf);
		seenface[res.face_source[i]] = 1;
	}
	for (int i = 0; i < old_nf; i++)
		TASK_CHECK(seenface[i]);

	TASK_CHECK(check_seam_topology(&m, A, B, first, second, res));
	TASK_CHECK(check_coverage(&m, oldverts, oldfaces, res));

	// Every loop vertex welded pairwise: output has 2 apex vertices left
	// beyond the shared seam corners
	TASK_CHECK((int)m.vertices.size() == n + 2);
	return 0;
}

// ===========================================================================
// attributes group
// ===========================================================================

struct SideAttr {
	Color col;
	float conf;
	unsigned flag;
	bool exact;
};

int attributes_interpolation_check()
{
	TriMesh m;
	vector<point> A = sideA_loop(), B = sideB_loop();
	int baseA = add_cap(&m, A, APEX_UP);
	int baseB = add_cap(&m, B, APEX_LO);
	vector<int> first(A.size()), second(B.size());
	for (int i = 0; i < (int)A.size(); i++) first[i] = baseA + i;
	for (int i = 0; i < (int)B.size(); i++) second[i] = baseB + i;

	int nv = (int)m.vertices.size();
	vector<Color> oldcol(nv);
	vector<float> oldconf(nv);
	vector<unsigned> oldflag(nv);
	m.colors.resize(nv);
	m.confidences.resize(nv);
	m.flags.resize(nv);
	for (int v = 0; v < nv; v++) {
		oldcol[v] = Color(0.1f * (v % 7), 0.07f * (v % 11),
		                  0.03f * (v % 13));
		oldconf[v] = 0.25f * v + 0.5f;
		oldflag[v] = 1u << (v % 30);
		m.colors[v] = oldcol[v];
		m.confidences[v] = oldconf[v];
		m.flags[v] = oldflag[v];
	}
	vector<point> oldverts = m.vertices;

	SeamStitchResult res;
	TASK_CHECK(stitch_boundary_loops(&m, first, second, res));

	float tol = 1e-6f * mesh_diagonal(&m);
	vector<point> part = expected_partition(A, B, tol);

	for (int i = 0; i < (int)part.size(); i++) {
		const point &q = part[i];
		SideAttr sa[2];
		const vector<int> *loops[2] = { &first, &second };
		for (int s = 0; s < 2; s++) {
			sa[s].exact = false;
			const vector<int> &lp = *loops[s];
			for (int k = 0; k < (int)lp.size(); k++) {
				int v = lp[k];
				if (dist(oldverts[v], q) <= tol) {
					sa[s].col = oldcol[v];
					sa[s].conf = oldconf[v];
					sa[s].flag = oldflag[v];
					sa[s].exact = true;
					break;
				}
			}
			if (sa[s].exact)
				continue;
			for (int k = 0; k < (int)lp.size(); k++) {
				int a = lp[k], b = lp[(k + 1) % lp.size()];
				float u;
				float d = seg_dist(q, oldverts[a], oldverts[b], u);
				if (d <= tol) {
					sa[s].col = Color(
						(1-u)*oldcol[a][0] + u*oldcol[b][0],
						(1-u)*oldcol[a][1] + u*oldcol[b][1],
						(1-u)*oldcol[a][2] + u*oldcol[b][2]);
					sa[s].conf = (1-u)*oldconf[a] + u*oldconf[b];
					sa[s].flag = oldflag[a] | oldflag[b];
					break;
				}
			}
		}
		Color expcol(0.5f*(sa[0].col[0]+sa[1].col[0]),
		             0.5f*(sa[0].col[1]+sa[1].col[1]),
		             0.5f*(sa[0].col[2]+sa[1].col[2]));
		float expconf = 0.5f * (sa[0].conf + sa[1].conf);
		unsigned expflag = sa[0].flag | sa[1].flag;

		int nid = nearest_vertex(&m, q);
		TASK_CHECK(dist(m.vertices[nid], q) <= tol);
		for (int k = 0; k < 3; k++)
			TASK_CHECK(fabsf(m.colors[nid][k] - expcol[k]) <= 1e-4f);
		TASK_CHECK(fabsf(m.confidences[nid] - expconf) <= 1e-4f);
		TASK_CHECK(m.flags[nid] == expflag);
	}

	// Non-seam vertices keep their exact attributes
	vector<char> inloop(nv, 0);
	for (size_t i = 0; i < first.size(); i++) inloop[first[i]] = 1;
	for (size_t i = 0; i < second.size(); i++) inloop[second[i]] = 1;
	for (int v = 0; v < nv; v++) {
		if (inloop[v])
			continue;
		int nid = res.old_to_new[v];
		TASK_CHECK(m.colors[nid] == oldcol[v]);
		TASK_CHECK(m.confidences[nid] == oldconf[v]);
		TASK_CHECK(m.flags[nid] == oldflag[v]);
	}
	return 0;
}

int attributes_empty_stay_empty()
{
	TriMesh m;
	vector<point> A = sideA_loop(), B = sideB_loop();
	int baseA = add_cap(&m, A, APEX_UP);
	int baseB = add_cap(&m, B, APEX_LO);
	vector<int> first(A.size()), second(B.size());
	for (int i = 0; i < (int)A.size(); i++) first[i] = baseA + i;
	for (int i = 0; i < (int)B.size(); i++) second[i] = baseB + i;

	TASK_CHECK(m.colors.empty() && m.confidences.empty() &&
	           m.flags.empty());
	SeamStitchResult res;
	TASK_CHECK(stitch_boundary_loops(&m, first, second, res));
	TASK_CHECK(m.colors.empty());
	TASK_CHECK(m.confidences.empty());
	TASK_CHECK(m.flags.empty());
	return 0;
}

// ===========================================================================
// state group
// ===========================================================================

int state_cache_rebuild()
{
	TriMesh m;
	vector<point> A = sideA_loop(), B = sideB_loop();
	int baseA = add_cap(&m, A, APEX_UP);
	int baseB = add_cap(&m, B, APEX_LO);
	vector<int> first(A.size()), second(B.size());
	for (int i = 0; i < (int)A.size(); i++) first[i] = baseA + i;
	for (int i = 0; i < (int)B.size(); i++) second[i] = baseB + i;

	// Populate every lazy cache first
	m.need_normals();
	m.need_curvatures();
	m.need_dcurv();
	m.need_pointareas();
	m.need_neighbors();
	m.need_adjacentfaces();
	m.need_across_edge();
	m.need_tstrips();
	m.need_bbox();
	m.need_bsphere();
	m.resize_grid(3, 3);
	for (size_t i = 0; i < m.grid.size(); i++)
		m.grid[i] = (int)(i % m.vertices.size());
	m.flag_curr = 42;

	SeamStitchResult res;
	TASK_CHECK(stitch_boundary_loops(&m, first, second, res));

	// Everything derived must be invalidated
	TASK_CHECK(m.normals.empty());
	TASK_CHECK(m.pdir1.empty() && m.pdir2.empty());
	TASK_CHECK(m.curv1.empty() && m.curv2.empty());
	TASK_CHECK(m.dcurv.empty());
	TASK_CHECK(m.pointareas.empty() && m.cornerareas.empty());
	TASK_CHECK(m.neighbors.empty());
	TASK_CHECK(m.adjacentfaces.empty());
	TASK_CHECK(m.across_edge.empty());
	TASK_CHECK(m.tstrips.empty());
	TASK_CHECK(m.grid.empty());
	TASK_CHECK(m.grid_width == -1 && m.grid_height == -1);
	TASK_CHECK(!m.bbox.valid);
	TASK_CHECK(!m.bsphere.valid);
	TASK_CHECK(m.flag_curr == 42);

	// Rebuild from the new mesh and sanity-check the structures
	m.need_normals();
	m.need_curvatures();
	m.need_dcurv();
	m.need_pointareas();
	m.need_neighbors();
	m.need_adjacentfaces();
	m.need_across_edge();
	m.need_tstrips();
	m.need_bbox();
	m.need_bsphere();
	int nv = (int)m.vertices.size();
	TASK_CHECK((int)m.normals.size() == nv);
	TASK_CHECK((int)m.pdir1.size() == nv && (int)m.curv1.size() == nv);
	TASK_CHECK((int)m.dcurv.size() == nv);
	TASK_CHECK((int)m.pointareas.size() == nv &&
	           (int)m.cornerareas.size() == (int)m.faces.size());
	TASK_CHECK((int)m.neighbors.size() == nv);
	TASK_CHECK((int)m.adjacentfaces.size() == nv);
	TASK_CHECK((int)m.across_edge.size() == (int)m.faces.size());
	TASK_CHECK(!m.tstrips.empty());
	TASK_CHECK(m.bbox.valid && m.bsphere.valid);

	// Bounding box matches an independent recomputation
	point bmin = m.vertices[0], bmax = m.vertices[0];
	for (int i = 1; i < nv; i++)
		for (int k = 0; k < 3; k++) {
			bmin[k] = min(bmin[k], m.vertices[i][k]);
			bmax[k] = max(bmax[k], m.vertices[i][k]);
		}
	for (int k = 0; k < 3; k++) {
		TASK_CHECK(fabsf(m.bbox.min[k] - bmin[k]) <= GEOM_EPS);
		TASK_CHECK(fabsf(m.bbox.max[k] - bmax[k]) <= GEOM_EPS);
	}
	// Bounding sphere actually contains every vertex
	for (int i = 0; i < nv; i++)
		TASK_CHECK(dist(m.vertices[i], m.bsphere.center) <=
		           m.bsphere.r + GEOM_EPS);
	// Rebuilt adjacency describes a closed manifold
	for (size_t f = 0; f < m.across_edge.size(); f++)
		for (int j = 0; j < 3; j++)
			TASK_CHECK(m.across_edge[f][j] >= 0);
	return 0;
}

// Checksum of mesh contents used to prove failed calls change nothing
long long mesh_checksum(const TriMesh &m)
{
	long long h = (long long)m.vertices.size() * 1000003 +
	              (long long)m.faces.size() * 9176;
	for (size_t i = 0; i < m.vertices.size(); i++)
		for (int k = 0; k < 3; k++) {
			float x = m.vertices[i][k];
			int bits;
			memcpy(&bits, &x, sizeof(bits));
			h = h * 131 + bits;
		}
	for (size_t i = 0; i < m.faces.size(); i++)
		for (int k = 0; k < 3; k++)
			h = h * 17 + m.faces[i][k];
	h += (long long)m.colors.size() * 7 +
	     (long long)m.confidences.size() * 11 +
	     (long long)m.flags.size() * 13;
	return h;
}

int state_failures_and_recovery()
{
	TriMesh m;
	vector<point> A = sideA_loop(), B = sideB_loop();
	int baseA = add_cap(&m, A, APEX_UP);
	int baseB = add_cap(&m, B, APEX_LO);
	vector<int> first(A.size()), second(B.size());
	for (int i = 0; i < (int)A.size(); i++) first[i] = baseA + i;
	for (int i = 0; i < (int)B.size(); i++) second[i] = baseB + i;
	int nv = (int)m.vertices.size();

	SeamStitchResult res;
	res.old_to_new.push_back(-7);
	res.old_to_new.push_back(-8);
	res.face_source.push_back(-9);
	long long before = mesh_checksum(m);

	// NULL mesh
	TASK_CHECK(!stitch_boundary_loops(NULL, first, second, res));
	// Out-of-range index
	{
		vector<int> bad = first;
		bad[0] = nv;
		TASK_CHECK(!stitch_boundary_loops(&m, bad, second, res));
	}
	// Repeated loop point
	{
		vector<int> bad = first;
		bad[1] = bad[0];
		TASK_CHECK(!stitch_boundary_loops(&m, bad, second, res));
	}
	// Loop too short
	{
		vector<int> bad(first.begin(), first.begin() + 2);
		TASK_CHECK(!stitch_boundary_loops(&m, bad, second, res));
	}
	// Shared index between the two loops
	{
		vector<int> bad = second;
		bad[0] = first[0];
		TASK_CHECK(!stitch_boundary_loops(&m, first, bad, res));
	}
	// Not a boundary loop: consecutive vertices with no face edge
	{
		vector<int> bad = first;
		swap(bad[1], bad[2]);
		TASK_CHECK(!stitch_boundary_loops(&m, bad, second, res));
	}
	// Geometry mismatch: move a loop vertex
	{
		TriMesh m2 = m;
		m2.vertices[second[1]] += point(0.02f, 0, 0);
		TASK_CHECK(!stitch_boundary_loops(&m2, first, second, res));
	}
	// Illegal attribute length
	{
		TriMesh m2 = m;
		m2.colors.resize(nv + 1);
		TASK_CHECK(!stitch_boundary_loops(&m2, first, second, res));
	}
	// Same geometric direction: both loops traverse the curve the same way
	{
		TriMesh m3;
		vector<point> fwdA = sideA_loop();
		vector<point> fwdB = sideA_loop();   // identical order/direction
		int bA = add_cap(&m3, fwdA, APEX_UP);
		int bB = add_cap(&m3, fwdB, APEX_LO);
		vector<int> f1(fwdA.size()), f2(fwdB.size());
		for (int i = 0; i < (int)fwdA.size(); i++) {
			f1[i] = bA + i;
			f2[i] = bB + i;
		}
		TASK_CHECK(!stitch_boundary_loops(&m3, f1, f2, res));
	}

	// Mesh and result are untouched after every rejected call
	TASK_CHECK(mesh_checksum(m) == before);
	TASK_CHECK(res.old_to_new.size() == 2);
	TASK_CHECK(res.old_to_new[0] == -7 && res.old_to_new[1] == -8);
	TASK_CHECK(res.face_source.size() == 1 && res.face_source[0] == -9);

	// A valid stitch still works afterwards, on the very same mesh object
	// that just suffered the rejected calls (its contents were preserved).
	SeamStitchResult r2;
	TASK_CHECK(stitch_boundary_loops(&m, first, second, r2));
	TriMesh &ok = m;
	(void)ok;
	ok.need_across_edge();
	int nbdy = 0;
	for (size_t f = 0; f < ok.across_edge.size(); f++)
		for (int j = 0; j < 3; j++)
			if (ok.across_edge[f][j] < 0)
				nbdy++;
	TASK_CHECK(nbdy == 0);
	return 0;
}

} // anonymous namespace

const struct task_case task_cases[] = {
	{ "refinement", "dense_polylines",          refinement_dense },
	{ "refinement", "three_edge_split",         refinement_three_edge_split },
	{ "refinement", "unrelated_coincident",     refinement_unrelated_coincident },
	{ "refinement", "same_component_two_loops", refinement_same_component },
	{ "refinement", "equal_density_welding",    refinement_equal_density },
	{ "attributes", "interpolated_attributes",  attributes_interpolation_check },
	{ "attributes", "empty_attributes",         attributes_empty_stay_empty },
	{ "state",      "cache_rebuild",            state_cache_rebuild },
	{ "state",      "failures_then_recover",    state_failures_and_recovery },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
