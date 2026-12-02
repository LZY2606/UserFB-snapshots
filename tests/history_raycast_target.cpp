/***************************************************************************************************
* Regression tests for the Volume history/compaction edit chain and the epoch-based RaycastContext.
*
* Registered with task_support/driver.c through task_cases/task_case_count; this file deliberately
* contains no main(). The three required groups are:
*   history_compaction  - bake() preserves every undo/redo version and shares one NodeStore
*   copy_on_write_io    - independent per-version references, branch rules, save/load semantics
*   raycast_epochs      - RaycastContext caching/preparation counts checked against independent
*                         voxel-box intersections, interleaved with edits/undo/bake/load
*
* Build/run: bash task_support/run.sh target
***************************************************************************************************/

#include "task_support/check.h"

#include "storage.h"
#include "raytracing.h"
#include "geometry.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <unordered_set>
#include <vector>

using namespace Cubiquity;

namespace
{
	// ---------------------------------------------------------------------------------------------
	// Test infrastructure
	// ---------------------------------------------------------------------------------------------

	struct RefVoxel
	{
		int x, y, z;
		int mat;
	};

	typedef std::vector<RefVoxel> RefScene;
	typedef std::array<int, 3> Probe;

	std::string taskTempDir()
	{
		std::filesystem::path dir;
		if (const char* tmp = std::getenv("TMPDIR"); tmp != nullptr && *tmp != '\0')
		{
			dir = tmp;
		}
		else
		{
			dir = "/tmp";
		}
		dir /= "history_raycast_target";
		std::error_code ec;
		std::filesystem::create_directories(dir, ec);
		return dir.string();
	}

	std::string tempPath(const std::string& name)
	{
		return taskTempDir() + "/" + name;
	}

	int refMaterial(const RefScene& ref, int x, int y, int z)
	{
		for (const RefVoxel& q : ref)
		{
			if (q.x == x && q.y == y && q.z == z) return q.mat;
		}
		return 0; // Material 0 is the empty/background material.
	}

	void refSet(RefScene& ref, int x, int y, int z, int mat)
	{
		for (RefVoxel& q : ref)
		{
			if (q.x == x && q.y == y && q.z == z)
			{
				q.mat = mat;
				return;
			}
		}
		if (mat != 0) ref.push_back({ x, y, z, mat });
	}

	void applyRef(Volume& v, const RefScene& ref)
	{
		for (const RefVoxel& q : ref)
		{
			v.setVoxel(q.x, q.y, q.z, static_cast<MaterialId>(q.mat));
		}
	}

	// Assert every probe coordinate holds the material recorded in the reference scene.
	// Returns 0 on success; TASK_CHECK records and aborts the helper on the first failure.
	int checkProbes(const Volume& v, const RefScene& ref, const std::vector<Probe>& probes,
		const char* /*tag*/)
	{
		for (const Probe& p : probes)
		{
			const int expected = refMaterial(ref, p[0], p[1], p[2]);
			const int actual = static_cast<int>(v.voxel(p[0], p[1], p[2]));
			TASK_CHECK(actual == expected);
		}
		return 0;
	}

	std::vector<Probe> probesFrom(const RefScene& ref, const std::vector<Probe>& extra = {})
	{
		std::vector<Probe> probes;
		probes.reserve(ref.size() + extra.size());
		for (const RefVoxel& q : ref) probes.push_back({ q.x, q.y, q.z });
		for (const Probe& p : extra) probes.push_back(p);
		return probes;
	}

	// Walk a real NodeStore graph. Returns false if a root/child index is out of range or the
	// recursion is too deep (which would imply a corrupt/cyclic graph). Visited indices are
	// collected so DAG sharing is handled and the reachable node set can be compared.
	bool walkGraph(const Internals::NodeStore& nodes, u32 nodeIndex,
		std::unordered_set<u32>& seen, int depth)
	{
		if (nodeIndex < Internals::MaterialCount) return true; // Material identity node.
		if (nodeIndex >= nodes.unsharedNodesEnd() || depth > 64) return false;
		if (!seen.insert(nodeIndex).second) return true; // Already visited via another parent.

		for (int childId = 0; childId < 8; childId++)
		{
			if (!walkGraph(nodes, nodes[nodeIndex][childId], seen, depth + 1)) return false;
		}
		return true;
	}

	// Validate every retained history root through the real node graph and report graph facts.
	// The case itself turns the facts into TASK_CHECK assertions.
	struct GraphFacts
	{
		bool allRootsValid = true;
		size_t historyRootCount = 0;
		size_t storedNonMaterialNodes = 0;
		size_t unionReachableNodes = 0;
		size_t duplicateContentNodes = 0;
		std::vector<size_t> reachablePerRoot;
		std::vector<std::unordered_set<u32>> reachableSets;
	};

	GraphFacts inspectHistoryGraph(const Volume& v)
	{
		GraphFacts facts;
		const Internals::NodeStore& nodes = Internals::getNodes(v);
		const std::vector<u32>& roots = Internals::getHistoryRoots(v);
		facts.historyRootCount = roots.size();
		facts.storedNonMaterialNodes =
			static_cast<size_t>(nodes.unsharedNodesEnd()) - Internals::MaterialCount;

		std::unordered_set<u32> unionSeen;
		std::map<Internals::Node, u32> contentFirstIndex;

		for (u32 root : roots)
		{
			std::unordered_set<u32> seen;
			if (!walkGraph(nodes, root, seen, 0)) facts.allRootsValid = false;
			facts.reachablePerRoot.push_back(seen.size());
			facts.reachableSets.push_back(std::move(seen));
			for (u32 id : facts.reachableSets.back()) unionSeen.insert(id);
		}
		facts.unionReachableNodes = unionSeen.size();

		// Hash-consing invariant of a compacted store: no two non-material slots hold
		// identical node content (identical subgraphs therefore share one index).
		for (u32 i = Internals::MaterialCount; i < nodes.unsharedNodesEnd(); i++)
		{
			if (!contentFirstIndex.emplace(nodes[i], i).second) ++facts.duplicateContentNodes;
		}
		return facts;
	}

