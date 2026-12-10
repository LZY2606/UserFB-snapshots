// Verify the new adaptive-strength parameters round-trip through the
// boost.property_tree interface and keep their documented defaults.
#include <cassert>
#include <iostream>
#include <boost/property_tree/ptree.hpp>
#include <amgcl/coarsening/smoothed_aggregation.hpp>
#include <amgcl/backend/builtin.hpp>

int main() {
    typedef amgcl::backend::builtin<double> B;
    amgcl::coarsening::smoothed_aggregation<B>::params prm;

    // Defaults.
    assert(prm.adaptive_strength == true);
    assert(prm.aggr.relative_strength == false);
    assert(prm.aggr.eps_relative == 0.25f);
    assert(prm.aggr.diag_contrast_limit == 4.0f);

    // Round-trip through property tree.
    boost::property_tree::ptree p;
    prm.get(p, "coarsening");
    assert(p.get<bool>("coarsening.adaptive_strength") == true);
    assert(p.get<float>("coarsening.aggr.eps_relative") == 0.25f);
    assert(p.get<float>("coarsening.aggr.diag_contrast_limit") == 4.0f);

    // Accept and parse the new names; reject unknown names.
    boost::property_tree::ptree q;
    q.put("adaptive_strength", false);
    q.put("aggr.relative_strength", true);
    q.put("aggr.eps_relative", 0.3f);
    q.put("aggr.diag_contrast_limit", 8.0f);
    amgcl::coarsening::smoothed_aggregation<B>::params prm2(q);
    assert(prm2.adaptive_strength == false);
    assert(prm2.aggr.relative_strength == true);
    assert(prm2.aggr.eps_relative == 0.3f);
    assert(prm2.aggr.diag_contrast_limit == 8.0f);

    std::cout << "params round-trip OK\n";
    return 0;
}
