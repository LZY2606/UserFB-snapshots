#include "CoverageRender.h"
#include "ClipSpace.h"
#include <algorithm>
#include <cmath>
#include <stdexcept>

using namespace al::graphics;

/*
The forward pass is evaluated on a small reverse-mode computation tape
(C++17 standard library only, no autodiff dependency). Every geometric
quantity that the pixel colors depend on - homogeneous clip
intersections, projected screen coordinates, pixel clip points,
polygon-boolean intersections and equal-depth-line intersections - is a
node on the tape, so backward() can propagate pixel adjoints back to
the input vertex coordinates analytically. Control flow (which pixels a
face touches, how polygons are split, which side of an equal-depth line
wins) is fixed by the forward pass, exactly like the combinatorial
structure of the visible partition.
*/

struct CoverageRenderer::Frame::Record
{
  struct Node
  {
    double value;
    int a, b;     // operand node ids, -1 for none
    double pa, pb; // partials of value wrt a and b
  };
  std::vector<Node> nodes;
  std::vector<int> vertexLeaves; // vertexCount*4 tape leaf ids
  struct Frag
  {
    int pixel;
    int label;   // face index, -1 for background
    int areaNode; // tape node holding the fragment area
  };
  std::vector<Frag> frags;
  std::vector<std::array<double, 3>> faceColors;
  std::array<double, 3> background;
  size_t vertexCount = 0;
  size_t faceCount = 0;
};

