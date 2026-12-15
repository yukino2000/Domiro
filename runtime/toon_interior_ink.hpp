#pragma once

#include "scene.hpp"

#include <functional>
#include <string_view>
#include <tuple>
#include <unordered_map>

namespace domiro::interior_ink {

using InkVertex = std::array<float, 4>;
using Double3 = std::array<double, 3>;

struct Edge {
    Vec3 a, b;
    static auto coordinates(const Vec3& p) { return std::tie(p.x, p.y, p.z); }
    bool operator==(const Edge& o) const { return coordinates(a) == coordinates(o.a) && coordinates(b) == coordinates(o.b); }
};
struct EdgeHash {
    std::size_t operator()(const Edge& edge) const {
        std::size_t seed = 0;
        for (const float c : {edge.a.x, edge.a.y, edge.a.z, edge.b.x, edge.b.y, edge.b.z}) {
            seed ^= std::hash<float>{}(c) + 0x9e3779b9u + (seed << 6) + (seed >> 2);
        }
        return seed;
    }
};
struct Side { std::size_t triangle; unsigned opposite; bool reversed; };
struct Adjacency { std::array<Side, 2> sides{}; unsigned count = 0; };

inline Double3 face_normal(const SceneTriangle& t) {
    const auto& a = t.vertices[0].position;
    const auto& b = t.vertices[1].position;
    const auto& c = t.vertices[2].position;
    const Double3 u{double(b.x)-a.x, double(b.y)-a.y, double(b.z)-a.z};
    const Double3 v{double(c.x)-a.x, double(c.y)-a.y, double(c.z)-a.z};
    const Double3 n{u[1]*v[2]-u[2]*v[1], u[2]*v[0]-u[0]*v[2], u[0]*v[1]-u[1]*v[0]};
    const double length = std::hypot(n[0], n[1], n[2]);
    return length > 0 ? Double3{n[0]/length, n[1]/length, n[2]/length} : Double3{};
}

// The input is the finalized, validated pose, not bind geometry or shading normals.
// Weld identical positions across UV/normal splits. Open edges, ambiguous non-manifold
// edges, inconsistent winding, and a folded edge viewed as a silhouette do not ink.
// ClipPosition returns the base pass's homogeneous clip coordinate array.
template<class ClipPosition>
void build_vertices(const RenderScene& scene, Viewport viewport, ClipPosition clip, std::vector<InkVertex>& vertices) {
    std::unordered_map<Edge, Adjacency, EdgeHash> edges;
    const auto visit = [&](std::size_t i, auto&& edge_fn) {
        const auto& v = scene.triangles[i].vertices;
        for (unsigned k = 0; k < 3; ++k) {
            const auto a = v[(k+1)%3].position, b = v[(k+2)%3].position;
            const auto x = Edge::coordinates(a), y = Edge::coordinates(b);
            if (x == y) continue;
            const bool reversed = y < x;
            edge_fn(reversed ? Edge{b,a} : Edge{a,b}, Side{i,k,reversed});
        }
    };
    // Only keep edges incident to an opted-in triangle; other triangles can still
    // be neighbors or invalidate a candidate as non-manifold.
    for (std::size_t i = 0; i < scene.triangles.size(); ++i) {
        if (scene.materials[scene.triangles[i].material].toon_interior_ink) {
            visit(i, [&](const Edge& edge, Side) { edges.try_emplace(edge); });
        }
    }
    vertices.clear();
    if (edges.empty()) return;
    for (std::size_t i = 0; i < scene.triangles.size(); ++i) {
        if (scene.triangles[i].point_count) continue;
        visit(i, [&](const Edge& edge, Side side) {
            const auto entry = edges.find(edge);
            if (entry == edges.end()) return;
            auto& adj = entry->second;
            if (adj.count < 2) adj.sides[adj.count] = side;
            if (adj.count < 3) ++adj.count;
        });
    }
    for (const auto& entry : edges) {
        const auto& adj = entry.second;
        if (adj.count != 2) continue;
        const auto [a, b] = adj.sides;
        if (a.triangle == b.triangle || a.reversed == b.reversed) continue;
        const auto& ta = scene.triangles[a.triangle];
        const auto& tb = scene.triangles[b.triangle];
        const auto& ma = scene.materials[ta.material];
        const auto& mb = scene.materials[tb.material];
        if (ma.blend || mb.blend || ma.alpha_cutoff || mb.alpha_cutoff) continue;
        const bool boundary = ma.ink_source_slot.value_or(ta.material) != mb.ink_source_slot.value_or(tb.material);
        double cosine = 1;
        if ((ma.toon_interior_ink && ma.toon_interior_ink->crease_degrees > 0) ||
            (mb.toon_interior_ink && mb.toon_interior_ink->crease_degrees > 0)) {
            const auto na = face_normal(ta), nb = face_normal(tb);
            cosine = na[0]*nb[0] + na[1]*nb[1] + na[2]*nb[2];
        }
        const auto enabled = [&](const std::optional<ToonInteriorInk>& ink) {
            return ink && ((boundary && ink->material_boundary) || (ink->crease_degrees > 0 &&
                cosine <= std::cos(ink->crease_degrees * 0.01745329251994329577)));
        };
        const bool ink_a = enabled(ma.toon_interior_ink), ink_b = enabled(mb.toon_interior_ink);
        if (!ink_a && !ink_b) continue;
        const auto& p = clip(a.triangle, (a.opposite+1)%3);
        const auto& q = clip(a.triangle, (a.opposite+2)%3);
        // Homogeneous line through the projected edge; avoids division by w at
        // endpoints behind the eye and remains valid through GL clip planes.
        const double x = double(p[1])*q[3] - double(p[3])*q[1];
        const double y = double(p[3])*q[0] - double(p[0])*q[3];
        const double w = double(p[0])*q[1] - double(p[1])*q[0];
        const double scale = std::hypot(x * (2.0 / viewport.width), y * (2.0 / viewport.height));
        if (!(scale > 0)) continue;
        const auto eval = [&](Side s) {
            const auto& r = clip(s.triangle, s.opposite);
            return (x*r[0] + y*r[1] + w*r[3]) / scale;
        };
        const double da = eval(a), db = eval(b);
        if (!((da > 0 && db < 0) || (da < 0 && db > 0))) continue;
        const auto set = [&](Side s, double distance) {
            if (!(std::abs(distance) <= std::numeric_limits<float>::max())) return;
            if (vertices.empty()) vertices.resize(scene.triangles.size() * 3);
            const auto base = 3 * s.triangle;
            // Only the opposite corner is off the edge. The fragment shader
            // divides the perspective-correct interpolation by its actual w.
            vertices[base+s.opposite][s.opposite] = float(std::abs(distance));
            for (unsigned k = 0; k < 3; ++k) vertices[base+k][3] += float(1u << s.opposite);
        };
        if (ink_a) set(a, da);
        if (ink_b) set(b, db);
    }
}

inline constexpr std::string_view fragment_shader = R"GLSL(
in vec3 inkDistance;
flat in float inkEdges;
uniform vec4 inkStyle; // linear RGB, width in viewport pixels

vec3 interiorInkRgb(vec3 rgb) {
    int edges = int(inkEdges);
    if (edges == 0 || inkStyle.w <= 0.0) return rgb;
    vec3 dist = inkDistance * gl_FragCoord.w;
    float closest = inkStyle.w + 1.0;
    if ((edges & 1) != 0) closest = min(closest, dist.x);
    if ((edges & 2) != 0) closest = min(closest, dist.y);
    if ((edges & 4) != 0) closest = min(closest, dist.z);
    return mix(rgb, inkStyle.rgb, clamp(inkStyle.w + 0.5 - closest, 0.0, 1.0));
}
)GLSL";

} // namespace domiro::interior_ink
