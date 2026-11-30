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

	/// Decomposes an affine model matrix while keeping the equivalent sign branch
	/// close to a reference pose. Only float is supported.
	///
	/// A matrix with a negative determinant admits four equivalent decompositions
	/// that all recompose to the same matrix: the scale axes may be flipped in
	/// pairs (x,y), (x,z) or (y,z) while the orientation, skew and mirror
	/// direction are adjusted accordingly. This function picks the branch that
	/// minimizes the number of axes whose scale sign disagrees with
	/// @p referenceScale (axes where the reference scale is zero are skipped).
	///
	/// Ties are broken by maximizing the absolute dot product between the
	/// candidate unit orientation and the normalized @p referenceOrientation.
	/// If candidates are still tied the stable axis-sign order below is used:
	/// no flip, then flip (x,y), then flip (x,z), then flip (y,z).
	///
	/// The returned orientation has a non-negative dot product with
	/// @p referenceOrientation. If that dot product is exactly zero, the sign is
	/// fixed by making the first non-zero component of (w, x, y, z) positive.
	///
	/// @p modelMatrix must have a last row exactly equal to (0, 0, 0, 1) and no
	/// perspective component. All matrix elements, @p referenceScale and
	/// @p referenceOrientation must be finite and @p referenceOrientation must be
	/// non-zero. Matrices rejected as singular by decompose() are rejected here
	/// too. On failure the output values are left untouched.
	GLM_FUNC_DISCARD_DECL bool decomposeContinuous(
		mat<4, 4, float, defaultp> const& modelMatrix,
		vec<3, float, defaultp> const& referenceScale,
		qua<float, defaultp> const& referenceOrientation,
		vec<3, float, defaultp> & scale,
		qua<float, defaultp> & orientation,
		vec<3, float, defaultp> & translation,
		vec<3, float, defaultp> & skew);

	// Recomposes a model matrix from a previously-decomposed matrix
	template <typename T, qualifier Q>
	GLM_FUNC_DISCARD_DECL mat<4, 4, T, Q> recompose(
		vec<3, T, Q> const& scale, qua<T, Q> const& orientation, vec<3, T, Q> const& translation,
		vec<3, T, Q> const& skew, vec<4, T, Q> const& perspective);

	/// @}
}//namespace glm

#include "matrix_decompose.inl"
