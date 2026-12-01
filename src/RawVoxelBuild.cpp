/*
Parallel raw-voxel -> SVO builder for VoxelOctree.

The raw format is the same one VoxelData reads: three int32 dimensions
(width, height, depth) followed by width*height*depth uint32 materials,
with 0 meaning empty.

Design
------
* The occupancy "top" LUT over cache-block resolution is pre-scanned exactly
  once from the file (streaming B^3 windows, never a dense copy) and is then
  shared read-only by the single-threaded upper-tree serialization.
* Every non-empty cache block (cube of side B = 2^L) is an independent
  subtree task. A fixed pool of at most `workers` threads drains a shared task
  counter; each worker owns its own FILE position, destructive voxel window
  and private low LUT. No thread is ever spawned per node.
* Each block subtree is serialized with the exact same recursion, child order
  and offset/flag arithmetic as VoxelOctree::buildOctree into a private
  ChunkedAllocator. Its raw append stream and insertion list are then replayed
  into one global ChunkedAllocator in canonical child order on the main
  thread. Indices are remapped by a constant fragment shift; the upper tree
  runs the unchanged fixup logic, so the finalized word sequence (including
  0x10000 group spans and 0x20000 extended addresses) is identical to the
  serial build and independent of task completion order and worker count.
*/

#include "VoxelOctree.hpp"
#include "Util.hpp"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <exception>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <vector>

