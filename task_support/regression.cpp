// Regression checks for glm::decomposeContinuous (gtx_matrix_decompose).
//
// Compile/run through task_support/check.sh. The harness renames main to
// task_user_main, includes task_support/check.h, and expects TASK_CHECK based
// assertions plus a normal (zero) return.

#define GLM_ENABLE_EXPERIMENTAL
#include <glm/gtx/matrix_decompose.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtx/quaternion.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <cmath>
#include <limits>
#include <algorithm>

#include "check.h"

namespace
{
	using glm::mat4;
	using glm::quat;
	using glm::vec3;
	using glm::vec4;

	float const kRecomposeTolerance = 2.0e-5f;

	// Per-element relative error normalized the way the task specifies:
	// |actual - expected| < 2e-5 * max(1, |expected|).
	float maxScaledError(mat4 const& expected, mat4 const& actual)
	{
		float worst = 0.0f;
		for (int column = 0; column < 4; ++column)
		{
			for (int row = 0; row < 4; ++row)
			{
				float const reference = expected[column][row];
				float const denominator = std::max(1.0f, std::abs(reference));
				worst = std::max(worst, std::abs(reference - actual[column][row]) / denominator);
			}
		}
		return worst;
	}

	void checkRecompose(mat4 const& original, vec3 const& scale, quat const& orientation, vec3 const& translation, vec3 const& skew)
	{
		mat4 const rebuilt = glm::recompose(scale, orientation, translation, skew, vec4(0, 0, 0, 1));
		TASK_CHECK(maxScaledError(original, rebuilt) < kRecomposeTolerance);
	}

	// The four equivalent sign branches of a mirrored/sheared affine matrix.
	// Each flip negates two scale axes and post-multiplies the orientation by a
	// 180 degree rotation; skew components and the mirror direction follow so
	// that the recomposition is identical.
	struct FlipBranch
	{
		float dx, dy, dz;
		float qw, qx, qy, qz; // 180 degree quaternion (w, x, y, z)
	};

	FlipBranch const kBranches[4] =
	{
		{  1.0f,  1.0f,  1.0f, 1.0f, 0.0f, 0.0f, 0.0f }, // no flip
		{ -1.0f, -1.0f,  1.0f, 0.0f, 0.0f, 0.0f, 1.0f }, // flip (x, y)
		{ -1.0f,  1.0f, -1.0f, 0.0f, 0.0f, 1.0f, 0.0f }, // flip (x, z)
		{  1.0f, -1.0f, -1.0f, 0.0f, 1.0f, 0.0f, 0.0f }  // flip (y, z)
	};

	int signOf(float value)
	{
		return value > 0.0f ? 1 : (value < 0.0f ? -1 : 0);
	}

	// Smallest number of non-zero reference-scale axes whose sign can disagree
	// with an equivalent branch of the matrix, skipping zero reference axes.
	int achievableMismatch(mat4 const& matrix, vec3 const& referenceScale)
	{
		vec3 baseScale, baseTranslation, baseSkew;
		quat baseOrientation;
		vec4 perspective;
		bool const decomposed = glm::decompose(matrix, baseScale, baseOrientation, baseTranslation, baseSkew, perspective);
		TASK_CHECK(decomposed);

		int best = 4;
		for (int branch = 0; branch < 4; ++branch)
		{
			int mismatch = 0;
			for (int axis = 0; axis < 3; ++axis)
			{
				float const reference = referenceScale[axis];
				if (reference == 0.0f)
					continue;
				float const candidate = baseScale[axis] * (axis == 0 ? kBranches[branch].dx : (axis == 1 ? kBranches[branch].dy : kBranches[branch].dz));
				if (signOf(candidate) != signOf(reference))
					++mismatch;
			}
			best = std::min(best, mismatch);
		}
		return best;
	}

	vec3 branchScale(vec3 const& baseScale, FlipBranch const& branch)
	{
		return vec3(baseScale.x * branch.dx, baseScale.y * branch.dy, baseScale.z * branch.dz);
	}

	quat branchOrientation(quat const& baseOrientation, FlipBranch const& branch)
	{
		return glm::normalize(baseOrientation * quat(branch.qw, branch.qx, branch.qy, branch.qz));
	}

