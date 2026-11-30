/// @ref gtx_matrix_decompose

#include <cmath>
#include "../gtc/constants.hpp"
#include "../gtc/epsilon.hpp"
#include "../gtx/transform.hpp"

namespace glm{
namespace detail
{
	/// Make a linear combination of two vectors and return the result.
	// result = (a * ascl) + (b * bscl)
	template<typename T, qualifier Q>
	GLM_FUNC_QUALIFIER vec<3, T, Q> combine(
		vec<3, T, Q> const& a,
		vec<3, T, Q> const& b,
		T ascl, T bscl)
	{
		return (a * ascl) + (b * bscl);
	}

	template<typename T, qualifier Q>
	GLM_FUNC_QUALIFIER vec<3, T, Q> scale(vec<3, T, Q> const& v, T desiredLength)
	{
		return v * desiredLength / length(v);
	}
}//namespace detail

	// Matrix decompose
	// http://www.opensource.apple.com/source/WebCore/WebCore-514/platform/graphics/transforms/TransformationMatrix.cpp
	// Decomposes the mode matrix to translations,rotation scale components

	template<typename T, qualifier Q>
	GLM_FUNC_QUALIFIER bool decompose(mat<4, 4, T, Q> const& ModelMatrix, vec<3, T, Q> & Scale, qua<T, Q> & Orientation, vec<3, T, Q> & Translation, vec<3, T, Q> & Skew, vec<4, T, Q> & Perspective)
	{
		mat<4, 4, T, Q> LocalMatrix(ModelMatrix);

		// Normalize the matrix.
		if(epsilonEqual(LocalMatrix[3][3], static_cast<T>(0), epsilon<T>()))
			return false;

		for(length_t i = 0; i < 4; ++i)
		for(length_t j = 0; j < 4; ++j)
			LocalMatrix[i][j] /= LocalMatrix[3][3];

		// perspectiveMatrix is used to solve for perspective, but it also provides
		// an easy way to test for singularity of the upper 3x3 component.
		mat<4, 4, T, Q> PerspectiveMatrix(LocalMatrix);

		for(length_t i = 0; i < 3; i++)
			PerspectiveMatrix[i][3] = static_cast<T>(0);
		PerspectiveMatrix[3][3] = static_cast<T>(1);

		/// TODO: Fixme!
		if(epsilonEqual(determinant(PerspectiveMatrix), static_cast<T>(0), epsilon<T>()))
			return false;

		// First, isolate perspective.  This is the messiest.
		if(
			epsilonNotEqual(LocalMatrix[0][3], static_cast<T>(0), epsilon<T>()) ||
			epsilonNotEqual(LocalMatrix[1][3], static_cast<T>(0), epsilon<T>()) ||
			epsilonNotEqual(LocalMatrix[2][3], static_cast<T>(0), epsilon<T>()))
		{
			// rightHandSide is the right hand side of the equation.
			vec<4, T, Q> RightHandSide;
			RightHandSide[0] = LocalMatrix[0][3];
			RightHandSide[1] = LocalMatrix[1][3];
			RightHandSide[2] = LocalMatrix[2][3];
			RightHandSide[3] = LocalMatrix[3][3];

			// Solve the equation by inverting PerspectiveMatrix and multiplying
			// rightHandSide by the inverse.  (This is the easiest way, not
			// necessarily the best.)
			mat<4, 4, T, Q> InversePerspectiveMatrix = glm::inverse(PerspectiveMatrix);//   inverse(PerspectiveMatrix, inversePerspectiveMatrix);
			mat<4, 4, T, Q> TransposedInversePerspectiveMatrix = glm::transpose(InversePerspectiveMatrix);//   transposeMatrix4(inversePerspectiveMatrix, transposedInversePerspectiveMatrix);

			Perspective = TransposedInversePerspectiveMatrix * RightHandSide;
			//  v4MulPointByMatrix(rightHandSide, transposedInversePerspectiveMatrix, perspectivePoint);

			// Clear the perspective partition
			LocalMatrix[0][3] = LocalMatrix[1][3] = LocalMatrix[2][3] = static_cast<T>(0);
			LocalMatrix[3][3] = static_cast<T>(1);
		}
		else
		{
			// No perspective.
			Perspective = vec<4, T, Q>(0, 0, 0, 1);
		}

		// Next take care of translation (easy).
		Translation = vec<3, T, Q>(LocalMatrix[3]);
		LocalMatrix[3] = vec<4, T, Q>(0, 0, 0, LocalMatrix[3].w);

		vec<3, T, Q> Row[3], Pdum3;

		// Now get scale and shear.
		for(length_t i = 0; i < 3; ++i)
		for(length_t j = 0; j < 3; ++j)
			Row[i][j] = LocalMatrix[i][j];

		// Compute X scale factor and normalize first row.
		Scale.x = length(Row[0]);// v3Length(Row[0]);

		Row[0] = detail::scale(Row[0], static_cast<T>(1));

		// Compute XY shear factor and make 2nd row orthogonal to 1st.
		Skew.z = dot(Row[0], Row[1]);
		Row[1] = detail::combine(Row[1], Row[0], static_cast<T>(1), -Skew.z);

		// Now, compute Y scale and normalize 2nd row.
		Scale.y = length(Row[1]);
		Row[1] = detail::scale(Row[1], static_cast<T>(1));
		Skew.z /= Scale.y;

		// Compute XZ and YZ shears, orthogonalize 3rd row.
		Skew.y = glm::dot(Row[0], Row[2]);
		Row[2] = detail::combine(Row[2], Row[0], static_cast<T>(1), -Skew.y);
		Skew.x = glm::dot(Row[1], Row[2]);
		Row[2] = detail::combine(Row[2], Row[1], static_cast<T>(1), -Skew.x);

		// Next, get Z scale and normalize 3rd row.
		Scale.z = length(Row[2]);
		Row[2] = detail::scale(Row[2], static_cast<T>(1));
		Skew.y /= Scale.z;
		Skew.x /= Scale.z;

		// At this point, the matrix (in rows[]) is orthonormal.
		// Check for a coordinate system flip.  If the determinant
		// is -1, then negate the matrix and the scaling factors.
		Pdum3 = cross(Row[1], Row[2]); // v3Cross(row[1], row[2], Pdum3);
		if(dot(Row[0], Pdum3) < 0)
		{
			for(length_t i = 0; i < 3; i++)
			{
				Scale[i] *= static_cast<T>(-1);
				Row[i] *= static_cast<T>(-1);
			}
		}

		// Now, get the rotations out, as described in the gem.

		// FIXME - Add the ability to return either quaternions (which are
		// easier to recompose with) or Euler angles (rx, ry, rz), which
		// are easier for authors to deal with. The latter will only be useful
		// when we fix https://bugs.webkit.org/show_bug.cgi?id=23799, so I
		// will leave the Euler angle code here for now.

		// ret.rotateY = asin(-Row[0][2]);
		// if (cos(ret.rotateY) != 0) {
		//     ret.rotateX = atan2(Row[1][2], Row[2][2]);
		//     ret.rotateZ = atan2(Row[0][1], Row[0][0]);
		// } else {
		//     ret.rotateX = atan2(-Row[2][0], Row[1][1]);
		//     ret.rotateZ = 0;
		// }

		int i, j, k = 0;
		T root, trace = Row[0].x + Row[1].y + Row[2].z;
		if(trace > static_cast<T>(0))
		{
			root = sqrt(trace + static_cast<T>(1.0));
			Orientation.w = static_cast<T>(0.5) * root;
			root = static_cast<T>(0.5) / root;
			Orientation.x = root * (Row[1].z - Row[2].y);
			Orientation.y = root * (Row[2].x - Row[0].z);
			Orientation.z = root * (Row[0].y - Row[1].x);
		} // End if > 0
		else
		{
			static int Next[3] = {1, 2, 0};
			i = 0;
			if(Row[1].y > Row[0].x) i = 1;
			if(Row[2].z > Row[i][i]) i = 2;
			j = Next[i];
			k = Next[j];

#           ifdef GLM_FORCE_QUAT_DATA_WXYZ
                int off = 1;
#           else
                int off = 0;
#           endif

			root = sqrt(Row[i][i] - Row[j][j] - Row[k][k] + static_cast<T>(1.0));

			Orientation[i + off] = static_cast<T>(0.5) * root;
			root = static_cast<T>(0.5) / root;
			Orientation[j + off] = root * (Row[i][j] + Row[j][i]);
			Orientation[k + off] = root * (Row[i][k] + Row[k][i]);
			Orientation.w = root * (Row[j][k] - Row[k][j]);
		} // End if <= 0

		return true;
	}