namespace {

static const uint64_t kU64Max = ~uint64_t(0);

uint64_t hierarchicalCells(int levels) {
    uint64_t result = 0;
    uint64_t size = 1;
    for (int i = 0; i < levels; ++i) {
        if (result > kU64Max - size) return kU64Max;
        result += size;
        if (size > kU64Max / 8) size = kU64Max;
        else size *= 8;
    }
    return result;
}

// Bytes of the finest low-LUT level grid / voxel window for exponent L.
uint64_t lowLutBytes(int L) {
    return hierarchicalCells(L);
}

uint64_t windowBytes(int L) {
    if (3 * L >= 62) return kU64Max;
    return uint64_t(4) << (3 * L); // 2^(3L) uint32 voxels
}

uint64_t topLutBytes(int H, int L) {
    return hierarchicalCells(H - L + 1);
}

inline size_t lutIndex(int level, int x, int y, int z) {
    return size_t(x) + (size_t(y) << level) + (size_t(z) << (2 * level));
}

void linkHierarchicalTables(uint8_t *base, int levels, std::vector<uint8_t *> &table) {
    table.clear();
    size_t offset = 0;
    size_t size = 1;
    for (int i = 0; i < levels; ++i) {
        table.push_back(base + offset);
        offset += size;
        size *= 8;
    }
}

// Serial equivalent of VoxelData::upsampleLutLevel (the shared read path must
// not depend on the global thread pool).
void upsampleHierarchy(std::vector<uint8_t *> &table, int levels) {
    for (int l = levels - 2; l >= 0; --l) {
        int size = 2 << l;
        uint8_t *dst = table[l];
        const uint8_t *src = table[l + 1];
        for (int z = 0; z < size; z += 2) {
            for (int y = 0; y < size; y += 2) {
                for (int x = 0; x < size; x += 2) {
                    int value =
                        src[lutIndex(l + 1, x,     y,     z)] |
                        src[lutIndex(l + 1, x + 1, y,     z)] |
                        src[lutIndex(l + 1, x,     y + 1, z)] |
                        src[lutIndex(l + 1, x + 1, y + 1, z)] |
                        src[lutIndex(l + 1, x,     y,     z + 1)] |
                        src[lutIndex(l + 1, x + 1, y,     z + 1)] |
                        src[lutIndex(l + 1, x,     y + 1, z + 1)] |
                        src[lutIndex(l + 1, x + 1, y + 1, z + 1)];
                    dst[lutIndex(l, x >> 1, y >> 1, z >> 1)] = (value != 0);
                }
            }
        }
    }
}

struct RawHeader {
    int w, h, d;
    int vw, vh, vd; // round-to-pow2 virtual extents
    int side;       // max(vw, vh, vd) == 2^H
    int H;          // log2(side)
};

bool readRawHeader(const char *path, RawHeader &hdr) {
    FILE *fp = std::fopen(path, "rb");
    if (!fp) return false;
    int32_t w = 0, h = 0, d = 0;
    bool ok = std::fread(&w, sizeof(int32_t), 1, fp) == 1 &&
              std::fread(&h, sizeof(int32_t), 1, fp) == 1 &&
              std::fread(&d, sizeof(int32_t), 1, fp) == 1;
    std::fclose(fp);
    if (!ok || w <= 0 || h <= 0 || d <= 0) return false;
    hdr.w = w; hdr.h = h; hdr.d = d;
    hdr.vw = roundToPow2(w);
    hdr.vh = roundToPow2(h);
    hdr.vd = roundToPow2(d);
    hdr.side = std::max(hdr.vw, std::max(hdr.vh, hdr.vd));
    hdr.H = findHighestBit(uint32_t(hdr.side));
    return true;
}

// Read a packed w*h*d uint32 block starting at absolute (bx,by,bz) into dst,
// whose rows are packed with stride w (matching VoxelData::cacheData). The
// destination is expected to be zero-initialized so short/tail reads stay zero.
void readBlockRows(FILE *fp, const RawHeader &hdr,
                   int bx, int by, int bz, int bw, int bh, int bd,
                   uint32_t *dst) {
    const uint64_t headerBytes = 3 * sizeof(int32_t);
    const uint64_t zStride = uint64_t(hdr.h) * hdr.w;
    const uint64_t yStride = uint64_t(hdr.w);
    for (int z = 0; z < bd; ++z) {
        for (int y = 0; y < bh; ++y) {
            uint64_t offset = headerBytes +
                (uint64_t(bx) + yStride * uint64_t(by + y) + zStride * uint64_t(bz + z)) *
                    sizeof(uint32_t);
#if defined(_MSC_VER)
            _fseeki64(fp, (long long)offset, SEEK_SET);
#elif defined(__APPLE__)
            fseeko(fp, (off_t)offset, SEEK_SET);
#else
            fseeko64(fp, (off64_t)offset, SEEK_SET);
#endif
            size_t got = std::fread(dst + size_t(y + z * bh) * bw,
                                     sizeof(uint32_t), size_t(bw), fp);
            (void)got; // zeroed destination covers any short read
        }
    }
}

struct TopIndex {
    int L;
    int topLevels;
    uint64_t bytes;
    std::unique_ptr<uint8_t[]> data;
    std::vector<uint8_t *> table;
};

struct BlockTask {
    int ox, oy, oz; // aligned block origin (absolute voxel coords)
};

struct CellKey {
    int x, y, z;
    bool operator==(const CellKey &other) const {
        return x == other.x && y == other.y && z == other.z;
    }
};

struct CellKeyHash {
    size_t operator()(const CellKey &k) const {
        uint64_t h = (uint64_t(uint32_t(k.x)) * 0x9e3779b97f4a7c15ULL) ^
                     (uint64_t(uint32_t(k.y)) * 0xbf58476d1ce4e5b9ULL) ^
                     (uint64_t(uint32_t(k.z)) * 0x94d049bb133111ebULL);
        h ^= h >> 30; h *= 0xbf58476d1ce4e5b9ULL; h ^= h >> 27;
        h *= 0x94d049bb133111ebULL; h ^= h >> 31;
        return size_t(h);
    }
};

// One full-file occupancy pre-scan over B^3 blocks. Builds the shared
// hierarchical top LUT and the list of non-empty block tasks.
TopIndex buildSharedTopLut(const char *path, const RawHeader &hdr, int L,
                           std::vector<BlockTask> &tasks,
                           std::unordered_map<CellKey, size_t, CellKeyHash> &taskByCell) {
    const int B = 1 << L;
    TopIndex top;
    top.L = L;
    top.topLevels = hdr.H - L + 1;
    top.bytes = topLutBytes(hdr.H, L);
    top.data.reset(new uint8_t[size_t(top.bytes)]());
    linkHierarchicalTables(top.data.get(), top.topLevels, top.table);

    FILE *fp = std::fopen(path, "rb");
    if (!fp) throw std::runtime_error("VoxelOctree raw build: cannot reopen raw file for pre-scan");

    std::unique_ptr<uint32_t[]> scanWindow(new uint32_t[size_t(1) << (3 * L)]);
    const int finestLevel = top.topLevels - 1;

    for (int z = 0; z < hdr.vd; z += B) {
        for (int y = 0; y < hdr.vh; y += B) {
            for (int x = 0; x < hdr.vw; x += B) {
                int bw = std::min(B, hdr.w - x);
                int bh = std::min(B, hdr.h - y);
                int bd = std::min(B, hdr.d - z);
                if (bw <= 0 || bh <= 0 || bd <= 0) continue;

                std::memset(scanWindow.get(), 0,
                            size_t(bw) * size_t(bh) * size_t(bd) * sizeof(uint32_t));
                readBlockRows(fp, hdr, x, y, z, bw, bh, bd, scanWindow.get());

                bool occupied = false;
                size_t count = size_t(bw) * size_t(bh) * size_t(bd);
                for (size_t i = 0; i < count; ++i) {
                    if (scanWindow[i]) { occupied = true; break; }
                }
                if (occupied) {
                    int cx = x >> L, cy = y >> L, cz = z >> L;
                    top.table[finestLevel][lutIndex(finestLevel, cx, cy, cz)] = 1;
                    size_t id = tasks.size();
                    tasks.push_back(BlockTask{x, y, z});
                    taskByCell[CellKey{cx, cy, cz}] = id;
                }
            }
        }
    }
    std::fclose(fp);

    upsampleHierarchy(top.table, top.topLevels);
    return top;
}

// Per-worker private read state: own FILE position, destructive window and
// low LUT. Owned by one worker thread and reused across its tasks.
struct WorkerContext {
    unsigned wid;
    FILE *fp;
    int L;
    int B;
    std::unique_ptr<uint32_t[]> window;
    std::unique_ptr<uint8_t[]> lowLut;
    std::vector<uint8_t *> lowTable;
    uint64_t lowBytes;
    uint64_t winBytes;