	// ---------------------------------------------------------------------------------------------
	// Independent ray reference: slab intersection against the voxel boxes
	// [coord-0.5, coord+0.5]^3, which is the convention the ray tracer's +0.5 origin shift
	// produces (verified against the library's own baseline ray). The ray direction is NOT
	// normalised, matching intersectVolume's parameterisation (hit.distance is the t of
	// origin + dir*t).
	// ---------------------------------------------------------------------------------------------

	struct RayDef
	{
		float ox, oy, oz;
		float dx, dy, dz;
	};

	bool slabNearest(const RefScene& ref, const RayDef& ray, double& outT, int& outMat)
	{
		float bestT = 1.0e30f;
		int bestMat = 0;
		bool found = false;

		const float origin[3] = { ray.ox, ray.oy, ray.oz };
		const float dir[3] = { ray.dx, ray.dy, ray.dz };

		for (const RefVoxel& q : ref)
		{
			const float lo[3] = { static_cast<float>(q.x) - 0.5f,
								   static_cast<float>(q.y) - 0.5f,
								   static_cast<float>(q.z) - 0.5f };
			const float hi[3] = { static_cast<float>(q.x) + 0.5f,
								   static_cast<float>(q.y) + 0.5f,
								   static_cast<float>(q.z) + 0.5f };

			float tEnter = -1.0e30f;
			float tExit = 1.0e30f;
			bool ok = true;

			for (int axis = 0; axis < 3; axis++)
			{
				if (std::fabs(dir[axis]) < 1.0e-12f)
				{
					if (origin[axis] < lo[axis] || origin[axis] > hi[axis]) { ok = false; break; }
				}
				else
				{
					float tA = (lo[axis] - origin[axis]) / dir[axis];
					float tB = (hi[axis] - origin[axis]) / dir[axis];
					if (tA > tB) std::swap(tA, tB);
					tEnter = std::max(tEnter, tA);
					tExit = std::min(tExit, tB);
				}
			}

			if (!ok) continue;
			const float t = std::max(tEnter, 0.0f);
			if (tExit >= t && t < bestT)
			{
				bestT = t;
				bestMat = q.mat;
				found = true;
			}
		}

		outT = static_cast<double>(bestT);
		outMat = bestMat;
		return found;
	}

	int checkRayWithContext(const Volume& v, RaycastContext& ctx, const RefScene& ref,
		const RayDef& ray, bool useRay3f, const char* tag)
	{
		double expectedT = 0.0;
		int expectedMat = 0;
		const bool expectedHit = slabNearest(ref, ray, expectedT, expectedMat);

		RayVolumeIntersection hit;
		if (useRay3f)
		{
			Ray3f r(vec3f(ray.ox, ray.oy, ray.oz), vec3f(ray.dx, ray.dy, ray.dz));
			hit = intersectVolume(v, ctx, r, true);
		}
		else
		{
			hit = intersectVolume(v, ctx, ray.ox, ray.oy, ray.oz,
				ray.dx, ray.dy, ray.dz, true);
		}

		TASK_CHECK(hit.hit == expectedHit);
		if (expectedHit)
		{
			TASK_CHECK(hit.material == static_cast<uint>(expectedMat));
			TASK_CHECK(std::fabs(hit.distance - expectedT) <= 0.02);

			const float px = ray.ox + ray.dx * static_cast<float>(hit.distance);
			const float py = ray.oy + ray.dy * static_cast<float>(hit.distance);
			const float pz = ray.oz + ray.dz * static_cast<float>(hit.distance);
			TASK_CHECK(std::fabs(static_cast<float>(hit.position.x) - px) <= 0.05f);
			TASK_CHECK(std::fabs(static_cast<float>(hit.position.y) - py) <= 0.05f);
			TASK_CHECK(std::fabs(static_cast<float>(hit.position.z) - pz) <= 0.05f);
		}
		(void)tag;
		return 0;
	}

	int checkRayWithManualSubDAGs(const Volume& v, const RefScene& ref,
		const RayDef& ray, const char* tag)
	{
		double expectedT = 0.0;
		int expectedMat = 0;
		const bool expectedHit = slabNearest(ref, ray, expectedT, expectedMat);

		const SubDAGArray subDAGs = findSubDAGs(Internals::getNodes(v), v.rootNodeIndex());
		const RayVolumeIntersection hit = intersectVolume(v, subDAGs,
			ray.ox, ray.oy, ray.oz, ray.dx, ray.dy, ray.dz, true);

		TASK_CHECK(hit.hit == expectedHit);
		if (expectedHit)
		{
			TASK_CHECK(hit.material == static_cast<uint>(expectedMat));
			TASK_CHECK(std::fabs(hit.distance - expectedT) <= 0.02);
		}
		(void)tag;
		return 0;
	}

	// Sparse ray scene with several occupied root octants and branched clusters so the
	// raytracer stays within its supported (non-degenerate SubDAG) range.
	RefScene raySceneReference()
	{
		return {
			{  1,  2,  3,  7 }, {  2,  2,  3,  8 }, // +++ octant, cluster A
			{ -3,  2,  3,  9 }, { -2,  2,  3, 10 }, // -++ octant, cluster B
			{  5, -4,  2, 11 }, {  6, -4,  2, 12 }, // +-+ octant, cluster C
			{  0,  0,  0, 13 }, {  1,  0,  0, 14 }, // +++ near origin, cluster D
			{ 10, 10, 10, 15 }, { 11, 10, 10, 16 }, // +++ far, cluster E
			{ -2, -2, -2, 17 }, { -1, -2, -2, 18 }, // --- octant, cluster F
		};
	}

	// Clean rays whose origins are outside every voxel box and whose direction has no
	// zero components (avoiding the known zero-direction octant bookkeeping edge case).
	const RayDef kRayA = {  20.0f,  2.0f,  3.0f, -1.0f,  0.011f,  0.007f }; // -> cluster A (2,2,3)
	const RayDef kRayB = { -20.0f,  2.0f,  3.0f,  1.0f,  0.011f, -0.007f }; // -> cluster B (-3,2,3)
	const RayDef kRayC = {   5.0f,-20.0f,  2.0f,  0.007f, 1.0f,  0.011f }; // -> cluster C (5,-4,2)
	const RayDef kRayD = {   0.0f,  0.0f,-20.0f,  0.011f, 0.007f, 1.0f }; // -> cluster D (0,0,0)
	const RayDef kRayE = {  20.0f, 20.3f, 19.7f, -1.0f, -1.0f, -1.0f };  // -> cluster E (10,10,10)
	const RayDef kRayNew = {  3.0f,-20.0f,  3.0f,  0.007f, 1.0f,  0.011f }; // -> newly added (3,3,3)
	const RayDef kRayLoaded = { 20.0f, 7.0f, 7.0f, -1.0f, 0.011f, 0.007f }; // -> loaded pair (8,7,7)
	const RayDef kRayOther = { -25.0f,-10.0f,-10.0f, 1.0f, 0.011f,-0.007f }; // -> other volume (-10,-10,-10)
} // namespace

