#pragma once

#include "layout.hpp"

namespace nanite::detail {

struct Reduction {
    Group inputs;
    Ids parents; // Empty only for an always-eligible terminal group.
};

struct Dag {
    std::vector<Cluster> clusters;
    std::vector<Reduction> reductions;
};

[[nodiscard]] Dag build_dag(std::vector<Cluster> clusters, bool locality_links);

} // namespace nanite::detail
