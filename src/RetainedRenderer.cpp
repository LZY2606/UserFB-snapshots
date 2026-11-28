#include "RetainedRenderer.h"
#include <algorithm>
#include <cmath>
#include <limits>

using namespace al::graphics;
using namespace std;

RetainedRenderer::RetainedRenderer(unsigned width, unsigned height,
                                   TriangleDrawer::Algo algo, u32 background)
: width_(width)
, height_(height)
, tilesX_((width + TILE_SIZE - 1) / TILE_SIZE)
, tilesY_((height + TILE_SIZE - 1) / TILE_SIZE)
, algo_(algo)
, background_(background)
, image_(width, height)
, depth_(width, height)
, drawer_(&depth_)
, tileCandidates_(tileCount())
, dirty_(tileCount(), 0)
, everFlushed_(false)
{
  image_.fill(background_);
  depth_.fill(numeric_limits<double>::infinity());
  drawer_.algo = algo_;
  drawer_.clearScissor();
}

void RetainedRenderer::computeTiles(Object& object) const
{
  object.tiles.clear();
  if (object.triangles.empty()) {
    return;
  }
  // Conservative coverage: every tile intersected by the union of the
  // triangle bounding boxes.
  float minXf = object.triangles[0][0].x();
  float maxXf = minXf;
  float minYf = object.triangles[0][0].y();
  float maxYf = minYf;
  for (size_t i = 0; i < object.triangles.size(); ++i) {
    const Triangle& t = object.triangles[i];
    for (int v = 0; v < 3; ++v) {
      minXf = min(minXf, t[v].x());
      maxXf = max(maxXf, t[v].x());
      minYf = min(minYf, t[v].y());
      maxYf = max(maxYf, t[v].y());
    }
  }
  int x0 = max(0, (int)floorf(minXf / (float)TILE_SIZE));
  int x1 = min((int)tilesX_ - 1, (int)floorf(maxXf / (float)TILE_SIZE));
  int y0 = max(0, (int)floorf(minYf / (float)TILE_SIZE));
  int y1 = min((int)tilesY_ - 1, (int)floorf(maxYf / (float)TILE_SIZE));
  for (int ty = y0; ty <= y1; ++ty) {
    for (int tx = x0; tx <= x1; ++tx) {
      object.tiles.push_back((unsigned)(ty * tilesX_ + tx));
    }
  }
}

void RetainedRenderer::markDirty(const std::vector<unsigned>& tiles)
{
  for (size_t i = 0; i < tiles.size(); ++i) {
    dirty_[tiles[i]] = 1;
  }
}

void RetainedRenderer::removeFromTileIndex(Object& object)
{
  for (size_t i = 0; i < object.tiles.size(); ++i) {
    vector<Object*>& candidates = tileCandidates_[object.tiles[i]];
    candidates.erase(remove(candidates.begin(), candidates.end(), &object),
                     candidates.end());
  }
}

void RetainedRenderer::addToTileIndex(Object& object)
{
  // Insert ahead of every candidate with a later draw order so every tile
  // list stays in object draw order. A new object has the largest order and
  // naturally appends; a replacement keeps its order and returns to the
  // same position.
  for (size_t i = 0; i < object.tiles.size(); ++i) {
    vector<Object*>& candidates = tileCandidates_[object.tiles[i]];
    vector<Object*>::iterator pos = candidates.begin();
    while (pos != candidates.end() && (*pos)->order <= object.order) {
      ++pos;
    }
    candidates.insert(pos, &object);
  }
}

void RetainedRenderer::set(uint64_t id,
                           const std::vector<Triangle>& triangles,
                           const Material& material)
{
  map<uint64_t, Object>::iterator it = objects_.find(id);
  if (it == objects_.end()) {
    // New insertion: drawn after every existing object.
    Object object;
    object.id = id;
    object.triangles = triangles;
    object.material = material;
    object.order = drawOrder_.size();
    computeTiles(object);
    pair<map<uint64_t, Object>::iterator, bool> inserted =
      objects_.insert(make_pair(id, object));
    Object* stored = &inserted.first->second;
    drawOrder_.push_back(stored);
    addToTileIndex(*stored);
    markDirty(stored->tiles);
    return;
  }

  // Replacement: draw order is preserved; old and new coverage both go dirty.
  Object& object = it->second;
  markDirty(object.tiles);
  removeFromTileIndex(object);
  object.triangles = triangles;
  object.material = material;
  computeTiles(object);
  addToTileIndex(object);
  markDirty(object.tiles);
}