// ---------------------------------------------------------------------------------------------
// Group 1: history_compaction
// ---------------------------------------------------------------------------------------------

static int case_tiny_repro_and_root_kinds()
{
	// The exact minimal reproduction from the bug report: material 7 at one position,
	// checkpoint, change to 9, bake, then undo must bring the old version back.
	Volume v;
	v.setVoxel(1, 2, 3, 7);
	v.checkpoint();
	v.setVoxel(1, 2, 3, 9);

	TASK_CHECK(v.voxel(1, 2, 3) == 9);
	v.undo();
	TASK_CHECK(v.voxel(1, 2, 3) == 7); // Pre-bake undo already worked...
	v.redo();
	TASK_CHECK(v.voxel(1, 2, 3) == 9);

	v.bake();
	TASK_CHECK(v.voxel(1, 2, 3) == 9); // Current (9) survives compaction.

	v.undo();
	TASK_CHECK(v.voxel(1, 2, 3) == 7); // THE FIX: old version survives bake.

	// Every retained root (past and redo future) must be a valid node graph, checked
	// through the real NodeStore rather than just the current root.
	GraphFacts facts = inspectHistoryGraph(v);
	TASK_CHECK(facts.historyRootCount == 2);
	TASK_CHECK(facts.allRootsValid);
	TASK_CHECK(facts.duplicateContentNodes == 0);
	TASK_CHECK(facts.unionReachableNodes == facts.storedNonMaterialNodes);

	v.redo();
	TASK_CHECK(v.voxel(1, 2, 3) == 9); // Future (9) was not dropped by the earlier undo+bake.
	v.undo();
	TASK_CHECK(v.voxel(1, 2, 3) == 7);

	// Compacting while sitting at the rolled-back position must keep the redo future.
	const u64 revisionBeforeSecondBake = v.revision();
	v.bake();
	TASK_CHECK(v.revision() > revisionBeforeSecondBake);
	TASK_CHECK(v.voxel(1, 2, 3) == 7);
	facts = inspectHistoryGraph(v);
	TASK_CHECK(facts.historyRootCount == 2);
	TASK_CHECK(facts.allRootsValid);
	TASK_CHECK(facts.unionReachableNodes == facts.storedNonMaterialNodes);
	v.redo();
	TASK_CHECK(v.voxel(1, 2, 3) == 9);
	v.undo();
	TASK_CHECK(v.voxel(1, 2, 3) == 7);

	// Checkpoint and edit AFTER compaction must still follow the branch/COW rules
	// on the canonical shared store: checkpoint at the rolled-back 7 position crops
	// the old 9 future (existing branch rule), and the new edited version is isolated.
	v.checkpoint();
	TASK_CHECK(Internals::getHistoryRoots(v).size() == 2); // [7-root, clone-of-7]; 9 future cropped.
	v.setVoxel(1, 2, 3, 55);
	TASK_CHECK(v.voxel(1, 2, 3) == 55);
	v.undo();
	TASK_CHECK(v.voxel(1, 2, 3) == 7); // Compaction-preserved base is untouched.
	v.redo();
	TASK_CHECK(v.voxel(1, 2, 3) == 55);
	facts = inspectHistoryGraph(v);
	TASK_CHECK(facts.allRootsValid); // The un-baked store may still hold cropped-away nodes.

	// Baking the new branch history remaps [7, 55] and releases the cropped 9 graph.
	v.bake();
	TASK_CHECK(v.voxel(1, 2, 3) == 55); // Current cursor (the edited branch) survives.
	facts = inspectHistoryGraph(v);
	TASK_CHECK(facts.allRootsValid);
	TASK_CHECK(facts.historyRootCount == 2);
	TASK_CHECK(facts.duplicateContentNodes == 0);
	TASK_CHECK(facts.unionReachableNodes == facts.storedNonMaterialNodes);
	v.undo();
	TASK_CHECK(v.voxel(1, 2, 3) == 7);
	v.redo();
	TASK_CHECK(v.voxel(1, 2, 3) == 55);

	// Empty volume (root is the material-0 identity node) participates in compaction.
	Volume empty;
	const u64 emptyRev = empty.revision();
	empty.bake();
	TASK_CHECK(empty.revision() > emptyRev);
	TASK_CHECK(empty.voxel(0, 0, 0) == 0);
	TASK_CHECK(empty.voxel(-1, -1, -1) == 0);
	TASK_CHECK(empty.voxel(123456, -654321, 7) == 0);
	GraphFacts emptyFacts = inspectHistoryGraph(empty);
	TASK_CHECK(emptyFacts.historyRootCount == 1);
	TASK_CHECK(emptyFacts.allRootsValid);
	TASK_CHECK(emptyFacts.storedNonMaterialNodes == 0);

	// Pure-material roots participate too, including as one of several history roots.
	Volume solid;
	solid.fill(42);
	solid.bake();
	TASK_CHECK(solid.voxel(5, 5, 5) == 42);
	TASK_CHECK(solid.voxel(-9, 2, 3) == 42);
	GraphFacts solidFacts = inspectHistoryGraph(solid);
	TASK_CHECK(solidFacts.allRootsValid);
	TASK_CHECK(solidFacts.historyRootCount == 1);

	solid.checkpoint(); // Clones the material root into a real (uniform) node.
	solid.setVoxel(1, 1, 1, 7);
	solid.bake(); // Union of a pure-material past root and a sparse edited current root.
	TASK_CHECK(solid.voxel(1, 1, 1) == 7);
	TASK_CHECK(solid.voxel(2, 2, 2) == 42); // Rest of the pure-material version is intact...
	solid.undo();
	TASK_CHECK(solid.voxel(1, 1, 1) == 42); // ...and undo returns to the material root.
	TASK_CHECK(solid.voxel(100, 100, 100) == 42);
	solid.redo();
	TASK_CHECK(solid.voxel(1, 1, 1) == 7);

	GraphFacts mixedFacts = inspectHistoryGraph(solid);
	TASK_CHECK(mixedFacts.historyRootCount == 2);
	TASK_CHECK(mixedFacts.allRootsValid);
	TASK_CHECK(mixedFacts.duplicateContentNodes == 0);
	TASK_CHECK(mixedFacts.unionReachableNodes == mixedFacts.storedNonMaterialNodes);

	return 0;
}

