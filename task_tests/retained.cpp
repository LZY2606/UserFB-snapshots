#include "RetainedRenderer.h"
#include "TriangleDrawer.h"
#include "../task_support/check.h"
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <vector>

using namespace al::graphics;
using namespace std;

namespace {

const double INF = numeric_limits<double>::infinity();

// CCW (y-down) triangle like the baseline sample: top-left, bottom-left,
// top-right gives a negative 2D cross product.
Triangle makeTri(float x1, float y1, float x2, float y2,
                 float x3, float y3, float w, u32 color)
{
  Triangle t(x1, y1, 0, x2, y2, 0, x3, y3, 0, color);
  for (int i = 0; i < 3; ++i) {
    t[i].pos.w() = w;
  }
  t.setTexUVs(0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f);
  return t;
}

Triangle shadedTri(float x1, float y1, float x2, float y2,
                   float x3, float y3, float w,
                   float r, float g, float b)
{
  Triangle t = makeTri(x1, y1, x2, y2, x3, y3, w, 0);
  for (int i = 0; i < 3; ++i) {
    t[i].rgb = Vector3f(r, g, b);
  }
  return t;
}

Material solidMaterial(TriangleDrawer::LightsStyle lights =
                         TriangleDrawer::LIGHTS_STYLE_NONE)
{
  return Material(TriangleDrawer::DRAW_SOLID, lights,
                  Vector3f(1.0f, 0.0f, 1.0f), 0);
}

Material textureMaterial(TriangleDrawer::DrawMode mode,
                         const ImageData& texture,
                         TriangleDrawer::LightsStyle lights =
                           TriangleDrawer::LIGHTS_STYLE_NONE)
{
  return Material(mode, lights, Vector3f(1.0f, 0.0f, 1.0f), &texture);
}

// Asymmetric, non-square texture with a few fully transparent texels.
ImageData makeAsymmetricTexture(u32 seed)
{
  const int w = 5;
  const int h = 3;
  ImageData tex((u32)w, (u32)h);
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      const bool hole = (x == 1 && y == 1) || (x == 4 && y == 0);
      const u8 a = hole ? 0 : 255;
      const u8 r = (u8)((seed + 17 * x + 31 * y) & 255);
      const u8 g = (u8)((seed + 53 * x + 5 * y) & 255);
      const u8 b = (u8)((seed + 7 * x + 71 * y) & 255);
      tex.setPixel((u32)x, (u32)y, ImageData::makePixel(r, g, b, a));
    }
  }
  return tex;
}

struct SceneObject
{
  uint64_t id;
  vector<Triangle> tris;
  Material mat;
};

void sceneSet(vector<SceneObject>& scene, uint64_t id,
              const vector<Triangle>& tris, const Material& mat)
{
  for (size_t i = 0; i < scene.size(); ++i) {
    if (scene[i].id == id) {
      scene[i].tris = tris;
      scene[i].mat = mat;
      return;
    }
  }
  SceneObject obj;
  obj.id = id;
  obj.tris = tris;
  obj.mat = mat;
  scene.push_back(obj);
}

bool sceneErase(vector<SceneObject>& scene, uint64_t id)
{
  for (size_t i = 0; i < scene.size(); ++i) {
    if (scene[i].id == id) {
      scene.erase(scene.begin() + i);
      return true;
    }
  }
  return false;
}

// Independent full-frame reference: plain TriangleDrawer, no scissor,
// objects replayed in the same draw order.
void refRender(TriangleDrawer::Algo algo, u32 bg,
               vector<SceneObject>& scene,
               ImageData& image, ZBuffer& z)
{
  image.fill(bg);
  z.fill(INF);
  TriangleDrawer drawer(&z);
  drawer.algo = algo;
  drawer.clearScissor();
  for (size_t i = 0; i < scene.size(); ++i) {
    drawer.drawMode = scene[i].mat.drawMode;
    drawer.lightsStyle = scene[i].mat.lightsStyle;
    drawer.lightDirection = scene[i].mat.lightDirection;
    drawer.textureImageData =
      scene[i].mat.hasTexture ? scene[i].mat.texture.get() : 0;
    for (size_t k = 0; k < scene[i].tris.size(); ++k) {
      drawer.triangle(image, scene[i].tris[k]);
    }
  }
}

bool sameImage(const ImageData& a, const ImageData& b)
{
  if (a.width() != b.width() || a.height() != b.height()) {
    return false;
  }
  for (u32 y = 0; y < a.height(); ++y) {
    for (u32 x = 0; x < a.width(); ++x) {
      if (a.getPixel(x, y) != b.getPixel(x, y)) {
        return false;
      }
    }
  }
  return true;
}

