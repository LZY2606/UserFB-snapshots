#pragma once

#include <array>
#include <cstddef>
#include <vector>

namespace glint
{

/* One finite micro-facet of the asset: a UV anchor, a slope anchor and a
 * positive spatial weight. */
struct Facet
{
    std::array<double, 2> uv;
    std::array<double, 2> slope;
    double weight;
};

struct Result
{
    double density;
    double error;
    std::size_t node_visits;
    std::size_t facet_tests;
};

/* A finite, immutable microfacet mixture.
 *
 * The distribution builds a joint UV/slope hierarchy once in the constructor
 * and answers footprint-aware queries without rebuilding the hierarchy and
 * without testing every facet.
 *
 * density(x) = sum_i a_i b_i / sum_i a_i
 *   a_i = weight_i exp(-0.5 (x-uv_i)^T cov^-1 (x-uv_i))
 *   b_i = exp(-|s-s_i|^2 / (2 roughness^2)) / (2 pi roughness^2)
 *
 * The reported error is an absolute upper bound on the final normalized
 * density error. */
class Distribution
{
public:
    explicit Distribution(const std::vector<Facet>& facets);
    ~Distribution();

    Distribution(const Distribution&);
    Distribution(Distribution&&) noexcept;
    Distribution& operator=(const Distribution&);
    Distribution& operator=(Distribution&&) noexcept;

    Result query(const std::array<double, 2>& uv,
                 const std::array<double, 3>& cov,
                 const std::array<double, 2>& slope,
                 double roughness,
                 double tolerance) const;

private:
    struct Node;

    std::size_t m_facet_count = 0;

    /* Nodes of the immutable joint hierarchy. Node 0 is the root. */
    std::vector<Node> m_nodes;
    std::vector<Facet> m_facets;
    std::vector<std::size_t> m_order;
};

} // namespace glint
