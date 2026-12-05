// Balance feature cases for task_support/driver.c. No main() here.
// Registers three groups: equilibrium, coupling, pipeline.
#include "SkeletalAnimation/Balance.h"
#include "SkeletalAnimation/SkeletalModel.h"
#include "task_support/check.h"

#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace SA;

namespace
{
	const double PI = std::acos(-1.0);

	bool Close(double a, double b, double tol)
	{
		return std::isfinite(a) && std::isfinite(b) && std::fabs(a - b) <= tol;
	}

	double VecLen(const glm::dvec3& v) { return glm::sqrt(glm::dot(v, v)); }

	bool Mat4Same(const glm::mat4& a, const glm::mat4& b, float tol = 1e-7f)
	{
		for (int col = 0; col < 4; ++col)
			for (int row = 0; row < 4; ++row)
				if (std::fabs(a[col][row] - b[col][row]) > tol) return false;
		return true;
	}

	bool Vec3Same(const glm::vec3& a, const glm::vec3& b, float tol = 1e-6f)
	{
		return std::fabs(a.x - b.x) <= tol && std::fabs(a.y - b.y) <= tol && std::fabs(a.z - b.z) <= tol;
	}

	// Right-handed orthonormal basis with tangentU x tangentV == normal.
	void MakeBasis(const glm::dvec3& normalIn, glm::dvec3& u, glm::dvec3& v, glm::dvec3& normalOut)
	{
		normalOut = glm::normalize(normalIn);
		glm::dvec3 hint = std::fabs(normalOut.z) < 0.9 ? glm::dvec3(0.0, 0.0, 1.0)
		                                               : glm::dvec3(1.0, 0.0, 0.0);
		u = glm::normalize(glm::cross(hint, normalOut));
		v = glm::cross(normalOut, u);
	}

	// Independent double-precision FK that mirrors the contract semantics and shares the
	// production interpolation helpers for the base pose.
	struct TestFK
	{
		std::vector<glm::dvec3> baseT;
		std::vector<glm::dquat> baseQ;
		std::vector<int> parent;
		std::vector<int> order;
		glm::dmat4 gi{ 1.0 };
		std::vector<glm::dmat4> G;

		void Build(const SkeletalModel& m, float timeTicks)
		{
			const sSkeleton& sk = m.GetSkeleton();
			int n = static_cast<int>(sk.Bones.size());
			gi = glm::dmat4(m.GetGlobalInverseTransform());
			parent.assign(n, -1);
			order.clear();
			for (int i = 0; i < n; ++i)
				for (unsigned c = 0; c < sk.Bones[i].NumChildren; ++c)
					parent[sk.Bones[i].pChildren[c]] = i;
			std::vector<int> st;
			st.push_back(0);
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
			const sAnimation& anim = m.GetAnimation();
			for (int i = 0; i < n; ++i)
			{
				const sBone& b = sk.Bones[i];
				const sNodeAnimation* na = FindNodeAnim(anim, b.Name);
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
			int n = static_cast<int>(baseT.size());
			std::vector<glm::dquat> ql = baseQ;
			for (size_t j = 0; j < c.joints.size(); ++j)
			{
				const BalanceJoint& jt = c.joints[j];
				double th = j < theta.size() ? theta[j] : 0.0;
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

		glm::dvec3 WorldPoint(unsigned bone, const glm::dvec3& local, const BalanceConfig& c) const
		{
			glm::dmat4 W = c.objectToWorld * gi * G[bone];
			glm::dvec4 wp = W * glm::dvec4(local, 1.0);
			return glm::dvec3(wp) / wp.w;
		}
	};

	// Dense Gauss-Jordan solve for small square systems (row-major).
	bool GJSolve(std::vector<double> A, std::vector<double> b, std::vector<double>& x)
	{
		int n = static_cast<int>(b.size());
		std::vector<std::vector<double>> M(n, std::vector<double>(n + 1, 0.0));
		for (int i = 0; i < n; ++i)
		{
			for (int j = 0; j < n; ++j) M[i][j] = A[i * n + j];
			M[i][n] = b[i];
		}
		for (int col = 0; col < n; ++col)
		{
			int piv = col;
			for (int r = col + 1; r < n; ++r)
				if (std::fabs(M[r][col]) > std::fabs(M[piv][col])) piv = r;
			if (std::fabs(M[piv][col]) < 1e-14) return false;
			std::swap(M[piv], M[col]);
			double d = M[col][col];
			for (int j = col; j <= n; ++j) M[col][j] /= d;
			for (int r = 0; r < n; ++r)
				if (r != col)
				{
					double f = M[r][col];
					for (int j = col; j <= n; ++j) M[r][j] -= f * M[col][j];
				}
		}
		x.assign(n, 0.0);
		for (int i = 0; i < n; ++i) x[i] = M[i][n];
		return true;
	}

	// Populate a caller-owned, default-constructed single-mesh model in place.
	// SkeletalModel owns raw arrays and must never be copied.
	void FillModel(SkeletalModel& m,
	               const std::vector<std::string>& names,
	               const std::vector<int>& parents,
	               const std::vector<glm::mat4>& nodeT,
	               const std::vector<glm::mat4>& offset,
	               const glm::mat4& gi,
	               const sAnimation& anim,
	               unsigned vertCount,
	               const std::vector<std::vector<sWeight>>& weights,
	               const std::vector<glm::vec3>& verts,
	               const std::vector<glm::vec3>& normals)
	{
		sSkeleton& sk = m.GetSkeleton();
		sk.Bones.resize(names.size());
		for (size_t i = 0; i < names.size(); ++i)
		{
			sBone& b = sk.Bones[i];
			b.Name = names[i];
			b.NodeTransform = nodeT[i];
			b.OffsetMatrix = offset[i];
			b.FinalTransformation = glm::mat4(1.0f);
			int nch = 0;
			for (size_t j = 0; j < names.size(); ++j) if (parents[j] == static_cast<int>(i)) ++nch;
			b.NumChildren = static_cast<unsigned>(nch);
			b.pChildren = nch ? new unsigned[nch] : nullptr;
			int k = 0;
			for (size_t j = 0; j < names.size(); ++j)
				if (parents[j] == static_cast<int>(i)) b.pChildren[k++] = static_cast<unsigned>(j);
			b.NumWeights = static_cast<unsigned>(weights[i].size());
			b.pWeights = b.NumWeights ? new sWeight[b.NumWeights] : nullptr;
			for (unsigned w = 0; w < b.NumWeights; ++w) b.pWeights[w] = weights[i][w];
		}
		m.SetGlobalInverseTransform(gi);
		m.GetAnimation() = anim;

		sAnimatedMesh mesh{};
		mesh.NumVertices = vertCount;
		mesh.pVertices = new glm::vec3[vertCount];
		mesh.pNormals = new glm::vec3[vertCount];
		mesh.pTransformedVertices = new glm::vec3[vertCount];
		mesh.pTransformedNormals = new glm::vec3[vertCount];
		for (unsigned i = 0; i < vertCount; ++i)
		{
			mesh.pVertices[i] = verts[i];
			mesh.pNormals[i] = normals[i];
			mesh.pTransformedVertices[i] = glm::vec3(0.0f);
			mesh.pTransformedNormals[i] = glm::vec3(0.0f);
		}
		mesh.NumIndices = 0;
		mesh.pIndices = nullptr;
		m.AddMesh(mesh);
	}

	// Shared-trunk double-support skeleton used by the coupling group.
	struct TrunkRig
	{
		SkeletalModel model;
		BalanceConfig cfg;
		std::vector<double> targetAngles;
	};

	void BuildTrunkRig(TrunkRig& rig, int contacts, bool centralThirdFoot, double tol, unsigned budget)
	{
		std::vector<std::string> names = { "pelvis", "trunk", "footL", "footR" };
		std::vector<int> parents = { -1, 0, 0, 0 };
		std::vector<glm::mat4> nt(4), off(4, glm::mat4(1.0f));
		nt[0] = glm::mat4(1.0f);
		nt[1] = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 1.0f, 0.0f));
		nt[2] = glm::translate(glm::mat4(1.0f), glm::vec3(-0.5f, -0.8f, 0.0f));
		nt[3] = glm::translate(glm::mat4(1.0f), glm::vec3(0.5f, -0.8f, 0.0f));
		std::vector<std::vector<sWeight>> w(4);
		w[1].push_back(sWeight{ 0, 1.0f });

		BalanceConfig& c = rig.cfg;
		c.objectToWorld = glm::dmat4(1.0);
		c.gravity = glm::dvec3(0.0, -9.81, 0.0);
		c.forceWeight = 1.0;
		c.tolerance = tol;
		c.maxIterations = budget;
		c.joints.push_back(BalanceJoint{ 0, glm::dvec3(0, 0, 1), -0.5, 0.5, 10.0 });
		c.joints.push_back(BalanceJoint{ 2, glm::dvec3(0, 0, 1), -0.6, 0.6, 5.0 });
		c.joints.push_back(BalanceJoint{ 3, glm::dvec3(0, 0, 1), -0.6, 0.6, 5.0 });
		c.masses.push_back(BalanceMass{ 1, glm::dvec3(0, 0.3, 0), 1.0 });
		c.masses.push_back(BalanceMass{ 0, glm::dvec3(0, 0.1, 0), 0.5 });
		c.contacts.push_back(BalanceContact{ 2, glm::dvec3(0.1, -0.05, 0), glm::dvec3(0),
		                                     glm::dvec3(0.15, 1.0, 0.1), glm::dvec3(0), glm::dvec3(0), 0.9 });
		c.contacts.push_back(BalanceContact{ 3, glm::dvec3(-0.1, -0.05, 0), glm::dvec3(0),
		                                     glm::dvec3(-0.12, 1.0, -0.08), glm::dvec3(0), glm::dvec3(0), 0.9 });
		MakeBasis(c.contacts[0].normal, c.contacts[0].tangentU, c.contacts[0].tangentV, c.contacts[0].normal);
		MakeBasis(c.contacts[1].normal, c.contacts[1].tangentU, c.contacts[1].tangentV, c.contacts[1].normal);

		if (contacts == 3)
		{
			names.push_back("footC");
			parents.push_back(0);
			nt.push_back(glm::translate(glm::mat4(1.0f),
				glm::vec3(centralThirdFoot ? 0.0f : 0.0f, centralThirdFoot ? -0.8f : -0.85f,
				          centralThirdFoot ? 0.0f : 0.5f)));
			off.push_back(glm::mat4(1.0f));
			w.push_back(std::vector<sWeight>());
			c.contacts.push_back(BalanceContact{ 4,
				centralThirdFoot ? glm::dvec3(0.0, -0.05, 0.0) : glm::dvec3(0.0, -0.05, 0.1),
				glm::dvec3(0),
				centralThirdFoot ? glm::dvec3(0, 1, 0) : glm::dvec3(0.05, 1.0, 0.25),
				glm::dvec3(0), glm::dvec3(0), centralThirdFoot ? 1.0 : 0.9 });
			MakeBasis(c.contacts[2].normal, c.contacts[2].tangentU, c.contacts[2].tangentV, c.contacts[2].normal);
		}

		sAnimation anim;
		anim.Duration = 2.0f;
		anim.TicksPerSecond = 1.0f;
		FillModel(rig.model, names, parents, nt, off, glm::mat4(1.0f), anim, 1, w,
		          std::vector<glm::vec3>{ glm::vec3(0.0f) },
		          std::vector<glm::vec3>{ glm::vec3(0.0f, 1.0f, 0.0f) });

		rig.targetAngles = { 0.12, -0.18, 0.22 };
		TestFK fk;
		fk.Build(rig.model, 0.0f);
		fk.Propagate(c, rig.targetAngles);
		for (size_t j = 0; j < c.contacts.size(); ++j)
			c.contacts[j].anchor = fk.WorldPoint(c.contacts[j].bone, c.contacts[j].local, c);
	}