bool depthClose(double got, double expected)
{
  if (isinf(got) || isinf(expected)) {
    return isinf(got) && isinf(expected);
  }
  const double scale = max(1.0, fabs(expected));
  return fabs(got - expected) <= 1e-6 * scale;
}

// Grid::unsafeGet is not const-qualified, so read through the const
// operator() instead.
double zget(const ZBuffer& z, int x, int y)
{
  return z((size_t)x, (size_t)y);
}

bool sameDepth(const ZBuffer& a, const ZBuffer& b)
{
  if (a.width() != b.width() || a.height() != b.height()) {
    return false;
  }
  for (size_t y = 0; y < a.height(); ++y) {
    for (size_t x = 0; x < a.width(); ++x) {
      if (!depthClose(a(x, y), b(x, y))) {
        return false;
      }
    }
  }
  return true;
}

bool matchesReference(RetainedRenderer& rr,
                      TriangleDrawer::Algo algo, u32 bg,
                      vector<SceneObject>& scene)
{
  ImageData refImage(rr.width(), rr.height());
  ZBuffer refZ(rr.width(), rr.height());
  refRender(algo, bg, scene, refImage, refZ);
  return sameImage(rr.image(), refImage) && sameDepth(rr.depth(), refZ);
}

// A multi-object scene exercising overlap, depth ordering, cross-tile
// triangles and one flat-lit object.
vector<SceneObject> buildMixedScene(unsigned W, unsigned H)
{
  (void)W; (void)H;
  vector<SceneObject> scene;
  const u32 red = ImageData::makePixel(220, 20, 20, 255);
  const u32 green = ImageData::makePixel(20, 200, 40, 255);
  const u32 blue = ImageData::makePixel(30, 40, 220, 255);
  const u32 cyan = ImageData::makePixel(10, 210, 210, 255);

  SceneObject back;
  back.id = 1;
  back.tris.push_back(makeTri(2, 2, 2, 30, 33, 2, 8.0f, green));
  back.mat = solidMaterial();
  scene.push_back(back);

  SceneObject front;
  front.id = 2;
  front.tris.push_back(makeTri(4, 4, 4, 14, 16, 4, 2.0f, red));
  front.mat = solidMaterial();
  scene.push_back(front);

  SceneObject cross;
  cross.id = 3;
  cross.tris.push_back(makeTri(10, 10, 12, 34, 35, 12, 5.0f, blue));
  Triangle lit = makeTri(20, 18, 22, 30, 34, 20, 6.0f, cyan);
  lit.normal = Vector3f(0.0f, 0.0f, 1.0f);
  cross.tris.push_back(lit);
  cross.mat = solidMaterial(TriangleDrawer::LIGHTS_STYLE_FLAT);
  scene.push_back(cross);

  return scene;
}

void publishScene(RetainedRenderer& rr, const vector<SceneObject>& scene)
{
  for (size_t i = 0; i < scene.size(); ++i) {
    rr.set(scene[i].id, scene[i].tris, scene[i].mat);
  }
}

// ---------------------------------------------------------------------------
// damage group
// ---------------------------------------------------------------------------

int runFirstFlushAllAlgos()
{
  const unsigned W = 37;
  const unsigned H = 29; // neither dimension is a multiple of 8
  const u32 bg = ImageData::makePixel(12, 34, 56, 255);
  for (int a = 0; a < 4; ++a) {
    TriangleDrawer::Algo algo = (TriangleDrawer::Algo)a;
    vector<SceneObject> scene = buildMixedScene(W, H);
    RetainedRenderer rr(W, H, algo, bg);
    publishScene(rr, scene);
    rr.flush();
    TASK_CHECK(matchesReference(rr, algo, bg, scene));
    TASK_CHECK(rr.stats().dirty_tiles ==
                 (W + 7) / 8 * ((H + 7) / 8));
    TASK_CHECK(rr.stats().raster_calls > 0);
    // Every visited object carries at least one triangle, so raster calls
    // are at least the candidate visits.
    TASK_CHECK(rr.stats().candidate_visits > 0);
    TASK_CHECK(rr.stats().raster_calls >= rr.stats().candidate_visits);
  }
  return 0;
}

