#pragma once

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <type_traits>
#include <utility>
#include <vector>

namespace mapbox {

namespace util {

template <std::size_t I, typename T>
struct nth {
    inline static typename std::tuple_element<I, T>::type get(const T& t) { return std::get<I>(t); };
};

} // namespace util

namespace detail {

template <typename N = uint32_t>
class Earcut {
public:
    std::vector<N> indices;
    std::size_t vertices = 0;

    template <typename Polygon>
    void operator()(const Polygon& points);

private:
    struct Node {
        // i is a (bits(N)-1)-wide field packed alongside the 1-bit steiner flag; mask index to that
        // width so it fits without a narrowing warning (a no-op for any real vertex index).
        Node(N index, double x_, double y_)
            : x(x_), y(y_), i(index & ((N(1) << (sizeof(N) * 8 - 1)) - 1)), steiner(0) {}
        Node(const Node&) = delete;
        Node& operator=(const Node&) = delete;
        Node(Node&&) = delete;
        Node& operator=(Node&&) = delete;

        const double x;
        const double y;

        // previous and next vertice nodes in a polygon ring
        Node* prev = nullptr;
        Node* next = nullptr;

        // z-order curve value
        int32_t z = 0;

        // original index in polygon
        const N i : (sizeof(N) * 8 - 1);

        // indicates whether this is a steiner point
        N steiner : 1;

        // previous and next nodes in z-order
        Node* prevZ = nullptr;
        Node* nextZ = nullptr;

        // the node whose outgoing edge is this node's outgoing edge's slit twin: splitPolygon
        // creates the two edges (a,b) and (b2,a2) over the same geometric segment together, and
        // they always sit in one index segment with (a,b) first in both ring and index order, so
        // a crossing tie between them resolves identically in every scan order. Mutual while the
        // edge is alive; cleared when either side's outgoing edge is rewired or removed.
        Node* slitTwin = nullptr;
    };

    // Cache-optimized Triangle structure for repeated geometric tests
    struct Triangle {
        const double ax, ay;
        const double bx, by;
        const double cx, cy;
        // triangle bounding box, used to cheaply reject most candidate points before the
        // full point-in-triangle test (which is 6 multiplies)
        const double minX, minY, maxX, maxY;

        Triangle(const Node* a, const Node* b, const Node* c)
            : ax(a->x),
              ay(a->y),
              bx(b->x),
              by(b->y),
              cx(c->x),
              cy(c->y),
              minX(std::min<double>(ax, std::min<double>(bx, cx))),
              minY(std::min<double>(ay, std::min<double>(by, cy))),
              maxX(std::max<double>(ax, std::max<double>(bx, cx))),
              maxY(std::max<double>(ay, std::max<double>(by, cy))) {}

        inline double area() const { return (by - ay) * (cx - bx) - (bx - ax) * (cy - by); }

        inline bool inBBox(double px, double py) const { return px >= minX && px <= maxX && py >= minY && py <= maxY; }

        inline bool containsPoint(double px, double py) const {
            return (cx - px) * (ay - py) >= (ax - px) * (cy - py) && (ax - px) * (by - py) >= (bx - px) * (ay - py) &&
                   (bx - px) * (cy - py) >= (cx - px) * (by - py);
        }

        // as containsPoint, but false when the point coincides with the triangle's first vertex (a)
        inline bool containsPointExceptFirst(double px, double py) const {
            return !(ax == px && ay == py) && containsPoint(px, py);
        }
    };

    template <typename Ring>
    Node* linkedList(const Ring& points, const bool clockwise);
    Node* filterPoints(Node* start, Node* end = nullptr);
    void earcutLinked(Node* ear);
    bool isEar(Node* ear);
    bool isEarHashed(Node* ear);
    Node* cureLocalIntersections(Node* start);
    void splitEarcut(Node* start);
    template <typename Polygon>
    Node* eliminateHoles(const Polygon& points, Node* outerNode);
    Node* eliminateHole(Node* hole, Node* outerNode);
    Node* findHoleBridge(Node* hole, Node* outerNode);
    void buildBlockIndex(std::size_t maxNodes, std::size_t numHoles);
    void indexSegment(Node* head, Node* stop);
    void growBlock(Node* head, Node* tail);
    Node* liveBlockHead(std::size_t b);
    Node* liveBlockStop(std::size_t b);
    Node* findHoleBridgeExact(Node* hole, Node* outerNode);
    Node* resolveTieExact(Node* hole, Node* outerNode, double targetX);
    bool sectorContainsSector(const Node* m, const Node* p);
    void indexCurve(Node* start);
    Node* sortLinked(Node* list);
    int32_t zOrder(const double x_, const double y_);
    Node* getLeftmost(Node* start);
    bool pointInTriangle(double ax, double ay, double bx, double by, double cx, double cy, double px, double py) const;
    bool isValidDiagonal(Node* a, Node* b);
    double area(const Node* p, const Node* q, const Node* r) const;
    bool equals(const Node* p1, const Node* p2);
    bool intersects(const Node* p1, const Node* q1, const Node* p2, const Node* q2, bool includeBoundary = true);
    bool onSegment(const Node* p, const Node* q, const Node* r);
    bool intersectsPolygon(const Node* a, const Node* b);
    bool locallyInside(const Node* a, const Node* b);
    bool middleInside(const Node* a, const Node* b);
    Node* splitPolygon(Node* a, Node* b);
    template <typename Point>
    Node* insertNode(std::size_t i, const Point& p, Node* last);
    void removeNode(Node* p);

    bool hashing;
    // set by filterPoints whenever it removes at least one node; read by earcutLinked's stall
    // handler to decide whether another clip pass is worth attempting before the costlier stages
    bool filteredOut = false;
    double minX, maxX;
    double minY, maxY;
    double inv_size = 0;

    template <typename T, typename Alloc = std::allocator<T>>
    class ObjectPool {
    public:
        ObjectPool(std::size_t blockSize_) : baseBlockSize(std::max<std::size_t>(blockSize_, 256)) {
            allocateNewBlock();
        }
        ~ObjectPool() { clear(); }
        template <typename... Args>
        T* construct(Args&&... args) {
            // If current block is full, move to next block or allocate new one
            if (currentIndex >= baseBlockSize) {
                currentBlockIndex++;
                if (currentBlockIndex < memoryBlocks.size()) {
                    // Reuse existing block
                    currentIndex = 0;
                } else {
                    // Allocate a new one
                    allocateNewBlock();
                }
            }

            T* object = memoryBlocks[currentBlockIndex].get() + currentIndex;
            alloc_traits::construct(alloc, object, std::forward<Args>(args)...);
            totalObjects++;
            currentIndex++;
            return object;
        }
        void clear() {
            // Destroy all objects, but keep blocks allocated for reuse
            std::size_t objectsDestroyed = 0;
            for (std::size_t blockIdx = 0; blockIdx < memoryBlocks.size() && objectsDestroyed < totalObjects;
                 ++blockIdx) {
                // check if we are in the last block
                std::size_t objectsInThisBlock = std::min(baseBlockSize, totalObjects - objectsDestroyed);
                for (std::size_t i = 0; i < objectsInThisBlock; ++i) {
                    T* object = memoryBlocks[blockIdx].get() + i;
                    alloc_traits::destroy(alloc, object);
                }
                objectsDestroyed += objectsInThisBlock;
            }
            // Reset to start from first block again
            currentBlockIndex = 0;
            currentIndex = 0;
            totalObjects = 0;
        }

    private:
        Alloc alloc;
        typedef typename std::allocator_traits<Alloc> alloc_traits;

        // Custom deleter that uses the allocator
        struct AllocDeleter {
            Alloc alloc;
            std::size_t capacity;
            void operator()(T* ptr) { alloc_traits::deallocate(alloc, ptr, capacity); }
        };

        std::vector<std::unique_ptr<T[], AllocDeleter>> memoryBlocks;
        std::size_t currentBlockIndex = 0;
        std::size_t currentIndex = 0;
        std::size_t totalObjects = 0;
        const std::size_t baseBlockSize;

