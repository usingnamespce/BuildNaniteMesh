#pragma once

#include "partition.hpp"

namespace nanite::detail {

using Edges = std::map<Edge, unsigned>; // Directed, oriented segment multiplicity.

struct Simplified {
    Mesh mesh;
    double movement = 0; // Length in original mesh units, not a quadric cost.
};

// Mesh is position-welded. Frozen directed segments must survive with the same multiplicity.
[[nodiscard]] Simplified simplify(const Mesh& mesh, const Edges& frozen, std::size_t target_faces);

} // namespace nanite::detail
