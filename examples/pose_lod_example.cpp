// Multi-pose LOD session example for meshopt_PoseSimplifier
//
// Builds two discrete poses of the same grid (a flat rest pose and a pose with raised fold vertices),
// then drives one persistent simplifier session through several LOD levels. Every output LOD keeps
// the same vertex identities: indices always reference the original vertex buffer, and the remap
// table maps each original vertex to the representative of its collapse cluster.
//
// Build (from the repository root, after building the static library):
//   c++ -std=c++11 -I. -Isrc examples/pose_lod_example.cpp build/release/libmeshoptimizer.a -o pose_lod_example
//
// Only the C++11 standard library is used.
#include "meshoptimizer.h"

#include <cstddef>
#include <cstdio>
#include <vector>

int main()
{
	const unsigned int n = 9;
	const size_t vertex_count = size_t(n) * n;
	const size_t stride = sizeof(float) * 3;

	// shared topology: a regular grid split into two triangles per cell
	std::vector<unsigned int> indices;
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

	std::vector<float> rest, folded;
	rest.reserve(vertex_count * 3);
	folded.reserve(vertex_count * 3);

	for (unsigned int y = 0; y < n; ++y)
		for (unsigned int x = 0; x < n; ++x)
		{
			rest.push_back(float(x));
			rest.push_back(float(y));
			rest.push_back(0.f);

			folded.push_back(float(x));
			folded.push_back(float(y));
			// alternating interior vertices move up, creating fold edges that the flat pose does not have
			folded.push_back((x % 2 && y % 2) ? 2.f : 0.f);
		}

	const float* positions[2] = {rest.data(), folded.data()};
	const size_t strides[2] = {stride, stride};

	// the session copies the indices and both poses; the input buffers could be released right after this
	meshopt_PoseSimplifier* session =
	    meshopt_createPoseSimplifier(indices.data(), indices.size(), vertex_count, positions, strides, 2, NULL);

	if (!session)
		return 1;

	// each entry is one LOD: target index count and a relative linear error budget;
	// raising the error budget in a later call resumes the same collapse sequence
	const size_t targets[3] = {240, 150, 96};
	const float errors[3] = {0.01f, 0.05f, 0.15f};

	std::vector<unsigned int> lod(indices.size());
	std::vector<unsigned int> remap(vertex_count);

	for (int level = 0; level < 3; ++level)
	{
		size_t count = meshopt_simplifyPoseStep(session, targets[level], errors[level]);
		float result_error = 0.f;
		meshopt_readPoseSimplifier(session, lod.data(), remap.data(), &result_error);

		// every output index must reference a current cluster representative
		bool consistent = true;
		for (size_t i = 0; i < count; ++i)
			consistent = consistent && remap[lod[i]] == lod[i];

		std::printf("LOD %d: %u triangles, %zu indices (target %zu), relative error %.5f, remap consistent: %s\n",
		    level, unsigned(count / 3), count, targets[level], result_error, consistent ? "yes" : "no");
	}

	// a tighter error budget than the error already reached leaves the state unchanged
	size_t before = meshopt_readPoseSimplifier(session, NULL, NULL, NULL);
	size_t after = meshopt_simplifyPoseStep(session, 24, 0.001f);
	std::printf("lowering the error budget after progress: %s (%zu -> %zu indices)\n",
	    before == after ? "state preserved" : "state changed", before, after);

	meshopt_destroyPoseSimplifier(session);
	return 0;
}