int runMoveAndEraseReveal()
{
  const unsigned W = 40;
  const unsigned H = 33;
  const u32 bg = ImageData::makePixel(0, 0, 0, 255);
  const u32 red = ImageData::makePixel(230, 10, 10, 255);
  const u32 green = ImageData::makePixel(10, 220, 10, 255);
  for (int a = 0; a < 4; ++a) {
    TriangleDrawer::Algo algo = (TriangleDrawer::Algo)a;
    vector<SceneObject> scene;
    sceneSet(scene, 10, vector<Triangle>(1,
      makeTri(3, 3, 3, 28, 30, 3, 8.0f, green)), solidMaterial());
    sceneSet(scene, 20, vector<Triangle>(1,
      makeTri(5, 5, 5, 12, 14, 5, 2.0f, red)), solidMaterial());

    RetainedRenderer rr(W, H, algo, bg);
    publishScene(rr, scene);
    rr.flush();
    TASK_CHECK(matchesReference(rr, algo, bg, scene));
    // Front object covers (7,7).
    TASK_CHECK(rr.image().getPixel(7, 7) == red);

    // Move the front object far away: the back object must show through.
    vector<Triangle> moved(1,
      makeTri(24, 20, 24, 28, 33, 20, 2.0f, red));
    rr.set(20, moved, solidMaterial());
    sceneSet(scene, 20, moved, solidMaterial());
    rr.flush();
    TASK_CHECK(matchesReference(rr, algo, bg, scene));
    TASK_CHECK(rr.image().getPixel(7, 7) == green);
    TASK_CHECK(depthClose(zget(rr.depth(), 7, 7), 8.0));

    // Erase it outright: still the back object, then erase the back object
    // to expose background and infinite depth.
    TASK_CHECK(rr.erase(20));
    TASK_CHECK(!rr.erase(20));
    TASK_CHECK(sceneErase(scene, 20));
    rr.flush();
    TASK_CHECK(matchesReference(rr, algo, bg, scene));
    TASK_CHECK(rr.image().getPixel(7, 7) == green);

    TASK_CHECK(rr.erase(10));
    TASK_CHECK(sceneErase(scene, 10));
    rr.flush();
    TASK_CHECK(matchesReference(rr, algo, bg, scene));
    TASK_CHECK(rr.image().getPixel(7, 7) == bg);
    TASK_CHECK(isinf(zget(rr.depth(), 7, 7)));
  }
  return 0;
}

int runEqualDepthReplaceReinsert()
{
  const unsigned W = 32;
  const unsigned H = 24;
  const u32 bg = ImageData::makePixel(0, 0, 0, 255);
  const u32 red = ImageData::makePixel(230, 10, 10, 255);
  const u32 green = ImageData::makePixel(10, 220, 10, 255);
  const u32 blue = ImageData::makePixel(40, 60, 230, 255);
  for (int a = 0; a < 4; ++a) {
    TriangleDrawer::Algo algo = (TriangleDrawer::Algo)a;
    vector<SceneObject> scene;
    sceneSet(scene, 1, vector<Triangle>(1,
      makeTri(3, 3, 3, 20, 20, 3, 4.0f, red)), solidMaterial());
    sceneSet(scene, 2, vector<Triangle>(1,
      makeTri(5, 5, 5, 18, 18, 5, 4.0f, green)), solidMaterial());

    RetainedRenderer rr(W, H, algo, bg);
    publishScene(rr, scene);
    rr.flush();
    // Equal depth: the first drawn object keeps the pixel.
    TASK_CHECK(rr.image().getPixel(8, 8) == red);
    TASK_CHECK(matchesReference(rr, algo, bg, scene));

    // Replace object 1 in place: draw order is preserved, it still wins.
    vector<Triangle> replaced(1,
      makeTri(3, 3, 3, 20, 20, 3, 4.0f, blue));
    rr.set(1, replaced, solidMaterial());
    sceneSet(scene, 1, replaced, solidMaterial());
    rr.flush();
    TASK_CHECK(rr.image().getPixel(8, 8) == blue);
    TASK_CHECK(matchesReference(rr, algo, bg, scene));

    // Erase and reinsert object 1: it now draws last and loses to object 2.
    TASK_CHECK(rr.erase(1));
    TASK_CHECK(sceneErase(scene, 1));
    rr.set(1, replaced, solidMaterial());
    sceneSet(scene, 1, replaced, solidMaterial());
    rr.flush();
    TASK_CHECK(rr.image().getPixel(8, 8) == green);
    TASK_CHECK(matchesReference(rr, algo, bg, scene));
  }
  return 0;
}

