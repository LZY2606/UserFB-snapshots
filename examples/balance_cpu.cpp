// examples/balance_cpu.cpp
//
// End-to-end CPU demo for SA::SkeletalModel::UpdateBalanced:
//   * a programmatic shared-trunk double-support character with an animated pelvis,
//   * two oblique contacts and three bounded hinge joints,
//   * absolute-time re-sampling of the original animation,
//   * the joint/contact-force KKT solve published through the real FK + CPU skinning path.
//
// Build (see task_support/run.sh):
//   c++ -std=c++17 -O0 -I. -Ivendor/glm -include SkeletalAnimation/Balance.h \
//       examples/balance_cpu.cpp .task-build/libsa.a -o example
//
// The program prints a small, bounded report and ends with the exact line
// SA_BALANCE_DEMO_OK when every numeric assertion holds.

#include "SkeletalAnimation/Balance.h"
#include "SkeletalAnimation/SkeletalModel.h"

#include <glm/gtc/quaternion.hpp>

#include <cmath>
#include <cstdio>
#include <vector>
#include <string>

using namespace SA;

namespace
{
	int g_failures = 0;
#define DEMO_CHECK(cond, ...)                                                                      \
	do {                                                                                            \
		if (!(cond))                                                                                \
		{                                                                                           \
			std::fprintf(stderr, "DEMO CHECK FAIL %s:%d ", __FILE__, __LINE__);                   \
			std::fprintf(stderr, __VA_ARGS__);                                                     \
			std::fprintf(stderr, "\n");                                                             \
			++g_failures;                                                                          \
		}                                                                                           \
	} while (0)

	bool Finite(const glm::dvec3& v)
	{
		return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
	}

	// Minimal independent double FK used only to author the fixed anchors at the sampled
	// animated pose + the chosen target bias (the solver itself uses the same semantics).
	struct DemoFK
	{
		std::vector<glm::dvec3> baseT;
		std::vector<glm::dquat> baseQ;
		std::vector<int> parent;
		std::vector<int> order;
		std::vector<glm::dmat4> G;

		void Build(const SkeletalModel& m, float timeTicks)
		{
			const sSkeleton& sk = m.GetSkeleton();
			int n = static_cast<int>(sk.Bones.size());
			parent.assign(n, -1);
			order.clear();
			for (int i = 0; i < n; ++i)
				for (unsigned c = 0; c < sk.Bones[i].NumChildren; ++c)
					parent[sk.Bones[i].pChildren[c]] = i;
			std::vector<int> st{ 0 };
			while (!st.empty())
			{
				int i = st.back();
				st.pop_back();
				order.push_back(i);
				for (int c = static_cast<int>(sk.Bones[i].NumChildren) - 1; c >= 0; --c)
					st.push_back(static_cast<int>(sk.Bones[i].pChildren[c]));
			}
			baseT.resize(n);
			baseQ.resize(n);
			for (int i = 0; i < n; ++i)
			{
				const sBone& b = sk.Bones[i];
				const sNodeAnimation* na = FindNodeAnim(m.GetAnimation(), b.Name);
				if (na && !na->PositionKeys.empty())
				{
					glm::vec3 t = NodeAnimation_FindInterpolatedPosition(*na, timeTicks);
					baseT[i] = glm::dvec3(t.x, t.y, t.z);
				}
				else
					baseT[i] = glm::dvec3(b.NodeTransform[3][0], b.NodeTransform[3][1], b.NodeTransform[3][2]);
				if (na && !na->RotationKeys.empty())
				{
					glm::quat q = NodeAnimation_FindInterpolatedRotation(*na, timeTicks);
					baseQ[i] = glm::dquat(q.w, q.x, q.y, q.z);
				}
				else
				{
					glm::quat q = glm::quat_cast(b.NodeTransform);
					baseQ[i] = glm::dquat(q.w, q.x, q.y, q.z);
				}
			}
			G.assign(n, glm::dmat4(1.0));
		}

