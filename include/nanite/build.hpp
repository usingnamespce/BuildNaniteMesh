#pragma once

#include <array>
#include <cstdint>
#include <vector>

namespace nanite {

using Position = std::array<float, 3>;
using Triangle = std::array<std::uint32_t, 3>;

struct Mesh {
    std::vector<Position> positions;
    std::vector<Triangle> triangles;
};

struct BuildSettings {
    bool mip0_only = false;
    bool locality_links = true;
    bool bvh_lod_prune = true;
};

struct BuildResult {
    // Complete single-file .nanitemesh v1 binary payload (80-byte header + BVH + ClusterPageData).
    std::vector<std::uint8_t> bytes;
    std::uint32_t pages = 0;
    std::uint32_t clusters = 0;
    std::uint32_t nodes = 0;
    std::uint32_t max_bvh_depth = 0;
    bool ccw_outward = false;
};

// Keeps input coordinates and winding. Throws on invalid or unrepresentable input.
[[nodiscard]] BuildResult build(const Mesh& mesh, BuildSettings settings = {});

} // namespace nanite
