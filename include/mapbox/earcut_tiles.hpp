#pragma once

// Offline fixed-tile triangulation entry point for mapbox::earcut.
//
// Given integer-coordinate rings (one outer ring followed by mutually
// separated simple inner holes), a positive integer tile edge length and a
// finite inclusive tile-index window, buildTiles() returns, for every tile in
// the window, the genuine earcut triangulation of the part of the filled
// region (outer ring minus holes) lying inside that tile square.
//
// The boundary split points on tile grid lines are derived with exact integer
// / rational predicates from the original contour edges and the tile corners.
// Every split point carries a canonical RationalPoint identity (a pair of
// normalized rational coordinates) that is a pure function of its geometry, so
// exporting a whole window and exporting the same tile (or its neighbour)
// separately yields the same identities and ordering. No epsilon welding ever
// merges two distinct rational contacts, and no earcut diagonal is allowed to
// move a tile edge.
//
// The original header-only mapbox::earcut() and mapbox::refine() entries are
// unchanged and remain available via "earcut.hpp".

#include <cstdint>
#include <string>
#include <vector>

namespace mapbox {
namespace tiles {

// Integer coordinate point. All geometric predicates in this module are
// evaluated with __int128 intermediates over a validated finite range.
struct IntPoint {
    std::int64_t x = 0;
    std::int64_t y = 0;
};

// Inclusive tile-index window. Tile (tx, ty) covers the square
// [tx * tileSize, (tx + 1) * tileSize] x [ty * tileSize, (ty + 1) * tileSize]
// in the same y-up coordinate convention as earcut.
struct TileWindow {
    std::int64_t minX = 0;
    std::int64_t minY = 0;
    std::int64_t maxX = 0;
    std::int64_t maxY = 0;
};

struct TileConfig {
    std::int64_t tileSize = 10;
    TileWindow window;
};

// Canonical exact rational coordinate. Invariants: den > 0 and
// gcd(|num|, den) == 1. Integer coordinates have den == 1. Two geometrically
// equal rational scalars always compare equal regardless of which tile/export
// produced them; two distinct rationals never compare equal even when their
// double approximations coincide.
struct RationalId {
    std::int64_t num = 0;
    std::int64_t den = 1;

    bool operator==(const RationalId& other) const;
    bool operator!=(const RationalId& other) const;
    // Exact ordering by numeric value (cross multiplication in __int128).
    bool operator<(const RationalId& other) const;
    bool operator>(const RationalId& other) const;

    // Canonical reconstruction string: "n" for integers, "n/d" otherwise.
    std::string toString() const;
};

// Canonical identity of a 2D split point: a pair of normalized rationals.
// A pure function of the geometry, so it can be independently reconstructed
// from the integer contour edge and tile grid line that produced the point.
struct RationalPoint {
    RationalId x;
    RationalId y;

    bool operator==(const RationalPoint& other) const;
    bool operator!=(const RationalPoint& other) const;
    // Lexicographic exact ordering (x then y).
    bool operator<(const RationalPoint& other) const;

    // Canonical string, e.g. "(347/6,20)" or "(10,10)".
    std::string toString() const;
};

// Build a normalized RationalId from a numerator/denominator pair, reducing
// and fixing the sign. Reconstructable independently by callers.
RationalId makeRationalId(std::int64_t num, std::int64_t den);

// Build a canonical RationalPoint from raw rational coordinate components.
RationalPoint makeRationalPoint(std::int64_t nx, std::int64_t dx,
                                std::int64_t ny, std::int64_t dy);

// Identifies an original contour edge. `ring` indexes the rings vector passed
// to buildTiles/buildTile (0 is the outer ring); `edge` indexes the edges of
// that ring after the optional repeated closing point has been removed, i.e.
// edge e runs from ring[e] to ring[(e + 1) % ringSize].
struct SourceRef {
    int ring = 0;
    int edge = 0;