	// Recomposes a model matrix from a previously-decomposed matrix
	// http://www.opensource.apple.com/source/WebCore/WebCore-514/platform/graphics/transforms/TransformationMatrix.cpp
	// https://stackoverflow.com/a/75573092/1047040
	template <typename T, qualifier Q>
	GLM_FUNC_DECL mat<4, 4, T, Q> recompose(
		vec<3, T, Q> const& scale, qua<T, Q> const& orientation, vec<3, T, Q> const& translation,
		vec<3, T, Q> const& skew, vec<4, T, Q> const& perspective)
	{
		glm::mat4 m = glm::mat4(1.f);

		m[0][3] = perspective.x;
		m[1][3] = perspective.y;
		m[2][3] = perspective.z;
		m[3][3] = perspective.w;

		m *= glm::translate(translation);
		m *= glm::mat4_cast(orientation);

		if (abs(skew.x) > static_cast<T>(0)) {
			glm::mat4 tmp(1.f);
			tmp[2][1] = skew.x;
			m *= tmp;
		}

		if (abs(skew.y) > static_cast<T>(0)) {
			glm::mat4 tmp(1.f);
			tmp[2][0] = skew.y;
			m *= tmp;
		}

		if (abs(skew.z) > static_cast<T>(0)) {
			glm::mat4 tmp(1.f);
			tmp[1][0] = skew.z;
			m *= tmp;
		}

		m *= glm::scale(scale);

		return m;
	}