int runTextureSnapshotAlphaHoles()
{
  const unsigned W = 33;
  const unsigned H = 25;
  const u32 bg = ImageData::makePixel(90, 90, 90, 255);
  const TriangleDrawer::DrawMode texModes[2] = {
    TriangleDrawer::DRAW_PERSPECTIVE, TriangleDrawer::DRAW_AFFINE
  };
  for (int a = 0; a < 4; ++a) {
    TriangleDrawer::Algo algo = (TriangleDrawer::Algo)a;
    for (int mi = 0; mi < 2; ++mi) {
      TriangleDrawer::DrawMode mode = texModes[mi];
      ImageData snapshot = makeAsymmetricTexture(11);
      ImageData texture = snapshot; // caller's copy, mutated later
      Material mat = textureMaterial(mode, texture);

      vector<Triangle> tris(1, makeTri(2, 2, 4, 22, 26, 3, 3.0f, 0));
      vector<SceneObject> scene;
      sceneSet(scene, 7, tris, textureMaterial(mode, snapshot));

      RetainedRenderer rr(W, H, algo, bg);
      rr.set(7, tris, mat);

      // The caller is free to mutate or destroy both originals after set().
      texture.fill(ImageData::makePixel(255, 0, 255, 255));
      tris.clear();

      rr.flush();
      TASK_CHECK(matchesReference(rr, algo, bg, scene));

      // A transparent texel writes neither color nor depth: the background
      // pixel and infinite depth survive.
      bool foundHole = false;
      for (u32 y = 0; y < H && !foundHole; ++y) {
        for (u32 x = 0; x < W && !foundHole; ++x) {
          if (rr.image().getPixel(x, y) == bg &&
              isinf(zget(rr.depth(), (int)x, (int)y))) {
            foundHole = true;
          }
        }
      }
      TASK_CHECK(foundHole);

      // Publishing a changed texture through set() updates the snapshot.
      ImageData changed = makeAsymmetricTexture(99);
      vector<Triangle> tris2(1, makeTri(2, 2, 4, 22, 26, 3, 3.0f, 0));
      Material mat2 = textureMaterial(mode, changed);
      rr.set(7, tris2, mat2);
      sceneSet(scene, 7, tris2, textureMaterial(mode, changed));
      rr.flush();
      TASK_CHECK(matchesReference(rr, algo, bg, scene));
    }
  }
  return 0;
}

// A front object with a fully transparent texel must let the object behind
// it show through, both on the first full flush and on a later local flush.
int runAlphaHoleRevealsBehind()
{
  const unsigned W = 32;
  const unsigned H = 24;
  const u32 bg = ImageData::makePixel(0, 0, 0, 255);
  const u32 green = ImageData::makePixel(20, 200, 40, 255);
  for (int a = 0; a < 4; ++a) {
    TriangleDrawer::Algo algo = (TriangleDrawer::Algo)a;
    ImageData texture = makeAsymmetricTexture(5);

    vector<SceneObject> scene;
    // Opaque back object covering the same region.
    sceneSet(scene, 1, vector<Triangle>(1,
      makeTri(2, 2, 4, 22, 26, 3, 9.0f, green)), solidMaterial());
    // Front object textured with an alpha hole.
    Triangle front = makeTri(2, 2, 4, 22, 26, 3, 2.0f, 0);
    sceneSet(scene, 2, vector<Triangle>(1, front),
             textureMaterial(TriangleDrawer::DRAW_PERSPECTIVE, texture));

    RetainedRenderer rr(W, H, algo, bg);
    publishScene(rr, scene);
    rr.flush();
    TASK_CHECK(matchesReference(rr, algo, bg, scene));

    // Some hole pixel shows the back object's color with the back depth.
    bool sawBehind = false;
    for (u32 y = 0; y < H && !sawBehind; ++y) {
      for (u32 x = 0; x < W && !sawBehind; ++x) {
        if (rr.image().getPixel(x, y) == green &&
            depthClose(zget(rr.depth(), (int)x, (int)y), 9.0)) {
          sawBehind = true;
        }
      }
    }
    TASK_CHECK(sawBehind);

    // Force a local replay of the same tiles by replacing the back object
    // with an identical-but-republished one; the hole must still reveal it.
    rr.set(1, vector<Triangle>(1,
      makeTri(2, 2, 4, 22, 26, 3, 9.0f, green)), solidMaterial());
    rr.flush();
    TASK_CHECK(matchesReference(rr, algo, bg, scene));
    sawBehind = false;
    for (u32 y = 0; y < H && !sawBehind; ++y) {
      for (u32 x = 0; x < W && !sawBehind; ++x) {
        if (rr.image().getPixel(x, y) == green &&
            depthClose(zget(rr.depth(), (int)x, (int)y), 9.0)) {
          sawBehind = true;
        }
      }
    }
    TASK_CHECK(sawBehind);
  }
  return 0;
}

