#include "Balance.h"
#include "SkeletalModel.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

namespace SA
{
namespace BalanceImpl
{
	// ---------------------------------------------------------------------------
	// Small numeric helpers (standard library + fixed GLM only)
	// ---------------------------------------------------------------------------

	static bool IsFiniteDouble(double v)
	{
		return std::isfinite(v);
	}

	static bool IsFiniteVec3(const glm::dvec3& v)
	{
		return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
	}

	static bool IsFiniteMat4(const glm::dmat4& m)
	{
		for (int col = 0; col < 4; ++col)
			for (int row = 0; row < 4; ++row)
				if (!std::isfinite(m[col][row]))
					return false;
		return true;
	}

	// A rigid transform: finite, orthonormal 3x3 rotation part, determinant ~ +1.
	static bool IsRigidFinite(const glm::dmat4& m, double tol)
	{
		if (!IsFiniteMat4(m))
			return false;
		glm::dvec3 c0(m[0][0], m[0][1], m[0][2]);
		glm::dvec3 c1(m[1][0], m[1][1], m[1][2]);
		glm::dvec3 c2(m[2][0], m[2][1], m[2][2]);
		if (std::fabs(glm::length(c0) - 1.0) > tol) return false;
		if (std::fabs(glm::length(c1) - 1.0) > tol) return false;
		if (std::fabs(glm::length(c2) - 1.0) > tol) return false;
		if (std::fabs(glm::dot(c0, c1)) > tol) return false;
		if (std::fabs(glm::dot(c0, c2)) > tol) return false;
		if (std::fabs(glm::dot(c1, c2)) > tol) return false;
		double det = glm::determinant(glm::dmat3(m));
		if (std::fabs(det - 1.0) > tol) return false;
		return true;
	}

	static glm::dquat QuatExpAxis(const glm::dvec3& axis, double theta)
	{
		double half = 0.5 * theta;
		double s = std::sin(half);
		double c = std::cos(half);
		return glm::dquat(c, axis.x * s, axis.y * s, axis.z * s);
	}

	// Rank-revealing Gauss-Jordan solve of A x = b (A is n*n row-major).
	// Free variables of a rank-deficient consistent system are set to zero.
	static bool SolveSquare(const std::vector<double>& A, const std::vector<double>& b, std::vector<double>& x)
	{
		int n = static_cast<int>(b.size());
		if (n == 0) { x.clear(); return true; }
		if (static_cast<int>(A.size()) != n * n)
			return false;

		std::vector<std::vector<double>> M(n, std::vector<double>(n + 1, 0.0));
		double scale = 0.0;
		for (int i = 0; i < n; ++i)
		{
			for (int j = 0; j < n; ++j)
			{
				M[i][j] = A[i * n + j];
				scale = std::max(scale, std::fabs(M[i][j]));
			}
			M[i][n] = b[i];
		}
		if (!(scale > 0.0) || !std::isfinite(scale))
			return false;

		const double pivotEps = 1e-13 * scale;
		std::vector<int> pivotCol(n, -1);
		int rank = 0;

		for (int col = 0; col < n && rank < n; ++col)
		{
			int piv = -1;
			double best = pivotEps;
			for (int r = rank; r < n; ++r)
			{
				if (std::fabs(M[r][col]) > best)
				{
					best = std::fabs(M[r][col]);
					piv = r;
				}
			}
			if (piv < 0)
				continue; // free column

			std::swap(M[piv], M[rank]);
			double d = M[rank][col];
			for (int j = col; j <= n; ++j)
				M[rank][j] /= d;

			for (int r = 0; r < n; ++r)
			{
				if (r == rank) continue;
				double f = M[r][col];
				if (f != 0.0)
				{
					for (int j = col; j <= n; ++j)
						M[r][j] -= f * M[rank][j];
				}
			}
			pivotCol[rank] = col;
			++rank;
		}

		double bScale = 0.0;
		for (double v : b) bScale = std::max(bScale, std::fabs(v));

		for (int r = rank; r < n; ++r)
		{
			double mx = 0.0;
			for (int j = 0; j < n; ++j)
				mx = std::max(mx, std::fabs(M[r][j]));
			if (mx < 1e-12 * scale && std::fabs(M[r][n]) > 1e-9 * std::max(1.0, bScale))
				return false; // inconsistent
		}

		x.assign(n, 0.0);
		for (int r = 0; r < rank; ++r)
			x[pivotCol[r]] = M[r][n];
		return true;
	}

	// Least-squares solve of M x = rhs, M is rows*cols row-major. Tiny ridge keeps
	// redundant multiplier columns well posed; the solution is only used for the
	// zero-budget stationary check and initialization.
	static bool SolveLeastSquares(const std::vector<double>& M, int rows, int cols,
	                              const std::vector<double>& rhs, std::vector<double>& x)
	{
		if (cols == 0) { x.clear(); return true; }
		std::vector<double> N(cols * cols, 0.0);
		std::vector<double> y(cols, 0.0);
		for (int i = 0; i < rows; ++i)
		{
			for (int j = 0; j < cols; ++j)
			{
				double mij = M[i * cols + j];
				y[j] += mij * rhs[i];
				for (int k = 0; k < cols; ++k)
					N[j * cols + k] += mij * M[i * cols + k];
			}
		}
		double trace = 0.0;
		for (int j = 0; j < cols; ++j) trace += N[j * cols + j];
		double ridge = 1e-12 * std::max(1.0, trace / static_cast<double>(cols));
		for (int j = 0; j < cols; ++j) N[j * cols + j] += ridge;
		return SolveSquare(N, y, x);
	}

	static double InfNorm(const std::vector<double>& v)
	{
		double m = 0.0;
		for (double x : v) m = std::max(m, std::fabs(x));
		return m;
	}