bool RetainedRenderer::erase(uint64_t id)
{
  map<uint64_t, Object>::iterator it = objects_.find(id);
  if (it == objects_.end()) {
    return false;
  }
  Object& object = it->second;
  markDirty(object.tiles);
  removeFromTileIndex(object);
  drawOrder_.erase(remove(drawOrder_.begin(), drawOrder_.end(), &object),
                   drawOrder_.end());
  for (size_t i = 0; i < drawOrder_.size(); ++i) {
    drawOrder_[i]->order = i;
  }
  objects_.erase(it);
  return true;
}

void RetainedRenderer::clearTile(unsigned tileIndex)
{
  const unsigned tx = tileIndex % tilesX_;
  const unsigned ty = tileIndex / tilesX_;
  const int x0 = (int)(tx * TILE_SIZE);
  const int y0 = (int)(ty * TILE_SIZE);
  const int x1 = min((int)width_, x0 + (int)TILE_SIZE);
  const int y1 = min((int)height_, y0 + (int)TILE_SIZE);
  const double inf = numeric_limits<double>::infinity();
  for (int y = y0; y < y1; ++y) {
    for (int x = x0; x < x1; ++x) {
      image_.setPixel((u32)x, (u32)y, background_);
      depth_.unsafeSet((size_t)x, (size_t)y, inf);
    }
  }
}

void RetainedRenderer::applyMaterial(Object& object)
{
  drawer_.drawMode = object.material.drawMode;
  drawer_.lightsStyle = object.material.lightsStyle;
  drawer_.lightDirection = object.material.lightDirection;
  drawer_.textureImageData =
    object.material.hasTexture ? object.material.texture.get() : 0;
}

void RetainedRenderer::flush()
{
  stats_ = RenderStats();
  if (!everFlushed_) {
    fill(dirty_.begin(), dirty_.end(), (unsigned char)1);
    everFlushed_ = true;
  }

  bool anyDirty = false;
  for (size_t i = 0; i < dirty_.size(); ++i) {
    if (dirty_[i]) {
      anyDirty = true;
      break;
    }
  }
  if (!anyDirty) {
    // No pending changes: leave every byte untouched and do no raster work.
    return;
  }

  for (unsigned tileIndex = 0; tileIndex < tileCount(); ++tileIndex) {
    if (!dirty_[tileIndex]) {
      continue;
    }
    ++stats_.dirty_tiles;
    clearTile(tileIndex);

    const unsigned tx = tileIndex % tilesX_;
    const unsigned ty = tileIndex / tilesX_;
    const int sx0 = (int)(tx * TILE_SIZE);
    const int sy0 = (int)(ty * TILE_SIZE);
    const int sx1 = min((int)width_, sx0 + (int)TILE_SIZE);
    const int sy1 = min((int)height_, sy0 + (int)TILE_SIZE);
    // Half-open scissor; every fill path clips to exactly this tile.
    drawer_.setScissor(sx0, sx1, sy0, sy1);

    const vector<Object*>& candidates = tileCandidates_[tileIndex];
    // Candidates are stored in object draw order.
    for (size_t c = 0; c < candidates.size(); ++c) {
      ++stats_.candidate_visits;
      Object& object = *candidates[c];
      applyMaterial(object);
      for (size_t k = 0; k < object.triangles.size(); ++k) {
        ++stats_.raster_calls;
        drawer_.triangle(image_, object.triangles[k]);
      }
    }
  }

  fill(dirty_.begin(), dirty_.end(), (unsigned char)0);
  drawer_.clearScissor();
}