    // Current block window geometry (absolute origin and clamped real extent).
    int bx, by, bz;
    int bw, bh, bd;

    WorkerContext() : wid(0), fp(0), L(0), B(1), lowBytes(0), winBytes(0),
                       bx(0), by(0), bz(0), bw(0), bh(0), bd(0) {}
    ~WorkerContext() { if (fp) std::fclose(fp); }

    void open(const char *path, int L_, uint64_t lowBytes_, uint64_t winBytes_) {
        L = L_; B = 1 << L; lowBytes = lowBytes_; winBytes = winBytes_;
        fp = std::fopen(path, "rb");
        if (!fp) throw std::runtime_error("VoxelOctree raw build: worker cannot open raw file");
        window.reset(new uint32_t[size_t(winBytes / sizeof(uint32_t))]);
        lowLut.reset(new uint8_t[size_t(lowBytes)]());
        linkHierarchicalTables(lowLut.get(), L, lowTable);
    }

    void loadBlock(const RawHeader &hdr, const BlockTask &task) {
        bx = task.ox; by = task.oy; bz = task.oz;
        bw = std::min(B, hdr.w - bx);
        bh = std::min(B, hdr.h - by);
        bd = std::min(B, hdr.d - bz);
        if (bw <= 0 || bh <= 0 || bd <= 0)
            throw std::runtime_error("VoxelOctree raw build: block outside input dimensions");

        std::memset(window.get(), 0, size_t(B) * size_t(B) * size_t(B) * sizeof(uint32_t));
        readBlockRows(fp, hdr, bx, by, bz, bw, bh, bd, window.get());

        // Rebuild the private low LUT from this window. Clearing first keeps the
        // reused array correct across window swaps; the base partition walks all
        // z slices (including an odd trailing layer) directly.
        std::memset(lowLut.get(), 0, size_t(lowBytes));
        int finest = L - 1;
        for (int z = 0; z < bd; ++z) {
            for (int y = 0; y < bh; ++y) {
                for (int x = 0; x < bw; ++x) {
                    uint32_t voxel = window[size_t(x) + size_t(bw) * (size_t(y) + size_t(bh) * z)];
                    if (voxel)
                        lowTable[finest][lutIndex(finest, x / 2, y / 2, z / 2)] = 1;
                }
            }
        }
        upsampleHierarchy(lowTable, L);
    }

    inline uint32_t getVoxel(int gx, int gy, int gz) const {
        // Coordinates are absolute; the window covers the block's clamped real
        // extent, so tail/padding positions outside it read as empty.
        int lx = gx - bx, ly = gy - by, lz = gz - bz;
        if (lx < 0 || ly < 0 || lz < 0 || lx >= bw || ly >= bh || lz >= bd)
            return 0;
        return window[size_t(lx) + size_t(bw) * (size_t(ly) + size_t(bh) * lz)];
    }

