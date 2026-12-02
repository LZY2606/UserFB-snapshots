/***************************************************************************************************
* Cubiquity - A micro-voxel engine for games and other interactive applications                    *
*                                                                                                  *
* Written in 2023 by David Williams                                                                *
*                                                                                                  *
* To the extent possible under law, the author(s) have dedicated all copyright and related and     *
* neighboring rights to this software to the public domain worldwide. This software is distributed *
* without any warranty.                                                                            *
*                                                                                                  *
* You should have received a copy of the CC0 Public Domain Dedication along with this software.    *
* If not, see http://creativecommons.org/publicdomain/zero/1.0/.                                   *
***************************************************************************************************/
#ifndef CUBIQUITY_RAYTRACING_H
#define CUBIQUITY_RAYTRACING_H

#include "geometry.h"
#include "storage.h"

#include "geometry.h"

#include <array>
#include <cassert>
#include <climits>
#include <cstdint>
#include <fstream>
#include <string>
#include <unordered_map>
#include <vector>

#include <algorithm>
#include <cstdint>
#include <limits>
#include <numeric>

namespace Cubiquity
{
	using namespace Internals;

	typedef vec3f vec3;
	typedef vec3i ivec3;
	typedef vec3u uvec3;
	typedef vec3b bvec3;

	// This structure contains an explicit 'hit' member rather than relying on a sentinal value
	// such as a negative distance or a material of zero. I have found this simplifies the code
	// and we might want to skip material identification anyway (if traversal is stopped early
	// due to LOD). There is some redundancy storing both the distance and the position, but we
	// get the former basically for free as we traverse and the latter is very often useful.
	struct RayVolumeIntersection
	{
		bool hit;
		double distance;
		uint material;
		vec3 position;
		vec3 normal;
	};

	struct SubDAG
	{
		ivec3 lowerBound;
		i32 nodeHeight;

		uint padding0;
		uint nodeIndex;
		uint padding1, padding2;
	};

	typedef std::array<SubDAG, 8> SubDAGArray;

	SubDAGArray findSubDAGs(const Internals::NodeStore& nodes, u32 rootNodeIndex);

	const float MAX_FOOTPRINT_DISABLED = -1.0f;
	RayVolumeIntersection intersectVolume(const Volume& volume, const SubDAGArray& subDAGs,
		float ray_orig_x, float ray_orig_y, float ray_orig_z,
		float ray_dir_x, float ray_dir_y, float ray_dir_z,
		bool computeSurfaceProperties, float maxFootprint = MAX_FOOTPRINT_DISABLED);
	RayVolumeIntersection intersectVolume(const Volume& volume, const SubDAGArray& subDAGs, Ray3f ray, bool computeSurfaceProperties, float maxFootprint = MAX_FOOTPRINT_DISABLED);

	// Owns a cached SubDAGArray for one Volume and drives the epoch-based cache
	// invalidation used by the intersectVolume() overloads below.
	//
	// The caller keeps the context alive (and the Volume must outlive its last
	// use of it). It is default-constructible and starts unbound: the first
	// query prepares the cache, and it is prepared again only when the context
	// is rebound to a different Volume or that Volume's revision has advanced
	// (see Volume::revision()). Consecutive queries against an unchanged Volume
	// reuse the cached SubDAGArray, so a steady render/pick loop pays the
	// findSubDAGs() cost once per editing epoch rather than once per ray.
	//
	// Node indices alone are not a sufficient change marker: edits can modify
	// nodes in place and compaction can remap a root to the same number it had
	// before. The revision is therefore advanced conservatively by every public
	// editing operation; multiple edits followed by a single query still prepare
	// exactly once.
	class RaycastContext
	{
	public:
		RaycastContext() = default;

		// Returns the cached SubDAGArray, rebuilding it when necessary.
		const SubDAGArray& ensurePrepared(const Volume& volume)
		{
			if (mVolume != &volume || mRevision != volume.revision())
			{
				mSubDAGs = findSubDAGs(Internals::getNodes(volume), Internals::getRootNodeIndex(volume));
				mVolume = &volume;
				mRevision = volume.revision();
				++mPreparationCount;
			}
			return mSubDAGs;
		}

		// Number of times the cache has actually been (re)built.
		u64 preparationCount() const { return mPreparationCount; }

		// The Volume currently bound to this context (nullptr before first use).
		const Volume* boundVolume() const { return mVolume; }

	private:
		const Volume* mVolume = nullptr;
		u64 mRevision = std::numeric_limits<u64>::max(); // Force preparation on first query.
		SubDAGArray mSubDAGs{};
		u64 mPreparationCount = 0;
	};

	// Convenience overloads which obtain the SubDAGArray from a caller-owned
	// RaycastContext instead of requiring the caller to run findSubDAGs(). The
	// parameter lists match the manual SubDAGArray overloads apart from the
	// cache argument; both the six-float and Ray3f entry points are provided.
	RayVolumeIntersection intersectVolume(const Volume& volume, RaycastContext& context,
		float ray_orig_x, float ray_orig_y, float ray_orig_z,
		float ray_dir_x, float ray_dir_y, float ray_dir_z,
		bool computeSurfaceProperties, float maxFootprint = MAX_FOOTPRINT_DISABLED);
	RayVolumeIntersection intersectVolume(const Volume& volume, RaycastContext& context, Ray3f ray,
		bool computeSurfaceProperties, float maxFootprint = MAX_FOOTPRINT_DISABLED);

	RayVolumeIntersection traceRayRef(Volume& volume,
		float ray_orig_x, float ray_orig_y, float ray_orig_z,
		float ray_dir_x, float ray_dir_y, float ray_dir_z);
	RayVolumeIntersection traceRayRef(Volume& volume, Ray3f ray);
}

#endif // CUBIQUITY_RAYTRACING_H
