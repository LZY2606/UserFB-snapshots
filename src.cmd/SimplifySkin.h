/////////////////////////////////////////////
//
// Skin-aware extension for Fast Quadric Mesh Simplification
//
// Defines the public data exchanged with the skinned simplification
// mode of simplify_mesh(). The simplifier keeps one shared rest mesh
// plus per-vertex bone weights, so the resulting LOD can be animated
// with the same bone transforms as the original.
//
// This header only holds plain data structures; the implementation
// lives in Simplify.h (single translation unit usage).
//
// License : MIT
//
#ifndef SIMPLIFY_SKIN_H
#define SIMPLIFY_SKIN_H

#include <array>
#include <vector>
#include <cstddef>
#include <cmath>
#include <algorithm>
#include <stdexcept>

namespace Simplify
{
	// One bone influence of a vertex: bone index + non-negative weight.
	struct Influence {
		int bone;
		double weight;
	};

	// Record of one accepted edge collapse.
	struct SkinCollapse {
		std::vector<size_t> sources;        // original vertex indices, ascending
		std::array<double,3> rest_position; // actual rest position chosen
		double cost;                        // actual cost of the collapse
	};

	// Input/output bundle for skinned simplification.
	//
	// Input:
	//   weights          : one entry per vertex; each entry a list of
	//                      Influence, weights non-negative, summing to 1.
	//   poses            : one entry per pose (1..8); each pose one 3x4
	//                      matrix per bone (1..64), row-major 3 rows of 4,
	//                      inverse bind already included. The bind pose
	//                      must be supplied explicitly by the caller.
	//   max_displacement : cumulative per-vertex displacement limit in the
	//                      same units as the mesh (finite, >= 0; 0 allowed).
	// Output (rewritten by each call):
	//   original_to_vertex : per input vertex the final representative
	//                        vertex index, or -1 when its whole cluster is
	//                        unused by surviving faces.
	//   accepted           : one SkinCollapse per accepted collapse.
	//   weights            : after the call, one entry per final vertex.
	struct SkinContext {
		std::vector<std::vector<Influence> > weights;
		std::vector<std::vector<std::array<double,12> > > poses;
		double max_displacement;
		std::vector<int> original_to_vertex;
		std::vector<SkinCollapse> accepted;
	};
}

#endif