	struct SourcePose
	{
		vec3 scale;
		vec3 translation;
		vec3 skew;
		quat orientation;
	};

	mat4 buildPose(SourcePose const& pose)
	{
		return glm::recompose(pose.scale, pose.orientation, pose.translation, pose.skew, vec4(0, 0, 0, 1));
	}

	// ------------------------------------------------------------------
	// A short sequence of mirrored, sheared frames. The reference pose of
	// every frame is the previous frame's output, mimicking a keyframe import.
	// ------------------------------------------------------------------
	SourcePose const kSequence[4] =
	{
		{ vec3(-2.0f, 1.5f, 3.0f), vec3( 0.5f, -1.0f, 2.0f), vec3( 0.20f, -0.10f, 0.30f), glm::angleAxis(0.40f, glm::normalize(vec3(0.3f, 1.0f, 0.2f))) },
		{ vec3(-2.2f, 1.4f, 2.8f), vec3( 0.6f, -0.9f, 2.1f), vec3( 0.18f, -0.06f, 0.26f), glm::angleAxis(0.55f, glm::normalize(vec3(0.4f, 0.9f, -0.1f))) },
		{ vec3(-2.4f, 1.3f, 2.6f), vec3( 0.7f, -0.8f, 2.2f), vec3( 0.15f, -0.02f, 0.22f), glm::angleAxis(0.72f, glm::normalize(vec3(0.5f, 0.8f, -0.3f))) },
		{ vec3(-2.6f, 1.2f, 2.4f), vec3( 0.8f, -0.7f, 2.3f), vec3( 0.12f,  0.02f, 0.18f), glm::angleAxis(0.95f, glm::normalize(vec3(0.6f, 0.7f, -0.4f))) }
	};

	void testMirroredShearedSequence()
	{
		vec3 referenceScale = kSequence[0].scale;
		quat referenceOrientation = glm::normalize(kSequence[0].orientation);

		vec3 decomposedScale[4];
		quat decomposedOrientation[4];
		vec3 decomposedTranslation[4];
		vec3 decomposedSkew[4];

		for (int frame = 0; frame < 4; ++frame)
		{
			mat4 const matrix = buildPose(kSequence[frame]);

			vec3 scale, translation, skew;
			quat orientation;
			bool const ok = glm::decomposeContinuous(matrix, referenceScale, referenceOrientation, scale, orientation, translation, skew);
			TASK_CHECK(ok);

			// Round-trip: every element of the recomposition matches the source.
			checkRecompose(matrix, scale, orientation, translation, skew);

			// The returned orientation lives in the reference hemisphere.
			TASK_CHECK(glm::dot(orientation, referenceOrientation) >= 0.0f);

			// The chosen branch is as sign-consistent as any equivalent branch.
			int selectedMismatch = 0;
			for (int axis = 0; axis < 3; ++axis)
			{
				if (referenceScale[axis] == 0.0f)
					continue;
				if (signOf(scale[axis]) != signOf(referenceScale[axis]))
					++selectedMismatch;
			}
			TASK_CHECK(selectedMismatch == achievableMismatch(matrix, referenceScale));

			decomposedScale[frame] = scale;
			decomposedOrientation[frame] = orientation;
			decomposedTranslation[frame] = translation;
			decomposedSkew[frame] = skew;

			referenceScale = scale;
			referenceOrientation = orientation;
		}

		// The sequence is continuous: each returned orientation is close to the
		// source pose and carries the shortest arc forward.
		for (int frame = 0; frame < 4; ++frame)
		{
			quat const source = glm::normalize(kSequence[frame].orientation);
			TASK_CHECK(glm::dot(decomposedOrientation[frame], source) > 1.0f - 1.0e-4f);
		}

		// Interpolated middle pose between the first and last frame. Because the
		// sign branches are aligned, the half-way orientation must be the half-way
		// source rotation rather than a long-arc flip.
		quat const& first = decomposedOrientation[0];
		quat const& last = decomposedOrientation[3];
		TASK_CHECK(glm::dot(first, last) >= 0.0f);

		quat const middle = glm::normalize(first + last);
		quat const sourceFirst = glm::normalize(kSequence[0].orientation);
		quat const sourceLast = glm::normalize(kSequence[3].orientation);
		TASK_CHECK(glm::dot(sourceFirst, sourceLast) >= 0.0f);
		quat const sourceMiddle = glm::normalize(sourceFirst + sourceLast);

		TASK_CHECK(std::abs(glm::length(middle) - 1.0f) < 1.0e-5f);
		TASK_CHECK(glm::dot(middle, sourceMiddle) > 1.0f - 1.0e-4f);

		// The half-way pose sits at half the source angle from the first frame.
		float const halfAngle = std::acos(std::min(1.0f, std::abs(glm::dot(sourceFirst, sourceLast))));
		float const middleAngle = std::acos(std::min(1.0f, std::abs(glm::dot(sourceFirst, middle))));
		TASK_CHECK(std::abs(middleAngle - 0.5f * halfAngle) < 1.0e-3f);

		// Recompose the interpolated pose as well and confirm it stays affine.
		vec3 const middleScale = 0.5f * (decomposedScale[0] + decomposedScale[3]);
		vec3 const middleTranslation = 0.5f * (decomposedTranslation[0] + decomposedTranslation[3]);
		vec3 const middleSkew = 0.5f * (decomposedSkew[0] + decomposedSkew[3]);
		mat4 const middleMatrix = glm::recompose(middleScale, middle, middleTranslation, middleSkew, vec4(0, 0, 0, 1));
		for (int column = 0; column < 4; ++column)
		{
			for (int row = 0; row < 4; ++row)
				TASK_CHECK(std::isfinite(middleMatrix[column][row]));
		}
		TASK_CHECK(middleMatrix[0][3] == 0.0f);
		TASK_CHECK(middleMatrix[1][3] == 0.0f);
		TASK_CHECK(middleMatrix[2][3] == 0.0f);
		TASK_CHECK(middleMatrix[3][3] == 1.0f);
	}

