/*
Szymon Rusinkiewicz
Princeton University

seam_stitch.cc
Stitch together two boundary loops that trace the same closed piecewise-
linear space curve but carry different sample points.  Unlike join()/shared(),
which only weld coincident vertices, this also splits the long edges of
either side at the sample points of the other side, so that every segment of
the common seam becomes a single real indexed edge with opposite-oriented
faces on its two sides (no T-junctions).

Conventions
-----------
- first and second are complete boundary loops (first point not repeated,
  at least 3 points each), oriented along the boundary direction induced by
  their incident faces.  Geometrically the two loops trace the same simple
  closed polyline, in opposite directions; their start points may differ.
- Coincidence and collinearity use a distance tolerance of 1e-6 times the
  bounding-box diagonal L of the mesh.
- Welded seam positions take the coordinates of the smallest contributing
  original vertex index; all other vertices keep their coordinates.  Output
  vertices are compacted in ascending order of their smallest source index.
- colors / confidences / flags are either empty or have one entry per input
  vertex.  Continuous attributes of a seam point are linearly interpolated
  by edge length on each side, then averaged equally across the two sides;
  a side that hits an original vertex contributes that vertex's value
  directly (and, for flags, only that vertex's bits are OR-ed in).
- On success all derived caches are invalidated, while user attributes and
  flag_curr are preserved.
*/


#include "TriMesh.h"
#include "TriMesh_algo.h"
#include <algorithm>
#include <cmath>
#include <map>
#include <utility>
#include <vector>
using namespace std;