		void Propagate(const BalanceConfig& c, const std::vector<double>& theta)
		{
			std::vector<glm::dquat> ql = baseQ;
			for (size_t j = 0; j < c.joints.size(); ++j)
			{
				const BalanceJoint& jt = c.joints[j];
				double th = theta[j];
				double h = 0.5 * th, s = std::sin(h), co = std::cos(h);
				glm::dquat dq(co, jt.axis.x * s, jt.axis.y * s, jt.axis.z * s);
				ql[jt.bone] = baseQ[jt.bone] * dq;
			}
			for (int i : order)
			{
				glm::dmat4 local = glm::translate(baseT[i]) * glm::toMat4(ql[i]);
				G[i] = parent[i] < 0 ? local : G[parent[i]] * local;
			}
		}

		glm::dvec3 Point(unsigned bone, const glm::dvec3& local, const BalanceConfig& c) const
		{
			glm::dmat4 W = c.objectToWorld * glm::dmat4(1.0) * G[bone]; // GI is identity here
			glm::dvec4 wp = W * glm::dvec4(local, 1.0);
			return glm::dvec3(wp) / wp.w;
		}
	};

	void AddBone(SkeletalModel& m, const std::string& name, int parent, const glm::mat4& node,
	             const glm::mat4& offset, const std::vector<sWeight>& weights)
	{
		sSkeleton& sk = m.GetSkeleton();
		unsigned idx = static_cast<unsigned>(sk.Bones.size());
		sBone b{};
		b.Name = name;
		b.NodeTransform = node;
		b.OffsetMatrix = offset;
		b.FinalTransformation = glm::mat4(1.0f);
		b.NumChildren = 0;
		b.pChildren = nullptr;
		b.NumWeights = static_cast<unsigned>(weights.size());
		b.pWeights = b.NumWeights ? new sWeight[b.NumWeights] : nullptr;
		for (unsigned w = 0; w < b.NumWeights; ++w) b.pWeights[w] = weights[w];
		sk.Bones.push_back(b);
		if (parent >= 0)
		{
			sBone& p = sk.Bones[static_cast<size_t>(parent)];
			unsigned* kids = new unsigned[p.NumChildren + 1];
			for (unsigned i = 0; i < p.NumChildren; ++i) kids[i] = p.pChildren[i];
			delete[] p.pChildren;
			kids[p.NumChildren] = idx;
			p.pChildren = kids;
			++p.NumChildren;
		}
	}
} // namespace

