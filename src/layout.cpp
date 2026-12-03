#include "layout.hpp"

#include <algorithm>
#include <numeric>
#include <stdexcept>
#include <tuple>

namespace nanite::detail {

Box unite(Box a, Box b) {
    for (unsigned i = 0; i < 3; ++i) {
        a.min[i] = std::min(a.min[i], b.min[i]);
        a.max[i] = std::max(a.max[i], b.max[i]);
    }
    return a;
}

namespace {

constexpr std::uint32_t page_budget = 64 * 1024;
constexpr std::size_t max_bvh_nodes = 65536; // Tutorial per-frame queue size, one instance.
constexpr std::size_t max_candidate_clusters = 262144;

Box bounds_of(std::span<const Slice> slices) {
    auto box = slices.front().bounds;
    for (const auto& slice : slices.subspan(1)) box = unite(box, slice.bounds);
    return box;
}

Slice internal(std::span<const Slice> children, Box box, Id ref, bool prune) {
    Slice out{sphere_of(box), box, half_minus_one, half_inf, ref, internal_tag};
    if (!prune) return out;
    const auto& sphere = children.front().lod_bounds;
    std::uint16_t max_error = 0;
    for (const auto& child : children) {
        if (child.max_parent_error == half_inf || child.lod_bounds.center != sphere.center ||
            child.lod_bounds.radius != sphere.radius) return out;
        max_error = std::max(max_error, child.max_parent_error);
    }
    // Exact same operand as every descendant. No monotonicity assumption about sphere projection.
    out.lod_bounds = sphere;
    out.max_parent_error = max_error;
    return out;
}

Id make_node(std::span<Slice> slices, std::vector<Node>& nodes, bool prune, Id id = internal_tag) {
    if (id == internal_tag) {
        if (nodes.size() == max_bvh_nodes) throw std::overflow_error("BVH exceeds renderer queue capacity for one instance");
        id = static_cast<Id>(nodes.size());
        nodes.emplace_back();
    }
    if (slices.size() <= 4) {
        std::copy(slices.begin(), slices.end(), nodes[id].begin());
        return id;
    }
    auto bounds = bounds_of(slices);
    unsigned axis = 0;
    for (unsigned i = 1; i < 3; ++i)
        if (double(bounds.max[i]) - bounds.min[i] > double(bounds.max[axis]) - bounds.min[axis]) axis = i;
    std::sort(slices.begin(), slices.end(), [&](const Slice& a, const Slice& b) {
        const auto x = std::midpoint(a.bounds.min[axis], a.bounds.max[axis]);
        const auto y = std::midpoint(b.bounds.min[axis], b.bounds.max[axis]);
        return std::tie(x, a.ref) < std::tie(y, b.ref);
    });
    for (unsigned slot = 0; slot < 4; ++slot) {
        const auto first = slices.size() * slot / 4;
        auto child = slices.subspan(first, slices.size() * (slot + 1) / 4 - first);
        if (child.size() == 1) {
            nodes[id][slot] = child.front();
        } else {
            const auto box = bounds_of(child);
            const auto ref = make_node(child, nodes, prune);
            nodes[id][slot] = internal(child, box, ref, prune);
        }
    }
    return id;
}

} // namespace

BuildResult layout(std::span<const Cluster> clusters, std::span<const Group> groups,
                   bool prune, Box mesh_bounds, bool ccw_outward) {
    if (clusters.size() > max_candidate_clusters)
        throw std::overflow_error("Cluster count exceeds renderer candidate capacity for one instance");
    std::vector<Page> pages(1);
    std::vector<Slice> leaves;
    std::vector<bool> packed(clusters.size());
    std::uint32_t used = 4;
    std::vector<Node> nodes(1);
    for (const auto& group : groups) {
        if (group.mip > max_mip || group.clusters.empty()) throw std::logic_error("Invalid group for serialization");
        const auto first_leaf = leaves.size();
        Slice* part = nullptr;
        for (auto id : group.clusters) {
            if (id >= clusters.size() || packed[id]) throw std::logic_error("Invalid or repeated group member");
            packed[id] = true;
            const auto& mesh = clusters[id].mesh;
            const auto size = static_cast<Id>(4 + 28 + 12 * mesh.positions.size() + 12 * mesh.triangles.size());
            if (pages.back().size() == max_clusters_per_page || used + size > page_budget) {
                if (pages.size() == max_pages) throw std::overflow_error("Page count exceeds format");
                pages.emplace_back();
                used = 4;
                part = nullptr;
            }
            const auto bounds = box_of(mesh.positions);
            if (!part) {
                const auto address = static_cast<Id>(((pages.size() - 1) << 8) | pages.back().size());
                leaves.push_back({group.lod_bounds, bounds, group.min_error, group.max_parent_error, address, group.mip << 9});
                part = &leaves.back();
            }
            part->bounds = unite(part->bounds, bounds);
            ++part->tag;
            used += size;
            pages.back().push_back(id);
        }
        // Only group the page fragments of a finite transition; they have identical
        // LOD operands by construction. Leave terminal/Mip0-only partitions spatially sorted.
        if (prune && group.max_parent_error != half_inf && leaves.size() - first_leaf > 1) {
            auto parts = std::span(leaves).subspan(first_leaf);
            const auto box = bounds_of(parts);
            const auto ref = make_node(parts, nodes, true);
            const auto slice = internal(parts, box, ref, true);
            leaves.resize(first_leaf);
            leaves.push_back(slice);
        }
    }
    if (leaves.empty() || std::find(packed.begin(), packed.end(), false) != packed.end())
        throw std::logic_error("Hierarchy does not cover all clusters");
    make_node(leaves, nodes, prune, 0);
    return encode(clusters, pages, nodes, mesh_bounds, ccw_outward);
}

} // namespace nanite::detail
