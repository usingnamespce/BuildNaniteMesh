#include "nanite/build.hpp"
#include "dag.hpp"

#include <cmath>
#include <limits>
#include <numeric>
#include <stdexcept>
#include <string>

namespace nanite {
namespace {

void validate(const Mesh& mesh) {
    if (mesh.triangles.empty()) throw std::invalid_argument("Mesh contains no triangles");
    if (mesh.positions.size() > std::numeric_limits<std::uint32_t>::max() ||
        mesh.triangles.size() > std::numeric_limits<std::uint32_t>::max())
        throw std::overflow_error("Input exceeds uint32 mesh limits");
    for (auto p : mesh.positions) for (float c : p)
        if (!std::isfinite(c)) throw std::invalid_argument("Non-finite vertex position");
    for (std::size_t i = 0; i < mesh.triangles.size(); ++i) {
        auto tri = mesh.triangles[i];
        for (auto v : tri) if (v >= mesh.positions.size()) throw std::invalid_argument("Invalid triangle index");
        auto a = mesh.positions[tri[0]], b = mesh.positions[tri[1]], c = mesh.positions[tri[2]];
        const std::array u{double(b[0]) - a[0], double(b[1]) - a[1], double(b[2]) - a[2]};
        const std::array v{double(c[0]) - a[0], double(c[1]) - a[1], double(c[2]) - a[2]};
        if (u[1]*v[2] == u[2]*v[1] && u[2]*v[0] == u[0]*v[2] && u[0]*v[1] == u[1]*v[0])
            throw std::invalid_argument("Degenerate triangle " + std::to_string(i + 1));
    }
}

} // namespace

BuildResult build(const Mesh& mesh, BuildSettings settings) {
    using namespace detail;
    validate(mesh);
    auto clusters = cluster_mesh(mesh, settings.locality_links);
    if (!settings.mip0_only) {
        auto dag = build_dag(std::move(clusters), settings.locality_links);
        std::vector<Group> groups;
        for (auto& reduction : dag.reductions) groups.push_back(std::move(reduction.inputs));
        return layout(dag.clusters, groups, settings.bvh_lod_prune);
    }
    std::vector<Group> groups;
    for (Id i = 0; i < clusters.size();) {
        Group group;
        auto bounds = box_of(clusters[i].mesh.positions);
        const auto end = std::min<std::size_t>(clusters.size(), i + 32);
        for (; i < end; ++i) {
            group.clusters.push_back(i);
            bounds = unite(bounds, box_of(clusters[i].mesh.positions));
        }
        group.lod_bounds = sphere_of(bounds);
        groups.push_back(std::move(group));
    }
    return layout(clusters, groups, false);
}

} // namespace nanite
