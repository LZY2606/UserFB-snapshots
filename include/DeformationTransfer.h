#ifndef DEFORMATION_TRANSFER_H
#define DEFORMATION_TRANSFER_H
/*
DeformationTransfer.h
Face-correspondence gradient-domain deformation transfer.

Transfers per-frame deformation from a source triangle mesh onto a
target triangle mesh of different topology, without copying vertex
indices and without cracking the surface along per-face seams.

Gradient convention (fixed, do not change):
  For a triangle with vertices p0, p1, p2 let
      e1 = p1 - p0,  e2 = p2 - p0,  a = e1 x e2.
  The triangle frame is the 3x3 matrix whose columns are
      F = [ e1, e2, a / sqrt(|a|) ].
  Note the normal column uses the sqrt-of-area scale, NOT a unit
  normal.  The per-face source deformation gradient is
      S = F_current * F_rest^-1.
  A global translation of the source never enters S.  Global rigid
  motion and uniform scale are reproduced on the target only through
  the corresponding anchors.

Energy (minimized exactly, with anchors as hard constraints):
  For each target rest face, g_i is the 3D gradient of the linear
  barycentric basis function of vertex i (lying in the tangent plane
  of the face), P is the projector onto that tangent plane, and A is
  the face area.  With target vertex positions x,
      E(x) = sum_correspondences
                 A_target * weight *
                 || sum_i x_i g_i^T - S_source * P_target ||_F^2 .
  The same target face may appear in several correspondences
  (many-to-one); every target face must be covered at least once.
  Alternatives such as per-face transform averaging, rotation
  re-estimation, or plain smoothing solve a different problem.

Usage:
  The correspondence list and the anchor vertex set are fixed at
  construction time, together with both rest meshes.  Assembly,
  anchor elimination and the sparse factorization happen once, in the
  constructor.  Each solve() with a new source pose or new anchor
  positions only rebuilds the right-hand side.  The object owns
  copies of everything it needs: the input meshes may be modified or
  destroyed after construction without affecting it.

  TriMesh *m = dt.solve(source_positions, anchor_positions, E, r);
  if (m) { ... delete m; }  // caller owns the returned mesh
*/

#include "TriMesh.h"
#include <vector>

namespace trimesh {

class DeformationTransfer {
public:
	// One face-to-face correspondence.  weight must be positive
	// and finite.  Several correspondences may share the same
	// target face; together they must cover every target face.
	struct Correspondence {
		int source_face;   // index into the source rest mesh
		int target_face;   // index into the target rest mesh
		double weight;
		Correspondence() : source_face(-1), target_face(-1), weight(1.0)
			{}
		Correspondence(int s, int t, double w)
			: source_face(s), target_face(t), weight(w)
			{}
	};

	// Builds the operator from the two rest meshes, the face
	// correspondences and the (fixed) target anchor vertices.
	// Both meshes must be finite, non-degenerate, consistently
	// oriented 2-manifold triangle meshes (open boundaries and
	// multiple connected components are allowed) with no isolated
	// or unused vertices.  Every connected component of the target
	// must contain at least one anchor.  Throws
	// std::invalid_argument on any invalid index, coverage,
	// weight, anchor or mesh.
	DeformationTransfer(const TriMesh &source_rest,
	                    const TriMesh &target_rest,
	                    const ::std::vector<Correspondence> &correspondences,
	                    const ::std::vector<int> &anchors);
	~DeformationTransfer();

	// One transfer step.
	//   source_positions: current source vertex coordinates,
	//     indexed exactly like the source rest mesh vertices.
	//   anchor_positions: current target coordinates of the anchor
	//     vertices, in the same order as the anchor list passed to
	//     the constructor.
	// On success returns a newly allocated, independent TriMesh
	// (caller deletes it) carrying the solved positions; its faces
	// and its colors/confidences/flags are those of the target rest
	// mesh, while normals, curvatures, point areas and bounding
	// caches are left invalidated so need_normals(),
	// need_pointareas(), need_bbox() etc. recompute from the new
	// positions.  Anchors satisfy their constraints exactly, before
	// any float writeback.  energy receives E(x) at the solution
	// and residual receives ||Hx-b||_inf / max(1, ||b||_inf) over
	// the free rows, which is guaranteed <= 1e-8 on success.
	// On failure (degenerate or non-finite current source
	// triangles, non-finite anchor coordinates, or a solve that did
	// not converge) returns 0; the object and all previously
	// returned meshes are unaffected and later calls may succeed.
	// Throws std::invalid_argument if the input vector sizes do
	// not match the source mesh or the anchor list.
	TriMesh *solve(const ::std::vector<point> &source_positions,
	               const ::std::vector<point> &anchor_positions,
	               double &energy, double &residual);

	// Fixed problem description.
	int num_correspondences() const;
	int num_anchors() const;
	const ::std::vector<int> &anchor_vertices() const;

	// Instrumentation: how many times the operator (sparse
	// factorization included) was built, how many solves
	// succeeded, and how many nonzeros the reduced operator
	// stores (counting each off-diagonal pair once, plus the
	// diagonal) - evidence that storage is sparse, never
	// quadratic in the vertex count.
	long operator_builds() const;
	long successful_solves() const;
	size_t operator_nonzeros() const;

private:
	struct Impl;
	Impl *impl;
	// Owning, non-copyable.
	DeformationTransfer(const DeformationTransfer &);
	DeformationTransfer &operator=(const DeformationTransfer &);
};

} // namespace trimesh

#endif
