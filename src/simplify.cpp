#include "simplify.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <queue>
#include <set>
#include <tuple>

namespace nanite::detail {
namespace {

using Vec = std::array<double, 3>;
using Quadric = std::array<double, 10>; // Upper triangular homogeneous 4x4 matrix.

Vec diff(Position a, Position b) { return {double(a[0]) - b[0], double(a[1]) - b[1], double(a[2]) - b[2]}; }
double dot(Vec a, Vec b) { return a[0]*b[0] + a[1]*b[1] + a[2]*b[2]; }
Vec cross(Vec a, Vec b) { return {a[1]*b[2]-a[2]*b[1], a[2]*b[0]-a[0]*b[2], a[0]*b[1]-a[1]*b[0]}; }
Vec normal(Position a, Position b, Position c) { return cross(diff(b, a), diff(c, a)); }
double length(Vec a) { return std::hypot(a[0], a[1], a[2]); }

Quadric plane(Position a, Position b, Position c) {
    auto n = normal(a, b, c);
    const auto size = length(n);
    if (!(size > 0)) return {};
    for (auto& x : n) x /= size;
    const std::array p{n[0], n[1], n[2], -(n[0]*a[0] + n[1]*a[1] + n[2]*a[2])};
    Quadric q{};
    int k = 0;
    for (int i = 0; i < 4; ++i) for (int j = i; j < 4; ++j) q[k++] = p[i] * p[j];
    return q;
}

Quadric add(Quadric a, const Quadric& b) {
    for (int i = 0; i < 10; ++i) a[i] += b[i];
    return a;
}

double cost(const Quadric& q, Position p) {
    const std::array x{double(p[0]), double(p[1]), double(p[2]), 1.0};
    double result = 0;
    int k = 0;
    for (int i = 0; i < 4; ++i) for (int j = i; j < 4; ++j) result += (i == j ? 1 : 2) * q[k++] * x[i] * x[j];
    return std::max(0.0, result);
}

bool optimum(const Quadric& q, Position& p) {
    double a[3][4] = {{q[0], q[1], q[2], -q[3]}, {q[1], q[4], q[5], -q[6]}, {q[2], q[5], q[7], -q[8]}};
    const auto epsilon = 1e-10 * std::max({q[0], q[4], q[7]});
    for (int i = 0; i < 3; ++i) {
        int best = i;
        for (int j = i + 1; j < 3; ++j) if (std::abs(a[j][i]) > std::abs(a[best][i])) best = j;
        if (std::abs(a[best][i]) <= epsilon) return false;
        for (int k = 0; k < 4; ++k) std::swap(a[i][k], a[best][k]);
        const auto divisor = a[i][i];
        for (int k = i; k < 4; ++k) a[i][k] /= divisor;
        for (int j = 0; j < 3; ++j) if (j != i) {
            const auto m = a[j][i];
            for (int k = i; k < 4; ++k) a[j][k] -= m * a[i][k];
        }
    }
    for (int i = 0; i < 3; ++i) {
        if (!std::isfinite(a[i][3]) || std::abs(a[i][3]) > std::numeric_limits<float>::max()) return false;
        p[i] = static_cast<float>(a[i][3]);
    }
    return true;
}

Edge undirected(Id a, Id b) { return {std::min(a,b), std::max(a,b)}; }

struct Vertex {
    Position pos{};
    Quadric q{};
    std::set<Id> faces;
    double travel = 0;
    unsigned version = 0;
    bool locked = false;
};

struct Face { Triangle v; bool live = true; };

struct Candidate {
    Id a, b;
    unsigned va, vb;
    Position pos;
    double error, travel;
};

struct LowestCost {
    bool operator()(const Candidate& a, const Candidate& b) const {
        return std::tie(a.error, a.travel, a.a, a.b) > std::tie(b.error, b.travel, b.a, b.b);
    }
};

class Reducer {
public:
    Reducer(const Mesh& mesh, const Edges& frozen) : vertices_(mesh.positions.size()), face_count_(mesh.triangles.size()) {
        for (Id i = 0; i < mesh.positions.size(); ++i) vertices_[i].pos = mesh.positions[i];
        std::map<Edge, std::pair<unsigned, int>> counts;
        for (const auto& t : mesh.triangles) {
            const auto q = plane(vertices_[t[0]].pos, vertices_[t[1]].pos, vertices_[t[2]].pos);
            const auto f = static_cast<Id>(faces_.size());
            faces_.push_back({t});
            for (unsigned i = 0; i < 3; ++i) {
                auto& vert = vertices_[t[i]];
                vert.faces.insert(f);
                vert.q = add(vert.q, q);
                auto& [count, orientation] = counts[undirected(t[i], t[(i+1)%3])];
                ++count;
                orientation += t[i] < t[(i+1)%3] ? 1 : -1;
            }
        }
        for (const auto& [edge, data] : counts)
            if (data.first != 2 || data.second != 0) lock(edge);
        for (const auto& [edge, _] : frozen) lock(edge);
        for (const auto& [edge, _] : counts) enqueue(edge);
    }