namespace {

typedef CoverageRenderer::Frame::Record Rec;

// --- tape nodes -----------------------------------------------------

int covNode(Rec* rec, double value, int a, int b, double pa, double pb)
{
  rec->nodes.push_back(Rec::Node{value, a, b, pa, pb});
  return (int)rec->nodes.size() - 1;
}

struct CovVar
{
  Rec* rec;
  int id;
  CovVar() : rec(0), id(-1) {}
  CovVar(Rec* r, int i) : rec(r), id(i) {}
  double value() const { return rec->nodes[id].value; }
};

CovVar covConst(Rec* rec, double v)
{
  return CovVar(rec, covNode(rec, v, -1, -1, 0.0, 0.0));
}

CovVar operator+(const CovVar& x, const CovVar& y)
{
  return CovVar(x.rec, covNode(x.rec, x.value()+y.value(), x.id, y.id, 1.0, 1.0));
}

CovVar operator-(const CovVar& x, const CovVar& y)
{
  return CovVar(x.rec, covNode(x.rec, x.value()-y.value(), x.id, y.id, 1.0, -1.0));
}

CovVar operator*(const CovVar& x, const CovVar& y)
{
  return CovVar(x.rec, covNode(x.rec, x.value()*y.value(), x.id, y.id,
                               y.value(), x.value()));
}

CovVar operator/(const CovVar& x, const CovVar& y)
{
  const double yv = y.value();
  return CovVar(x.rec, covNode(x.rec, x.value()/yv, x.id, y.id,
                               1.0/yv, -x.value()/(yv*yv)));
}

CovVar covScale(const CovVar& x, double s)
{
  return CovVar(x.rec, covNode(x.rec, x.value()*s, x.id, -1, s, 0.0));
}

CovVar operator+(const CovVar& x, double c) { return x + covConst(x.rec, c); }
CovVar operator-(double c, const CovVar& x) { return covScale(x, -1.0) + c; }
CovVar operator*(const CovVar& x, double s) { return covScale(x, s); }

// --- homogeneous clip vertex fed to ClipSpace::clipPolygon ----------

struct CovHVertex
{
  CovVar p[4]; // xyzw
  CovVar get(int i) const { return p[i]; }
  CovVar w() const { return p[3]; }
  bool outside(int ixyz, int planeSign) const
  {
    const double xyz = p[ixyz].value();
    const double wv = p[3].value();
    return (planeSign < 0 && xyz < -wv) || (planeSign > 0 && xyz > wv);
  }
  CovHVertex lerp(const CovHVertex& o, const CovVar& t) const
  {
    CovHVertex r;
    for (int i=0; i<4; ++i) {
      r.p[i] = p[i] + (o.p[i] - p[i]) * t;
    }
    return r;
  }
  // Same intersection rule as ClipSpace::signedDistanceRatio.
  CovHVertex clipLerpTo(const CovHVertex& dst, int ixyz, int planeSign) const
  {
    const CovVar sign = covConst(p[0].rec, (double)planeSign);
    const CovVar d1 = get(ixyz) - w()*sign;
    const CovVar d2 = dst.get(ixyz) - dst.w()*sign;
    return lerp(dst, d1 / (d1 - d2));
  }
};

// --- screen-space convex polygons with tape coordinates -------------

struct CovSVert
{
  CovVar x, y;
};

typedef std::vector<CovSVert> CovPoly;

double covAreaValue(const CovPoly& poly)
{
  double s = 0.0;
  for (size_t i=0; i<poly.size(); ++i) {
    const size_t j = (i+1)%poly.size();
    s += poly[i].x.value()*poly[j].y.value()
       - poly[j].x.value()*poly[i].y.value();
  }
  return 0.5*s;
}

CovVar covArea(Rec* rec, const CovPoly& poly)
{
  CovVar sum = covConst(rec, 0.0);
  for (size_t i=0; i<poly.size(); ++i) {
    const size_t j = (i+1)%poly.size();
    sum = sum + (poly[i].x*poly[j].y - poly[j].x*poly[i].y);
  }
  return covScale(sum, 0.5);
}

// Splits a convex polygon by the zero set of an affine-ish function
// evaluated through the tape. Returns {func(p) <= 0 side, func(p) > 0
// side}; both stay convex. The split points participate in the tape,
// so their motion is seen by backward().
template <class F>
std::pair<CovPoly, CovPoly> covSplit(const CovPoly& poly, const F& func)
{
  CovPoly lo, hi;
  if (poly.empty()) {
    return std::make_pair(lo, hi);
  }
  for (size_t i=0; i<poly.size(); ++i) {
    const CovSVert& cur = poly[i];
    const CovSVert& nxt = poly[(i+1)%poly.size()];
    const CovVar f1 = func(cur);
    const CovVar f2 = func(nxt);
    const bool in1 = f1.value() <= 0.0;
    const bool in2 = f2.value() <= 0.0;
    if (in1) {
      lo.push_back(cur);
    }
    else {
      hi.push_back(cur);
    }
    if (in1 != in2) {
      const CovVar t = f1 / (f1 - f2);
      const CovSVert mid{cur.x + (nxt.x - cur.x)*t,
                         cur.y + (nxt.y - cur.y)*t};
      lo.push_back(mid);
      hi.push_back(mid);
    }
  }
  return std::make_pair(lo, hi);
}

// Signed doubled area of the triangle (a, b, p); affine in p.
CovVar covCross(const CovSVert& a, const CovSVert& b, const CovSVert& p)
{
  return (b.x - a.x)*(p.y - a.y) - (b.y - a.y)*(p.x - a.x);
}

// Keeps the side of the polygon where cross(a,b,p) >= 0.
CovPoly covClipKeepLeft(const CovPoly& poly, const CovSVert& a, const CovSVert& b)
{
  return covSplit(poly, [&](const CovSVert& p) {
    return covScale(covCross(a, b, p), -1.0);
  }).first;
}

CovPoly covPixelSquare(Rec* rec, int px, int py)
{
  CovPoly square(4);
  square[0] = CovSVert{covConst(rec, px),   covConst(rec, py)};
  square[1] = CovSVert{covConst(rec, px+1), covConst(rec, py)};
  square[2] = CovSVert{covConst(rec, px+1), covConst(rec, py+1)};
  square[3] = CovSVert{covConst(rec, px),   covConst(rec, py+1)};
  return square;
}

bool covFinite(double v) { return std::isfinite(v) != 0; }

void covCheckColor(const std::array<double,3>& c, const char* what)
{
  for (int k=0; k<3; ++k) {
    if (!covFinite(c[k]) || c[k] < 0.0 || c[k] > 1.0) {
      throw std::invalid_argument(what);
    }
  }
}

} // anonymous namespace

CoverageRenderer::CoverageRenderer(unsigned width, unsigned height,
                                   std::array<double,3> background)
: width_(width)
, height_(height)
, background_(background)
{
  if (!width || !height) {
    throw std::invalid_argument("CoverageRenderer: dimensions must be positive");
  }
  covCheckColor(background, "CoverageRenderer: background must be in [0,1]");
}

