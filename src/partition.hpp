#pragma once

#include "format.hpp"

#include <map>

namespace nanite::detail {

using Id = std::uint32_t;
using Ids = std::vector<Id>;
using Graph = std::vector<std::map<Id, int>>;
using Edge = std::array<Id, 2>;

// IDs have geometric identity, not the render vertex identity carried by Mesh.
[[nodiscard]] Ids geometric_ids(std::span<const Position>);
void join(Graph&, Id a, Id b, int cost);
void add_locality(Graph&, std::span<const Position> centers);
[[nodiscard]] std::vector<Ids> partition(const Graph&, unsigned target_min, unsigned cap,
                                         std::span<const Triangle> triangles = {});
[[nodiscard]] std::vector<Cluster> cluster_mesh(const Mesh&, bool locality_links);

} // namespace nanite::detail
