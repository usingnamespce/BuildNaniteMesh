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
    std::vector<std::uint8_t> mesh_bytes;
    std::vector<std::uint8_t> bvh_bytes;
    std::uint32_t pages = 0;
    std::uint32_t clusters = 0;
    std::uint32_t nodes = 0;
};

// Keeps input coordinates and winding. Throws on invalid or unrepresentable input.
[[nodiscard]] BuildResult build(const Mesh& mesh, BuildSettings settings = {});

} // namespace nanite
