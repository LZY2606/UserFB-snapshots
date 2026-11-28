#ifndef ANDREW_LIM_GRAPHICS_RETAINED_RENDERER_H
#define ANDREW_LIM_GRAPHICS_RETAINED_RENDERER_H

#include "TriangleDrawer.h"
#include "ImageData.h"
#include "Grid.h"
#include "Vector3f.h"
#include <cstdint>
#include <map>
#include <memory>
#include <vector>

namespace al { namespace graphics {

// Material description held by every retained object.
// The texture is deep-copied when present: mutating or destroying the
// caller's ImageData after RetainedRenderer::set() cannot affect the scene.
// A heap-held texture avoids copying a default (empty) ImageData, whose
// copy is undefined in this codebase.
class Material
{
public:
  TriangleDrawer::DrawMode drawMode;
  TriangleDrawer::LightsStyle lightsStyle;
  Vector3f lightDirection;
  bool hasTexture;
  std::shared_ptr<ImageData> texture;

  Material(TriangleDrawer::DrawMode drawMode = TriangleDrawer::DRAW_SOLID,
           TriangleDrawer::LightsStyle lightsStyle =
             TriangleDrawer::LIGHTS_STYLE_SMOOTH,
           const Vector3f& lightDirection = Vector3f(1.0f, 0.0f, 1.0f),
           const ImageData* textureImageData = 0)
  : drawMode(drawMode)
  , lightsStyle(lightsStyle)
  , lightDirection(G3D::normalize(lightDirection))
  , hasTexture(textureImageData != 0)
  , texture(textureImageData
            ? std::shared_ptr<ImageData>(new ImageData(*textureImageData))
            : std::shared_ptr<ImageData>())
  {
  }
};

// Counters describing the raster work done by the last flush().
struct RenderStats
{
  unsigned dirty_tiles;      // tiles actually cleared and replayed
  unsigned candidate_visits; // object candidates examined via tile index
  unsigned raster_calls;     // actual TriangleDrawer::triangle() calls

  RenderStats() : dirty_tiles(0), candidate_visits(0), raster_calls(0) {}
};

// Retained-mode renderer.
//
// Objects are published with set()/erase() and only repainted on flush().
// The canvas is partitioned into 8x8 tiles. Every object remembers the tiles
// its triangles may touch; a reverse index maps every tile back to the
// objects that may draw there. A flush clears only the tiles made dirty by
// the pending changes (union of old and new coverage) and replays the local
// candidates in object draw order through the unchanged TriangleDrawer
// filling paths, clipped by a per-tile scissor.
class RetainedRenderer
{
public:
  static const unsigned TILE_SIZE = 8;

  RetainedRenderer(unsigned width, unsigned height,
                   TriangleDrawer::Algo algo, u32 background);

  // Inserts or replaces an object. Triangles and the material (including its
  // texture) are copied. A new id is drawn after all existing objects;
  // replacing an existing id keeps its draw order.
  void set(uint64_t id,
           const std::vector<Triangle>& triangles,
           const Material& material);

  // Removes an object. A later set() with the same id counts as a new
  // insertion and is drawn last. Returns false when the id is unknown.
  bool erase(uint64_t id);

  // Applies every pending set()/erase() through the local redraw path.
  // The first flush initializes the whole canvas; a flush without pending
  // changes performs no raster work and reports zeroed stats.
  void flush();

  const ImageData& image() const { return image_; }
  const ZBuffer& depth() const { return depth_; }
  RenderStats stats() const { return stats_; }

  unsigned width() const { return width_; }
  unsigned height() const { return height_; }

private:
  struct Object
  {
    uint64_t id;
    std::vector<Triangle> triangles;
    Material material;
    std::vector<unsigned> tiles; // sorted unique tile membership
    std::size_t order;           // current position in draw order
  };

  unsigned width_;
  unsigned height_;
  unsigned tilesX_;
  unsigned tilesY_;
  TriangleDrawer::Algo algo_;
  u32 background_;
  ImageData image_;
  ZBuffer depth_;
  TriangleDrawer drawer_;
  std::map<uint64_t, Object> objects_;
  std::vector<Object*> drawOrder_;
  // Reverse candidate index: tile index -> objects covering that tile.
  std::vector<std::vector<Object*> > tileCandidates_;
  std::vector<unsigned char> dirty_;
  bool everFlushed_;
  RenderStats stats_;

  unsigned tileCount() const { return tilesX_ * tilesY_; }
  void computeTiles(Object& object) const;
  void markDirty(const std::vector<unsigned>& tiles);
  void removeFromTileIndex(Object& object);
  void addToTileIndex(Object& object);
  void clearTile(unsigned tileIndex);
  void applyMaterial(Object& object);
};

} // namespace graphics
} // namespace al

#endif
