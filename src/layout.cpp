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

using MipBuckets = std::array<Ids, max_mip + 1>;
constexpr auto fanout = std::tuple_size_v<Node>;

// Allocate a complete four-way tree with at most one partially filled node.
std::array<std::size_t, fanout> child_sizes(std::size_t count) {
    std::size_t top = fanout;
    while (top <= count / fanout) top *= fanout;
    const auto small = top / fanout;
    auto excess = count - top;
    std::array<std::size_t, fanout> sizes;
    for (auto it = sizes.rbegin(); it != sizes.rend(); ++it) {
        const auto added = std::min(excess, top - small);
        *it = small + added;
        excess -= added;
    }
    return sizes;
}

struct BvhItem {
    Box bounds;
    std::array<Id, fanout> children{};
    std::size_t count = 0;
};

class Hierarchy {
public:
    Hierarchy(std::span<const Slice> leaves, bool prune) : leaves_(leaves), prune_(prune) {
        items_.reserve(leaves.size());
        for (const auto& leaf : leaves) items_.push_back({leaf.bounds});
    }

    std::vector<Node> build(MipBuckets& buckets) {
        Ids entries;
        for (auto& bucket : buckets) {
            if (bucket.empty()) continue;
            const auto root = split(bucket, true);
            const auto& item = items_[root];
            if (item.count == 0 || item.count == fanout) {
                entries.push_back(root);
            } else {
                // A partially filled mip root does not need its own level.
                entries.insert(entries.end(), item.children.begin(), item.children.begin() + item.count);
            }
        }
        auto root = split(entries, false);
        if (items_[root].count == 0) root = branch(entries);
        emit(root); // Only reachable nodes are emitted, starting at index zero.
        return std::move(nodes_);
    }

private:
    Box bounds_of(std::span<const Id> ids) const {
        auto box = items_[ids.front()].bounds;
        for (auto id : ids.subspan(1)) box = unite(box, items_[id].bounds);
        return box;
    }

    double area(std::span<const Id> ids) const {
        const auto box = bounds_of(ids);
        const double x = double(box.max[0]) - box.min[0];
        const double y = double(box.max[1]) - box.min[1];
        const double z = double(box.max[2]) - box.min[2];
        return 2 * (x * y + x * z + y * z);
    }

    void sort_split(std::span<Id> ids, std::size_t first_size) const {
        const auto sort_axis = [&](unsigned axis) {
            std::sort(ids.begin(), ids.end(), [&](Id a, Id b) {
                const auto& aa = items_[a].bounds;
                const auto& bb = items_[b].bounds;
                const auto x = std::midpoint(aa.min[axis], aa.max[axis]);
                const auto y = std::midpoint(bb.min[axis], bb.max[axis]);
                return std::tie(x, a) < std::tie(y, b);
            });
        };
        unsigned best_axis = 0;
        double best_cost = 0;
        for (unsigned axis = 0; axis < 3; ++axis) {
            sort_axis(axis);
            const auto cost = area(ids.first(first_size)) + area(ids.subspan(first_size));
            if (axis == 0 || cost < best_cost) {
                best_axis = axis;
                best_cost = cost;
            }
        }
        if (best_axis != 2) sort_axis(best_axis);
    }

    Id branch(std::span<const Id> children) {
        BvhItem item{bounds_of(children)};
        item.count = children.size();
        std::copy(children.begin(), children.end(), item.children.begin());
        const auto id = static_cast<Id>(items_.size());
        items_.push_back(item);
        return id;
    }

    Id split(std::span<Id> ids, bool spatial_sort) {
        if (ids.size() == 1) return ids.front();
        if (ids.size() <= fanout) return branch(ids);
        const auto sizes = child_sizes(ids.size());
        if (spatial_sort) {
            // Two binary splits produce the four buckets with the precomputed sizes.
            const auto middle = sizes[0] + sizes[1];
            sort_split(ids, middle);
            sort_split(ids.first(middle), sizes[0]);
            sort_split(ids.subspan(middle), sizes[2]);
        }
        std::array<Id, fanout> children;
        std::size_t offset = 0;
        for (std::size_t i = 0; i < fanout; ++i) {
            children[i] = split(ids.subspan(offset, sizes[i]), spatial_sort);
            offset += sizes[i];
        }
        return branch(children);
    }

    Id emit(Id item_id) {
        if (nodes_.size() == max_bvh_nodes)
            throw std::overflow_error("BVH exceeds renderer queue capacity for one instance");
        const auto id = static_cast<Id>(nodes_.size());
        nodes_.emplace_back();
        const auto& item = items_[item_id];
        for (std::size_t slot = 0; slot < item.count; ++slot) {
            const auto child = item.children[slot];
            if (items_[child].count == 0) {
                nodes_[id][slot] = leaves_[child];
            } else {
                const auto ref = emit(child);
                nodes_[id][slot] = internal(std::span(nodes_[ref]).first(items_[child].count),
                                            items_[child].bounds, ref, prune_);
            }
        }
        return id;
    }

    std::span<const Slice> leaves_;
    bool prune_;
    std::vector<BvhItem> items_;
    std::vector<Node> nodes_;
};

} // namespace

BuildResult layout(std::span<const Cluster> clusters, std::span<const Group> groups,
                   bool prune, Box mesh_bounds, bool ccw_outward) {
    if (clusters.size() > max_candidate_clusters)
        throw std::overflow_error("Cluster count exceeds renderer candidate capacity for one instance");
    std::vector<Page> pages(1);
    std::vector<Slice> leaves;
    MipBuckets buckets;
    std::vector<bool> packed(clusters.size());
    std::uint32_t used = 4;
    for (const auto& group : groups) {
        if (group.mip > max_mip || group.clusters.empty()) throw std::logic_error("Invalid group for serialization");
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
                buckets[group.mip].push_back(static_cast<Id>(leaves.size()));
                leaves.push_back({group.lod_bounds, bounds, group.min_error, group.max_parent_error, address, group.mip << 9});
                part = &leaves.back();
            }
            part->bounds = unite(part->bounds, bounds);
            ++part->tag;
            used += size;
            pages.back().push_back(id);
        }
    }
    if (leaves.empty() || std::find(packed.begin(), packed.end(), false) != packed.end())
        throw std::logic_error("Hierarchy does not cover all clusters");
    const auto nodes = Hierarchy(leaves, prune).build(buckets);
    return encode(clusters, pages, nodes, mesh_bounds, ccw_outward);
}

} // namespace nanite::detail
