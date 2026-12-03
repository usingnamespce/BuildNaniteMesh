#pragma once

#include "partition.hpp"

namespace nanite::detail {

struct Group {
    Ids clusters; // Members being replaced. Each output cluster belongs to exactly one group.
    Sphere lod_bounds;
    std::uint16_t min_error = half_minus_one;
    std::uint16_t max_parent_error = half_inf;
    Id mip = 0;
};

[[nodiscard]] Box unite(Box a, Box b);
[[nodiscard]] BuildResult layout(std::span<const Cluster> clusters, std::span<const Group> groups,
                                 bool prune, Box mesh_bounds, bool ccw_outward);

} // namespace nanite::detail
