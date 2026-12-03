#include "format.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <map>
#include <numeric>
#include <stdexcept>

namespace nanite::detail {
namespace {

float outward(double value) {
    if (value > std::numeric_limits<float>::max())
        throw std::overflow_error("Bounds exceed the float32 format");
    const auto f = static_cast<float>(value);
    return f < value ? std::nextafter(f, std::numeric_limits<float>::infinity()) : f;
}

std::pair<Position, Position> center_extent(Box box) {
    Position center{}, extent{};
    for (int i = 0; i != 3; ++i) {
        center[i] = std::midpoint(box.min[i], box.max[i]);
        extent[i] = outward(std::max(double(center[i]) - box.min[i], double(box.max[i]) - center[i]));
    }
    return {center, extent};
}

std::uint32_t compute_bvh_depth(std::span<const Node> nodes, std::uint32_t node_idx, std::uint32_t depth) {
    if (node_idx >= nodes.size()) return depth;
    std::uint32_t max_d = depth;
    for (const auto& s : nodes[node_idx]) {
        if (s.tag == internal_tag) {
            max_d = std::max(max_d, compute_bvh_depth(nodes, s.ref, depth + 1));
        }
    }
    return max_d;
}

struct Bytes {
    std::vector<std::uint8_t>& data;
    [[nodiscard]] std::uint32_t offset() const {
        if (data.size() > std::numeric_limits<std::uint32_t>::max())
            throw std::overflow_error("Payload exceeds uint32 address range");
        return static_cast<std::uint32_t>(data.size());
    }
    void word(std::uint32_t v) {
        if (offset() > std::numeric_limits<std::uint32_t>::max() - 4)
            throw std::overflow_error("Payload exceeds uint32 address range");
        for (unsigned i = 0; i != 4; ++i) data.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
    }
    void patch(std::size_t start, std::uint32_t v) {
        for (unsigned i = 0; i != 4; ++i) data.at(start + i) = static_cast<std::uint8_t>(v >> (8 * i));
    }
    void scalar(float v) { word(std::bit_cast<std::uint32_t>(v)); }
    void position(Position p) { for (float c : p) scalar(c); }
    void pair(std::uint16_t lo, std::uint16_t hi) { word(lo | (std::uint32_t(hi) << 16)); }
};

} // namespace

Box box_of(std::span<const Position> positions) {
    if (positions.empty()) throw std::logic_error("No vertices in bound");
    Box box{positions.front(), positions.front()};
    for (auto p : positions) for (int i = 0; i != 3; ++i) {
        box.min[i] = std::min(box.min[i], p[i]);
        box.max[i] = std::max(box.max[i], p[i]);
    }
    return box;
}

Sphere sphere_of(Box box) {
    const auto [center, extent] = center_extent(box);
    return {center, outward(std::hypot(double(extent[0]), double(extent[1]), double(extent[2])))};
}

std::uint16_t half(float value) {
    const auto bits = std::bit_cast<std::uint32_t>(value);
    const auto sign = (bits >> 16) & 0x8000;
    const auto exp = int((bits >> 23) & 255) - 127;
    const auto mantissa = bits & 0x7fffff;
    if (exp > 15) return static_cast<std::uint16_t>(sign | half_inf | (exp == 128 && mantissa != 0 ? 0x200 : 0));
    if (exp < -25) return static_cast<std::uint16_t>(sign);
    const unsigned shift = exp < -14 ? unsigned(-exp - 1) : 13;
    const auto significand = exp < -14 ? mantissa | 0x800000u : mantissa;
    const auto rounded = (significand + ((1u << (shift - 1)) - 1) + ((significand >> shift) & 1)) >> shift;
    return static_cast<std::uint16_t>(sign | ((exp < -14 ? 0u : unsigned(exp + 15) << 10) + rounded));
}

float half_value(std::uint16_t bits) {
    const auto e = (bits >> 10) & 31;
    const auto m = bits & 1023;
    auto f = e == 31 ? (m ? std::numeric_limits<float>::quiet_NaN() : std::numeric_limits<float>::infinity())
                     : std::ldexp(static_cast<float>(m + (e ? 1024 : 0)), e ? e - 25 : -24);
    return (bits & 0x8000) ? -f : f;
}

Cluster make_cluster(const Mesh& mesh, std::span<const std::uint32_t> faces) {
    if (faces.empty() || faces.size() > max_triangles) throw std::invalid_argument("Cluster triangle limit exceeded");
    Cluster cluster;
    std::map<std::uint32_t, std::uint32_t> local;
    double max_edge = 0;
    for (auto id : faces) {
        auto tri = mesh.triangles.at(id);
        for (auto& index : tri) {
            const auto [it, inserted] = local.try_emplace(index, static_cast<std::uint32_t>(local.size()));
            if (inserted) {
                if (local.size() > max_vertices) throw std::invalid_argument("Cluster vertex limit exceeded");
                cluster.mesh.positions.push_back(mesh.positions.at(index));
            }
            index = it->second;
        }
        for (int i = 0; i != 3; ++i) {
            const auto a = cluster.mesh.positions[tri[i]], b = cluster.mesh.positions[tri[(i + 1) % 3]];
            max_edge = std::max(max_edge, std::hypot(double(a[0]) - b[0], double(a[1]) - b[1], double(a[2]) - b[2]));
        }
        cluster.mesh.triangles.push_back(tri);
    }
    cluster.lod_bounds = sphere_of(box_of(cluster.mesh.positions));
    if (max_edge > 65504.0) throw std::overflow_error("Cluster edge length exceeds the FP16 format");
    cluster.edge_length = half(-static_cast<float>(max_edge)); // Negative for Mip 0.
    return cluster;
}

BuildResult encode(std::span<const Cluster> clusters, std::span<const Page> pages,
                   std::span<const Node> nodes, Box mesh_bounds, bool ccw_outward) {
    if (pages.empty() || pages.size() > max_pages || nodes.empty() ||
        nodes.size() > std::numeric_limits<std::uint32_t>::max() / 208)
        throw std::overflow_error("Page or hierarchy count exceeds format limits");

    BuildResult result;
    result.pages = static_cast<std::uint32_t>(pages.size());
    result.clusters = static_cast<std::uint32_t>(clusters.size());
    result.nodes = static_cast<std::uint32_t>(nodes.size());
    result.max_bvh_depth = compute_bvh_depth(nodes, 0, 0);
    result.ccw_outward = ccw_outward;

    Bytes out{result.bytes};

    // 1. 80-byte NaniteFileHeader (little-endian, 16-byte aligned)
    const std::uint32_t flags = ccw_outward ? file_flag_ccw_outward : 0u;
    const std::uint32_t bvh_offset = file_header_size;
    const std::uint32_t bvh_size_bytes = result.nodes * 208u;
    const std::uint32_t page_data_offset = bvh_offset + bvh_size_bytes;

    out.word(file_magic);          // 0
    out.word(file_version);        // 4
    out.word(flags);               // 8
    out.word(result.max_bvh_depth);// 12

    out.word(bvh_offset);          // 16
    out.word(bvh_size_bytes);      // 20
    out.word(page_data_offset);    // 24
    out.word(0u);                  // 28: pageDataSizeBytes (patched after writing section)

    out.word(result.nodes);        // 32
    out.word(result.pages);        // 36
    out.word(result.clusters);     // 40
    out.word(0u);                  // 44: reserved0

    out.position(mesh_bounds.min); // 48..59
    out.word(0u);                  // 60: reserved1
    out.position(mesh_bounds.max); // 64..75
    out.word(0u);                  // 76: reserved2 (total = 80 bytes)

    // 2. Section 1: BVH / Hierarchy Payload (nodeCount * 208 bytes, 16-byte aligned)
    for (const auto& node : nodes) {
        for (const auto& s : node) { out.position(s.lod_bounds.center); out.scalar(s.lod_bounds.radius); }
        for (const auto& s : node) { out.position(center_extent(s.bounds).first); out.pair(s.min_error, s.max_parent_error); }
        for (const auto& s : node) { out.position(center_extent(s.bounds).second); out.word(s.ref); }
        for (const auto& s : node) out.word(s.tag);
    }

    // 3. Section 2: Cluster Page Payload (page offsets relative to page_data_offset)
    const std::uint32_t page_sec_start = out.offset();
    out.word(result.pages);
    for (std::size_t i = 0; i < pages.size(); ++i) out.word(0u);
    for (std::size_t i = 0; i < pages.size(); ++i) {
        const auto& page = pages[i];
        if (page.empty() || page.size() > max_clusters_per_page) throw std::logic_error("Invalid page size");
        const auto page_at = out.offset();
        out.patch(page_sec_start + 4 + 4 * i, page_at - page_sec_start);
        out.word(static_cast<std::uint32_t>(page.size()));
        for (std::size_t j = 0; j < page.size(); ++j) out.word(0u);
        const auto base = out.offset();
        for (std::size_t j = 0; j < page.size(); ++j) {
            out.patch(page_at + 4 + 4 * j, out.offset() - base);
            if (page[j] >= clusters.size()) throw std::logic_error("Invalid cluster ID");
            const auto& c = clusters[page[j]];
            out.word(static_cast<std::uint32_t>(28 + 12 * c.mesh.positions.size()));
            out.word(static_cast<std::uint32_t>(3 * c.mesh.triangles.size()));
            out.position(c.lod_bounds.center);
            out.scalar(c.lod_bounds.radius);
            out.pair(c.lod_error, c.edge_length);
            for (auto p : c.mesh.positions) out.position(p);
            for (auto tri : c.mesh.triangles) for (auto index : tri) out.word(index);
        }
    }

    // Patch pageDataSizeBytes in header (offset 28)
    const std::uint32_t page_data_size = out.offset() - page_sec_start;
    out.patch(28, page_data_size);

    return result;
}

} // namespace nanite::detail