	// Dense LU solve with partial pivoting for a square row-major matrix.
	static bool SolveLU(std::vector<double> A, std::vector<double> b, std::vector<double>& x)
	{
		int n = static_cast<int>(b.size());
		if (n == 0) { x.clear(); return true; }
		double scale = 0.0;
		for (double v : A) scale = std::max(scale, std::fabs(v));
		double pivotTol = 1e-14 * std::max(1.0, scale);

		for (int k = 0; k < n; ++k)
		{
			int p = k;
			double best = std::fabs(A[static_cast<size_t>(k) * n + k]);
			for (int i = k + 1; i < n; ++i)
			{
				double v = std::fabs(A[static_cast<size_t>(i) * n + k]);
				if (v > best) { best = v; p = i; }
			}
			if (best < pivotTol)
				return false;
			if (p != k)
			{
				for (int j = 0; j < n; ++j)
					std::swap(A[static_cast<size_t>(k) * n + j], A[static_cast<size_t>(p) * n + j]);
				std::swap(b[k], b[p]);
			}
			double diag = A[static_cast<size_t>(k) * n + k];
			for (int i = k + 1; i < n; ++i)
			{
				double f = A[static_cast<size_t>(i) * n + k] / diag;
				A[static_cast<size_t>(i) * n + k] = 0.0;
				for (int j = k + 1; j < n; ++j)
					A[static_cast<size_t>(i) * n + j] -= f * A[static_cast<size_t>(k) * n + j];
				b[i] -= f * b[k];
			}
		}
		x.assign(n, 0.0);
		for (int i = n - 1; i >= 0; --i)
		{
			double s = b[i];
			for (int j = i + 1; j < n; ++j)
				s -= A[static_cast<size_t>(i) * n + j] * x[j];
			x[i] = s / A[static_cast<size_t>(i) * n + i];
		}
		return true;
	}

	// ---------------------------------------------------------------------------
	// Prepared problem: validated configuration + sampled base pose + tree
	// ---------------------------------------------------------------------------

	struct BalanceProblem
	{
		const BalanceConfig& cfg;
		const SkeletalModel& model;

		int nBones = 0;
		int nJ = 0, nM = 0, nC = 0;
		int nz = 0, ne = 0, ng = 0;

		std::vector<int> parent;   // parent bone index per bone, -1 for root
		std::vector<int> order;     // preorder traversal, parents before children

		std::vector<glm::dvec3> baseT;
		std::vector<glm::dquat> baseQ;

		glm::dmat4 globalInverse{ 1.0 };
		double totalMass = 0.0;
		float sampledTime = 0.0f;

		// FK work arrays
		std::vector<glm::dmat4> G;
		std::vector<glm::dvec3> massWorld;
		std::vector<glm::dvec3> contactWorld;
		glm::dvec3 com{ 0.0 };

		explicit BalanceProblem(const BalanceConfig& c, const SkeletalModel& m)
			: cfg(c), model(m) {}

		int ThetaIndex(int j) const { return j; }
		int ForceBase(int j) const { return nJ + 3 * j; }
		int HPosBase() const { return 0; }
		int HForceBase() const { return 3 * nC; }
		int HMomentBase() const { return 3 * nC + 3; }
		int GBoundBase(int i) const { return 2 * i; }
		int GContactBase(int j) const { return 2 * nJ + 5 * j; }

		// Real double FK under the corrected local rotations. Mirrors the production
		// hierarchy order and composition; OffsetMatrix is intentionally excluded here
		// (constraint space is the node hierarchy + objectToWorld).
		void EvalFK(const std::vector<double>& z)
		{
			G.assign(nBones, glm::dmat4(1.0));
			std::vector<glm::dquat> qLocal = baseQ;

			for (int j = 0; j < nJ; ++j)
			{
				unsigned b = cfg.joints[j].bone;
				qLocal[b] = baseQ[b] * QuatExpAxis(cfg.joints[j].axis, z[ThetaIndex(j)]);
			}

			for (size_t oi = 0; oi < order.size(); ++oi)
			{
				int i = order[oi];
				glm::dmat4 local = glm::translate(baseT[i]) * glm::toMat4(qLocal[i]);
				if (parent[i] < 0)
					G[i] = local;
				else
					G[i] = G[parent[i]] * local;
			}

			massWorld.resize(nM);
			for (int k = 0; k < nM; ++k)
			{
				const BalanceMass& ms = cfg.masses[k];
				glm::dmat4 W = cfg.objectToWorld * globalInverse * G[ms.bone];
				glm::dvec4 wp = W * glm::dvec4(ms.local, 1.0);
				massWorld[k] = glm::dvec3(wp) / wp.w;
			}

			contactWorld.resize(nC);
			for (int j = 0; j < nC; ++j)
			{
				const BalanceContact& ct = cfg.contacts[j];
				glm::dmat4 W = cfg.objectToWorld * globalInverse * G[ct.bone];
				glm::dvec4 wp = W * glm::dvec4(ct.local, 1.0);
				contactWorld[j] = glm::dvec3(wp) / wp.w;
			}

			com = glm::dvec3(0.0);
			for (int k = 0; k < nM; ++k)
				com += cfg.masses[k].mass * massWorld[k];
			com /= totalMass;
		}

		void EvalHG(const std::vector<double>& z, std::vector<double>& h, std::vector<double>& g)
		{
			EvalFK(z);

			h.assign(ne, 0.0);
			g.assign(ng, 0.0);

			// Equalities, exact order: contact positions, total force, total moment.
			for (int j = 0; j < nC; ++j)
			{
				const BalanceContact& ct = cfg.contacts[j];
				glm::dvec3 d = contactWorld[j] - ct.anchor;
				h[HPosBase() + 3 * j + 0] = d.x;
				h[HPosBase() + 3 * j + 1] = d.y;
				h[HPosBase() + 3 * j + 2] = d.z;
			}

			glm::dvec3 forceSum(0.0);
			for (int j = 0; j < nC; ++j)
			{
				int fb = ForceBase(j);
				forceSum += glm::dvec3(z[fb + 0], z[fb + 1], z[fb + 2]);
			}
			glm::dvec3 forceEq = forceSum + totalMass * cfg.gravity;
			h[HForceBase() + 0] = forceEq.x;
			h[HForceBase() + 1] = forceEq.y;
			h[HForceBase() + 2] = forceEq.z;

			glm::dvec3 moment(0.0);
			for (int j = 0; j < nC; ++j)
			{
				const BalanceContact& ct = cfg.contacts[j];
				int fb = ForceBase(j);
				glm::dvec3 f(z[fb + 0], z[fb + 1], z[fb + 2]);
				moment += glm::cross(ct.anchor, f);
			}
			for (int k = 0; k < nM; ++k)
			{
				const BalanceMass& ms = cfg.masses[k];
				moment += glm::cross(massWorld[k], ms.mass * cfg.gravity);
			}
			h[HMomentBase() + 0] = moment.x;
			h[HMomentBase() + 1] = moment.y;
			h[HMomentBase() + 2] = moment.z;

			// Inequalities, exact order: joint bounds then per-contact pyramid.
			for (int i = 0; i < nJ; ++i)
			{
				const BalanceJoint& jt = cfg.joints[i];
				double th = z[ThetaIndex(i)];
				g[GBoundBase(i) + 0] = th - jt.lower;
				g[GBoundBase(i) + 1] = jt.upper - th;
			}
			for (int j = 0; j < nC; ++j)
			{
				const BalanceContact& ct = cfg.contacts[j];
				int fb = ForceBase(j);
				glm::dvec3 f(z[fb + 0], z[fb + 1], z[fb + 2]);
				double fn = glm::dot(ct.normal, f);
				double fu = glm::dot(ct.tangentU, f);
				double fv = glm::dot(ct.tangentV, f);
				int gb = GContactBase(j);
				g[gb + 0] = fn;
				g[gb + 1] = ct.friction * fn - fu;
				g[gb + 2] = ct.friction * fn + fu;
				g[gb + 3] = ct.friction * fn - fv;
				g[gb + 4] = ct.friction * fn + fv;
			}
		}

