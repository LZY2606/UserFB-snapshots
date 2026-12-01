// Regression cases for p2t::SurfaceField.
//
// Groups:
//   valueJet         - corner jet recovery and affine-field invariance
//   smoothInterface  - value/gradient continuity across shared CDT edges
//   creaseInterface  - constrained edges joining different normal slopes
//
// Every mesh is produced by a real p2t::CDT triangulation.

#include "check.h"

#include "poly2tri/common/surface_field.h"
#include "poly2tri/poly2tri.h"

#include <cmath>
#include <cstddef>
#include <unordered_map>
#include <vector>

namespace {

const double kEps = 1e-8;

bool Near(double a, double b, double eps = kEps)
{
  return std::fabs(a - b) <= eps;
}

// Scalar field f = a*x + b*y + c + g*x*y together with its world gradient.
struct ScalarField {
  double a, b, c, g;

  double value(double x, double y) const
  {
    return a * x + b * y + c + g * x * y;
  }
  double grad_x(double, double y) const { return a + g * y; }
  double grad_y(double x, double) const { return b + g * x; }

  p2t::SurfaceJet jet(double x, double y) const
  {
    return {value(x, y), grad_x(x, y), grad_y(x, y)};
  }
};

std::vector<p2t::SurfaceFace> MakeFaces(
    const std::vector<p2t::Triangle*>& mesh, const ScalarField& field)
{
  std::vector<p2t::SurfaceFace> faces;
  faces.reserve(mesh.size());
  for (p2t::Triangle* tri : mesh) {
    p2t::SurfaceFace face = {};
    face.triangle = tri;
    for (int k = 0; k < 3; ++k) {
      const p2t::Point* p = tri->GetPoint(k);
      face.corners[k] = field.jet(p->x, p->y);
    }
    faces.push_back(face);
  }
  return faces;
}

// A square CDT: two triangles sharing one diagonal.
struct SquareMesh {
  p2t::Point points[4];
  std::vector<p2t::Point*> loop;
  p2t::CDT* cdt;
  std::vector<p2t::Triangle*> tris;

  SquareMesh()
  {
    points[0] = {0.0, 0.0};
    points[1] = {2.0, 0.0};
    points[2] = {2.0, 2.0};
    points[3] = {0.0, 2.0};
    for (p2t::Point& p : points) {
      loop.push_back(&p);
    }
    cdt = new p2t::CDT(loop);
    cdt->Triangulate();
    tris = cdt->GetTriangles();
  }
  ~SquareMesh() { delete cdt; }