CoverageRenderer::Frame
CoverageRenderer::render(const std::vector<std::array<double,4>>& vertices,
                         const std::vector<CoverageFace>& faces) const
{
  for (size_t i=0; i<vertices.size(); ++i) {
    for (int k=0; k<4; ++k) {
      if (!covFinite(vertices[i][k])) {
        throw std::invalid_argument("CoverageRenderer: vertex not finite");
      }
    }
    if (vertices[i][3] <= 0.0) {
      throw std::invalid_argument("CoverageRenderer: vertex w must be > 0");
    }
  }
  for (size_t f=0; f<faces.size(); ++f) {
    covCheckColor(faces[f].color, "CoverageRenderer: face color must be in [0,1]");
    for (int k=0; k<3; ++k) {
      if (faces[f].indices[k] >= vertices.size()) {
        throw std::invalid_argument("CoverageRenderer: face index out of range");
      }
    }
  }

  std::shared_ptr<Rec> rec(new Rec);
  rec->vertexCount = vertices.size();
  rec->faceCount = faces.size();
  rec->background = background_;
  rec->faceColors.reserve(faces.size());
  for (size_t f=0; f<faces.size(); ++f) {
    rec->faceColors.push_back(faces[f].color);
  }

  // One tape leaf per input vertex component.
  rec->vertexLeaves.reserve(vertices.size()*4);
  for (size_t i=0; i<vertices.size(); ++i) {
    for (int k=0; k<4; ++k) {
      rec->vertexLeaves.push_back(covNode(rec.get(), vertices[i][k], -1, -1, 0.0, 0.0));
    }
  }

  const double halfW = 0.5*width_;
  const double halfH = 0.5*height_;

  struct FragWork
  {
    CovPoly poly;
    int label; // face index, -1 for background
  };
  const size_t pixelCount = (size_t)width_*height_;
  std::vector<std::vector<FragWork>> work(pixelCount);

  // Affine screen-space depth z/w = gx*x + gy*y + c per face.
  std::vector<CovVar> faceGx(faces.size()), faceGy(faces.size()), faceGc(faces.size());

  for (size_t f=0; f<faces.size(); ++f) {
    const CoverageFace& face = faces[f];

    // Homogeneous clip against the six planes, reusing the ClipSpace
    // plane sequence. The polygon stays whole: no fan triangulation,
    // so no interior diagonal can act as an outer contour.
    std::vector<CovHVertex> hpoly(3);
    for (int k=0; k<3; ++k) {
      const size_t vi = face.indices[k];
      for (int c=0; c<4; ++c) {
        hpoly[k].p[c] = CovVar(rec.get(), rec->vertexLeaves[vi*4+c]);
      }
    }
    hpoly = ClipSpace::clipPolygonByAllPlanes(hpoly);
    if (hpoly.size() < 3) {
      continue;
    }

    // Project to screen coordinates.
    CovPoly poly;
    poly.reserve(hpoly.size());
    for (size_t i=0; i<hpoly.size(); ++i) {
      const CovVar nx = hpoly[i].p[0] / hpoly[i].p[3];
      const CovVar ny = hpoly[i].p[1] / hpoly[i].p[3];
      poly.push_back(CovSVert{(nx + 1.0)*halfW, (1.0 - ny)*halfH});
    }
    double areaValue = covAreaValue(poly);
    if (areaValue == 0.0) {
      continue; // degenerate zero-area projection: no coverage, no gradient
    }
    if (areaValue < 0.0) { // double-sided: normalize orientation
      std::reverse(poly.begin(), poly.end());
    }

    // Affine depth coefficients from the original projected triangle.
    {
      CovSVert o[3];
      CovVar oz[3];
      for (int k=0; k<3; ++k) {
        const size_t vi = face.indices[k];
        const CovVar px(rec.get(), rec->vertexLeaves[vi*4+0]);
        const CovVar py(rec.get(), rec->vertexLeaves[vi*4+1]);
        const CovVar pz(rec.get(), rec->vertexLeaves[vi*4+2]);
        const CovVar pw(rec.get(), rec->vertexLeaves[vi*4+3]);
        o[k] = CovSVert{(px/pw + 1.0)*halfW, (1.0 - py/pw)*halfH};
        oz[k] = pz/pw;
      }
      const CovVar x10 = o[1].x - o[0].x;
      const CovVar x20 = o[2].x - o[0].x;
      const CovVar y10 = o[1].y - o[0].y;
      const CovVar y20 = o[2].y - o[0].y;
      const CovVar det = x10*y20 - x20*y10;
      if (det.value() == 0.0) {
        continue; // degenerate projection: zero area by convention
      }
      const CovVar z10 = oz[1] - oz[0];
      const CovVar z20 = oz[2] - oz[0];
      const CovVar gx = (z10*y20 - z20*y10)/det;
      const CovVar gy = (x10*z20 - x20*z10)/det;
      faceGx[f] = gx;
      faceGy[f] = gy;
      faceGc[f] = oz[0] - gx*o[0].x - gy*o[0].y;
    }

    // Conservative candidate pixels: same bounding-box traversal the
    // production TriangleDrawer barycentric path uses.
    double minx = poly[0].x.value(), maxx = minx;
    double miny = poly[0].y.value(), maxy = miny;
    for (size_t i=1; i<poly.size(); ++i) {
      minx = std::min(minx, poly[i].x.value());
      maxx = std::max(maxx, poly[i].x.value());
      miny = std::min(miny, poly[i].y.value());
      maxy = std::max(maxy, poly[i].y.value());
    }
    const int x0 = std::max((int)std::floor(minx), 0);
    const int x1 = std::min((int)std::ceil(maxx), (int)width_);
    const int y0 = std::max((int)std::floor(miny), 0);
    const int y1 = std::min((int)std::ceil(maxy), (int)height_);

    for (int py=y0; py<y1; ++py) {
      for (int px=x0; px<x1; ++px) {
        // Clip the face polygon to this pixel square.
        const CovPoly square = covPixelSquare(rec.get(), px, py);
        CovPoly pf = poly;
        for (int e=0; e<4 && pf.size()>=3; ++e) {
          pf = covClipKeepLeft(pf, square[e], square[(e+1)%4]);
        }
        if (pf.size() < 3 || covAreaValue(pf) <= 0.0) {
          continue;
        }

        // Merge into the pixel's visible-surface fragments. Existing
        // fragments tile the pixel square; every label already present
        // has a smaller face index than f, so keeping the old label on
        // exact depth ties implements the tie-break rule. A fragment
        // is only reshaped where f actually wins, so fully hidden
        // boundaries never touch the fragment geometry and contribute
        // exactly zero gradient.
        std::vector<FragWork>& frags = work[(size_t)py*width_ + px];
        if (frags.empty()) {
          frags.push_back(FragWork{square, -1});
        }
        std::vector<FragWork> next;
        for (size_t fi=0; fi<frags.size(); ++fi) {
          const FragWork& F = frags[fi];
          // Q = F intersect pf (both convex).
          CovPoly Q = F.poly;
          for (size_t e=0; e<pf.size() && Q.size()>=3; ++e) {
            Q = covClipKeepLeft(Q, pf[e], pf[(e+1)%pf.size()]);
          }
          if (Q.size() < 3 || covAreaValue(Q) <= 0.0) {
            next.push_back(F);
            continue;
          }
          // The region of pf that f wins against this fragment's
          // label; for the background label f wins everywhere.
          CovPoly win = pf;
          if (F.label >= 0) {
            // Depth contest: d(p) = z_new(p) - z_old(p), affine in p.
            const CovVar dgx = faceGx[f] - faceGx[F.label];
            const CovVar dgy = faceGy[f] - faceGy[F.label];
            const CovVar dgc = faceGc[f] - faceGc[F.label];
            const auto depthFunc = [&](const CovSVert& p) {
              return dgx*p.x + dgy*p.y + dgc;
            };
            double dmin = 0.0, dmax = 0.0;
            for (size_t i=0; i<Q.size(); ++i) {
              const double d = depthFunc(Q[i]).value();
              if (i == 0) {
                dmin = dmax = d;
              }
              else {
                dmin = std::min(dmin, d);
                dmax = std::max(dmax, d);
              }
            }
            if (dmin >= 0.0) {
              // f wins nowhere in Q (exact ties keep the old label,
              // coincident equal-depth faces split nothing).
              next.push_back(F);
              continue;
            }
            if (dmax > 0.0) {
              // The equal-depth line crosses pf: the won region is
              // pf intersect {d <= 0}. The split points are tape
              // nodes, so the motion of the swap line contributes to
              // backward().
              win = covSplit(pf, depthFunc).first;
              if (win.size() < 3 || covAreaValue(win) <= 0.0) {
                next.push_back(F);
                continue;
              }
            }
          }
          // Subtract the won region from F, keeping the disjoint
          // outside pieces with F's label, then add the won part.
          CovPoly R = F.poly;
          for (size_t e=0; e<win.size() && R.size()>=3; ++e) {
            const CovSVert& a = win[e];
            const CovSVert& b = win[(e+1)%win.size()];
            std::pair<CovPoly,CovPoly> parts =
              covSplit(R, [&](const CovSVert& p) {
                return covScale(covCross(a, b, p), -1.0);
              });
            if (parts.second.size() >= 3 && covAreaValue(parts.second) > 0.0) {
              next.push_back(FragWork{parts.second, F.label});
            }
            R = parts.first;
          }
          // The won fragment is F intersect win.
          CovPoly won = F.poly;
          for (size_t e=0; e<win.size() && won.size()>=3; ++e) {
            won = covClipKeepLeft(won, win[e], win[(e+1)%win.size()]);
          }
          if (won.size() >= 3 && covAreaValue(won) > 0.0) {
            next.push_back(FragWork{won, (int)f});
          }
        }
        frags.swap(next);
      }
    }
  }

  // Integrate pixel colors and record fragment areas for backward().
  Frame frame;
  frame.pixels.assign(pixelCount, background_);
  for (size_t pixel=0; pixel<pixelCount; ++pixel) {
    const std::vector<FragWork>& frags = work[pixel];
    if (frags.empty()) {
      continue;
    }
    std::array<double,3> color{{0.0, 0.0, 0.0}};
    bool any = false;
    for (size_t fi=0; fi<frags.size(); ++fi) {
      const FragWork& F = frags[fi];
      const CovVar area = covArea(rec.get(), F.poly);
      const double av = area.value();
      if (!(av > 0.0)) {
        continue; // degenerate zero-area region: no contribution
      }
      const std::array<double,3>& fc =
        F.label < 0 ? background_ : faces[F.label].color;
      for (int c=0; c<3; ++c) {
        color[c] += av*fc[c];
      }
      rec->frags.push_back(Rec::Frag{(int)pixel, F.label, area.id});
      any = true;
    }
    if (any) {
      frame.pixels[pixel] = color;
    }
  }

  frame.record = rec;
  return frame;
}