	// Recompute h and g for z=(theta..., f...) with the independent FK.
	void EvalIndependent(const BalanceConfig& c, const TestFK& fk, const std::vector<double>& z,
	                     double totalMass, std::vector<double>& h, std::vector<double>& g)
	{
		int nJ = static_cast<int>(c.joints.size());
		int nC = static_cast<int>(c.contacts.size());
		int ne = 3 * nC + 6;
		int ng = 2 * nJ + 5 * nC;
		h.assign(ne, 0.0);
		g.assign(ng, 0.0);
		std::vector<double> theta(z.begin(), z.begin() + nJ);
		TestFK fk2 = fk;
		fk2.Propagate(c, theta);

		for (int j = 0; j < nC; ++j)
		{
			const BalanceContact& ct = c.contacts[j];
			glm::dvec3 p = fk2.WorldPoint(ct.bone, ct.local, c);
			glm::dvec3 d = p - ct.anchor;
			h[3 * j + 0] = d.x; h[3 * j + 1] = d.y; h[3 * j + 2] = d.z;
		}
		glm::dvec3 fsum(0);
		for (int j = 0; j < nC; ++j)
			fsum += glm::dvec3(z[nJ + 3 * j], z[nJ + 3 * j + 1], z[nJ + 3 * j + 2]);
		glm::dvec3 fe = fsum + totalMass * c.gravity;
		h[3 * nC + 0] = fe.x; h[3 * nC + 1] = fe.y; h[3 * nC + 2] = fe.z;

		glm::dvec3 mom(0);
		for (int j = 0; j < nC; ++j)
		{
			const BalanceContact& ct = c.contacts[j];
			glm::dvec3 f(z[nJ + 3 * j], z[nJ + 3 * j + 1], z[nJ + 3 * j + 2]);
			mom += glm::cross(ct.anchor, f);
		}
		double M = 0.0;
		for (const BalanceMass& ms : c.masses)
		{
			M += ms.mass;
			glm::dvec3 cw = fk2.WorldPoint(ms.bone, ms.local, c);
			mom += glm::cross(cw, ms.mass * c.gravity);
		}
		h[3 * nC + 3 + 0] = mom.x; h[3 * nC + 3 + 1] = mom.y; h[3 * nC + 3 + 2] = mom.z;
		(void)M;

		for (int i = 0; i < nJ; ++i)
		{
			g[2 * i + 0] = theta[i] - c.joints[i].lower;
			g[2 * i + 1] = c.joints[i].upper - theta[i];
		}
		for (int j = 0; j < nC; ++j)
		{
			const BalanceContact& ct = c.contacts[j];
			glm::dvec3 f(z[nJ + 3 * j], z[nJ + 3 * j + 1], z[nJ + 3 * j + 2]);
			double fn = glm::dot(ct.normal, f);
			double fu = glm::dot(ct.tangentU, f);
			double fv = glm::dot(ct.tangentV, f);
			int b = 2 * nJ + 5 * j;
			g[b + 0] = fn;
			g[b + 1] = ct.friction * fn - fu;
			g[b + 2] = ct.friction * fn + fu;
			g[b + 3] = ct.friction * fn - fv;
			g[b + 4] = ct.friction * fn + fv;
		}
	}