static int case_multi_version_shared_store()
{
	// --- Part A: checkpoints with no intervening edit produce content-identical versions;
	// after compaction all their roots must resolve to the SAME canonical node index,
	// proving identical subgraphs stay shared instead of being copied per version.
	{
		Volume shared;
		shared.setVoxel(0, 0, 0, 7);
		shared.setVoxel(1, 0, 0, 8);
		const RefScene identical = { { 0, 0, 0, 7 }, { 1, 0, 0, 8 } };
		const std::vector<Probe> probes = probesFrom(identical, { { 0, 1, 0 }, { 2, 0, 0 } });

		shared.checkpoint();
		shared.checkpoint(); // No edit between checkpoints: three equal-content positions.
		TASK_CHECK(Internals::getHistoryRoots(shared).size() == 3);
		if (checkProbes(shared, identical, probes, "identical-pre-bake")) return 1;

		shared.bake();

		const std::vector<u32>& roots = Internals::getHistoryRoots(shared);
		TASK_CHECK(roots.size() == 3);
		TASK_CHECK(roots[0] == roots[1]);
		TASK_CHECK(roots[1] == roots[2]); // All versions share one compacted root.

		GraphFacts facts = inspectHistoryGraph(shared);
		TASK_CHECK(facts.allRootsValid);
		TASK_CHECK(facts.duplicateContentNodes == 0);
		TASK_CHECK(facts.unionReachableNodes == facts.storedNonMaterialNodes);
		TASK_CHECK(facts.reachableSets[0].size() == facts.reachableSets[1].size());
		TASK_CHECK(facts.reachableSets[0] == facts.reachableSets[2]);

		shared.undo();
		if (checkProbes(shared, identical, probes, "identical-undo")) return 1;
		shared.undo();
		if (checkProbes(shared, identical, probes, "identical-undo2")) return 1;
		shared.redo();
		shared.redo();
		if (checkProbes(shared, identical, probes, "identical-redo")) return 1;

		// A second compaction of an already-canonical store is stable (same node count,
		// all roots still valid and equal).
		const size_t nodesAfterFirstBake = facts.storedNonMaterialNodes;
		shared.bake();
		GraphFacts again = inspectHistoryGraph(shared);
		TASK_CHECK(again.allRootsValid);
		TASK_CHECK(again.storedNonMaterialNodes == nodesAfterFirstBake);
		TASK_CHECK(again.unionReachableNodes == again.storedNonMaterialNodes);
	}

	// --- Part B: three genuinely different versions with independent coordinate/material
	// references. Navigate every position before and after compaction; bake while at the
	// oldest position to prove the future survives; verify the shared graph.
	Volume v;
	RefScene versionA = { { 100, 100, 100, 7 }, { -50, 20, 30, 8 } };
	applyRef(v, versionA);

	v.checkpoint(); // History: [A, A-working-copy]

	RefScene versionB = versionA;
	refSet(versionB, 101, 100, 100, 9);   // New neighbour of the +++ voxel.
	refSet(versionB, -50, 20, 30, 12);    // Material change in the other octant.
	v.setVoxel(101, 100, 100, 9);
	v.setVoxel(-50, 20, 30, 12);

	v.checkpoint(); // History: [A, B, B-working-copy]

	RefScene versionC = versionB;
	refSet(versionC, 0, 0, 0, 20);        // New distant region.
	refSet(versionC, -50, 20, 31, 21);   // Neighbour of the changed B voxel.
	v.setVoxel(0, 0, 0, 20);
	v.setVoxel(-50, 20, 31, 21);

	const std::vector<Probe> probes = probesFrom(versionC, {
		{ 100, 100, 101 }, { 99, 100, 100 }, { -50, 20, 29 }, { -50, 20, 32 },
		{ 0, 0, 1 }, { 1, 0, 0 }, { 1, 2, 3 }, { 0, 0, 0 }
	});

	TASK_CHECK(Internals::getHistoryRoots(v).size() == 3);
	if (checkProbes(v, versionC, probes, "C-pre")) return 1;
	v.undo();
	if (checkProbes(v, versionB, probes, "B-pre")) return 1;
	v.undo();
	if (checkProbes(v, versionA, probes, "A-pre")) return 1;
	v.redo();
	if (checkProbes(v, versionB, probes, "B-pre-redo")) return 1;
	v.redo();
	if (checkProbes(v, versionC, probes, "C-pre-redo")) return 1;

	// Roll back to A and bake the whole history while the cursor is at position 0.
	v.undo(); // cursor -> B
	v.undo(); // cursor -> A
	TASK_CHECK(v.rootNodeIndex() == Internals::getHistoryRoots(v)[0]);
	const u64 revBeforeBake = v.revision();
	v.bake();
	TASK_CHECK(v.revision() > revBeforeBake);

	if (checkProbes(v, versionA, probes, "A-post-bake")) return 1;

	GraphFacts facts = inspectHistoryGraph(v);
	TASK_CHECK(facts.historyRootCount == 3);
	TASK_CHECK(facts.allRootsValid);
	TASK_CHECK(facts.duplicateContentNodes == 0); // Hash-consed: identical subgraphs shared.
	TASK_CHECK(facts.unionReachableNodes == facts.storedNonMaterialNodes); // No leaked garbage.
	TASK_CHECK(facts.reachablePerRoot[0] > 0);
	TASK_CHECK(facts.reachablePerRoot[1] > 0);
	TASK_CHECK(facts.reachablePerRoot[2] > 0);

	// The compacted store is one shared NodeStore: later versions reuse canonical nodes
	// reached from earlier roots wherever their subgraphs are identical. At minimum the
	// reachable sets must overlap through the shared material/identity structure and the
	// whole union is stored exactly once (checked above). Explicitly assert cross-version
	// node sharing exists for the shallow-cloned checkpoint roots where untouched slots
	// still reference the same canonical subgraphs.
	bool hasCrossVersionSharedNode = false;
	for (size_t i = 0; i < facts.reachableSets.size() && !hasCrossVersionSharedNode; ++i)
	{
		for (size_t j = i + 1; j < facts.reachableSets.size(); ++j)
		{
			for (u32 id : facts.reachableSets[i])
			{
				if (facts.reachableSets[j].count(id) != 0) { hasCrossVersionSharedNode = true; break; }
			}
		}
	}
	TASK_CHECK(hasCrossVersionSharedNode);

	// All positions remain navigable with identical content after compaction.
	v.redo();
	if (checkProbes(v, versionB, probes, "B-post-bake")) return 1;
	GraphFacts midFacts = inspectHistoryGraph(v);
	TASK_CHECK(midFacts.allRootsValid);
	v.redo();
	if (checkProbes(v, versionC, probes, "C-post-bake")) return 1;
	GraphFacts topFacts = inspectHistoryGraph(v);
	TASK_CHECK(topFacts.allRootsValid);
	TASK_CHECK(topFacts.unionReachableNodes == topFacts.storedNonMaterialNodes);

	// Editing the current (C) version after compaction must not pollute A/B.
	v.setVoxel(100, 100, 100, 77); // Change a C voxel that also exists in A/B.
	RefScene versionCEdited = versionC;
	refSet(versionCEdited, 100, 100, 100, 77);
	if (checkProbes(v, versionCEdited, probes, "C-edited")) return 1;
	v.undo();
	if (checkProbes(v, versionB, probes, "B-isolated")) return 1; // Still material 7 at pA? No: B has 7 at pA.
	TASK_CHECK(v.voxel(100, 100, 100) == 7);
	v.undo();
	if (checkProbes(v, versionA, probes, "A-isolated")) return 1;
	TASK_CHECK(v.voxel(100, 100, 100) == 7);
	v.redo();
	v.redo();
	if (checkProbes(v, versionCEdited, probes, "C-redo-edited")) return 1;

	return 0;
}

