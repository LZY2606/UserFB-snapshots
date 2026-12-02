/*
DeformationTransfer.cc
Face-correspondence gradient-domain deformation transfer.
See include/DeformationTransfer.h for the fixed gradient and energy
conventions.
*/

#include "DeformationTransfer.h"
#include <cmath>
#include <map>
#include <memory>
#include <set>
#include <stdexcept>
#include <utility>
#include <vector>

namespace trimesh {

namespace {

typedef Vec<3,double> dvec3;

static inline dvec3 dto(const point &p)
{
	return dvec3((double) p[0], (double) p[1], (double) p[2]);
}

static inline bool dfinite(const dvec3 &v)
{
	return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
}

// Per-target-face rest geometry
struct FaceGeom {
	dvec3 g[3];   // gradients of the linear barycentric basis functions
	dvec3 n;      // unit normal of the rest face
	double area;  // rest area
};

// Validate a finite, non-degenerate, consistently oriented 2-manifold
// triangle mesh with no isolated or unused vertices.
static void validate_mesh(const TriMesh &m, const char *what)
{
	size_t nv = m.vertices.size(), nf = m.faces.size();
	if (!nv || !nf)
		throw ::std::invalid_argument(
			"DeformationTransfer: empty mesh");
	for (size_t i = 0; i < nv; i++) {
		const point &p = m.vertices[i];
		if (!std::isfinite((double) p[0]) ||
		    !std::isfinite((double) p[1]) ||
		    !std::isfinite((double) p[2]))
			throw ::std::invalid_argument(
				::std::string("DeformationTransfer: non-finite "
					      "vertex in ") + what);
	}
	::std::vector<char> used(nv, 0);
	::std::set< ::std::pair<int,int> > dedges;
	for (size_t f = 0; f < nf; f++) {
		const TriMesh::Face &fc = m.faces[f];
		for (int k = 0; k < 3; k++) {
			int v = fc[k];
			if (v < 0 || (size_t) v >= nv)
				throw ::std::invalid_argument(
					::std::string("DeformationTransfer: face "
						      "index out of range in ") + what);
			used[v] = 1;
		}
		if (fc[0] == fc[1] || fc[1] == fc[2] || fc[2] == fc[0])
			throw ::std::invalid_argument(
				::std::string("DeformationTransfer: degenerate "
					      "face in ") + what);
		for (int k = 0; k < 3; k++) {
			// Every directed edge may occur at most once:
			// this enforces both the 2-manifold property and
			// consistent orientation.
			if (!dedges.insert(::std::make_pair(fc[k],
						fc[(k+1)%3])).second)
				throw ::std::invalid_argument(
					::std::string("DeformationTransfer: "
						      "non-manifold or inconsistently "
						      "oriented edge in ") + what);
		}
		dvec3 e1 = dto(m.vertices[fc[1]]) - dto(m.vertices[fc[0]]);
		dvec3 e2 = dto(m.vertices[fc[2]]) - dto(m.vertices[fc[0]]);
		if (!(len2(e1 CROSS e2) > 0.0))
			throw ::std::invalid_argument(
				::std::string("DeformationTransfer: zero-area "
					      "face in ") + what);
	}
	for (size_t i = 0; i < nv; i++)
		if (!used[i])
			throw ::std::invalid_argument(
				::std::string("DeformationTransfer: isolated or "
					      "unused vertex in ") + what);
}

// Connected components over vertex adjacency through faces.
static int label_components(const TriMesh &m, ::std::vector<int> &comp)
{
	int nv = (int) m.vertices.size();
	comp.assign(nv, -1);
	::std::vector< ::std::vector<int> > vf(nv);
	for (size_t f = 0; f < m.faces.size(); f++)
		for (int k = 0; k < 3; k++)
			vf[m.faces[f][k]].push_back((int) f);
	int nc = 0;
	::std::vector<int> stack;
	for (int s = 0; s < nv; s++) {
		if (comp[s] >= 0)
			continue;
		comp[s] = nc;
		stack.push_back(s);
		while (!stack.empty()) {
			int u = stack.back();
			stack.pop_back();
			const ::std::vector<int> &fu = vf[u];
			for (size_t a = 0; a < fu.size(); a++) {
				const TriMesh::Face &fc = m.faces[fu[a]];
				for (int k = 0; k < 3; k++) {
					int w = fc[k];
					if (comp[w] < 0) {
						comp[w] = nc;
						stack.push_back(w);
					}
				}
			}
		}
		nc++;
	}
	return nc;
}

} // namespace

struct DeformationTransfer::Impl {
	// Owned copies of the rest data
	::std::vector<dvec3> src_rest;
	::std::vector<TriMesh::Face> src_faces;
	::std::vector<dvec3> invf;      // 3 rows of F_rest^-1 per source face
	::std::vector<dvec3> tgt_rest;
	::std::vector<TriMesh::Face> tgt_faces;
	::std::vector<FaceGeom> tgeom;