		double Objective(const std::vector<double>& z) const
		{
			double f = 0.0;
			for (int j = 0; j < nJ; ++j)
			{
				double th = z[ThetaIndex(j)];
				f += cfg.joints[j].stiffness * th * th;
			}
			for (int j = 0; j < nC; ++j)
			{
				int fb = ForceBase(j);
				for (int q = 0; q < 3; ++q)
					f += cfg.forceWeight * z[fb + q] * z[fb + q];
			}
			return f;
		}

		void GradF(const std::vector<double>& z, std::vector<double>& grad) const
		{
			grad.assign(nz, 0.0);
			for (int j = 0; j < nJ; ++j)
				grad[ThetaIndex(j)] = 2.0 * cfg.joints[j].stiffness * z[ThetaIndex(j)];
			for (int j = 0; j < nC; ++j)
			{
				int fb = ForceBase(j);
				for (int q = 0; q < 3; ++q)
					grad[fb + q] = 2.0 * cfg.forceWeight * z[fb + q];
			}
		}

		// Dense Jacobians Jh (ne*nz) and Jg (ng*nz), row major. Inequality rows are
		// linear and filled analytically; the theta columns of h come from central
		// differences of the real FK (the f columns are analytic).
		void Jacobians(const std::vector<double>& z, std::vector<double>& Jh, std::vector<double>& Jg)
		{
			Jh.assign(ne * nz, 0.0);
			Jg.assign(ng * nz, 0.0);

			for (int i = 0; i < nJ; ++i)
			{
				Jg[GBoundBase(i) * nz + ThetaIndex(i)] = 1.0;
				Jg[(GBoundBase(i) + 1) * nz + ThetaIndex(i)] = -1.0;
			}

			for (int j = 0; j < nC; ++j)
			{
				const BalanceContact& ct = cfg.contacts[j];
				int fb = ForceBase(j);
				int gb = GContactBase(j);
				glm::dvec3 d1 = ct.friction * ct.normal - ct.tangentU;
				glm::dvec3 d2 = ct.friction * ct.normal + ct.tangentU;
				glm::dvec3 d3 = ct.friction * ct.normal - ct.tangentV;
				glm::dvec3 d4 = ct.friction * ct.normal + ct.tangentV;
				const glm::dvec3* gd[5] = { &ct.normal, &d1, &d2, &d3, &d4 };
				for (int r = 0; r < 5; ++r)
					for (int q = 0; q < 3; ++q)
						Jg[(gb + r) * nz + fb + q] = (*gd[r])[q];

				int hf = HForceBase();
				for (int r = 0; r < 3; ++r)
					for (int q = 0; q < 3; ++q)
						Jh[(hf + r) * nz + fb + q] = (r == q ? 1.0 : 0.0);

				int hm = HMomentBase();
				const glm::dvec3& a = ct.anchor;
				Jh[(hm + 0) * nz + fb + 1] = -a.z;
				Jh[(hm + 0) * nz + fb + 2] = a.y;
				Jh[(hm + 1) * nz + fb + 0] = a.z;
				Jh[(hm + 1) * nz + fb + 2] = -a.x;
				Jh[(hm + 2) * nz + fb + 0] = -a.y;
				Jh[(hm + 2) * nz + fb + 1] = a.x;
			}

			const double eps = 1e-5;
			for (int i = 0; i < nJ; ++i)
			{
				std::vector<double> zp = z, zm = z;
				zp[ThetaIndex(i)] += eps;
				zm[ThetaIndex(i)] -= eps;
				std::vector<double> hp, gp, hm, gm;
				EvalHG(zp, hp, gp);
				EvalHG(zm, hm, gm);
				for (int r = 0; r < ne; ++r)
					Jh[r * nz + ThetaIndex(i)] = (hp[r] - hm[r]) / (2.0 * eps);
			}
		}

		// Stationarity residual of L = F + lambda.h - mu.g.
		double StationarityInf(const std::vector<double>& z,
		                       const std::vector<double>& lam,
		                       const std::vector<double>& mu,
		                       const std::vector<double>& Jh,
		                       const std::vector<double>& Jg) const
		{
			std::vector<double> grad;
			GradF(z, grad);
			double m = 0.0;
			for (int r = 0; r < nz; ++r)
			{
				double v = grad[r];
				for (int a = 0; a < ne; ++a)
					v += Jh[a * nz + r] * lam[a];
				for (int i = 0; i < ng; ++i)
					v -= Jg[i * nz + r] * mu[i];
				m = std::max(m, std::fabs(v));
			}
			return m;
		}
	};

	// ---------------------------------------------------------------------------
	// Validation + sampling preparation
	// ---------------------------------------------------------------------------

