#pragma once

#include "nanite/build.hpp"

#include <array>
#include <span>

namespace nanite::detail {

constexpr std::uint32_t file_magic = 0x4D4E414Eu; // "NANM"
constexpr std::uint32_t file_version = 1u;
constexpr std::uint32_t file_header_size = 80u;   // 5 * 16 bytes
constexpr std::uint32_t file_flag_ccw_outward = 1u << 0;

constexpr std::uint32_t max_triangles = 128;
constexpr std::uint32_t max_vertices = 256;
constexpr std::uint32_t max_clusters_per_page = 256;
constexpr std::uint32_t max_pages = 65536;
constexpr std::uint32_t max_mip = 31;
constexpr std::uint32_t internal_tag = 0xffffffffu;
constexpr std::uint16_t half_inf = 0x7c00;
constexpr std::uint16_t half_minus_one = 0xbc00;

struct Box {
    Position min;
    Position max;
};

struct Sphere {
    Position center;
    float radius = 0;
};

struct Cluster {
    Mesh mesh;
    Sphere lod_bounds;
    std::uint16_t lod_error = 0;
    std::uint16_t edge_length = 0;
};

struct Slice {
    Sphere lod_bounds{};
    Box bounds{};
    std::uint16_t min_error = 0;
    std::uint16_t max_parent_error = 0;
    std::uint32_t ref = 0;
    std::uint32_t tag = 0;
};

using Page = std::vector<std::uint32_t>; // Cluster IDs in page order.
using Node = std::array<Slice, 4>;

[[nodiscard]] Box box_of(std::span<const Position> positions);
[[nodiscard]] Sphere sphere_of(Box box);
[[nodiscard]] std::uint16_t half(float value);
[[nodiscard]] float half_value(std::uint16_t bits);
[[nodiscard]] Cluster make_cluster(const Mesh& mesh, std::span<const std::uint32_t> faces);
[[nodiscard]] BuildResult encode(std::span<const Cluster> clusters, std::span<const Page> pages,
                                 std::span<const Node> nodes, Box mesh_bounds, bool ccw_outward);

} // namespace nanite::detail
