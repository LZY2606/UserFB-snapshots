// Regression cases for p2t::SurfaceField. Registered in three groups:
//   valueJet        - planar field and exact corner jet recovery
//   smoothInterface - C1 continuity across unconstrained shared edges
//   creaseInterface - constrained crease edges and a holed boundary
//
// Every mesh below is produced by a real p2t::CDT triangulation.

#include "check.h"

#include "poly2tri/common/surface_field.h"
#include "poly2tri/poly2tri.h"

#include <cmath>
#include <cstddef>
#include <map>
#include <utility>
#include <vector>

namespace {

const double kEps = 1e-8;

bool Near(double a, double b, double eps = kEps)
{
  return std::fabs(a - b) <= eps;
}

bool JetNear(const p2t::SurfaceJet& j, double value, double dx, double dy, double eps = kEps)
{
  return Near(j.value, value, eps) && Near(j.dx, dx, eps) && Near(j.dy, dy, eps);
}

// Global quadratic  a x^2 + b y^2 + c x y + d x + e y + f
struct Quad {
  double a, b, c, d, e, f;
  double value(double x, double y) const
  {
    return a * x * x + b * y * y + c * x * y + d * x + e * y + f;
  }
  double gx(double x, double y) const { return 2 * a * x + c * y + d; }
  double gy(double x, double y) const { return 2 * b * y + c * x + e; }
  p2t::SurfaceJet jet(double x, double y) const
  {
    return { value(x, y), gx(x, y), gy(x, y) };
  }
};

p2t::SurfaceFace MakeFace(p2t::Triangle* t, const Quad& q)
{
  p2t::SurfaceFace face;
  face.triangle = t;
  for (int i = 0; i < 3; ++i) {
    const p2t::Point* p = t->GetPoint(i);
    face.corners[i] = q.jet(p->x, p->y);
  }
  return face;
}

// Sorted Point* pair identifying a geometric edge.
std::pair<p2t::Point*, p2t::Point*> EdgeKey(p2t::Triangle* t, int e)
{
  p2t::Point* a = t->GetPoint((e + 1) % 3);
  p2t::Point* b = t->GetPoint((e + 2) % 3);
  if (a > b) std::swap(a, b);
  return { a, b };
}

struct EdgeOwner {
  std::size_t face;
  int edge;
};

// Every geometric edge together with the (face, local edge) records touching
// it. A shared edge has two records, a boundary edge one. Vertex identity is
// used on purpose because constrained boundary edges may keep stale
// neighbour links.
std::map<std::pair<p2t::Point*, p2t::Point*>, std::vector<EdgeOwner>>
EdgeOwners(const std::vector<p2t::Triangle*>& mesh)
{
  std::map<std::pair<p2t::Point*, p2t::Point*>, std::vector<EdgeOwner>> owners;
  for (std::size_t k = 0; k < mesh.size(); ++k)
    for (int e = 0; e < 3; ++e)
      owners[EdgeKey(mesh[k], e)].push_back({ k, e });
  return owners;
}

// Constant barycentric basis gradients of a triangle.
void BaryGradients(p2t::Triangle* t, p2t::Point grad[3])
{
  const p2t::Point* p[3] = { t->GetPoint(0), t->GetPoint(1), t->GetPoint(2) };
  const double area2 = (p[1]->x - p[0]->x) * (p[2]->y - p[0]->y)
                       - (p[1]->y - p[0]->y) * (p[2]->x - p[0]->x);
  const double inv = 1.0 / area2;
  grad[0].x = (p[1]->y - p[2]->y) * inv;
  grad[0].y = (p[2]->x - p[1]->x) * inv;
  grad[1].x = (p[2]->y - p[0]->y) * inv;
  grad[1].y = (p[0]->x - p[2]->x) * inv;
  grad[2].x = (p[0]->y - p[1]->y) * inv;
  grad[2].y = (p[1]->x - p[0]->x) * inv;
}

// ---------------------------------------------------------------------------
// valueJet
// ---------------------------------------------------------------------------

// An affine scalar field must be reproduced exactly, including when sampled
// on triangle edges.
int planar_affine()
{
  p2t::Point points[4] = { { 0, 0 }, { 6, 0 }, { 6, 4 }, { 0, 4 } };
  std::vector<p2t::Point*> loop = { points, points + 1, points + 2, points + 3 };
  p2t::CDT cdt(loop);
  cdt.Triangulate();
  const auto mesh = cdt.GetTriangles();
  TASK_CHECK(mesh.size() == 2);

  const Quad plane = { 0, 0, 0, 2, -3, 1 }; // 2x - 3y + 1
  std::vector<p2t::SurfaceFace> faces;
  for (auto* t : mesh) faces.push_back(MakeFace(t, plane));

  p2t::SurfaceField field;
  std::size_t badFace = 99;
  int badEdge = 99;
  TASK_CHECK(field.build(faces, badFace, badEdge));
  TASK_CHECK(field.size() == mesh.size());

  const double probes[][2] = {
    { 1.0, 1.0 }, { 3.0, 2.0 }, { 5.5, 0.5 }, { 0.2, 3.7 },
    { 3.0, 2.0 - 1e-12 }, { 3.0, 2.0 + 1e-12 } // straddle the shared diagonal
  };
  for (std::size_t k = 0; k < mesh.size(); ++k) {
    for (const auto& xy : probes) {
      p2t::SurfaceJet j;
      TASK_CHECK(field.sample(k, xy[0], xy[1], j));
      TASK_CHECK(JetNear(j, plane.value(xy[0], xy[1]), 2.0, -3.0));
    }
    // Every input corner jet must come back verbatim.
    for (int c = 0; c < 3; ++c) {
      const p2t::Point* p = mesh[k]->GetPoint(c);
      p2t::SurfaceJet j;
      TASK_CHECK(field.sample(k, p->x, p->y, j));
      TASK_CHECK(JetNear(j, faces[k].corners[c].value,
                         faces[k].corners[c].dx, faces[k].corners[c].dy));
    }
  }
  return 0;
}

// Jets taken from a genuine quadratic: each face patch spans the full space
// of quadratic polynomials, so every face must reproduce it pointwise, not
// merely at its corners.
int quadratic_recovery()
{
  p2t::Point points[4] = { { 0, 0 }, { 6, 0 }, { 6, 4 }, { 0, 4 } };
  std::vector<p2t::Point*> loop = { points, points + 1, points + 2, points + 3 };
  p2t::CDT cdt(loop);
  cdt.Triangulate();
  const auto mesh = cdt.GetTriangles();

  const Quad q = { 1.0, -2.0, 0.5, 3.0, -1.0, 4.0 };
  std::vector<p2t::SurfaceFace> faces;
  for (auto* t : mesh) faces.push_back(MakeFace(t, q));

  p2t::SurfaceField field;
  std::size_t badFace = 0;
  int badEdge = 0;
  TASK_CHECK(field.build(faces, badFace, badEdge));

  for (std::size_t k = 0; k < mesh.size(); ++k) {
    const p2t::Point* p[3] = { mesh[k]->GetPoint(0), mesh[k]->GetPoint(1),
                               mesh[k]->GetPoint(2) };
    const double weights[][3] = {
      { 1.0, 0.0, 0.0 }, { 0.0, 1.0, 0.0 }, { 0.0, 0.0, 1.0 },
      { 1.0 / 3, 1.0 / 3, 1.0 / 3 }, { 0.5, 0.25, 0.25 },
      { 0.2, 0.6, 0.2 }, { 0.5, 0.5, 0.0 }, { 0.0, 0.5, 0.5 }
    };
    for (const auto& w : weights) {
      const double x = w[0] * p[0]->x + w[1] * p[1]->x + w[2] * p[2]->x;
      const double y = w[0] * p[0]->y + w[1] * p[1]->y + w[2] * p[2]->y;
      p2t::SurfaceJet j;
      TASK_CHECK(field.sample(k, x, y, j));
      TASK_CHECK(JetNear(j, q.value(x, y), q.gx(x, y), q.gy(x, y), 1e-7));
    }
  }
  return 0;
}

// ---------------------------------------------------------------------------
// smoothInterface
// ---------------------------------------------------------------------------

// A fan around an interior Steiner point: every interior edge is smooth, so
// the two neighbouring faces must agree in both value and full gradient when
// sampled independently from either side, including off-centre edge points.
int shared_edge_c1()
{
  p2t::Point points[4] = { { 0, 0 }, { 6, 0 }, { 6, 4 }, { 0, 4 } };
  std::vector<p2t::Point*> loop = { points, points + 1, points + 2, points + 3 };
  p2t::Point steiner(2.7, 1.9);
  p2t::CDT cdt(loop);
  cdt.AddPoint(&steiner);
  cdt.Triangulate();
  const auto mesh = cdt.GetTriangles();
  TASK_CHECK(mesh.size() >= 3);
  const auto owners = EdgeOwners(mesh);

  const Quad q = { 0.5, 1.5, -0.25, 1.0, 2.0, -3.0 };
  std::vector<p2t::SurfaceFace> faces;
  for (auto* t : mesh) faces.push_back(MakeFace(t, q));

  p2t::SurfaceField field;
  std::size_t badFace = 0;
  int badEdge = 0;
  TASK_CHECK(field.build(faces, badFace, badEdge));

  unsigned shared = 0;
  for (const auto& entry : owners) {
    const std::vector<EdgeOwner>& rec = entry.second;
    if (rec.size() != 2) continue; // boundary edge
    const std::size_t k = rec[0].face;
    const int e = rec[0].edge;
    const std::size_t m = rec[1].face;
    if (mesh[k]->constrained_edge[e]) continue;
    ++shared;

    const p2t::Point* u = mesh[k]->GetPoint((e + 1) % 3);
    const p2t::Point* v = mesh[k]->GetPoint((e + 2) % 3);
    const double fractions[] = { 0.1, 0.25, 0.5, 0.75, 0.9 };
    for (double s : fractions) {
      const double x = u->x + s * (v->x - u->x);
      const double y = u->y + s * (v->y - u->y);
      p2t::SurfaceJet ja, jb;
      TASK_CHECK(field.sample(k, x, y, ja));
      TASK_CHECK(field.sample(m, x, y, jb));
      // Independent gradients from the two sides must be identical.
      TASK_CHECK(Near(ja.value, jb.value, 1e-7));
      TASK_CHECK(Near(ja.dx, jb.dx, 1e-7));
      TASK_CHECK(Near(ja.dy, jb.dy, 1e-7));
      TASK_CHECK(JetNear(ja, q.value(x, y), q.gx(x, y), q.gy(x, y), 1e-7));
    }
  }
  TASK_CHECK(shared >= 2);
  return 0;
}

// Smooth edge with matching endpoint values but a different gradient on one
// side must be rejected, and the reported edge must be the offending shared
// edge. A field built beforehand keeps working afterwards.
int smooth_edge_conflict()
{
  p2t::Point points[4] = { { 0, 0 }, { 6, 0 }, { 6, 4 }, { 0, 4 } };
  std::vector<p2t::Point*> loop = { points, points + 1, points + 2, points + 3 };
  p2t::Point steiner(2.7, 1.9);
  p2t::CDT cdt(loop);
  cdt.AddPoint(&steiner);
  cdt.Triangulate();
  const auto mesh = cdt.GetTriangles();
  const auto owners = EdgeOwners(mesh);

  const Quad q = { 1.0, 0.0, 0.0, 0.0, 0.0, 0.0 }; // f = x^2
  std::vector<p2t::SurfaceFace> good;
  for (auto* t : mesh) good.push_back(MakeFace(t, q));

  p2t::SurfaceField field;
  std::size_t badFace = 0;
  int badEdge = 0;
  TASK_CHECK(field.build(good, badFace, badEdge));

  // Find a smooth shared edge touching face 0.
  int edge = -1;
  std::size_t nbrFace = 0;
  for (const auto& entry : owners) {
    const std::vector<EdgeOwner>& rec = entry.second;
    if (rec.size() != 2) continue;
    for (const EdgeOwner& r0 : rec) {
      if (r0.face != 0 || mesh[r0.face]->constrained_edge[r0.edge]) continue;
      edge = r0.edge;
      nbrFace = (rec[0].face == 0) ? rec[1].face : rec[0].face;
      break;
    }
    if (edge >= 0) break;
  }
  TASK_CHECK(edge >= 0);
  TASK_CHECK(nbrFace < mesh.size() && nbrFace != 0);

  std::vector<p2t::SurfaceFace> bad = good;
  const p2t::Point* u = mesh[0]->GetPoint((edge + 1) % 3);
  const p2t::Point* v = mesh[0]->GetPoint((edge + 2) % 3);
  const double tx = v->x - u->x, ty = v->y - u->y;
  const double t2 = tx * tx + ty * ty;
  const double delta = q.value(v->x, v->y) - q.value(u->x, u->y);
  // Affine gradient whose tangential component keeps the endpoint values,
  // but whose normal component differs from the quadratic's gradient.
  const double g0x = q.gx(u->x, u->y), g0y = q.gy(u->x, u->y);
  const double shift = (delta - (g0x * tx + g0y * ty)) / t2;
  const double gpx = g0x + shift * tx, gpy = g0y + shift * ty;
  for (int c = 0; c < 3; ++c) {
    const p2t::Point* p = mesh[0]->GetPoint(c);
    bad[0].corners[c].value = q.value(u->x, u->y)
                              + gpx * (p->x - u->x) + gpy * (p->y - u->y);
    bad[0].corners[c].dx = gpx;
    bad[0].corners[c].dy = gpy;
  }

  TASK_CHECK(!field.build(bad, badFace, badEdge));
  TASK_CHECK(badFace < mesh.size());
  TASK_CHECK(badEdge >= 0 && badEdge < 3);
  // The reported edge is genuinely shared (two owners) and unconstrained.
  TASK_CHECK(owners.find(EdgeKey(mesh[badFace], badEdge)) != owners.end());
  TASK_CHECK(owners.at(EdgeKey(mesh[badFace], badEdge)).size() == 2);
  TASK_CHECK(!mesh[badFace]->constrained_edge[badEdge]);

  // The earlier, valid field survives the rejected build.
  p2t::SurfaceJet kept;
  TASK_CHECK(field.sample(0, 1.0, 1.0, kept));
  TASK_CHECK(Near(kept.value, q.value(1.0, 1.0), 1e-7));
  return 0;
}

// ---------------------------------------------------------------------------
// creaseInterface
// ---------------------------------------------------------------------------

// The shared diagonal is turned into a constrained crease. Both sides vanish
// along it and share its tangential derivative (zero), but the normal
// derivative is 1 on one side and 3 on the other.
int crease_normals()
{
  p2t::Point points[4] = { { 0, 0 }, { 2, 0 }, { 2, 2 }, { 0, 2 } };
  std::vector<p2t::Point*> loop = { points, points + 1, points + 2, points + 3 };
  p2t::CDT cdt(loop);
  cdt.Triangulate();
  const auto mesh = cdt.GetTriangles();
  TASK_CHECK(mesh.size() == 2);

  int e0 = -1, e1 = -1;
  for (int e = 0; e < 3; ++e) if (mesh[0]->GetNeighbor(e) == mesh[1]) e0 = e;
  for (int e = 0; e < 3; ++e) if (mesh[1]->GetNeighbor(e) == mesh[0]) e1 = e;
  TASK_CHECK(e0 >= 0 && e1 >= 0);
  mesh[0]->MarkConstrainedEdge(e0);
  mesh[1]->MarkConstrainedEdge(e1);

  const p2t::Point* u = mesh[0]->GetPoint((e0 + 1) % 3);
  const p2t::Point* v = mesh[0]->GetPoint((e0 + 2) % 3);
  const double nx = v->y - u->y, ny = u->x - v->x; // normal to the crease
  const double tx = v->x - u->x, ty = v->y - u->y;

  std::vector<p2t::SurfaceFace> faces(2);
  for (std::size_t k = 0; k < 2; ++k) {
    faces[k].triangle = mesh[k];
    const double mult = k == 0 ? 1.0 : 3.0;
    for (int c = 0; c < 3; ++c) {
      const p2t::Point* p = mesh[k]->GetPoint(c);
      faces[k].corners[c].value = mult * (nx * (p->x - u->x) + ny * (p->y - u->y));
      faces[k].corners[c].dx = mult * nx;
      faces[k].corners[c].dy = mult * ny;
    }
  }

  p2t::SurfaceField field;
  std::size_t badFace = 0;
  int badEdge = 0;
  TASK_CHECK(field.build(faces, badFace, badEdge));

  // On the crease itself: equal values and tangential derivative, different
  // normal derivatives when sampled from either side.
  const double fractions[] = { 0.25, 0.5, 0.75 };
  for (double s : fractions) {
    const double x = u->x + s * tx, y = u->y + s * ty;
    p2t::SurfaceJet j0, j1;
    TASK_CHECK(field.sample(0, x, y, j0));
    TASK_CHECK(field.sample(1, x, y, j1));
    TASK_CHECK(Near(j0.value, 0.0) && Near(j1.value, 0.0));
    TASK_CHECK(Near(tx * j0.dx + ty * j0.dy, 0.0));
    TASK_CHECK(Near(tx * j1.dx + ty * j1.dy, 0.0));
    TASK_CHECK(Near(j0.dx, nx) && Near(j0.dy, ny));
    TASK_CHECK(Near(j1.dx, 3 * nx) && Near(j1.dy, 3 * ny));
  }

  // Each side is linear, so the patch equals the side function everywhere.
  for (std::size_t k = 0; k < 2; ++k) {
    const double mult = k == 0 ? 1.0 : 3.0;
    const int localE = k == 0 ? e0 : e1;
    const p2t::Point* w = mesh[k]->GetPoint(localE); // vertex off the crease
    const double x = (u->x + v->x + w->x) / 3.0;
    const double y = (u->y + v->y + w->y) / 3.0;
    p2t::SurfaceJet j;
    TASK_CHECK(field.sample(k, x, y, j));
    TASK_CHECK(Near(j.value, mult * (nx * (x - u->x) + ny * (y - u->y))));
    TASK_CHECK(Near(j.dx, mult * nx) && Near(j.dy, mult * ny));
  }
  return 0;
}

// A crease side whose edge trace has a nonzero tangential derivative while
// the other side has none must be rejected at the constrained edge.
int crease_tangential_conflict()
{
  p2t::Point points[4] = { { 0, 0 }, { 2, 0 }, { 2, 2 }, { 0, 2 } };
  std::vector<p2t::Point*> loop = { points, points + 1, points + 2, points + 3 };
  p2t::CDT cdt(loop);
  cdt.Triangulate();
  const auto mesh = cdt.GetTriangles();

  int e0 = -1, e1 = -1;
  for (int e = 0; e < 3; ++e) if (mesh[0]->GetNeighbor(e) == mesh[1]) e0 = e;
  for (int e = 0; e < 3; ++e) if (mesh[1]->GetNeighbor(e) == mesh[0]) e1 = e;
  TASK_CHECK(e0 >= 0 && e1 >= 0);
  mesh[0]->MarkConstrainedEdge(e0);
  mesh[1]->MarkConstrainedEdge(e1);

  const p2t::Point* u = mesh[0]->GetPoint((e0 + 1) % 3);
  const p2t::Point* v = mesh[0]->GetPoint((e0 + 2) % 3);
  const double nx = v->y - u->y, ny = u->x - v->x;

  std::vector<p2t::SurfaceFace> faces(2);
  // Side 0: linear normal field, zero trace on the crease.
  faces[0].triangle = mesh[0];
  for (int c = 0; c < 3; ++c) {
    const p2t::Point* p = mesh[0]->GetPoint(c);
    faces[0].corners[c] = { nx * (p->x - u->x) + ny * (p->y - u->y), nx, ny };
  }
  // Side 1: quadratic phi * L_u * L_v, which vanishes at both crease ends
  // but has tangential derivatives +phi and -phi there.
  faces[1].triangle = mesh[1];
  p2t::Point grad[3];
  BaryGradients(mesh[1], grad);
  const int iu = (e1 + 1) % 3, iv = (e1 + 2) % 3;
  const double phi = 2.5;
  for (int c = 0; c < 3; ++c) {
    faces[1].corners[c].value = 0.0;
    faces[1].corners[c].dx = 0.0;
    faces[1].corners[c].dy = 0.0;
  }
  faces[1].corners[iu].dx = phi * grad[iv].x;
  faces[1].corners[iu].dy = phi * grad[iv].y;
  faces[1].corners[iv].dx = phi * grad[iu].x;
  faces[1].corners[iv].dy = phi * grad[iu].y;

  p2t::SurfaceField field;
  std::size_t badFace = 99;
  int badEdge = 99;
  TASK_CHECK(!field.build(faces, badFace, badEdge));
  TASK_CHECK(badFace < 2);
  TASK_CHECK(badEdge >= 0 && badEdge < 3);
  TASK_CHECK(mesh[badFace]->constrained_edge[badEdge]);
  return 0;
}

// A polygon with a hole: the outer and inner loops are constrained boundary
// edges, while the interior edges stay smooth and C1. Corner jets must still
// be recovered and smooth edges must join with a common gradient.
int holed_boundary()
{
  p2t::Point outer[4] = { { 0, 0 }, { 4, 0 }, { 4, 4 }, { 0, 4 } };
  std::vector<p2t::Point*> loop = { outer, outer + 1, outer + 2, outer + 3 };
  p2t::Point hole[4] = { { 1, 1 }, { 1, 3 }, { 3, 3 }, { 3, 1 } };
  std::vector<p2t::Point*> holeLoop = { hole, hole + 1, hole + 2, hole + 3 };
  p2t::CDT cdt(loop);
  cdt.AddHole(holeLoop);
  cdt.Triangulate();
  const auto mesh = cdt.GetTriangles();
  TASK_CHECK(mesh.size() >= 6);
  const auto owners = EdgeOwners(mesh);

  const Quad q = { 1.0, 1.0, 0.0, -1.0, 2.0, 0.5 };
  std::vector<p2t::SurfaceFace> faces;
  for (auto* t : mesh) faces.push_back(MakeFace(t, q));

  p2t::SurfaceField field;
  std::size_t badFace = 0;
  int badEdge = 0;
  TASK_CHECK(field.build(faces, badFace, badEdge));

  unsigned boundaryEdges = 0;
  unsigned smoothPairs = 0;
  for (std::size_t k = 0; k < mesh.size(); ++k) {
    // All corner jets survive.
    for (int c = 0; c < 3; ++c) {
      const p2t::Point* p = mesh[k]->GetPoint(c);
      p2t::SurfaceJet j;
      TASK_CHECK(field.sample(k, p->x, p->y, j));
      TASK_CHECK(JetNear(j, faces[k].corners[c].value, faces[k].corners[c].dx,
                         faces[k].corners[c].dy, 1e-7));
    }
  }
  for (const auto& entry : owners) {
    const std::vector<EdgeOwner>& rec = entry.second;
    const std::size_t k = rec[0].face;
    const int e = rec[0].edge;
    const p2t::Point* u = mesh[k]->GetPoint((e + 1) % 3);
    const p2t::Point* v = mesh[k]->GetPoint((e + 2) % 3);
    const double x = 0.5 * (u->x + v->x), y = 0.5 * (u->y + v->y);

    if (rec.size() == 1) {
      // Outer or inner boundary: a constrained edge with one adjacent face.
      TASK_CHECK(mesh[k]->constrained_edge[e]);
      ++boundaryEdges;
      // Sampling on that edge still uses the one adjacent face.
      p2t::SurfaceJet j;
      TASK_CHECK(field.sample(k, x, y, j));
      TASK_CHECK(JetNear(j, q.value(x, y), q.gx(x, y), q.gy(x, y), 1e-7));
    } else {
      // Shared interior edge: smooth and C1 across the two faces.
      TASK_CHECK(rec.size() == 2);
      const std::size_t m = rec[1].face;
      TASK_CHECK(!mesh[k]->constrained_edge[e]);
      TASK_CHECK(!mesh[m]->constrained_edge[rec[1].edge]);
      ++smoothPairs;
      p2t::SurfaceJet ja, jb;
      TASK_CHECK(field.sample(k, x, y, ja));
      TASK_CHECK(field.sample(m, x, y, jb));
      TASK_CHECK(Near(ja.value, jb.value, 1e-7));
      TASK_CHECK(Near(ja.dx, jb.dx, 1e-7));
      TASK_CHECK(Near(ja.dy, jb.dy, 1e-7));
      TASK_CHECK(JetNear(ja, q.value(x, y), q.gx(x, y), q.gy(x, y), 1e-7));
    }
  }
  // Four outer plus four inner boundary edges, and a healthy set of smooth
  // interior edges between them.
  TASK_CHECK(boundaryEdges == 8);
  TASK_CHECK(smoothPairs >= 2);
  return 0;
}

} // namespace

const task_case task_cases[] = {
  { "valueJet", "planarAffine", planar_affine },
  { "valueJet", "quadraticRecovery", quadratic_recovery },
  { "smoothInterface", "sharedDiagonalC1", shared_edge_c1 },
  { "smoothInterface", "smoothEdgeConflict", smooth_edge_conflict },
  { "creaseInterface", "creaseNormals", crease_normals },
  { "creaseInterface", "creaseTangentialConflict", crease_tangential_conflict },
  { "creaseInterface", "holedBoundary", holed_boundary },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