    inline uint32_t getVoxelDestructive(int gx, int gy, int gz) {
        int lx = gx - bx, ly = gy - by, lz = gz - bz;
        if (lx < 0 || ly < 0 || lz < 0 || lx >= bw || ly >= bh || lz >= bd)
            return 0;
        size_t idx = size_t(lx) + size_t(bw) * (size_t(ly) + size_t(bh) * lz);
        uint32_t value = window[idx];
        if (value) window[idx] = 0;
        return value;
    }

    // Mirrors VoxelData::cubeContainsVoxelsDestructive for cubes smaller than
    // the cache block (the block root's children and below).
    inline bool cubeContainsDestructive(const RawHeader &hdr, int gx, int gy, int gz, int size) {
        if (gx >= hdr.w || gy >= hdr.h || gz >= hdr.d)
            return false;
        int bit = findHighestBit(uint32_t(size));
        if (size == 1)
            return getVoxel(gx, gy, gz) != 0;
        int level = L - bit;
        int lx = (gx - bx) >> bit;
        int ly = (gy - by) >> bit;
        int lz = (gz - bz) >> bit;
        uint8_t &cell = lowTable[level][lutIndex(level, lx, ly, lz)];
        uint8_t value = cell;
        cell = 0; // consume: each cube is visited exactly once
        return value != 0;
    }
};

struct Fragment {
    std::vector<uint32_t> raw;
    struct Insertion { size_t index; uint32_t value; };
    std::vector<Insertion> insertions;
};

// Exact adaptation of VoxelOctree::buildOctree for one cache-block subtree,
// reading through the worker's private window/LUT instead of a shared VoxelData.
uint64_t buildBlockRec(ChunkedAllocator<uint32> &allocator, WorkerContext &ctx,
                       const RawHeader &hdr, int x, int y, int z, int size,
                       uint64_t descriptorIndex) {
    int halfSize = size >> 1;

    int posX[] = {x + halfSize, x, x + halfSize, x, x + halfSize, x, x + halfSize, x};
    int posY[] = {y + halfSize, y + halfSize, y, y, y + halfSize, y + halfSize, y, y};
    int posZ[] = {z + halfSize, z + halfSize, z + halfSize, z + halfSize, z, z, z, z};

    uint64_t childOffset = uint64_t(allocator.size()) - descriptorIndex;

    int childCount = 0;
    int childIndices[8];
    uint32_t childMask = 0;
    for (int i = 0; i < 8; i++) {
        if (ctx.cubeContainsDestructive(hdr, posX[i], posY[i], posZ[i], halfSize)) {
            childMask |= 128 >> i;
            childIndices[childCount++] = i;
        }
    }

    bool hasLargeChildren = false;
    uint32_t leafMask;
    if (halfSize == 1) {
        leafMask = 0;
        for (int i = 0; i < childCount; i++) {
            int idx = childIndices[childCount - i - 1];
            allocator.pushBack(ctx.getVoxelDestructive(posX[idx], posY[idx], posZ[idx]));
        }
    } else {
        leafMask = childMask;
        for (int i = 0; i < childCount; i++)
            allocator.pushBack(0);

        uint64_t grandChildOffsets[8];
        uint64_t delta = 0;
        uint64_t insertionCount = allocator.insertionCount();
        for (int i = 0; i < childCount; i++) {
            int idx = childIndices[childCount - i - 1];
            grandChildOffsets[i] = delta + buildBlockRec(allocator, ctx, hdr,
                posX[idx], posY[idx], posZ[idx], halfSize,
                descriptorIndex + childOffset + i);
            delta += allocator.insertionCount() - insertionCount;
            insertionCount = allocator.insertionCount();
            if (grandChildOffsets[i] > 0x3FFF)
                hasLargeChildren = true;
        }

        for (int i = 0; i < childCount; i++) {
            uint64_t childIndex = descriptorIndex + childOffset + i;
            uint64_t offset = grandChildOffsets[i];
            if (hasLargeChildren) {
                offset += childCount - i;
                allocator.insert(size_t(childIndex + 1), uint32_t(offset));
                allocator[size_t(childIndex)] |= 0x20000;
                offset >>= 32;
            }
            allocator[size_t(childIndex)] |= uint32_t(offset << 18);
        }
    }

    allocator[size_t(descriptorIndex)] = (childMask << 8) | leafMask;
    if (hasLargeChildren)
        allocator[size_t(descriptorIndex)] |= 0x10000;

    return childOffset;
}

void buildFragment(const BlockTask &task, WorkerContext &ctx, const RawHeader &hdr,
                   Fragment &out) {
    ctx.loadBlock(hdr, task);

    ChunkedAllocator<uint32> allocator;
    allocator.pushBack(0); // block root descriptor slot at local index 0
    buildBlockRec(allocator, ctx, hdr, task.ox, task.oy, task.oz, ctx.B, 0);

    allocator.exportRaw(out.raw);
    std::vector<ChunkedAllocator<uint32>::ExportedInsertion> inserted =
        allocator.exportInsertions();
    out.insertions.reserve(inserted.size());
    for (size_t i = 0; i < inserted.size(); ++i)
        out.insertions.push_back(Fragment::Insertion{inserted[i].index, inserted[i].value});
}

// Replay a finished fragment into the global allocator at the reserved block
// root slot D. Returns the block build's entry childOffset (the value the
// inline serial recursion would have returned to its parent).
uint64_t injectFragment(ChunkedAllocator<uint32> &global, const Fragment &frag, uint64_t D) {
    uint64_t entrySize = uint64_t(global.size());
    uint64_t blockReturn = entrySize - D;

    // The fragment's raw word 0 is the block root descriptor (mask + group flag,
    // offset field left for the upper fixup). The global slot D is the reserved
    // zero from the parent's child-slot push.
    global[size_t(D)] = frag.raw[0];

    size_t rawBase = global.size(); // global raw index of fragment raw word 1
    for (size_t k = 1; k < frag.raw.size(); ++k)
        global.pushBack(frag.raw[k]);

    for (size_t i = 0; i < frag.insertions.size(); ++i) {
        const Fragment::Insertion &ins = frag.insertions[i];
        size_t mappedIndex;
        if (ins.index == 0)
            mappedIndex = size_t(D);
        else
            mappedIndex = rawBase + (ins.index - 1);
        global.insert(mappedIndex, ins.value);
    }

    return blockReturn;
}

struct UpperBuildEnv {
    const TopIndex &top;
    const std::unordered_map<CellKey, size_t, CellKeyHash> &taskByCell;
    const std::vector<BlockTask> &tasks;
    const std::vector<Fragment> &fragments;
    int L;
    int B;
};

inline bool topCubeOccupied(const TopIndex &top, const RawHeader &hdr,
                            int x, int y, int z, int size) {
    if (x >= hdr.w || y >= hdr.h || z >= hdr.d)
        return false;
    int bit = findHighestBit(uint32_t(size));
    int level = hdr.H - bit;
    int lx = x >> bit, ly = y >> bit, lz = z >> bit;
    return top.table[level][lutIndex(level, lx, ly, lz)] != 0;
}

// Upper-tree serialization: identical recursion/fixup to
// VoxelOctree::buildOctree, but occupancy above the block boundary comes from
// the shared read-only top LUT and block subtrees are injected as fragments.
uint64_t buildUpperRec(ChunkedAllocator<uint32> &allocator, const UpperBuildEnv &env,
                       const RawHeader &hdr, int x, int y, int z, int size,
                       uint64_t descriptorIndex) {
    int halfSize = size >> 1;

    int posX[] = {x + halfSize, x, x + halfSize, x, x + halfSize, x, x + halfSize, x};
    int posY[] = {y + halfSize, y + halfSize, y, y, y + halfSize, y + halfSize, y, y};
    int posZ[] = {z + halfSize, z + halfSize, z + halfSize, z + halfSize, z, z, z, z};

    uint64_t childOffset = uint64_t(allocator.size()) - descriptorIndex;

    int childCount = 0;
    int childIndices[8];
    uint32_t childMask = 0;
    for (int i = 0; i < 8; i++) {
        if (topCubeOccupied(env.top, hdr, posX[i], posY[i], posZ[i], halfSize)) {
            childMask |= 128 >> i;
            childIndices[childCount++] = i;
        }
    }

    bool hasLargeChildren = false;
    uint32_t leafMask = childMask; // all upper nodes are internal descriptors
    for (int i = 0; i < childCount; i++)
        allocator.pushBack(0);

    uint64_t grandChildOffsets[8];
    uint64_t delta = 0;
    uint64_t insertionCount = allocator.insertionCount();
    for (int i = 0; i < childCount; i++) {
        int idx = childIndices[childCount - i - 1];
        int cx = posX[idx], cy = posY[idx], cz = posZ[idx];
        uint64_t childDescriptor = descriptorIndex + childOffset + i;
        uint64_t returnedOffset;

        if (halfSize == env.B) {
            CellKey key{cx >> env.L, cy >> env.L, cz >> env.L};
            std::unordered_map<CellKey, size_t, CellKeyHash>::const_iterator it =
                env.taskByCell.find(key);
            if (it == env.taskByCell.end())
                throw std::runtime_error("VoxelOctree raw build: missing block fragment");
            returnedOffset = injectFragment(allocator, env.fragments[it->second],
                                             childDescriptor);
        } else {
            returnedOffset = buildUpperRec(allocator, env, hdr,
                                           cx, cy, cz, halfSize, childDescriptor);
        }

        grandChildOffsets[i] = delta + returnedOffset;
        delta += allocator.insertionCount() - insertionCount;
        insertionCount = allocator.insertionCount();
        if (grandChildOffsets[i] > 0x3FFF)
            hasLargeChildren = true;
    }

    for (int i = 0; i < childCount; i++) {
        uint64_t childIndex = descriptorIndex + childOffset + i;
        uint64_t offset = grandChildOffsets[i];
        if (hasLargeChildren) {
            offset += childCount - i;
            allocator.insert(size_t(childIndex + 1), uint32_t(offset));
            allocator[size_t(childIndex)] |= 0x20000;
            offset >>= 32;
        }
        allocator[size_t(childIndex)] |= uint32_t(offset << 18);
    }

    allocator[size_t(descriptorIndex)] = (childMask << 8) | leafMask;
    if (hasLargeChildren)
        allocator[size_t(descriptorIndex)] |= 0x10000;

    return childOffset;
}

unsigned popcount64(uint64_t v) {
    unsigned c = 0;
    while (v) { c += unsigned(v & 1); v >>= 1; }
    return c;
}

} // namespace