	double LagrangianFD(const BalanceConfig& c, const TestFK& fkBase, double totalMass,
	                     const BalanceResult& r, const std::vector<double>& z)
	{
		int nJ = static_cast<int>(c.joints.size());
		std::vector<double> h, g;
		EvalIndependent(c, fkBase, z, totalMass, h, g);
		double F = 0.0;
		for (int i = 0; i < nJ; ++i) F += c.joints[i].stiffness * z[i] * z[i];
		for (int j = 0; j < static_cast<int>(c.contacts.size()); ++j)
			for (int q = 0; q < 3; ++q)
			{
				double v = z[nJ + 3 * j + q];
				F += c.forceWeight * v * v;
			}
		double L = F;
		for (size_t i = 0; i < r.equalityMultipliers.size() && i < h.size(); ++i)
			L += r.equalityMultipliers[i] * h[i];
		for (size_t i = 0; i < r.inequalityMultipliers.size() && i < g.size(); ++i)
			L -= r.inequalityMultipliers[i] * g[i];
		return L;
	}

	// Central-difference norm of dL/dz using independent FK.
	double FDStationarity(const BalanceConfig& c, const TestFK& fkBase, double totalMass, const BalanceResult& r)
	{
		std::vector<double> z;
		z.reserve(r.angles.size() + 3 * r.forces.size());
		for (double a : r.angles) z.push_back(a);
		for (const glm::dvec3& f : r.forces) { z.push_back(f.x); z.push_back(f.y); z.push_back(f.z); }
		double mx = 0.0;
		const double e = 1e-6;
		for (size_t i = 0; i < z.size(); ++i)
		{
			std::vector<double> zp = z, zm = z;
			zp[i] += e; zm[i] -= e;
			double d = (LagrangianFD(c, fkBase, totalMass, r, zp) -
			           LagrangianFD(c, fkBase, totalMass, r, zm)) / (2.0 * e);
			mx = std::max(mx, std::fabs(d));
		}
		return mx;
	}

	double TotalMass(const BalanceConfig& c)
	{
		double M = 0.0;
		for (const BalanceMass& ms : c.masses) M += ms.mass;
		return M;
	}

