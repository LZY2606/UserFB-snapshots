// Multi-pose simplifier regression tests
// Registered through task_support/check.h; every case performs real TASK_CHECK calls.
#include "task_support/check.h"

#include "meshoptimizer.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <vector>

namespace
{

struct Grid
{
	unsigned int n;
	size_t vertex_count;
	std::vector<unsigned int> indices;

	explicit Grid(unsigned int size)
	    : n(size)
	    , vertex_count(size_t(size) * size)
	{
		for (unsigned int y = 0; y + 1 < n; ++y)
			for (unsigned int x = 0; x + 1 < n; ++x)
			{
				unsigned int a = y * n + x;
				unsigned int b = a + 1;
				unsigned int c = a + n;
				unsigned int d = c + 1;
				unsigned int tri[6] = {a, b, c, b, d, c};
				indices.insert(indices.end(), tri, tri + 6);
			}
	}
};

// flat height field; every triangle keeps the (a,b,c) winding so its normal z component stays positive
void makePose(std::vector<float>& out, const Grid& grid, unsigned int stride_floats, float (*height)(unsigned int, unsigned int, void*), void* user)
{
	out.assign(grid.vertex_count * stride_floats, 0.f);

	for (unsigned int y = 0; y < grid.n; ++y)
		for (unsigned int x = 0; x < grid.n; ++x)
		{
			float* v = &out[(size_t(y) * grid.n + x) * stride_floats];
			v[0] = float(x);
			v[1] = float(y);
			v[2] = height(x, y, user);
		}
}

float heightFlat(unsigned int, unsigned int, void*)
{
	return 0.f;
}

float heightBump(unsigned int x, unsigned int y, void* user)
{
	float scale = *static_cast<float*>(user);
	return ((x % 2) && (y % 2)) ? scale : 0.f;
}

// validates that the output stays a non-degenerate, consistently oriented triangle list in every pose
bool validateMesh(const std::vector<unsigned int>& indices, size_t count, const std::vector<std::vector<float> >& poses, const std::vector<size_t>& strides, size_t vertex_count)
{
	if (!(count > 0 && count % 3 == 0))
		return false;
	if (count > indices.size())
		return false;

	for (size_t i = 0; i < count; ++i)
		if (indices[i] >= vertex_count)
			return false;

	for (size_t t = 0; t < count; t += 3)
	{
		unsigned int a = indices[t + 0], b = indices[t + 1], c = indices[t + 2];
		if (a == b || a == c || b == c)
			return false;

		for (size_t k = 0; k < poses.size(); ++k)
		{
			size_t sf = strides[k] / sizeof(float);
			const float* pa = &poses[k][size_t(a) * sf];
			const float* pb = &poses[k][size_t(b) * sf];
			const float* pc = &poses[k][size_t(c) * sf];

			float ux = pb[0] - pa[0], uy = pb[1] - pa[1], uz = pb[2] - pa[2];
			float vx = pc[0] - pa[0], vy = pc[1] - pa[1], vz = pc[2] - pa[2];

			float nx = uy * vz - uz * vy;
			float ny = uz * vx - ux * vz;
			float nz = ux * vy - uy * vx;

			// non-degenerate in this pose, and still matching the original winding
			if (!(std::isfinite(nx) && std::isfinite(ny) && std::isfinite(nz)))
				return false;
			if (nx * nx + ny * ny + nz * nz <= 1e-12f)
				return false;
			if (nz <= 0.f)
				return false;
		}
	}

	return true;
}

bool validateRemap(const std::vector<unsigned int>& indices, size_t count, const std::vector<unsigned int>& remap, size_t vertex_count, const std::vector<unsigned char>* locked, const std::vector<unsigned char>* initially_used = NULL)
{
	if (remap.size() != vertex_count)
		return false;

	for (size_t i = 0; i < vertex_count; ++i)
	{
		if (remap[i] >= vertex_count)
			return false;
		// representatives are roots
		if (remap[remap[i]] != remap[i])
			return false;

		if (locked && (*locked)[i] && remap[i] != i)
			return false;

		// vertices that never belonged to an input triangle can never collapse and must stay self-mapped
		if (initially_used && !(*initially_used)[i] && remap[i] != i)
			return false;
	}

	// every index in the output points at a representative vertex
	for (size_t i = 0; i < count; ++i)
		if (remap[indices[i]] != indices[i])
			return false;

	return true;
}

meshopt_PoseSimplifier* makeSimplifier(const Grid& grid, const std::vector<std::vector<float> >& poses, const std::vector<size_t>& strides, const unsigned char* lock)
{
	std::vector<const float*> ptrs(poses.size());
	for (size_t k = 0; k < poses.size(); ++k)
		ptrs[k] = poses[k].data();

	return meshopt_createPoseSimplifier(grid.indices.data(), grid.indices.size(), grid.vertex_count, ptrs.data(), strides.data(), poses.size(), lock);
}

int ensemblePlane17()
{
	Grid grid(17);
	TASK_CHECK(grid.indices.size() == 1536);

	std::vector<float> flat;
	makePose(flat, grid, 4, heightFlat, NULL); // stride 16 bytes, padding exercises byte strides

	std::vector<std::vector<float> > poses(1, flat);
	std::vector<size_t> strides(1, sizeof(float) * 4);

	meshopt_PoseSimplifier* state = makeSimplifier(grid, poses, strides, NULL);
	TASK_CHECK(state != NULL);

	size_t count = meshopt_simplifyPoseStep(state, 768, 0.1f);
	TASK_CHECK(count > 0 && count <= 768);
	TASK_CHECK(count % 3 == 0);

	std::vector<unsigned int> out(grid.indices.size());
	std::vector<unsigned int> remap(grid.vertex_count);
	float error = -1.f;
	size_t read_count = meshopt_readPoseSimplifier(state, out.data(), remap.data(), &error);
	TASK_CHECK(read_count == count);
	TASK_CHECK(error >= 0.f && error <= 0.1f + 1e-6f);

	TASK_CHECK(validateMesh(out, count, poses, strides, grid.vertex_count));
	TASK_CHECK(validateRemap(out, count, remap, grid.vertex_count, NULL));

	meshopt_destroyPoseSimplifier(state);
	return 0;
}

int ensembleFoldVsFlat()
{
	Grid grid(9);
	float bump = 2.f;

	std::vector<float> flat, bent;
	makePose(flat, grid, 3, heightFlat, NULL);
	makePose(bent, grid, 3, heightBump, &bump);

	std::vector<size_t> strides(1, sizeof(float) * 3);

	// single-pose sessions show the fold mesh resists simplification more than the flat one
	std::vector<std::vector<float> > flatPoses(1, flat);
	std::vector<std::vector<float> > bentPoses(1, bent);

	meshopt_PoseSimplifier* flatState = makeSimplifier(grid, flatPoses, strides, NULL);
	meshopt_PoseSimplifier* bentState = makeSimplifier(grid, bentPoses, strides, NULL);

	size_t flatCount = meshopt_simplifyPoseStep(flatState, 96, 0.05f);
	size_t bentCount = meshopt_simplifyPoseStep(bentState, 96, 0.05f);
	TASK_CHECK(flatCount < grid.indices.size());
	TASK_CHECK(bentCount <= grid.indices.size());
	TASK_CHECK(bentCount >= flatCount);

	// the shared two-pose session must respect the folded pose as well
	std::vector<std::vector<float> > bothPoses;
	bothPoses.push_back(flat);
	bothPoses.push_back(bent);
	std::vector<size_t> bothStrides(2, sizeof(float) * 3);

	meshopt_PoseSimplifier* bothState = makeSimplifier(grid, bothPoses, bothStrides, NULL);
	size_t bothCount = meshopt_simplifyPoseStep(bothState, 96, 0.05f);
	TASK_CHECK(bothCount >= flatCount);
	TASK_CHECK(bothCount < grid.indices.size()); // locking everything is not an acceptable outcome

	std::vector<unsigned int> out(grid.indices.size());
	std::vector<unsigned int> remap(grid.vertex_count);
	TASK_CHECK(meshopt_readPoseSimplifier(bothState, out.data(), remap.data(), NULL) == bothCount);
	TASK_CHECK(validateMesh(out, bothCount, bothPoses, bothStrides, grid.vertex_count));
	TASK_CHECK(validateRemap(out, bothCount, remap, grid.vertex_count, NULL));

	meshopt_destroyPoseSimplifier(flatState);
	meshopt_destroyPoseSimplifier(bentState);
	meshopt_destroyPoseSimplifier(bothState);
	return 0;
}

int ensembleLocks()
{
	Grid grid(9);
	float bump = 1.f;

	std::vector<float> flat, bent;
	makePose(flat, grid, 3, heightFlat, NULL);
	makePose(bent, grid, 3, heightBump, &bump);

	std::vector<std::vector<float> > poses;
	poses.push_back(flat);
	poses.push_back(bent);
	std::vector<size_t> strides(2, sizeof(float) * 3);

	std::vector<unsigned char> lock(grid.vertex_count, 0);
	// lock a handful of interior vertices
	lock[3 * grid.n + 3] = 1;
	lock[5 * grid.n + 4] = 1;
	lock[1 * grid.n + 7] = 1;

	meshopt_PoseSimplifier* state = makeSimplifier(grid, poses, strides, lock.data());
	size_t count = meshopt_simplifyPoseStep(state, 96, 0.2f);
	TASK_CHECK(count < grid.indices.size()); // other vertices must still collapse

	std::vector<unsigned int> out(grid.indices.size());
	std::vector<unsigned int> remap(grid.vertex_count);
	TASK_CHECK(meshopt_readPoseSimplifier(state, out.data(), remap.data(), NULL) == count);
	TASK_CHECK(validateRemap(out, count, remap, grid.vertex_count, &lock));
	TASK_CHECK(validateMesh(out, count, poses, strides, grid.vertex_count));

	meshopt_destroyPoseSimplifier(state);
	return 0;
}

int ensembleSourceRelease()
{
	Grid grid(9);
	float bump = 1.f;

	std::vector<float> flat, bent;
	makePose(flat, grid, 5, heightFlat, NULL); // 20-byte strides with padding
	makePose(bent, grid, 5, heightBump, &bump);

	std::vector<std::vector<float> > poses;
	poses.push_back(flat);
	poses.push_back(bent);
	std::vector<size_t> strides(2, sizeof(float) * 5);

	meshopt_PoseSimplifier* state = makeSimplifier(grid, poses, strides, NULL);

	// destroy and overwrite every input buffer; the session must be self-contained
	std::fill(flat.begin(), flat.end(), -12345.f);
	std::fill(bent.begin(), bent.end(), -12345.f);
	std::fill(grid.indices.begin(), grid.indices.end(), 0u);

	size_t count = meshopt_simplifyPoseStep(state, 96, 0.2f);
	TASK_CHECK(count > 0 && count % 3 == 0);

	std::vector<unsigned int> remap(81);
	float error = 0.f;
	TASK_CHECK(meshopt_readPoseSimplifier(state, NULL, remap.data(), &error) == count);
	TASK_CHECK(error >= 0.f);
	for (size_t i = 0; i < remap.size(); ++i)
		TASK_CHECK(remap[i] < 81);

	meshopt_destroyPoseSimplifier(state);
	return 0;
}

int ensembleSessionsIndependent()
{
	Grid grid(9);
	std::vector<float> flat;
	makePose(flat, grid, 3, heightFlat, NULL);
	std::vector<std::vector<float> > poses(1, flat);
	std::vector<size_t> strides(1, sizeof(float) * 3);

	meshopt_PoseSimplifier* a = makeSimplifier(grid, poses, strides, NULL);
	meshopt_PoseSimplifier* b = makeSimplifier(grid, poses, strides, NULL);

	size_t ca = meshopt_simplifyPoseStep(a, 120, 0.05f);
	size_t cbBefore = meshopt_readPoseSimplifier(b, NULL, NULL, NULL);
	TASK_CHECK(cbBefore == grid.indices.size()); // the second session is untouched

	size_t cb = meshopt_simplifyPoseStep(b, 200, 0.05f);
	TASK_CHECK(cb > 0 && cb <= grid.indices.size() && cb % 3 == 0); // independent session; isolation is checked below

	float ea = 0.f, eb = 0.f;
	meshopt_readPoseSimplifier(a, NULL, NULL, &ea);
	meshopt_readPoseSimplifier(b, NULL, NULL, &eb);
	TASK_CHECK(ea >= 0.f && eb >= 0.f);

	// driving A further must not change B
	size_t ca2 = meshopt_simplifyPoseStep(a, 60, 0.3f);
	TASK_CHECK(ca2 <= ca);
	TASK_CHECK(meshopt_readPoseSimplifier(b, NULL, NULL, NULL) == cb);

	meshopt_destroyPoseSimplifier(a);
	meshopt_destroyPoseSimplifier(b);
	return 0;
}

int persistenceStages()
{
	Grid grid(17);
	float bump = 1.f;

	std::vector<float> flat, bent;
	makePose(flat, grid, 3, heightFlat, NULL);
	makePose(bent, grid, 3, heightBump, &bump);

	std::vector<std::vector<float> > poses;
	poses.push_back(flat);
	poses.push_back(bent);
	std::vector<size_t> strides(2, sizeof(float) * 3);

	meshopt_PoseSimplifier* state = makeSimplifier(grid, poses, strides, NULL);

	size_t c0 = meshopt_readPoseSimplifier(state, NULL, NULL, NULL);
	TASK_CHECK(c0 == grid.indices.size());

	float e0 = -1.f;
	TASK_CHECK(meshopt_readPoseSimplifier(state, NULL, NULL, &e0) == c0);
	TASK_CHECK(e0 == 0.f);

	size_t c1 = meshopt_simplifyPoseStep(state, 1000, 0.005f);
	float e1 = 0.f;
	meshopt_readPoseSimplifier(state, NULL, NULL, &e1);
	TASK_CHECK(c1 <= c0);
	TASK_CHECK(e1 >= e0);

	// raising the error budget resumes the same session and only removes more triangles
	size_t c2 = meshopt_simplifyPoseStep(state, 768, 0.05f);
	float e2 = 0.f;
	meshopt_readPoseSimplifier(state, NULL, NULL, &e2);
	TASK_CHECK(c2 <= c1);
	TASK_CHECK(e2 >= e1);

	size_t c3 = meshopt_simplifyPoseStep(state, 384, 0.2f);
	float e3 = 0.f;
	meshopt_readPoseSimplifier(state, NULL, NULL, &e3);
	TASK_CHECK(c3 <= c2);
	TASK_CHECK(e3 >= e2);

	// a target that is not below the current count changes nothing
	size_t unchanged = meshopt_simplifyPoseStep(state, c3 + 3, 0.5f);
	TASK_CHECK(unchanged == c3);

	// lowering the error budget below the error already reached changes nothing
	size_t unchanged2 = meshopt_simplifyPoseStep(state, 24, 0.001f);
	TASK_CHECK(unchanged2 == c3);
	float e4 = 0.f;
	meshopt_readPoseSimplifier(state, NULL, NULL, &e4);
	TASK_CHECK(e4 == e3); // session error is monotonic and never decreases

	std::vector<unsigned int> out(grid.indices.size());
	std::vector<unsigned int> remap(grid.vertex_count);
	TASK_CHECK(meshopt_readPoseSimplifier(state, out.data(), remap.data(), NULL) == c3);
	TASK_CHECK(validateMesh(out, c3, poses, strides, grid.vertex_count));
	TASK_CHECK(validateRemap(out, c3, remap, grid.vertex_count, NULL));

	meshopt_destroyPoseSimplifier(state);
	return 0;
}

int persistenceQuadricPath()
{
	// cluster quadrics are kept as the sum of the original member quadrics across the whole session,
	// so continuing an existing session stays deterministic and always honors the active error budget
	Grid grid(13);
	float bump = 1.f;

	std::vector<float> flat, bent;
	makePose(flat, grid, 3, heightFlat, NULL);
	makePose(bent, grid, 3, heightBump, &bump);

	std::vector<std::vector<float> > poses;
	poses.push_back(flat);
	poses.push_back(bent);
	std::vector<size_t> strides(2, sizeof(float) * 3);

	const size_t stageTargets[3] = {400, 200, 96};
	const float stageErrors[3] = {0.02f, 0.05f, 0.1f};

	// two sessions driven through the same staged sequence must produce identical state
	meshopt_PoseSimplifier* a = makeSimplifier(grid, poses, strides, NULL);
	meshopt_PoseSimplifier* b = makeSimplifier(grid, poses, strides, NULL);

	size_t countsA[3], countsB[3];
	float errorsA[3], errorsB[3];

	for (int stage = 0; stage < 3; ++stage)
	{
		countsA[stage] = meshopt_simplifyPoseStep(a, stageTargets[stage], stageErrors[stage]);
		countsB[stage] = meshopt_simplifyPoseStep(b, stageTargets[stage], stageErrors[stage]);
		meshopt_readPoseSimplifier(a, NULL, NULL, &errorsA[stage]);
		meshopt_readPoseSimplifier(b, NULL, NULL, &errorsB[stage]);

		TASK_CHECK(countsA[stage] == countsB[stage]);
		TASK_CHECK(std::fabs(errorsA[stage] - errorsB[stage]) <= 1e-7f);
	}

	// counts and errors are monotonic along the staged session
	TASK_CHECK(countsA[0] >= countsA[1] && countsA[1] >= countsA[2]);
	TASK_CHECK(errorsA[0] <= errorsA[1] && errorsA[1] <= errorsA[2]);

	// every accepted cost is covered by the active linear error budget
	TASK_CHECK(errorsA[0] <= stageErrors[0] + 1e-6f);
	TASK_CHECK(errorsA[1] <= stageErrors[1] + 1e-6f);
	TASK_CHECK(errorsA[2] <= stageErrors[2] + 1e-6f);

	// a session driven straight to the final budget is bounded by the same budget and keeps reducing
	meshopt_PoseSimplifier* once = makeSimplifier(grid, poses, strides, NULL);
	size_t oc = meshopt_simplifyPoseStep(once, 96, 0.1f);
	float oe = 0.f;
	meshopt_readPoseSimplifier(once, NULL, NULL, &oe);

	TASK_CHECK(oc > 0 && oc % 3 == 0);
	TASK_CHECK(oc <= grid.indices.size());
	TASK_CHECK(oe >= 0.f && oe <= 0.1f + 1e-6f);

	// both schedules end up at comparable levels; accumulated cluster quadrics keep them in the same regime
	size_t hi = countsA[2] > oc ? countsA[2] : oc;
	size_t lo = countsA[2] < oc ? countsA[2] : oc;
	TASK_CHECK(hi <= lo + 48);

	meshopt_destroyPoseSimplifier(a);
	meshopt_destroyPoseSimplifier(b);
	meshopt_destroyPoseSimplifier(once);
	return 0;
}

int persistenceRemapAcrossSteps()
{
	Grid grid(9);
	std::vector<float> flat;
	makePose(flat, grid, 3, heightFlat, NULL);
	std::vector<std::vector<float> > poses(1, flat);
	std::vector<size_t> strides(1, sizeof(float) * 3);

	meshopt_PoseSimplifier* state = makeSimplifier(grid, poses, strides, NULL);

	size_t previous = grid.indices.size();
	for (int stage = 0; stage < 4; ++stage)
	{
		size_t target = previous - 24;
		size_t count = meshopt_simplifyPoseStep(state, target, 0.25f);
		TASK_CHECK(count <= previous);
		previous = count;

		std::vector<unsigned int> out(grid.indices.size());
		std::vector<unsigned int> remap(grid.vertex_count);
		TASK_CHECK(meshopt_readPoseSimplifier(state, out.data(), remap.data(), NULL) == count);
		TASK_CHECK(validateRemap(out, count, remap, grid.vertex_count, NULL));
		TASK_CHECK(validateMesh(out, count, poses, strides, grid.vertex_count));
	}

	meshopt_destroyPoseSimplifier(state);
	return 0;
}

int identityTrajectory()
{
	// two disconnected, non-degenerate triangles; welding uses the full trajectory across both poses
	const size_t vertex_count = 6;
	unsigned int indexData[6] = {0, 1, 2, 3, 4, 5};

	// pose 0: vertices 0/3, 1/4 and 2/5 coincide; pose 1 splits 1/4 and 2/5 while 0/3 still coincide
	float p0[18] = {
	    0, 0, 0, 1, 0, 0, 0, 1, 0,
	    0, 0, 0, 1, 0, 0, 0, 1, 0};
	float p1[18] = {
	    0, 0, 0, 1, 0, 0, 0, 1, 0,
	    0, 0, 0, 5, 0, 0, 0, 5, 0};

	const float* ptrs[2] = {p0, p1};
	size_t strides[2] = {sizeof(float) * 3, sizeof(float) * 3};

	meshopt_PoseSimplifier* state = meshopt_createPoseSimplifier(indexData, 6, vertex_count, ptrs, strides, 2, NULL);
	TASK_CHECK(state != NULL);

	std::vector<unsigned int> remap(vertex_count);
	TASK_CHECK(meshopt_readPoseSimplifier(state, NULL, remap.data(), NULL) == 6);

	// full-trajectory match: welded
	TASK_CHECK(remap[0] == remap[3]);
	TASK_CHECK(remap[remap[0]] == remap[0]);
	// first-pose-only match: never welded
	TASK_CHECK(remap[1] != remap[4]);
	TASK_CHECK(remap[2] != remap[5]);

	// simplification must keep the split pair apart as well
	size_t count = meshopt_simplifyPoseStep(state, 3, 0.5f);
	TASK_CHECK(count >= 3);
	std::vector<unsigned int> remap2(vertex_count);
	meshopt_readPoseSimplifier(state, NULL, remap2.data(), NULL);
	TASK_CHECK(remap2[1] != remap2[4]);

	meshopt_destroyPoseSimplifier(state);
	return 0;
}

int identityStridesAndWelding()
{
	// disjoint triangles with per-pose, per-vertex padding and unequal byte strides
	const size_t vertex_count = 6;
	unsigned int indexData[6] = {0, 1, 2, 3, 4, 5};

	std::vector<float> p0(vertex_count * 4, 0.f); // stride 16
	std::vector<float> p1(vertex_count * 5, 0.f); // stride 20

	float base[18] = {
	    0, 0, 0, 1, 0, 0, 0, 1, 0,
	    0, 0, 0, 1, 0, 0, 0, 1, 0};

	for (size_t i = 0; i < vertex_count; ++i)
	{
		p0[i * 4 + 0] = base[i * 3 + 0];
		p0[i * 4 + 1] = base[i * 3 + 1];
		p0[i * 4 + 2] = base[i * 3 + 2];
		p1[i * 5 + 0] = base[i * 3 + 0];
		p1[i * 5 + 1] = base[i * 3 + 1];
		p1[i * 5 + 2] = base[i * 3 + 2];
	}

	const float* ptrs[2] = {p0.data(), p1.data()};
	size_t strides[2] = {sizeof(float) * 4, sizeof(float) * 5};

	meshopt_PoseSimplifier* state = meshopt_createPoseSimplifier(indexData, 6, vertex_count, ptrs, strides, 2, NULL);

	std::vector<unsigned int> remap(vertex_count);
	meshopt_readPoseSimplifier(state, NULL, remap.data(), NULL);

	// with padding honored correctly, 0/3, 1/4 and 2/5 match on the full trajectory and weld
	TASK_CHECK(remap[0] == remap[3]);
	TASK_CHECK(remap[1] == remap[4]);
	TASK_CHECK(remap[2] == remap[5]);

	meshopt_destroyPoseSimplifier(state);
	return 0;
}

int identityBoundary()
{
	// open-boundary grid: boundary geometric points can never be collapse sources
	Grid grid(7);
	std::vector<float> flat, bent;
	float bump = 1.f;
	makePose(flat, grid, 3, heightFlat, NULL);
	makePose(bent, grid, 3, heightBump, &bump);

	std::vector<std::vector<float> > poses;
	poses.push_back(flat);
	poses.push_back(bent);
	std::vector<size_t> strides(2, sizeof(float) * 3);

	std::vector<unsigned char> boundary(grid.vertex_count, 0);
	for (unsigned int y = 0; y < grid.n; ++y)
		for (unsigned int x = 0; x < grid.n; ++x)
			if (x == 0 || y == 0 || x == grid.n - 1 || y == grid.n - 1)
				boundary[y * grid.n + x] = 1;

	meshopt_PoseSimplifier* state = makeSimplifier(grid, poses, strides, NULL);
	size_t count = meshopt_simplifyPoseStep(state, 48, 0.2f);
	TASK_CHECK(count < grid.indices.size());

	std::vector<unsigned int> remap(grid.vertex_count);
	meshopt_readPoseSimplifier(state, NULL, remap.data(), NULL);

	for (size_t i = 0; i < grid.vertex_count; ++i)
		if (boundary[i])
			TASK_CHECK(remap[i] == i);

	meshopt_destroyPoseSimplifier(state);
	return 0;
}

int identityNullOutputs()
{
	Grid grid(5);
	std::vector<float> flat;
	makePose(flat, grid, 3, heightFlat, NULL);
	std::vector<std::vector<float> > poses(1, flat);
	std::vector<size_t> strides(1, sizeof(float) * 3);

	meshopt_PoseSimplifier* state = makeSimplifier(grid, poses, strides, NULL);
	size_t count = meshopt_simplifyPoseStep(state, 24, 0.2f);
	TASK_CHECK(count > 0);
	// NULL outputs must be accepted independently
	TASK_CHECK(meshopt_readPoseSimplifier(state, NULL, NULL, NULL) == count);
	float error = 0.f;
	TASK_CHECK(meshopt_readPoseSimplifier(state, NULL, NULL, &error) == count);
	TASK_CHECK(error >= 0.f);

	meshopt_destroyPoseSimplifier(state);
	meshopt_destroyPoseSimplifier(NULL); // must be a no-op
	return 0;
}

} // namespace

