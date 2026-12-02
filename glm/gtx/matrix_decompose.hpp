/// @ref gtx_matrix_decompose
/// @file glm/gtx/matrix_decompose.hpp
///
/// @see core (dependence)
///
/// @defgroup gtx_matrix_decompose GLM_GTX_matrix_decompose
/// @ingroup gtx
///
/// Include <glm/gtx/matrix_decompose.hpp> to use the features of this extension.
///
/// Decomposes a model matrix to translations, rotation and scale components

#pragma once

// Dependencies
#include "../mat4x4.hpp"
#include "../vec3.hpp"
#include "../vec4.hpp"
#include "../geometric.hpp"
#include "../gtc/quaternion.hpp"
#include "../gtc/matrix_transform.hpp"

#ifndef GLM_ENABLE_EXPERIMENTAL
#	error "GLM: GLM_GTX_matrix_decompose is an experimental extension and may change in the future. Use #define GLM_ENABLE_EXPERIMENTAL before including it, if you really want to use it."
#elif GLM_MESSAGES == GLM_ENABLE && !defined(GLM_EXT_INCLUDED)
#	pragma message("GLM: GLM_GTX_matrix_decompose extension included")
#endif

namespace glm
{
	/// @addtogroup gtx_matrix_decompose
	/// @{

	/// Decomposes a model matrix to translations, rotation and scale components
	/// @see gtx_matrix_decompose
	template<typename T, qualifier Q>
	GLM_FUNC_DISCARD_DECL bool decompose(
		mat<4, 4, T, Q> const& modelMatrix,
		vec<3, T, Q> & scale, qua<T, Q> & orientation, vec<3, T, Q> & translation, vec<3, T, Q> & skew, vec<4, T, Q> & perspective);

	// Recomposes a model matrix from a previously-decomposed matrix
	template <typename T, qualifier Q>
	GLM_FUNC_DISCARD_DECL mat<4, 4, T, Q> recompose(
		vec<3, T, Q> const& scale, qua<T, Q> const& orientation, vec<3, T, Q> const& translation,
		vec<3, T, Q> const& skew, vec<4, T, Q> const& perspective);

	/// Decomposes a float affine matrix (last row exactly (0,0,0,1)) while
	/// choosing the equivalent sign branch closest to a reference pose
	/// (the previous keyframe's scale and quaternion).
	///
	/// Among all decompositions that recompose to modelMatrix, the branch is
	/// selected by, in order:
	///   1. the number of scale axes whose sign disagrees with
	///      referenceScale (axes with a zero reference scale are skipped);
	///   2. the largest absolute dot product between the candidate unit
	///      quaternion and the normalized reference orientation;
	///   3. a stable lexicographic axis-sign order (x, y, z; negative-sign
	///      bit pattern, smaller wins).
	/// The returned quaternion is sign-aligned with referenceOrientation so
	/// their dot product is non-negative; an exactly zero dot uses a fixed
	/// canonical sign rule (first non-zero w/x/y/z component positive).
	/// Returns false (and leaves scale/orientation/translation/skew
	/// untouched) for non-finite inputs, a zero reference quaternion, a last
	/// row different from (0,0,0,1), or a matrix the original decompose
	/// judges singular.
	/// @see gtx_matrix_decompose
	GLM_FUNC_DISCARD_DECL bool decomposeContinuous(
		mat4 const& modelMatrix,
		vec3 const& referenceScale,
		quat const& referenceOrientation,
		vec3& scale,
		quat& orientation,
		vec3& translation,
		vec3& skew);

	/// @}
}//namespace glm

#include "matrix_decompose.inl"