int main()
{
	const double seconds = 0.5;
	const double pi = std::acos(-1.0);

	SkeletalModel m;
	m.SetGlobalInverseTransform(glm::mat4(1.0f));

	// Pelvis (animated root), trunk, left/right feet — shared trunk double support.
	AddBone(m, "pelvis", -1, glm::mat4(1.0f), glm::mat4(1.0f), {});
	AddBone(m, "trunk", 0, glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
	        glm::mat4(1.0f), { sWeight{ 0, 1.0f } });
	AddBone(m, "footL", 0, glm::translate(glm::mat4(1.0f), glm::vec3(-0.5f, -0.8f, 0.0f)),
	        glm::mat4(1.0f), {});
	AddBone(m, "footR", 0, glm::translate(glm::mat4(1.0f), glm::vec3(0.5f, -0.8f, 0.0f)),
	        glm::mat4(1.0f), {});

	// One skinned vertex bound to the trunk; the pelvis correction is inherited through FK.
	sAnimatedMesh mesh{};
	mesh.NumVertices = 1;
	mesh.pVertices = new glm::vec3[1]{ glm::vec3(0.0f, 0.2f, 0.0f) };
	mesh.pNormals = new glm::vec3[1]{ glm::vec3(0.0f, 1.0f, 0.0f) };
	mesh.pTransformedVertices = new glm::vec3[1]{ glm::vec3(0.0f) };
	mesh.pTransformedNormals = new glm::vec3[1]{ glm::vec3(0.0f, 1.0f, 0.0f) };
	mesh.NumIndices = 0;
	mesh.pIndices = nullptr;
	m.AddMesh(mesh);

	// Original animation: a gentle pelvis sway over Duration=2 ticks at 1 tick/second.
	sAnimation anim;
	anim.Duration = 2.0f;
	anim.TicksPerSecond = 1.0f;
	sNodeAnimation pelvis;
	pelvis.Name = "pelvis";
	pelvis.PositionKeys.push_back(sNodeAnimationKey<glm::vec3>{ glm::vec3(0.0f, 0.0f, 0.0f), 0.0f });
	pelvis.PositionKeys.push_back(sNodeAnimationKey<glm::vec3>{ glm::vec3(0.1f, 0.0f, 0.0f), 2.0f });
	pelvis.RotationKeys.push_back(sNodeAnimationKey<glm::quat>{ glm::quat(1.0f, 0, 0, 0), 0.0f });
	pelvis.RotationKeys.push_back(sNodeAnimationKey<glm::quat>{
		glm::quat(static_cast<float>(std::cos(0.1f)), 0.0f, 0.0f, static_cast<float>(std::sin(0.1f))), 2.0f });
	anim.NodeAnimations.push_back(pelvis);
	m.GetAnimation() = anim;

	BalanceConfig c;
	c.objectToWorld = glm::dmat4(1.0);
	c.gravity = glm::dvec3(0.0, -9.81, 0.0);
	c.forceWeight = 1.0;
	c.tolerance = 1e-4;
	c.maxIterations = 500;
	c.joints.push_back(BalanceJoint{ 0, glm::dvec3(0, 0, 1), -0.5, 0.5, 10.0 });
	c.joints.push_back(BalanceJoint{ 2, glm::dvec3(0, 0, 1), -0.6, 0.6, 5.0 });
	c.joints.push_back(BalanceJoint{ 3, glm::dvec3(0, 0, 1), -0.6, 0.6, 5.0 });
	c.masses.push_back(BalanceMass{ 1, glm::dvec3(0.0, 0.3, 0.0), 1.0 });
	c.masses.push_back(BalanceMass{ 0, glm::dvec3(0.0, 0.1, 0.0), 0.5 });

	auto addContact = [&](unsigned bone, const glm::dvec3& local, const glm::dvec3& n0, double mu) {
		glm::dvec3 n = glm::normalize(n0);
		glm::dvec3 hint = std::fabs(n.z) < 0.9 ? glm::dvec3(0, 0, 1) : glm::dvec3(1, 0, 0);
		glm::dvec3 u = glm::normalize(glm::cross(hint, n));
		glm::dvec3 v = glm::cross(n, u);
		c.contacts.push_back(BalanceContact{ bone, local, glm::dvec3(0), n, u, v, mu });
	};
	addContact(2, glm::dvec3(0.1, -0.05, 0.0), glm::dvec3(0.15, 1.0, 0.1), 0.9);
	addContact(3, glm::dvec3(-0.1, -0.05, 0.0), glm::dvec3(-0.12, 1.0, -0.08), 0.9);

	// Author the fixed anchors at the sampled animated pose plus the intended target bias.
	const std::vector<double> target = { 0.12, -0.18, 0.22 };
	float tTicks = static_cast<float>(std::fmod(seconds * anim.TicksPerSecond, anim.Duration));
	DemoFK fk;
	fk.Build(m, tTicks);
	fk.Propagate(c, target);
	for (size_t j = 0; j < c.contacts.size(); ++j)
		c.contacts[j].anchor = fk.Point(c.contacts[j].bone, c.contacts[j].local, c);

	std::printf("SA_BALANCE_DEMO start seconds=%.2f sampled_ticks=%.4f bones=4 joints=%zu masses=%zu contacts=%zu\n",
	            seconds, static_cast<double>(tTicks), c.joints.size(), c.masses.size(), c.contacts.size());

	BalanceResult r;
	bool ok = m.UpdateBalanced(seconds, c, r);
	DEMO_CHECK(ok, "UpdateBalanced returned false");
	if (!ok)
	{
		std::fprintf(stderr, "SA_BALANCE_DEMO FAILED (solver did not converge)\n");
		return 1;
	}

	DEMO_CHECK(r.angles.size() == 3, "angle count %zu", r.angles.size());
	DEMO_CHECK(r.forces.size() == 2, "force count %zu", r.forces.size());
	DEMO_CHECK(r.equalityMultipliers.size() == 12, "eq multipliers %zu", r.equalityMultipliers.size());
	DEMO_CHECK(r.inequalityMultipliers.size() == 16, "ineq multipliers %zu", r.inequalityMultipliers.size());
	for (double v : { r.equalityInf, r.violationInf, r.stationarityInf, r.complementarityInf })
		DEMO_CHECK(std::isfinite(v) && v <= c.tolerance, "residual %.3e above tol %.0e", v, c.tolerance);
	DEMO_CHECK(r.iterations <= c.maxIterations, "iterations %u", r.iterations);
	for (const auto& f : r.forces) DEMO_CHECK(Finite(f), "non-finite force");
	DEMO_CHECK(Finite(r.worldCenterOfMass), "non-finite COM");
	DEMO_CHECK(std::fabs(r.angles[0] - target[0]) < 3e-3, "pelvis angle %.5f", r.angles[0]);

	// Independent force-balance check with the reported world forces and total mass.
	glm::dvec3 fsum = r.forces[0] + r.forces[1];
	double totalMass = 1.5;
	glm::dvec3 balanceErr = fsum + totalMass * c.gravity;
	DEMO_CHECK(glm::sqrt(glm::dot(balanceErr, balanceErr)) < 1e-2, "force balance err %.3e",
	           glm::sqrt(glm::dot(balanceErr, balanceErr)));

	const glm::vec3& skinned = m.GetMesh(0).pTransformedVertices[0];
	DEMO_CHECK(std::isfinite(skinned.x) && std::isfinite(skinned.y) && std::isfinite(skinned.z),
	           "non-finite skinned vertex");

	std::printf("SA_BALANCE_DEMO solved iterations=%u objective=%.4f\n", r.iterations, r.objective);
	std::printf("SA_BALANCE_DEMO center_of_mass=(%.4f, %.4f, %.4f)\n",
	            r.worldCenterOfMass.x, r.worldCenterOfMass.y, r.worldCenterOfMass.z);
	for (size_t j = 0; j < r.forces.size(); ++j)
	{
		const glm::dvec3& f = r.forces[j];
		double fn = glm::dot(c.contacts[j].normal, f);
		std::printf("SA_BALANCE_DEMO contact=%zu force=(%.3f, %.3f, %.3f) normal_load=%.3f\n",
		            j, f.x, f.y, f.z, fn);
		DEMO_CHECK(fn > -1e-4, "contact %zu negative normal load %.3f", j, fn);
	}
	std::printf("SA_BALANCE_DEMO residuals eq=%.2e violation=%.2e stationarity=%.2e complementarity=%.2e\n",
	            r.equalityInf, r.violationInf, r.stationarityInf, r.complementarityInf);
	std::printf("SA_BALANCE_DEMO skinned_vertex=(%.4f, %.4f, %.4f)\n", skinned.x, skinned.y, skinned.z);

	if (g_failures != 0)
	{
		std::fprintf(stderr, "SA_BALANCE_DEMO FAILED with %d check failures\n", g_failures);
		return 1;
	}
	std::puts("SA_BALANCE_DEMO_OK");
	return 0;
}