	// ------------------------------------------------------------------
	// Every equivalent reference branch must be reproduced exactly.
	// ------------------------------------------------------------------
	void testReferenceBranches()
	{
		SourcePose const pose =
		{
			vec3(2.0f, -1.3f, -2.7f), vec3(-0.4f, 0.9f, 1.7f), vec3(0.22f, -0.17f, 0.31f),
			glm::angleAxis(0.83f, glm::normalize(vec3(-0.4f, 1.0f, 0.5f)))
		};
		mat4 const matrix = buildPose(pose);

		vec3 baseScale, baseTranslation, baseSkew;
		quat baseOrientation;
		vec4 perspective;
		TASK_CHECK(glm::decompose(matrix, baseScale, baseOrientation, baseTranslation, baseSkew, perspective));
		baseOrientation = glm::normalize(baseOrientation);

		for (int branch = 0; branch < 4; ++branch)
		{
			FlipBranch const& flip = kBranches[branch];
			vec3 const referenceScale = branchScale(baseScale, flip);
			quat const referenceOrientation = branchOrientation(baseOrientation, flip);

			vec3 scale, translation, skew;
			quat orientation;
			bool const ok = glm::decomposeContinuous(matrix, referenceScale, referenceOrientation, scale, orientation, translation, skew);
			TASK_CHECK(ok);
			checkRecompose(matrix, scale, orientation, translation, skew);

			// The reference branch is available, so it must be selected exactly.
			TASK_CHECK(signOf(scale.x) == signOf(referenceScale.x));
			TASK_CHECK(signOf(scale.y) == signOf(referenceScale.y));
			TASK_CHECK(signOf(scale.z) == signOf(referenceScale.z));
			TASK_CHECK(glm::dot(orientation, referenceOrientation) > 1.0f - 1.0e-4f);
			TASK_CHECK(glm::length(orientation) > 1.0f - 1.0e-5f);
		}
	}