        void allocateNewBlock() {
            T* rawMemory = alloc_traits::allocate(alloc, baseBlockSize);
            auto newBlock = std::unique_ptr<T[], AllocDeleter>(rawMemory, AllocDeleter{alloc, baseBlockSize});
            memoryBlocks.push_back(std::move(newBlock));
            currentBlockIndex = memoryBlocks.size() - 1;
            currentIndex = 0;
        }
    };

    std::unique_ptr<ObjectPool<Node>> nodes;
    std::vector<Node*> holeQueue;
    // reused scratch buffer for sortLinked: materialize the z-linked ring, std::sort, relink
    std::vector<Node*> sortBuffer;

    // Block-bbox index for findHoleBridge (issue #183): the indexed nodes are grouped into
    // blocks of K consecutively indexed nodes, each with a [minX,minY,maxX,maxY] bbox, and
    // blocks are grouped into super-blocks whose bbox is the union of their members, so the
    // leftward-ray scan can skip whole super-blocks/blocks in O(1) instead of walking the
    // whole merged ring. Grown append-only — the outer ring seeds it, then each merged hole
    // appends a segment (head node, stop node, K-blocks over head..stop); independent segments,
    // not a ring tiling, since splices land mid-ring. Buffers reused/grown across calls.
    //
    // Each block freezes the list of nodes indexed into it; the scan tests the current edge
    // (p, p->next) of every listed node that is still live (p->prev->next == p). Freezing the
    // node list at index time keeps a block's scan bounded by K — walking the live ring from a
    // block's head instead would traverse everything later spliced into that arc, which made
    // hole-dense inputs quadratic. filterPoints only drops collinear/coincident points, so a
    // stale bbox stays a conservative superset of its live edges (never a false skip), and
    // removeNode keeps bboxes covering healed edges via growBlock. A super-block skip is exact:
    // its union bbox failing the prune means every member block would fail it too.
    //
    // The frozen-list scan visits the same live edges as the historical arc walk but in a
    // different order, which is observable when the scan's outcome is order-sensitive: a live
    // vertex exactly at the hole's leftmost point (the equals() early exit), two edges crossing
    // the ray at exactly the same x, a crossing exactly at hx, or two triangle candidates with
    // exactly equal tangent. findHoleBridge detects each of these (posHash for the coincident
    // vertex, exact-equality checks for the rest) and re-runs that hole's scan with
    // findHoleBridgeExact, a verbatim copy of the historical arc-walk scan over blockHead/
    // blockStop, so results are bit-identical to the pre-index implementation on every input.
    static constexpr int32_t K = 16; // nodes per block
    static constexpr int32_t SG = 32; // blocks per super-block
    std::vector<double> blockBBox;   // [minX,minY,maxX,maxY] per block
    std::vector<double> superBBox;   // union bbox per SG consecutive blocks
    std::vector<Node*> blockNodes;   // K node slots per block; blockCount[b] entries are used
    std::vector<int32_t> blockCount; // nodes stored per block (<= K)
    std::vector<Node*> blockHead;    // first node of each block's segment (exact-fallback walk)
    std::vector<Node*> blockStop;    // node just past each block's segment (exclusive walk bound)
    std::vector<int32_t> blockSeg;   // which index segment each block belongs to
    std::size_t numBlocks = 0;
    int32_t numSegs = 0;
    // true only while eliminateHoles merges holes, so removeNode keeps the block index live (growBlock)
    bool indexActive = false;