	::std::vector<Correspondence> corr;
	::std::vector<int> anchors;

	// Reduced operator over the free (non-anchor) target vertices
	int nfree;
	::std::vector<int> free_of;     // vertex -> free row, -1 if anchor
	::std::vector<int> anchor_slot; // vertex -> anchor slot, -1 if free
	::std::vector< ::std::vector< ::std::pair<int,double> > > hff;
	::std::vector< ::std::vector< ::std::pair<int,double> > > hfa;

	// Sparse LDL^T factorization of hff: unit lower triangular L
	// stored by columns, diagonal d.
	::std::vector< ::std::vector< ::std::pair<int,double> > > lcol;
	::std::vector<double> d;

	TriMesh out_tpl;                // output topology and attributes

	long builds;
	long solves_ok;
	size_t nnz;

	Impl() : nfree(0), builds(0), solves_ok(0), nnz(0) {}

	void factor();
	void backsolve(const ::std::vector<double> &b,
	               ::std::vector<double> &x) const;
};

// Sparse LDL^T factorization, computed once at construction time.
// Natural ordering; free vertices were numbered component by
// component, so no fill ever appears between components.
void DeformationTransfer::Impl::factor()
{
	int n = nfree;
	d.assign(n, 0.0);
	lcol.assign(n, ::std::vector< ::std::pair<int,double> >());
	// Column-oriented copy of the lower triangle
	::std::vector< ::std::map<int,double> > C(n);
	for (int i = 0; i < n; i++)
		for (size_t t = 0; t < hff[i].size(); t++)
			if (hff[i][t].first <= i)
				C[hff[i][t].first].insert(
					::std::make_pair(i, hff[i][t].second));
	for (int k = 0; k < n; k++) {
		::std::map<int,double> &ck = C[k];
		::std::map<int,double>::iterator it0 = ck.find(k);
		double dk = (it0 == ck.end()) ? 0.0 : it0->second;
		if (!(dk > 0.0) || !std::isfinite(dk))
			throw ::std::invalid_argument(
				"DeformationTransfer: operator is not "
				"positive definite");
		d[k] = dk;
		::std::vector< ::std::pair<int,double> > col;
		for (::std::map<int,double>::iterator it = ck.upper_bound(k);
		     it != ck.end(); ++it)
			col.push_back(::std::make_pair(it->first,
						       it->second / dk));
		lcol[k] = col;
		// Rank-|col| update of the trailing submatrix
		size_t m = col.size();
		for (size_t a = 0; a < m; a++) {
			int j = col[a].first;
			double lj = col[a].second;
			::std::map<int,double> &cj = C[j];
			for (size_t b = a; b < m; b++)
				cj[col[b].first] -=
					col[b].second * lj * dk;
		}
		ck.clear();
	}
}

// Solve hff x = b using the precomputed factorization.
void DeformationTransfer::Impl::backsolve(const ::std::vector<double> &b,
					  ::std::vector<double> &x) const
{
	int n = nfree;
	::std::vector<double> z = b;
	for (int k = 0; k < n; k++) {
		const ::std::vector< ::std::pair<int,double> > &ck = lcol[k];
		double zk = z[k];
		for (size_t t = 0; t < ck.size(); t++)
			z[ck[t].first] -= ck[t].second * zk;
	}
	for (int k = 0; k < n; k++)
		z[k] /= d[k];
	x.assign(n, 0.0);
	for (int k = n - 1; k >= 0; k--) {
		double s = z[k];
		const ::std::vector< ::std::pair<int,double> > &ck = lcol[k];
		for (size_t t = 0; t < ck.size(); t++)
			s -= ck[t].second * x[ck[t].first];
		x[k] = s;
	}
}

DeformationTransfer::DeformationTransfer(
	const TriMesh &source_rest,
	const TriMesh &target_rest,
	const ::std::vector<Correspondence> &correspondences,
	const ::std::vector<int> &anchors)
	: impl(0)
{
	// Work on owned copies so that need_faces() may unpack
	// tstrips/grids, and so that the inputs may be freed afterwards.
	TriMesh src = source_rest;
	src.need_faces();
	TriMesh tgt = target_rest;
	tgt.need_faces();
	validate_mesh(src, "source mesh");
	validate_mesh(tgt, "target mesh");

	size_t nsv = src.vertices.size(), nsf = src.faces.size();
	size_t ntv = tgt.vertices.size(), ntf = tgt.faces.size();

	// Anchors: valid, distinct, at least one per target component.
	::std::vector<int> comp;
	int nc = label_components(tgt, comp);
	::std::vector<int> anch_per_comp(nc, 0);
	::std::set<int> seen;
	for (size_t i = 0; i < anchors.size(); i++) {
		int a = anchors[i];
		if (a < 0 || (size_t) a >= ntv)
			throw ::std::invalid_argument(
				"DeformationTransfer: anchor index out of range");
		if (!seen.insert(a).second)
			throw ::std::invalid_argument(
				"DeformationTransfer: duplicate anchor");
		anch_per_comp[comp[a]]++;
	}
	for (int c = 0; c < nc; c++)
		if (!anch_per_comp[c])
			throw ::std::invalid_argument(
				"DeformationTransfer: connected component "
				"without an anchor");

	// Correspondences: valid indices, positive finite weights, and
	// full coverage of the target faces.
	if (correspondences.empty())
		throw ::std::invalid_argument(
			"DeformationTransfer: empty correspondence list");
	::std::vector<int> cover(ntf, 0);
	for (size_t i = 0; i < correspondences.size(); i++) {
		const Correspondence &c = correspondences[i];
		if (c.source_face < 0 || (size_t) c.source_face >= nsf)
			throw ::std::invalid_argument(
				"DeformationTransfer: source face index "
				"out of range");
		if (c.target_face < 0 || (size_t) c.target_face >= ntf)
			throw ::std::invalid_argument(
				"DeformationTransfer: target face index "
				"out of range");
		if (!(c.weight > 0.0) || !std::isfinite(c.weight))
			throw ::std::invalid_argument(
				"DeformationTransfer: correspondence weight "
				"must be positive and finite");
		cover[c.target_face]++;
	}
	for (size_t f = 0; f < ntf; f++)
		if (!cover[f])
			throw ::std::invalid_argument(
				"DeformationTransfer: target face not covered "
				"by any correspondence");

	::std::unique_ptr<Impl> guard(new Impl);
	Impl &im = *guard;

	im.src_rest.resize(nsv);
	for (size_t i = 0; i < nsv; i++)
		im.src_rest[i] = dto(src.vertices[i]);
	im.src_faces = src.faces;
	im.tgt_rest.resize(ntv);
	for (size_t i = 0; i < ntv; i++)
		im.tgt_rest[i] = dto(tgt.vertices[i]);
	im.tgt_faces = tgt.faces;
	im.corr = correspondences;
	im.anchors = anchors;

	// Inverse rest frames of the source faces.  For F = [c0 c1 c2]
	// the rows of F^-1 are (c1 x c2)/det, (c2 x c0)/det, (c0 x c1)/det.
	im.invf.resize(3 * nsf);
	for (size_t f = 0; f < nsf; f++) {
		const TriMesh::Face &fc = im.src_faces[f];
		dvec3 p0 = im.src_rest[fc[0]], p1 = im.src_rest[fc[1]],
		      p2 = im.src_rest[fc[2]];
		dvec3 e1 = p1 - p0, e2 = p2 - p0;
		dvec3 a = e1 CROSS e2;
		double na = len(a);         // validated > 0 above
		dvec3 c2 = a * (1.0 / ::std::sqrt(na));
		double det = e1 DOT (e2 CROSS c2);
		im.invf[3*f+0] = (e2 CROSS c2) * (1.0 / det);
		im.invf[3*f+1] = (c2 CROSS e1) * (1.0 / det);
		im.invf[3*f+2] = a * (1.0 / det);
	}

	// Target rest geometry: basis gradients, unit normal, area.
	im.tgeom.resize(ntf);
	for (size_t f = 0; f < ntf; f++) {
		const TriMesh::Face &fc = im.tgt_faces[f];
		dvec3 p0 = im.tgt_rest[fc[0]], p1 = im.tgt_rest[fc[1]],
		      p2 = im.tgt_rest[fc[2]];
		dvec3 a = (p1 - p0) CROSS (p2 - p0);
		double na = len(a);         // validated > 0 above
		FaceGeom &G = im.tgeom[f];
		G.n = a * (1.0 / na);
		G.area = 0.5 * na;
		G.g[0] = (G.n CROSS (p2 - p1)) * (1.0 / na);
		G.g[1] = (G.n CROSS (p0 - p2)) * (1.0 / na);
		G.g[2] = (G.n CROSS (p1 - p0)) * (1.0 / na);
	}

	// Assemble the full quadratic form
	// H[vi][vj] += weight * area * (g_i . g_j)
	::std::vector< ::std::map<int,double> > H(ntv);
	for (size_t c = 0; c < im.corr.size(); c++) {
		const Correspondence &cc = im.corr[c];
		const FaceGeom &G = im.tgeom[cc.target_face];
		const TriMesh::Face &fc = im.tgt_faces[cc.target_face];
		double wa = cc.weight * G.area;
		for (int i = 0; i < 3; i++)
			for (int j = 0; j < 3; j++)
				H[fc[i]][fc[j]] +=
					wa * (G.g[i] DOT G.g[j]);
	}

	// Split vertices into free and anchored; number free vertices
	// component by component to keep the factorization block-local.
	im.free_of.assign(ntv, -1);
	im.anchor_slot.assign(ntv, -1);
	for (size_t i = 0; i < im.anchors.size(); i++)
		im.anchor_slot[im.anchors[i]] = (int) i;
	im.nfree = 0;
	for (int cnum = 0; cnum < nc; cnum++)
		for (size_t v = 0; v < ntv; v++)
			if (comp[v] == cnum && im.anchor_slot[v] < 0)
				im.free_of[v] = im.nfree++;
	im.hff.assign(im.nfree, ::std::vector< ::std::pair<int,double> >());
	im.hfa.assign(im.nfree, ::std::vector< ::std::pair<int,double> >());
	for (size_t v = 0; v < ntv; v++) {
		int fi = im.free_of[v];
		if (fi < 0)
			continue;
		for (::std::map<int,double>::const_iterator it = H[v].begin();
		     it != H[v].end(); ++it) {
			int fj = im.free_of[it->first];
			if (fj >= 0)
				im.hff[fi].push_back(
					::std::make_pair(fj, it->second));
			else
				im.hfa[fi].push_back(::std::make_pair(
					im.anchor_slot[it->first], it->second));
		}
	}

	// Sparse nonzero count: diagonal plus each off-diagonal pair once.
	im.nnz = 0;
	for (int i = 0; i < im.nfree; i++)
		for (size_t t = 0; t < im.hff[i].size(); t++)
			if (im.hff[i][t].first <= i)
				im.nnz++;

	// Assembly, anchor elimination and preprocessing happen here,
	// once.  This is the only operator build.
	im.factor();
	im.builds = 1;

	// Output template: target topology and attributes, no caches.
	im.out_tpl.faces = tgt.faces;
	im.out_tpl.tstrips = tgt.tstrips;
	im.out_tpl.grid = tgt.grid;
	im.out_tpl.grid_width = tgt.grid_width;
	im.out_tpl.grid_height = tgt.grid_height;
	im.out_tpl.colors = tgt.colors;
	im.out_tpl.confidences = tgt.confidences;
	im.out_tpl.flags = tgt.flags;
	im.out_tpl.flag_curr = tgt.flag_curr;
	im.out_tpl.neighbors = tgt.neighbors;
	im.out_tpl.adjacentfaces = tgt.adjacentfaces;
	im.out_tpl.across_edge = tgt.across_edge;

	impl = guard.release();
}

DeformationTransfer::~DeformationTransfer()
{
	delete impl;
}

TriMesh *DeformationTransfer::solve(
	const ::std::vector<point> &source_positions,
	const ::std::vector<point> &anchor_positions,
	double &energy, double &residual)
{
	Impl &im = *impl;
	if (source_positions.size() != im.src_rest.size())
		throw ::std::invalid_argument(
			"DeformationTransfer: source position count does "
			"not match the source mesh");
	if (anchor_positions.size() != im.anchors.size())
		throw ::std::invalid_argument(
			"DeformationTransfer: anchor position count does "
			"not match the anchor list");

	size_t nsv = im.src_rest.size();
	size_t nsf = im.src_faces.size();
	for (size_t i = 0; i < nsv; i++)
		if (!dfinite(dto(source_positions[i])))
			return 0;
	for (size_t i = 0; i < anchor_positions.size(); i++)
		if (!dfinite(dto(anchor_positions[i])))
			return 0;

	// Current source deformation gradients, computed lazily per
	// referenced face.  S[alpha][beta] is stored as three rows.
	::std::vector<char> sdone(nsf, 0);
	::std::vector<dvec3> srow(3 * nsf);
	bool failed = false;
	for (size_t c = 0; c < im.corr.size() && !failed; c++) {
		int f = im.corr[c].source_face;
		if (sdone[f])
			continue;
		sdone[f] = 1;
		const TriMesh::Face &fc = im.src_faces[f];
		dvec3 p0 = dto(source_positions[fc[0]]);
		dvec3 p1 = dto(source_positions[fc[1]]);
		dvec3 p2 = dto(source_positions[fc[2]]);
		dvec3 e1 = p1 - p0, e2 = p2 - p0;
		dvec3 a = e1 CROSS e2;
		double na2 = len2(a);
		if (!(na2 > 0.0) || !std::isfinite(na2)) {
			failed = true;  // degenerate current source face
			break;
		}
		dvec3 c2 = a * (1.0 / ::std::sqrt(::std::sqrt(na2)));
		const dvec3 &r0 = im.invf[3*f+0];
		const dvec3 &r1 = im.invf[3*f+1];
		const dvec3 &r2 = im.invf[3*f+2];
		for (int al = 0; al < 3; al++) {
			dvec3 &row = srow[3*f+al];
			for (int be = 0; be < 3; be++)
				row[be] = e1[al]*r0[be] + e2[al]*r1[be] +
					  c2[al]*r2[be];
		}
	}
	if (failed)
		return 0;

	// Right-hand side: b[free i] = sum_corr w*A*(S g_i) - H_fa q.
	// Only the right-hand side changes with the source pose and the
	// anchor positions; the operator is reused as built.
	::std::vector<dvec3> b(im.nfree, dvec3(0.0, 0.0, 0.0));
	for (size_t c = 0; c < im.corr.size(); c++) {
		const Correspondence &cc = im.corr[c];
		const FaceGeom &G = im.tgeom[cc.target_face];
		const TriMesh::Face &fc = im.tgt_faces[cc.target_face];
		const dvec3 *S = &srow[3 * cc.source_face];
		double wa = cc.weight * G.area;
		for (int i = 0; i < 3; i++) {
			int fi = im.free_of[fc[i]];
			if (fi < 0)
				continue;
			dvec3 t(S[0] DOT G.g[i], S[1] DOT G.g[i],
				S[2] DOT G.g[i]);
			b[fi] += wa * t;
		}
	}
	for (int i = 0; i < im.nfree; i++) {
		const ::std::vector< ::std::pair<int,double> > &row = im.hfa[i];
		for (size_t t = 0; t < row.size(); t++)
			b[i] -= row[t].second * dto(anchor_positions[row[t].first]);
	}

	// Solve the three coordinate systems with the stored factors.
	::std::vector<dvec3> xf(im.nfree);
	{
		::std::vector<double> bc(im.nfree), xc;
		for (int al = 0; al < 3; al++) {
			for (int i = 0; i < im.nfree; i++)
				bc[i] = b[i][al];
			im.backsolve(bc, xc);
			for (int i = 0; i < im.nfree; i++)
				xf[i][al] = xc[i];
		}
	}

	// Free-row residual ||Hx-b||_inf / max(1, ||b||_inf).
	double maxr = 0.0, maxb = 0.0;
	for (int i = 0; i < im.nfree; i++) {
		dvec3 hxi(0.0, 0.0, 0.0);
		const ::std::vector< ::std::pair<int,double> > &row = im.hff[i];
		for (size_t t = 0; t < row.size(); t++)
			hxi += row[t].second * xf[row[t].first];
		for (int al = 0; al < 3; al++) {
			double rb = ::std::fabs(b[i][al]);
			if (rb > maxb)
				maxb = rb;
			double rr = ::std::fabs(hxi[al] - b[i][al]);
			if (rr > maxr)
				maxr = rr;
		}
	}
	double res = maxr / (maxb > 1.0 ? maxb : 1.0);
	if (!(res <= 1e-8) || !std::isfinite(res))
		return 0;       // did not converge; state untouched

	// Full double-precision positions: anchors exactly as given.
	size_t ntv = im.tgt_rest.size();
	::std::vector<dvec3> xv(ntv);
	for (size_t v = 0; v < ntv; v++) {
		int fi = im.free_of[v];
		if (fi >= 0)
			xv[v] = xf[fi];
		else
			xv[v] = dto(anchor_positions[im.anchor_slot[v]]);
	}

	// Energy E = sum_corr w*A*||sum_i x_i g_i^T - S P||_F^2 with
	// (S P)[alpha][beta] = S[alpha][beta] - (S n)[alpha] n[beta].
	double E = 0.0;
	for (size_t c = 0; c < im.corr.size(); c++) {
		const Correspondence &cc = im.corr[c];
		const FaceGeom &G = im.tgeom[cc.target_face];
		const TriMesh::Face &fc = im.tgt_faces[cc.target_face];
		const dvec3 *S = &srow[3 * cc.source_face];
		double wa = cc.weight * G.area;
		dvec3 Sn(S[0] DOT G.n, S[1] DOT G.n, S[2] DOT G.n);
		double ec = 0.0;
		for (int al = 0; al < 3; al++) {
			for (int be = 0; be < 3; be++) {
				double gx = 0.0;
				for (int i = 0; i < 3; i++)
					gx += xv[fc[i]][al] * G.g[i][be];
				double m = S[al][be] - Sn[al] * G.n[be];
				double df = gx - m;
				ec += df * df;
			}
		}
		E += wa * ec;
	}
	if (!std::isfinite(E))
		return 0;

	// Independent output mesh: solved positions on the target
	// topology, target attributes, invalidated geometry caches.
	TriMesh *out = new TriMesh(im.out_tpl);
	out->vertices.resize(ntv);
	for (size_t v = 0; v < ntv; v++)
		out->vertices[v] = point((float) xv[v][0], (float) xv[v][1],
					 (float) xv[v][2]);

	energy = E;
	residual = res;
	im.solves_ok++;
	return out;
}

int DeformationTransfer::num_correspondences() const
{
	return (int) impl->corr.size();
}

int DeformationTransfer::num_anchors() const
{
	return (int) impl->anchors.size();
}

const ::std::vector<int> &DeformationTransfer::anchor_vertices() const
{
	return impl->anchors;
}

long DeformationTransfer::operator_builds() const
{
	return impl->builds;
}

long DeformationTransfer::successful_solves() const
{
	return impl->solves_ok;
}

size_t DeformationTransfer::operator_nonzeros() const
{
	return impl->nnz;
}

} // namespace trimesh