VoxelOctree::VoxelOctree(const char *rawPath, size_t cacheBytes, unsigned workers,
                         BuildStats *stats)
    : _octreeSize(0), _octree(), _voxels(0), _center() {
    if (workers == 0)
        throw std::invalid_argument("VoxelOctree raw build: workers must be positive");
    if (rawPath == 0)
        throw std::invalid_argument("VoxelOctree raw build: rawPath must not be null");

    BuildStats localStats;
    BuildStats &st = stats ? *stats : localStats;
    st.topLutBuilds = 0;
    st.workersUsed = 0;
    st.peakInputCacheBytes = 0;

    RawHeader hdr;
    if (!readRawHeader(rawPath, hdr))
        throw std::invalid_argument(
            std::string("VoxelOctree raw build: cannot read raw header from ") + rawPath);

    if (hdr.H < 1)
        throw std::invalid_argument("VoxelOctree raw build: raw volume is too small (need at least 2^1 per axis)");

    const uint64_t budget = uint64_t(cacheBytes);

    // Choose the largest cache exponent L whose shared top LUT plus the
    // per-worker low LUT/window arrays of the requested pool fit the budget.
    // If the full worker count does not fit at any L, shrink the pool to the
    // largest count that does (at least one window). The serialized tree is
    // geometry-driven and independent of L, so this choice never changes bytes.
    int chosenL = -1;
    unsigned chosenPool = 0;
    for (int L = hdr.H; L >= 1; --L) {
        uint64_t top = topLutBytes(hdr.H, L);
        uint64_t worker = lowLutBytes(L) + windowBytes(L);
        if (top != kU64Max && worker != kU64Max &&
            top + uint64_t(workers) * worker <= budget) {
            chosenL = L;
            chosenPool = workers;
            break;
        }
    }
    if (chosenL < 0) {
        for (int L = hdr.H; L >= 1; --L) {
            uint64_t top = topLutBytes(hdr.H, L);
            uint64_t worker = lowLutBytes(L) + windowBytes(L);
            if (top == kU64Max || worker == kU64Max) continue;
            if (top + worker <= budget) {
                chosenL = L;
                uint64_t available = budget - top;
                uint64_t pool = available / worker;
                chosenPool = unsigned(std::min<uint64_t>(workers, std::max<uint64_t>(1, pool)));
                break;
            }
        }
    }
    if (chosenL < 0 || chosenPool == 0) {
        throw std::invalid_argument(
            "VoxelOctree raw build: cacheBytes is too small to hold the shared top LUT "
            "and at least one worker low LUT plus voxel window");
    }
    // Keep the worker-id bitmap and thread count bounded.
    chosenPool = std::min<unsigned>(chosenPool, 64u);

    const int L = chosenL;
    const unsigned poolW = chosenPool;
    const uint64_t lowBytes = lowLutBytes(L);
    const uint64_t winBytes = windowBytes(L);

    // Single full-file occupancy pre-scan; the top LUT is shared read-only.
    std::vector<BlockTask> tasks;
    std::unordered_map<CellKey, size_t, CellKeyHash> taskByCell;
    TopIndex top = buildSharedTopLut(rawPath, hdr, L, tasks, taskByCell);
    st.topLutBuilds = 1;

    st.peakInputCacheBytes = top.bytes + uint64_t(poolW) * (lowBytes + winBytes);

    // One private read context per pool thread (arrays stay alive for the pool).
    std::vector<std::unique_ptr<WorkerContext> > contexts(poolW);
    for (unsigned w = 0; w < poolW; ++w) {
        contexts[w].reset(new WorkerContext());
        contexts[w]->wid = w;
        contexts[w]->open(rawPath, L, lowBytes, winBytes);
    }

    std::vector<Fragment> fragments(tasks.size());
    std::atomic<size_t> nextTask(0);
    std::atomic<uint64_t> usedMask(0);
    std::vector<std::exception_ptr> workerErrors(poolW);

    // Release every pool thread from the same point so the first task claims
    // are distributed across the pool instead of one fast thread draining the
    // queue before its peers are scheduled.
    std::mutex startMutex;
    std::condition_variable startCond;
    bool startGo = false;

    auto workerLoop = [&](unsigned wid, WorkerContext &ctx) {
        try {
            if (poolW > 1) {
                std::unique_lock<std::mutex> startLock(startMutex);
                startCond.wait(startLock, [&] { return startGo; });
            }
            for (;;) {
                size_t t = nextTask.fetch_add(1, std::memory_order_relaxed);
                if (t >= tasks.size()) break;
                buildFragment(tasks[t], ctx, hdr, fragments[t]);
                usedMask.fetch_or(uint64_t(1) << wid, std::memory_order_relaxed);
            }
        } catch (...) {
            workerErrors[wid] = std::current_exception();
        }
    };

    if (poolW == 1) {
        workerLoop(0, *contexts[0]);
    } else {
        std::vector<std::thread> threads;
        threads.reserve(poolW);
        for (unsigned w = 0; w < poolW; ++w)
            threads.emplace_back(workerLoop, w, std::ref(*contexts[w]));
        {
            std::lock_guard<std::mutex> startLock(startMutex);
            startGo = true;
        }
        startCond.notify_all();
        for (size_t i = 0; i < threads.size(); ++i)
            threads[i].join();
    }

    for (unsigned w = 0; w < poolW; ++w) {
        if (workerErrors[w])
            std::rethrow_exception(workerErrors[w]);
    }

    st.workersUsed = popcount64(usedMask.load(std::memory_order_relaxed));

    // Canonical merge into one global allocator, replaying fragments in the
    // deterministic DFS order driven by the upper tree's childMask traversal.
    ChunkedAllocator<uint32> octreeAllocator;
    octreeAllocator.pushBack(0);

    if (L == hdr.H) {
        // The whole virtual root is one cache block (or the volume is empty).
        if (!tasks.empty()) {
            if (tasks.size() != 1)
                throw std::runtime_error("VoxelOctree raw build: unexpected root block count");
            injectFragment(octreeAllocator, fragments[0], 0);
        }
    } else {
        UpperBuildEnv env{top, taskByCell, tasks, fragments, L, 1 << L};
        buildUpperRec(octreeAllocator, env, hdr, 0, 0, 0, hdr.side, 0);
    }

    // Match VoxelOctree(VoxelData*)'s root offset patch (root child block at 1).
    octreeAllocator[0] |= uint32(1u << 18);

    _octreeSize = octreeAllocator.size() + octreeAllocator.insertionCount();
    _octree = octreeAllocator.finalize();
    _center = Vec3(float(hdr.w) * 0.5f / float(hdr.side),
                   float(hdr.h) * 0.5f / float(hdr.side),
                   float(hdr.d) * 0.5f / float(hdr.side));
}