	bool ConesHold(const BalanceConfig& c, const std::vector<glm::dvec3>& forces, double tol)
	{
		for (size_t j = 0; j < c.contacts.size(); ++j)
		{
			const BalanceContact& ct = c.contacts[j];
			const glm::dvec3& f = forces[j];
			double fn = glm::dot(ct.normal, f);
			double fu = glm::dot(ct.tangentU, f);
			double fv = glm::dot(ct.tangentV, f);
			if (fn < -tol) return false;
			if (std::fabs(fu) > ct.friction * fn + tol) return false;
			if (std::fabs(fv) > ct.friction * fn + tol) return false;
		}
		return true;
	}
} // namespace

// ===========================================================================
// equilibrium group
// ===========================================================================

static int EquilFlatMass()
{
	SkeletalModel m;
	FillModel(m,
		{ "root" }, { -1 }, { glm::mat4(1.0f) }, { glm::mat4(1.0f) }, glm::mat4(1.0f),
		[] { sAnimation a; a.Duration = 1.0f; a.TicksPerSecond = 1.0f; return a; }(),
		1, { std::vector<sWeight>{ sWeight{ 0, 1.0f } } },
		{ glm::vec3(1.0f, 2.0f, 3.0f) }, { glm::vec3(0.0f, 1.0f, 0.0f) });

	BalanceConfig c;
	c.objectToWorld = glm::dmat4(1.0);
	c.gravity = glm::dvec3(0.0, -10.0, 0.0);
	c.forceWeight = 1.0;
	c.tolerance = 1e-5;
	c.maxIterations = 80;
	c.masses.push_back(BalanceMass{ 0, glm::dvec3(0, 0.5, 0), 2.0 });
	c.contacts.push_back(BalanceContact{ 0, glm::dvec3(0, 0, 0), glm::dvec3(0, 0, 0),
	                                     glm::dvec3(0, 1, 0), glm::dvec3(1, 0, 0), glm::dvec3(0, 0, -1), 0.8 });
	BalanceResult r;
	TASK_CHECK(m.UpdateBalanced(0.0, c, r));
	TASK_CHECK(r.angles.empty());
	TASK_CHECK(r.forces.size() == 1);
	TASK_CHECK(r.equalityMultipliers.size() == 9);
	TASK_CHECK(r.inequalityMultipliers.size() == 5);
	TASK_CHECK(Close(r.forces[0].x, 0.0, 1e-5) && Close(r.forces[0].y, 20.0, 1e-4) && Close(r.forces[0].z, 0.0, 1e-5));
	TASK_CHECK(Close(r.worldCenterOfMass.x, 0.0, 1e-6) && Close(r.worldCenterOfMass.y, 0.5, 1e-6) &&
	           Close(r.worldCenterOfMass.z, 0.0, 1e-6));
	TASK_CHECK(Close(r.objective, 400.0, 1e-3));
	// L = F + lambda.h ... force-balance block is equality indices 3,4,5; lambda_y = -2*wf*f_y.
	TASK_CHECK(Close(r.equalityMultipliers[3], 0.0, 2e-4));
	TASK_CHECK(Close(r.equalityMultipliers[4], -40.0, 2e-3));
	TASK_CHECK(Close(r.equalityMultipliers[5], 0.0, 2e-4));
	for (double v : r.inequalityMultipliers) TASK_CHECK(Close(v, 0.0, 1e-5));
	const double res[] = { r.equalityInf, r.violationInf, r.stationarityInf, r.complementarityInf };
	for (double v : res) { TASK_CHECK(std::isfinite(v)); TASK_CHECK(v >= 0.0 && v <= c.tolerance); }
	TASK_CHECK(r.iterations <= c.maxIterations);
	// Real production palette + skin must carry the same (identity) solution.
	const glm::mat4& fm = m.GetSkeleton().Bones[0].FinalTransformation;
	for (int col = 0; col < 4; ++col) for (int row = 0; row < 4; ++row)
		TASK_CHECK(Close(static_cast<double>(fm[col][row]), col == row ? 1.0 : 0.0, 1e-6));
	const glm::vec3& tv = m.GetMesh(0).pTransformedVertices[0];
	TASK_CHECK(Close(tv.x, 1.0f, 1e-5) && Close(tv.y, 2.0f, 1e-5) && Close(tv.z, 3.0f, 1e-5));
	return 0;
}

static int EquilFrictionBoundary()
{
	SkeletalModel m;
	FillModel(m,
		{ "root" }, { -1 }, { glm::mat4(1.0f) }, { glm::mat4(1.0f) }, glm::mat4(1.0f),
		[] { sAnimation a; a.Duration = 1.0f; a.TicksPerSecond = 1.0f; return a; }(),
		1, { std::vector<sWeight>{ sWeight{ 0, 1.0f } } },
		{ glm::vec3(0.0f) }, { glm::vec3(0.0f, 1.0f, 0.0f) });

	const double a = PI / 6.0, ca = std::cos(a), sa = std::sin(a);
	const double mu = 1.0 / std::sqrt(3.0);
	BalanceConfig c;
	c.objectToWorld = glm::dmat4(1.0);
	c.gravity = glm::dvec3(0.0, -10.0, 0.0);
	c.forceWeight = 1.0;
	c.tolerance = 1e-5;
	c.maxIterations = 300;
	c.masses.push_back(BalanceMass{ 0, glm::dvec3(0, 1, 0), 1.0 });
	c.contacts.push_back(BalanceContact{ 0, glm::dvec3(0, 0, 0), glm::dvec3(0, 0, 0),
	                                     glm::dvec3(0, ca, sa), glm::dvec3(0, sa, -ca), glm::dvec3(-1, 0, 0), mu });
	BalanceResult r;
	TASK_CHECK(m.UpdateBalanced(0.0, c, r));
	TASK_CHECK(Close(r.forces[0].x, 0.0, 1e-3) && Close(r.forces[0].y, 10.0, 1e-3) &&
	           Close(r.forces[0].z, 0.0, 1e-3));
	// The authored geometry puts the unique balance force exactly on the friction edge.
	double fn = glm::dot(c.contacts[0].normal, r.forces[0]);
	double fu = glm::dot(c.contacts[0].tangentU, r.forces[0]);
	double fv = glm::dot(c.contacts[0].tangentV, r.forces[0]);
	TASK_CHECK(std::fabs(mu * fn - fu) < 1e-3);
	TASK_CHECK(std::fabs(fv) < 1e-6);
	TASK_CHECK(r.complementarityInf < 1e-4 && r.stationarityInf < 1e-4);
	// Independent gravity + moment reconstruction.
	TestFK fk; fk.Build(m, 0.0f); fk.Propagate(c, {});
	glm::dvec3 com = fk.WorldPoint(0, c.masses[0].local, c);
	glm::dvec3 fEq = r.forces[0] + 1.0 * c.gravity;
	TASK_CHECK(VecLen(fEq) < 1e-4);
	glm::dvec3 mom = glm::cross(c.contacts[0].anchor, r.forces[0]) + glm::cross(com, c.masses[0].mass * c.gravity);
	TASK_CHECK(VecLen(mom) < 1e-4);
	return 0;
}

static int EquilNonPlanarThreeContacts()
{
	// Root-only rig: contact points are fixed root-local points equal to their anchors,
	// so the pose is fixed. Three oblique 3D contacts give a full-row-rank balance map;
	// the mass position is chosen so the gravity wrench closes the force/moment equations.
	SkeletalModel m;
	FillModel(m,
		{ "root" }, { -1 }, { glm::mat4(1.0f) }, { glm::mat4(1.0f) }, glm::mat4(1.0f),
		[] { sAnimation a; a.Duration = 1.0f; a.TicksPerSecond = 1.0f; return a; }(),
		1, { std::vector<sWeight>{ sWeight{ 0, 1.0f } } },
		{ glm::vec3(0.0f) }, { glm::vec3(0.0f, 1.0f, 0.0f) });

	BalanceConfig c;
	c.objectToWorld = glm::dmat4(1.0);
	c.gravity = glm::dvec3(0.0, -10.0, 0.0);
	c.forceWeight = 1.0;
	c.tolerance = 1e-5;
	c.maxIterations = 200;
	c.masses.push_back(BalanceMass{ 0, glm::dvec3(-0.025, 1.0, -0.0416667), 1.2 });
	struct CDef { glm::dvec3 a; glm::dvec3 n; double mu; };
	const CDef defs[3] = {
		{ glm::dvec3(-0.7, -0.8, 0.3),  glm::dvec3(0.25, 1.0, 0.15),  2.0 },
		{ glm::dvec3(0.6, -0.8, -0.4),  glm::dvec3(-0.2, 1.0, -0.3),  2.0 },
		{ glm::dvec3(0.1, -0.85, 0.0),  glm::dvec3(0.1, 1.0, -0.1),   2.0 },
	};
	for (const CDef& d : defs)
	{
		glm::dvec3 u, v, n;
		MakeBasis(d.n, u, v, n);
		c.contacts.push_back(BalanceContact{ 0, d.a, d.a, n, u, v, d.mu });
	}

	double M = TotalMass(c);
	glm::dvec3 fTot = -M * c.gravity;
	glm::dvec3 momTarget(0.0);
	{
		TestFK fk; fk.Build(m, 0.0f); fk.Propagate(c, {});
		for (const BalanceMass& ms : c.masses)
			momTarget -= glm::cross(fk.WorldPoint(ms.bone, ms.local, c), ms.mass * c.gravity);
	}
	// Independent minimum-norm balance forces fMin = B^T (B B^T)^-1 d.
	const int nf = 9;
	std::vector<double> B(static_cast<size_t>(6) * nf, 0.0);
	std::vector<double> d = { fTot.x, fTot.y, fTot.z, momTarget.x, momTarget.y, momTarget.z };
	for (int j = 0; j < 3; ++j)
	{
		const glm::dvec3& a = c.contacts[j].anchor;
		int fb = 3 * j;
		B[0 * nf + fb + 0] = 1; B[1 * nf + fb + 1] = 1; B[2 * nf + fb + 2] = 1;
		B[3 * nf + fb + 1] = -a.z; B[3 * nf + fb + 2] = a.y;
		B[4 * nf + fb + 0] = a.z; B[4 * nf + fb + 2] = -a.x;
		B[5 * nf + fb + 0] = -a.y; B[5 * nf + fb + 1] = a.x;
	}
	std::vector<double> BB(36, 0.0);
	for (int i = 0; i < 6; ++i)
		for (int j = 0; j < 6; ++j)
			for (int k = 0; k < nf; ++k) BB[i * 6 + j] += B[i * nf + k] * B[j * nf + k];
		for (int i = 0; i < 6; ++i) BB[i * 6 + i] += 1e-12;
	std::vector<double> lam;
	TASK_CHECK(GJSolve(BB, d, lam));
	std::vector<double> fMin(nf, 0.0);
	for (int k = 0; k < nf; ++k)
		for (int i = 0; i < 6; ++i) fMin[k] += B[i * nf + k] * lam[i];
	std::vector<glm::dvec3> fMinVec = { glm::dvec3(fMin[0], fMin[1], fMin[2]),
	                                   glm::dvec3(fMin[3], fMin[4], fMin[5]),
	                                   glm::dvec3(fMin[6], fMin[7], fMin[8]) };
	TASK_CHECK(ConesHold(c, fMinVec, 1e-6));

	BalanceResult r;
	TASK_CHECK(m.UpdateBalanced(0.0, c, r));
	TASK_CHECK(r.forces.size() == 3);
	for (int j = 0; j < 3; ++j)
		for (int q = 0; q < 3; ++q)
			TASK_CHECK(Close(r.forces[j][q], fMin[3 * j + q], 1e-3));
	TASK_CHECK(ConesHold(c, r.forces, 1e-5));
	glm::dvec3 fsum = r.forces[0] + r.forces[1] + r.forces[2];
	TASK_CHECK(VecLen(fsum + M * c.gravity) < 1e-4);
	glm::dvec3 mom(0);
	for (int j = 0; j < 3; ++j) mom += glm::cross(c.contacts[j].anchor, r.forces[j]);
	TestFK fk; fk.Build(m, 0.0f); fk.Propagate(c, {});
	for (const BalanceMass& ms : c.masses)
		mom += glm::cross(fk.WorldPoint(ms.bone, ms.local, c), ms.mass * c.gravity);
	TASK_CHECK(VecLen(mom) < 1e-3);
	TASK_CHECK(r.equalityInf <= c.tolerance && r.stationarityInf <= c.tolerance);
	// The three normals are genuinely oblique and non-parallel.
	TASK_CHECK(glm::dot(c.contacts[0].normal, c.contacts[1].normal) < 0.98);
	TASK_CHECK(std::fabs(c.contacts[0].normal.y) < 0.999 && std::fabs(c.contacts[2].normal.y) < 0.999);
	return 0;
}

static int EquilNegativeLoadRejected()
{
	SkeletalModel m;
	FillModel(m,
		{ "root" }, { -1 }, { glm::mat4(1.0f) }, { glm::mat4(1.0f) }, glm::mat4(1.0f),
		[] { sAnimation a; a.Duration = 1.0f; a.TicksPerSecond = 1.0f; return a; }(),
		1, { std::vector<sWeight>{ sWeight{ 0, 1.0f } } },
		{ glm::vec3(0.0f) }, { glm::vec3(0.0f, 1.0f, 0.0f) });
	const glm::mat4 beforeFinal = m.GetSkeleton().Bones[0].FinalTransformation;
	const glm::vec3 beforeTV = m.GetMesh(0).pTransformedVertices[0];

	BalanceConfig c;
	c.objectToWorld = glm::dmat4(1.0);
	c.gravity = glm::dvec3(0.0, -10.0, 0.0);
	c.forceWeight = 1.0;
	c.tolerance = 1e-5;
	c.maxIterations = 60;
	c.masses.push_back(BalanceMass{ 0, glm::dvec3(0, 0, 0), 1.0 });
	// Normal points down while gravity points down: balance requires an upward contact
	// force, which the unilateral normal cone forbids.
	c.contacts.push_back(BalanceContact{ 0, glm::dvec3(0, 0, 0), glm::dvec3(0, 0, 0),
	                                     glm::dvec3(0, -1, 0), glm::dvec3(1, 0, 0), glm::dvec3(0, 0, 1), 1.0 });
	BalanceResult r;
	r.objective = -999.0;
	r.iterations = 4242;
	r.angles.push_back(123.0);
	TASK_CHECK(!m.UpdateBalanced(0.0, c, r));
	// Result object and production outputs must be untouched on failure.
	TASK_CHECK(Close(r.objective, -999.0, 1e-12) && r.iterations == 4242 && r.angles.size() == 1 &&
	           Close(r.angles[0], 123.0, 1e-12));
	TASK_CHECK(Mat4Same(m.GetSkeleton().Bones[0].FinalTransformation, beforeFinal));
	TASK_CHECK(Vec3Same(m.GetMesh(0).pTransformedVertices[0], beforeTV));
	return 0;
}

// ===========================================================================
// coupling group
// ===========================================================================

static int CouplingSharedTrunkKKT()
{
	TrunkRig rig;
	BuildTrunkRig(rig, 2, false, 1e-4, 400);
	SkeletalModel& m = rig.model;
	BalanceConfig& c = rig.cfg;
	BalanceResult r;
	TASK_CHECK(m.UpdateBalanced(0.0, c, r));
	TASK_CHECK(r.angles.size() == 3 && r.forces.size() == 2);
	TASK_CHECK(r.equalityMultipliers.size() == 12);
	TASK_CHECK(r.inequalityMultipliers.size() == 16);
	for (double v : r.equalityMultipliers) TASK_CHECK(std::isfinite(v));
	for (double v : r.inequalityMultipliers) TASK_CHECK(std::isfinite(v) && v >= -1e-9);

	// Independent FK reconstruction from the reported angles.
	TestFK fk; fk.Build(m, 0.0f); fk.Propagate(c, r.angles);
	for (int j = 0; j < 2; ++j)
	{
		glm::dvec3 p = fk.WorldPoint(c.contacts[j].bone, c.contacts[j].local, c);
		TASK_CHECK(VecLen(p - c.contacts[j].anchor) < 1e-3);
	}
	double M = TotalMass(c);
	glm::dvec3 fEq = r.forces[0] + r.forces[1] + M * c.gravity;
	TASK_CHECK(VecLen(fEq) < 1e-3);
	glm::dvec3 mom(0);
	for (int j = 0; j < 2; ++j) mom += glm::cross(c.contacts[j].anchor, r.forces[j]);
	for (const BalanceMass& ms : c.masses)
		mom += glm::cross(fk.WorldPoint(ms.bone, ms.local, c), ms.mass * c.gravity);
	TASK_CHECK(VecLen(mom) < 2e-2);
	TASK_CHECK(ConesHold(c, r.forces, 2e-3));
	// The coupled optimum genuinely uses the whole-body (pelvis) correction.
	TASK_CHECK(std::fabs(r.angles[0]) > 0.05);
	TASK_CHECK(r.equalityInf <= c.tolerance && r.violationInf <= c.tolerance &&
	           r.stationarityInf <= c.tolerance && r.complementarityInf <= c.tolerance);
	// Independent finite-difference KKT check with the reported multipliers.
	double fdStat = FDStationarity(c, fk, M, r);
	TASK_CHECK(fdStat < 5e-3);

	// Counterfactual: local foot IK only (pelvis/trunk uncorrected) drives each foot
	// joint toward its anchor while the shared trunk stays at the bind pose. The pelvis
	// tilt authored into the anchors moves both foot roots, and the small foot-lever
	// joints cannot reproduce the coupled contact positions on their own.
	auto footPosAt = [&](double pelvis, double footL, double footR) {
		TestFK k; k.Build(m, 0.0f);
		std::vector<double> th = { pelvis, footL, footR };
		k.Propagate(c, th);
		std::vector<glm::dvec3> p(2);
		for (int j = 0; j < 2; ++j) p[j] = k.WorldPoint(c.contacts[j].bone, c.contacts[j].local, c);
		return p;
	};
	auto bestFootAngle = [&](int contactJ, int jointIdx) {
		double bestT = 0.0, bestErr = 1e100;
		for (int grid = 0; grid <= 400; ++grid)
		{
			double t = c.joints[jointIdx].lower +
			           (c.joints[jointIdx].upper - c.joints[jointIdx].lower) * grid / 400.0;
			std::vector<double> th = { 0.0, 0.0, 0.0 };
			th[jointIdx] = t;
			TestFK k; k.Build(m, 0.0f); k.Propagate(c, th);
			glm::dvec3 p = k.WorldPoint(c.contacts[contactJ].bone, c.contacts[contactJ].local, c);
			double e = VecLen(p - c.contacts[contactJ].anchor);
			if (e < bestErr) { bestErr = e; bestT = t; }
		}
		// Refine around the grid winner with a small golden section.
		double lo = std::max(c.joints[jointIdx].lower, bestT - 0.01);
		double hi = std::min(c.joints[jointIdx].upper, bestT + 0.01);
		auto errAt = [&](double t) {
			std::vector<double> th = { 0.0, 0.0, 0.0 }; th[jointIdx] = t;
			TestFK k; k.Build(m, 0.0f); k.Propagate(c, th);
			return VecLen(k.WorldPoint(c.contacts[contactJ].bone, c.contacts[contactJ].local, c) -
			              c.contacts[contactJ].anchor);
		};
		for (int it = 0; it < 40; ++it)
		{
			double m1 = lo + 0.382 * (hi - lo), m2 = lo + 0.618 * (hi - lo);
			if (errAt(m1) < errAt(m2)) hi = m2; else lo = m1;
		}
		double t = 0.5 * (lo + hi);
		return std::make_pair(t, errAt(t));
	};
	auto ikL = bestFootAngle(0, 1);
	auto ikR = bestFootAngle(1, 2);
	std::vector<glm::dvec3> localP = footPosAt(0.0, ikL.first, ikR.first);
	double localErr = std::max(VecLen(localP[0] - c.contacts[0].anchor),
	                           VecLen(localP[1] - c.contacts[1].anchor));
	TASK_CHECK(localErr > 1e-2); // local foot IK alone cannot lock the coupled anchors
	(void)ikL; (void)ikR;
	return 0;
}

static int CouplingAngleLimit()
{
	TrunkRig rig;
	BuildTrunkRig(rig, 2, false, 1e-5, 600);
	SkeletalModel& m = rig.model;
	BalanceConfig& c = rig.cfg;
	// Author the anchors at a target whose pelvis angle sits exactly on the upper limit.
	c.joints[0].upper = 0.10;
	rig.targetAngles[0] = 0.10;
	TestFK fk; fk.Build(m, 0.0f); fk.Propagate(c, rig.targetAngles);
	for (size_t j = 0; j < c.contacts.size(); ++j)
		c.contacts[j].anchor = fk.WorldPoint(c.contacts[j].bone, c.contacts[j].local, c);

	BalanceResult r;
	TASK_CHECK(m.UpdateBalanced(0.0, c, r));
	TASK_CHECK(r.angles.size() == 3);
	TASK_CHECK(std::fabs(r.angles[0] - 0.10) < 2e-3);
	double upperSlack = c.joints[0].upper - r.angles[0];
	TASK_CHECK(upperSlack >= -1e-6 && upperSlack < 2e-3);
	TASK_CHECK(r.violationInf <= c.tolerance && r.complementarityInf <= 1e-3 &&
	           r.stationarityInf <= 1e-3);
	TestFK fk2; fk2.Build(m, 0.0f);
	double fd = FDStationarity(c, fk2, TotalMass(c), r);
	TASK_CHECK(fd < 5e-3);
	return 0;
}

static int CouplingRedundantMinNorm()
{
	TrunkRig rig;
	BuildTrunkRig(rig, 3, true, 1e-6, 900);
	SkeletalModel& m = rig.model;
	BalanceConfig& c = rig.cfg;
	BalanceResult r;
	TASK_CHECK(m.UpdateBalanced(0.0, c, r));
	TASK_CHECK(r.forces.size() == 3);
	TASK_CHECK(r.equalityMultipliers.size() == 15);
	TASK_CHECK(r.inequalityMultipliers.size() == 21);
	TestFK fk; fk.Build(m, 0.0f); fk.Propagate(c, r.angles);
	double M = TotalMass(c);
	// Independent cone-feasible min-norm solution of the six balance equations at the
	// solved pose (geometry is chosen so the unconstrained min-norm lies inside cones).
	glm::dvec3 fTot = -M * c.gravity;
	glm::dvec3 momTarget(0.0);
	for (const BalanceMass& ms : c.masses)
		momTarget -= glm::cross(fk.WorldPoint(ms.bone, ms.local, c), ms.mass * c.gravity);
	const int nf = 9;
	std::vector<double> B(54, 0.0), d = { fTot.x, fTot.y, fTot.z, momTarget.x, momTarget.y, momTarget.z };
	for (int j = 0; j < 3; ++j)
	{
		const glm::dvec3& a = c.contacts[j].anchor;
		int fb = 3 * j;
		B[0 * nf + fb + 0] = 1; B[1 * nf + fb + 1] = 1; B[2 * nf + fb + 2] = 1;
		B[3 * nf + fb + 1] = -a.z; B[3 * nf + fb + 2] = a.y;
		B[4 * nf + fb + 0] = a.z; B[4 * nf + fb + 2] = -a.x;
		B[5 * nf + fb + 0] = -a.y; B[5 * nf + fb + 1] = a.x;
	}
	std::vector<double> BB(36, 0.0);
	for (int i = 0; i < 6; ++i)
		for (int j = 0; j < 6; ++j)
			for (int k = 0; k < nf; ++k) BB[i * 6 + j] += B[i * nf + k] * B[j * nf + k];
	for (int i = 0; i < 6; ++i) BB[i * 6 + i] += 1e-12;
	std::vector<double> lam;
	TASK_CHECK(GJSolve(BB, d, lam));
	std::vector<double> fMin(nf, 0.0);
	for (int k = 0; k < nf; ++k)
		for (int i = 0; i < 6; ++i) fMin[k] += B[i * nf + k] * lam[i];
	std::vector<glm::dvec3> fMinVec = { glm::dvec3(fMin[0], fMin[1], fMin[2]),
	                                   glm::dvec3(fMin[3], fMin[4], fMin[5]),
	                                   glm::dvec3(fMin[6], fMin[7], fMin[8]) };
	TASK_CHECK(ConesHold(c, fMinVec, 1e-6));
	double maxDiff = 0.0, normGot = 0.0, normMin = 0.0;
	for (int j = 0; j < 3; ++j)
		for (int q = 0; q < 3; ++q)
		{
			maxDiff = std::max(maxDiff, std::fabs(r.forces[j][q] - fMin[3 * j + q]));
			normGot += r.forces[j][q] * r.forces[j][q];
			normMin += fMin[3 * j + q] * fMin[3 * j + q];
		}
	TASK_CHECK(maxDiff < 1e-3);
	TASK_CHECK(std::fabs(std::sqrt(normGot) - std::sqrt(normMin)) < 1e-3);
	TASK_CHECK(ConesHold(c, r.forces, 1e-4));
	double fd = FDStationarity(c, fk, M, r);
	TASK_CHECK(fd < 5e-3);
	return 0;
}

// ===========================================================================
// pipeline group
// ===========================================================================

static sAnimation MakePipelineAnimation()
{
	sAnimation a;
	a.Duration = 2.0f;
	a.TicksPerSecond = 1.0f;
	sNodeAnimation root;
	root.Name = "root";
	root.PositionKeys.push_back(sNodeAnimationKey<glm::vec3>{ glm::vec3(0.0f, 0.0f, 0.0f), 0.0f });
	root.PositionKeys.push_back(sNodeAnimationKey<glm::vec3>{ glm::vec3(0.2f, 0.0f, 0.0f), 2.0f });
	float ang = 0.6f;
	root.RotationKeys.push_back(sNodeAnimationKey<glm::quat>{ glm::quat(1.0f, 0.0f, 0.0f, 0.0f), 0.0f });
	root.RotationKeys.push_back(sNodeAnimationKey<glm::quat>{
		glm::quat(std::cos(ang / 2.0f), 0.0f, 0.0f, std::sin(ang / 2.0f)), 2.0f });
	a.NodeAnimations.push_back(root);
	return a;
}

// Build the animated two-bone pipeline model; returns the model via a caller-owned object.
static void BuildPipelineModel(SkeletalModel& m)
{
	std::vector<std::string> names = { "root", "foot" };
	std::vector<int> parents = { -1, 0 };
	std::vector<glm::mat4> nt(2), off(2);
	nt[0] = glm::mat4(1.0f);
	nt[1] = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, -1.0f, 0.0f));
	off[0] = glm::mat4(1.0f);
	off[1] = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 1.0f, 0.0f)); // non-identity inverse bind
	glm::mat4 gi = glm::translate(glm::mat4(1.0f), glm::vec3(0.1f, 0.0f, 0.0f)); // non-unit global inverse
	std::vector<std::vector<sWeight>> w(2);
	w[0].push_back(sWeight{ 0, 0.6f });
	w[1].push_back(sWeight{ 0, 0.4f });
	FillModel(m, names, parents, nt, off, gi, MakePipelineAnimation(), 1, w,
	          { glm::vec3(0.2f, 0.3f, 0.1f) }, { glm::vec3(0.0f, 1.0f, 0.0f) });
}

