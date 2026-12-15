// SPDX-License-Identifier: MIT
#pragma once

#include "scene_effects.hpp"
#include "scene_light_uniforms.hpp"

namespace domiro::local_shadow {
using scene_effects::Point;
using Basis = std::array<Point, 3>; // Right, up, forward.
using Float4 = std::array<float, 4>;
constexpr int tile_size = 512;
constexpr int max_columns = 8;
constexpr double guard_scale = (tile_size - 4.) / tile_size;

inline bool opted_in(const SceneLight& light) {
    return light.shadows && (light.kind == SceneLightKind::Omni || light.kind == SceneLightKind::Spot);
}
inline bool enabled(const SceneLight& light) { return opted_in(light) && light.intensity > 0; }
inline bool requested(const RenderScene& scene) {
    return opted_in(scene.light) || std::any_of(scene.additional_lights.begin(), scene.additional_lights.end(), opted_in);
}
inline bool visible(const RenderScene& scene, const SceneTriangle& triangle, bool camera_capture) {
    const auto& material = scene.materials[triangle.material];
    return !(camera_capture && samples_camera_texture(scene, material)) &&
        (triangle.model == no_scene_model || shader_scene_model(scene, triangle).visible);
}
inline bool casts(const RenderScene& scene, const SceneTriangle& triangle, bool camera_capture) {
    return !triangle.point_count && triangle.casts_shadow && !scene.materials[triangle.material].blend &&
        visible(scene, triangle, camera_capture);
}
inline bool eligible(const RenderScene& scene, const CameraView& view, bool camera_capture) {
    if (!enabled(scene.light) && std::none_of(scene.additional_lights.begin(), scene.additional_lights.end(), enabled))
        return false;
    bool caster = false, receiver = false;
    for (const auto& triangle : scene.triangles) {
        caster |= !caster && casts(scene, triangle, camera_capture);
        receiver |= !receiver && triangle.receives_shadow && (triangle.render_layers & view.cull_mask()) &&
            visible(scene, triangle, camera_capture);
        if (caster && receiver) return true;
    }
    return false;
}

inline void validate_programs(const RenderScene& scene, bool camera_capture) {
    if (!requested(scene)) return;
    for (const auto& triangle : scene.triangles) {
        const auto& material = scene.materials[triangle.material];
        if (!(triangle.receives_shadow || (triangle.casts_shadow && !material.blend)) ||
            !material.shader || !material.shader->code || !visible(scene, triangle, camera_capture)) continue;
        const auto& code = *material.shader->code;
        if (code.metadata.count("writes_position") || code.spatial_shadow_incompatible)
            throw std::invalid_argument("spatial pass-dependent vertex programs cannot be combined with local shadows");
        if (triangle.receives_shadow && triangle.point_count && code.spatial_writes_light_vertex)
            throw std::invalid_argument("point meshes writing LIGHT_VERTEX cannot receive local shadows");
    }
}

template<class Predicate, class Fn> void spans(std::size_t first, std::size_t count, Predicate&& predicate, Fn&& fn) {
    const auto end = first + count;
    while (first < end) {
        const bool yes = predicate(first);
        auto next = first + 1;
        while (next < end && predicate(next) == yes) ++next;
        fn(first, next - first, yes);
        first = next;
    }
}
template<class Fn> void caster_spans(const RenderScene& scene, bool camera_capture,
                                    std::size_t first, std::size_t count, Fn&& fn) {
    spans(first, count, [&](auto i) { return casts(scene, scene.triangles[i], camera_capture); },
        [&](auto start, auto size, bool cast) { if (cast) fn(start, size); });
}
template<class Fn> void receiver_spans(const RenderScene& scene, std::size_t first, std::size_t count, Fn&& fn) {
    spans(first, count, [&](auto i) { return scene.triangles[i].receives_shadow; }, fn);
}

inline Point point(Vec3 p) { return {p.x, p.y, p.z}; }
inline Point sub(Point a, Point b) { return {a[0]-b[0], a[1]-b[1], a[2]-b[2]}; }
inline Point multiply(Point p, double d) { return {p[0]*d, p[1]*d, p[2]*d}; }
inline Point add(Point a, Point b) { return {a[0]+b[0], a[1]+b[1], a[2]+b[2]}; }
inline double dot(Point a, Point b) { return a[0]*b[0] + a[1]*b[1] + a[2]*b[2]; }
inline double norm(Point p) { return std::hypot(p[0], p[1], p[2]); }
inline Point unit(Point p) { return multiply(p, 1 / norm(p)); }
inline Float4 pack(Point p) { return {float(p[0]), float(p[1]), float(p[2]), 0}; }

// Match domiroLocalShadowBasis in local_shadow_common.glsl. Direction indices
// are +X, -X, +Y, -Y, +Z, -Z; the same tie rule is used on both backends.
inline constexpr Basis cube_basis[] {
    {{{0,0,1}, {0,1,0}, {1,0,0}}}, {{{0,0,-1}, {0,1,0}, {-1,0,0}}},
    {{{1,0,0}, {0,0,1}, {0,1,0}}}, {{{-1,0,0}, {0,0,1}, {0,-1,0}}},
    {{{-1,0,0}, {0,1,0}, {0,0,1}}}, {{{1,0,0}, {0,1,0}, {0,0,-1}}}
};
inline Basis spot_basis(Point forward) {
    const auto right = unit(scene_effects::cross(forward, std::abs(forward[1]) < .9 ? Point{0,1,0} : Point{0,0,1}));
    return {right, scene_effects::cross(right, forward), forward};
}
struct Face { int slot, cube; Basis basis; }; // -1 cube index selects the Spot basis.

// std140 block, mirrored by the shared GLSL and GL's individual uniform arrays.
struct alignas(16) Settings {
    std::array<Float4, max_scene_lights> origin_world{}, origin_view{}, params{};
    std::array<Float4, max_scene_lights * 3> axes{};
    std::array<Float4, 3> view_to_world{};
};
static_assert(max_scene_lights == 8 && sizeof(Settings) == 51 * 16);

// A triangle clipped against six planes has at most nine vertices. Store world
// points throughout so that a receiver straddling the camera or light still counts.
struct Polygon {
    std::array<Point, 9> vertices{};
    std::size_t size = 0;

