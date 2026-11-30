#ifndef SIMPLIFY_SKIN_H
#define SIMPLIFY_SKIN_H

//
// Skin-aware quadric error simplification.
//
// This header is included inside namespace Simplify (see Simplify.h), after
// vec3f, SymetricMatrix, Triangle, Vertex and Ref are declared.  Like the
// rest of this project it relies on Simplify.h being compiled by a single
// translation unit, so namespace-scope data is acceptable.
//

#include <array>
#include <vector>
#include <cstddef>
#include <stdexcept>
#include <cmath>
#include <algorithm>
#include <limits>

	// One bone influence of a vertex.
	struct Influence {
		int bone;
		double weight;
	};

	// One accepted edge collapse, recorded for the caller.
	struct SkinCollapse {
		std::vector<size_t> sources;        // original member ids, ascending
		std::array<double,3> rest_position; // actual chosen rest point
		double cost;                        // actual pulled-back quadric cost
	};

	struct SkinContext {
		// Input / output data described by the task.
		std::vector<std::vector<Influence> > weights;
		std::vector<std::vector<std::array<double,12> > > poses;
		double max_displacement;
		std::vector<int> original_to_vertex;
		std::vector<SkinCollapse> accepted;

		// Working state, (re)initialized on every simplify_mesh call.
		std::vector<std::vector<size_t> > clusters;      // vertex -> original members
		std::vector<std::vector<SymetricMatrix> > vq;    // vertex -> per-pose original quadrics
		std::vector<std::vector<vec3f> > orig_pos;       // original vertex -> per-pose skinned pos
		size_t original_vertex_count;
		int bone_count;

		SkinContext()
			: max_displacement(0.0), original_vertex_count(0), bone_count(0) {}
	};

	// The context currently driving simplify_mesh (NULL in static mode).
	SkinContext* active_skin = NULL;

	// ------------------------------------------------------------------
	// small math helpers
	// ------------------------------------------------------------------

	inline vec3f skin_mat_mul(const std::array<double,12>& m, const vec3f& p)
	{
		return vec3f(
			m[0]*p.x + m[1]*p.y + m[2]*p.z  + m[3],
			m[4]*p.x + m[5]*p.y + m[6]*p.z  + m[7],
			m[8]*p.x + m[9]*p.y + m[10]*p.z + m[11]);
	}

	inline vec3f skin_weighted_pos(const SkinContext& k, int pose,
	                               const vec3f& p,
	                               const std::vector<Influence>& w)
	{
		vec3f r(0.0, 0.0, 0.0);
		for (size_t i = 0; i < w.size(); ++i)
		{
			vec3f q = skin_mat_mul(k.poses[pose][w[i].bone], p);
			r.x += w[i].weight * q.x;
			r.y += w[i].weight * q.y;
			r.z += w[i].weight * q.z;
		}
		return r;
	}

	inline vec3f skin_current_pos(int vi, int pose)
	{
		const SkinContext& k = *active_skin;
		return skin_weighted_pos(k, pose, vertices[vi].p, k.weights[vi]);
	}

	// Sort influences by bone, merge duplicate bones, drop zero weights.
	inline std::vector<Influence> skin_normalize_weights(
			const std::vector<Influence>& in)
	{
		std::vector<Influence> t;
		for (size_t i = 0; i < in.size(); ++i)
			if (in[i].weight > 0.0) t.push_back(in[i]);
		std::sort(t.begin(), t.end(), [](const Influence& a, const Influence& b) {
			return a.bone < b.bone;
		});
		std::vector<Influence> out;
		for (size_t i = 0; i < t.size();)
		{
			int bone = t[i].bone;
			double sum = 0.0;
			while (i < t.size() && t[i].bone == bone) { sum += t[i].weight; ++i; }
			if (sum > 0.0)
			{
				Influence inf; inf.bone = bone; inf.weight = sum;
				out.push_back(inf);
			}
		}
		return out;
	}

	// Mass averaged merge of two cluster weight lists.  The stored lists are
	// already per-cluster averages, so scale them back by the cluster masses.
	inline std::vector<Influence> skin_merge_weights(
			const std::vector<Influence>& a, size_t mass_a,
			const std::vector<Influence>& b, size_t mass_b)
	{
		std::vector<Influence> out;
		size_t ia = 0, ib = 0;
		double denom = (double)(mass_a + mass_b);
		while (ia < a.size() || ib < b.size())
		{
			int bone;
			double sum;
			if (ib == b.size() || (ia < a.size() && a[ia].bone < b[ib].bone))
			{
				bone = a[ia].bone;
				sum = a[ia].weight * (double)mass_a;
				++ia;
			}
			else if (ia == a.size() || (ib < b.size() && b[ib].bone < a[ia].bone))
			{
				bone = b[ib].bone;
				sum = b[ib].weight * (double)mass_b;
				++ib;
			}
			else
			{
				bone = a[ia].bone;
				sum = a[ia].weight * (double)mass_a
				    + b[ib].weight * (double)mass_b;
				++ia; ++ib;
			}
			double w = sum / denom;
			if (w > 0.0)
			{
				Influence inf; inf.bone = bone; inf.weight = w;
				out.push_back(inf);
			}
		}
		return out;
	}

	// One pose's affine map x = A*p + t induced by a weight list.
	struct SkinAffine {
		double A[3][3];
		double t[3];
	};

	inline SkinAffine skin_affine(const SkinContext& k, int pose,
	                              const std::vector<Influence>& w)
	{
		SkinAffine af;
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
				for (int c = 0; c < 3; ++c)
					af.A[r][c] += wt * m[4*r+c];
				af.t[r] += wt * m[4*r+3];
			}
		}
		return af;
	}

	inline vec3f skin_apply_affine(const SkinAffine& af, const vec3f& p)
	{
		return vec3f(
			af.A[0][0]*p.x + af.A[0][1]*p.y + af.A[0][2]*p.z + af.t[0],
			af.A[1][0]*p.x + af.A[1][1]*p.y + af.A[1][2]*p.z + af.t[1],
			af.A[2][0]*p.x + af.A[2][1]*p.y + af.A[2][2]*p.z + af.t[2]);
	}

	// Pull a skinned-space homogeneous quadric back into rest space through
	// the affine map H = [A t; 0 1]:  Qrest = H^T Q H.
	inline SymetricMatrix skin_pullback(const SymetricMatrix& q,
	                                    const SkinAffine& af)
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
		H[3][0]=0.0; H[3][1]=0.0; H[3][2]=0.0; H[3][3]=1.0;
		for (int r = 0; r < 4; ++r)
			for (int c = 0; c < 4; ++c)
			{
				double s = 0.0;
				for (int u = 0; u < 4; ++u) s += Q[r][u] * H[u][c];
				T[r][c] = s;
			}
		for (int r = 0; r < 4; ++r)
			for (int c = 0; c < 4; ++c)
			{
				double s = 0.0;
				for (int u = 0; u < 4; ++u) s += H[u][r] * T[u][c];
				R[r][c] = s;
			}
		return SymetricMatrix(
			R[0][0], R[0][1], R[0][2], R[0][3],
			         R[1][1], R[1][2], R[1][3],
			                  R[2][2], R[2][3],
			                           R[3][3]);
	}

	// Solve A x = b for a 3x3 system; returns false (without forcing an
	// inverse) when the system is singular.
	inline bool skin_solve3(const double Ain[3][3], const double bin[3],
	                        vec3f& out)
	{
		double A[3][3], b[3];
		double scale = 1.0;
		for (int r = 0; r < 3; ++r)
		{
			b[r] = bin[r];
			for (int c = 0; c < 3; ++c)
			{
				A[r][c] = Ain[r][c];
				scale = std::max(scale, std::fabs(A[r][c]));
			}
		}
		double det = A[0][0]*(A[1][1]*A[2][2]-A[1][2]*A[2][1])
		           - A[0][1]*(A[1][0]*A[2][2]-A[1][2]*A[2][0])
		           + A[0][2]*(A[1][0]*A[2][1]-A[1][1]*A[2][0]);
		if (!(std::fabs(det) > 1e-12 * scale * scale * scale))
			return false;
		// Gaussian elimination with partial pivoting.
		for (int col = 0; col < 3; ++col)
		{
			int piv = col;
			for (int r = col+1; r < 3; ++r)
				if (std::fabs(A[r][col]) > std::fabs(A[piv][col])) piv = r;
			if (std::fabs(A[piv][col]) <= 1e-12 * scale) return false;
			if (piv != col)
			{
				for (int c = 0; c < 3; ++c)
					std::swap(A[piv][c], A[col][c]);
				std::swap(b[piv], b[col]);
			}
			for (int r = col+1; r < 3; ++r)
			{
				double f = A[r][col] / A[col][col];
				for (int c = col; c < 3; ++c) A[r][c] -= f * A[col][c];
				b[r] -= f * b[col];
			}
		}
		double x[3];
		for (int r = 2; r >= 0; --r)
		{
			double s = b[r];
			for (int c = r+1; c < 3; ++c) s -= A[r][c] * x[c];
			x[r] = s / A[r][r];
		}
		if (!(std::isfinite(x[0]) && std::isfinite(x[1]) && std::isfinite(x[2])))
			return false;
		out.x = x[0]; out.y = x[1]; out.z = x[2];
		return true;
	}

	inline double skin_dist3(const vec3f& a, const vec3f& b)
	{
		double dx=a.x-b.x, dy=a.y-b.y, dz=a.z-b.z;
		return std::sqrt(dx*dx + dy*dy + dz*dz);
	}

	// ------------------------------------------------------------------
	// validation (throws before any public mesh / context mutation)
	// ------------------------------------------------------------------

	inline void skin_validate(const SkinContext& k)
	{
		if (k.poses.size() < 1 || k.poses.size() > 8)
			throw std::invalid_argument("skin: pose count must be 1..8");
		int bones = (int)k.poses[0].size();
		if (bones < 1 || bones > 64)
			throw std::invalid_argument("skin: bone count must be 1..64");
		for (size_t s = 0; s < k.poses.size(); ++s)
		{
			if ((int)k.poses[s].size() != bones)
				throw std::invalid_argument("skin: inconsistent bone matrix count");
			for (int b = 0; b < bones; ++b)
			{
				const std::array<double,12>& m = k.poses[s][b];
				double scale = 1.0;
				for (int u = 0; u < 12; ++u)
				{
					if (!std::isfinite(m[u]))
						throw std::invalid_argument("skin: non-finite bone matrix");
					if (u < 9) scale = std::max(scale, std::fabs(m[u]));
				}
				double det = m[0]*(m[5]*m[10]-m[6]*m[9])
				           - m[1]*(m[4]*m[10]-m[6]*m[8])
				           + m[2]*(m[4]*m[9]-m[5]*m[8]);
				if (!(std::fabs(det) > 1e-12 * scale*scale*scale))
					throw std::invalid_argument("skin: bone matrix not invertible");
			}
		}
		if (!std::isfinite(k.max_displacement) || k.max_displacement < 0.0)
			throw std::invalid_argument("skin: max_displacement must be finite and >= 0");
		if (k.weights.size() != vertices.size())
			throw std::invalid_argument("skin: weights do not match vertices");
		for (size_t i = 0; i < vertices.size(); ++i)
		{
			if (!std::isfinite(vertices[i].p.x) ||
			    !std::isfinite(vertices[i].p.y) ||
			    !std::isfinite(vertices[i].p.z))
				throw std::invalid_argument("skin: non-finite vertex");
			const std::vector<Influence>& w = k.weights[i];
			if (w.empty())
				throw std::invalid_argument("skin: vertex without weights");
			double sum = 0.0;
			for (size_t u = 0; u < w.size(); ++u)
			{
				if (!std::isfinite(w[u].weight) || w[u].weight < 0.0)
					throw std::invalid_argument("skin: invalid influence weight");
				if (w[u].bone < 0 || w[u].bone >= bones)
					throw std::invalid_argument("skin: invalid bone index");
				sum += w[u].weight;
			}
			if (std::fabs(sum - 1.0) > 1e-10)
				throw std::invalid_argument("skin: influence weights do not sum to 1");
		}
		// Skinned positions, then index / positive-area checks per pose.
		size_t n = vertices.size();
		std::vector<std::vector<vec3f> > pos(
			n, std::vector<vec3f>(k.poses.size()));
		for (size_t s = 0; s < k.poses.size(); ++s)
			for (size_t i = 0; i < n; ++i)
				pos[i][s] = skin_weighted_pos(k, (int)s, vertices[i].p,
				                               k.weights[i]);
		for (size_t i = 0; i < triangles.size(); ++i)
		{
			const Triangle& t = triangles[i];
			for (int u = 0; u < 3; ++u)
			{
				if (t.v[u] < 0 || (size_t)t.v[u] >= n)
					throw std::invalid_argument("skin: triangle index out of range");
			}
			if (t.v[0] == t.v[1] || t.v[1] == t.v[2] || t.v[2] == t.v[0])
				throw std::invalid_argument("skin: degenerate triangle index");
			for (size_t s = 0; s < k.poses.size(); ++s)
			{
				vec3f e1 = pos[t.v[1]][s] - pos[t.v[0]][s];
				vec3f e2 = pos[t.v[2]][s] - pos[t.v[0]][s];
				vec3f nrm; nrm.cross(e1, e2);
				double len2 = nrm.dot(nrm);
				if (!std::isfinite(len2) || !(len2 > 0.0))
					throw std::invalid_argument("skin: triangle has no positive area");
			}
		}
	}

	// ------------------------------------------------------------------
	// working state setup
	// ------------------------------------------------------------------

	inline void skin_init(SkinContext& k)
	{
		k.accepted.clear();
		k.original_vertex_count = vertices.size();
		k.bone_count = (int)k.poses[0].size();
		size_t n = vertices.size();
		size_t sp = k.poses.size();

		k.weights.resize(n);
		for (size_t i = 0; i < n; ++i)
			k.weights[i] = skin_normalize_weights(k.weights[i]);

		k.clusters.assign(n, std::vector<size_t>());
		for (size_t i = 0; i < n; ++i) k.clusters[i].push_back(i);

		k.orig_pos.assign(n, std::vector<vec3f>(sp, vec3f(0,0,0)));
		for (size_t i = 0; i < n; ++i)
			for (size_t s = 0; s < sp; ++s)
				k.orig_pos[i][s] = skin_weighted_pos(k, (int)s,
				                                      vertices[i].p, k.weights[i]);

		// Original per-pose plane quadrics: each original vertex collects
		// the plane term of every incident original face.  Later collapses
		// only sum these terms; quadrics are never rebuilt from new faces.
		k.vq.assign(n, std::vector<SymetricMatrix>(sp, SymetricMatrix(0.0)));
		for (size_t s = 0; s < sp; ++s)
		{
			for (size_t i = 0; i < triangles.size(); ++i)
			{
				const Triangle& t = triangles[i];
				vec3f p0 = k.orig_pos[t.v[0]][s];
				vec3f p1 = k.orig_pos[t.v[1]][s];
				vec3f p2 = k.orig_pos[t.v[2]][s];
				vec3f nrm; nrm.cross(p1-p0, p2-p0);
				nrm.normalize();
				SymetricMatrix plane(nrm.x, nrm.y, nrm.z, -nrm.dot(p0));
				for (int u = 0; u < 3; ++u)
					k.vq[t.v[u]][s] = k.vq[t.v[u]][s] + plane;
			}
		}
	}

	// ------------------------------------------------------------------
	// edge evaluation
	// ------------------------------------------------------------------

	struct SkinEval {
		bool legal;
		double cost;     // cost of the chosen legal candidate
		double raw_cost; // cheapest quadric value, ignoring admission checks
		vec3f p;
	};

	// Admission checks shared by every candidate position of one edge:
	// cumulative displacement over all original cluster members, per-pose
	// non-degeneration / normal orientation of surviving affected triangles.
	inline bool skin_candidate_legal(int i0, int i1,
	                                 const vec3f& cand,
	                                 const std::vector<SkinAffine>& aff)
	{
		const SkinContext& k = *active_skin;
		size_t sp = k.poses.size();
		double lim = k.max_displacement;
		double tol = 1e-9 * (1.0 + lim);

		const std::vector<size_t>& c0 = k.clusters[i0];
		const std::vector<size_t>& c1 = k.clusters[i1];
		for (size_t s = 0; s < sp; ++s)
		{
			vec3f np = skin_apply_affine(aff[s], cand);
			for (size_t u = 0; u < c0.size(); ++u)
				if (skin_dist3(np, k.orig_pos[c0[u]][s]) > lim + tol)
					return false;
			for (size_t u = 0; u < c1.size(); ++u)
				if (skin_dist3(np, k.orig_pos[c1[u]][s]) > lim + tol)
					return false;
		}

		// Local face stars only.  Faces containing both endpoints are the
		// ones the edge collapse removes and do not participate.
		std::vector<int> face_ids;
		face_ids.reserve(vertices[i0].tcount + vertices[i1].tcount);
		for (int pass = 0; pass < 2; ++pass)
		{
			int v = pass == 0 ? i0 : i1;
			int other = pass == 0 ? i1 : i0;
			for (int u = 0; u < vertices[v].tcount; ++u)
			{
				const Ref& r = refs[vertices[v].tstart+u];
				const Triangle& t = triangles[r.tid];
				if (t.deleted) continue;
				if (t.v[0] == other || t.v[1] == other || t.v[2] == other)
					continue;
				face_ids.push_back(r.tid);
			}
		}
		for (size_t fi = 0; fi < face_ids.size(); ++fi)
		{
			const Triangle& t = triangles[face_ids[fi]];
			for (size_t s = 0; s < sp; ++s)
			{
				vec3f before[3], after[3];
				for (int u = 0; u < 3; ++u)
				{
					before[u] = skin_current_pos(t.v[u], (int)s);
					after[u] = (t.v[u] == i0 || t.v[u] == i1)
						? skin_apply_affine(aff[s], cand)
						: before[u];
				}
				vec3f nb; nb.cross(before[1]-before[0], before[2]-before[0]);
				vec3f na; na.cross(after[1]-after[0], after[2]-after[0]);
				if (!std::isfinite(na.x) || !std::isfinite(na.y) ||
				    !std::isfinite(na.z))
					return false;
				if (!(na.dot(na) > 0.0))   // must stay non-degenerate
					return false;
				if (!(nb.dot(na) > 0.0))   // unnormalized normal dot > 0
					return false;
			}
		}
		return true;
	}

	inline SkinEval skin_evaluate_edge(int i0, int i1,
	                                   std::vector<Influence>& merged_out)
	{
		SkinContext& k = *active_skin;
		size_t sp = k.poses.size();
		SkinEval ev;
		ev.legal = false;
		ev.cost = std::numeric_limits<double>::infinity();
		ev.raw_cost = std::numeric_limits<double>::infinity();
		ev.p = vertices[i0].p;

		merged_out = skin_merge_weights(
			k.weights[i0], k.clusters[i0].size(),
			k.weights[i1], k.clusters[i1].size());

		// Per-pose affines for the merged weights, and the accumulated
		// rest-space quadric obtained by pulling every pose quadric back.
		std::vector<SkinAffine> aff(sp);
		SymetricMatrix qrest(0.0);
		for (size_t s = 0; s < sp; ++s)
		{
			aff[s] = skin_affine(k, (int)s, merged_out);
			SymetricMatrix qs = k.vq[i0][s] + k.vq[i1][s];
			qrest += skin_pullback(qs, aff[s]);
		}

		// Candidate positions: both endpoints, the midpoint, and the unique
		// minimizer when the pulled-back 3x3 system is non-singular.
		std::vector<vec3f> cands;
		cands.push_back(vertices[i0].p);
		cands.push_back(vertices[i1].p);
		cands.push_back((vertices[i0].p + vertices[i1].p) * 0.5);
		{
			double A[3][3] = {
				{qrest[0], qrest[1], qrest[2]},
				{qrest[1], qrest[4], qrest[5]},
				{qrest[2], qrest[5], qrest[7]}
			};
			// gradient of the quadric is 2*(A*x + b); solve A*x = -b.
			double b[3] = { -qrest[3], -qrest[6], -qrest[8] };
			vec3f sol;
			if (skin_solve3(A, b, sol)) cands.push_back(sol);
		}

		std::vector<double> costs(cands.size());
		for (size_t c = 0; c < cands.size(); ++c)
		{
			costs[c] = vertex_error(qrest, cands[c].x, cands[c].y, cands[c].z);
			if (std::isfinite(costs[c]) && costs[c] < ev.raw_cost)
				ev.raw_cost = costs[c];
		}

		// Judge admission for each candidate with the same merged weights,
		// then keep the cheapest legal one (lexicographic rest tie-break).
		for (size_t c = 0; c < cands.size(); ++c)
		{
			if (!std::isfinite(costs[c])) continue;
			if (!skin_candidate_legal(i0, i1, cands[c], aff))
				continue;
			bool better = !ev.legal || costs[c] < ev.cost ||
			              (costs[c] == ev.cost &&
			               (cands[c].x < ev.p.x ||
			                (cands[c].x == ev.p.x && cands[c].y < ev.p.y) ||
			                (cands[c].x == ev.p.x && cands[c].y == ev.p.y
			                 && cands[c].z < ev.p.z)));
			if (better)
			{
				ev.legal = true;
				ev.cost = costs[c];
				ev.p = cands[c];
			}
		}
		return ev;
	}

	// ------------------------------------------------------------------
	// accepted collapse bookkeeping
	// ------------------------------------------------------------------

	inline void skin_accept_collapse(int i0, int i1, const vec3f& p,
	                                 double cost)
	{
		SkinContext& k = *active_skin;
		size_t mass0 = k.clusters[i0].size();
		size_t mass1 = k.clusters[i1].size();

		std::vector<Influence> merged_w =
			skin_merge_weights(k.weights[i0], mass0, k.weights[i1], mass1);
		k.weights[i0].swap(merged_w);

		std::vector<size_t> merged_members;
		merged_members.reserve(mass0 + mass1);
		std::merge(k.clusters[i0].begin(), k.clusters[i0].end(),
		           k.clusters[i1].begin(), k.clusters[i1].end(),
		           std::back_inserter(merged_members));
		k.clusters[i0].swap(merged_members);

		for (size_t s = 0; s < k.poses.size(); ++s)
			k.vq[i0][s] = k.vq[i0][s] + k.vq[i1][s];

		SkinCollapse rec;
		rec.sources = k.clusters[i0];
		rec.rest_position[0] = p.x;
		rec.rest_position[1] = p.y;
		rec.rest_position[2] = p.z;
		rec.cost = cost;
		k.accepted.push_back(rec);
	}

	// ------------------------------------------------------------------
	// final compaction: weights track vertices, build source mapping
	// ------------------------------------------------------------------

	inline void skin_compact()
	{
		SkinContext& k = *active_skin;
		size_t n = vertices.size();
		for (size_t i = 0; i < n; ++i) vertices[i].tcount = 0;
		int dst = 0;
		for (size_t i = 0; i < triangles.size(); ++i)
		{
			if (triangles[i].deleted) continue;
			Triangle& t = triangles[i];
			triangles[dst++] = t;
			for (int u = 0; u < 3; ++u) vertices[t.v[u]].tcount = 1;
		}
		triangles.resize(dst);

		std::vector<int> remap((int)n, -1);
		dst = 0;
		for (size_t i = 0; i < n; ++i)
		{
			if (vertices[i].tcount)
				remap[i] = dst++;
		}

		k.original_to_vertex.assign(k.original_vertex_count, -1);
		for (size_t i = 0; i < n; ++i)
		{
			if (remap[i] < 0) continue;
			for (size_t u = 0; u < k.clusters[i].size(); ++u)
				k.original_to_vertex[k.clusters[i][u]] = remap[i];
		}

		std::vector<Vertex> newv(dst);
		std::vector<std::vector<Influence> > neww(dst);
		std::vector<std::vector<size_t> > newc(dst);
		std::vector<std::vector<SymetricMatrix> > newq(
			dst, std::vector<SymetricMatrix>(k.poses.size(), SymetricMatrix(0.0)));
		for (size_t i = 0; i < n; ++i)
		{
			if (remap[i] < 0) continue;
			int d = remap[i];
			newv[d].p = vertices[i].p;
			neww[d] = k.weights[i];
			newc[d] = k.clusters[i];
			for (size_t s = 0; s < k.poses.size(); ++s)
				newq[d][s] = k.vq[i][s];
		}
		for (size_t i = 0; i < triangles.size(); ++i)
			for (int u = 0; u < 3; ++u)
				triangles[i].v[u] = remap[triangles[i].v[u]];
		vertices.swap(newv);
		k.weights.swap(neww);
		k.clusters.swap(newc);
		k.vq.swap(newq);
	}

#endif // SIMPLIFY_SKIN_H