int runCrossTileContinuousUpdates()
{
  const unsigned W = 41;
  const unsigned H = 31;
  const u32 bg = ImageData::makePixel(5, 5, 5, 255);
  const u32 yellow = ImageData::makePixel(230, 220, 20, 255);
  const u32 magenta = ImageData::makePixel(220, 30, 220, 255);
  for (int a = 0; a < 4; ++a) {
    TriangleDrawer::Algo algo = (TriangleDrawer::Algo)a;
    vector<SceneObject> scene;
    sceneSet(scene, 1, vector<Triangle>(1,
      makeTri(2, 2, 6, 28, 38, 4, 7.0f, yellow)), solidMaterial());
    RetainedRenderer rr(W, H, algo, bg);
    publishScene(rr, scene);
    rr.flush();
    TASK_CHECK(matchesReference(rr, algo, bg, scene));

    // A series of replacements, inserts and deletions with a flush between
    // every change: no stale pixels may survive.
    vector<Triangle> shifted(1,
      makeTri(3, 3, 7, 27, 37, 5, 7.0f, yellow));
    rr.set(1, shifted, solidMaterial());
    sceneSet(scene, 1, shifted, solidMaterial());
    rr.flush();
    TASK_CHECK(matchesReference(rr, algo, bg, scene));

    vector<Triangle> small(1,
      makeTri(12, 12, 12, 20, 22, 12, 3.0f, magenta));
    rr.set(2, small, solidMaterial());
    sceneSet(scene, 2, small, solidMaterial());
    rr.flush();
    TASK_CHECK(matchesReference(rr, algo, bg, scene));

    vector<Triangle> smallMoved(1,
      makeTri(25, 18, 25, 26, 34, 18, 3.0f, magenta));
    rr.set(2, smallMoved, solidMaterial());
    sceneSet(scene, 2, smallMoved, solidMaterial());
    rr.flush();
    TASK_CHECK(matchesReference(rr, algo, bg, scene));

    TASK_CHECK(rr.erase(1));
    TASK_CHECK(sceneErase(scene, 1));
    rr.flush();
    TASK_CHECK(matchesReference(rr, algo, bg, scene));

    rr.set(3, vector<Triangle>(1,
      makeTri(1, 1, 1, 8, 10, 1, 1.5f, yellow)), solidMaterial());
    sceneSet(scene, 3, vector<Triangle>(1,
      makeTri(1, 1, 1, 8, 10, 1, 1.5f, yellow)), solidMaterial());
    rr.flush();
    TASK_CHECK(matchesReference(rr, algo, bg, scene));
  }
  return 0;
}

int runIdleFlushAndCleanTiles()
{
  const unsigned W = 34;
  const unsigned H = 26;
  const u32 bg = ImageData::makePixel(7, 8, 9, 255);
  const u32 red = ImageData::makePixel(220, 10, 10, 255);
  const u32 green = ImageData::makePixel(10, 220, 10, 255);
  RetainedRenderer rr(W, H, TriangleDrawer::BARYCENTRIC_O1, bg);
  rr.set(1, vector<Triangle>(1, makeTri(2, 2, 2, 10, 12, 2, 3.0f, red)),
         solidMaterial());
  rr.flush();

  // Idle flush: zero raster work, every byte preserved.
  ImageData before(rr.image());
  rr.flush();
  TASK_CHECK(rr.stats().dirty_tiles == 0);
  TASK_CHECK(rr.stats().candidate_visits == 0);
  TASK_CHECK(rr.stats().raster_calls == 0);
  TASK_CHECK(sameImage(before, rr.image()));

  // Update an object in the top-left corner: a far bottom-right tile that
  // no object touches must keep its exact bytes and infinite depth.
  const unsigned farTileX = (W / 8) - 1;
  const unsigned farTileY = (H / 8) - 1;
  const int px = farTileX * 8 + 2;
  const int py = farTileY * 8 + 2;
  const u32 farPixel = rr.image().getPixel((u32)px, (u32)py);
  const double farDepth = zget(rr.depth(), px, py);

  rr.set(1, vector<Triangle>(1, makeTri(3, 3, 3, 11, 13, 3, 3.0f, green)),
         solidMaterial());
  rr.flush();
  TASK_CHECK(rr.image().getPixel((u32)px, (u32)py) == farPixel);
  TASK_CHECK(depthClose(zget(rr.depth(), px, py), farDepth));
  TASK_CHECK(isinf(zget(rr.depth(), px, py)));
  return 0;
}