// ---------------------------------------------------------------------------------------------
// Group 2: copy_on_write_io
// ---------------------------------------------------------------------------------------------

static int case_branch_rules_and_combine()
{
	Volume v;
	RefScene v0 = { { 1, 1, 1, 7 }, { 2, 1, 1, 8 } };
	applyRef(v, v0);
	const std::vector<Probe> probes = probesFrom(v0, { { 3, 3, 3 }, { 4, 4, 4 }, { 1, 1, 2 } });

	v.checkpoint(); // Position 1 is the working copy of V0.

	RefScene v1 = v0;
	refSet(v1, 1, 1, 1, 9);
	v.setVoxel(1, 1, 1, 9);
	if (checkProbes(v, v1, probes, "V1")) return 1;

	v.checkpoint(); // Position 2 is the working copy of V1.
	RefScene v2 = v1;
	refSet(v2, 3, 3, 3, 10);
	v.setVoxel(3, 3, 3, 10);
	if (checkProbes(v, v2, probes, "V2")) return 1;
	TASK_CHECK(Internals::getHistoryRoots(v).size() == 3);

	// Navigate back to V0 and start a new branch by editing the current past slot.
	v.undo(); // V1
	v.undo(); // V0
	TASK_CHECK(v.voxel(1, 1, 1) == 7);
	v.setVoxel(1, 1, 1, 42);
	RefScene v0b = v0;
	refSet(v0b, 1, 1, 1, 42);
	if (checkProbes(v, v0b, probes, "V0-branch-edit")) return 1;

	// The old redo future (V1/V2) is still intact until a checkpoint crops it.
	v.redo();
	if (checkProbes(v, v1, probes, "future-V1-intact")) return 1;
	v.redo();
	if (checkProbes(v, v2, probes, "future-V2-intact")) return 1;
	v.undo();
	v.undo(); // Back at the branched V0 slot.

	// A checkpoint at the branched position crops the old future and opens the new branch.
	v.checkpoint();
	TASK_CHECK(Internals::getHistoryRoots(v).size() == 2);
	v.undo();
	if (checkProbes(v, v0b, probes, "new-branch-base")) return 1;
	v.redo();
	if (checkProbes(v, v0b, probes, "new-branch-working")) return 1;
	TASK_CHECK(v.voxel(3, 3, 3) == 0); // Cropped V2 content is gone from the reachable history.
	TASK_CHECK(v.voxel(1, 1, 1) == 42);

	// combine() modifies only the current version; the undone base stays unpolluted.
	Volume rhs;
	rhs.setVoxel(4, 4, 4, 5);
	rhs.setVoxel(5, 4, 4, 6);
	auto combiner = [](MaterialId a, MaterialId b) -> MaterialId
	{
		if (a == 0) return b; // Current empty -> take rhs material.
		if (b == 0) return a; // rhs empty -> keep current.
		return a; // Both occupied -> keep current material.
	};
	v.combine(rhs, combiner);
	TASK_CHECK(v.voxel(4, 4, 4) == 5);
	TASK_CHECK(v.voxel(5, 4, 4) == 6);
	TASK_CHECK(v.voxel(1, 1, 1) == 42);
	TASK_CHECK(v.voxel(2, 1, 1) == 8);

	v.undo(); // Back to the branched base before combine.
	TASK_CHECK(v.voxel(4, 4, 4) == 0); // combine did not touch the other history version.
	TASK_CHECK(v.voxel(5, 4, 4) == 0);
	TASK_CHECK(v.voxel(1, 1, 1) == 42);
	v.redo();
	TASK_CHECK(v.voxel(4, 4, 4) == 5); // Redo returns the combined current version.
	TASK_CHECK(v.voxel(5, 4, 4) == 6);

	// The un-compacted COW store may hold nodes orphaned by the branch crop and by
	// combine; all retained roots must still be valid here.
	GraphFacts facts = inspectHistoryGraph(v);
	TASK_CHECK(facts.allRootsValid);
	TASK_CHECK(facts.historyRootCount == 2);

	// Baking the branched+combined history compacts all retained roots and releases
	// orphaned nodes; branch isolation must survive the compaction.
	v.bake();
	TASK_CHECK(v.voxel(4, 4, 4) == 5);
	TASK_CHECK(v.voxel(1, 1, 1) == 42);
	facts = inspectHistoryGraph(v);
	TASK_CHECK(facts.allRootsValid);
	TASK_CHECK(facts.duplicateContentNodes == 0);
	TASK_CHECK(facts.unionReachableNodes == facts.storedNonMaterialNodes);

	v.undo(); // Base version (pre-combine) survives the multi-root compaction.
	TASK_CHECK(v.voxel(4, 4, 4) == 0);
	TASK_CHECK(v.voxel(5, 4, 4) == 0);
	TASK_CHECK(v.voxel(1, 1, 1) == 42);
	v.redo();
	TASK_CHECK(v.voxel(4, 4, 4) == 5);
	TASK_CHECK(v.voxel(5, 4, 4) == 6);
	TASK_CHECK(facts.allRootsValid);

	return 0;
}