    template<class Distance> void clip(Distance&& distance) {
        if (!size) return;
        Polygon result;
        Point from = vertices[size - 1];
        double a = distance(from);
        for (std::size_t i = 0; i < size; ++i) {
            const auto to = vertices[i];
            const double b = distance(to);
            if ((a < 0 && b > 0) || (a > 0 && b < 0))
                result.vertices[result.size++] = add(from, multiply(sub(to, from), a / (a - b)));
            if (b >= 0) result.vertices[result.size++] = to;
            from = to;
            a = b;
        }
        *this = result;
    }
};

inline void clip_camera(Polygon& polygon, const CameraView::ProjectionRows& view) {
    const Point eye{view[0], view[1], view[2]};
    const Point right{view[4], view[5], view[6]}, up{view[8], view[9], view[10]}, forward{view[12], view[13], view[14]};
    for (int i = 0; i < 6; ++i) polygon.clip([&](Point p) {
        const auto d = sub(p, eye);
        const double depth = dot(d, forward), w = view[15] != 0 ? depth : 1;
        const double lane = i < 2 ? dot(d, right)/view[7] : i < 4 ? dot(d, up)/view[11] : depth*view[16]+view[17];
        return w + (i % 2 == 0 ? lane : -lane);
    });
}

inline bool contains(const Polygon& polygon, Point normal, Point p) {
    for (std::size_t i = 0; i < polygon.size; ++i) {
        const auto a = polygon.vertices[i], b = polygon.vertices[(i + 1) % polygon.size];
        if (dot(scene_effects::cross(sub(b, a), sub(p, a)), normal) < 0) return false;
    }
    return true;
}

// Polygon/spherical cone intersection. The nearest point of the cone cut by
// the polygon plane lies on the plane normal, cone rim, or a polygon edge.
// Checking those minima also handles edge-only coverage with no vertex inside.
inline bool affected(const Polygon& polygon, Point normal, Point forward, double cosine, double radius) {
    if (polygon.size < 3) return false;
    double area = 0;
    for (std::size_t i = 2; i < polygon.size; ++i)
        area += dot(scene_effects::cross(sub(polygon.vertices[i-1], polygon.vertices[0]),
                                       sub(polygon.vertices[i], polygon.vertices[0])), normal);
    if (!(area > 0)) return false;
    const double radius2 = radius * radius, cos2 = cosine * cosine;
    const auto test = [&](Point p) {
        const double t = dot(p, forward), r2 = dot(p, p);
        return r2 < radius2 && (cosine == 0 || (t >= 0 && t*t >= cos2*r2));
    };
    const double signed_distance = dot(polygon.vertices[0], normal);
    const auto towards_plane = multiply(normal, signed_distance >= 0 ? 1. : -1.);
    const double ndot = dot(towards_plane, forward);
    auto ray = towards_plane;
    if (cosine > 0 && ndot < cosine) {
        const auto tangent = sub(towards_plane, multiply(forward, ndot));
        if (norm(tangent) > 0)
            ray = add(multiply(forward, cosine), multiply(unit(tangent), std::sqrt((1-cosine)*(1+cosine))));
        else ray = forward;
    }
    const double aim = dot(towards_plane, ray);
    if (aim > 0) {
        const auto p = multiply(ray, std::abs(signed_distance) / aim);
        if (dot(p,p) < radius2 && contains(polygon, normal, p)) return true;
    }
    for (std::size_t i = 0; i < polygon.size; ++i) {
        const auto a = polygon.vertices[i], b = polygon.vertices[(i + 1) % polygon.size], d = sub(b, a);
        if (test(a)) return true;
        const double dd = dot(d,d);
        if (dd == 0) continue;
        const double t = -dot(a,d)/dd;
        const auto closest = add(a, multiply(d,t));
        const double available = radius2 - dot(closest,closest);
        if (available <= 0) continue;
        const double reach = std::sqrt(available/dd);
        double lo = std::max(0., t-reach), hi = std::min(1., t+reach);
        if (lo >= hi) continue;
        if (cosine == 0) return true;
        const double ad = dot(a,forward), bd = dot(d,forward);
        if (bd > 0) lo = std::max(lo, -ad/bd);
        else if (bd < 0) hi = std::min(hi, -ad/bd);
        else if (ad < 0) continue;
        if (lo >= hi) continue;
        const double quad = bd*bd - cos2*dd, linear = 2*(ad*bd - cos2*dot(a,d));
        const auto inside_cone = [&](double u) {
            const auto p = add(a,multiply(d,u));
            const double z = dot(p,forward);
            return z*z - cos2*dot(p,p);
        };
        if (inside_cone(lo) > 0 || inside_cone(hi) > 0 ||
            (quad < 0 && inside_cone(std::clamp(-linear/(2*quad), lo, hi)) > 0)) return true;
    }
    return false;
}

struct Plan {
    Settings settings;
    std::vector<Face> faces;