int runBatchedUpdatesOneFlush()
{
  const unsigned W = 48;
  const unsigned H = 40;
  const u32 bg = ImageData::makePixel(1, 2, 3, 255);
  const u32 red = ImageData::makePixel(220, 10, 10, 255);
  const u32 green = ImageData::makePixel(10, 220, 10, 255);
  const u32 blue = ImageData::makePixel(30, 60, 230, 255);
  const u32 white = ImageData::makePixel(240, 240, 240, 255);
  for (int a = 0; a < 4; ++a) {
    TriangleDrawer::Algo algo = (TriangleDrawer::Algo)a;
    vector<SceneObject> scene;
    sceneSet(scene, 1, vector<Triangle>(1,
      makeTri(2, 2, 2, 18, 18, 2, 6.0f, red)), solidMaterial());
    sceneSet(scene, 2, vector<Triangle>(1,
      makeTri(20, 20, 20, 36, 36, 20, 4.0f, green)), solidMaterial());
    sceneSet(scene, 3, vector<Triangle>(1,
      makeTri(30, 2, 30, 12, 42, 2, 3.0f, blue)), solidMaterial());

    RetainedRenderer rr(W, H, algo, bg);
    publishScene(rr, scene);
    rr.flush();
    TASK_CHECK(matchesReference(rr, algo, bg, scene));

    // Batch many changes without an intervening flush:
    // move object 1, delete object 3, replace object 2 and add a new one.
    vector<Triangle> moved1(1,
      makeTri(6, 24, 6, 38, 22, 24, 6.0f, red));
    rr.set(1, moved1, solidMaterial());
    sceneSet(scene, 1, moved1, solidMaterial());

    TASK_CHECK(rr.erase(3));
    TASK_CHECK(sceneErase(scene, 3));

    vector<Triangle> replaced2(1,
      makeTri(20, 20, 20, 36, 36, 20, 2.5f, white));
    rr.set(2, replaced2, solidMaterial());
    sceneSet(scene, 2, replaced2, solidMaterial());

    rr.set(4, vector<Triangle>(1,
      makeTri(2, 2, 2, 8, 10, 2, 1.5f, blue)), solidMaterial());
    sceneSet(scene, 4, vector<Triangle>(1,
      makeTri(2, 2, 2, 8, 10, 2, 1.5f, blue)), solidMaterial());

    // One flush must reconcile the union of all old and new coverage with
    // no stale pixels.
    rr.flush();
    TASK_CHECK(matchesReference(rr, algo, bg, scene));
    TASK_CHECK(rr.stats().dirty_tiles > 0);
    TASK_CHECK(rr.stats().raster_calls >= rr.stats().candidate_visits);

    // A following idle flush changes nothing and does no raster work.
    ImageData frozen(rr.image());
    rr.flush();
    TASK_CHECK(rr.stats().dirty_tiles == 0);
    TASK_CHECK(rr.stats().candidate_visits == 0);
    TASK_CHECK(rr.stats().raster_calls == 0);
    TASK_CHECK(sameImage(frozen, rr.image()));
  }
  return 0;
}

// ---------------------------------------------------------------------------
// scissor group
// ---------------------------------------------------------------------------

void configureDrawer(TriangleDrawer& drawer, TriangleDrawer::DrawMode mode,
                     ImageData* texture)
{
  drawer.drawMode = mode;
  drawer.lightsStyle = TriangleDrawer::LIGHTS_STYLE_NONE;
  drawer.lightDirection = G3D::normalize(Vector3f(1.0f, 0.0f, 1.0f));
  drawer.textureImageData = texture;
}

// Drives one of the public fill entries. entry 0 is the dispatching
// triangle(); 1..4 are the four production fill paths directly.
void callFillEntry(TriangleDrawer& drawer, ImageData& image,
                   const Triangle& tri, int entry)
{
  switch (entry) {
    case 1: drawer.scanlineTriangle(image, tri); return;
    case 2: drawer.barycentricTriangle(image, tri); return;
    case 3: drawer.barycentricO1(image, tri); return;
    case 4: drawer.barycentricO2(image, tri); return;
    default: drawer.triangle(image, tri); return;
  }
}

// Draws the triangle fully through the SAME fill entry, then builds the
// expected scissor result: background / infinite depth outside, reference
// pixels copied only inside the half-open rectangle. The matching fill path
// matters because the scanline and barycentric paths rasterize a few edge
// pixels differently.
void scissorExpectation(unsigned W, unsigned H, TriangleDrawer::Algo algo,
                        u32 bg, const Triangle& tri,
                        TriangleDrawer::DrawMode mode, ImageData* texture,
                        int entry,
                        int x0, int x1, int y0, int y1,
                        ImageData& expected, ZBuffer& expectedZ)
{
  ImageData full(W, H);
  ZBuffer fullZ(W, H);
  full.fill(bg);
  fullZ.fill(INF);
  TriangleDrawer ref(&fullZ);
  ref.algo = algo;
  ref.clearScissor();
  configureDrawer(ref, mode, texture);
  callFillEntry(ref, full, tri, entry);

  expected.fill(bg);
  expectedZ.fill(INF);
  for (int y = y0; y < y1; ++y) {
    for (int x = x0; x < x1; ++x) {
      expected.setPixel((u32)x, (u32)y, full.getPixel((u32)x, (u32)y));
      expectedZ.unsafeSet((size_t)x, (size_t)y, fullZ.unsafeGet(x, y));
    }
  }
}