    bool operator==(const SourceRef& other) const;
    bool operator<(const SourceRef& other) const;
};

// A final mesh vertex. `x`/`y` are the exact rational coordinates evaluated to
// double for earcut/rendering; `id` is the canonical exact point identity;
// `sources` lists every original contour edge this point lies on (sorted,
// unique). A pure tile corner has an empty sources list.
struct Vertex {
    double x = 0.0;
    double y = 0.0;
    RationalPoint id;
    std::vector<SourceRef> sources;
};

// One traced boundary cycle of a tile component. role 0 = outer boundary of a
// connected solid component (CCW as stored after normalization), role 1 = a
// hole still fully contained in the tile (CW). Vertices index Tile::vertices.
// Holes cut by the tile boundary are not role-1 cycles: they are opened into
// notches and merged into an outer cycle.
struct Cycle {
    int role = 0;
    std::vector<std::uint32_t> vertices;
};

// One elementary interval of a tile side between two consecutive public split
// points. `solid` is true when this interval is part of the tile's output
// boundary (a grid fragment through solid, or a contour fragment coincident
// with the side and owned by this tile). `contour`/`sources` describe the
// original contour edge when the interval is exactly covered by one; a pure
// tile-grid interval has contour == false and empty sources.
struct ChainSegment {
    std::uint32_t a = 0;
    std::uint32_t b = 0;
    bool solid = false;
    bool contour = false;
    std::vector<SourceRef> sources;
};

// The deterministic ordered split chain of one tile side. `side` is
// 0 = left   (x = tileX * tileSize,        y in [bottom, top])
// 1 = right  (x = (tileX + 1) * tileSize,  y in [bottom, top])
// 2 = bottom (y = tileY * tileSize,        x in [left, right])
// 3 = top    (y = (tileY + 1) * tileSize,  x in [left, right])
// `axis` is 0 for a vertical side (fixed coordinate is x, ordering is +y)
// and 1 for a horizontal side (fixed coordinate is y, ordering is +x).
// `grid` is the fixed integer coordinate of the line. `ids`/`vertices` hold
// the complete common split sequence (tile corners + every contour contact),
// ordered along the positive axis; `segments` is parallel to consecutive
// pairs and carries ownership/provenance.
struct BoundaryChain {
    std::int64_t tileX = 0;
    std::int64_t tileY = 0;
    int side = 0;
    int axis = 0;
    std::int64_t grid = 0;
    std::vector<std::uint32_t> vertices;
    std::vector<RationalPoint> ids;
    std::vector<ChainSegment> segments;
};

struct Tile {
    std::int64_t x = 0;
    std::int64_t y = 0;
    // True when the tile contains no positive-area solid piece.
    bool empty = true;

    std::vector<Vertex> vertices;
    // Flat CCW triangle triples indexing vertices.
    std::vector<std::uint32_t> triangles;
    // Boundary cycles actually triangulated, grouped per connected component.
    std::vector<Cycle> cycles;
    // Exactly four chains, one per tile side.
    std::vector<BoundaryChain> chains;

    // Index of the vertex with the given canonical point identity, or -1.
    int findVertex(const RationalPoint& id) const;
};

struct Result {
    // False for invalid configuration/geometry: `error` describes the cause
    // and `tiles` is empty (atomic: no half output).
    bool ok = false;
    std::string error;
    // One Tile per window cell, ordered by increasing tileY then tileX.
    std::vector<Tile> tiles;

    const Tile* find(std::int64_t tx, std::int64_t ty) const;
    Tile* find(std::int64_t tx, std::int64_t ty);
};

// Build all tiles of the finite window. Validation is whole-call: an invalid
// tile size/window or invalid geometry fails the entire call without returning
// partial tiles.
Result buildTiles(const std::vector<std::vector<IntPoint>>& rings,
                  const TileConfig& config);

// Convenience entry for a single tile (equivalent to a one-cell window). The
// per-tile result is independent of neighbouring exports, so requesting the
// left and right tile separately reproduces their shared chain identities.
Result buildTile(const std::vector<std::vector<IntPoint>>& rings,
                 std::int64_t tileSize, std::int64_t tx, std::int64_t ty);

} // namespace tiles
} // namespace mapbox
