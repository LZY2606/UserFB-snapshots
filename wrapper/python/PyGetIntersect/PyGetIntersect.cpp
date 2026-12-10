#include <GeographicLib/Intersect.hpp>
#include <GeographicLib/Geodesic.hpp>
#include <GeographicLib/GeodesicLine.hpp>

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