int runScissorDirectEntries()
{
  const unsigned W = 33;
  const unsigned H = 25;
  const u32 bg = ImageData::makePixel(200, 200, 200, 255);
  const u32 color = ImageData::makePixel(10, 20, 200, 255);
  const int x0 = 3, x1 = 27, y0 = 5, y1 = 20; // asymmetric, not 8-aligned
  Triangle tri = makeTri(1, 1, 2, 23, 31, 2, 4.0f, color);

  for (int a = 0; a < 4; ++a) {
    TriangleDrawer::Algo algo = (TriangleDrawer::Algo)a;

    // Entry through triangle() and through each public fill path directly.
    for (int entry = 0; entry < 5; ++entry) {
      ImageData expected(W, H), got(W, H);
      ZBuffer expectedZ(W, H), gotZ(W, H);
      scissorExpectation(W, H, algo, bg, tri, TriangleDrawer::DRAW_SOLID, 0,
                         entry, x0, x1, y0, y1, expected, expectedZ);

      got.fill(bg);
      gotZ.fill(INF);
      TriangleDrawer drawer(&gotZ);
      drawer.algo = algo;
      drawer.setScissor(x0, x1, y0, y1);
      configureDrawer(drawer, TriangleDrawer::DRAW_SOLID, 0);
      callFillEntry(drawer, got, tri, entry);
      TASK_CHECK(sameImage(got, expected));
      TASK_CHECK(sameDepth(gotZ, expectedZ));

      // Nothing outside the scissor was touched: background color and
      // infinite depth remain everywhere outside.
      bool outsideClean = true;
      for (u32 y = 0; y < H && outsideClean; ++y) {
        for (u32 x = 0; x < W && outsideClean; ++x) {
          const bool inside = x >= (u32)x0 && x < (u32)x1 &&
                              y >= (u32)y0 && y < (u32)y1;
          if (!inside && (got.getPixel(x, y) != bg ||
                          !isinf(gotZ.unsafeGet(x, y)))) {
            outsideClean = false;
          }
        }
      }
      TASK_CHECK(outsideClean);
    }
  }
  return 0;
}

int runScissorModesAsymmetricTexture()
{
  const unsigned W = 35;
  const unsigned H = 27;
  const u32 bg = ImageData::makePixel(120, 60, 30, 255);
  const int x0 = 4, x1 = 28, y0 = 2, y1 = 21;
  ImageData texture = makeAsymmetricTexture(23);
  const TriangleDrawer::DrawMode modes[4] = {
    TriangleDrawer::DRAW_SOLID,
    TriangleDrawer::DRAW_AFFINE,
    TriangleDrawer::DRAW_PERSPECTIVE,
    TriangleDrawer::DRAW_RGB_SHADED
  };

  for (int a = 0; a < 4; ++a) {
    TriangleDrawer::Algo algo = (TriangleDrawer::Algo)a;
    for (int m = 0; m < 4; ++m) {
      Triangle tri = shadedTri(1, 1, 3, 24, 32, 2, 3.5f,
                               180.0f, 90.0f, 40.0f);
      tri.color = ImageData::makePixel(15, 170, 90, 255);
      ImageData expected(W, H), got(W, H);
      ZBuffer expectedZ(W, H), gotZ(W, H);
      scissorExpectation(W, H, algo, bg, tri, modes[m], &texture,
                         0, x0, x1, y0, y1, expected, expectedZ);

      got.fill(bg);
      gotZ.fill(INF);
      TriangleDrawer drawer(&gotZ);
      drawer.algo = algo;
      drawer.setScissor(x0, x1, y0, y1);
      configureDrawer(drawer, modes[m], &texture);
      drawer.triangle(got, tri);
      TASK_CHECK(sameImage(got, expected));
      TASK_CHECK(sameDepth(gotZ, expectedZ));
    }
  }
  return 0;
}

int runScissorDisabledByDefault()
{
  const unsigned W = 24;
  const unsigned H = 20;
  const u32 bg = ImageData::makePixel(0, 0, 0, 255);
  const u32 color = ImageData::makePixel(200, 100, 50, 255);
  Triangle tri = makeTri(2, 2, 2, 16, 18, 2, 2.0f, color);

  TriangleDrawer fresh(0);
  TASK_CHECK(!fresh.scissorEnabled());

  for (int a = 0; a < 4; ++a) {
    TriangleDrawer::Algo algo = (TriangleDrawer::Algo)a;
    ImageData ref(W, H), got(W, H);
    ZBuffer refZ(W, H), gotZ(W, H);
    ref.fill(bg); got.fill(bg);
    refZ.fill(INF); gotZ.fill(INF);

    TriangleDrawer d1(&refZ);
    d1.algo = algo;
    configureDrawer(d1, TriangleDrawer::DRAW_SOLID, 0);
    d1.triangle(ref, tri);

    TriangleDrawer d2(&gotZ);
    d2.algo = algo;
    d2.setScissor(1, 2, 1, 2);
    d2.clearScissor();
    TASK_CHECK(!d2.scissorEnabled());
    configureDrawer(d2, TriangleDrawer::DRAW_SOLID, 0);
    d2.triangle(got, tri);

    TASK_CHECK(sameImage(got, ref));
    TASK_CHECK(sameDepth(gotZ, refZ));
  }
  return 0;
}