CoverageGradient
CoverageRenderer::backward(const Frame& frame,
                           const std::vector<std::array<double,3>>& pixelAdjoints) const
{
  if (!frame.record) {
    throw std::invalid_argument("CoverageRenderer: frame has no record");
  }
  if (pixelAdjoints.size() != frame.pixels.size()) {
    throw std::invalid_argument("CoverageRenderer: bad pixelAdjoints size");
  }
  for (size_t i=0; i<pixelAdjoints.size(); ++i) {
    for (int c=0; c<3; ++c) {
      if (!covFinite(pixelAdjoints[i][c])) {
        throw std::invalid_argument("CoverageRenderer: adjoint not finite");
      }
    }
  }

  const Rec& rec = *frame.record;
  std::vector<double> adj(rec.nodes.size(), 0.0);

  // Seed fragment areas with adjoint . fragmentColor. Background
  // fragments are seeded too: their boundary moves with the faces.
  for (size_t i=0; i<rec.frags.size(); ++i) {
    const Rec::Frag& frag = rec.frags[i];
    const std::array<double,3>& fc =
      frag.label < 0 ? rec.background : rec.faceColors[frag.label];
    const std::array<double,3>& pa = pixelAdjoints[frag.pixel];
    adj[frag.areaNode] += pa[0]*fc[0] + pa[1]*fc[1] + pa[2]*fc[2];
  }

  // Reverse sweep over the tape.
  for (size_t i=rec.nodes.size(); i-- > 0; ) {
    const double a = adj[i];
    if (a == 0.0) {
      continue;
    }
    const Rec::Node& node = rec.nodes[i];
    if (node.a >= 0) {
      adj[node.a] += a*node.pa;
    }
    if (node.b >= 0) {
      adj[node.b] += a*node.pb;
    }
  }

  CoverageGradient grad;
  grad.vertices.assign(rec.vertexCount, std::array<double,4>{{0.0,0.0,0.0,0.0}});
  for (size_t v=0; v<rec.vertexCount; ++v) {
    for (int k=0; k<4; ++k) {
      grad.vertices[v][k] = adj[rec.vertexLeaves[v*4+k]];
    }
  }
  grad.colors.assign(rec.faceCount, std::array<double,3>{{0.0,0.0,0.0}});
  for (size_t i=0; i<rec.frags.size(); ++i) {
    const Rec::Frag& frag = rec.frags[i];
    if (frag.label < 0) {
      continue;
    }
    const double av = rec.nodes[frag.areaNode].value;
    const std::array<double,3>& pa = pixelAdjoints[frag.pixel];
    for (int c=0; c<3; ++c) {
      grad.colors[frag.label][c] += pa[c]*av;
    }
  }
  return grad;
}