    // Insert-only set of live ring vertex positions during eliminateHoles, used by
    // findHoleBridge to detect a vertex coincident with a hole's leftmost point (the equals()
    // early exit is order-sensitive). Seeded with the outer ring, extended with each spliced
    // hole; removals are not tracked, so it is a superset of the live positions — a miss is
    // exact, a hit may conservatively trigger the exact fallback. Generation-stamped clearing.
    std::vector<uint64_t> posKeyX;
    std::vector<uint64_t> posKeyY;
    std::vector<uint32_t> posStamp;
    uint32_t posGen = 0;
    void posHashBegin(std::size_t maxEntries);
    void posHashAdd(double x, double y);
    bool posHashContains(double x, double y) const;
};

template <typename N>
template <typename Polygon>
void Earcut<N>::operator()(const Polygon& points) {
    // reset
    indices.clear();
    vertices = 0;

    if (points.empty()) return;

    // release the previous call's nodes before this call starts constructing; only matters
    // when the Earcut object is reused across calls — on a fresh object this is a no-op
    if (nodes) nodes->clear();

    double x;
    double y;
    int threshold = 80;
    std::size_t len = 0;

    const std::size_t numRings = static_cast<std::size_t>(points.size());
    for (std::size_t i = 0; threshold >= 0 && i < numRings; i++) {
        threshold -= static_cast<int>(points[i].size());
        len += static_cast<std::size_t>(points[i].size());
    }

    // estimate size of nodes and indices
    if (!nodes) {
        std::size_t estimatedNodes = len * 3 / 2;
        nodes = std::make_unique<ObjectPool<Node>>(std::max<std::size_t>(estimatedNodes, 256));
    }
    indices.reserve(len + static_cast<std::size_t>(points[0].size()));

    Node* outerNode = linkedList(points[0], true);
    if (!outerNode || outerNode->prev == outerNode->next) return;

    if (points.size() > 1) outerNode = eliminateHoles(points, outerNode);

    // if the shape is not too simple, we'll use z-order curve hash later; calculate polygon bbox
    hashing = threshold < 0;
    if (hashing) {
        Node* p = outerNode->next;
        minX = maxX = outerNode->x;
        minY = maxY = outerNode->y;
        do {
            x = p->x;
            y = p->y;
            minX = std::min<double>(minX, x);
            minY = std::min<double>(minY, y);
            maxX = std::max<double>(maxX, x);
            maxY = std::max<double>(maxY, y);
            p = p->next;
        } while (p != outerNode);

        // minX, minY and inv_size are later used to transform coords into integers for z-order calculation
        inv_size = std::max<double>(maxX - minX, maxY - minY);
        inv_size = inv_size != .0 ? (32767. / inv_size) : .0;
    }

    earcutLinked(outerNode);
}

// create a circular doubly linked list from polygon points in the specified winding order
template <typename N>
template <typename Ring>
typename Earcut<N>::Node* Earcut<N>::linkedList(const Ring& points, const bool clockwise) {
    using Point = typename Ring::value_type;
    double sum = 0;
    const std::size_t len = static_cast<std::size_t>(points.size());
    std::size_t i, j;
    Node* last = nullptr;

    // calculate original winding order of a polygon ring
    for (i = 0, j = len > 0 ? len - 1 : 0; i < len; j = i++) {
        const auto& p1 = points[i];
        const auto& p2 = points[j];
        const double p20 = util::nth<0, Point>::get(p2);
        const double p10 = util::nth<0, Point>::get(p1);
        const double p11 = util::nth<1, Point>::get(p1);
        const double p21 = util::nth<1, Point>::get(p2);
        sum += (p20 - p10) * (p11 + p21);
    }

    // link points into circular doubly-linked list in the specified winding order
    if (clockwise == (sum > 0)) {
        for (i = 0; i < len; i++) last = insertNode(vertices + i, points[i], last);
    } else {
        for (i = len; i-- > 0;) last = insertNode(vertices + i, points[i], last);
    }

    if (last && equals(last, last->next)) {
        removeNode(last);
        last = last->next;
    }

    vertices += len;

    return last;
}

// Remove collinear or coincident points; removability depends only on a node's immediate
// neighbors, so we sweep forward and re-check the predecessor after each removal. With no `end`
// we sweep the whole ring, lapping until nothing is removable (the fixpoint the clipper needs).
// With an explicit `end` we heal only the dirty window around a bridge/diagonal cut, stopping at
// `end` rather than lapping — O(window) instead of O(ring).
template <typename N>
typename Earcut<N>::Node* Earcut<N>::filterPoints(Node* start, Node* end) {
    if (!start) return start;
    const bool full = !end;
    if (full) end = start;

    Node* p = start;
    bool again;
    do {
        again = false;
        if (p != p->next && !p->steiner && (equals(p, p->next) || area(p->prev, p, p->next) == 0)) {
            if (full || p == end) end = p->prev; // pull the stop bound back past the removal
            filteredOut = true;
            removeNode(p);
            p = p->prev; // re-check the predecessor
            again = true;
        } else if (full || p != end) {
            p = p->next;
            again = !full; // local heal: keep looping until the sweep reaches end
        }
    } while (again || p != end);

    return end;
}

// main ear slicing loop which triangulates a polygon (given as a linked list)
template <typename N>
void Earcut<N>::earcutLinked(Node* ear) {
    if (!ear) return;

    // interlink polygon nodes in z-order
    if (hashing) indexCurve(ear);

    Node* stop = ear;
    Node* prev;
    Node* next;
    bool cured = false;

    // iterate through ears, slicing them one by one
    while (ear->prev != ear->next) {
        prev = ear->prev;
        next = ear->next;

        // reflex check is hoisted here to avoid constructing the Triangle for reflex corners
        if (area(prev, ear, next) < 0 && (hashing ? isEarHashed(ear) : isEar(ear))) {
            // cut off the triangle
            indices.emplace_back(prev->i);
            indices.emplace_back(ear->i);
            indices.emplace_back(next->i);

            removeNode(ear);

            ear = next;
            stop = next;

            continue;
        }

        ear = next;

        // if we looped through the whole remaining polygon and can't find any more ears
        if (ear == stop) {
            // try filtering collinear/coincident points and slicing again — repeat as long as
            // filtering actually removes nodes, since each removal can expose new ears
            filteredOut = false;
            ear = filterPoints(ear);
            if (filteredOut) {
                stop = ear;
                continue;
            }

            // filtering is exhausted: cure small local self-intersections once, then retry
            if (!cured) {
                ear = cureLocalIntersections(ear);
                stop = ear;
                cured = true;
                continue;
            }

            // as a last resort, try splitting the remaining polygon into two
            splitEarcut(ear);
            break;
        }
    }
}

// check whether a polygon node forms a valid ear with adjacent nodes
template <typename N>
bool Earcut<N>::isEar(Node* ear) {
    const Node* a = ear->prev;
    const Node* b = ear;
    const Node* c = ear->next;

    // reflex check is hoisted into the earcutLinked caller
    const Triangle tri(a, b, c);

    // now make sure we don't have other points inside the potential ear
    Node* p = ear->next->next;

    while (p != ear->prev) {
        if (tri.inBBox(p->x, p->y) && tri.containsPointExceptFirst(p->x, p->y) && area(p->prev, p, p->next) >= 0)
            return false;
        p = p->next;
    }

    return true;
}

template <typename N>
bool Earcut<N>::isEarHashed(Node* ear) {
    const Node* a = ear->prev;
    const Node* b = ear;
    const Node* c = ear->next;

    // reflex check is hoisted into the earcutLinked caller
    const Triangle tri(a, b, c);

    // z-order range for the current triangle bbox;
    const int32_t minZ = zOrder(tri.minX, tri.minY);
    const int32_t maxZ = zOrder(tri.maxX, tri.maxY);

    // first look for points inside the triangle in increasing z-order
    Node* p = ear->nextZ;

    while (p && p->z <= maxZ) {
        if (p != ear->next && tri.inBBox(p->x, p->y) && tri.containsPointExceptFirst(p->x, p->y) &&
            area(p->prev, p, p->next) >= 0)
            return false;
        p = p->nextZ;
    }

    // then look for points in decreasing z-order
    p = ear->prevZ;

    while (p && p->z >= minZ) {
        if (p != ear->next && tri.inBBox(p->x, p->y) && tri.containsPointExceptFirst(p->x, p->y) &&
            area(p->prev, p, p->next) >= 0)
            return false;
        p = p->prevZ;
    }

    return true;
}

// go through all polygon nodes and cure small local self-intersections
template <typename N>
typename Earcut<N>::Node* Earcut<N>::cureLocalIntersections(Node* start) {
    Node* p = start;
    bool cured = false;
    do {
        Node* a = p->prev;
        Node* b = p->next->next;

        // a self-intersection where edge (v[i-1],v[i]) intersects (v[i+1],v[i+2]);
        // includeBoundary=false so a mere collinear touch isn't treated as a crossing
        if (intersects(a, p, p->next, b, false) && locallyInside(a, b) && locallyInside(b, a)) {
            indices.emplace_back(a->i);
            indices.emplace_back(p->i);
            indices.emplace_back(b->i);

            // remove two nodes involved
            removeNode(p);
            removeNode(p->next);

            p = start = b;
            cured = true;
        }
        p = p->next;
    } while (p != start);

    return cured ? filterPoints(p) : p;
}

// try splitting polygon into two and triangulate them independently
template <typename N>
void Earcut<N>::splitEarcut(Node* start) {
    // look for a valid diagonal that divides the polygon into two
    Node* a = start;
    do {
        Node* b = a->next->next;
        while (b != a->prev) {
            if (a->i != b->i && isValidDiagonal(a, b)) {
                // split the polygon in two by the diagonal
                Node* c = splitPolygon(a, b);

                // filter colinear points around the cuts
                a = filterPoints(a, a->next);
                c = filterPoints(c, c->next);

                // run earcut on each half
                earcutLinked(a);
                earcutLinked(c);
                return;
            }
            b = b->next;
        }
        a = a->next;
    } while (a != start);
}

// link every hole into the outer loop, producing a single-ring polygon without holes
template <typename N>
template <typename Polygon>
typename Earcut<N>::Node* Earcut<N>::eliminateHoles(const Polygon& points, Node* outerNode) {
    const size_t len = static_cast<std::size_t>(points.size());

    holeQueue.clear();
    for (size_t i = 1; i < len; i++) {
        Node* list = linkedList(points[i], false);
        if (list) {
            if (list == list->next) list->steiner = true;
            holeQueue.push_back(getLeftmost(list));
        }
    }
    // compareXYSlope: sort by x, then y, then slope. When two holes' leftmost points coincide, the
    // slope tiebreak makes the bridge land on the shared vertex instead of bridging the wrong hole.
    std::sort(holeQueue.begin(), holeQueue.end(), [](const Node* a, const Node* b) {
        if (a->x != b->x) return a->x < b->x;
        if (a->y != b->y) return a->y < b->y;
        const double adx = a->next->x - a->x, ady = a->next->y - a->y;
        const double bdx = b->next->x - b->x, bdy = b->next->y - b->y;
        const bool aDegenerate = adx == 0 && ady == 0;
        const bool bDegenerate = bdx == 0 && bdy == 0;
        if (aDegenerate != bDegenerate) return aDegenerate;
        return ady * bdx < bdy * adx;
    });

    // block-bbox index for findHoleBridge, grown append-only as holes merge. Seed it with the
    // outer ring, then append each merged hole.
    buildBlockIndex(vertices, holeQueue.size());
    indexSegment(outerNode, outerNode);

    // seed the live-position set used by findHoleBridge's equals() fallback precheck
    posHashBegin(vertices + 2 * holeQueue.size());
    for (Node* p = outerNode;;) {
        posHashAdd(p->x, p->y);
        p = p->next;
        if (p == outerNode) break;
    }

    // process holes from left to right; indexActive lets removeNode keep block bboxes live as
    // filterPoints heals edges during merges (see growBlock)
    indexActive = true;
    for (size_t i = 0; i < holeQueue.size(); i++) {
        outerNode = eliminateHole(holeQueue[i], outerNode);
    }
    indexActive = false;

    // collapse collinear/coincident points across the whole merged ring once before clipping
    return filterPoints(outerNode);
}

// find a bridge between vertices that connects hole with an outer ring and and link it
template <typename N>
typename Earcut<N>::Node* Earcut<N>::eliminateHole(Node* hole, Node* outerNode) {
    Node* bridge = findHoleBridge(hole, outerNode);
    if (!bridge) {
        return outerNode;
    }

    Node* bridgeReverse = splitPolygon(bridge, hole);

    // index the merged-in segment before filtering: in ring order the splice runs
    // bridge -> hole -> bridgeReverse -> bridge2 -> (bridge's old next), covering the hole's edges
    // and both new slit edges. filterPoints below only drops collinear/coincident points, so these
    // bboxes stay valid (conservative) supersets.
    Node* bridge2 = bridgeReverse->next;
    indexSegment(bridge, bridge2->next);

    // the spliced-in nodes (hole ring plus the two bridge duplicates) are now live ring vertices
    for (Node* p = hole;; p = p->next) {
        posHashAdd(p->x, p->y);
        if (p == bridge2) break;
    }

    // heal collinear/coincident points around the two new slit edges
    filterPoints(bridgeReverse, bridgeReverse->next);
    return filterPoints(bridge, bridge->next);
}

// David Eberly's algorithm for finding a bridge between hole and outer polygon.
// Fast path: scans the frozen per-block node lists, pruned by super-block and block bboxes.
// Any order-sensitive situation (see the index comment above) diverts to findHoleBridgeExact,
// which reproduces the historical arc-walk scan bit for bit; otherwise the two are equivalent:
// both then test every crossing edge that can still win (a pruned block's edges cannot beat the
// running qx), so the same unique maximum crossing and the same bridge endpoint come out.
template <typename N>
typename Earcut<N>::Node* Earcut<N>::findHoleBridge(Node* hole, Node* outerNode) {
    Node* p = outerNode;
    double hx = hole->x;
    double hy = hole->y;
    double qx = -std::numeric_limits<double>::max();
    Node* m = nullptr;

    // find a segment intersected by a ray from the hole's leftmost Vertex to the left;
    // segment's endpoint with lesser x will be potential connection Vertex,
    // unless they intersect at a vertex, then choose the vertex
    if (equals(hole, p)) return p;

    // a live vertex exactly at the hole's leftmost point makes the equals() early exit
    // reachable, and which node it hits is scan-order dependent — use the exact scan
    if (posHashContains(hx, hy)) return findHoleBridgeExact(hole, outerNode);

    // scan blocks under their super-blocks; skip any whose bbox can't hold a crossing that
    // beats qx and lies left of hx (the prune Morton order can't express — explicit per-axis
    // [minY,maxY]/[minX,maxX]). A super-block's union bbox failing the prune means every member
    // block fails it too, so super-block skips never change the set of tested edges. The qx
    // prune is strict (maxX < qx): blocks that could only tie the running maximum are still
    // walked so the tie check below sees them. A crossing exactly at hx exits the scan early in
    // the historical code, and a tie for the maximum crossing makes the winner scan-order
    // dependent — both divert to the exact scan (the tie only once the scan shows it is at the
    // final maximum; ties below it are irrelevant).
    const Node* qxNode = nullptr; // node whose edge set the running maximum (double-indexed
                                  // bridge nodes are tested twice; that's not a tie)
    double maxTie = qx;           // largest crossing value seen more than once
    bool sawHx = false;           // any edge crossing the ray exactly at hx
    for (std::size_t b = 0; b < numBlocks;) {
        const std::size_t sg = (b / SG) * 4;
        const std::size_t bend = std::min<std::size_t>(b + SG, numBlocks);
        if (hy < superBBox[sg + 1] || hy > superBBox[sg + 3] || superBBox[sg] > hx || superBBox[sg + 2] < qx) {
            b = bend;
            continue;
        }
        for (; b < bend; b++) {
            const std::size_t g = b * 4;
            if (hy < blockBBox[g + 1] || hy > blockBBox[g + 3] || blockBBox[g] > hx || blockBBox[g + 2] < qx)
                continue;

            Node* const* slot = &blockNodes[b * static_cast<std::size_t>(K)];
            const int32_t cnt = blockCount[b];
            for (int32_t j = 0; j < cnt; j++) {
                Node* q = slot[j];
                if (q->prev->next != q) continue; // skip nodes removed by filterPoints (stale in the index)
                if (equals(hole, q->next))
                    return findHoleBridgeExact(hole, outerNode); // unreachable per the posHash precheck
                else if (hy <= q->y && hy >= q->next->y && q->next->y != q->y) {
                    double x = q->x + (hy - q->y) * (q->next->x - q->x) / (q->next->y - q->y);
                    if (x <= hx) {
                        if (x > qx) {
                            qx = x;
                            m = q->x < q->next->x ? q : q->next;
                            qxNode = q;
                            sawHx = sawHx || x == hx;
                        } else if (x == qx && q != qxNode && q != qxNode->slitTwin) {
                            // A tie between two edges sharing a vertex exactly at hy (a strict
                            // local maximum on the ray: both incident edges cross at the vertex's
                            // x) resolves identically in every scan order iff the shared vertex's
                            // predecessor does not belong to a later index segment — only then is
                            // the predecessor's edge tested first in both. Anything else is
                            // order-sensitive: divert if the tie survives to the final maximum.
                            bool safeTie = false;
                            if (q == qxNode->next && q->y == hy)
                                safeTie = blockSeg[static_cast<std::size_t>(qxNode->z)] <=
                                          blockSeg[static_cast<std::size_t>(q->z)];
                            else if (qxNode == q->next && qxNode->y == hy)
                                safeTie = blockSeg[static_cast<std::size_t>(q->z)] <=
                                          blockSeg[static_cast<std::size_t>(qxNode->z)];
                            if (!safeTie) maxTie = x;
                        }
                    }
                }
            }
        }
    }

    if (!m) return 0;
    // a crossing exactly at hx exits the historical scan early with that edge's endpoint;
    // a tie for the final maximum is scan-order dependent. Both are resolved by replaying the
    // historical sequence to its first edge crossing at the final value — that edge alone
    // determines the historical result.
    if (sawHx) return resolveTieExact(hole, outerNode, hx);
    if (maxTie == qx) m = resolveTieExact(hole, outerNode, qx);

    // look for points inside the triangle of hole Vertex, segment intersection and endpoint;
    // if there are no points found, we have a valid connection;
    // otherwise choose the Vertex of the minimum angle with the ray as connection Vertex

    const double mx = m->x;
    const double my = m->y;
    const double tminY = std::min<double>(hy, my); // the triangle's y span; x span is [mx, hx]
    const double tmaxY = std::max<double>(hy, my);
    double tanMin = std::numeric_limits<double>::max();
    double tanTie = -1; // tangent value at which two distinct valid candidates tied

    // scan the same blocks; skip any whose bbox can't overlap the triangle's [mx,hx]x[tminY,tmaxY] box
    for (std::size_t b = 0; b < numBlocks;) {
        const std::size_t sg = (b / SG) * 4;
        const std::size_t bend = std::min<std::size_t>(b + SG, numBlocks);
        if (superBBox[sg + 2] < mx || superBBox[sg] > hx || superBBox[sg + 3] < tminY || superBBox[sg + 1] > tmaxY) {
            b = bend;
            continue;
        }
        for (; b < bend; b++) {
            const std::size_t g = b * 4;
            if (blockBBox[g + 2] < mx || blockBBox[g] > hx || blockBBox[g + 3] < tminY || blockBBox[g + 1] > tmaxY)
                continue;

            Node* const* slot = &blockNodes[b * static_cast<std::size_t>(K)];
            const int32_t cnt = blockCount[b];
            for (int32_t j = 0; j < cnt; j++) {
                Node* q = slot[j];
                if (q->prev->next != q) continue; // skip dead nodes
                if (hx >= q->x && q->x >= mx && hx != q->x &&
                    pointInTriangle(hy < my ? hx : qx, hy, mx, my, hy < my ? qx : hx, hy, q->x, q->y)) {
                    const double tanCur = std::abs(hy - q->y) / (hx - q->x); // tangential

                    // if hole point sits on q's horizontal edge (T-junction touch): the bridge runs
                    // along that edge — locallyInside rejects it as collinear, but it's valid
                    if (locallyInside(q, hole) || (q->y == hy && q->next->y == hy && q->next->x > hx)) {
                        // two distinct valid candidates with exactly equal tangent: the historical
                        // tiebreak is scan-order dependent — divert if the tie survives to the end
                        if (tanCur == tanMin && q != m) tanTie = tanCur;
                        if (tanCur < tanMin ||
                            (tanCur == tanMin && (q->x > m->x || (q->x == m->x && sectorContainsSector(m, q))))) {
                            m = q;
                            tanMin = tanCur;
                        }
                    }
                }
            }
        }
    }

    if (tanTie == tanMin) return findHoleBridgeExact(hole, outerNode);

    return m;
}

// Replay of the historical scan's first phase, stopping at the first edge that crosses the ray
// exactly at targetX and returning the bridge endpoint that edge selects. The caller has
// established that targetX is the final maximum crossing (or hx), so the historical scan's
// running maximum settles on targetX and its result is the endpoint of the first such edge in
// its scan sequence — which is what the replay reproduces, prune state included.
template <typename N>
typename Earcut<N>::Node* Earcut<N>::resolveTieExact(Node* hole, Node* outerNode, double targetX) {
    Node* p = outerNode;
    const double hx = hole->x;
    const double hy = hole->y;
    double qx = -std::numeric_limits<double>::max();

    if (equals(hole, p)) return p;

    for (std::size_t b = 0, g = 0; b < numBlocks; b++, g += 4) {
        if (hy < blockBBox[g + 1] || hy > blockBBox[g + 3] || blockBBox[g] > hx || blockBBox[g + 2] <= qx) continue;

        const Node* stop = liveBlockStop(b);
        p = liveBlockHead(b);
        do {
            if (p->prev->next == p) {
                if (equals(hole, p->next))
                    return p->next; // unreachable per the caller's posHash precheck
                else if (hy <= p->y && hy >= p->next->y && p->next->y != p->y) {
                    double x = p->x + (hy - p->y) * (p->next->x - p->x) / (p->next->y - p->y);
                    if (x <= hx && x > qx) qx = x;
                    if (x == targetX) return p->x < p->next->x ? p : p->next;
                }
            }
            p = p->next;
        } while (p != stop);
    }

    assert(false); // targetX is always achieved by some live edge
    return nullptr;
}

// Historical block-index scan, kept verbatim (arc walks over blockHead/blockStop, original
// prune conditions) as the exact fallback for order-sensitive cases the cheaper targeted
// replays can't cover (coincident-vertex equals exit, tangent ties); see findHoleBridge.
template <typename N>
typename Earcut<N>::Node* Earcut<N>::findHoleBridgeExact(Node* hole, Node* outerNode) {
    Node* p = outerNode;
    double hx = hole->x;
    double hy = hole->y;
    double qx = -std::numeric_limits<double>::max();
    Node* m = nullptr;

    if (equals(hole, p)) return p;

    for (std::size_t b = 0, g = 0; b < numBlocks; b++, g += 4) {
        if (hy < blockBBox[g + 1] || hy > blockBBox[g + 3] || blockBBox[g] > hx || blockBBox[g + 2] <= qx) continue;

        const Node* stop = liveBlockStop(b);
        p = liveBlockHead(b);
        do {
            if (p->prev->next == p) {
                if (equals(hole, p->next))
                    return p->next;
                else if (hy <= p->y && hy >= p->next->y && p->next->y != p->y) {
                    double x = p->x + (hy - p->y) * (p->next->x - p->x) / (p->next->y - p->y);
                    if (x <= hx && x > qx) {
                        qx = x;
                        m = p->x < p->next->x ? p : p->next;
                        if (x == hx) return m;
                    }
                }
            }
            p = p->next;
        } while (p != stop);
    }

    if (!m) return 0;

    const double mx = m->x;
    const double my = m->y;
    const double tminY = std::min<double>(hy, my);
    const double tmaxY = std::max<double>(hy, my);
    double tanMin = std::numeric_limits<double>::max();

    for (std::size_t b = 0, g = 0; b < numBlocks; b++, g += 4) {
        if (blockBBox[g + 2] < mx || blockBBox[g] > hx || blockBBox[g + 3] < tminY || blockBBox[g + 1] > tmaxY)
            continue;

        const Node* stop = liveBlockStop(b);
        p = liveBlockHead(b);
        do {
            if (p->prev->next == p && hx >= p->x && p->x >= mx && hx != p->x &&
                pointInTriangle(hy < my ? hx : qx, hy, mx, my, hy < my ? qx : hx, hy, p->x, p->y)) {
                const double tanCur = std::abs(hy - p->y) / (hx - p->x);

                if ((locallyInside(p, hole) || (p->y == hy && p->next->y == hy && p->next->x > hx)) &&
                    (tanCur < tanMin ||
                     (tanCur == tanMin && (p->x > m->x || (p->x == m->x && sectorContainsSector(m, p)))))) {
                    m = p;
                    tanMin = tanCur;
                }
            }
            p = p->next;
        } while (p != stop);
    }

    return m;
}

// Block-bbox index buffers: size once from the input upper bound and reuse across calls.
template <typename N>
void Earcut<N>::buildBlockIndex(std::size_t maxNodes, std::size_t numHoles) {
    // upper bound: every input node indexed once, +2 bridge nodes per hole, plus a partial
    // trailing block per appended segment (outer ring + one per hole)
    const std::size_t maxBlocks = (maxNodes + 2 * numHoles + K - 1) / K + numHoles + 2;
    if (blockBBox.size() < maxBlocks * 4) blockBBox.resize(maxBlocks * 4);
    const std::size_t maxSupers = (maxBlocks + SG - 1) / SG;
    if (superBBox.size() < maxSupers * 4) superBBox.resize(maxSupers * 4);
    if (blockNodes.size() < maxBlocks * static_cast<std::size_t>(K)) blockNodes.resize(maxBlocks * K);
    if (blockCount.size() < maxBlocks) blockCount.resize(maxBlocks);
    if (blockHead.size() < maxBlocks) {
        blockHead.resize(maxBlocks);
        blockStop.resize(maxBlocks);
        blockSeg.resize(maxBlocks);
    }
    numBlocks = 0;
    numSegs = 0;
}

// index the ring run head..stop (exclusive) as ceil(len / K) blocks; head == stop means the whole
// ring. each block stores its nodes and a bbox covering both endpoints of every edge it owns;
// the bbox is also unioned into the block's super-block.
template <typename N>
void Earcut<N>::indexSegment(Node* head, Node* stop) {
    const int32_t seg = numSegs++;
    Node* p = head;
    do {
        const std::size_t b = numBlocks++;
        blockHead[b] = p;
        blockSeg[b] = seg;
        Node** slot = &blockNodes[b * static_cast<std::size_t>(K)];
        double bMinX = p->x, bMinY = p->y, bMaxX = p->x, bMaxY = p->y;
        int32_t k = 0;
        do {
            Node* c = p->next;              // edge p->c; bbox must bound both endpoints
            slot[k] = p;
            p->z = static_cast<int32_t>(b); // owning block during eliminateHoles (see growBlock)
            if (c->x < bMinX) bMinX = c->x;
            if (c->x > bMaxX) bMaxX = c->x;
            if (c->y < bMinY) bMinY = c->y;
            if (c->y > bMaxY) bMaxY = c->y;
            p = c;
        } while (++k < K && p != stop);
        blockStop[b] = p;
        blockCount[b] = k;
        const std::size_t g = b * 4;
        blockBBox[g] = bMinX;
        blockBBox[g + 1] = bMinY;
        blockBBox[g + 2] = bMaxX;
        blockBBox[g + 3] = bMaxY;
        const std::size_t sg = (b / SG) * 4;
        if (b % SG == 0) {
            superBBox[sg] = bMinX;
            superBBox[sg + 1] = bMinY;
            superBBox[sg + 2] = bMaxX;
            superBBox[sg + 3] = bMaxY;
        } else {
            if (bMinX < superBBox[sg]) superBBox[sg] = bMinX;
            if (bMinY < superBBox[sg + 1]) superBBox[sg + 1] = bMinY;
            if (bMaxX > superBBox[sg + 2]) superBBox[sg + 2] = bMaxX;
            if (bMaxY > superBBox[sg + 3]) superBBox[sg + 3] = bMaxY;
        }
    } while (p != stop);
}

// when filterPoints heals an edge head->tail (removing the collinear node between them), the healed
// edge can extend past head's frozen block bbox if its old far endpoint lived in another block; grow
// head's block bbox (and its super-block's) to cover tail so the leftward-ray prune can't
// false-skip it.
template <typename N>
void Earcut<N>::growBlock(Node* head, Node* tail) {
    const std::size_t b = static_cast<std::size_t>(head->z);
    const std::size_t g = b * 4;
    if (tail->x < blockBBox[g]) blockBBox[g] = tail->x;
    if (tail->y < blockBBox[g + 1]) blockBBox[g + 1] = tail->y;
    if (tail->x > blockBBox[g + 2]) blockBBox[g + 2] = tail->x;
    if (tail->y > blockBBox[g + 3]) blockBBox[g + 3] = tail->y;
    const std::size_t sg = (b / SG) * 4;
    if (tail->x < superBBox[sg]) superBBox[sg] = tail->x;
    if (tail->y < superBBox[sg + 1]) superBBox[sg + 1] = tail->y;
    if (tail->x > superBBox[sg + 2]) superBBox[sg + 2] = tail->x;
    if (tail->y > superBBox[sg + 3]) superBBox[sg + 3] = tail->y;
}

// the block's head node can be removed by filterPoints during merges; advance it to the next live
// node so the walk doesn't start on (and immediately terminate at) a dead node. For the single
// full-ring seed block (head == stop) the same forward advance keeps them equal, so the do-while
// still laps the whole ring instead of collapsing to an empty walk. Used by findHoleBridgeExact.
template <typename N>
typename Earcut<N>::Node* Earcut<N>::liveBlockHead(std::size_t b) {
    Node* head = blockHead[b];
    while (head->prev->next != head) head = head->next;
    blockHead[b] = head;
    return head;
}

template <typename N>
typename Earcut<N>::Node* Earcut<N>::liveBlockStop(std::size_t b) {
    Node* stop = blockStop[b];
    while (stop->prev->next != stop) stop = stop->next;
    blockStop[b] = stop;
    return stop;
}

// position multiset for the equals() fallback precheck; see the member comment. Open addressing,
// generation-stamped clear, insert-only within one eliminateHoles call.
template <typename N>
void Earcut<N>::posHashBegin(std::size_t maxEntries) {
    std::size_t size = 64;
    while (size < maxEntries * 2 + maxEntries / 2) size <<= 1; // load factor <= 0.4
    if (posKeyX.size() < size) {
        posKeyX.assign(size, 0);
        posKeyY.assign(size, 0);
        posStamp.assign(size, 0);
        posGen = 0; // stamps are all zero after assign; bumping to 1 validates none
    }
    posGen++;
    if (posGen == 0) { // wrapped: reset all stamps
        std::fill(posStamp.begin(), posStamp.end(), 0u);
        posGen = 1;
    }
}

template <typename N>
void Earcut<N>::posHashAdd(double x, double y) {
    x += 0.0; // normalize -0.0 so the bitwise key matches == comparison semantics
    y += 0.0;
    uint64_t ux, uy;
    static_assert(sizeof ux == sizeof x, "");
    std::memcpy(&ux, &x, sizeof ux);
    std::memcpy(&uy, &y, sizeof uy);
    uint64_t z = (ux * 0x9E3779B97F4A7C15ull) ^ (uy * 0xBF58476D1CE4E5B9ull);
    z ^= z >> 29;
    const std::size_t mask = posKeyX.size() - 1;
    std::size_t h = static_cast<std::size_t>(z) & mask;
    while (posStamp[h] == posGen) {
        if (posKeyX[h] == ux && posKeyY[h] == uy) return; // already present
        h = (h + 1) & mask;
    }
    posStamp[h] = posGen;
    posKeyX[h] = ux;
    posKeyY[h] = uy;
}

template <typename N>
bool Earcut<N>::posHashContains(double x, double y) const {
    if (posKeyX.empty()) return false;
    x += 0.0;
    y += 0.0;
    uint64_t ux, uy;
    std::memcpy(&ux, &x, sizeof ux);
    std::memcpy(&uy, &y, sizeof uy);
    uint64_t z = (ux * 0x9E3779B97F4A7C15ull) ^ (uy * 0xBF58476D1CE4E5B9ull);
    z ^= z >> 29;
    const std::size_t mask = posKeyX.size() - 1;
    std::size_t h = static_cast<std::size_t>(z) & mask;
    while (posStamp[h] == posGen) {
        if (posKeyX[h] == ux && posKeyY[h] == uy) return true;
        h = (h + 1) & mask;
    }
    return false;
}

// whether sector in vertex m contains sector in vertex p in the same coordinates
template <typename N>
bool Earcut<N>::sectorContainsSector(const Node* m, const Node* p) {
    return area(m->prev, m, p->prev) < 0 && area(p->next, m, m->next) < 0;
}

// interlink polygon nodes in z-order
template <typename N>
void Earcut<N>::indexCurve(Node* start) {
    assert(start);
    Node* p = start;

    do {
        // always (re)compute: z may still hold a block index left over from eliminateHoles
        p->z = zOrder(p->x, p->y);
        p->prevZ = p->prev;
        p->nextZ = p->next;
        p = p->next;
    } while (p != start);

    p->prevZ->nextZ = nullptr;
    p->prevZ = nullptr;

    sortLinked(p);
}

// Sort the z-linked ring by z-order. Upstream earcut replaced its linked merge sort with an
// array sort (materialize node refs → sort → relink); in C++ std::sort over a contiguous
// Node* buffer inlines the comparator fully and beats both a linked merge sort and a hand radix
// (measured on the MVT tiles fixture) — JS's rejection of native Array.sort does not transfer.
template <typename N>
typename Earcut<N>::Node* Earcut<N>::sortLinked(Node* list) {
    assert(list);
    // list is a null-terminated nextZ chain (see indexCurve); walk it into the scratch buffer
    sortBuffer.clear();
    for (Node* p = list; p; p = p->nextZ) sortBuffer.push_back(p);

    std::sort(sortBuffer.begin(), sortBuffer.end(), [](const Node* a, const Node* b) { return a->z < b->z; });

    // relink in sorted order
    Node* prev = nullptr;
    for (Node* p : sortBuffer) {
        p->prevZ = prev;
        if (prev) prev->nextZ = p;
        prev = p;
    }
    prev->nextZ = nullptr;
    return sortBuffer.front();
}

// z-order of a Vertex given coords and size of the data bounding box
template <typename N>
int32_t Earcut<N>::zOrder(const double x_, const double y_) {
    // coords are transformed into non-negative 15-bit integer range
    int32_t x = static_cast<int32_t>((x_ - minX) * inv_size);
    int32_t y = static_cast<int32_t>((y_ - minY) * inv_size);

    x = (x | (x << 8)) & 0x00FF00FF;
    x = (x | (x << 4)) & 0x0F0F0F0F;
    x = (x | (x << 2)) & 0x33333333;
    x = (x | (x << 1)) & 0x55555555;

    y = (y | (y << 8)) & 0x00FF00FF;
    y = (y | (y << 4)) & 0x0F0F0F0F;
    y = (y | (y << 2)) & 0x33333333;
    y = (y | (y << 1)) & 0x55555555;

    return x | (y << 1);
}

// find the leftmost node of a polygon ring
template <typename N>
typename Earcut<N>::Node* Earcut<N>::getLeftmost(Node* start) {
    Node* p = start;
    Node* leftmost = start;
    do {
        if (p->x < leftmost->x || (p->x == leftmost->x && p->y < leftmost->y)) leftmost = p;
        p = p->next;
    } while (p != start);

    return leftmost;
}

// check if a point lies within a convex triangle
template <typename N>
bool Earcut<N>::pointInTriangle(
    double ax, double ay, double bx, double by, double cx, double cy, double px, double py) const {
    return (cx - px) * (ay - py) >= (ax - px) * (cy - py) && (ax - px) * (by - py) >= (bx - px) * (ay - py) &&
           (bx - px) * (cy - py) >= (cx - px) * (by - py);
}

// check if a diagonal between two polygon nodes is valid (lies in polygon interior)
template <typename N>
bool Earcut<N>::isValidDiagonal(Node* a, Node* b) {
    // degenerate zero-length case
    const bool zeroLength = equals(a, b) && area(a->prev, a, a->next) > 0 && area(b->prev, b, b->next) > 0;
    return a->next->i != b->i &&
           (zeroLength ||
            (locallyInside(a, b) && locallyInside(b, a) &&                         // locally visible
             (area(a->prev, a, b->prev) != 0.0 || area(a, b->prev, b) != 0.0))) && // no opposite-facing sectors
           !intersectsPolygon(a, b) &&                                             // doesn't intersect other edges
           (zeroLength || middleInside(a, b));                                     // diagonal inside polygon
}

// signed area of a triangle
template <typename N>
double Earcut<N>::area(const Node* p, const Node* q, const Node* r) const {
    return (q->y - p->y) * (r->x - q->x) - (q->x - p->x) * (r->y - q->y);
}

// check if two points are equal
template <typename N>
bool Earcut<N>::equals(const Node* p1, const Node* p2) {
    return p1->x == p2->x && p1->y == p2->y;
}

// check if two segments intersect; by default includes collinear boundary touches
template <typename N>
bool Earcut<N>::intersects(const Node* p1, const Node* q1, const Node* p2, const Node* q2, bool includeBoundary) {
    const double o1 = area(p1, q1, p2);
    const double o2 = area(p1, q1, q2);
    const double o3 = area(p2, q2, p1);
    const double o4 = area(p2, q2, q1);

    // general case: the two segments straddle each other (proper crossing)
    if (((o1 > 0 && o2 < 0) || (o1 < 0 && o2 > 0)) && ((o3 > 0 && o4 < 0) || (o3 < 0 && o4 > 0))) return true;

    if (!includeBoundary) return false;

    if (o1 == 0 && onSegment(p1, p2, q1)) return true; // p1, q1 and p2 are collinear and p2 lies on p1q1
    if (o2 == 0 && onSegment(p1, q2, q1)) return true; // p1, q1 and q2 are collinear and q2 lies on p1q1
    if (o3 == 0 && onSegment(p2, p1, q2)) return true; // p2, q2 and p1 are collinear and p1 lies on p2q2
    if (o4 == 0 && onSegment(p2, q1, q2)) return true; // p2, q2 and q1 are collinear and q1 lies on p2q2

    return false;
}

// for collinear points p, q, r, check if point q lies on segment pr
template <typename N>
bool Earcut<N>::onSegment(const Node* p, const Node* q, const Node* r) {
    return q->x <= std::max<double>(p->x, r->x) && q->x >= std::min<double>(p->x, r->x) &&
           q->y <= std::max<double>(p->y, r->y) && q->y >= std::min<double>(p->y, r->y);
}

// check if a polygon diagonal intersects any polygon segments
template <typename N>
bool Earcut<N>::intersectsPolygon(const Node* a, const Node* b) {
    // diagonal bbox; an edge whose bbox can't overlap it can't intersect it, so
    // skip the orientation test for those (the common case — the diagonal is short)
    const double diagMinX = std::min<double>(a->x, b->x);
    const double diagMaxX = std::max<double>(a->x, b->x);
    const double diagMinY = std::min<double>(a->y, b->y);
    const double diagMaxY = std::max<double>(a->y, b->y);

    const Node* p = a;
    do {
        const Node* n = p->next;
        if ((p->x > diagMaxX && n->x > diagMaxX) || (p->x < diagMinX && n->x < diagMinX) ||
            (p->y > diagMaxY && n->y > diagMaxY) || (p->y < diagMinY && n->y < diagMinY)) {
            p = n;
            continue;
        }
        if (p->i != a->i && n->i != a->i && p->i != b->i && n->i != b->i && intersects(p, n, a, b)) return true;
        p = n;
    } while (p != a);

    return false;
}

// check if a polygon diagonal is locally inside the polygon
template <typename N>
bool Earcut<N>::locallyInside(const Node* a, const Node* b) {
    return area(a->prev, a, a->next) < 0 ? area(a, b, a->next) >= 0 && area(a, a->prev, b) >= 0
                                         : area(a, b, a->prev) < 0 || area(a, a->next, b) < 0;
}

// check if the middle Vertex of a polygon diagonal is inside the polygon
template <typename N>
bool Earcut<N>::middleInside(const Node* a, const Node* b) {
    const Node* p = a;
    bool inside = false;
    double px = (a->x + b->x) / 2;
    double py = (a->y + b->y) / 2;
    do {
        const Node* n = p->next;
        if (((p->y > py) != (n->y > py)) && (px < (n->x - p->x) * (py - p->y) / (n->y - p->y) + p->x)) inside = !inside;
        p = n;
    } while (p != a);

    return inside;
}

// link two polygon vertices with a bridge; if the vertices belong to the same ring, it splits
// polygon into two; if one belongs to the outer ring and another to a hole, it merges it into a
// single ring
template <typename N>
typename Earcut<N>::Node* Earcut<N>::splitPolygon(Node* a, Node* b) {
    Node* a2 = nodes->construct(a->i, a->x, a->y);
    Node* b2 = nodes->construct(b->i, b->x, b->y);
    Node* an = a->next;
    Node* bp = b->prev;

    // a's and bp's outgoing edges are rewired below; dissolve their previous slit pairs
    if (a->slitTwin) {
        a->slitTwin->slitTwin = nullptr;
        a->slitTwin = nullptr;
    }
    if (bp->slitTwin) {
        bp->slitTwin->slitTwin = nullptr;
        bp->slitTwin = nullptr;
    }

    a->next = b;
    b->prev = a;

    a2->next = an;
    an->prev = a2;

    b2->next = a2;
    a2->prev = b2;

    bp->next = b2;
    b2->prev = bp;

    // the new edges (a,b) and (b2,a2) are each other's slit twin
    a->slitTwin = b2;
    b2->slitTwin = a;

    return b2;
}

// create a node and util::optionally link it with previous one (in a circular doubly linked list)
template <typename N>
template <typename Point>
typename Earcut<N>::Node* Earcut<N>::insertNode(std::size_t i, const Point& pt, Node* last) {
    Node* p = nodes->construct(static_cast<N>(i), util::nth<0, Point>::get(pt), util::nth<1, Point>::get(pt));

    if (!last) {
        p->prev = p;
        p->next = p;

    } else {
        assert(last);
        p->next = last->next;
        p->prev = last;
        last->next->prev = p;
        last->next = p;
    }
    return p;
}

template <typename N>
void Earcut<N>::removeNode(Node* p) {
    // the healed edge (p->prev, p->next) replaces p->prev's outgoing edge, and p's own outgoing
    // edge dies with it; dissolve any slit pairs those edges belonged to
    if (p->prev->slitTwin) {
        p->prev->slitTwin->slitTwin = nullptr;
        p->prev->slitTwin = nullptr;
    }
    if (p->slitTwin) p->slitTwin->slitTwin = nullptr;

    p->next->prev = p->prev;
    p->prev->next = p->next;

    if (p->prevZ) p->prevZ->nextZ = p->nextZ;
    if (p->nextZ) p->nextZ->prevZ = p->prevZ;

    // keep the hole-bridge index's block bboxes covering the healed prev->next edge
    if (indexActive) growBlock(p->prev, p->next);
}
} // namespace detail

template <typename N = uint32_t, typename Polygon>
std::vector<N> earcut(const Polygon& poly) {
    mapbox::detail::Earcut<N> earcut;
    earcut(poly);
    return std::move(earcut.indices);
}

namespace detail {

// Refine a triangulation toward the constrained Delaunay triangulation by legalizing every interior
// edge in place with Lawson flips — maximizing the minimum angle and removing most slivers. Adapted
// from delaunator's edge legalization. Uses non-robust predicates: float input is fine, and the
// worst case is a not-quite-Delaunay edge, never an invalid mesh. Ported from earcut v3.2.4.
template <typename N>
class Refiner {
public:
    // triangles: triangle indices as returned by earcut, mutated in place.
    // coords: random-access container of points, indexed by vertex index (coords[i] -> point i),
    // read through the same util::nth<0>/<1> accessors as earcut's input.
    template <typename Coords>
    void operator()(std::vector<N>& triangles, const Coords& coords) {
        using Point = typename std::decay<decltype(coords[0])>::type;
        const int n = static_cast<int>(triangles.size());
        if (n < 6) return;
        ensureScratch(static_cast<std::size_t>(n));
        gen++; // bumping the generation logically empties the hash (no clearing)
        std::fill(heVec.begin(), heVec.begin() + n, -1);

        // Raw pointers into the scratch: indexed by the int/uint half-edge and hash indices below,
        // where operator[]'s size_type would trip -Wsign-conversion on every subscript.
        N* t = triangles.data();
        int32_t* he = heVec.data();
        int32_t* edgeStack = edgeStackVec.data();
        int32_t* hTable = hTableVec.data();
        uint32_t* hStamp = hStampVec.data();
        uint8_t* edgeStamp = edgeStampVec.data();

        auto X = [&](N p) -> double { return static_cast<double>(util::nth<0, Point>::get(coords[p])); };
        auto Y = [&](N p) -> double { return static_cast<double>(util::nth<1, Point>::get(coords[p])); };

        // Build half-edge twins with an undirected-edge hash; consumed slots mark linked pairs. As
        // each pair is linked we seed the stack with one representative (s, the earlier-inserted
        // edge) — this fuses the initial "push every interior edge" pass into the build, saving a
        // full O(n) scan. edgeStamp is all-zero here (balanced push/pop leaves it clean) and each
        // pair links once, so the seed write needs no dedup guard.
        int i = 0;
        for (int e = 0; e < n; e++) {
            const N a = t[e], b = t[nextHE(e)];
            const N lo = a < b ? a : b, hi = a < b ? b : a;
            uint32_t h = (uint32_t(lo) * 0x9e3779b1u ^ uint32_t(hi) * 0x85ebca6bu) & hMask;
            while (hStamp[h] == gen) {
                const int32_t s = hTable[h];
                // s == -1 marks a consumed slot (a pair already linked) — skip past it
                if (s != -1) {
                    const N sa = t[s], sb = t[nextHE(s)];
                    if ((sa == lo && sb == hi) || (sa == hi && sb == lo)) {
                        he[e] = s;
                        he[s] = e;
                        hTable[h] = -1; // link, then consume the slot
                        edgeStamp[s] = 1;
                        edgeStack[i++] = s; // seed the interior edge for the cascade
                        break;
                    }
                }
                h = (h + 1) & hMask;
            }
            if (hStamp[h] != gen) {
                hTable[h] = e;
                hStamp[h] = gen;
            } // first occurrence: insert
        }

        while (i > 0) {
            const int a = edgeStack[--i];
            edgeStamp[a] = 0;
            const int b = he[a];
            if (b == -1) continue;

            const int a0 = a - a % 3;
            const int b0 = b - b % 3;
            const int ar = a0 + (a + 2) % 3;
            const int al = a0 + (a + 1) % 3;
            const int bl = b0 + (b + 2) % 3;
            const int br = b0 + (b + 1) % 3;
            const N p0 = t[ar], pr = t[a], pl = t[al], p1 = t[bl];

            const double x0 = X(p0), y0 = Y(p0);
            const double xr = X(pr), yr = Y(pr);
            const double xl = X(pl), yl = Y(pl);
            const double x1 = X(p1), y1 = Y(p1);

            // Test inCircle first: most interior edges are already Delaunay (inCircle true → no
            // flip), so this short-circuits before the two convexity orients on the common path. The
            // quad must also be convex (both new triangles CCW) — flipping a reflex quad would push
            // a triangle outside the polygon. Boundary/hole edges self-protect via he == -1.
            if (!inCircle(x0, y0, xr, yr, xl, yl, x1, y1) && orient(x0, y0, xr, yr, x1, y1) > 0 &&
                orient(x0, y0, x1, y1, xl, yl) > 0) {
                t[a] = p1;
                t[b] = p0;
                const int32_t hbl = he[bl], har = he[ar];
                he[a] = hbl;
                if (hbl != -1) he[hbl] = a;
                he[b] = har;
                if (har != -1) he[har] = b;
                he[ar] = bl;
                he[bl] = ar;

                // re-check the quad's four outer edges; skip boundary edges (he == -1) and any
                // already queued (edgeStamp), which also keeps the stack bounded by n.
                if (hbl != -1 && edgeStamp[a] == 0) {
                    edgeStamp[a] = 1;
                    edgeStack[i++] = a;
                }
                if (har != -1 && edgeStamp[b] == 0) {
                    edgeStamp[b] = 1;
                    edgeStack[i++] = b;
                }
                if (he[al] != -1 && edgeStamp[al] == 0) {
                    edgeStamp[al] = 1;
                    edgeStack[i++] = al;
                }
                if (he[br] != -1 && edgeStamp[br] == 0) {
                    edgeStamp[br] = 1;
                    edgeStack[i++] = br;
                }
            }
        }
    }

private:
    // Reusable scratch, grown on demand like earcut's z-order arrays and reused across calls:
    //   he      = twin half-edge of each edge, or -1 on the polygon boundary
    //   hTable  = open-addressing hash, slot -> half-edge index, valid iff hStamp[slot] == gen
    //   edgeStamp = pending-in-stack flag, cleared when the edge is popped
    std::vector<int32_t> heVec, edgeStackVec, hTableVec;
    std::vector<uint32_t> hStampVec;
    std::vector<uint8_t> edgeStampVec;
    uint32_t hMask = 0, gen = 0;

