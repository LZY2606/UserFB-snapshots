// Regression for glm::decomposeContinuous (glm/gtx/matrix_decompose.hpp).
//
// Build/run is driven by task_support/check.sh:
//   c++ -std=c++17 -UNDEBUG -O2 -I . -Dmain=task_user_main \
//       -include task_support/check.h -c task_support/regression.cpp
// and linked with task_support/test_runner.c. Every real behavior assertion
// goes through TASK_CHECK from task_support/check.h; the runner counts the
// checks and requires task_user_main (this main, renamed by -Dmain) to
// return 0.

#define GLM_ENABLE_EXPERIMENTAL
#include <glm/gtx/matrix_decompose.hpp>
#include <glm/gtc/quaternion.hpp>

#include "task_support/check.h"

#include <cmath>
#include <cstdio>
#include <limits>
#include <vector>

using namespace glm;

namespace {

// Largest per-element relative error using the contract denominator
// max(1, |original element|). A result below 2e-5 matches the required
// reconstruction bound.
float worstElementError(mat4 const& original, mat4 const& rebuilt) {
    float worst = 0.0f;
    for (int c = 0; c < 4; ++c) {
        for (int r = 0; r < 4; ++r) {
            float const denominator = std::max(1.0f, std::fabs(original[c][r]));
            worst = std::max(worst, std::fabs(rebuilt[c][r] - original[c][r]) / denominator);
        }
    }
    return worst;
}

bool reconstructsWithin(mat4 const& original, vec3 const& scale, quat const& orientation,
                         vec3 const& translation, vec3 const& skew, float bound) {
    mat4 const rebuilt = recompose(scale, orientation, translation, skew, vec4(0, 0, 0, 1));
    return worstElementError(original, rebuilt) < bound;
}

bool allFinite(mat4 const& m) {
    for (int c = 0; c < 4; ++c)
        for (int r = 0; r < 4; ++r)
            if (!std::isfinite(m[c][r]))
                return false;
    return true;
}

float absQuatDot(quat const& a, quat const& b) {
    return std::fabs(dot(normalize(a), normalize(b)));
}

bool sameSigns(vec3 const& a, vec3 const& b) {
    for (int i = 0; i < 3; ++i) {
        bool const negA = a[i] < 0.0f;
        bool const negB = b[i] < 0.0f;
        if (negA != negB)
            return false;
    }
    return true;
}

// Mirror of the branch transform used inside decomposeContinuous, used by the
// test to build the four reference branches from one authored pose.
struct BranchRef {
    vec3 scale;
    quat orientation;
    vec3 skew;
};

BranchRef transformBranch(vec3 const& s0, quat const& q0, vec3 const& sk0, int mask) {
    float const sx = (mask & 1) ? -1.0f : 1.0f;
    float const sy = (mask & 2) ? -1.0f : 1.0f;
    float const sz = (mask & 4) ? -1.0f : 1.0f;
    quat qD;
    if (mask == 0)
        qD = quat(1.0f, 0.0f, 0.0f, 0.0f);
    else if (mask == 3)
        qD = quat(0.0f, 0.0f, 0.0f, 1.0f); // D(-1,-1,+1): pi about z
    else if (mask == 5)
        qD = quat(0.0f, 0.0f, 1.0f, 0.0f); // D(-1,+1,-1): pi about y
    else
        qD = quat(0.0f, 1.0f, 0.0f, 0.0f); // D(+1,-1,-1): pi about x
    return {
        s0 * vec3(sx, sy, sz),
        normalize(q0 * qD),
        vec3(sk0.x * sy * sz, sk0.y * sx * sz, sk0.z * sx * sy)
    };
}

// A mirrored (determinant negative) matrix carrying rotation and shear, the
// workhorse for the branch-selection cases.
mat4 makeShearedMirroredMatrix(vec3 const& scale, quat const& orientation,
                               vec3 const& translation, vec3 const& skew) {
    return recompose(scale, orientation, translation, skew, vec4(0.0f, 0.0f, 0.0f, 1.0f));
}

} // namespace