	static bool ValidateAndPrepare(SkeletalModel& model, double seconds, const BalanceConfig& cfg,
	                               BalanceProblem& P, std::string& reason)
	{
		auto fail = [&](const char* why) { reason = why; return false; };

		if (!IsFiniteDouble(seconds) || seconds < 0.0 || seconds > 30.0)
			return fail("seconds out of range");
		if (!IsFiniteDouble(cfg.tolerance) || cfg.tolerance <= 0.0)
			return fail("bad tolerance");
		if (!IsFiniteDouble(cfg.forceWeight) || cfg.forceWeight <= 0.0)
			return fail("bad forceWeight");
		if (!IsFiniteVec3(cfg.gravity) || glm::dot(cfg.gravity, cfg.gravity) <= 0.0)
			return fail("bad gravity");
		if (!IsRigidFinite(cfg.objectToWorld, 1e-6))
			return fail("objectToWorld not rigid");

		if (cfg.joints.size() > 16 || cfg.masses.size() > 32 || cfg.contacts.size() > 8)
			return fail("counts exceed limits");
		if (cfg.masses.empty() || cfg.contacts.empty())
			return fail("need at least one mass and contact");

		const sSkeleton& sk = model.GetSkeleton();
		int nB = static_cast<int>(sk.Bones.size());
		if (nB == 0) return fail("empty skeleton");
		P.nBones = nB;

		// Single mesh scope: the production skinning path is exercised on exactly one.
		if (model.GetNumMeshes() != 1)
			return fail("single mesh required");
		const sAnimatedMesh& mesh = model.GetMesh(0);
		if (mesh.NumVertices == 0 || !mesh.pVertices || !mesh.pNormals ||
			!mesh.pTransformedVertices || !mesh.pTransformedNormals)
			return fail("mesh buffers invalid");
		if (mesh.NumIndices > 0 && !mesh.pIndices)
			return fail("index buffer invalid");

		// Unique bone names.
		std::vector<std::string> boneNames;
		boneNames.reserve(nB);
		for (int i = 0; i < nB; ++i)
		{
			const std::string& nm = sk.Bones[i].Name;
			if (nm.empty()) return fail("empty bone name");
			if (std::find(boneNames.begin(), boneNames.end(), nm) != boneNames.end())
				return fail("duplicate bone name");
			boneNames.push_back(nm);
		}

		// Tree topology from bone0 root via children indices (order arbitrary).
		P.parent.assign(nB, -1);
		std::vector<int> parentCount(nB, 0);
		for (int i = 0; i < nB; ++i)
		{
			const sBone& b = sk.Bones[i];
			for (unsigned c = 0; c < b.NumChildren; ++c)
			{
				unsigned ci = b.pChildren ? b.pChildren[c] : 0u;
				if (!b.pChildren || ci >= static_cast<unsigned>(nB))
					return fail("bad child index");
				parentCount[ci]++;
				if (parentCount[ci] > 1) return fail("bone has multiple parents");
				P.parent[ci] = i;
			}
		}
		if (parentCount[0] != 0) return fail("bone0 is not the unique root");
		for (int i = 1; i < nB; ++i)
			if (parentCount[i] != 1) return fail("unreachable/non-tree bone");

		// Iterative preorder traversal with cycle guard.
		P.order.clear();
		std::vector<int> stack;
		std::vector<unsigned char> seen(nB, 0);
		stack.push_back(0);
		while (!stack.empty())
		{
			int i = stack.back();
			stack.pop_back();
			if (seen[i]) return fail("cycle in skeleton");
			seen[i] = 1;
			P.order.push_back(i);
			const sBone& b = sk.Bones[i];
			// Push in reverse so child order follows the array; order itself is irrelevant.
			for (int c = static_cast<int>(b.NumChildren) - 1; c >= 0; --c)
				stack.push_back(static_cast<int>(b.pChildren[c]));
		}
		if (static_cast<int>(P.order.size()) != nB)
			return fail("skeleton not fully reachable");

		// Rigid finite bind / node / inverse matrices, no scale.
		glm::dmat4 gi(model.GetGlobalInverseTransform());
		if (!IsRigidFinite(gi, 1e-4)) return fail("globalInverse not rigid");
		P.globalInverse = gi;
		for (int i = 0; i < nB; ++i)
		{
			if (!IsRigidFinite(glm::dmat4(sk.Bones[i].NodeTransform), 1e-4))
				return fail("NodeTransform not rigid");
			if (!IsRigidFinite(glm::dmat4(sk.Bones[i].OffsetMatrix), 1e-4))
				return fail("OffsetMatrix not rigid");
			if (!std::isfinite(sk.Bones[i].FinalTransformation[0][0]))
				return fail("FinalTransformation not finite");
		}

		// Animation validity.
		const sAnimation& anim = model.GetAnimation();
		if (!IsFiniteDouble(anim.TicksPerSecond) || anim.TicksPerSecond <= 0.0f)
			return fail("bad TicksPerSecond");
		if (!IsFiniteDouble(anim.Duration) || anim.Duration <= 0.0f)
			return fail("bad Duration");
		std::vector<std::string> animNames;
		for (size_t a = 0; a < anim.NodeAnimations.size(); ++a)
		{
			const sNodeAnimation& na = anim.NodeAnimations[a];
			if (na.Name.empty()) return fail("empty channel name");
			if (std::find(animNames.begin(), animNames.end(), na.Name) != animNames.end())
				return fail("duplicate channel name");
			animNames.push_back(na.Name);

			auto checkTimes = [&](const auto& keys) -> bool {
				if (keys.empty()) return false;
				for (size_t k = 0; k < keys.size(); ++k)
					if (!std::isfinite(keys[k].Time)) return false;
				if (keys.size() == 1)
					return std::fabs(keys[0].Time) <= 1e-6f;
				if (std::fabs(keys[0].Time) > 1e-5f) return false;
				for (size_t k = 1; k < keys.size(); ++k)
					if (!(keys[k].Time > keys[k - 1].Time)) return false;
				return std::fabs(keys.back().Time - anim.Duration) <= 1e-4f * std::max(1.0f, anim.Duration);
			};
			if (!checkTimes(na.PositionKeys)) return fail("bad position keys");
			if (!checkTimes(na.RotationKeys)) return fail("bad rotation keys");
			for (const auto& k : na.PositionKeys)
				if (!std::isfinite(k.Value.x) || !std::isfinite(k.Value.y) || !std::isfinite(k.Value.z))
					return fail("bad position key value");
			for (const auto& k : na.RotationKeys)
			{
				glm::quat q = k.Value;
				if (!std::isfinite(q.w) || !std::isfinite(q.x) || !std::isfinite(q.y) || !std::isfinite(q.z))
					return fail("bad rotation key");
				if (std::fabs(glm::length(q) - 1.0f) > 1e-4f) return fail("non-unit animation quaternion");
			}
		}

		// Skin weights: finite non-negative, valid vertices, sum to one per vertex.
		std::vector<double> weightSum(mesh.NumVertices, 0.0);
		for (int bi = 0; bi < nB; ++bi)
		{
			const sBone& b = sk.Bones[bi];
			if (b.NumWeights > 0 && !b.pWeights) return fail("weight pointer missing");
			for (unsigned w = 0; w < b.NumWeights; ++w)
			{
				const sWeight& wt = b.pWeights[w];
				if (wt.VertexID >= mesh.NumVertices) return fail("weight vertex out of range");
				if (!std::isfinite(wt.Weight) || wt.Weight < 0.0f) return fail("bad weight");
				weightSum[wt.VertexID] += static_cast<double>(wt.Weight);
			}
		}
		for (unsigned v = 0; v < mesh.NumVertices; ++v)
			if (std::fabs(weightSum[v] - 1.0) > 1e-3) return fail("skin weights do not sum to one");

		// Configuration bounds / references / basis.
		P.nJ = static_cast<int>(cfg.joints.size());
		P.nM = static_cast<int>(cfg.masses.size());
		P.nC = static_cast<int>(cfg.contacts.size());
		P.nz = P.nJ + 3 * P.nC;
		P.ne = 3 * P.nC + 6;
		P.ng = 2 * P.nJ + 5 * P.nC;

		std::vector<unsigned> jointBones;
		for (int j = 0; j < P.nJ; ++j)
		{
			const BalanceJoint& jt = cfg.joints[j];
			if (jt.bone >= static_cast<unsigned>(nB)) return fail("joint bone out of range");
			if (std::find(jointBones.begin(), jointBones.end(), jt.bone) != jointBones.end())
				return fail("duplicate joint bone");
			jointBones.push_back(jt.bone);
			if (!IsFiniteVec3(jt.axis) || std::fabs(glm::length(jt.axis) - 1.0) > 1e-7)
				return fail("joint axis not unit");
			if (!IsFiniteDouble(jt.lower) || !IsFiniteDouble(jt.upper)) return fail("bad limits");
			if (jt.lower > 0.0 || jt.upper < 0.0 || jt.lower >= jt.upper)
				return fail("limits must contain zero with lower<upper");
			if (!IsFiniteDouble(jt.stiffness) || jt.stiffness <= 0.0) return fail("bad stiffness");
		}
		for (int k = 0; k < P.nM; ++k)
		{
			const BalanceMass& ms = cfg.masses[k];
			if (ms.bone >= static_cast<unsigned>(nB)) return fail("mass bone out of range");
			if (!IsFiniteVec3(ms.local)) return fail("bad mass local");
			if (!IsFiniteDouble(ms.mass) || ms.mass <= 0.0) return fail("bad mass");
			P.totalMass += ms.mass;
		}
		for (int j = 0; j < P.nC; ++j)
		{
			const BalanceContact& ct = cfg.contacts[j];
			if (ct.bone >= static_cast<unsigned>(nB)) return fail("contact bone out of range");
			if (!IsFiniteVec3(ct.local) || !IsFiniteVec3(ct.anchor) ||
				!IsFiniteVec3(ct.normal) || !IsFiniteVec3(ct.tangentU) || !IsFiniteVec3(ct.tangentV))
				return fail("bad contact vectors");
			if (!IsFiniteDouble(ct.friction) || ct.friction <= 0.0) return fail("bad friction");
			auto unitOk = [](const glm::dvec3& v) { return std::fabs(glm::length(v) - 1.0) <= 1e-6; };
			if (!unitOk(ct.normal) || !unitOk(ct.tangentU) || !unitOk(ct.tangentV))
				return fail("contact basis not unit");
			if (std::fabs(glm::dot(ct.normal, ct.tangentU)) > 1e-6 ||
				std::fabs(glm::dot(ct.normal, ct.tangentV)) > 1e-6 ||
				std::fabs(glm::dot(ct.tangentU, ct.tangentV)) > 1e-6)
				return fail("contact basis not orthonormal");
			if (glm::length(glm::cross(ct.tangentU, ct.tangentV) - ct.normal) > 1e-6)
				return fail("tangent cross product does not match normal");
		}

		// Absolute-time sampling exactly as the contract specifies, then sample the base
		// local TR through the shared production interpolation helpers at the same float
		// time the commit pass will use.
		double tTicks = std::fmod(seconds * static_cast<double>(anim.TicksPerSecond),
		                          static_cast<double>(anim.Duration));
		if (!std::isfinite(tTicks) || tTicks < 0.0) tTicks = 0.0;
		P.sampledTime = static_cast<float>(tTicks);

		P.baseT.resize(nB);
		P.baseQ.resize(nB);
		for (int i = 0; i < nB; ++i)
		{
			const sBone& b = sk.Bones[i];
			const sNodeAnimation* na = FindNodeAnim(anim, b.Name);
			if (na && !na->PositionKeys.empty())
			{
				glm::vec3 t = NodeAnimation_FindInterpolatedPosition(*na, P.sampledTime);
				P.baseT[i] = glm::dvec3(t.x, t.y, t.z);
			}
			else
			{
				P.baseT[i] = glm::dvec3(b.NodeTransform[3][0], b.NodeTransform[3][1], b.NodeTransform[3][2]);
			}
			if (na && !na->RotationKeys.empty())
			{
				glm::quat q = NodeAnimation_FindInterpolatedRotation(*na, P.sampledTime);
				P.baseQ[i] = glm::dquat(q.w, q.x, q.y, q.z);
			}
			else
			{
				glm::quat q = glm::quat_cast(b.NodeTransform);
				P.baseQ[i] = glm::dquat(q.w, q.x, q.y, q.z);
			}
		}
		return true;
	}