    bool active() const { return !faces.empty(); }
    int columns() const { return std::min(max_columns, int(faces.size())); }
    int width() const { return columns() * tile_size; }
    int height() const { return active() ? ((int(faces.size()) + columns() - 1) / columns()) * tile_size : 0; }
    int tile_x(std::size_t index) const { return int(index) % columns() * tile_size; }
    int tile_y(std::size_t index) const { return int(index) / columns() * tile_size; }

    void prepare(const RenderScene& scene, const CameraView& view,scene_effects::ShadowPositions positions,bool camera_capture) {
        faces.clear();
        settings = {};
        if (!eligible(scene, view, camera_capture)) return;
        if (scene.additional_lights.size() >= max_scene_lights) throw std::invalid_argument("too many scene lights");
        const auto camera = view.projection_rows();
        for (int i = 0; i < 3; ++i) {
            const double sign = i == 2 ? -1 : 1;
            settings.view_to_world[i] = pack(multiply({camera[4+4*i], camera[5+4*i], camera[6+4*i]}, sign));
        }
        for (int slot = 0; slot <= int(scene.additional_lights.size()); ++slot) {
            const auto& light = slot == 0 ? scene.light : scene.additional_lights[slot-1];
            if (!enabled(light)) continue;
            const auto packed = pack_scene_light(light, camera);
            const auto origin = point(light.position);
            const bool spot = light.kind == SceneLightKind::Spot;
            const auto basis = spot ? spot_basis(unit(point(light.direction))) : Basis{};
            const double angle = light.spot_angle_degrees * 0.01745329251994329577;
            const double cosine = spot ? packed.shape[1] : 0;
            const double scale = guard_scale / (spot ? std::max(std::tan(angle), std::tan(std::acos(cosine))) : 1);
            const double radius = light.range;
            bool receiver = false;
            double closest = radius;
            for (std::size_t i = 0; i < scene.triangles.size(); ++i) {
                const auto& triangle = scene.triangles[i];
                const bool cast = casts(scene, triangle, camera_capture);
                const bool receive = !receiver && triangle.receives_shadow && (triangle.render_layers & view.cull_mask()) &&
                    visible(scene, triangle, camera_capture);
                if (!cast && !receive) continue;
                const auto world_polygon=[&](bool casting) {
                    Polygon polygon;
                    polygon.size=3;
                    for (std::size_t c=0;c<3;++c) polygon.vertices[c]=point(positions.point(scene,i,c,casting));
                    return polygon;
                };
                const auto facing=[](const Polygon& polygon) {
                    return scene_effects::cross(sub(polygon.vertices[1], polygon.vertices[0]),
                                                sub(polygon.vertices[2], polygon.vertices[0]));
                };
                auto polygon=world_polygon(cast);
                const auto n=facing(polygon);
                const bool separate=cast && receive && positions.distinct(scene,i);
                if (!separate && norm(n)==0) continue;
                auto local = [&](Polygon p) {
                    for (std::size_t j = 0; j < p.size; ++j) p.vertices[j] = sub(p.vertices[j],origin);
                    return p;
                };
                if (receive) {
                    auto visible_polygon=separate?world_polygon(false):polygon;
                    const auto receiver_n=separate?facing(visible_polygon):n;
                    clip_camera(visible_polygon, camera);
                    const auto& shader=scene.materials[triangle.material].shader;
                    const bool authored_position=shader && shader->code && shader->code->spatial_writes_light_vertex;
                    // Fragment code may put a visible receiver inside this light even
                    // when the raster polygon never intersects its range or cone.
                    receiver = norm(receiver_n)!=0 && (authored_position ? visible_polygon.size!=0 :
                        affected(local(visible_polygon), unit(receiver_n), basis[2], cosine, radius));
                }
                if (!cast || norm(n)==0) continue;
                const auto normal=unit(n);
                polygon = local(polygon);
                if (!affected(polygon, normal, basis[2], cosine, radius)) continue;
                // Choose a conservative near plane from the closest point on
                // the caster's plane. Dominant Omni axial depth >= r/sqrt(3);
                // Spot axial depth >= r*cos(angle). A plane crossing the light
                // gets the small numeric floor, not a fixed authored distance.
                const double axial = std::abs(dot(polygon.vertices[0],normal)) * (spot ? cosine : .5773502691896258);
                closest = std::min(closest, axial);
            }
            if (!receiver || closest == radius) continue;
            const double near_distance = std::clamp(closest * .5, radius * 1e-10, radius * .01);
            settings.origin_world[slot] = pack(origin);
            settings.origin_view[slot] = packed.position_range;
            settings.params[slot] = {float(faces.size()+1), float(near_distance*radius/(radius-near_distance)),
                float(-near_distance/(radius-near_distance)), float(scale)};
            if (spot) {
                for (int a = 0; a < 3; ++a) settings.axes[3*slot+a] = pack(basis[a]);
                settings.axes[3*slot+2][3] = float(cosine);
                faces.push_back({slot,-1,basis});
            } else for (int cube = 0; cube < 6; ++cube) faces.push_back({slot,cube,cube_basis[cube]});
        }
    }
};

} // namespace domiro::local_shadow