static int case_save_load_history_io()
{
	const std::string pathA = tempPath("history_raycast_scene_A.dag");
	const std::string pathB = tempPath("history_raycast_scene_B.dag");
	const std::string pathAfterBake = tempPath("history_raycast_scene_after_bake.dag");
	const std::string missingPath = taskTempDir() + "/no_such_directory_12345/definitely_missing.dag";

	Volume v;
	RefScene sceneA = { { 2, 2, 2, 7 }, { 3, 2, 2, 8 } };
	applyRef(v, sceneA);
	const std::vector<Probe> probesA = probesFrom(sceneA, { { 2, 2, 3 }, { 9, 9, 9 } });

	v.checkpoint(); // [A, working]

	RefScene sceneB = sceneA;
	refSet(sceneB, 2, 2, 2, 9);
	refSet(sceneB, 9, 9, 9, 11);
	v.setVoxel(2, 2, 2, 9);
	v.setVoxel(9, 9, 9, 11);
	const std::vector<Probe> probesB = probesFrom(sceneB, { { 3, 2, 2 }, { 0, 0, 0 } });

	// Save the current (B) scene; check the original file layout independently.
	v.save(pathB);
	{
		std::ifstream file(pathB, std::ios::binary);
		TASK_CHECK(file.is_open());
		u32 fileRoot = 0;
		u32 nodeCount = 0;
		file.read(reinterpret_cast<char*>(&fileRoot), sizeof(fileRoot));
		file.read(reinterpret_cast<char*>(&nodeCount), sizeof(nodeCount));
		TASK_CHECK(file.good());
		TASK_CHECK(nodeCount > 0);
		TASK_CHECK(fileRoot >= Internals::MaterialCount);
		TASK_CHECK(fileRoot < Internals::MaterialCount + nodeCount);
		const std::uintmax_t expectedSize =
			static_cast<std::uintmax_t>(2 * sizeof(u32) + nodeCount * sizeof(Internals::Node));
		TASK_CHECK(std::filesystem::file_size(pathB) == expectedSize);
	}

	// Roll back to A and save THAT current scene (save must persist the rolled-back
	// scene, not the newest one), and must not mutate the live history/revision.
	v.undo();
	TASK_CHECK(v.voxel(2, 2, 2) == 7);
	const u64 revisionAtRollback = v.revision();
	v.save(pathA);
	TASK_CHECK(v.revision() == revisionAtRollback); // Non-mutating snapshot save.
	TASK_CHECK(Internals::getHistoryRoots(v).size() == 2);
	if (checkProbes(v, sceneA, probesA, "live-A-after-save")) return 1;

	// The in-memory history is fully alive after both saves.
	v.redo();
	if (checkProbes(v, sceneB, probesB, "live-B-after-save")) return 1;
	v.undo();
	if (checkProbes(v, sceneA, probesA, "live-A-again")) return 1;

	// Load each saved file into a fresh Volume and compare against the independent refs.
	Volume loadedA;
	TASK_CHECK(loadedA.load(pathA));
	if (checkProbes(loadedA, sceneA, probesA, "loaded-A")) return 1;
	TASK_CHECK(Internals::getHistoryRoots(loadedA).size() == 1);
	loadedA.undo(); // No history to undo into.
	if (checkProbes(loadedA, sceneA, probesA, "loaded-A-after-undo")) return 1;
	loadedA.redo();
	if (checkProbes(loadedA, sceneA, probesA, "loaded-A-after-redo")) return 1;

	Volume loadedB(pathB); // Constructor-from-filename path.
	if (checkProbes(loadedB, sceneB, probesB, "loaded-B-ctor")) return 1;
	TASK_CHECK(Internals::getHistoryRoots(loadedB).size() == 1);

	// A successful load into an existing multi-version Volume replaces its history:
	// the old A/B versions can no longer be undone out.
	TASK_CHECK(v.load(pathA));
	TASK_CHECK(Internals::getHistoryRoots(v).size() == 1);
	if (checkProbes(v, sceneA, probesA, "reloaded-A-replaces-history")) return 1;
	v.undo();
	TASK_CHECK(v.voxel(2, 2, 2) == 7); // Not the old B material 9.
	TASK_CHECK(v.voxel(9, 9, 9) == 0); // Old B-only voxel is gone.
	v.redo();
	TASK_CHECK(v.voxel(2, 2, 2) == 7);

	// Save after an explicit bake still produces a loadable current-scene file.
	v.bake();
	v.save(pathAfterBake);
	Volume loadedAfterBake;
	TASK_CHECK(loadedAfterBake.load(pathAfterBake));
	if (checkProbes(loadedAfterBake, sceneA, probesA, "loaded-after-bake-save")) return 1;

	// A load that cannot open the file keeps the original scene AND history.
	Volume keep;
	RefScene keepScene = { { 1, 1, 1, 7 } };
	applyRef(keep, keepScene);
	keep.checkpoint();
	keep.setVoxel(1, 1, 1, 9);
	const std::vector<Probe> keepProbes = probesFrom(keepScene);
	const u64 keepRevision = keep.revision();
	TASK_CHECK(!keep.load(missingPath));
	TASK_CHECK(keep.revision() == keepRevision); // Failed load did not advance the generation.
	TASK_CHECK(Internals::getHistoryRoots(keep).size() == 2);
	TASK_CHECK(keep.voxel(1, 1, 1) == 9);
	keep.undo();
	TASK_CHECK(keep.voxel(1, 1, 1) == 7);
	if (checkProbes(keep, keepScene, keepProbes, "keep-after-failed-load")) return 1;
	keep.redo();
	TASK_CHECK(keep.voxel(1, 1, 1) == 9);

	return 0;
}