int main() {
    // ------------------------------------------------------------------
    // 1. Short keyframe sequence with mirror + shear, resolved frame by
    //    frame using the previous resolved pose as the reference.
    // ------------------------------------------------------------------
    struct Frame {
        vec3 scale;
        quat orientation;
        vec3 translation;
        vec3 skew;
        mat4 matrix;
    };

    std::vector<Frame> frames;
    for (int k = 0; k < 5; ++k) {
        float const f = static_cast<float>(k);
        Frame fr;
        // Fixed mirrored sign family (-, +, +); magnitudes drift slowly.
        fr.scale = vec3(-2.0f - 0.15f * f, 3.0f + 0.10f * f, 4.0f - 0.08f * f);
        float const theta = 0.10f + 0.05f * f;
        vec3 const axis = normalize(vec3(0.05f, 0.10f, 1.0f));
        fr.orientation = angleAxis(theta, axis);
        fr.translation = vec3(2.0f + 0.30f * f, -1.0f - 0.20f * f, 3.0f + 0.10f * f);
        fr.skew = vec3(0.20f + 0.02f * f, -0.10f + 0.01f * f, 0.30f - 0.015f * f);
        fr.matrix = makeShearedMirroredMatrix(fr.scale, fr.orientation, fr.translation, fr.skew);
        TASK_CHECK(allFinite(fr.matrix));

        if (k == 0) {
            // Frame 0 is anchored to its own authored pose.
            vec3 scale(999.0f), translation(999.0f), skew(999.0f);
            quat orientation(9.0f, 9.0f, 9.0f, 9.0f);
            bool const ok = decomposeContinuous(fr.matrix, fr.scale, fr.orientation,
                                                scale, orientation, translation, skew);
            TASK_CHECK(ok);
            TASK_CHECK(reconstructsWithin(fr.matrix, scale, orientation, translation, skew, 2e-5f));
            TASK_CHECK(scale.x < 0.0f && scale.y > 0.0f && scale.z > 0.0f);
            TASK_CHECK(absQuatDot(orientation, fr.orientation) > 0.999f);
            frames.push_back({scale, orientation, translation, skew, fr.matrix});
        } else {
            Frame const& prev = frames.back();
            vec3 scale(999.0f), translation(999.0f), skew(999.0f);
            quat orientation(9.0f, 9.0f, 9.0f, 9.0f);
            bool const ok = decomposeContinuous(fr.matrix, prev.scale, prev.orientation,
                                                scale, orientation, translation, skew);
            TASK_CHECK(ok);
            float const err = worstElementError(
                fr.matrix, recompose(scale, orientation, translation, skew, vec4(0, 0, 0, 1)));
            std::printf("chain frame %d reconstruct rel-err=%.3e\n", k, err);
            TASK_CHECK(err < 2e-5f);

            // The chain must stay on the authored mirror sign branch.
            TASK_CHECK(scale.x < 0.0f && scale.y > 0.0f && scale.z > 0.0f);
            // The resolved orientation keeps tracking the authored one.
            TASK_CHECK(absQuatDot(orientation, fr.orientation) > 0.999f);
            // The sign rule keeps consecutive quaternions in one hemisphere.
            TASK_CHECK(dot(orientation, prev.orientation) > 0.0f);

            frames.push_back({scale, orientation, translation, skew, fr.matrix});
        }
    }

    // Interpolate every adjacent pair at t = 0.25/0.5/0.75 using the resolved
    // components, and compare against interpolation of the known continuous
    // authored poses. A branch flip would make these mid poses diverge by
    // orders of magnitude; fp noise stays far below the bound.
    float worstMidError = 0.0f;
    for (int k = 0; k + 1 < static_cast<int>(frames.size()); ++k) {
        Frame const& a = frames[k];
        Frame const& b = frames[k + 1];
        for (int ti = 1; ti <= 3; ++ti) {
            float const t = 0.25f * static_cast<float>(ti);
            vec3 const midScale = mix(a.scale, b.scale, t);
            vec3 const midTranslation = mix(a.translation, b.translation, t);
            vec3 const midSkew = mix(a.skew, b.skew, t);
            quat const midOrientation = slerp(a.orientation, b.orientation, t);
            mat4 const midMatrix = recompose(midScale, midOrientation, midTranslation,
                                             midSkew, vec4(0, 0, 0, 1));
            TASK_CHECK(allFinite(midMatrix));
            // Mirror parity of the sign family survives interpolation.
            TASK_CHECK(determinant(mat3(midMatrix)) < 0.0f);
            // The mid pose must lie between the endpoint decompositions: its
            // scale components are convex blends with the same signs and its
            // quaternion stays in the shared hemisphere.
            TASK_CHECK(midScale.x < 0.0f && midScale.y > 0.0f && midScale.z > 0.0f);
            TASK_CHECK(dot(midOrientation, a.orientation) >= -1e-6f &&
                       dot(midOrientation, b.orientation) >= -1e-6f);

            // Cross-check against interpolation of the independently authored
            // source poses (reconstructed here with the same parameters).
            float const f0 = static_cast<float>(k);
            float const f1 = static_cast<float>(k + 1);
            vec3 const srcS0(-2.0f - 0.15f * f0, 3.0f + 0.10f * f0, 4.0f - 0.08f * f0);
            vec3 const srcS1(-2.0f - 0.15f * f1, 3.0f + 0.10f * f1, 4.0f - 0.08f * f1);
            quat const srcQ0 = angleAxis(0.10f + 0.05f * f0, normalize(vec3(0.05f, 0.10f, 1.0f)));
            quat const srcQ1 = angleAxis(0.10f + 0.05f * f1, normalize(vec3(0.05f, 0.10f, 1.0f)));
            vec3 const srcT0(2.0f + 0.30f * f0, -1.0f - 0.20f * f0, 3.0f + 0.10f * f0);
            vec3 const srcT1(2.0f + 0.30f * f1, -1.0f - 0.20f * f1, 3.0f + 0.10f * f1);
            vec3 const srcK0(0.20f + 0.02f * f0, -0.10f + 0.01f * f0, 0.30f - 0.015f * f0);
            vec3 const srcK1(0.20f + 0.02f * f1, -0.10f + 0.01f * f1, 0.30f - 0.015f * f1);
            mat4 const srcMid = recompose(
                mix(srcS0, srcS1, t), slerp(srcQ0, srcQ1, t),
                mix(srcT0, srcT1, t), mix(srcK0, srcK1, t), vec4(0, 0, 0, 1));
            float const midErr = worstElementError(srcMid, midMatrix);
            worstMidError = std::max(worstMidError, midErr);
            TASK_CHECK(midErr < 1e-3f);
        }
    }
    std::printf("sequence interpolation worst rel-err=%.3e\n", worstMidError);

    // ------------------------------------------------------------------
    // 2. The same mirrored + sheared matrix under four different reference
    //    branches: the entry must follow each reference branch.
    // ------------------------------------------------------------------
    vec3 const srcScale(-2.0f, 3.0f, 4.0f);
    quat const srcOrientation = angleAxis(0.3f, vec3(0.0f, 0.0f, 1.0f));
    vec3 const srcTranslation(2.0f, -1.0f, 3.0f);
    vec3 const srcSkew(0.2f, -0.1f, 0.3f);
    mat4 const sheared = makeShearedMirroredMatrix(srcScale, srcOrientation,
                                                   srcTranslation, srcSkew);
    TASK_CHECK(reconstructsWithin(sheared, srcScale, srcOrientation, srcTranslation,
                                 srcSkew, 1e-6f));

    int const masks[4] = {0, 3, 5, 6};
    for (int mask : masks) {
        BranchRef const ref = transformBranch(srcScale, srcOrientation, srcSkew, mask);
        vec3 scale(0.0f), translation(0.0f), skew(0.0f);
        quat orientation(0, 0, 0, 0);
        bool const ok = decomposeContinuous(sheared, ref.scale, ref.orientation,
                                             scale, orientation, translation, skew);
        TASK_CHECK(ok);
        TASK_CHECK(sameSigns(scale, ref.scale));
        TASK_CHECK(absQuatDot(orientation, ref.orientation) > 0.999f);
        TASK_CHECK(dot(orientation, normalize(ref.orientation)) >= 0.0f);
        TASK_CHECK(reconstructsWithin(sheared, scale, orientation, translation, skew, 2e-5f));
        for (int i = 0; i < 3; ++i)
            TASK_CHECK(std::fabs(skew[i] - ref.skew[i]) < 1e-3f);
        std::printf("branch mask=%d scale=(%+.3f,%+.3f,%+.3f) qdot=%.6f\n",
                    mask, scale.x, scale.y, scale.z, absQuatDot(orientation, ref.orientation));
    }

    // ------------------------------------------------------------------
    // 3. q and -q references select the same branch and return opposite
    //    quaternion signs, each aligned with its own reference.
    // ------------------------------------------------------------------
    {
        vec3 s1, t1, k1; quat q1;
        vec3 s2, t2, k2; quat q2;
        TASK_CHECK(decomposeContinuous(sheared, srcScale, srcOrientation, s1, q1, t1, k1));
        TASK_CHECK(decomposeContinuous(sheared, srcScale, -srcOrientation, s2, q2, t2, k2));
        TASK_CHECK(sameSigns(s1, s2));
        for (int i = 0; i < 3; ++i) {
            TASK_CHECK(std::fabs(s1[i] - s2[i]) < 1e-6f);
            TASK_CHECK(std::fabs(k1[i] - k2[i]) < 1e-6f);
            TASK_CHECK(std::fabs(t1[i] - t2[i]) < 1e-6f);
        }
        float const qComp1[4] = {q1.w, q1.x, q1.y, q1.z};
        float const qComp2[4] = {q2.w, q2.x, q2.y, q2.z};
        for (int i = 0; i < 4; ++i)
            TASK_CHECK(std::fabs(qComp1[i] + qComp2[i]) < 1e-6f);
        TASK_CHECK(dot(q1, srcOrientation) > 0.999f);
        TASK_CHECK(dot(q2, -srcOrientation) > 0.999f);
        TASK_CHECK(reconstructsWithin(sheared, s1, q1, t1, k1, 2e-5f));
        TASK_CHECK(reconstructsWithin(sheared, s2, q2, t2, k2, 2e-5f));
    }

    // ------------------------------------------------------------------
    // 4. Equal sign-mismatch cost but different orientation angular
    //    distance: the dot-product tie-break must decide.
    //    Reference scale (0,0,+4) leaves the (-,+,+) and (+,-,+) branches
    //    at cost 0; their quaternions differ by a pi rotation about z.
    // ------------------------------------------------------------------
    {
        vec3 const tieScaleRef(0.0f, 0.0f, 4.0f);
        quat const closeToPlusY = srcOrientation * quat(0.0f, 0.0f, 0.0f, 1.0f); // (+,-,+) branch q
        vec3 s, t, k; quat q;
        TASK_CHECK(decomposeContinuous(sheared, tieScaleRef, closeToPlusY, s, q, t, k));
        // Dot criterion prefers the (+,-,+) branch over the stable-order
        // first (-,+,+) branch.
        TASK_CHECK(s.x > 0.0f && s.y < 0.0f && s.z > 0.0f);
        TASK_CHECK(absQuatDot(q, closeToPlusY) > 0.999f);
        TASK_CHECK(reconstructsWithin(sheared, s, q, t, k, 2e-5f));

        // With the reference quaternion on the authoring orientation instead,
        // the same cost tie resolves to the (-,+,+) branch.
        vec3 s2, t2, k2; quat q2;
        TASK_CHECK(decomposeContinuous(sheared, tieScaleRef, srcOrientation, s2, q2, t2, k2));
        TASK_CHECK(s2.x < 0.0f && s2.y > 0.0f && s2.z > 0.0f);
        TASK_CHECK(absQuatDot(q2, srcOrientation) > 0.999f);
        TASK_CHECK(reconstructsWithin(sheared, s2, q2, t2, k2, 2e-5f));
    }

    // ------------------------------------------------------------------
    // 5. Exact cost + exact |dot| tie: the stable axis-sign order wins.
    //    M is the identity expressed as scale (1,-1,-1) with q = pi about
    //    x (R*S = I). Reference scale (0,0,1) ties the (+++) and (--+)
    //    branches at cost 0; rq = normalize(1,0,0,1) gives identical
    //    |dot| (both 1/sqrt(2)) with q=I and q=pi-about-z. The documented
    //    order (x,y,z negative-bit key, smaller wins) selects (+++)/I.
    // ------------------------------------------------------------------
    {
        mat4 const identityViaMirror = makeShearedMirroredMatrix(
            vec3(1.0f, -1.0f, -1.0f), quat(0.0f, 1.0f, 0.0f, 0.0f),
            vec3(0.0f), vec3(0.0f));
        TASK_CHECK(worstElementError(mat4(1.0f), identityViaMirror) < 1e-6f);

        vec3 const tieScaleRef(0.0f, 0.0f, 1.0f);
        quat const tieQuatRef = normalize(quat(1.0f, 0.0f, 0.0f, 1.0f));
        vec3 s, t, k; quat q;
        TASK_CHECK(decomposeContinuous(identityViaMirror, tieScaleRef, tieQuatRef,
                                       s, q, t, k));
        TASK_CHECK(s.x == 1.0f && s.y == 1.0f && s.z == 1.0f);
        TASK_CHECK(q.w == 1.0f && q.x == 0.0f && q.y == 0.0f && q.z == 0.0f);
        TASK_CHECK(reconstructsWithin(identityViaMirror, s, q, t, k, 2e-5f));

        // Determinism: repeating the call yields bit-identical results.
        vec3 s2, t2, k2; quat q2;
        TASK_CHECK(decomposeContinuous(identityViaMirror, tieScaleRef, tieQuatRef,
                                       s2, q2, t2, k2));
        TASK_CHECK(s2 == s && q2 == q && t2 == t && k2 == k);
    }

    // ------------------------------------------------------------------
    // 6. Exactly zero dot with the reference: fixed canonical sign rule.
    //    Reference scale (1,-1,-1) uniquely selects the pi-about-x branch
    //    q = (w=0,x=1,y=0,z=0); references I and pi-about-z are both
    //    exactly perpendicular to it, so the rule canonicalizes the first
    //    non-zero (w,x,y,z) component to positive -> (0,1,0,0).
    // ------------------------------------------------------------------
    {
        mat4 const identityViaMirror = makeShearedMirroredMatrix(
            vec3(1.0f, -1.0f, -1.0f), quat(0.0f, 1.0f, 0.0f, 0.0f),
            vec3(0.0f), vec3(0.0f));
        vec3 const zeroDotScaleRef(1.0f, -1.0f, -1.0f);

        vec3 s1, t1, k1; quat q1;
        TASK_CHECK(decomposeContinuous(identityViaMirror, zeroDotScaleRef,
                                       quat(1.0f, 0.0f, 0.0f, 0.0f), s1, q1, t1, k1));
        TASK_CHECK(s1.x == 1.0f && s1.y == -1.0f && s1.z == -1.0f);
        TASK_CHECK(q1.w == 0.0f && q1.x == 1.0f && q1.y == 0.0f && q1.z == 0.0f);
        TASK_CHECK(dot(q1, quat(1, 0, 0, 0)) == 0.0f);
        TASK_CHECK(reconstructsWithin(identityViaMirror, s1, q1, t1, k1, 2e-5f));

        vec3 s2, t2, k2; quat q2;
        TASK_CHECK(decomposeContinuous(identityViaMirror, zeroDotScaleRef,
                                       quat(0.0f, 0.0f, 0.0f, 1.0f), s2, q2, t2, k2));
        TASK_CHECK(q2.w == 0.0f && q2.x == 1.0f && q2.y == 0.0f && q2.z == 0.0f);
        TASK_CHECK(q2 == q1 && s2 == s1);
        TASK_CHECK(reconstructsWithin(identityViaMirror, s2, q2, t2, k2, 2e-5f));
    }

    // ------------------------------------------------------------------
    // 7. Input failures must return false and preserve caller values.
    // ------------------------------------------------------------------
    {
        vec3 const sentinelScale(11.0f, 12.0f, 13.0f);
        quat const sentinelQuat(7.0f, 8.0f, 9.0f, 10.0f); // (w,x,y,z)
        vec3 const sentinelTranslation(21.0f, 22.0f, 23.0f);
        vec3 const sentinelSkew(31.0f, 32.0f, 33.0f);

        auto expectFailurePreserves = [&](mat4 const& m, vec3 const& rs, quat const& rq) {
            vec3 s = sentinelScale, t = sentinelTranslation, k = sentinelSkew;
            quat q = sentinelQuat;
            bool const ok = decomposeContinuous(m, rs, rq, s, q, t, k);
            TASK_CHECK(!ok);
            TASK_CHECK(s == sentinelScale);
            TASK_CHECK(q == sentinelQuat);
            TASK_CHECK(t == sentinelTranslation);
            TASK_CHECK(k == sentinelSkew);
        };

        vec3 const goodScale(-2.0f, 3.0f, 4.0f);
        quat const goodQuat = angleAxis(0.3f, vec3(0, 0, 1));

        // 7a. Singular matrix as judged by the original decompose (zero scale).
        mat4 const singular = recompose(vec3(2.0f, 0.0f, 3.0f), quat(1, 0, 0, 0),
                                        vec3(0), vec3(0), vec4(0, 0, 0, 1));
        expectFailurePreserves(singular, goodScale, goodQuat);

        // 7b. Zero reference quaternion.
        expectFailurePreserves(sheared, goodScale, quat(0.0f, 0.0f, 0.0f, 0.0f));

        // 7c. Non-finite matrix elements (NaN and infinity).
        mat4 nanMatrix = sheared;
        nanMatrix[0][0] = std::numeric_limits<float>::quiet_NaN();
        expectFailurePreserves(nanMatrix, goodScale, goodQuat);
        mat4 infMatrix = sheared;
        infMatrix[2][1] = std::numeric_limits<float>::infinity();
        expectFailurePreserves(infMatrix, goodScale, goodQuat);

        // 7d. Non-finite reference scale / quaternion.
        expectFailurePreserves(sheared, vec3(NAN, 1.0f, 2.0f), goodQuat);
        expectFailurePreserves(sheared, goodScale, quat(std::numeric_limits<float>::infinity(), 0, 0, 0));

        // 7e. Last row not exactly (0,0,0,1): one entry perturbed.
        mat4 badLastRow = sheared;
        badLastRow[0][3] = 1.0f; // last row, column x entry
        expectFailurePreserves(badLastRow, goodScale, goodQuat);
        mat4 badBottomRight = sheared;
        badBottomRight[3][3] = 2.0f;
        expectFailurePreserves(badBottomRight, goodScale, goodQuat);

        // 7f. Large but finite reference values must still resolve the same
        //     branch (normalization must not overflow).
        {
            vec3 const hugeScaleRef = srcScale * 1.0e30f;
            quat const hugeQuatRef = srcOrientation * 1.0e30f;
            vec3 s, t, k; quat q;
            TASK_CHECK(decomposeContinuous(sheared, hugeScaleRef, hugeQuatRef, s, q, t, k));
            TASK_CHECK(sameSigns(s, srcScale));
            TASK_CHECK(absQuatDot(q, srcOrientation) > 0.999f);
            TASK_CHECK(reconstructsWithin(sheared, s, q, t, k, 2e-5f));
        }

        // After all failures, the output variables still work on a good input.
        vec3 s, t, k; quat q;
        TASK_CHECK(decomposeContinuous(sheared, goodScale, goodQuat, s, q, t, k));
        TASK_CHECK(reconstructsWithin(sheared, s, q, t, k, 2e-5f));
    }

    // ------------------------------------------------------------------
    // 8. The original GLM decompose/recompose entry points keep working and
    //    their results are unchanged for the mirrored sheared matrix.
    // ------------------------------------------------------------------
    {
        vec3 scale, translation, skew;
        quat orientation;
        vec4 perspective;
        TASK_CHECK(decompose(sheared, scale, orientation, translation, skew, perspective));
        TASK_CHECK(perspective == vec4(0.0f, 0.0f, 0.0f, 1.0f));
        mat4 rebuilt = recompose(scale, orientation, translation, skew, perspective);
        TASK_CHECK(worstElementError(sheared, rebuilt) < 1e-5f);
    }

    std::printf("TASK_REGRESSION_ALL_OK\n");
    return 0;
}
