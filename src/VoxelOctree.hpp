/*
Copyright (c) 2013 Benedikt Bitterli

This software is provided 'as-is', without any express or implied
warranty. In no event will the authors be held liable for any damages
arising from the use of this software.

Permission is granted to anyone to use this software for any purpose,
including commercial applications, and to alter it and redistribute it
freely, subject to the following restrictions:

   1. The origin of this software must not be misrepresented; you must not
   claim that you wrote the original software. If you use this software
   in a product, an acknowledgment in the product documentation would be
   appreciated but is not required.

   2. Altered source versions must be plainly marked as such, and must not be
   misrepresented as being the original software.

   3. This notice may not be removed or altered from any source
   distribution.
*/

#ifndef VOXELOCTREE_HPP_
#define VOXELOCTREE_HPP_

#include "math/Vec3.hpp"

#include "ChunkedAllocator.hpp"
#include "IntTypes.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

class VoxelData;

// Accounting for the parallel raw->SVO build. All byte counts refer to the
// transient input-cache arrays only (shared top occupancy LUT, per-worker low
// LUTs and destructive voxel windows); the finished octree and any descriptor
// merge buffers are excluded.
struct BuildStats {
    // Number of times the whole-volume occupancy (top) LUT was pre-scanned.
    // The parallel raw builder scans it exactly once and then shares it read-only.
    uint64 topLutBuilds;

    // Number of distinct worker threads that actually read at least one voxel
    // block and built at least one subtree. Requested thread count is not used.
    unsigned workersUsed;

    // Real peak number of bytes occupied simultaneously by the top LUT, the
    // per-worker low LUTs and the per-worker voxel windows.
    uint64 peakInputCacheBytes;

    BuildStats() : topLutBuilds(0), workersUsed(0), peakInputCacheBytes(0) {}
};

class VoxelOctree {
    static const int32 MaxScale = 23;

    uint64 _octreeSize;
    std::unique_ptr<uint32[]> _octree;

    VoxelData *_voxels;
    Vec3 _center;

    uint64 buildOctree(ChunkedAllocator<uint32> &allocator, int x, int y, int z, int size, uint64 descriptorIndex);

public:
    VoxelOctree(const char *path);
    VoxelOctree(VoxelData *voxels);

    // Build an SVO directly from a raw voxel file: three int32 dimensions
    // (width, height, depth) followed by width*height*depth uint32 materials,
    // where 0 means empty. The top occupancy LUT is pre-scanned once and shared;
    // `workers` (must be > 0) is the maximum number of subtree builder threads.
    // `cacheBytes` bounds the combined live size of the shared top LUT and the
    // per-worker low LUT/window arrays. Throws std::invalid_argument for
    // workers == 0 or when the budget cannot hold the shared top LUT plus at
    // least one worker window. PLY input still uses the VoxelData/PlyLoader path.
    VoxelOctree(const char *rawPath, size_t cacheBytes, unsigned workers, BuildStats *stats = nullptr);

    void save(const char *path);
    bool raymarch(const Vec3 &o, const Vec3 &d, float rayScale, uint32 &normal, float &t);

    Vec3 center() const {
        return _center;
    }
};

#endif /* VOXELOCTREE_HPP_ */