// ---------------------------------------------------------------------------------------------
// Group 3: raycast_epochs
// ---------------------------------------------------------------------------------------------

static int case_context_preparation_epochs()
{
	RefScene ref = raySceneReference();
	Volume v;
	applyRef(v, ref);

	// A default-constructed context has prepared nothing.
	RaycastContext ctx;
	TASK_CHECK(ctx.preparationCount() == 0);
	TASK_CHECK(ctx.boundVolume() == nullptr);
	RaycastContext ctx2;
	TASK_CHECK(ctx2.preparationCount() == 0);

	// First query prepares once; both entry points and all stable queries reuse it.
	TASK_CHECK(checkRayWithContext(v, ctx, ref, kRayA, true, "first-Ray3f-A") == 0);
	TASK_CHECK(ctx.preparationCount() == 1);
	TASK_CHECK(ctx.boundVolume() == &v);

	TASK_CHECK(checkRayWithContext(v, ctx, ref, kRayA, false, "reuse-six-float-A") == 0);
	TASK_CHECK(ctx.preparationCount() == 1);

	TASK_CHECK(checkRayWithContext(v, ctx, ref, kRayB, true, "stable-B") == 0);
	TASK_CHECK(ctx.preparationCount() == 1); // One SubDAGArray covers all eight octants/rays.

	TASK_CHECK(checkRayWithContext(v, ctx, ref, kRayC, false, "stable-C") == 0);
	TASK_CHECK(checkRayWithContext(v, ctx, ref, kRayD, true, "stable-D") == 0);
	TASK_CHECK(checkRayWithContext(v, ctx, ref, kRayE, false, "stable-E") == 0);
	TASK_CHECK(ctx.preparationCount() == 1);

	// A second independent context prepares its own cache.
	TASK_CHECK(checkRayWithContext(v, ctx2, ref, kRayA, true, "ctx2-first") == 0);
	TASK_CHECK(ctx2.preparationCount() == 1);
	TASK_CHECK(ctx.preparationCount() == 1);

	// Conservative edit burst: checkpoint plus several setVoxel calls advance the
	// revision multiple times, but the next query prepares the cache exactly once.
	v.checkpoint();
	v.setVoxel(1, 2, 3, 7); // Same value: still a public edit entry (conservative epoch).
	v.setVoxel(2, 2, 3, 42);
	v.setVoxel(1, 2, 3, 42);
	v.setVoxel(3, 3, 3, 99);

	RefScene edited = ref;
	refSet(edited, 1, 2, 3, 42);
	refSet(edited, 2, 2, 3, 42);
	refSet(edited, 3, 3, 3, 99);

	TASK_CHECK(checkRayWithContext(v, ctx, edited, kRayA, true, "post-edit-A") == 0);
	TASK_CHECK(ctx.preparationCount() == 2); // Exactly one preparation for the whole burst.
	TASK_CHECK(checkRayWithContext(v, ctx, edited, kRayNew, false, "post-edit-new-voxel") == 0);
	TASK_CHECK(checkRayWithContext(v, ctx, edited, kRayB, true, "post-edit-B-unchanged") == 0);
	TASK_CHECK(checkRayWithContext(v, ctx, edited, kRayC, false, "post-edit-C-unchanged") == 0);
	TASK_CHECK(ctx.preparationCount() == 2); // No writes between these queries: reuse.

	// Undo returns to the checkpointed original scene; the cache refreshes once.
	v.undo();
	TASK_CHECK(v.voxel(1, 2, 3) == 7);
	TASK_CHECK(v.voxel(3, 3, 3) == 0);
	TASK_CHECK(checkRayWithContext(v, ctx, ref, kRayA, false, "after-undo-A") == 0);
	TASK_CHECK(ctx.preparationCount() == 3);

	// Redo returns to the edited branch.
	v.redo();
	TASK_CHECK(v.voxel(1, 2, 3) == 42);
	TASK_CHECK(checkRayWithContext(v, ctx, edited, kRayA, true, "after-redo-A") == 0);
	TASK_CHECK(ctx.preparationCount() == 4);

	// Compaction renumbers/rewrites nodes while preserving history; the context must
	// refresh even if a root number happens to coincide.
	v.bake();
	GraphFacts baked = inspectHistoryGraph(v);
	TASK_CHECK(baked.allRootsValid);
	TASK_CHECK(baked.unionReachableNodes == baked.storedNonMaterialNodes);
	TASK_CHECK(checkRayWithContext(v, ctx, edited, kRayA, false, "after-bake-A") == 0);
	TASK_CHECK(ctx.preparationCount() == 5);
	TASK_CHECK(checkRayWithContext(v, ctx, edited, kRayNew, true, "after-bake-new") == 0);
	TASK_CHECK(ctx.preparationCount() == 5);

	// The legacy manual SubDAGArray interface remains fully usable after compaction.
	TASK_CHECK(checkRayWithManualSubDAGs(v, edited, kRayA, "manual-after-bake") == 0);
	TASK_CHECK(checkRayWithManualSubDAGs(v, edited, kRayNew, "manual-new-after-bake") == 0);

	// Successful load replaces the scene/history; the same context follows the new Volume
	// contents (same object, advanced revision) and prepares once.
	{
		Volume fileSource;
		fileSource.setVoxel(7, 7, 7, 55);
		fileSource.setVoxel(8, 7, 7, 56);
		fileSource.save(tempPath("history_raycast_loaded_pair.dag"));
	}
	const RefScene loadedRef = { { 7, 7, 7, 55 }, { 8, 7, 7, 56 } };
	TASK_CHECK(v.load(tempPath("history_raycast_loaded_pair.dag")));
	TASK_CHECK(Internals::getHistoryRoots(v).size() == 1);
	v.undo();
	TASK_CHECK(v.voxel(8, 7, 7) == 56); // Undo cannot escape the loaded single-scene history.
	TASK_CHECK(checkRayWithContext(v, ctx, loadedRef, kRayLoaded, true, "after-load") == 0);
	TASK_CHECK(ctx.preparationCount() == 6);

	// Switching the same context to another Volume rebinds and prepares independently.
	Volume other;
	other.setVoxel(-10, -10, -10, 61);
	other.setVoxel(-9, -10, -10, 62);
	const RefScene otherRef = { { -10, -10, -10, 61 }, { -9, -10, -10, 62 } };
	TASK_CHECK(checkRayWithContext(other, ctx, otherRef, kRayOther, false, "switch-volume") == 0);
	TASK_CHECK(ctx.preparationCount() == 7);
	TASK_CHECK(ctx.boundVolume() == &other);
	TASK_CHECK(checkRayWithContext(other, ctx, otherRef, kRayOther, true, "switch-volume-reuse") == 0);
	TASK_CHECK(ctx.preparationCount() == 7);

	// The second context, still bound to the old v object, rebinds when used on 'other'.
	TASK_CHECK(checkRayWithContext(other, ctx2, otherRef, kRayOther, true, "ctx2-switch") == 0);
	TASK_CHECK(ctx2.preparationCount() == 2); // Its earlier cache was for the old v epoch.

	// Move ctx back to the loaded v: pointer identity changed again -> rebind/prepare.
	TASK_CHECK(checkRayWithContext(v, ctx, loadedRef, kRayLoaded, false, "back-to-loaded") == 0);
	TASK_CHECK(ctx.preparationCount() == 8);
	TASK_CHECK(ctx.boundVolume() == &v);

	// Counts are cumulative and independent per context.
	TASK_CHECK(ctx.preparationCount() == 8);
	TASK_CHECK(ctx2.preparationCount() == 2);
	TASK_CHECK(static_cast<u64>(v.revision()) > 0);

	return 0;
}

