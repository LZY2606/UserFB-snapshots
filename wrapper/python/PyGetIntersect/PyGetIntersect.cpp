#include <GeographicLib/Intersect.hpp>
#include <GeographicLib/Geodesic.hpp>
#include <GeographicLib/GeodesicLine.hpp>

#include <cstddef>
#include <vector>

extern "C" void intersect(double lat1, double lon1, double az1,
                          double lat2, double lon2, double az2,
                          double *o_dX, double *o_dY) {
  const GeographicLib::Geodesic
  geod(GeographicLib::Constants::WGS84_a(),
       GeographicLib::Constants::WGS84_f());
  const GeographicLib::Intersect intersector(geod);

  GeographicLib::Intersect::Point p0;
  p0 = intersector.Closest(lat1, lon1, az1, lat2, lon2, az2);
  *o_dX = p0.first;
  *o_dY = p0.second;
}

// Intersection of two geodesic segments X = (X1, X2) and Y = (Y1, Y2) on the
// ellipsoid (a, f).  segmode = kX + 3*kY, where kX (kY) is -1, 0, 1 if the
// intersection lies before, within, or after segment X (Y).  c is the
// coincidence indicator returned by Intersect::Segment.
extern "C" void segment(double a, double f,
                        double latX1, double lonX1,
                        double latX2, double lonX2,
                        double latY1, double lonY1,
                        double latY2, double lonY2,
                        double *o_dX, double *o_dY,
                        int *o_segmode, int *o_c) {
  const GeographicLib::Geodesic geod(a, f);
  const GeographicLib::Intersect intersector(geod);

  int segmode = 0, c = 0;
  GeographicLib::Intersect::Point p0 =
    intersector.Segment(latX1, lonX1, latX2, lonX2,
                        latY1, lonY1, latY2, lonY2, segmode, &c);
  *o_dX = p0.first;
  *o_dY = p0.second;
  *o_segmode = segmode;
  *o_c = c;
}

// Point at distance s from (lat1, lon1) along the geodesic towards
// (lat2, lon2).
extern "C" void position(double a, double f,
                         double lat1, double lon1,
                         double lat2, double lon2, double s,
                         double *o_lat, double *o_lon) {
  const GeographicLib::Geodesic geod(a, f);
  const GeographicLib::GeodesicLine
    line(geod.InverseLine(lat1, lon1, lat2, lon2));
  double lat, lon;
  line.Position(s, lat, lon);
  *o_lat = lat;
  *o_lon = lon;
}

// Batch all-pairs intersection of two sets of geodesic segments.
//
// X (n rows) and Y (m rows) hold (lat1, lon1, lat2, lon2) in degrees; the
// row and column strides (in doubles) are passed explicitly, so C-order,
// Fortran-order and arbitrarily strided arrays are all read in place.
// Each segment's GeodesicLine is built once and reused across all pairs, and
// the Geodesic/Intersect objects are built once for the whole batch.  The
// per-pair computation is exactly Intersect::Segment(lineX, lineY, ...),
// i.e. the same call the endpoint version makes internally.
//
// dx, dy, mode, coinc are flattened (n, m) arrays in C order; lat, lon are
// pre-filled with NaN by the caller and only overwritten for pairs with
// segmode == 0, using the same InverseLine(...)/Position(s) sequence as
// position() above so the coordinates are bit-identical.
extern "C" void crossings_batch(double a, double f,
                                const double *X, std::size_t n,
                                std::ptrdiff_t rstride_x,
                                std::ptrdiff_t cstride_x,
                                const double *Y, std::size_t m,
                                std::ptrdiff_t rstride_y,
                                std::ptrdiff_t cstride_y,
                                double *out_dx, double *out_dy,
                                int *out_segmode, int *out_c,
                                double *out_lat, double *out_lon) {
  const GeographicLib::Geodesic geod(a, f);
  const GeographicLib::Intersect intersector(geod);

  auto cell = [](const double *p, std::ptrdiff_t rs, std::ptrdiff_t cs,
                 std::size_t i, std::size_t k) -> double {
    return p[i * rs + k * cs];
  };

  std::vector<GeographicLib::GeodesicLine> lineX(n), lineY(m);
  for (std::size_t i = 0; i < n; ++i) {
    lineX[i] = geod.InverseLine(cell(X, rstride_x, cstride_x, i, 0),
                                cell(X, rstride_x, cstride_x, i, 1),
                                cell(X, rstride_x, cstride_x, i, 2),
                                cell(X, rstride_x, cstride_x, i, 3),
                                GeographicLib::Intersect::LineCaps);
  }
  for (std::size_t j = 0; j < m; ++j) {
    lineY[j] = geod.InverseLine(cell(Y, rstride_y, cstride_y, j, 0),
                                cell(Y, rstride_y, cstride_y, j, 1),
                                cell(Y, rstride_y, cstride_y, j, 2),
                                cell(Y, rstride_y, cstride_y, j, 3),
                                GeographicLib::Intersect::LineCaps);
  }

  for (std::size_t i = 0; i < n; ++i) {
    for (std::size_t j = 0; j < m; ++j) {
      const std::size_t k = i * m + j;
      int segmode = 0, c = 0;
      GeographicLib::Intersect::Point p0 =
        intersector.Segment(lineX[i], lineY[j], segmode, &c);
      out_dx[k] = p0.first;
      out_dy[k] = p0.second;
      out_segmode[k] = segmode;
      out_c[k] = c;
      if (segmode == 0) {
        const GeographicLib::GeodesicLine posline(geod.InverseLine(
          cell(X, rstride_x, cstride_x, i, 0),
          cell(X, rstride_x, cstride_x, i, 1),
          cell(X, rstride_x, cstride_x, i, 2),
          cell(X, rstride_x, cstride_x, i, 3)));
        double lat, lon;
        posline.Position(p0.first, lat, lon);
        out_lat[k] = lat;
        out_lon[k] = lon;
      }
    }
  }
}
