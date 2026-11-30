#include <array>
#include <cassert>
#include <cmath>
#include <iostream>
#include <vector>
#include "mapbox/earcut.hpp"

int main() {
    using Point = std::array<double, 2>;
    const std::vector<std::vector<Point>> rings = {
        {{0, 0}, {6, 0}, {6, 5}, {0, 5}},
        {{1, 1}, {1, 3}, {3, 3}, {3, 1}},
    };
    const auto indices = mapbox::earcut<unsigned>(rings);
    std::vector<Point> points;
    for (const auto& ring : rings) points.insert(points.end(), ring.begin(), ring.end());
    assert(indices.size() == 24);
    double area = 0;
    for (size_t i = 0; i < indices.size(); i += 3) {
        const auto &a = points.at(indices[i]), &b = points.at(indices[i + 1]),
                   &c = points.at(indices[i + 2]);
        area += std::abs((b[0]-a[0])*(c[1]-a[1]) - (b[1]-a[1])*(c[0]-a[0])) / 2;
    }
    assert(area == 26);
    std::cout << "BASELINE earcut triangles=8 area=" << area << '\n';
}