	// ---------------------------------------------------------------------------
	// KKT solver: primal-dual interior continuation + active-set KKT polish
	// ---------------------------------------------------------------------------

	struct SolveOutput
	{
		bool converged = false;
		std::vector<double> z;
		std::vector<double> lambda;
		std::vector<double> mu;
		double eqInf = 0.0;
		double violInf = 0.0;
		double statInf = 0.0;
		double compInf = 0.0;
		double objective = 0.0;
		unsigned long long iterations = 0;
	};

	static void ContractResiduals(BalanceProblem& P, const std::vector<double>& z,
	                             const std::vector<double>& lam, const std::vector<double>& mu,
	                             double& eqInf, double& violInf, double& statInf, double& compInf)
	{
		std::vector<double> h, g, Jh, Jg;
		P.EvalHG(z, h, g);
		P.Jacobians(z, Jh, Jg);
		eqInf = InfNorm(h);
		violInf = 0.0;
		for (double gi : g) violInf = std::max(violInf, std::max(0.0, -gi));
		statInf = P.StationarityInf(z, lam, mu, Jh, Jg);
		compInf = 0.0;
		for (int i = 0; i < P.ng; ++i) compInf = std::max(compInf, std::fabs(mu[i] * g[i]));
	}

	// Multipliers for a fixed z and active set via ridge least squares.
	static void MultipliersLS(BalanceProblem& P, const std::vector<double>& z,
	                          const std::vector<int>& active,
	                          std::vector<double>& lam, std::vector<double>& mu,
	                          double& statInf)
	{
		std::vector<double> h, g, Jh, Jg;
		P.EvalHG(z, h, g);
		P.Jacobians(z, Jh, Jg);
		std::vector<double> grad;
		P.GradF(z, grad);

		int m = P.ne + static_cast<int>(active.size());
		std::vector<double> M(static_cast<size_t>(P.nz) * m, 0.0);
		std::vector<double> rhs(P.nz, 0.0);
		for (int r = 0; r < P.nz; ++r) rhs[r] = -grad[r];
		for (int a = 0; a < P.ne; ++a)
			for (int r = 0; r < P.nz; ++r)
				M[static_cast<size_t>(r) * m + a] = Jh[a * P.nz + r];
		for (int k = 0; k < static_cast<int>(active.size()); ++k)
		{
			int gi = active[k];
			for (int r = 0; r < P.nz; ++r)
				M[static_cast<size_t>(r) * m + P.ne + k] = -Jg[gi * P.nz + r];
		}
		std::vector<double> x;
		bool ok = SolveLeastSquares(M, P.nz, m, rhs, x);
		lam.assign(P.ne, 0.0);
		mu.assign(P.ng, 0.0);
		if (ok)
		{
			for (int a = 0; a < P.ne; ++a) lam[a] = x[a];
			for (int k = 0; k < static_cast<int>(active.size()); ++k)
				mu[active[k]] = x[P.ne + k];
		}
		statInf = P.StationarityInf(z, lam, mu, Jh, Jg);
	}

