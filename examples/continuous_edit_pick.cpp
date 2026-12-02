/***************************************************************************************************
* Windowless continuous edit-and-pick example.
*
* Demonstrates the intended integration of Volume history/compaction with the epoch-cached
* RaycastContext:
*
*   - one RaycastContext is reused across many picks (and across both Ray3f and six-float
*     entry points);
*   - the cache is rebuilt only on the first query after an edit / undo / redo / bake / load
*     (see Volume::revision());
*   - bake() compacts ALL undo/redo versions into the shared NodeStore, so the pick loop keeps
*     working across compression and history navigation;
*   - save() writes only the current scene through a throw-away compact snapshot and does not
*     disturb the live history or the raycast cache; a subsequent load replaces the history.
*
* No window, GPU or SDL is involved: the "interaction" is a scripted sequence of rays and edits,
* which is exactly the loop a headless editor/tool would run.
*
* Build (from the repository root, after task_support/build.sh or a normal library build):
*   c++ -std=c++20 -O1 -Isrc/library -I. \
*       examples/continuous_edit_pick.cpp .task-build/core.a -o /tmp/continuous_edit_pick
*   /tmp/continuous_edit_pick
***************************************************************************************************/

#include "raytracing.h"
#include "storage.h"

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>

using namespace Cubiquity;

namespace
{
	int g_failures = 0;

	void check(bool condition, const char* expression, int line)
	{
		if (!condition)
		{
			++g_failures;
			std::cerr << "CHECK failed at line " << line << ": " << expression << '\n';
		}
	}

#define CHECK(cond) check((cond), #cond, __LINE__)

	// Independent reference for the two scripted rays: the voxel boxes are
	// [coord-0.5, coord+0.5]^3 and the ray parameterisation matches intersectVolume().
	struct ExpectedHit
	{
		bool hit;
		uint material;
		double distance;
	};

	ExpectedHit referenceHit(const Volume& volume, float ox, float oy, float oz,
		float dx, float dy, float dz, int targetX, int targetY, int targetZ)
	{
		// The scripted rays are aimed through the centres of known voxels; verify the
		// library result against the analytic entry distance to that voxel's box.
		(void)volume;
		const float lo[3] = { float(targetX) - 0.5f, float(targetY) - 0.5f, float(targetZ) - 0.5f };
		const float hi[3] = { float(targetX) + 0.5f, float(targetY) + 0.5f, float(targetZ) + 0.5f };
		const float o[3] = { ox, oy, oz };
		const float d[3] = { dx, dy, dz };

		float tEnter = -1.0e30f;
		float tExit = 1.0e30f;
		for (int axis = 0; axis < 3; ++axis)
		{
			float tA = (lo[axis] - o[axis]) / d[axis];
			float tB = (hi[axis] - o[axis]) / d[axis];
			if (tA > tB) std::swap(tA, tB);
			tEnter = std::max(tEnter, tA);
			tExit = std::min(tExit, tB);
		}
		const float t = std::max(tEnter, 0.0f);
		const bool hit = (tExit >= t);
		return { hit, 0u, static_cast<double>(t) };
	}

	std::string tempFilePath(const std::string& name)
	{
		std::filesystem::path dir;
		if (const char* tmp = std::getenv("TMPDIR"); tmp != nullptr && *tmp != '\0')
			dir = tmp;
		else
			dir = "/tmp";
		return (dir / name).string();
	}
}

