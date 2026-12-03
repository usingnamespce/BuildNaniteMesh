#include "dag.hpp"
#include "simplify.hpp"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <set>

namespace nanite::detail {
namespace {

using Segment = std::array<Position, 2>;

Segment undirected(Position a, Position b) { return a < b ? Segment{a,b} : Segment{b,a}; }

void for_edges(const Mesh& mesh, const auto& f) {
    for (auto t : mesh.triangles) for (unsigned i = 0; i < 3; ++i)
        f(mesh.positions[t[i]], mesh.positions[t[(i + 1) % 3]]);
}

// Merge the spheres without replacing them by their bounding cubes at every level.
Sphere enclose(Sphere a, Sphere b) {
    const auto d = [](Position u, Position v) {
        return std::hypot(double(u[0]) - v[0], double(u[1]) - v[1], double(u[2]) - v[2]);
    };
    const auto distance = d(a.center, b.center);
    if (distance + b.radius <= a.radius) return a;
    if (distance + a.radius <= b.radius) return b;
    Sphere s{};
    const auto r = (distance + a.radius + b.radius) / 2;
    for (unsigned i = 0; i < 3; ++i)
        s.center[i] = static_cast<float>(a.center[i] + (double(b.center[i]) - a.center[i]) * ((r-a.radius)/distance));
    const auto radius = std::max(d(s.center,a.center) + a.radius, d(s.center,b.center) + b.radius);
    s.radius = static_cast<float>(radius);
    if (s.radius < radius) s.radius = std::nextafter(s.radius, INFINITY);
    return s;
}

std::uint16_t error_bits(double value) {
    if (!std::isfinite(value) || value > 65504.0) return half_inf;
    auto code = std::max<std::uint16_t>(1, half(static_cast<float>(value)));
    if (half_value(code) < value) ++code;
    return code;
}

struct Ownership {
    // Segment coverage of the active frontier. Repeated directed/nonmanifold edges are retained as locks.
    std::map<Segment, std::set<Id>> owners;
    std::map<Position, std::set<Id>> vertex_owners;
};

std::vector<Ids> groups_for(const std::vector<Cluster>& clusters, const Ids& level, bool locality_links) {
    if (level.size() <= 32) return {level};
    Graph graph(level.size());
    std::map<Segment, std::map<Id,int>> oriented;
    std::vector<Position> centers;
    for (Id i = 0; i < level.size(); ++i) {
        const auto& cluster = clusters[level[i]];
        const auto box = box_of(cluster.mesh.positions);
        Position center{};
        for (unsigned k = 0; k < 3; ++k) center[k] = std::midpoint(box.min[k], box.max[k]);
        centers.push_back(center);
        for_edges(cluster.mesh, [&](Position a, Position b) { ++oriented[{a,b}][i]; });
    }
    for (const auto& [edge, front] : oriented) if (edge[0] < edge[1]) {
        const auto back = oriented.find({edge[1], edge[0]});
        if (back != oriented.end()) for (auto [a, count] : front) for (auto [b, other] : back->second)
            join(graph, a, b, 16 * std::min(count,other) + 4);
    }
    if (locality_links) add_locality(graph, centers);
    auto result = partition(graph, 8, 32);
    for (auto& group : result) for (auto& i : group) i = level[i];
    return result;
}

Ownership ownership(const std::vector<Cluster>& clusters, const std::vector<Ids>& groups, const Ids& terminals) {
    Ownership result;
    const auto add = [&](Id g, Id id) {
        const auto& mesh = clusters[id].mesh;
        for_edges(mesh, [&](Position a, Position b) { result.owners[undirected(a,b)].insert(g); });
        for (auto p : mesh.positions) result.vertex_owners[p].insert(g);
    };
    for (Id g = 0; g < groups.size(); ++g) for (auto id : groups[g]) add(g,id);
    for (auto id : terminals) add(static_cast<Id>(groups.size()), id);
    return result;
}

std::pair<Mesh, Edges> weld(const std::vector<Cluster>& clusters, const Ids& ids, const Ownership& ownership) {
    Mesh merged;
    Edges frozen;
    std::map<Position, Id> vertices;
    for (auto id : ids) {
        const auto& mesh = clusters[id].mesh;
        Ids mapping;
        for (auto pos : mesh.positions) {
            const auto [it, added] = vertices.try_emplace(pos, static_cast<Id>(vertices.size()));
            if (added) merged.positions.push_back(pos);
            mapping.push_back(it->second);
        }
        for (auto tri : mesh.triangles) {
            for (auto& i : tri) i = mapping[i];
            for (unsigned k = 0; k < 3; ++k) {
                const auto a = tri[k], b = tri[(k+1)%3];
                const auto p = merged.positions[a], q = merged.positions[b];
                if (ownership.owners.at(undirected(p,q)).size() > 1) ++frozen[{a,b}];
            }
            merged.triangles.push_back(tri);
        }
    }
    // Point contacts across groups are also frozen; {v,v} denotes a vertex-only lock.
    for (const auto& [p,v] : vertices) if (ownership.vertex_owners.at(p).size() > 1) frozen[{v,v}] = 0;
    return {std::move(merged), std::move(frozen)};
}

} // namespace

Dag build_dag(std::vector<Cluster> clusters, bool locality_links) {
    Dag dag{std::move(clusters), {}};
    Ids level(dag.clusters.size());
    std::iota(level.begin(), level.end(), 0u);
    Ids terminals;
    for (Id mip = 0; !level.empty(); ++mip) {
        auto groups = groups_for(dag.clusters, level, locality_links);
        const auto owners = ownership(dag.clusters, groups, terminals);
        Ids next;
        for (auto& ids : groups) {
            Reduction reduce;
            auto& group = reduce.inputs;
            group.clusters = std::move(ids);
            group.mip = mip;
            group.min_error = mip == 0 ? half_minus_one : half_inf;
            group.lod_bounds = dag.clusters[group.clusters.front()].lod_bounds;
            double child_error = 0;
            for (auto id : group.clusters) {
                const auto& c = dag.clusters[id];
                group.lod_bounds = enclose(group.lod_bounds, c.lod_bounds);
                if (mip != 0) group.min_error = std::min(group.min_error, c.lod_error);
                child_error = std::max(child_error, double(half_value(c.lod_error)));
            }
            if (mip < max_mip && group.clusters.size() > 1) {
                const auto [merged, frozen] = weld(dag.clusters, group.clusters, owners);
                auto simplified = simplify(merged, frozen, std::max<std::size_t>(1, merged.triangles.size()/2));
                if (simplified.mesh.triangles.size() < merged.triangles.size()) {
                    const auto error = error_bits(child_error + simplified.movement);
                    if (error != half_inf) {
                        auto parents = cluster_mesh(simplified.mesh, locality_links);
                        if (parents.size() <= group.clusters.size()) {
                            group.max_parent_error = error;
                            for (const auto& p : parents) group.lod_bounds = enclose(group.lod_bounds, p.lod_bounds);
                            for (auto& p : parents) {
                                p.lod_bounds = group.lod_bounds;
                                p.lod_error = error;
                                p.edge_length &= 0x7fff;
                                const auto new_id = static_cast<Id>(dag.clusters.size());
                                next.push_back(new_id);
                                reduce.parents.push_back(new_id);
                                dag.clusters.push_back(std::move(p));
                            }
                        }
                    }
                }
            }
            if (reduce.parents.empty()) terminals.insert(terminals.end(), group.clusters.begin(), group.clusters.end());
            dag.reductions.push_back(std::move(reduce));
        }
        level = std::move(next);
    }
    return dag;
}

} // namespace nanite::detail