	// ------------------------------------------------------------------
	// A reference quaternion and its negation describe the same branch and
	// must yield opposite but equivalent orientations, both hemisphere aligned.
	// ------------------------------------------------------------------
	void testReferenceQuaternionSign()
	{
		SourcePose const pose =
		{
			vec3(-1.7f, 1.1f, 2.9f), vec3(1.2f, 0.3f, -0.8f), vec3(-0.14f, 0.21f, -0.09f),
			glm::angleAxis(1.15f, glm::normalize(vec3(0.2f, -0.6f, 0.8f)))
		};
		mat4 const matrix = buildPose(pose);
		vec3 const referenceScale(pose.scale);

		// The reference points at the branch that reproduces the source pose, so
		// the returned orientation is the source orientation up to sign.
		quat const referenceOrientation = glm::normalize(pose.orientation);
		quat const negatedReference = -referenceOrientation;

		vec3 scalePos, translationPos, skewPos;
		quat orientationPos;
		TASK_CHECK(glm::decomposeContinuous(matrix, referenceScale, referenceOrientation, scalePos, orientationPos, translationPos, skewPos));
		checkRecompose(matrix, scalePos, orientationPos, translationPos, skewPos);
		TASK_CHECK(glm::dot(orientationPos, referenceOrientation) >= 0.0f);

		vec3 scaleNeg, translationNeg, skewNeg;
		quat orientationNeg;
		TASK_CHECK(glm::decomposeContinuous(matrix, referenceScale, negatedReference, scaleNeg, orientationNeg, translationNeg, skewNeg));
		checkRecompose(matrix, scaleNeg, orientationNeg, translationNeg, skewNeg);
		TASK_CHECK(glm::dot(orientationNeg, negatedReference) >= 0.0f);

		// Same branch, same magnitude: the two results are q and -q.
		TASK_CHECK(glm::dot(orientationNeg, -orientationPos) > 1.0f - 1.0e-5f);
		TASK_CHECK(scalePos == scaleNeg);

		// Both are exact: each result is aligned with its own reference, which
		// makes them antipodal although they describe the same rotation.
		TASK_CHECK(glm::dot(orientationPos, pose.orientation) > 1.0f - 1.0e-5f);
		TASK_CHECK(glm::dot(orientationNeg, pose.orientation) < -1.0f + 1.0e-5f);
	}

	// ------------------------------------------------------------------
	// Equal sign-mismatch count: the branch whose pose is closest to the
	// reference orientation must win, even though several branches share the
	// same cost. The identity matrix makes all four branches available.
	// ------------------------------------------------------------------
	void testEqualSignCountUsesPoseDistance()
	{
		mat4 const matrix = glm::mat4(1.0f);
		// Sign pattern (+,-,+): branches 0, 1 and 3 each have exactly one
		// mismatching axis, branch 2 has three, so cost cannot decide.
		vec3 const referenceScale(1.0f, -1.0f, 1.0f);

		quat const branchOrientation[4] =
		{
			quat(1.0f, 0.0f, 0.0f, 0.0f),
			quat(0.0f, 0.0f, 0.0f, 1.0f),
			quat(0.0f, 0.0f, 1.0f, 0.0f),
			quat(0.0f, 1.0f, 0.0f, 0.0f)
		};

		// Reference close to the no-flip (identity) branch but not aligned: the
		// three tied branches have clearly different pose distances.
		quat const referenceOrientation = glm::normalize(quat(1.0f, 0.0f, 0.0f, 0.9f));
		float const distanceIdentity = std::fabs(glm::dot(branchOrientation[0], referenceOrientation));
		float const distanceXY = std::fabs(glm::dot(branchOrientation[1], referenceOrientation));
		float const distanceYZ = std::fabs(glm::dot(branchOrientation[3], referenceOrientation));
		TASK_CHECK(distanceIdentity > distanceXY);
		TASK_CHECK(distanceIdentity > distanceYZ);

		vec3 scale, translation, skew;
		quat orientation;
		TASK_CHECK(glm::decomposeContinuous(matrix, referenceScale, referenceOrientation, scale, orientation, translation, skew));
		checkRecompose(matrix, scale, orientation, translation, skew);

		// The no-flip branch is the closest of the tied branches and wins.
		TASK_CHECK(scale.x > 0.0f);
		TASK_CHECK(scale.y > 0.0f);
		TASK_CHECK(scale.z > 0.0f);
		TASK_CHECK(std::abs(orientation.w) > 1.0f - 1.0e-5f);

		// The same cost is paid by (x,y) and (y,z), but those poses are farther.
		TASK_CHECK(glm::dot(orientation, referenceOrientation) > distanceXY);
		TASK_CHECK(glm::dot(orientation, referenceOrientation) > distanceYZ);

		// Move the reference next to the (y,z) branch and it must win instead.
		quat const nearYZ = glm::normalize(branchOrientation[3] + 0.1f * quat(1.0f, 0.2f, -0.1f, 0.05f));
		vec3 scaleYZ, translationYZ, skewYZ;
		quat orientationYZ;
		TASK_CHECK(glm::decomposeContinuous(matrix, referenceScale, nearYZ, scaleYZ, orientationYZ, translationYZ, skewYZ));
		checkRecompose(matrix, scaleYZ, orientationYZ, translationYZ, skewYZ);
		TASK_CHECK(scaleYZ.x > 0.0f);
		TASK_CHECK(scaleYZ.y < 0.0f);
		TASK_CHECK(scaleYZ.z < 0.0f);
		TASK_CHECK(glm::dot(orientationYZ, nearYZ) > distanceIdentity);
	}