    Simplified run(std::size_t target, const Edges& frozen, const Mesh& original) {
        while (face_count_ > target && !pending_.empty()) {
            const auto step = pending_.top();
            pending_.pop();
            if (vertices_[step.a].version != step.va || vertices_[step.b].version != step.vb) continue;
            if (valid(step)) collapse(step);
        }
        if (face_count_ == original.triangles.size()) return {original, 0};
        Edges seen;
        for (const auto& [edge, count] : frozen) if (edge[0] == edge[1]) seen[edge] = count;
        for (const auto& face : faces_) if (face.live)
            for (unsigned i = 0; i < 3; ++i) {
                const Edge edge{face.v[i], face.v[(i + 1) % 3]};
                if (frozen.contains(edge)) ++seen[edge];
            }
        if (frozen != seen) return {original, 0};
        Simplified result;
        result.movement = movement_;
        Ids remap(vertices_.size(), std::numeric_limits<Id>::max());
        for (const auto& face : faces_) if (face.live) {
            auto t = face.v;
            for (auto& v : t) {
                auto& out = remap[v];
                if (out == std::numeric_limits<Id>::max()) {
                    out = static_cast<Id>(result.mesh.positions.size());
                    result.mesh.positions.push_back(vertices_[v].pos);
                }
                v = out;
            }
            result.mesh.triangles.push_back(t);
        }
        return result;
    }

private:
    void lock(Edge edge) { vertices_[edge[0]].locked = vertices_[edge[1]].locked = true; }

    std::set<Id> neighbors(Id v) const {
        std::set<Id> result;
        for (auto face : vertices_[v].faces) for (auto other : faces_[face].v) if (other != v) result.insert(other);
        return result;
    }

    void enqueue(Edge edge) {
        const auto [a, b] = edge;
        const auto& u = vertices_[a];
        const auto& v = vertices_[b];
        if ((u.locked && v.locked) || u.faces.empty() || v.faces.empty()) return;
        const auto q = add(u.q, v.q);
        const auto travel = [&](Position p) { return std::max(u.travel + length(diff(p,u.pos)), v.travel + length(diff(p,v.pos))); };
        Candidate c{a, b, u.version, v.version, {}, std::numeric_limits<double>::infinity(), 0};
        const auto consider = [&](Position p) {
            const auto error = cost(q, p);
            const auto movement = travel(p);
            if (std::tie(error, movement) < std::tie(c.error, c.travel)) {
                c.error = error;
                c.travel = movement;
                c.pos = p;
            }
        };
        if (!v.locked) consider(u.pos);
        if (!u.locked) consider(v.pos);
        if (!u.locked && !v.locked) {
            Position middle{}, best{};
            for (int i = 0; i < 3; ++i) middle[i] = static_cast<float>((double(u.pos[i]) + v.pos[i]) / 2);
            consider(middle);
            if (optimum(q, best) && length(diff(best, middle)) <= length(diff(u.pos, v.pos))) consider(best);
        }
        if (std::isfinite(c.error)) pending_.push(c);
    }

    bool valid(const Candidate& c) const {
        const auto a = c.a, b = c.b;
        const auto& va = vertices_[a];
        const auto& vb = vertices_[b];
        const auto nb = neighbors(b), na = neighbors(a);
        if (!nb.contains(a)) return false;
        std::set<Id> common, opposite, incident = va.faces;
        incident.insert(vb.faces.begin(), vb.faces.end());
        for (auto i : na) if (nb.contains(i)) common.insert(i);
        unsigned shared = 0;
        std::set<Triangle> changed;
        for (auto f : incident) {
            auto t = faces_[f].v;
            if (va.faces.contains(f) && vb.faces.contains(f)) {
                ++shared;
                for (auto v : t) if (v != a && v != b) opposite.insert(v);
                continue;
            }
            std::array<Position, 3> old{}, next{};
            for (unsigned i = 0; i < 3; ++i) {
                old[i] = vertices_[t[i]].pos;
                next[i] = t[i] == a || t[i] == b ? c.pos : old[i];
                if (t[i] == b) t[i] = a;
            }
            const auto n = normal(old[0], old[1], old[2]), nn = normal(next[0],next[1],next[2]);
            if (length(nn) <= 1e-6 * length(n) || dot(n, nn) <= 0.05 * length(n) * length(nn)) return false;
            std::sort(t.begin(), t.end());
            if (!changed.insert(t).second) return false;
        }
        return shared == 2 && common == opposite && shared < incident.size();
    }

    void collapse(const Candidate& c) {
        Id a = c.a, b = c.b;
        if (vertices_[b].locked) std::swap(a,b);
        auto& keep = vertices_[a];
        auto& drop = vertices_[b];
        auto touched = neighbors(a);
        const auto other = neighbors(b);
        touched.insert(other.begin(),other.end());
        touched.insert(a);
        touched.insert(b);
        const auto changed = drop.faces;
        for (auto f : changed) {
            auto& face = faces_[f];
            if (keep.faces.contains(f)) {
                face.live = false;
                for (auto v : face.v) vertices_[v].faces.erase(f);
                --face_count_;
            } else {
                for (auto& v : face.v) if (v == b) v = a;
                keep.faces.insert(f);
                drop.faces.erase(f);
            }
        }
        keep.pos = c.pos;
        keep.q = add(keep.q, drop.q);
        keep.travel = c.travel;
        movement_ = std::max(movement_, c.travel);
        std::set<Edge> edges;
        for (auto v : touched) {
            ++vertices_[v].version;
            for (auto n : neighbors(v)) edges.insert(undirected(v,n));
        }
        for (const auto& edge : edges) enqueue(edge);
    }

    std::vector<Vertex> vertices_;
    std::vector<Face> faces_;
    std::priority_queue<Candidate, std::vector<Candidate>, LowestCost> pending_;
    std::size_t face_count_;
    double movement_ = 0;
};

} // namespace

Simplified simplify(const Mesh& mesh, const Edges& frozen, std::size_t target_faces) {
    return Reducer(mesh, frozen).run(target_faces, frozen, mesh);
}

} // namespace nanite::detail