	static SolveOutput SolveBalance(BalanceProblem& P, unsigned int budgetU)
	{
		SolveOutput out;
		unsigned long long budget = budgetU;
		const double tol = P.cfg.tolerance;
		out.z.assign(P.nz, 0.0);

		// Initial force guess: least-squares solve of the linear force + moment balance at
		// the theta=0 pose (minimum-norm-ish via the ridge normal equations).
		P.EvalFK(out.z);
		glm::dvec3 fTot = -P.totalMass * P.cfg.gravity;
		glm::dvec3 momTarget(0.0);
		for (int k = 0; k < P.nM; ++k)
			momTarget -= glm::cross(P.massWorld[k], P.cfg.masses[k].mass * P.cfg.gravity);

		const int nf = 3 * P.nC;
		std::vector<double> A(static_cast<size_t>(6) * nf, 0.0);
		std::vector<double> b(6, 0.0);
		b[0] = fTot.x; b[1] = fTot.y; b[2] = fTot.z;
		b[3] = momTarget.x; b[4] = momTarget.y; b[5] = momTarget.z;
		for (int j = 0; j < P.nC; ++j)
		{
			const glm::dvec3& a = P.cfg.contacts[j].anchor;
			int fb = 3 * j;
			A[0 * nf + fb + 0] = 1.0;
			A[1 * nf + fb + 1] = 1.0;
			A[2 * nf + fb + 2] = 1.0;
			A[3 * nf + fb + 1] = -a.z;
			A[3 * nf + fb + 2] = a.y;
			A[4 * nf + fb + 0] = a.z;
			A[4 * nf + fb + 2] = -a.x;
			A[5 * nf + fb + 0] = -a.y;
			A[5 * nf + fb + 1] = a.x;
		}
		std::vector<double> fLS;
		bool lsInitOk = SolveLeastSquares(A, 6, nf, b, fLS);
		if (lsInitOk && static_cast<int>(fLS.size()) == nf)
		{
			bool finite = true;
			for (double v : fLS) if (!std::isfinite(v)) finite = false;
			if (finite)
				for (int j = 0; j < P.nC; ++j)
					for (int q = 0; q < 3; ++q)
						out.z[P.ForceBase(j) + q] = fLS[3 * j + q];
			else
				lsInitOk = false;
		}
		if (!lsInitOk)
		{
			for (int j = 0; j < P.nC; ++j)
			{
				const BalanceContact& ct = P.cfg.contacts[j];
				double fn0 = std::max(1e-6, glm::dot(ct.normal, fTot));
				int fb = P.ForceBase(j);
				out.z[fb + 0] = fn0 * ct.normal.x;
				out.z[fb + 1] = fn0 * ct.normal.y;
				out.z[fb + 2] = fn0 * ct.normal.z;
			}
		}

		std::vector<double> h0, g0;
		P.EvalHG(out.z, h0, g0);

		// Zero-iteration stationary check (also serves the maxIterations==0 path).
		std::vector<int> active0;
		for (int i = 0; i < P.ng; ++i)
			if (g0[i] <= 1e-7) active0.push_back(i);
		std::vector<double> lam0, mu0;
		double stat0 = 0.0;
		MultipliersLS(P, out.z, active0, lam0, mu0, stat0);
		double eq0 = InfNorm(h0);
		double viol0 = 0.0;
		for (double gi : g0) viol0 = std::max(viol0, std::max(0.0, -gi));
		double comp0 = 0.0;
		for (int i = 0; i < P.ng; ++i) comp0 = std::max(comp0, std::fabs(mu0[i] * g0[i]));
		if (std::isfinite(eq0) && std::isfinite(viol0) && std::isfinite(stat0) && std::isfinite(comp0) &&
			eq0 <= tol && viol0 <= tol && stat0 <= tol && comp0 <= tol)
		{
			out.converged = true;
			out.z = out.z;
			out.lambda = std::move(lam0);
			out.mu = std::move(mu0);
			out.eqInf = eq0; out.violInf = viol0; out.statInf = stat0; out.compInf = comp0;
			out.objective = P.Objective(out.z);
			out.iterations = 0;
			return out;
		}

		if (budget == 0)
			return out; // not converged, zero budget: caller reports failure

		// -----------------------------------------------------------------------
		// Augmented Lagrangian for L = F + lambda.h - mu.g (g >= 0).
		// Inner iterations are primal-only damped Newton on the smooth AL objective
		// (the objective Hessian approximation stays positive definite because the
		// convex objective Hessian Hobj is diagonal positive). Multipliers and the
		// penalty are updated between outer iterations, so redundant equality rows
		// never create singular coupled multiplier systems.
		// -----------------------------------------------------------------------
		std::vector<double> z = out.z;
		std::vector<double> lam(P.ne, 0.0);
		std::vector<double> mu(P.ng, 0.0);
		double rho = 10.0;
		unsigned long long it = 0;

		auto AugValue = [&](const std::vector<double>& zz) -> double
		{
			std::vector<double> hh, gg;
			P.EvalHG(zz, hh, gg);
			double v = P.Objective(zz);
			for (int a = 0; a < P.ne; ++a)
				v += lam[a] * hh[a] + 0.5 * rho * hh[a] * hh[a];
			for (int i = 0; i < P.ng; ++i)
			{
				double q = std::max(0.0, mu[i] - rho * gg[i]);
				v += q * q / (2.0 * rho) - mu[i] * mu[i] / (2.0 * rho);
			}
			return v;
		};

		for (int outer = 0; outer < 80 && it < budget; ++outer)
		{
			for (int inner = 0; inner < 12 && it < budget; ++inner)
			{
				std::vector<double> h, g, Jh, Jg;
				P.EvalHG(z, h, g);
				P.Jacobians(z, Jh, Jg);
				std::vector<double> grad;
				P.GradF(z, grad);

				std::vector<double> q(P.ng, 0.0);
				for (int i = 0; i < P.ng; ++i)
					q[i] = std::max(0.0, mu[i] - rho * g[i]);

				std::vector<double> GA(P.nz, 0.0);
				for (int r = 0; r < P.nz; ++r) GA[r] = grad[r];
				for (int a = 0; a < P.ne; ++a)
				{
					double la = lam[a] + rho * h[a];
					for (int r = 0; r < P.nz; ++r)
						GA[r] += Jh[a * P.nz + r] * la;
				}
				for (int i = 0; i < P.ng; ++i)
				{
					if (q[i] <= 0.0) continue;
					for (int r = 0; r < P.nz; ++r)
						GA[r] -= Jg[i * P.nz + r] * q[i];
				}
				double gN = InfNorm(GA);
				if (gN < 1e-10) break;

				// Gauss-Newton Hessian approximation of the AL objective.
				std::vector<double> H(static_cast<size_t>(P.nz) * P.nz, 0.0);
				for (int r = 0; r < P.nz; ++r)
					H[static_cast<size_t>(r) * P.nz + r] +=
						2.0 * (r < P.nJ ? P.cfg.joints[r].stiffness : P.cfg.forceWeight);
				for (int a = 0; a < P.ne; ++a)
					for (int r = 0; r < P.nz; ++r)
					{
						double jr = Jh[a * P.nz + r];
						for (int s = 0; s < P.nz; ++s)
							H[static_cast<size_t>(r) * P.nz + s] += rho * jr * Jh[a * P.nz + s];
					}
				for (int i = 0; i < P.ng; ++i)
				{
					if (q[i] <= 0.0) continue;
					for (int r = 0; r < P.nz; ++r)
					{
						double jr = Jg[i * P.nz + r];
						for (int s = 0; s < P.nz; ++s)
							H[static_cast<size_t>(r) * P.nz + s] += rho * jr * Jg[i * P.nz + s];
					}
				}
				double hScale = 0.0;
				for (double hv : H) hScale = std::max(hScale, std::fabs(hv));
				for (int r = 0; r < P.nz; ++r)
					H[static_cast<size_t>(r) * P.nz + r] += 1e-12 * std::max(1.0, hScale);

				std::vector<double> y;
				if (!SolveLU(H, GA, y))
				{
					for (int r = 0; r < P.nz; ++r)
						H[static_cast<size_t>(r) * P.nz + r] += 1e-6 * std::max(1.0, hScale);
					if (!SolveLU(H, GA, y)) break;
				}
				std::vector<double> dz(P.nz);
				double dirDeriv = 0.0;
				for (int r = 0; r < P.nz; ++r)
				{
					dz[r] = -y[r];
					dirDeriv += GA[r] * dz[r];
				}
				if (!(dirDeriv < 0.0)) break;

				double fCur = AugValue(z);
				double alpha = 1.0;
				bool accepted = false;
				for (int bt = 0; bt < 18; ++bt)
				{
					std::vector<double> zT(P.nz);
					for (int r = 0; r < P.nz; ++r) zT[r] = z[r] + alpha * dz[r];
					double fT = AugValue(zT);
					if (std::isfinite(fT) && fT <= fCur + 1e-4 * alpha * dirDeriv + 1e-12)
					{
						z.swap(zT);
						accepted = true;
						break;
					}
					alpha *= 0.5;
				}
				++it;
				if (!accepted) break;
			}

			// Multiplier / penalty updates (the AL estimates of the KKT multipliers).
			std::vector<double> h, g;
			P.EvalHG(z, h, g);
			for (int a = 0; a < P.ne; ++a) lam[a] += rho * h[a];
			for (int i = 0; i < P.ng; ++i) mu[i] = std::max(0.0, mu[i] - rho * g[i]);

			double eqInf, violInf, statInf, compInf;
			ContractResiduals(P, z, lam, mu, eqInf, violInf, statInf, compInf);

			if (eqInf <= tol && violInf <= tol && statInf <= tol && compInf <= tol)
			{
				out.converged = true;
				out.z = z;
				out.lambda = lam;
				out.mu = mu;
				out.eqInf = eqInf; out.violInf = violInf;
				out.statInf = statInf; out.compInf = compInf;
				out.objective = P.Objective(z);
				out.iterations = static_cast<unsigned int>(std::min<unsigned long long>(it, 0xffffffffu));
				return out;
			}
			rho = std::min(rho * 3.0, 1e10);
		}

		out.z = z;
		out.lambda = lam;
		out.mu = mu;
		out.iterations = static_cast<unsigned int>(std::min<unsigned long long>(it, 0xffffffffu));
		ContractResiduals(P, out.z, out.lambda, out.mu, out.eqInf, out.violInf, out.statInf, out.compInf);
		out.objective = P.Objective(out.z);
		out.converged = std::isfinite(out.eqInf) && std::isfinite(out.violInf) &&
		                std::isfinite(out.statInf) && std::isfinite(out.compInf) &&
		                out.eqInf <= tol && out.violInf <= tol &&
		                out.statInf <= tol && out.compInf <= tol;
		return out;
	}

} // namespace BalanceImpl

// ---------------------------------------------------------------------------
// SkeletalModel::UpdateBalanced — validation, solve, atomic production commit
// ---------------------------------------------------------------------------

bool SkeletalModel::UpdateBalanced(double seconds, const BalanceConfig& a_Config, BalanceResult& a_Result)
{
	using namespace BalanceImpl;

	BalanceProblem problem(a_Config, *this);
	std::string reason;
	if (!ValidateAndPrepare(*this, seconds, a_Config, problem, reason))
		return false;

	SolveOutput sol = SolveBalance(problem, a_Config.maxIterations);
	if (!sol.converged)
		return false;

	// Snapshot the production outputs that the commit overwrites, for rollback if the
	// float-quantized report gate ever fails.
	const sAnimatedMesh& mesh0 = m_Meshes[0];
	const unsigned nv = mesh0.NumVertices;
	std::vector<glm::mat4x4> oldFinal(m_Skeleton.Bones.size());
	for (size_t i = 0; i < m_Skeleton.Bones.size(); ++i)
		oldFinal[i] = m_Skeleton.Bones[i].FinalTransformation;
	std::vector<glm::vec3> oldTV(nv), oldTN(nv);
	for (unsigned i = 0; i < nv; ++i)
	{
		oldTV[i] = mesh0.pTransformedVertices[i];
		oldTN[i] = mesh0.pTransformedNormals[i];
	}
	float oldTime = m_AnimationTime;

	// Build the per-bone float correction quaternions from the solved double angles.
	m_BalanceDelta.assign(m_Skeleton.Bones.size(), glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
	for (int j = 0; j < problem.nJ; ++j)
	{
		double th = sol.z[problem.ThetaIndex(j)];
		const glm::dvec3& ax = a_Config.joints[j].axis;
		glm::dquat dq = QuatExpAxis(ax, th);
		m_BalanceDelta[a_Config.joints[j].bone] = glm::quat(
			static_cast<float>(dq.w), static_cast<float>(dq.x),
			static_cast<float>(dq.y), static_cast<float>(dq.z));
	}
	m_ApplyBalanceDelta = true;
	m_AnimationTime = problem.sampledTime;

	// The single shared production player: sample -> FK -> FinalTransformation -> skin.
	ReadNodeHierarchy(problem.sampledTime, m_Animation, m_Skeleton, m_Skeleton.Bones[0], glm::mat4x4(1.0f));
	TransformVertices(m_Skeleton);

	m_ApplyBalanceDelta = false;
	m_BalanceDelta.clear();

	// Recompute the reported constraints/COM from the exact float globals the production
	// skinning consumed (quantization audit).
	BalanceResult out;
	out.angles = sol.z; // first nJ entries are theta in config order
	out.angles.resize(problem.nJ);
	out.forces.resize(problem.nC);
	for (int j = 0; j < problem.nC; ++j)
	{
		int fb = problem.ForceBase(j);
		out.forces[j] = glm::dvec3(sol.z[fb + 0], sol.z[fb + 1], sol.z[fb + 2]);
	}
	out.equalityMultipliers = sol.lambda;
	out.inequalityMultipliers = sol.mu;

	double eqQ = 0.0;
	glm::dvec3 comQ(0.0);
	double massSum = 0.0;
	for (int k = 0; k < problem.nM; ++k)
	{
		const BalanceMass& ms = a_Config.masses[k];
		glm::dmat4 Gf(m_LastNodeGlobal[ms.bone]);
		glm::dmat4 W = a_Config.objectToWorld * problem.globalInverse * Gf;
		glm::dvec4 wp = W * glm::dvec4(ms.local, 1.0);
		glm::dvec3 c = glm::dvec3(wp) / wp.w;
		comQ += ms.mass * c;
		massSum += ms.mass;
	}
	comQ /= massSum;
	out.worldCenterOfMass = comQ;

	for (int j = 0; j < problem.nC; ++j)
	{
		const BalanceContact& ct = a_Config.contacts[j];
		glm::dmat4 Gf(m_LastNodeGlobal[ct.bone]);
		glm::dmat4 W = a_Config.objectToWorld * problem.globalInverse * Gf;
		glm::dvec4 wp = W * glm::dvec4(ct.local, 1.0);
		glm::dvec3 p = glm::dvec3(wp) / wp.w;
		glm::dvec3 d = p - ct.anchor;
		eqQ = std::max(eqQ, std::max(std::fabs(d.x), std::max(std::fabs(d.y), std::fabs(d.z))));
	}
	// Force/moment equalities are linear in the solved forces and the quantized COM.
	glm::dvec3 forceSum(0.0);
	for (int j = 0; j < problem.nC; ++j) forceSum += out.forces[j];
	glm::dvec3 fe = forceSum + problem.totalMass * a_Config.gravity;
	eqQ = std::max(eqQ, InfNorm(std::vector<double>{ fe.x, fe.y, fe.z }));
	glm::dvec3 moment(0.0);
	for (int j = 0; j < problem.nC; ++j)
		moment += glm::cross(a_Config.contacts[j].anchor, out.forces[j]);
	for (int k = 0; k < problem.nM; ++k)
	{
		const BalanceMass& ms = a_Config.masses[k];
		// Quantized mass world position recomputed above is not retained per mass;
		// recompute here for the moment audit.
		glm::dmat4 Gf(m_LastNodeGlobal[ms.bone]);
		glm::dmat4 W = a_Config.objectToWorld * problem.globalInverse * Gf;
		glm::dvec4 wp = W * glm::dvec4(ms.local, 1.0);
		glm::dvec3 c = glm::dvec3(wp) / wp.w;
		moment += glm::cross(c, ms.mass * a_Config.gravity);
	}
	eqQ = std::max(eqQ, InfNorm(std::vector<double>{ moment.x, moment.y, moment.z }));

	out.equalityInf = eqQ;
	out.violationInf = sol.violInf;
	out.stationarityInf = sol.statInf;
	out.complementarityInf = sol.compInf;
	out.objective = sol.objective;
	out.iterations = static_cast<unsigned int>(std::min<unsigned long long>(sol.iterations, 0xffffffffu));

	bool reportOk = std::isfinite(out.equalityInf) && std::isfinite(out.violationInf) &&
	                std::isfinite(out.stationarityInf) && std::isfinite(out.complementarityInf) &&
	                out.equalityInf <= a_Config.tolerance && out.violationInf <= a_Config.tolerance &&
	                out.stationarityInf <= a_Config.tolerance && out.complementarityInf <= a_Config.tolerance;

	if (!reportOk)
	{
		// Roll the production outputs back so a failed call leaves the model untouched.
		m_AnimationTime = oldTime;
		for (size_t i = 0; i < m_Skeleton.Bones.size(); ++i)
			m_Skeleton.Bones[i].FinalTransformation = oldFinal[i];
		for (unsigned i = 0; i < nv; ++i)
		{
			mesh0.pTransformedVertices[i] = oldTV[i];
			mesh0.pTransformedNormals[i] = oldTN[i];
		}
		return false;
	}

	a_Result = std::move(out);
	return true;
}

} // namespace SA