	// ------------------------------------------------------------------
	// Exact tie on both sign count and |dot|: the stable axis-sign order
	// (no flip, then (x,y), then (x,z), then (y,z)) resolves it.
	// ------------------------------------------------------------------
	void testStableOrderOnFullTie()
	{
		mat4 const matrix = glm::mat4(1.0f);

		// With a zero reference scale every branch costs zero. This reference
		// quaternion is equidistant from the identity and the (x,y) flip branch.
		quat const referenceOrientation = glm::normalize(quat(1.0f, 0.0f, 0.0f, 1.0f));
		float const identityDot = std::fabs(glm::dot(quat(1.0f, 0.0f, 0.0f, 0.0f), referenceOrientation));
		float const flipDot = std::fabs(glm::dot(quat(0.0f, 0.0f, 0.0f, 1.0f), referenceOrientation));
		TASK_CHECK(std::abs(identityDot - flipDot) < 1.0e-6f); // the tie is real

		vec3 scale, translation, skew;
		quat orientation;
		TASK_CHECK(glm::decomposeContinuous(matrix, vec3(0.0f), referenceOrientation, scale, orientation, translation, skew));
		checkRecompose(matrix, scale, orientation, translation, skew);

		// Stable order keeps the no-flip branch: scale stays positive.
		TASK_CHECK(scale.x > 0.0f);
		TASK_CHECK(scale.y > 0.0f);
		TASK_CHECK(scale.z > 0.0f);
		// The no-flip branch leaves the orientation at the identity (up to sign).
		TASK_CHECK(std::abs(orientation.w) > 1.0f - 1.0e-5f);
		TASK_CHECK(std::abs(orientation.x) < 1.0e-5f);
	}

	// ------------------------------------------------------------------
	// Exactly zero dot with the reference: the fixed sign rule makes the
	// first non-zero component of (w, x, y, z) positive.
	// ------------------------------------------------------------------
	void testZeroDotFixedSign()
	{
		mat4 const matrix = glm::mat4(1.0f);
		// The no-flip identity orientation has a dot of exactly zero with the
		// purely vector (180 degree) reference. Its first non-zero component is w
		// = 1 > 0, so the identity is returned unchanged.
		quat const referenceOrientation(0.0f, 0.0f, 0.0f, 1.0f);

		vec3 scale, translation, skew;
		quat orientation;
		TASK_CHECK(glm::decomposeContinuous(matrix, vec3(1.0f), referenceOrientation, scale, orientation, translation, skew));
		checkRecompose(matrix, scale, orientation, translation, skew);

		float const signedDot = glm::dot(orientation, referenceOrientation);
		TASK_CHECK(signedDot == 0.0f);
		// Stable order keeps the no-flip branch (positive scale, orientation +w).
		TASK_CHECK(scale.x > 0.0f);
		TASK_CHECK(scale.y > 0.0f);
		TASK_CHECK(scale.z > 0.0f);
		TASK_CHECK(orientation.w > 0.0f);

		// A reference whose dot with the identity is exactly zero but whose own
		// first non-zero component is negative: the rule still normalizes the
		// result, never the reference, and the returned quaternion stays positive
		// in its first non-zero component.
		quat const negativeReference(0.0f, 0.0f, 0.0f, -1.0f);
		vec3 scaleNeg, translationNeg, skewNeg;
		quat orientationNeg;
		TASK_CHECK(glm::decomposeContinuous(matrix, vec3(1.0f), negativeReference, scaleNeg, orientationNeg, translationNeg, skewNeg));
		checkRecompose(matrix, scaleNeg, orientationNeg, translationNeg, skewNeg);
		TASK_CHECK(glm::dot(orientationNeg, negativeReference) == 0.0f);
		TASK_CHECK(orientationNeg.w > 0.0f);
	}

