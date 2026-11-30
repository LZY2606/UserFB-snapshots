#include <cassert>
#include <iostream>
#include <vector>
#include "delaunator.hpp"

int main() {
    const std::vector<double> coords {0, 0, 4, 0, 4, 4, 0, 4, 1.5, 2.25};
    const delaunator::Delaunator mesh(coords);
    assert(mesh.triangles.size() == 12 && mesh.halfedges.size() == 12);
    unsigned boundary = 0;
    for (size_t e = 0; e < mesh.halfedges.size(); ++e) {
        const auto other = mesh.halfedges[e];
        if (other == delaunator::INVALID_INDEX) ++boundary;
        else assert(mesh.halfedges.at(other) == e);
    }
    assert(boundary == 4);
    std::cout << "BASELINE delaunator faces=4 boundary=" << boundary << '\n';
}