int main()
{
	// A small sparse scene with two branched clusters (the ray tracer's supported range).
	Volume volume;
	volume.setVoxel(0, 0, 0, 7);
	volume.setVoxel(1, 0, 0, 8);   // Branching neighbour of the first target.
	volume.setVoxel(-4, 3, 2, 9);
	volume.setVoxel(-3, 3, 2, 10); // Branching neighbour of the second target.

	RaycastContext context; // Default-constructible; caches the SubDAGArray per Volume epoch.

	// Ray A travels along +x with tiny y/z drift and first meets voxel (0,0,0).
	const float ax = -10.0f, ay = 0.0f, az = 0.0f;
	const float adx = 1.0f, ady = 0.01f, adz = 0.01f;
	// Ray B travels along +x toward the (-4,3,2) cluster.
	const float bx = -10.0f, by = 3.0f, bz = 2.0f;
	const float bdx = 1.0f, bdy = 0.01f, bdz = -0.01f;

	std::cout << "== Windowless continuous edit/pick with RaycastContext ==\n";

	// Frame 0: first query prepares the cache (preparationCount == 1).
	RayVolumeIntersection hitA = intersectVolume(volume, context,
		Ray3f(vec3f(ax, ay, az), vec3f(adx, ady, adz)), true);
	ExpectedHit refA0 = referenceHit(volume, ax, ay, az, adx, ady, adz, 0, 0, 0);
	std::cout << "frame 0 pick A: hit=" << hitA.hit << " material=" << hitA.material
		<< " distance=" << hitA.distance << " (reference " << refA0.distance << ")"
		<< " preparations=" << context.preparationCount() << '\n';
	CHECK(hitA.hit);
	CHECK(hitA.material == 7);
	CHECK(std::fabs(hitA.distance - refA0.distance) < 0.02);
	CHECK(context.preparationCount() == 1);

	// A second, unchanged query reuses the cache, including via the six-float entry.
	RayVolumeIntersection hitA2 = intersectVolume(volume, context,
		ax, ay, az, adx, ady, adz, true);
	CHECK(hitA2.material == 7);
	CHECK(context.preparationCount() == 1);

	// Edit the picked voxel; the generation advances but the cache is rebuilt only on
	// the next query (a whole burst of edits would still prepare just once).
	volume.setVoxel(0, 0, 0, 20);
	volume.setVoxel(0, 0, 0, 21); // Second edit in the same epoch.

	hitA = intersectVolume(volume, context, ax, ay, az, adx, ady, adz, true);
	std::cout << "frame 1 pick A after edit burst: material=" << hitA.material
		<< " preparations=" << context.preparationCount() << '\n';
	CHECK(hitA.hit && hitA.material == 21);
	CHECK(context.preparationCount() == 2); // One preparation for two edits.
	hitA2 = intersectVolume(volume, context,
		Ray3f(vec3f(ax, ay, az), vec3f(adx, ady, adz)), true);
	CHECK(hitA2.material == 21);
	CHECK(context.preparationCount() == 2); // Stable re-query reuses.

	// Pick the second cluster with the other ray; the cache already covers all eight
	// SubDAGs, so switching rays costs no new preparation in the same epoch.
	RayVolumeIntersection hitB = intersectVolume(volume, context,
		Ray3f(vec3f(bx, by, bz), vec3f(bdx, bdy, bdz)), true);
	ExpectedHit refB = referenceHit(volume, bx, by, bz, bdx, bdy, bdz, -4, 3, 2);
	std::cout << "frame 2 pick B: hit=" << hitB.hit << " material=" << hitB.material
		<< " distance=" << hitB.distance << " (reference " << refB.distance << ")"
		<< " preparations=" << context.preparationCount() << '\n';
	CHECK(hitB.hit);
	CHECK(hitB.material == 9);
	CHECK(std::fabs(hitB.distance - refB.distance) < 0.02);
	CHECK(context.preparationCount() == 2);

	// Checkpoint records the current state, then edit the B target.
	volume.checkpoint();
	volume.setVoxel(-4, 3, 2, 30);
	hitB = intersectVolume(volume, context, bx, by, bz, bdx, bdy, bdz, true);
	std::cout << "frame 3 pick B after checkpoint+edit: material=" << hitB.material
		<< " preparations=" << context.preparationCount() << '\n';
	CHECK(hitB.material == 30);
	CHECK(context.preparationCount() == 3); // checkpoint and edit share one new epoch.

	// Undo restores the checkpointed B material; the context follows the history root.
	volume.undo();
	hitB = intersectVolume(volume, context,
		Ray3f(vec3f(bx, by, bz), vec3f(bdx, bdy, bdz)), true);
	RayVolumeIntersection hitAAfterUndo = intersectVolume(volume, context,
		ax, ay, az, adx, ady, adz, true);
	std::cout << "frame 4 after undo: B material=" << hitB.material
		<< " A material=" << hitAAfterUndo.material
		<< " preparations=" << context.preparationCount() << '\n';
	CHECK(hitB.material == 9);
	CHECK(hitAAfterUndo.material == 21); // The A edit belongs to the checkpointed base.
	CHECK(context.preparationCount() == 4);

	// Redo returns to the edited branch.
	volume.redo();
	hitB = intersectVolume(volume, context, bx, by, bz, bdx, bdy, bdz, true);
	CHECK(hitB.material == 30);
	CHECK(context.preparationCount() == 5);

	// Background compaction: bake preserves every history version and remaps all roots
	// in the shared NodeStore. The context refreshes once and picks stay correct.
	volume.bake();
	hitA = intersectVolume(volume, context,
		Ray3f(vec3f(ax, ay, az), vec3f(adx, ady, adz)), true);
	hitB = intersectVolume(volume, context, bx, by, bz, bdx, bdy, bdz, true);
	std::cout << "frame 5 after bake: A material=" << hitA.material
		<< " B material=" << hitB.material
		<< " preparations=" << context.preparationCount() << '\n';
	CHECK(hitA.material == 21);
	CHECK(hitB.material == 30);
	CHECK(context.preparationCount() == 6);

	// A burst of queries against the stable baked scene reuses the cache.
	for (int i = 0; i < 5; ++i)
	{
		RayVolumeIntersection h = (i % 2 == 0)
			? intersectVolume(volume, context, ax, ay, az, adx, ady, adz, true)
			: intersectVolume(volume, context,
				Ray3f(vec3f(bx, by, bz), vec3f(bdx, bdy, bdz)), true);
		CHECK(h.hit);
	}
	CHECK(context.preparationCount() == 6);

	// save() serialises only the current scene via a snapshot and leaves the live
	// history/cache untouched: the next query still reuses the cached SubDAGs.
	const std::string path = tempFilePath("continuous_edit_pick_example.dag");
	volume.save(path);
	RayVolumeIntersection hitAfterSave = intersectVolume(volume, context,
		ax, ay, az, adx, ady, adz, true);
	std::cout << "frame 6 after save(" << path << "): A material=" << hitAfterSave.material
		<< " preparations=" << context.preparationCount() << '\n';
	CHECK(hitAfterSave.material == 21);
	CHECK(context.preparationCount() == 6);

	// Loading the saved file replaces the history with a single-scene history; the same
	// context rebinds its epoch through the Volume revision and picks the loaded scene.
	CHECK(volume.load(path));
	RayVolumeIntersection hitAfterLoad = intersectVolume(volume, context,
		ax, ay, az, adx, ady, adz, true);
	std::cout << "frame 7 after load: A material=" << hitAfterLoad.material
		<< " preparations=" << context.preparationCount() << '\n';
	CHECK(hitAfterLoad.material == 21);
	CHECK(context.preparationCount() == 7);
	volume.undo(); // No older history remains: undo must not change the scene.
	CHECK(volume.voxel(0, 0, 0) == 21);

	// The legacy manual SubDAGArray interface remains available for callers that prefer
	// to own the cache themselves.
	const SubDAGArray manualSubDAGs = findSubDAGs(Internals::getNodes(volume), volume.rootNodeIndex());
	RayVolumeIntersection manualHit = intersectVolume(volume, manualSubDAGs,
		ax, ay, az, adx, ady, adz, true);
	CHECK(manualHit.hit && manualHit.material == 21);

	if (g_failures != 0)
	{
		std::cerr << "EXAMPLE_FAILED with " << g_failures << " check(s)\n";
		return 1;
	}
	std::cout << "EXAMPLE_OK: continuous edit/pick loop ran with "
		<< context.preparationCount() << " cache preparation(s)\n";
	return 0;
}