	// ------------------------------------------------------------------
	// Invalid inputs fail and leave the caller's outputs untouched.
	// ------------------------------------------------------------------
	void expectFailureLeavesOutputs(mat4 const& matrix, vec3 const& referenceScale, quat const& referenceOrientation)
	{
		vec3 scale(9.0f), translation(9.0f), skew(9.0f);
		quat orientation(9.0f, 9.0f, 9.0f, 9.0f);
		vec3 const savedScale = scale;
		vec3 const savedTranslation = translation;
		vec3 const savedSkew = skew;
		quat const savedOrientation = orientation;

		bool const ok = glm::decomposeContinuous(matrix, referenceScale, referenceOrientation, scale, orientation, translation, skew);
		TASK_CHECK(!ok);
		TASK_CHECK(scale == savedScale);
		TASK_CHECK(translation == savedTranslation);
		TASK_CHECK(skew == savedSkew);
		TASK_CHECK(orientation == savedOrientation);
	}

	void testInvalidInputs()
	{
		SourcePose const pose =
		{
			vec3(1.6f, -1.2f, 2.2f), vec3(0.3f, -0.7f, 0.9f), vec3(0.25f, 0.05f, -0.12f),
			glm::angleAxis(0.47f, glm::normalize(vec3(-0.3f, 0.4f, 0.9f)))
		};
		mat4 const matrix = buildPose(pose);
		vec3 const referenceScale = pose.scale;
		quat const referenceOrientation = glm::normalize(pose.orientation);

		// Zero reference quaternion.
		expectFailureLeavesOutputs(matrix, referenceScale, quat(0.0f, 0.0f, 0.0f, 0.0f));

		// Matrix that the existing decompose() rejects as singular.
		mat4 singular(1.0f);
		singular[0] = vec4(1.0f, 1.0f, 1.0f, 0.0f);
		singular[1] = vec4(2.0f, 2.0f, 2.0f, 0.0f);
		singular[2] = vec4(3.0f, 3.0f, 3.0f, 0.0f);
		singular[3] = vec4(0.0f, 0.0f, 0.0f, 1.0f);
		expectFailureLeavesOutputs(singular, referenceScale, referenceOrientation);

		// Perspective partition present.
		mat4 perspectiveMatrix = matrix;
		perspectiveMatrix[0][3] = 0.25f;
		expectFailureLeavesOutputs(perspectiveMatrix, referenceScale, referenceOrientation);

		// Last row not exactly (0, 0, 0, 1).
		mat4 nonAffine = matrix;
		nonAffine[3] = vec4(0.0f, 0.0f, 0.0f, 2.0f);
		expectFailureLeavesOutputs(nonAffine, referenceScale, referenceOrientation);

		// Non-finite matrix element.
		mat4 nonFinite = matrix;
		nonFinite[1][2] = std::numeric_limits<float>::quiet_NaN();
		expectFailureLeavesOutputs(nonFinite, referenceScale, referenceOrientation);

		// Non-finite reference scale.
		expectFailureLeavesOutputs(matrix, vec3(1.0f, std::numeric_limits<float>::infinity(), 1.0f), referenceOrientation);
	}
}

int main()
{
	testMirroredShearedSequence();
	testReferenceBranches();
	testReferenceQuaternionSign();
	testEqualSignCountUsesPoseDistance();
	testStableOrderOnFullTie();
	testZeroDotFixedSign();
	testInvalidInputs();
	return 0;
}
