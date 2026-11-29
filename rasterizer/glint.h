#pragma once

#include <array>
#include <cstddef>
#include <vector>

namespace glint
{

/*
 * A single micro-facet of a glint asset.
 *
 * uv      - 2D surface position of the facet
 * slope   - 2D normal slope (n_x / n_z, n_y / n_z) in the local tangent frame
 * weight  - positive spatial mass of the facet
 */
struct Facet
{
    std::array<double, 2> uv { 0.0, 0.0 };
    std::array<double, 2> slope { 0.0, 0.0 };
    double weight = 1.0;
};

/*
 * Result of a kernel-weighted density query.
 *
 * density     - normalized density sum(a_i * b_i) / sum(a_i)  (0 for empty assets)
 * error       - guaranteed absolute error bound of `density` (<= tolerance for
 *               queries whose result is representable)
 * node_visits - number of hierarchy nodes visited by the adaptive traversal
 * facet_tests - number of individual facets tested while evaluating and bounding
 */
struct Result
{
    double density = 0.0;
    double error = 0.0;
    std::size_t node_visits = 0;
    std::size_t facet_tests = 0;
};

/*
 * Finite mixture of micro-facets.
 *
 * The distribution copies the supplied facets and builds a joint UV/slope
 * hierarchy once in the constructor. Every query adaptively subdivides that
 * hierarchy from per-node upper bounds of the spatial and slope kernels, so
 * its cost scales with the query footprint instead of the number of facets.
 *
 * Query convention:
 *   - `cov` is the symmetric 2x2 footprint covariance stored as {xx, xy, yy}
 *     and must be positive definite
 *   - `slope` is the 2D slope (n_x / n_z, n_y / n_z) of the query half vector
 *   - `roughness` and `tolerance` are strictly positive and finite
 *
 * Throws std::invalid_argument for malformed input and std::overflow_error if
 * the returned density cannot be represented as a finite double.
 */
class Distribution
{
public:
    Distribution() = default;
    explicit Distribution(const std::vector<Facet>& facets);

    Result query(const std::array<double, 2>& uv,
                 const std::array<double, 3>& cov,
                 const std::array<double, 2>& slope,
                 double roughness,
                 double tolerance) const;

    std::size_t size() const { return m_facets.size(); }

private:
    struct Node
    {
        std::array<double, 2> uv_min { 0.0, 0.0 };
        std::array<double, 2> uv_max { 0.0, 0.0 };
        std::array<double, 2> slope_min { 0.0, 0.0 };
        std::array<double, 2> slope_max { 0.0, 0.0 };

        double log_weight_sum = 0.0; // log(sum of the facet weights below this node)

        std::size_t count = 0;
        std::size_t begin = 0;       // facet index range in m_order
        std::size_t end = 0;
        int left = -1;
        int right = -1;
        bool leaf = true;
    };

    void build();
    std::size_t build_recursive(std::size_t begin, std::size_t end);

    std::vector<Facet> m_facets;   // owned copies (public-facing order)
    std::vector<Facet> m_order;    // facets reordered by the hierarchy
    std::vector<Node> m_nodes;
    int m_root = -1;
};

} // namespace glint