static BalanceConfig MakePipelineConfig(double seconds, double targetTheta, double tol, unsigned budget)
{
	BalanceConfig c;
	c.objectToWorld = glm::translate(glm::dmat4(1.0), glm::dvec3(1.0, 2.0, 3.0)) *
	                  glm::rotate(glm::dmat4(1.0), 0.5, glm::dvec3(0.0, 1.0, 0.0));
	c.gravity = glm::dvec3(0.0, -9.81, 0.0);
	c.forceWeight = 1.0;
	c.tolerance = tol;
	c.maxIterations = budget;
	c.joints.push_back(BalanceJoint{ 0, glm::dvec3(0, 0, 1), -0.3, 0.3, 20.0 });
	c.contacts.push_back(BalanceContact{ 1, glm::dvec3(0.0, 0.0, 0.0), glm::dvec3(0),
	                                     glm::dvec3(0, 1, 0), glm::dvec3(1, 0, 0), glm::dvec3(0, 0, -1), 1.0 });
	// Anchor from the sampled animation at this absolute time plus the target correction.
	SkeletalModel probe;
	BuildPipelineModel(probe);
	float tTicks = static_cast<float>(std::fmod(seconds * static_cast<double>(probe.GetAnimation().TicksPerSecond),
	                                            static_cast<double>(probe.GetAnimation().Duration)));
	TestFK fk; fk.Build(probe, tTicks);
	fk.Propagate(c, { targetTheta });
	c.contacts[0].anchor = fk.WorldPoint(1, c.contacts[0].local, c);
	// Single-contact wrench closure: place the mass on the same bone so that at the target
	// pose its world COM sits directly above the anchor along world +Y; the vertical
	// contact force then balances both force and moment about the world origin.
	glm::dmat4 Wb = c.objectToWorld * fk.gi * fk.G[1];
	glm::dmat3 Rw(Wb);
	glm::dvec3 deltaLocal = glm::inverse(Rw) * glm::dvec3(0.0, 0.7, 0.0);
	glm::dvec3 massLocal = c.contacts[0].local + deltaLocal;
	c.masses.push_back(BalanceMass{ 1, massLocal, 1.0 });
	return c;
}