// ---------------------------------------------------------------------------
// locality group
// ---------------------------------------------------------------------------

int runThousandObjects()
{
  const unsigned W = 136;
  const unsigned H = 136;
  const u32 bg = ImageData::makePixel(0, 0, 0, 255);
  const unsigned N = 32; // 32 x 32 = 1024 disjoint objects
  const unsigned total = N * N;

  RetainedRenderer rr(W, H, TriangleDrawer::BARYCENTRIC_O1, bg);
  vector<SceneObject> scene;
  // Each 3px triangle lives inside its own 4px cell, so it touches exactly
  // one 8x8 tile and never overlaps another object.
  for (unsigned j = 0; j < N; ++j) {
    for (unsigned i = 0; i < N; ++i) {
      const unsigned id = j * N + i + 1;
      const float bx = 1.0f + 4.0f * i;
      const float by = 1.0f + 4.0f * j;
      const u32 c = ImageData::makePixel(
        (u8)(30 + i * 7), (u8)(20 + j * 7), (u8)((i + j) & 255), 255);
      vector<Triangle> tris(1,
        makeTri(bx, by, bx, by + 2.0f, bx + 2.0f, by, 5.0f, c));
      rr.set(id, tris, solidMaterial());
      sceneSet(scene, id, tris, solidMaterial());
    }
  }

  rr.flush();
  const unsigned tilesX = (W + 7) / 8;
  const unsigned tilesY = (H + 7) / 8;
  TASK_CHECK(rr.stats().dirty_tiles == tilesX * tilesY);
  // One triangle per object and each object occupies one tile: every object
  // is rasterized exactly once on the first flush.
  TASK_CHECK(rr.stats().raster_calls == total);
  TASK_CHECK(rr.stats().candidate_visits == total);
  TASK_CHECK(matchesReference(rr, TriangleDrawer::BARYCENTRIC_O1, bg, scene));

  // Update a single interior object (color only, geometry unchanged).
  const uint64_t targetId = 10 * N + 10 + 1;
  const float bx = 1.0f + 4.0f * 10;
  const float by = 1.0f + 4.0f * 10;
  const u32 newColor = ImageData::makePixel(255, 255, 255, 255);
  vector<Triangle> updated(1,
    makeTri(bx, by, bx, by + 2.0f, bx + 2.0f, by, 5.0f, newColor));
  rr.set(targetId, updated, solidMaterial());
  sceneSet(scene, targetId, updated, solidMaterial());
  rr.flush();

  // Work stays local: one dirty tile holding exactly four candidate
  // objects, each rasterized once. No full-scene scan happens.
  TASK_CHECK(rr.stats().dirty_tiles == 1);
  TASK_CHECK(rr.stats().candidate_visits == 4);
  TASK_CHECK(rr.stats().raster_calls == 4);
  TASK_CHECK(matchesReference(rr, TriangleDrawer::BARYCENTRIC_O1, bg, scene));

  // Repeated flush with no pending updates does no raster work at all.
  rr.flush();
  TASK_CHECK(rr.stats().dirty_tiles == 0);
  TASK_CHECK(rr.stats().candidate_visits == 0);
  TASK_CHECK(rr.stats().raster_calls == 0);
  TASK_CHECK(matchesReference(rr, TriangleDrawer::BARYCENTRIC_O1, bg, scene));
  return 0;
}

} // namespace

extern const struct task_case task_cases[] = {
  {"damage", "first_flush_matches_full_frame", &runFirstFlushAllAlgos},
  {"damage", "move_and_erase_reveal_back", &runMoveAndEraseReveal},
  {"damage", "equal_depth_replace_and_reinsert", &runEqualDepthReplaceReinsert},
  {"damage", "texture_snapshot_and_alpha_holes",
   &runTextureSnapshotAlphaHoles},
  {"damage", "alpha_hole_reveals_behind", &runAlphaHoleRevealsBehind},
  {"damage", "cross_tile_triangle_continuous_updates",
   &runCrossTileContinuousUpdates},
  {"damage", "batched_updates_single_flush", &runBatchedUpdatesOneFlush},
  {"damage", "idle_flush_and_clean_tiles", &runIdleFlushAndCleanTiles},
  {"scissor", "direct_entries_all_algos", &runScissorDirectEntries},
  {"scissor", "all_modes_asymmetric_texture",
   &runScissorModesAsymmetricTexture},
  {"scissor", "disabled_by_default", &runScissorDisabledByDefault},
  {"locality", "thousand_disjoint_objects", &runThousandObjects}
};

extern const size_t task_case_count =
  sizeof(task_cases) / sizeof(task_cases[0]);
