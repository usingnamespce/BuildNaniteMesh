#include "partition.hpp"

#ifdef NANITE_HAS_METIS
#include <metis.h>
#endif

#include <algorithm>
#include <limits>
#include <numeric>
#include <set>
#include <stdexcept>
#include <string>
#include <tuple>

namespace nanite::detail {

Ids geometric_ids(std::span<const Position> positions) {
    std::map<Position, Id> ids;
    Ids result;
    result.reserve(positions.size());
    for (auto p : positions) result.push_back(ids.try_emplace(p, static_cast<Id>(ids.size())).first->second);
    return result;
}

void join(Graph& graph, Id a, Id b, int cost) {
    if (a == b) return;
    constexpr int safe_max = 1 << 20;
    auto& ab = graph[a][b];
    ab = std::min(safe_max, ab + cost);
    graph[b][a] = ab;
}

void add_locality(Graph& graph, std::span<const Position> centers) {
    if (centers.size() < 2) return;
    Ids order(centers.size());
    std::iota(order.begin(), order.end(), 0u);
    const auto box = box_of(centers);
    const auto morton = [&](Position p) {
        std::uint32_t code = 0;
        for (unsigned axis = 0; axis < 3; ++axis) {
            const double range = double(box.max[axis]) - box.min[axis];
            const auto q = range == 0 ? 0u : static_cast<unsigned>(1023 * (double(p[axis]) - box.min[axis]) / range);
            for (unsigned bit = 0; bit < 10; ++bit) code |= ((q >> bit) & 1u) << (3 * bit + axis);
        }
        return code;
    };
    std::vector<std::uint32_t> codes;
    for (auto p : centers) codes.push_back(morton(p));
    std::sort(order.begin(), order.end(), [&](Id a, Id b) { return std::tie(codes[a], a) < std::tie(codes[b], b); });
    for (std::size_t i = 1; i < order.size(); ++i)
        if (!graph[order[i-1]].contains(order[i])) join(graph, order[i-1], order[i], 1);
}

namespace {

class Partitioner {
public:
    Partitioner(const Graph& graph, unsigned target, unsigned cap, std::span<const Triangle> tris)
        : graph_(graph), target_(target), cap_(cap), tris_(tris), local_(graph.size(), -1) {}

    std::vector<Ids> run() {
        Ids ids(graph_.size());
        std::iota(ids.begin(), ids.end(), 0u);
        if (!ids.empty()) split(std::move(ids), 0);
        return std::move(parts_);
    }

private:
    bool fits(const Ids& ids) const {
        if (ids.size() > cap_) return false;
        if (tris_.empty() || ids.size() * 3 <= max_vertices) return true;
        std::set<Id> verts;
        for (auto id : ids) for (auto v : tris_[id]) verts.insert(v);
        return verts.size() <= max_vertices;
    }

    void split(Ids ids, unsigned depth) {
        if (fits(ids)) {
            parts_.push_back(std::move(ids));
            return;
        }
        Ids a, b;
#ifdef NANITE_HAS_METIS
        for (int i = 0; i < static_cast<int>(ids.size()); ++i) local_[ids[i]] = i;
        std::vector<idx_t> offsets{0}, neighbors, weights;
        for (auto id : ids) {
            for (auto [other, cost] : graph_[id]) if (local_[other] >= 0) {
                if (neighbors.size() == std::numeric_limits<idx_t>::max()) throw std::overflow_error("METIS edge count overflow");
                neighbors.push_back(local_[other]);
                weights.push_back(cost);
            }
            offsets.push_back(static_cast<idx_t>(neighbors.size()));
        }
        for (auto id : ids) local_[id] = -1;
        if (!neighbors.empty() && depth < 48) {
            idx_t vertices = static_cast<idx_t>(ids.size()), ncon = 1, nparts = 2, edge_cut = 0;
            idx_t opts[METIS_NOPTIONS];
            METIS_SetDefaultOptions(opts);
            opts[METIS_OPTION_SEED] = 42;
            const auto target_parts = std::max<std::size_t>(2, (ids.size() + target_ / 2) / target_);
            opts[METIS_OPTION_UFACTOR] = target_parts >= 128 || cap_ / target_ > 1 ? 200 : 1;
            const auto fraction = static_cast<real_t>(target_parts / 2) / static_cast<real_t>(target_parts);
            real_t balance[2]{fraction, 1.0f - fraction};
            std::vector<idx_t> partitions(ids.size());
            const auto status = METIS_PartGraphRecursive(&vertices, &ncon, offsets.data(), neighbors.data(),
                nullptr, nullptr, weights.data(), &nparts, balance, nullptr, opts, &edge_cut, partitions.data());
            if (status != METIS_OK) throw std::runtime_error("METIS recursive bisection failed (" + std::to_string(status) + ")");
            for (std::size_t i = 0; i < ids.size(); ++i) (partitions[i] == 0 ? a : b).push_back(ids[i]);
        }
#else
        throw std::runtime_error("Multiple clusters require configuring CMake with NANITE_ENABLE_METIS=ON");
#endif
        // An edgeless graph or a pathological empty bisection still makes progress deterministically.
        if (a.empty() || b.empty()) {
            const auto middle = ids.begin() + ids.size() / 2;
            a.assign(ids.begin(), middle);
            b.assign(middle, ids.end());
        }
        split(std::move(a), depth + 1);
        split(std::move(b), depth + 1);
    }

    const Graph& graph_;
    unsigned target_, cap_;
    std::span<const Triangle> tris_;
    std::vector<int> local_;
    std::vector<Ids> parts_;
};

} // namespace

std::vector<Ids> partition(const Graph& graph, unsigned target_min, unsigned cap, std::span<const Triangle> tris) {
    if (graph.size() > std::numeric_limits<int>::max()) throw std::overflow_error("METIS node count overflow");
    return Partitioner(graph, (target_min + cap) / 2, cap, tris).run();
}

std::vector<Cluster> cluster_mesh(const Mesh& mesh, bool locality_links) {
    const auto ids = geometric_ids(mesh.positions);
    Graph graph(mesh.triangles.size());
    std::map<Edge, Ids> directed;
    std::vector<Position> centers;
    centers.reserve(mesh.triangles.size());
    for (Id i = 0; i < mesh.triangles.size(); ++i) {
        auto t = mesh.triangles[i];
        Position center{};
        for (unsigned e = 0; e < 3; ++e) {
            const Edge edge{ids[t[e]], ids[t[(e + 1) % 3]]};
            const auto other = directed.find({edge[1], edge[0]});
            if (other != directed.end()) for (auto j : other->second) join(graph, i, j, 260);
            directed[edge].push_back(i);
            center[e] = static_cast<float>((double(mesh.positions[t[0]][e]) + mesh.positions[t[1]][e] + mesh.positions[t[2]][e]) / 3);
        }
        centers.push_back(center);
    }
    if (locality_links) add_locality(graph, centers);
    auto ranges = partition(graph, max_triangles - 4, max_triangles, mesh.triangles);
    std::vector<Cluster> result;
    result.reserve(ranges.size());
    for (const auto& faces : ranges) result.push_back(make_cluster(mesh, faces));
    return result;
}

} // namespace nanite::detail