namespace trimesh {

namespace {

// One sample position on the common seam partition
struct SeamPoint {
	point p;                 // geometric position
	int sources[2];          // contributing original vertex per side, or -1
};

// One directed edge of a boundary loop, with accumulated arc length
struct LoopEdge {
	int v0, v1;
	double t0, t1;           // arc-length parameters of the endpoints
};

// One raw partition entry before merging coincident samples
struct PartitionEntry {
	double t;                // arc-length parameter on loop 0
	int src0, src1;          // contributing vertex per side, or -1
};

// Is p finite in every component?
static bool finite_point(const point &p)
{
	return isfinite((double)p[0]) && isfinite((double)p[1]) &&
	       isfinite((double)p[2]);
}

// Squared 3D distance, computed in double precision
static inline double ddist2(const point &a, const point &b)
{
	double dx = (double)a[0] - b[0];
	double dy = (double)a[1] - b[1];
	double dz = (double)a[2] - b[2];
	return dx*dx + dy*dy + dz*dz;
}

// Distance from p to segment (a,b), together with the parameter t in [0,1]
static double point_seg_dist(const point &p, const point &a, const point &b,
                             double &t)
{
	double abx = (double)b[0] - a[0];
	double aby = (double)b[1] - a[1];
	double abz = (double)b[2] - a[2];
	double apx = (double)p[0] - a[0];
	double apy = (double)p[1] - a[1];
	double apz = (double)p[2] - a[2];
	double denom = abx*abx + aby*aby + abz*abz;
	t = denom > 0.0 ? (apx*abx + apy*aby + apz*abz) / denom : 0.0;
	if (t < 0.0) t = 0.0;
	else if (t > 1.0) t = 1.0;
	double qx = (double)a[0] + t * abx;
	double qy = (double)a[1] + t * aby;
	double qz = (double)a[2] + t * abz;
	double dx = (double)p[0] - qx;
	double dy = (double)p[1] - qy;
	double dz = (double)p[2] - qz;
	return sqrt(dx*dx + dy*dy + dz*dz);
}

} // anonymous namespace


// ---------------------------------------------------------------------------
// Main entry point
// ---------------------------------------------------------------------------

bool stitch_boundary_loops(TriMesh *mesh,
                           const vector<int> &first,
                           const vector<int> &second,
                           SeamStitchResult &result)
{
	if (!mesh)
		return false;

	const int nv = (int)mesh->vertices.size();
	const int nf = (int)mesh->faces.size();

	// ---- Basic argument checks (no caches are touched) -------------------
	if (first.size() < 3 || second.size() < 3)
		return false;
	for (size_t i = 0; i < first.size(); i++) {
		if (first[i] < 0 || first[i] >= nv)
			return false;
	}
	for (size_t i = 0; i < second.size(); i++) {
		if (second[i] < 0 || second[i] >= nv)
			return false;
	}
	{
		vector<char> seen(nv, 0);
		for (size_t i = 0; i < first.size(); i++) {
			if (seen[first[i]])
				return false;   // repeated loop point
			seen[first[i]] = 1;
		}
		for (size_t i = 0; i < second.size(); i++) {
			if (seen[second[i]])
				return false;   // loops share an index
			seen[second[i]] = 1;
		}
	}
	if (mesh->colors.size() != 0 && mesh->colors.size() != (size_t)nv)
		return false;
	if (mesh->confidences.size() != 0 &&
	    mesh->confidences.size() != (size_t)nv)
		return false;
	if (mesh->flags.size() != 0 && mesh->flags.size() != (size_t)nv)
		return false;
	for (int i = 0; i < nv; i++) {
		if (!finite_point(mesh->vertices[i]))
			return false;
	}

	// ---- Scale: bounding-box diagonal of all input coordinates -----------
	double L = 0.0;
	{
		point bmin = mesh->vertices[0], bmax = mesh->vertices[0];
		for (int i = 1; i < nv; i++) {
			const point &p = mesh->vertices[i];
			for (int k = 0; k < 3; k++) {
				if (p[k] < bmin[k]) bmin[k] = p[k];
				if (p[k] > bmax[k]) bmax[k] = p[k];
			}
		}
		L = len(vec(bmax - bmin));
	}
	if (!(L >= 0.1 && L <= 100.0))
		return false;
	const double tol = 1e-6 * L;

	// ---- Build undirected edge incidence directly from faces -------------
	// No lazy cache is populated: neighbors/across_edge stay untouched.
	map< pair<int,int>, vector<int> > edge_faces;
	for (int f = 0; f < nf; f++) {
		const TriMesh::Face &fc = mesh->faces[f];
		if (fc[0] == fc[1] || fc[1] == fc[2] || fc[2] == fc[0])
			return false;   // degenerate face
		for (int j = 0; j < 3; j++) {
			int a = fc[j], b = fc[NEXT_MOD3(j)];
			if (a > b) swap(a, b);
			edge_faces[make_pair(a, b)].push_back(f);
		}
	}
	for (map< pair<int,int>, vector<int> >::iterator it =
	     edge_faces.begin(); it != edge_faces.end(); ++it) {
		if (it->second.size() > 2)
			return false;   // non-manifold edge
	}

	// ---- Validate the two loops as complete oriented boundary loops ------
	// For every cyclic directed pair (a,b) of a loop, the undirected edge
	// {a,b} must exist, be a boundary edge (one incident face), and be
	// traversed in the face-induced boundary direction, i.e. the face
	// itself uses the directed edge (a,b).
	const vector<int> *loops[2] = { &first, &second };
	for (int s = 0; s < 2; s++) {
		const vector<int> &lp = *loops[s];
		int n = (int)lp.size();
		for (int i = 0; i < n; i++) {
			int a = lp[i], b = lp[(i + 1) % n];
			int ua = a, ub = b;
			if (ua > ub) swap(ua, ub);
			map< pair<int,int>, vector<int> >::iterator it =
				edge_faces.find(make_pair(ua, ub));
			if (it == edge_faces.end() || it->second.size() != 1)
				return false;   // not a boundary edge / loop not closed
			int f = it->second[0];
			const TriMesh::Face &fc = mesh->faces[f];
			int ia = fc.indexof(a);
			if (ia < 0 || fc[NEXT_MOD3(ia)] != b)
				return false;   // wrong orientation relative to its face
		}
	}

	// ---- Arc-length parameterization of both loops -----------------------
	vector<LoopEdge> ledges[2];
	double total_len[2] = { 0.0, 0.0 };
	for (int s = 0; s < 2; s++) {
		const vector<int> &lp = *loops[s];
		int n = (int)lp.size();
		ledges[s].resize(n);
		double t = 0.0;
		for (int i = 0; i < n; i++) {
			int v0 = lp[i], v1 = lp[(i + 1) % n];
			double el = sqrt(ddist2(mesh->vertices[v0],
			                        mesh->vertices[v1]));
			if (!(el > 0.0))
				return false;   // zero-length / folded segment
			ledges[s][i].v0 = v0;
			ledges[s][i].v1 = v1;
			ledges[s][i].t0 = t;
			t += el;
			ledges[s][i].t1 = t;
		}
		total_len[s] = t;
	}

	// ---- Locate every vertex of each loop on the other loop --------------
	// loc[s][i] is the arc-length parameter (on loop 1-s) of the closest
	// point of that polyline to loop s vertex i.
	vector<double> loc[2];
	loc[0].resize(first.size());
	loc[1].resize(second.size());
	for (int s = 0; s < 2; s++) {
		const vector<int> &lp = *loops[s];
		const vector<LoopEdge> &other = ledges[1 - s];
		for (size_t i = 0; i < lp.size(); i++) {
			const point &p = mesh->vertices[lp[i]];
			double bestd = 1e300, bestt = 0.0;
			int beste = -1;
			for (size_t e = 0; e < other.size(); e++) {
				double u;
				double d = point_seg_dist(p,
					mesh->vertices[other[e].v0],
					mesh->vertices[other[e].v1], u);
				if (d < bestd) {
					bestd = d;
					beste = (int)e;
					bestt = u;
				}
			}
			if (beste < 0 || bestd > tol)
				return false;   // geometry does not coincide
			loc[s][i] = other[beste].t0 +
			            bestt * (other[beste].t1 - other[beste].t0);
		}
	}

	// ---- Build the common seam partition ---------------------------------
	// Every sample (of either loop) becomes an entry parameterized along
	// loop 0; coincident samples are then merged.  Traversal follows loop
	// 0's direction; because the boundary directions are opposite in space,
	// the loop-1 subsequence comes out as a rotation of reversed(second).
	vector<PartitionEntry> entries;
	entries.reserve(first.size() + second.size());
	for (int i = 0; i < (int)first.size(); i++)
		entries.push_back(PartitionEntry{ledges[0][i].t0, first[i], -1});
	for (int j = 0; j < (int)second.size(); j++) {
		double t = loc[1][j];
		// A projection wrapped onto the closing corner belongs with the
		// entry at parameter 0.
		if (t > total_len[0] - tol &&
		    sqrt(ddist2(mesh->vertices[second[j]],
		                mesh->vertices[first[0]])) <= tol)
			t = 0.0;
		entries.push_back(PartitionEntry{t, -1, second[j]});
	}
	sort(entries.begin(), entries.end(),
	     [](const PartitionEntry &a, const PartitionEntry &b) {
		return a.t < b.t;
	     });

	vector<SeamPoint> seam;
	for (size_t i = 0; i < entries.size(); i++) {
		const PartitionEntry &e = entries[i];
		// Merge with the previous entry if they describe the same point
		if (!seam.empty()) {
			SeamPoint &last = seam.back();
			int ref0 = last.sources[0] >= 0 ? last.sources[0] :
			           last.sources[1];
			int ref1 = e.src0 >= 0 ? e.src0 : e.src1;
			if (sqrt(ddist2(mesh->vertices[ref0],
			                mesh->vertices[ref1])) <= tol) {
				if (e.src0 >= 0) {
					if (last.sources[0] >= 0)
						return false;
					last.sources[0] = e.src0;
				}
				if (e.src1 >= 0) {
					if (last.sources[1] >= 0)
						return false;
					last.sources[1] = e.src1;
				}
				continue;
			}
		}
		SeamPoint sp;
		sp.sources[0] = e.src0;
		sp.sources[1] = e.src1;
		int ref = e.src0 >= 0 ? e.src0 : e.src1;
		sp.p = mesh->vertices[ref];
		seam.push_back(sp);
	}

	int nseam = (int)seam.size();
	if (nseam < 3)
		return false;

	// Every loop vertex must appear exactly once in the partition
	{
		int used0 = 0, used1 = 0;
		for (int i = 0; i < nseam; i++) {
			if (seam[i].sources[0] >= 0) used0++;
			if (seam[i].sources[1] >= 0) used1++;
		}
		if (used0 != (int)first.size() ||
		    used1 != (int)second.size())
			return false;
	}

	// ---- Check that the two loop directions are opposite in space --------
	// In partition traversal order, the subsequence of loop-1 source
	// vertices must be a cyclic rotation of reversed(second).
	{
		vector<int> order1;
		order1.reserve(second.size());
		for (int i = 0; i < nseam; i++) {
			if (seam[i].sources[1] >= 0)
				order1.push_back(seam[i].sources[1]);
		}
		int n1 = (int)second.size();
		if ((int)order1.size() != n1)
			return false;
		bool ok = false;
		for (int shift = 0; shift < n1 && !ok; shift++) {
			ok = true;
			for (int j = 0; j < n1; j++) {
				int want = second[(n1 - j + shift) % n1];
				if (order1[j] != want) {
					ok = false;
					break;
				}
			}
		}
		if (!ok)
			return false;   // loops run the same way
	}

	// ---- Consecutive partition points must be distinct -------------------
	for (int i = 0; i < nseam; i++) {
		if (ddist2(seam[i].p, seam[(i + 1) % nseam].p) <= sqr(tol))
			return false;
	}

	// ---- Assign output vertex ids ----------------------------------------
	// Every seam point welds its contributing vertices onto the smallest
	// contributing original index.  Output vertices are the representatives,
	// compacted in ascending index order.
	vector<int> root(nv, -1);
	for (int i = 0; i < nseam; i++) {
		int a = seam[i].sources[0];
		int b = seam[i].sources[1];
		int r = nv;
		if (a >= 0) r = min(r, a);
		if (b >= 0) r = min(r, b);
		if (a >= 0) root[a] = r;
		if (b >= 0) root[b] = r;
	}
	for (int v = 0; v < nv; v++) {
		if (root[v] < 0)
			root[v] = v;
	}
	vector<int> reps;
	for (int v = 0; v < nv; v++) {
		if (root[v] == v)
			reps.push_back(v);
	}
	int out_nv = (int)reps.size();
	vector<int> compact(nv, -1);
	for (int i = 0; i < out_nv; i++)
		compact[reps[i]] = i;
	vector<int> old_to_new(nv, -1);
	for (int v = 0; v < nv; v++) {
		old_to_new[v] = compact[root[v]];
		if (old_to_new[v] < 0)
			return false;
	}

	// ---- Output vertices and per-vertex attributes -----------------------
	bool have_col = !mesh->colors.empty();
	bool have_conf = !mesh->confidences.empty();
	bool have_flags = !mesh->flags.empty();

	vector<point> out_verts(out_nv);
	vector<Color> out_col(have_col ? out_nv : 0);
	vector<float> out_conf(have_conf ? out_nv : 0);
	vector<unsigned> out_flags(have_flags ? out_nv : 0);

	// Representatives keep their own coordinates (hence welded seam points
	// take the position of the smallest source index).
	for (int i = 0; i < out_nv; i++)
		out_verts[i] = mesh->vertices[reps[i]];
	// Non-seam attributes carry over; seam entries are overwritten below.
	if (have_col)
		for (int i = 0; i < out_nv; i++)
			out_col[i] = mesh->colors[reps[i]];
	if (have_conf)
		for (int i = 0; i < out_nv; i++)
			out_conf[i] = mesh->confidences[reps[i]];
	if (have_flags)
		for (int i = 0; i < out_nv; i++)
			out_flags[i] = mesh->flags[reps[i]];

	// Locate a seam point on side s.  If the side contributes an actual
	// vertex for it, returns that vertex; otherwise returns the loop edge
	// (ea,eb) and the length fraction w in [0,1].
	auto locate_seam_on_side = [&](int s, const SeamPoint &sp,
	                               int &ea, int &eb, double &w) -> bool {
		const vector<int> &lp = *loops[s];
		int n = (int)lp.size();
		if (sp.sources[s] >= 0) {
			ea = eb = sp.sources[s];
			w = 0.0;
			return true;
		}
		double bestd = 1e300, bestw = 0.0;
		int besta = -1, bestb = -1;
		for (int i = 0; i < n; i++) {
			int a = lp[i], b = lp[(i + 1) % n];
			double u;
			double d = point_seg_dist(sp.p, mesh->vertices[a],
			                         mesh->vertices[b], u);
			if (d < bestd) {
				bestd = d; bestw = u; besta = a; bestb = b;
			}
		}
		if (bestd > tol || besta < 0)
			return false;
		ea = besta; eb = bestb; w = bestw;
		return true;
	};

	for (int si = 0; si < nseam; si++) {
		const SeamPoint &sp = seam[si];
		int outid = old_to_new[sp.sources[0] >= 0 ?
		                       sp.sources[0] : sp.sources[1]];

		int ea[2], eb[2];
		double w[2];
		for (int s = 0; s < 2; s++) {
			if (!locate_seam_on_side(s, sp, ea[s], eb[s], w[s]))
				return false;
		}

		if (have_col) {
			Color cv[2];
			for (int s = 0; s < 2; s++) {
				if (sp.sources[s] >= 0) {
					cv[s] = mesh->colors[sp.sources[s]];
				} else {
					float wa = (float)(1.0 - w[s]);
					float wb = (float)w[s];
					cv[s] = Color(wa * mesh->colors[ea[s]][0] +
					                wb * mesh->colors[eb[s]][0],
					              wa * mesh->colors[ea[s]][1] +
					                wb * mesh->colors[eb[s]][1],
					              wa * mesh->colors[ea[s]][2] +
					                wb * mesh->colors[eb[s]][2]);
				}
			}
			out_col[outid] = Color(0.5f * (cv[0][0] + cv[1][0]),
			                       0.5f * (cv[0][1] + cv[1][1]),
			                       0.5f * (cv[0][2] + cv[1][2]));
		}
		if (have_conf) {
			float cv[2];
			for (int s = 0; s < 2; s++) {
				if (sp.sources[s] >= 0)
					cv[s] = mesh->confidences[sp.sources[s]];
				else
					cv[s] = (float)((1.0 - w[s]) *
					                mesh->confidences[ea[s]] +
					                w[s] * mesh->confidences[eb[s]]);
			}
			out_conf[outid] = 0.5f * (cv[0] + cv[1]);
		}
		if (have_flags) {
			unsigned fv = 0;
			for (int s = 0; s < 2; s++) {
				if (sp.sources[s] >= 0)
					fv |= mesh->flags[sp.sources[s]];
				else
					fv |= mesh->flags[ea[s]] | mesh->flags[eb[s]];
			}
			out_flags[outid] = fv;
		}
	}

	// ---- For each original boundary directed edge, build the ordered -----
	// chain of output vertex ids along the face-induced boundary direction.
	map< pair<int,int>, vector<int> > bdy_chain;
	for (int s = 0; s < 2; s++) {
		const vector<int> &lp = *loops[s];
		int n = (int)lp.size();
		for (int i = 0; i < n; i++) {
			int a = lp[i], b = lp[(i + 1) % n];
			vector< pair<double,int> > along;
			along.push_back(make_pair(0.0, old_to_new[a]));
			along.push_back(make_pair(1.0, old_to_new[b]));
			for (int si = 0; si < nseam; si++) {
				const SeamPoint &sp = seam[si];
				if (sp.sources[s] >= 0)
					continue;   // endpoint, already present
				int ea2, eb2;
				double w2;
				if (!locate_seam_on_side(s, sp, ea2, eb2, w2))
					return false;
				if (ea2 == a && eb2 == b) {
					int outid = old_to_new[
						sp.sources[0] >= 0 ?
						sp.sources[0] : sp.sources[1]];
					along.push_back(make_pair(w2, outid));
				}
			}
			sort(along.begin(), along.end());
			vector<int> chain;
			for (size_t k = 0; k < along.size(); k++) {
				// Distinct seam samples may have welded onto the same
				// output vertex: keep each output id only once.
				if (!chain.empty() && chain.back() == along[k].second)
					continue;
				chain.push_back(along[k].second);
			}
			bdy_chain[make_pair(a, b)] = chain;
		}
	}

	// ---- Triangulate every face ------------------------------------------
	vector<TriMesh::Face> out_faces;
	vector<int> out_face_source;
	out_faces.reserve(nf + 2 * nseam);
	out_face_source.reserve(nf + 2 * nseam);

	auto emit_face = [&](int a, int b, int c) -> bool {
		if (a == b || b == c || c == a)
			return false;
		if (len2(trinorm(out_verts[a], out_verts[b], out_verts[c])) <= 0.0f)
			return false;   // zero-area triangle
		out_faces.push_back(TriMesh::Face(a, b, c));
		return true;
	};

	for (int f = 0; f < nf; f++) {
		const TriMesh::Face &fc = mesh->faces[f];

		// Boundary polygon of the face in its own winding order, with the
		// seam partition points inserted along any split edge.
		vector<int> edge_pts[3];
		int ncut = 0;
		for (int j = 0; j < 3; j++) {
			int a = fc[j], b = fc[NEXT_MOD3(j)];
			map< pair<int,int>, vector<int> >::iterator it =
				bdy_chain.find(make_pair(a, b));
			if (it == bdy_chain.end()) {
				edge_pts[j].push_back(old_to_new[a]);
				edge_pts[j].push_back(old_to_new[b]);
			} else {
				edge_pts[j] = it->second;
				ncut += (int)edge_pts[j].size() - 2;
			}
		}

		if (ncut == 0) {
			// Untouched face: preserved exactly once
			if (!emit_face(old_to_new[fc[0]], old_to_new[fc[1]],
			               old_to_new[fc[2]]))
				return false;
			out_face_source.push_back(f);
			continue;
		}

		vector<int> poly;
		for (int j = 0; j < 3; j++) {
			const vector<int> &ep = edge_pts[j];
			for (size_t k = 0; k + 1 < ep.size(); k++) {
				// Adjacent edge chains share their corner: never emit the
				// same output vertex twice in a row.
				if (!poly.empty() && poly.back() == ep[k])
					continue;
				poly.push_back(ep[k]);
			}
		}
		if (poly.size() > 1 && poly.front() == poly.back())
			poly.pop_back();
		int np = (int)poly.size();
		if (np < 3)
			return false;

		// Weakly convex polygon (a triangle with extra collinear points on
		// its edges): triangulate by ear clipping, skipping collinear ears,
		// so no zero-area triangles are produced.
		vector<int> prev(np), next(np);
		for (int i = 0; i < np; i++) {
			prev[i] = i - 1;
			next[i] = i + 1;
		}
		prev[0] = np - 1;
		next[np - 1] = 0;
		int alive = np;
		int guard = 0;
		while (alive > 3) {
			bool clipped = false;
			for (int i = 0; i < np; i++) {
				if (prev[i] < 0)
					continue;
				int ip = prev[i], in = next[i];
				vec n = trinorm(out_verts[poly[ip]],
				                out_verts[poly[i]],
				                out_verts[poly[in]]);
				if (len2(n) <= 0.0f)
					continue;   // collinear ear: leave for later
				if (!emit_face(poly[ip], poly[i], poly[in]))
					return false;
				out_face_source.push_back(f);
				next[ip] = in;
				prev[in] = ip;
				prev[i] = next[i] = -1;
				alive--;
				clipped = true;
				break;
			}
			if (!clipped)
				return false;   // could not triangulate
			if (++guard > 2 * np)
				return false;
		}
		for (int i = 0; i < np; i++) {
			if (prev[i] < 0)
				continue;
			if (!emit_face(poly[prev[i]], poly[i], poly[next[i]]))
				return false;
			out_face_source.push_back(f);
			break;
		}
	}

	if ((int)out_face_source.size() != (int)out_faces.size())
		return false;

	// ---- Validate the resulting connectivity -----------------------------
	{
		map< pair<int,int>, int > edge_count;
		map< pair<int,int>, bool > oriented;
		for (size_t f = 0; f < out_faces.size(); f++) {
			const TriMesh::Face &fc = out_faces[f];
			for (int j = 0; j < 3; j++) {
				int a = fc[j], b = fc[NEXT_MOD3(j)];
				pair<int,int> key = make_pair(min(a, b), max(a, b));
				if (++edge_count[key] > 2)
					return false;   // non-manifold edge
				pair<int,int> dkey = make_pair(a, b);
				if (oriented.find(dkey) != oriented.end())
					return false;   // repeated directed edge
				oriented[dkey] = true;
			}
		}
		// Every seam sub-segment is a real edge shared by the two sides,
		// with opposite directed orientations.
		for (int si = 0; si < nseam; si++) {
			int a = old_to_new[seam[si].sources[0] >= 0 ?
			                   seam[si].sources[0] : seam[si].sources[1]];
			int b = old_to_new[
				seam[(si + 1) % nseam].sources[0] >= 0 ?
				seam[(si + 1) % nseam].sources[0] :
				seam[(si + 1) % nseam].sources[1]];
			pair<int,int> key = make_pair(min(a, b), max(a, b));
			if (edge_count[key] != 2)
				return false;
			if (oriented.find(make_pair(a, b)) == oriented.end() ||
			    oriented.find(make_pair(b, a)) == oriented.end())
				return false;
		}
		// Vertex-level manifold test: the faces around every vertex form a
		// single closed ring (interior vertex) or a single open fan
		// (boundary vertex), never several fans pinching at one point.
		map< pair<int,int>, int > directed_face;
		vector< vector<int> > faces_at(out_nv);
		for (size_t f = 0; f < out_faces.size(); f++) {
			const TriMesh::Face &fc = out_faces[f];
			for (int j = 0; j < 3; j++) {
				directed_face[make_pair(fc[j],
				                        fc[NEXT_MOD3(j)])] = (int)f;
				faces_at[fc[j]].push_back((int)f);
			}
		}
		for (int v = 0; v < out_nv; v++) {
			if (faces_at[v].empty())
				return false;
			int start = faces_at[v][0];
			// Walk forward across the edge leaving v
			int count = 0, cur = start, ends = 0;
			vector<char> visited(out_faces.size(), 0);
			while (cur >= 0) {
				if (visited[cur]) {
					if (cur != start ||
					    count != (int)faces_at[v].size())
						return false;
					cur = -2;   // closed, complete ring
					break;
				}
				visited[cur] = 1;
				count++;
				const TriMesh::Face &fc = out_faces[cur];
				int k = fc.indexof(v);
				int nxt = fc[NEXT_MOD3(k)];
				map< pair<int,int>, int >::iterator it =
					directed_face.find(make_pair(nxt, v));
				cur = (it == directed_face.end()) ? -1 : it->second;
			}
			if (cur == -1) {
				ends++;   // reached a boundary edge going forward
				// Walk backward from the start face
				cur = start;
				while (true) {
					const TriMesh::Face &fc = out_faces[cur];
					int k = fc.indexof(v);
					int prv = fc[PREV_MOD3(k)];
					map< pair<int,int>, int >::iterator it =
						directed_face.find(make_pair(v, prv));
					if (it == directed_face.end())
						break;
					cur = it->second;
					if (visited[cur] ||
					    count >= (int)faces_at[v].size())
						return false;
					visited[cur] = 1;
					count++;
				}
				ends++;   // boundary edge on the other side
			}
			if (count != (int)faces_at[v].size() || ends > 2)
				return false;
		}
		// Duplicate face check
		map< pair<int, pair<int,int> >, bool > face_seen;
		for (size_t f = 0; f < out_faces.size(); f++) {
			int a = out_faces[f][0], b = out_faces[f][1],
			    c = out_faces[f][2];
			int x = min(a, min(b, c)), z = max(a, max(b, c));
			int y = a + b + c - x - z;
			pair<int, pair<int,int> > key = make_pair(x, make_pair(y, z));
			if (face_seen.find(key) != face_seen.end())
				return false;
			face_seen[key] = true;
		}
	}

	// ---- Commit: from here on the operation cannot fail ------------------
	SeamStitchResult new_result;
	new_result.old_to_new = old_to_new;
	new_result.face_source = out_face_source;

	mesh->vertices.swap(out_verts);
	mesh->faces.swap(out_faces);
	if (have_col)
		mesh->colors.swap(out_col);
	else
		mesh->colors.clear();
	if (have_conf)
		mesh->confidences.swap(out_conf);
	else
		mesh->confidences.clear();
	if (have_flags)
		mesh->flags.swap(out_flags);
	else
		mesh->flags.clear();
	// flag_curr is deliberately preserved

	// Invalidate all derived caches; subsequent need_* calls rebuild them.
	mesh->clear_tstrips();
	mesh->clear_grid();
	mesh->clear_normals();
	mesh->clear_curvatures();
	mesh->clear_dcurv();
	mesh->clear_pointareas();
	mesh->clear_neighbors();
	mesh->clear_adjacentfaces();
	mesh->clear_across_edge();
	mesh->clear_bbox();
	mesh->clear_bsphere();

	result.old_to_new.swap(new_result.old_to_new);
	result.face_source.swap(new_result.face_source);
	return true;
}

} // namespace trimesh