	// Decomposes an affine model matrix while keeping the equivalent sign branch
	// close to a reference pose.
	//
	// A matrix with a negative determinant admits four equivalent decompositions
	// that all recompose to the same matrix: the scale axes may be flipped in
	// pairs while the orientation, skew and mirror direction are adjusted so that
	// the product stays identical. The candidate sign vectors are, in the stable
	// order used to break remaining ties:
	//   (+,+,+) -> no flip
	//   (-,-,+) -> flip (x,y)
	//   (-,+,-) -> flip (x,z)
	//   (+,-,-) -> flip (y,z)
	// For a flip on axes a and b the orientation is post-multiplied by the
	// corresponding 180 degree quaternion, the scale components of the flipped
	// axes are negated and every skew component flips with the sign of its own
	// axis (the three flip signs multiply to +1, so this keeps the product).
	// Recompose expects skew = (k_x, k_y, k_z) with k_i = dot(n_j, n_k) for the
	// orthonormal rows; the decomposition derives the same values, therefore all
	// four branches recompose to the original matrix.
	GLM_FUNC_QUALIFIER bool decomposeContinuous(
		mat<4, 4, float, defaultp> const& ModelMatrix,
		vec<3, float, defaultp> const& ReferenceScale,
		qua<float, defaultp> const& ReferenceOrientation,
		vec<3, float, defaultp> & Scale,
		qua<float, defaultp> & Orientation,
		vec<3, float, defaultp> & Translation,
		vec<3, float, defaultp> & Skew)
	{
		typedef float T;

		// Only affine matrices with a last row exactly equal to (0, 0, 0, 1)
		// and no perspective partition are supported.
		for(length_t c = 0; c < 3; ++c)
		{
			if(ModelMatrix[c][3] != static_cast<T>(0))
				return false;
		}
		if(ModelMatrix[3][3] != static_cast<T>(1))
			return false;

		// Every input value has to be finite.
		for(length_t c = 0; c < 4; ++c)
		{
			for(length_t r = 0; r < 4; ++r)
			{
				if(!std::isfinite(ModelMatrix[c][r]))
					return false;
			}
		}
		if(
			!std::isfinite(ReferenceScale.x) || !std::isfinite(ReferenceScale.y) || !std::isfinite(ReferenceScale.z) ||
			!std::isfinite(ReferenceOrientation.w) || !std::isfinite(ReferenceOrientation.x) ||
			!std::isfinite(ReferenceOrientation.y) || !std::isfinite(ReferenceOrientation.z))
		{
			return false;
		}

		// A zero reference quaternion cannot define a reference branch.
		T const referenceLengthSquared =
			ReferenceOrientation.w * ReferenceOrientation.w + ReferenceOrientation.x * ReferenceOrientation.x +
			ReferenceOrientation.y * ReferenceOrientation.y + ReferenceOrientation.z * ReferenceOrientation.z;
		if(!(referenceLengthSquared > static_cast<T>(0)))
			return false;

		qua<float, defaultp> const referenceOrientation = normalize(ReferenceOrientation);

		// Use the regular decomposition as the canonical branch and as the
		// singularity check, so matrices rejected by decompose() are rejected
		// here as well.
		vec<3, T, defaultp> baseScale, baseTranslation, baseSkew;
		qua<T, defaultp> baseOrientation;
		vec<4, T, defaultp> perspective;
		if(!decompose(ModelMatrix, baseScale, baseOrientation, baseTranslation, baseSkew, perspective))
			return false;
		baseOrientation = normalize(baseOrientation);

		struct Branch
		{
			T dx, dy, dz;
			T w, x, y, z;
		};

		// Stable axis-sign order: no flip, flip (x,y), flip (x,z), flip (y,z).
		static Branch const branches[4] =
		{
			{  static_cast<T>(1),  static_cast<T>(1),  static_cast<T>(1), static_cast<T>(1), static_cast<T>(0), static_cast<T>(0), static_cast<T>(0) },
			{ static_cast<T>(-1), static_cast<T>(-1),  static_cast<T>(1), static_cast<T>(0), static_cast<T>(0), static_cast<T>(0), static_cast<T>(1) },
			{ static_cast<T>(-1),  static_cast<T>(1), static_cast<T>(-1), static_cast<T>(0), static_cast<T>(0), static_cast<T>(1), static_cast<T>(0) },
			{  static_cast<T>(1), static_cast<T>(-1), static_cast<T>(-1), static_cast<T>(0), static_cast<T>(1), static_cast<T>(0), static_cast<T>(0) }
		};

		int bestMismatch = 4;
		T bestAbsoluteDot = static_cast<T>(-1);
		int bestBranch = 0;

		for(int b = 0; b < 4; ++b)
		{
			vec<3, T, defaultp> const candidateScale(
				baseScale.x * branches[b].dx,
				baseScale.y * branches[b].dy,
				baseScale.z * branches[b].dz);

			qua<T, defaultp> const candidateOrientation = normalize(baseOrientation * qua<T, defaultp>::wxyz(
				branches[b].w, branches[b].x, branches[b].y, branches[b].z));

			// Count the axes whose scale sign disagrees with the reference scale.
			// Axes with a zero reference scale are skipped.
			int mismatch = 0;
			for(length_t a = 0; a < 3; ++a)
			{
				T const referenceValue = ReferenceScale[a];
				if(referenceValue == static_cast<T>(0))
					continue;

				T const candidateValue = candidateScale[a];
				int const candidateSign = (candidateValue > static_cast<T>(0)) ? 1 : ((candidateValue < static_cast<T>(0)) ? -1 : 0);
				int const referenceSign = (referenceValue > static_cast<T>(0)) ? 1 : -1;
				if(candidateSign != referenceSign)
					++mismatch;
			}

			T const absoluteDot = std::fabs(dot(candidateOrientation, referenceOrientation));

			bool const better =
				(mismatch < bestMismatch) ||
				(mismatch == bestMismatch && absoluteDot > bestAbsoluteDot);
			if(better)
			{
				bestMismatch = mismatch;
				bestAbsoluteDot = absoluteDot;
				bestBranch = b;
			}
		}

		Branch const& selected = branches[bestBranch];

		vec<3, T, defaultp> const finalScale(
			baseScale.x * selected.dx,
			baseScale.y * selected.dy,
			baseScale.z * selected.dz);

		vec<3, T, defaultp> const finalSkew(
			baseSkew.x * selected.dy * selected.dz,
			baseSkew.y * selected.dx * selected.dz,
			baseSkew.z * selected.dx * selected.dy);

		qua<T, defaultp> finalOrientation = normalize(baseOrientation * qua<T, defaultp>::wxyz(
			selected.w, selected.x, selected.y, selected.z));

		// Keep q and -q in the same hemisphere as the reference orientation.
		// When the dot product is exactly zero, fix the sign by making the first
		// non-zero component of (w, x, y, z) positive.
		T signedDot = dot(finalOrientation, referenceOrientation);
		if(signedDot < static_cast<T>(0))
		{
			finalOrientation = -finalOrientation;
		}
		else if(signedDot == static_cast<T>(0))
		{
			bool flip = false;
			if(finalOrientation.w != static_cast<T>(0))
				flip = finalOrientation.w < static_cast<T>(0);
			else if(finalOrientation.x != static_cast<T>(0))
				flip = finalOrientation.x < static_cast<T>(0);
			else if(finalOrientation.y != static_cast<T>(0))
				flip = finalOrientation.y < static_cast<T>(0);
			else
				flip = finalOrientation.z < static_cast<T>(0);

			if(flip)
				finalOrientation = -finalOrientation;
		}

		Scale = finalScale;
		Orientation = finalOrientation;
		Translation = baseTranslation;
		Skew = finalSkew;

		return true;
	}
}//namespace glm