    static int nextHE(int e) { return e - e % 3 + (e + 1) % 3; } // next half-edge in same triangle

    static double orient(double ax, double ay, double bx, double by, double cx, double cy) {
        return (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);
    }

    // Whether p is inside or exactly on the circumcircle of triangle (a, b, c). Sign is negated vs
    // the usual predicate to match earcut's CCW winding — the standard sign builds the anti-Delaunay
    // mesh. Cocircular quads are legal ties, so refine only flips when this returns false.
    static bool inCircle(double ax, double ay, double bx, double by, double cx, double cy, double px, double py) {
        const double dx = ax - px, dy = ay - py, ex = bx - px, ey = by - py, fx = cx - px, fy = cy - py;
        const double ap = dx * dx + dy * dy, bp = ex * ex + ey * ey, cp = fx * fx + fy * fy;
        // A near-cocircular quad is a legal Delaunay tie, but roundoff can flag both an edge and its
        // flip as illegal, cascading into an endless flip loop (#205) — so treat a determinant
        // within a small margin of zero as a tie. The determinant's worst-case roundoff error is
        // provably below 9e-16·(ap+bp+cp)² (Shewchuk-style bound), so the margin guarantees every
        // executed flip is illegal in exact arithmetic, and Lawson flipping always terminates.
        const double s = ap + bp + cp;
        return dx * (ey * cp - bp * fy) - dy * (ex * cp - bp * fx) + ap * (ex * fy - ey * fx) <= 1e-13 * s * s;
    }

    void ensureScratch(std::size_t n) {
        // edgeStack holds at most one entry per half-edge (edgeStamp dedups), so n is a safe cap.
        if (edgeStackVec.size() < n) edgeStackVec.resize(n);
        if (heVec.size() < n) heVec.resize(n);
        if (edgeStampVec.size() < n) edgeStampVec.resize(n, 0);
        std::size_t size = 1;
        while (size < n * 4) size <<= 1; // power-of-two table, load factor <= 0.25
        if (hTableVec.size() < size) {
            hTableVec.resize(size);
            hStampVec.resize(size, 0);
        }
        hMask = uint32_t(size) - 1;
    }
};

} // namespace detail

// Opt-in Delaunay-refinement post-pass for earcut() output (or any manifold triangle-index array).
// Legalizes every interior edge in place with Lawson flips. See detail::Refiner. `coords` is a
// random-access container of points indexed by vertex index; `triangles` is mutated in place.
template <typename N, typename Coords>
void refine(std::vector<N>& triangles, const Coords& coords) {
    static thread_local mapbox::detail::Refiner<N> refiner;
    refiner(triangles, coords);
}

} // namespace mapbox