static int PipelineAnimationSkin()
{
	SkeletalModel m;
	BuildPipelineModel(m);
	const double seconds = 0.75, targetTheta = 0.15;
	BalanceConfig c = MakePipelineConfig(seconds, targetTheta, 1e-4, 500);
	BalanceResult r;
	TASK_CHECK(m.UpdateBalanced(seconds, c, r));
	TASK_CHECK(r.angles.size() == 1);
	TASK_CHECK(std::fabs(r.angles[0] - targetTheta) < 2e-3);
	TASK_CHECK(r.forces.size() == 1);
	TASK_CHECK(r.equalityMultipliers.size() == 9);
	TASK_CHECK(r.inequalityMultipliers.size() == 2 * c.joints.size() + 5 * c.contacts.size());
	TASK_CHECK(r.equalityInf <= c.tolerance && r.stationarityInf <= c.tolerance);

	// Independent constraint reconstruction including the rotated objectToWorld.
	float tTicks = static_cast<float>(std::fmod(seconds * 1.0, 2.0));
	TestFK fk; fk.Build(m, tTicks); fk.Propagate(c, r.angles);
	glm::dvec3 p = fk.WorldPoint(1, c.contacts[0].local, c);
	TASK_CHECK(VecLen(p - c.contacts[0].anchor) < 1e-3);
	double M = TotalMass(c);
	TASK_CHECK(VecLen(r.forces[0] + M * c.gravity) < 1e-3);
	glm::dvec3 com = fk.WorldPoint(1, c.masses[0].local, c);
	TASK_CHECK(VecLen(r.worldCenterOfMass - com) < 2e-4);

	// The published palette must equal the contract chain GI*G'*Offset (float consumed).
	for (int i = 0; i < 2; ++i)
	{
		glm::dmat4 FinalExpected = glm::dmat4(m.GetGlobalInverseTransform()) * fk.G[i] *
		                           glm::dmat4(m.GetSkeleton().Bones[i].OffsetMatrix);
		const glm::mat4& got = m.GetSkeleton().Bones[i].FinalTransformation;
		for (int col = 0; col < 4; ++col)
			for (int row = 0; row < 4; ++row)
				TASK_CHECK(Close(static_cast<double>(got[col][row]), FinalExpected[col][row], 2e-5));
	}

	// Real TransformVertices output must equal the two-bone weighted combination of the
	// same palette applied to the source vertex (objectToWorld never enters skinning).
	const sAnimatedMesh& mesh = m.GetMesh(0);
	glm::vec3 vSrc = mesh.pVertices[0];
	glm::vec3 nSrc = mesh.pNormals[0];
	glm::vec3 wantV(0.0f), wantN(0.0f);
	for (int bi = 0; bi < 2; ++bi)
	{
		const sBone& b = m.GetSkeleton().Bones[bi];
		for (unsigned wi = 0; wi < b.NumWeights; ++wi)
		{
			const sWeight& w = b.pWeights[wi];
			TASK_CHECK(w.VertexID == 0);
			wantV += glm::vec3(b.FinalTransformation * glm::vec4(vSrc, 1.0f)) * w.Weight;
			wantN += glm::mat3(b.FinalTransformation) * nSrc * w.Weight;
		}
	}
	wantN = glm::normalize(wantN);
	TASK_CHECK(Close(mesh.pTransformedVertices[0].x, wantV.x, 2e-4) &&
	           Close(mesh.pTransformedVertices[0].y, wantV.y, 2e-4) &&
	           Close(mesh.pTransformedVertices[0].z, wantV.z, 2e-4));
	TASK_CHECK(Close(mesh.pTransformedNormals[0].x, wantN.x, 2e-3) &&
	           Close(mesh.pTransformedNormals[0].y, wantN.y, 2e-3) &&
	           Close(mesh.pTransformedNormals[0].z, wantN.z, 2e-3));
	// The corrected skin must differ from the uncorrected bind/animation skin (the
	// correction actually propagated through the production palette).
	SkeletalModel pristine;
	BuildPipelineModel(pristine);
	pristine.Update(static_cast<float>(seconds));
	TASK_CHECK(glm::distance(mesh.pTransformedVertices[0], pristine.GetMesh(0).pTransformedVertices[0]) > 1e-4);
	return 0;
}