static int case_continuous_edit_picking()
{
	// Windowless continuous edit/pick loop: one long-lived RaycastContext reused across
	// frames, with a pick, a material edit and a re-pick each frame. Preparation count is
	// exactly one per editing epoch (plus the final compaction epoch), and every pick is
	// checked against the independent box reference.
	Volume v;
	v.setVoxel(0, 0, 0, 7);
	v.setVoxel(1, 0, 0, 8);
	RefScene ref = { { 0, 0, 0, 7 }, { 1, 0, 0, 8 } };

	RaycastContext ctx;
	const RayDef ray = { -10.0f, 0.0f, 0.0f, 1.0f, 0.01f, 0.01f }; // From -x, hits (0,0,0) first.

	const int frames = 6;
	for (int frame = 0; frame < frames; ++frame)
	{
		const u64 countBeforeFirstQuery = ctx.preparationCount();
		TASK_CHECK(checkRayWithContext(v, ctx, ref, ray, frame % 2 == 0, "continuous-pick") == 0);

		// The first query of a frame prepares at most once; the expected cumulative
		// count is frame+1 (initial prepare plus one refresh after each prior edit).
		TASK_CHECK(ctx.preparationCount() == static_cast<u64>(frame + 1));
		TASK_CHECK(ctx.preparationCount() > countBeforeFirstQuery || frame == 0);

		// A second, stable query in the same frame reuses the cache.
		const u64 countBeforeSecondQuery = ctx.preparationCount();
		TASK_CHECK(checkRayWithContext(v, ctx, ref, ray, false, "continuous-repick") == 0);
		TASK_CHECK(ctx.preparationCount() == countBeforeSecondQuery);

		// Simulate painting the picked voxel with a new material.
		const int newMaterial = 30 + frame;
		v.setVoxel(0, 0, 0, static_cast<MaterialId>(newMaterial));
		refSet(ref, 0, 0, 0, newMaterial);
	}

	// The first idle query is the first query after the final frame's trailing edit,
	// so it performs exactly one refresh; the remaining idle queries reuse the cache.
	TASK_CHECK(ctx.preparationCount() == static_cast<u64>(frames));
	TASK_CHECK(checkRayWithContext(v, ctx, ref, ray, true, "continuous-idle-0") == 0);
	TASK_CHECK(ctx.preparationCount() == static_cast<u64>(frames + 1));
	TASK_CHECK(checkRayWithContext(v, ctx, ref, ray, true, "continuous-idle-1") == 0);
	TASK_CHECK(ctx.preparationCount() == static_cast<u64>(frames + 1));
	TASK_CHECK(checkRayWithContext(v, ctx, ref, ray, false, "continuous-idle-2") == 0);
	TASK_CHECK(ctx.preparationCount() == static_cast<u64>(frames + 1));

	// A background compaction plus another pick refreshes exactly once and stays correct.
	v.bake();
	GraphFacts facts = inspectHistoryGraph(v);
	TASK_CHECK(facts.allRootsValid);
	TASK_CHECK(checkRayWithContext(v, ctx, ref, ray, false, "continuous-after-bake") == 0);
	TASK_CHECK(ctx.preparationCount() == static_cast<u64>(frames + 2));

	// The manual interface still works in the same loop style.
	TASK_CHECK(checkRayWithManualSubDAGs(v, ref, ray, "continuous-manual") == 0);

	return 0;
}

// ---------------------------------------------------------------------------------------------
// Registration consumed by task_support/driver.c
// ---------------------------------------------------------------------------------------------

const struct task_case task_cases[] = {
	{ "history_compaction", "tiny_repro_bake_keeps_history",      case_tiny_repro_and_root_kinds },
	{ "history_compaction", "multi_version_shared_node_store",    case_multi_version_shared_store },
	{ "copy_on_write_io",    "branch_rules_combine_isolation",     case_branch_rules_and_combine },
	{ "copy_on_write_io",    "save_load_replaces_history",        case_save_load_history_io },
	{ "raycast_epochs",      "context_preparation_counts",        case_context_preparation_epochs },
	{ "raycast_epochs",      "windowless_continuous_edit_pick",   case_continuous_edit_picking },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
