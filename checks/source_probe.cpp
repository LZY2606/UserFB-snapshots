#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <vector>

#include "include/mapbox/earcut.hpp"

int main()
{
    using Point = std::array<double, 2>;
    const std::vector<std::vector<Point>> boundaries{
        {{0, 0}, {12, 0}, {12, 8}, {0, 8}},
        {{2, 2}, {2, 6}, {6, 6}, {6, 2}}
    };
    const auto indices = mapbox::earcut<unsigned>(boundaries);
    std::vector<Point> points;
    for (const auto& ring : boundaries)
        points.insert(points.end(), ring.begin(), ring.end());
    unsigned crossing = 0;
    double area = 0.0;
    for (std::size_t i = 0; i < indices.size(); i += 3) {
        const Point& a = points.at(indices.at(i));
        const Point& b = points.at(indices.at(i+1));
        const Point& c = points.at(indices.at(i+2));
        area += std::abs((b[0]-a[0])*(c[1]-a[1]) - (b[1]-a[1])*(c[0]-a[0])) * 0.5;
        const auto range = std::minmax({a[0], b[0], c[0]});
        if (range.first < 4.0 && range.second > 4.0) ++crossing;
    }
    assert(area == 80.0 && crossing > 0);
    std::printf("baseline ok area=%.1f triangles_crossing_tile_border=%u\n", area, crossing);
}