static int PipelineRollbackRepeatRestore()
{
	SkeletalModel m;
	BuildPipelineModel(m);
	const glm::mat4 giBefore = m.GetGlobalInverseTransform();
	const glm::mat4 offBefore0 = m.GetSkeleton().Bones[0].OffsetMatrix;
	const glm::mat4 offBefore1 = m.GetSkeleton().Bones[1].OffsetMatrix;
	const sAnimation animBefore = m.GetAnimation();

	// Failure rollback: invalid config (zero tolerance) leaves everything untouched.
	BalanceConfig bad = MakePipelineConfig(0.75, 0.15, 1e-4, 200);
	bad.tolerance = 0.0;
	BalanceResult sentinel;
	sentinel.iterations = 555;
	sentinel.objective = 777.0;
	const glm::mat4 finalBefore = m.GetSkeleton().Bones[0].FinalTransformation;
	const glm::vec3 tvBefore = m.GetMesh(0).pTransformedVertices[0];
	TASK_CHECK(!m.UpdateBalanced(0.75, bad, sentinel));
	TASK_CHECK(sentinel.iterations == 555 && Close(sentinel.objective, 777.0, 1e-9));
	TASK_CHECK(Mat4Same(m.GetSkeleton().Bones[0].FinalTransformation, finalBefore));
	TASK_CHECK(Vec3Same(m.GetMesh(0).pTransformedVertices[0], tvBefore));

	// Budget exhaustion on a feasible-but-nonstationary request returns false and keeps
	// the previous production outputs.
	BalanceConfig tight = MakePipelineConfig(0.75, 0.15, 1e-4, 0);
	BalanceResult r0;
	TASK_CHECK(!m.UpdateBalanced(0.75, tight, r0));
	TASK_CHECK(Mat4Same(m.GetSkeleton().Bones[0].FinalTransformation, finalBefore));
	TASK_CHECK(Vec3Same(m.GetMesh(0).pTransformedVertices[0], tvBefore));

	// Repeated calls at different absolute times, including reverse order, must each
	// re-sample from the original animation with no accumulated state. A repeated call
	// at the same time is deterministic and reproduces the same skinned result.
	{
		BalanceConfig c1 = MakePipelineConfig(0.25, 0.10, 1e-4, 500);
		BalanceResult r1;
		TASK_CHECK(m.UpdateBalanced(0.25, c1, r1));
		TASK_CHECK(std::fabs(r1.angles[0] - 0.10) < 3e-3);
		glm::vec3 skin025 = m.GetMesh(0).pTransformedVertices[0];
		BalanceConfig c2 = MakePipelineConfig(0.25, 0.10, 1e-4, 500);
		BalanceResult r2;
		TASK_CHECK(m.UpdateBalanced(0.25, c2, r2));
		TASK_CHECK(Vec3Same(m.GetMesh(0).pTransformedVertices[0], skin025, 1e-6f));
	}
	const double seqTimes[] = { 1.5, 0.75 };
	const double seqThetas[] = { -0.12, 0.15 };
	for (int ti = 0; ti < 2; ++ti)
	{
		BalanceConfig cc = MakePipelineConfig(seqTimes[ti], seqThetas[ti], 1e-4, 500);
		BalanceResult rr;
		TASK_CHECK(m.UpdateBalanced(seqTimes[ti], cc, rr));
		TASK_CHECK(std::fabs(rr.angles[0] - seqThetas[ti]) < 3e-3);
	}

	// Ordinary Update(0) after the final balanced call (at 0.75) restores the
	// uncorrected animation at that sampled time; compare to an independent reference.
	const double sec = 0.75;
	m.Update(0.0f);
	SkeletalModel ref;
	BuildPipelineModel(ref);
	ref.Update(static_cast<float>(sec));
	const glm::vec3 restored = m.GetMesh(0).pTransformedVertices[0];
	const glm::vec3 refSkin = ref.GetMesh(0).pTransformedVertices[0];
	TASK_CHECK(Close(restored.x, refSkin.x, 1e-5f) && Close(restored.y, refSkin.y, 1e-5f) &&
	           Close(restored.z, refSkin.z, 1e-5f));
	// The old entry still advances normally afterwards.
	m.Update(0.25f);
	TASK_CHECK(std::isfinite(m.GetMesh(0).pTransformedVertices[0].x));

	// Bind skeleton, animation keys and inverse bind are never rewritten.
	TASK_CHECK(Mat4Same(m.GetGlobalInverseTransform(), giBefore));
	TASK_CHECK(Mat4Same(m.GetSkeleton().Bones[0].OffsetMatrix, offBefore0));
	TASK_CHECK(Mat4Same(m.GetSkeleton().Bones[1].OffsetMatrix, offBefore1));
	TASK_CHECK(m.GetAnimation().NodeAnimations.size() == animBefore.NodeAnimations.size());
	TASK_CHECK(m.GetAnimation().Duration == animBefore.Duration &&
	           m.GetAnimation().TicksPerSecond == animBefore.TicksPerSecond);
	TASK_CHECK(m.GetAnimation().NodeAnimations[0].RotationKeys.size() ==
	           animBefore.NodeAnimations[0].RotationKeys.size());

	// Two characters independently built from the same asset solve identically.
	SkeletalModel a, b;
	BuildPipelineModel(a); BuildPipelineModel(b);
	BalanceConfig ca = MakePipelineConfig(0.75, 0.15, 1e-4, 500);
	BalanceConfig cb = MakePipelineConfig(0.75, 0.15, 1e-4, 500);
	BalanceResult ra, rb;
	TASK_CHECK(a.UpdateBalanced(0.75, ca, ra));
	TASK_CHECK(b.UpdateBalanced(0.75, cb, rb));
	TASK_CHECK(Close(ra.angles[0], rb.angles[0], 1e-12));
	TASK_CHECK(Vec3Same(a.GetMesh(0).pTransformedVertices[0], b.GetMesh(0).pTransformedVertices[0], 1e-6f));
	return 0;
}

// ---------------------------------------------------------------------------
// Registered cases (driver.c iterates the three fixed groups).
// ---------------------------------------------------------------------------
const struct task_case task_cases[] = {
	{ "equilibrium", "flat_mass_gravity_moment", EquilFlatMass },
	{ "equilibrium", "oblique_friction_boundary", EquilFrictionBoundary },
	{ "equilibrium", "nonplanar_three_contacts", EquilNonPlanarThreeContacts },
	{ "equilibrium", "negative_load_rejected", EquilNegativeLoadRejected },

	{ "coupling", "shared_trunk_double_support_kkt", CouplingSharedTrunkKKT },
	{ "coupling", "angle_limit_active", CouplingAngleLimit },
	{ "coupling", "redundant_three_contact_min_norm", CouplingRedundantMinNorm },

	{ "pipeline", "animated_rotated_skinning", PipelineAnimationSkin },
	{ "pipeline", "rollback_repeat_restore_independent", PipelineRollbackRepeatRestore },
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