  // Edge indices of the shared diagonal on the two triangles.
  void Diagonal(int& edge0, int& edge1) const
  {
    edge0 = edge1 = -1;
    for (int e = 0; e < 3; ++e) {
      if (tris[0]->GetNeighbor(e) == tris[1]) {
        edge0 = e;
      }
      if (tris[1]->GetNeighbor(e) == tris[0]) {
        edge1 = e;
      }
    }
  }
};

// ---------------------------------------------------------------------------
// valueJet group
// ---------------------------------------------------------------------------

// An affine scalar field must be reproduced unchanged, and sampling must work
// at vertices, in the interior and on triangle edges.
int PlaneField()
{
  SquareMesh mesh;
  TASK_CHECK(mesh.tris.size() == 2);

  const ScalarField plane{2.0, -3.0, 1.0, 0.0};
  const std::vector<p2t::SurfaceFace> data = MakeFaces(mesh.tris, plane);
  p2t::SurfaceField field;
  std::size_t bad_face = 99;
  int bad_edge = 9;
  TASK_CHECK(field.build(data, bad_face, bad_edge));

  // Every input corner jet is returned exactly.
  for (std::size_t f = 0; f < mesh.tris.size(); ++f) {
    for (int k = 0; k < 3; ++k) {
      const p2t::Point* p = mesh.tris[f]->GetPoint(k);
      p2t::SurfaceJet z;
      TASK_CHECK(field.sample(f, p->x, p->y, z));
      TASK_CHECK(Near(z.value, plane.value(p->x, p->y)));
      TASK_CHECK(Near(z.dx, plane.a));
      TASK_CHECK(Near(z.dy, plane.b));
    }
  }

  // Interior points keep the constant affine gradient and exact value.
  for (std::size_t f = 0; f < mesh.tris.size(); ++f) {
    p2t::Triangle* tri = mesh.tris[f];
    p2t::Point centroid{
        (tri->GetPoint(0)->x + tri->GetPoint(1)->x + tri->GetPoint(2)->x) /
            3.0,
        (tri->GetPoint(0)->y + tri->GetPoint(1)->y + tri->GetPoint(2)->y) /
            3.0};
    for (double s : {0.2, 0.5, 0.8}) {
      for (int k = 0; k < 3; ++k) {
        const double x = centroid.x * s + tri->GetPoint(k)->x * (1.0 - s);
        const double y = centroid.y * s + tri->GetPoint(k)->y * (1.0 - s);
        p2t::SurfaceJet z;
        TASK_CHECK(field.sample(f, x, y, z));
        TASK_CHECK(Near(z.value, plane.value(x, y)));
        TASK_CHECK(Near(z.dx, 2.0));
        TASK_CHECK(Near(z.dy, -3.0));
      }
    }
  }

  // The diagonal may be sampled from either face and gives one answer.
  int edge0, edge1;
  mesh.Diagonal(edge0, edge1);
  TASK_CHECK(edge0 >= 0 && edge1 >= 0);
  const p2t::Point* u = mesh.tris[0]->GetPoint((edge0 + 1) % 3);
  const p2t::Point* v = mesh.tris[0]->GetPoint((edge0 + 2) % 3);
  for (double t : {0.25, 0.5, 0.75}) {
    const double x = u->x + (v->x - u->x) * t;
    const double y = u->y + (v->y - u->y) * t;
    p2t::SurfaceJet z0, z1;
    TASK_CHECK(field.sample(0, x, y, z0));
    TASK_CHECK(field.sample(1, x, y, z1));
    TASK_CHECK(Near(z0.value, z1.value));
    TASK_CHECK(Near(z0.value, plane.value(x, y)));
  }

  // Invalid queries are rejected without touching the built field.
  p2t::SurfaceJet z;
  TASK_CHECK(!field.sample(mesh.tris.size() + 5, 0.0, 0.0, z));
  TASK_CHECK(!field.sample(0, -10.0, -10.0, z));
  return 0;
}

// A non-affine field over a meshed polygon with a hole: every supplied corner
// value and per-corner gradient must be recoverable.
int VertexJets()
{
  p2t::Point outer[4] = {{0, 0}, {6, 0}, {6, 6}, {0, 6}};
  p2t::Point hole[4] = {{2, 2}, {2, 4}, {4, 4}, {4, 2}};
  std::vector<p2t::Point*> polygon = {outer, outer + 1, outer + 2,
                                      outer + 3};
  std::vector<p2t::Point*> hole_loop = {hole, hole + 1, hole + 2, hole + 3};
  p2t::CDT cdt(polygon);
  cdt.AddHole(hole_loop);
  cdt.Triangulate();
  const std::vector<p2t::Triangle*> tris = cdt.GetTriangles();
  TASK_CHECK(tris.size() >= 4);

  const ScalarField curved{1.5, -2.0, 3.0, 0.7};
  const std::vector<p2t::SurfaceFace> data = MakeFaces(tris, curved);
  p2t::SurfaceField field;
  std::size_t bad_face = 99;
  int bad_edge = 9;
  TASK_CHECK(field.build(data, bad_face, bad_edge));

  for (std::size_t f = 0; f < tris.size(); ++f) {
    for (int k = 0; k < 3; ++k) {
      const p2t::Point* p = tris[f]->GetPoint(k);
      p2t::SurfaceJet z;
      TASK_CHECK(field.sample(f, p->x, p->y, z));
      TASK_CHECK(Near(z.value, data[f].corners[k].value));
      TASK_CHECK(Near(z.dx, data[f].corners[k].dx));
      TASK_CHECK(Near(z.dy, data[f].corners[k].dy));
      TASK_CHECK(Near(z.value, curved.value(p->x, p->y)));
    }
  }
  return 0;
}

// ---------------------------------------------------------------------------
// smoothInterface group
// ---------------------------------------------------------------------------

// Across the shared hypotenuse of the two CDT triangles, gradients queried
// independently from the two faces must coincide.
int SharedHypotenuse()
{
  SquareMesh mesh;
  int edge0, edge1;
  mesh.Diagonal(edge0, edge1);
  TASK_CHECK(edge0 >= 0 && edge1 >= 0);
  TASK_CHECK(!mesh.tris[0]->constrained_edge[edge0]);

  const ScalarField curved{0.5, 1.0, -1.0, 0.25}; // f = 0.5x + y - 1 + 0.25xy
  const std::vector<p2t::SurfaceFace> data = MakeFaces(mesh.tris, curved);
  p2t::SurfaceField field;
  std::size_t bad_face = 99;
  int bad_edge = 9;
  TASK_CHECK(field.build(data, bad_face, bad_edge));

  const p2t::Point* u = mesh.tris[0]->GetPoint((edge0 + 1) % 3);
  const p2t::Point* v = mesh.tris[0]->GetPoint((edge0 + 2) % 3);
  for (double t : {0.1, 0.3, 0.5, 0.7, 0.9}) {
    const double x = u->x + (v->x - u->x) * t;
    const double y = u->y + (v->y - u->y) * t;

    p2t::SurfaceJet left, right;
    TASK_CHECK(field.sample(0, x, y, left));
    TASK_CHECK(field.sample(1, x, y, right));

    TASK_CHECK(Near(left.value, right.value));
    TASK_CHECK(Near(left.dx, right.dx));
    TASK_CHECK(Near(left.dy, right.dy));
    TASK_CHECK(Near(left.value, curved.value(x, y)));
    TASK_CHECK(Near(left.dx, curved.grad_x(x, y), 1e-7));
    TASK_CHECK(Near(left.dy, curved.grad_y(x, y), 1e-7));
  }
  return 0;
}

// A real CDT with an interior hole: every shared edge between returned
// triangles carries a continuous value and world gradient.
int HoleMeshInterface()
{
  p2t::Point outer[4] = {{0, 0}, {6, 0}, {6, 6}, {0, 6}};
  p2t::Point hole[4] = {{2, 2}, {2, 4}, {4, 4}, {4, 2}};
  std::vector<p2t::Point*> polygon = {outer, outer + 1, outer + 2,
                                      outer + 3};
  std::vector<p2t::Point*> hole_loop = {hole, hole + 1, hole + 2, hole + 3};
  p2t::CDT cdt(polygon);
  cdt.AddHole(hole_loop);
  cdt.Triangulate();
  const std::vector<p2t::Triangle*> tris = cdt.GetTriangles();

  std::unordered_map<p2t::Triangle*, std::size_t> index;
  for (std::size_t i = 0; i < tris.size(); ++i) {
    index[tris[i]] = i;
  }

  const ScalarField curved{1.0, 0.5, 2.0, -0.3};
  const std::vector<p2t::SurfaceFace> data = MakeFaces(tris, curved);
  p2t::SurfaceField field;
  std::size_t bad_face = 99;
  int bad_edge = 9;
  TASK_CHECK(field.build(data, bad_face, bad_edge));

  int shared = 0;
  int boundary = 0;
  for (std::size_t f = 0; f < tris.size(); ++f) {
    for (int e = 0; e < 3; ++e) {
      auto it = index.find(tris[f]->GetNeighbor(e));
      const p2t::Point* u = tris[f]->GetPoint((e + 1) % 3);
      const p2t::Point* v = tris[f]->GetPoint((e + 2) % 3);
      if (it == index.end()) {
        // Boundary (outer wall or hole wall): edge sampling still works.
        ++boundary;
        p2t::SurfaceJet z;
        TASK_CHECK(field.sample(
            f, (u->x + v->x) / 2.0, (u->y + v->y) / 2.0, z));
        continue;
      }
      const std::size_t g = it->second;
      if (g <= f) {
        continue; // check each pair once
      }
      ++shared;
      for (double t : {0.2, 0.5, 0.8}) {
        const double x = u->x + (v->x - u->x) * t;
        const double y = u->y + (v->y - u->y) * t;
        p2t::SurfaceJet z0, z1;
        TASK_CHECK(field.sample(f, x, y, z0));
        TASK_CHECK(field.sample(g, x, y, z1));
        TASK_CHECK(Near(z0.value, z1.value));
        TASK_CHECK(Near(z0.dx, z1.dx));
        TASK_CHECK(Near(z0.dy, z1.dy));
        TASK_CHECK(Near(z0.value, curved.value(x, y)));
      }
    }
  }
  TASK_CHECK(shared > 0);
  TASK_CHECK(boundary > 0);
  return 0;
}

// Incompatible shared-edge data must name the offending face and edge, and a
// previously built field must remain callable.
int IncompatibleEdge()
{
  SquareMesh mesh;
  int edge0, edge1;
  mesh.Diagonal(edge0, edge1);

  const ScalarField curved{0.5, 1.0, -1.0, 0.25};
  const std::vector<p2t::SurfaceFace> good = MakeFaces(mesh.tris, curved);
  p2t::SurfaceField field;
  std::size_t bad_face = 99;
  int bad_edge = 9;
  TASK_CHECK(field.build(good, bad_face, bad_edge));

  // Conflicting endpoint value along the smooth shared edge.
  std::vector<p2t::SurfaceFace> bad_values = good;
  bad_values[1].corners[edge1 == 0 ? 1 : 0].value += 1.0;
  TASK_CHECK(!field.build(bad_values, bad_face, bad_edge));
  TASK_CHECK(bad_face < mesh.tris.size());
  TASK_CHECK(bad_edge >= 0 && bad_edge < 3);

  // Conflicting endpoint gradient along the smooth shared edge.
  std::vector<p2t::SurfaceFace> bad_grad = good;
  bad_grad[0].corners[(edge0 + 1) % 3].dx += 2.0;
  TASK_CHECK(!field.build(bad_grad, bad_face, bad_edge));
  TASK_CHECK(bad_face < mesh.tris.size());
  TASK_CHECK(bad_edge >= 0 && bad_edge < 3);

  // The original field is untouched and still answers queries.
  p2t::Triangle* tri = mesh.tris[0];
  const p2t::Point centroid{
      (tri->GetPoint(0)->x + tri->GetPoint(1)->x + tri->GetPoint(2)->x) /
          3.0,
      (tri->GetPoint(0)->y + tri->GetPoint(1)->y + tri->GetPoint(2)->y) /
          3.0};
  p2t::SurfaceJet z;
  TASK_CHECK(field.sample(0, centroid.x, centroid.y, z));
  TASK_CHECK(Near(z.value, curved.value(centroid.x, centroid.y), 1e-7));
  return 0;
}

// ---------------------------------------------------------------------------
// creaseInterface group
// ---------------------------------------------------------------------------

// A constrained diagonal joins two materials whose values and tangential
// derivatives agree, while each side keeps its own normal derivative.
int CreaseNormals()
{
  SquareMesh mesh;
  int edge0, edge1;
  mesh.Diagonal(edge0, edge1);
  TASK_CHECK(edge0 >= 0 && edge1 >= 0);
  mesh.tris[0]->MarkConstrainedEdge(edge0);
  mesh.tris[1]->MarkConstrainedEdge(edge1);
  TASK_CHECK(mesh.tris[0]->constrained_edge[edge0]);
  TASK_CHECK(mesh.tris[1]->constrained_edge[edge1]);

  const p2t::Point* u = mesh.tris[0]->GetPoint((edge0 + 1) % 3);
  const p2t::Point* v = mesh.tris[0]->GetPoint((edge0 + 2) % 3);
  const double length = std::hypot(v->x - u->x, v->y - u->y);
  const double nx = (v->y - u->y) / length;
  const double ny = (u->x - v->x) / length;
  const double tx = (v->x - u->x) / length;
  const double ty = (v->y - u->y) / length;

  // Base field 2x + y; side k adds multiplier_k times the signed normal
  // distance to the crease, so crease values and tangent slopes match but
  // the normal slopes are 1 and 3.
  const double multiplier[2] = {1.0, 3.0};
  std::vector<p2t::SurfaceFace> data(2);
  for (int f = 0; f < 2; ++f) {
    data[f].triangle = mesh.tris[f];
    for (int c = 0; c < 3; ++c) {
      const p2t::Point* p = mesh.tris[f]->GetPoint(c);
      const double distance =
          nx * (p->x - u->x) + ny * (p->y - u->y);
      data[f].corners[c].value =
          2.0 * p->x + p->y + multiplier[f] * distance;
      data[f].corners[c].dx = 2.0 + multiplier[f] * nx;
      data[f].corners[c].dy = 1.0 + multiplier[f] * ny;
    }
  }

  p2t::SurfaceField field;
  std::size_t bad_face = 99;
  int bad_edge = 9;
  TASK_CHECK(field.build(data, bad_face, bad_edge));

  for (double t : {0.05, 0.25, 0.5, 0.75, 0.95}) {
    const double x = u->x + (v->x - u->x) * t;
    const double y = u->y + (v->y - u->y) * t;
    p2t::SurfaceJet z0, z1;
    TASK_CHECK(field.sample(0, x, y, z0));
    TASK_CHECK(field.sample(1, x, y, z1));

    // Values connect along the crease.
    TASK_CHECK(Near(z0.value, z1.value));
    TASK_CHECK(Near(z0.value, 2.0 * x + y));

    // Tangential derivatives are identical...
    const double tangent0 = z0.dx * tx + z0.dy * ty;
    const double tangent1 = z1.dx * tx + z1.dy * ty;
    TASK_CHECK(Near(tangent0, tangent1));
    TASK_CHECK(Near(tangent0, 2.0 * tx + ty));

    // ...normal derivatives stay distinct and keep each side's material.
    const double normal0 = z0.dx * nx + z0.dy * ny;
    const double normal1 = z1.dx * nx + z1.dy * ny;
    TASK_CHECK(std::fabs(normal0 - normal1) > 1e-4);
    TASK_CHECK(Near(normal0, 2.0 * nx + 1.0 * ny + multiplier[0], 1e-7));
    TASK_CHECK(Near(normal1, 2.0 * nx + 1.0 * ny + multiplier[1], 1e-7));
  }

  // All supplied corner jets, including the two different normal slopes, are
  // recovered exactly.
  for (int f = 0; f < 2; ++f) {
    for (int c = 0; c < 3; ++c) {
      const p2t::Point* p = mesh.tris[f]->GetPoint(c);
      p2t::SurfaceJet z;
      TASK_CHECK(field.sample(f, p->x, p->y, z));
      TASK_CHECK(Near(z.value, data[f].corners[c].value));
      TASK_CHECK(Near(z.dx, data[f].corners[c].dx));
      TASK_CHECK(Near(z.dy, data[f].corners[c].dy));
    }
  }
  return 0;
}

// A crease still requires the tangential derivative to match; a side that
// breaks it is rejected, and the previously built field survives.
int CreaseTangentClash()
{
  SquareMesh mesh;
  int edge0, edge1;
  mesh.Diagonal(edge0, edge1);
  mesh.tris[0]->MarkConstrainedEdge(edge0);
  mesh.tris[1]->MarkConstrainedEdge(edge1);

  const p2t::Point* u = mesh.tris[0]->GetPoint((edge0 + 1) % 3);
  const p2t::Point* v = mesh.tris[0]->GetPoint((edge0 + 2) % 3);
  const double length = std::hypot(v->x - u->x, v->y - u->y);
  const double nx = (v->y - u->y) / length;
  const double ny = (u->x - v->x) / length;

  std::vector<p2t::SurfaceFace> data(2);
  for (int f = 0; f < 2; ++f) {
    data[f].triangle = mesh.tris[f];
    const double multiplier = f == 0 ? 1.0 : 3.0;
    for (int c = 0; c < 3; ++c) {
      const p2t::Point* p = mesh.tris[f]->GetPoint(c);
      const double distance =
          nx * (p->x - u->x) + ny * (p->y - u->y);
      data[f].corners[c] = {2.0 * p->x + p->y + multiplier * distance,
                            2.0 + multiplier * nx,
                            1.0 + multiplier * ny};
    }
  }

  p2t::SurfaceField field;
  std::size_t bad_face = 99;
  int bad_edge = 9;
  TASK_CHECK(field.build(data, bad_face, bad_edge));

  std::vector<p2t::SurfaceFace> clashing = data;
  // corner (edge1+1)%3 is an endpoint of the shared crease; changing its dx
  // disturbs the tangential derivative that still has to match.
  clashing[1].corners[(edge1 + 1) % 3].dx += 4.0;
  TASK_CHECK(!field.build(clashing, bad_face, bad_edge));
  TASK_CHECK(bad_face < mesh.tris.size());
  TASK_CHECK(bad_edge >= 0 && bad_edge < 3);

  p2t::Triangle* tri = mesh.tris[1];
  const p2t::Point centroid{
      (tri->GetPoint(0)->x + tri->GetPoint(1)->x + tri->GetPoint(2)->x) /
          3.0,
      (tri->GetPoint(0)->y + tri->GetPoint(1)->y + tri->GetPoint(2)->y) /
          3.0};
  const double expected =
      2.0 * centroid.x + centroid.y +
      3.0 * (nx * (centroid.x - u->x) + ny * (centroid.y - u->y));
  p2t::SurfaceJet z;
  TASK_CHECK(field.sample(1, centroid.x, centroid.y, z));
  TASK_CHECK(Near(z.value, expected, 1e-7));
  return 0;
}

} // namespace

const task_case task_cases[] = {
    {"valueJet", "planeField", PlaneField},
    {"valueJet", "vertexJets", VertexJets},
    {"smoothInterface", "sharedHypotenuse", SharedHypotenuse},
    {"smoothInterface", "holeMeshInterface", HoleMeshInterface},
    {"smoothInterface", "incompatibleEdge", IncompatibleEdge},
    {"creaseInterface", "creaseNormals", CreaseNormals},
    {"creaseInterface", "creaseTangentClash", CreaseTangentClash},
};

const size_t task_case_count =
    sizeof(task_cases) / sizeof(task_cases[0]);
