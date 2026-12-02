/// @ref gtx_matrix_decompose

#include "../gtc/constants.hpp"
#include "../gtc/epsilon.hpp"
#include "../gtx/transform.hpp"

#include <cmath>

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

	// Continuous decompose with a reference pose (the previous keyframe).
	//
	// The original decompose returns one canonical branch: its scale signs
	// are all equal (all positive for a positive determinant, all negative
	// for a mirrored matrix) and its quaternion is one fixed sign of the
	// double cover. The same matrix has a family of equivalent decompositions
	// obtained by flipping an even number of scale axes together with the
	// matching 180 degree coordinate rotation and the corresponding shear
	// sign changes. Enumerating those branches and picking the one closest to
	// the reference pose keeps consecutive keyframes on the same branch so
	// frame interpolation does not pass through a sign flip.
	//
	// Float affine matrices only; the signature matches task_support/api.md.
	GLM_FUNC_QUALIFIER bool decomposeContinuous(
		mat4 const& ModelMatrix,
		vec3 const& ReferenceScale,
		quat const& ReferenceOrientation,
		vec3 & Scale,
		quat & Orientation,
		vec3 & Translation,
		vec3 & Skew)
	{
		// Every matrix element and every reference component must be finite.
		for(length_t c = 0; c < 4; ++c)
		for(length_t r = 0; r < 4; ++r)
		{
			if(!std::isfinite(ModelMatrix[c][r]))
				return false;
		}
		for(length_t i = 0; i < 3; ++i)
		{
			if(!std::isfinite(ReferenceScale[i]))
				return false;
		}
		if(!std::isfinite(ReferenceOrientation.w) ||
			!std::isfinite(ReferenceOrientation.x) ||
			!std::isfinite(ReferenceOrientation.y) ||
			!std::isfinite(ReferenceOrientation.z))
			return false;

		// Only pure affine matrices with the exact last row (0,0,0,1) are
		// supported; perspective matrices are rejected.
		if(ModelMatrix[0][3] != 0.0f ||
			ModelMatrix[1][3] != 0.0f ||
			ModelMatrix[2][3] != 0.0f ||
			ModelMatrix[3][3] != 1.0f)
			return false;

		// A zero reference quaternion carries no orientation branch.
		if(ReferenceOrientation.w == 0.0f &&
			ReferenceOrientation.x == 0.0f &&
			ReferenceOrientation.y == 0.0f &&
			ReferenceOrientation.z == 0.0f)
			return false;

		// The original decomposition is the singularity gate and supplies the
		// known-good branch from which the equivalent branches are derived.
		// All outputs are assigned only at the very end, so any failure above
		// (or below) leaves the caller's existing values intact.
		vec3 BaseScale;
		quat BaseOrientation;
		vec3 BaseTranslation;
		vec3 BaseSkew;
		vec4 BasePerspective;
		if(!decompose(ModelMatrix, BaseScale, BaseOrientation, BaseTranslation, BaseSkew, BasePerspective))
			return false;

		// Normalize the reference quaternion without overflow when its
		// components are close to the floating-point range. Dividing by the
		// largest absolute component first keeps every scaled component in
		// [-1, 1] (a reciprocal multiply could overflow for tiny components).
		float const refMax = max(
			max(abs(ReferenceOrientation.w), abs(ReferenceOrientation.x)),
			max(abs(ReferenceOrientation.y), abs(ReferenceOrientation.z)));
		quat ReferenceNormalized = normalize(ReferenceOrientation / refMax);

		struct Branch
		{
			vec3 scale;
			quat orientation;
			vec3 skew;
			int mismatch;
			float absoluteDot;
			int signOrder;
		};

		Branch Branches[4];
		int BranchCount = 0;

		// Even-parity sign masks relative to the canonical branch. Bit i
		// (i = 0: x, 1: y, 2: z) set means scale axis i is negated.
		// An even number of negated axes makes the accompanying diagonal sign
		// matrix a proper rotation (identity or a 180 degree axis rotation),
		// which a quaternion can represent.
		int const SignMasks[4] = {0, 3, 5, 6};
		for(int mi = 0; mi < 4; ++mi)
		{
			int const mask = SignMasks[mi];
			float const sx = (mask & 1) ? -1.0f : 1.0f;
			float const sy = (mask & 2) ? -1.0f : 1.0f;
			float const sz = (mask & 4) ? -1.0f : 1.0f;
			vec3 const sigma(sx, sy, sz);

			// Candidate scale signs: S' = D(sigma) * S_base.
			vec3 candidateScale = BaseScale * sigma;

			// Quaternion of D(sigma): identity or a 180 degree rotation
			// about the axis whose sign stays positive (GLM quat ctor is
			// (w, x, y, z) in the default data layout).
			quat signRotation;
			if(mask == 0)
				signRotation = quat(1.0f, 0.0f, 0.0f, 0.0f); // identity
			else if(mask == 3)
				signRotation = quat(0.0f, 0.0f, 0.0f, 1.0f); // D(-1,-1,+1): pi about z
			else if(mask == 5)
				signRotation = quat(0.0f, 0.0f, 1.0f, 0.0f); // D(-1,+1,-1): pi about y
			else
				signRotation = quat(0.0f, 1.0f, 0.0f, 0.0f); // D(+1,-1,-1): pi about x

			// R' = R_base * D(sigma).
			quat candidateOrientation = normalize(BaseOrientation * signRotation);

			// The recompose shear factor is the unit upper-triangular matrix
			// H = [[1, skew.z, skew.y], [0, 1, skew.x], [0, 0, 1]].
			// Absorbing D(sigma) on both sides gives H' = D H D, so each
			// shear entry is multiplied by the signs of its two axes. This
			// keeps shear direction and mirror direction consistent with the
			// new rotation and scale.
			vec3 candidateSkew(
				BaseSkew.x * sy * sz,
				BaseSkew.y * sx * sz,
				BaseSkew.z * sx * sy);

			// Keep only branches that actually recompose the input matrix.
			mat4 rebuilt = recompose(
				candidateScale, candidateOrientation, BaseTranslation,
				candidateSkew, vec4(0.0f, 0.0f, 0.0f, 1.0f));
			bool matches = true;
			for(length_t c = 0; c < 4 && matches; ++c)
			for(length_t r = 0; r < 4; ++r)
			{
				float const tolerance = 1.0e-4f * max(1.0f, abs(ModelMatrix[c][r]));
				if(abs(rebuilt[c][r] - ModelMatrix[c][r]) > tolerance)
				{
					matches = false;
					break;
				}
			}
			if(!matches)
				continue;

			// Selection cost: number of non-zero reference scale axes whose
			// candidate sign disagrees with the reference sign. Zero reference
			// scale axes are skipped.
			int mismatch = 0;
			for(length_t i = 0; i < 3; ++i)
			{
				if(ReferenceScale[i] == 0.0f)
					continue;
				if((candidateScale[i] < 0.0f) != (ReferenceScale[i] < 0.0f))
					++mismatch;
			}

			// Orientation proximity, invariant to the quaternion double cover.
			float const absoluteDot = abs(dot(candidateOrientation, ReferenceNormalized));

			// Stable residual tie-break: encode the candidate's absolute
			// negative-sign pattern in fixed axis order x (bit 2), y (bit 1),
			// z (bit 0); the smallest key wins (positive sign preferred on
			// the earliest axis). This order is independent of the canonical
			// branch returned by decompose.
			int const signOrder =
				(candidateScale.x < 0.0f ? 4 : 0) |
				(candidateScale.y < 0.0f ? 2 : 0) |
				(candidateScale.z < 0.0f ? 1 : 0);

			Branches[BranchCount++] = Branch{
				candidateScale, candidateOrientation, candidateSkew,
				mismatch, absoluteDot, signOrder};
		}

		if(BranchCount == 0)
			return false;

		int best = 0;
		for(int i = 1; i < BranchCount; ++i)
		{
			Branch const& current = Branches[i];
			Branch const& incumbent = Branches[best];
			if(current.mismatch != incumbent.mismatch)
			{
				if(current.mismatch < incumbent.mismatch)
					best = i;
			}
			else if(current.absoluteDot != incumbent.absoluteDot)
			{
				if(current.absoluteDot > incumbent.absoluteDot)
					best = i;
			}
			else if(current.signOrder < incumbent.signOrder)
			{
				best = i;
			}
		}

		Branch const& chosen = Branches[best];

		// Align the returned quaternion hemisphere with the reference so the
		// dot product is non-negative. A quaternion and its negation encode
		// the same rotation; flipping here only selects the stable hemisphere
		// for interpolation.
		quat chosenOrientation = chosen.orientation;
		float const alignmentDot = dot(chosenOrientation, ReferenceNormalized);
		if(alignmentDot < 0.0f)
		{
			chosenOrientation = -chosenOrientation;
		}
		else if(alignmentDot == 0.0f)
		{
			// Exactly perpendicular: no sign can make the dot positive, so
			// apply the fixed canonical sign rule: make the first non-zero
			// component in (w, x, y, z) order positive.
			float const components[4] = {
				chosenOrientation.w, chosenOrientation.x,
				chosenOrientation.y, chosenOrientation.z};
			for(int i = 0; i < 4; ++i)
			{
				if(components[i] != 0.0f)
				{
					if(components[i] < 0.0f)
						chosenOrientation = -chosenOrientation;
					break;
				}
			}
		}

		Scale = chosen.scale;
		Orientation = chosenOrientation;
		Translation = BaseTranslation;
		Skew = chosen.skew;
		return true;
	}
}//namespace glm