int identityUnreferencedVertices()
{
	// the declared vertex set contains extra vertices that never appear in the index buffer;
	// they can never take part in a collapse and must remain mapped to themselves
	Grid grid(5);
	const size_t extra = 3;
	const size_t vertex_count = grid.vertex_count + extra;

	std::vector<float> flat(vertex_count * 3, 0.f);
	for (size_t i = 0; i < grid.vertex_count; ++i)
	{
		flat[i * 3 + 0] = float(i % grid.n);
		flat[i * 3 + 1] = float(i / grid.n);
	}

	// the first extra vertex duplicates the trajectory of referenced vertex 0; the other two stay distinct
	flat[grid.vertex_count * 3 + 0] = flat[0];
	flat[grid.vertex_count * 3 + 1] = flat[1];
	flat[grid.vertex_count * 3 + 2] = flat[2];

	for (size_t i = grid.vertex_count + 1; i < vertex_count; ++i)
	{
		flat[i * 3 + 0] = float(i);
		flat[i * 3 + 1] = float(i + 1);
		flat[i * 3 + 2] = 1.f;
	}

	const float* ptrs[1] = {flat.data()};
	size_t strides[1] = {sizeof(float) * 3};

	meshopt_PoseSimplifier* state = meshopt_createPoseSimplifier(grid.indices.data(), grid.indices.size(), vertex_count, ptrs, strides, 1, NULL);
	size_t count = meshopt_simplifyPoseStep(state, 24, 0.2f);
	TASK_CHECK(count > 0);

	std::vector<unsigned int> out(grid.indices.size());
	std::vector<unsigned int> remap(vertex_count);
	TASK_CHECK(meshopt_readPoseSimplifier(state, out.data(), remap.data(), NULL) == count);

	std::vector<unsigned char> initially_used(vertex_count, 0);
	for (size_t i = 0; i < grid.indices.size(); ++i)
		initially_used[grid.indices[i]] = 1;

	TASK_CHECK(validateRemap(out, count, remap, vertex_count, NULL, &initially_used));

	for (size_t i = grid.vertex_count; i < vertex_count; ++i)
		TASK_CHECK(remap[i] == i);

	// the duplicate-trajectory extra vertex stays self-mapped even though vertex 0 shares its coordinates
	TASK_CHECK(remap[grid.vertex_count] == grid.vertex_count);
	TASK_CHECK(remap[0] == 0);

	meshopt_destroyPoseSimplifier(state);
	return 0;
}

const task_case task_cases[] = {
    {"ensemble", "plane17_target768", ensemblePlane17},
    {"ensemble", "fold_preservation", ensembleFoldVsFlat},
    {"ensemble", "vertex_locks", ensembleLocks},
    {"ensemble", "source_release", ensembleSourceRelease},
    {"ensemble", "independent_sessions", ensembleSessionsIndependent},
    {"persistence", "multi_stage_error", persistenceStages},
    {"persistence", "quadric_accumulation_path", persistenceQuadricPath},
    {"persistence", "remap_across_steps", persistenceRemapAcrossSteps},
    {"identity", "full_trajectory_welding", identityTrajectory},
    {"identity", "byte_strides_and_welding", identityStridesAndWelding},
    {"identity", "open_boundary_sources", identityBoundary},
    {"identity", "unreferenced_vertices", identityUnreferencedVertices},
    {"identity", "null_outputs", identityNullOutputs},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
