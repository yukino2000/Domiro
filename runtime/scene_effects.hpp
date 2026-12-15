// SPDX-License-Identifier: MIT
#pragma once

#include "camera.hpp"
#include "scene.hpp"
#include "scene_camera_texture.hpp"
#include "scene_shader_geometry.hpp"
#include <algorithm>
#include <cstdint>
#include <cstring>

namespace domiro::scene_effects {

inline std::array<float, 4> narrow_clip(ClipPoint p) {
    constexpr double limit = std::numeric_limits<float>::max();
    for (const double v : {p.x, p.y, p.z, p.w}) {
        if (!(v >= -limit && v <= limit)) throw std::invalid_argument("clip coordinate out of float range");
    }
    return {float(p.x), float(p.y), float(p.z), float(p.w)};
}

using Point = std::array<double, 3>;
using Clip = std::array<float, 4>; // directional light clip xyz, receiver bit
constexpr int map_size = 1024;
inline constexpr std::size_t max_authored_capture_vertices = 1'000'000;
inline bool shadow_visible(const RenderScene& scene,const SceneTriangle& triangle, bool camera_capture = false) {
    const auto& material=scene.materials[triangle.material];
    if (camera_capture && samples_camera_texture(scene,material)) return false;
    if (uses_shader_model(material) && !shader_scene_model(scene,triangle).visible) return false;
    // The supported displaced ALPHA profile is unshaded and has neither
    // a shadow/depth prepass nor any directional shadow receiver.
    return !uses_shader_vertex(material) || !material.blend;
}
inline bool casts_shadow(const RenderScene& scene,const SceneTriangle& triangle,bool camera_capture) {
    return triangle.casts_shadow && !scene.materials[triangle.material].blend && shadow_visible(scene,triangle,camera_capture);
}
inline bool receives_shadow(const RenderScene& scene,const SceneTriangle& triangle,bool camera_capture) {
    return triangle.receives_shadow && shadow_visible(scene,triangle,camera_capture);
}
inline bool shadow_receiver_present(const RenderScene& scene,const CameraView& view,bool camera_capture) {
    return std::any_of(scene.triangles.begin(),scene.triangles.end(),[&](const auto& triangle) {
        if (!(triangle.render_layers & view.cull_mask()) || !receives_shadow(scene,triangle,camera_capture)) return false;
        if (uses_shader_vertex(scene.materials[triangle.material])) return true;
        std::array<decltype(view.clip(Vec3{})),3> vertices;
        for (std::size_t i=0;i<vertices.size();++i) vertices[i]=view.clip(triangle.vertices[i].position);
        const auto outside=[&](auto plane) { return std::all_of(vertices.begin(),vertices.end(),plane); };
        return !(outside([](auto p) { return p.x < -p.w; }) || outside([](auto p) { return p.x > p.w; }) ||
                 outside([](auto p) { return p.y < -p.w; }) || outside([](auto p) { return p.y > p.w; }) ||
                 outside([](auto p) { return p.z < -p.w; }) || outside([](auto p) { return p.z > p.w; }));
    });
}
template<class Draw>
void directional_caster_spans(const RenderScene& scene,std::size_t first,std::size_t count,bool camera_capture,Draw&& draw) {
    const auto end=first+count;
    while (first<end) {
        if (!casts_shadow(scene,scene.triangles[first],camera_capture)) { ++first; continue; }
        auto next=first+1;
        while (next<end && casts_shadow(scene,scene.triangles[next],camera_capture)) ++next;
        draw(first,next-first);
        first=next;
    }
}

inline Vec3 rendered_world_point(const RenderScene& scene,const std::vector<Vec3>& captured,
                                 std::size_t tri,std::size_t corner) {
    const auto& triangle=scene.triangles[tri];
    if (!uses_shader_vertex(scene.materials[triangle.material])) return triangle.vertices[corner].position;
    if (captured.size()!=scene.triangles.size()*3) throw std::logic_error("missing authored vertex positions");
    return captured[tri*3+corner];
}

struct ShadowPositions {
    const std::vector<Vec3>& camera;
    const std::vector<Vec3>& caster;

    bool distinct(const RenderScene& scene, std::size_t tri) const {
        const auto& shader=scene.materials[scene.triangles[tri].material].shader;
        return shader && shader->code && shader->code->spatial_shadow_vertex;
    }
    Vec3 point(const RenderScene& scene,std::size_t tri,std::size_t corner,bool casting) const {
        return rendered_world_point(scene,casting && distinct(scene,tri)?caster:camera,tri,corner);
    }
};

inline double transparent_depth(const RenderScene& scene,const CameraView& view,
                                const std::vector<Vec3>& captured,std::size_t tri) {
    return (view.view_depth(rendered_world_point(scene,captured,tri,0)) +
        view.view_depth(rendered_world_point(scene,captured,tri,1)) +
        view.view_depth(rendered_world_point(scene,captured,tri,2))) / 3;
}


inline Point cross(const Point& a, const Point& b) {
    return {a[1]*b[2] - a[2]*b[1], a[2]*b[0] - a[0]*b[2], a[0]*b[1] - a[1]*b[0]};
}

struct LightFit {
    Point origin, center{}, inv_half{};
    std::array<Point, 3> axes;

    LightFit(const RenderScene& scene, Vec3 light,ShadowPositions positions, bool camera_capture = false) {
        const auto first=std::find_if(scene.triangles.begin(),scene.triangles.end(),
            [&](const auto& triangle) { return casts_shadow(scene,triangle,camera_capture); });
        if (first==scene.triangles.end()) return;
        const auto anchor=positions.point(scene,std::size_t(first-scene.triangles.begin()),0,true);
        origin = {anchor.x, anchor.y, anchor.z};
        const double length = std::hypot(double(light.x), double(light.y), double(light.z));
        const Point toward{light.x/length, light.y/length, light.z/length};
        const Point up = std::abs(toward[1]) < 0.9 ? Point{0, 1, 0} : Point{0, 0, 1};
        auto right = cross(up, toward);
        const auto right_length = std::hypot(right[0], right[1], right[2]);
        for (auto& v : right) v /= right_length;
        axes = {right, cross(toward, right), toward}; // Reverse Z: nearer the light has greater depth.

        // The anchor also belongs to the scene, so light-space (0,0,0) is in the bounds.
        // Fit all geometry (including off-camera casters), not the current viewport.
        Point lo{}, hi{};
        for (std::size_t tri=0;tri<scene.triangles.size();++tri) {
            const auto& triangle=scene.triangles[tri];
            const bool cast=casts_shadow(scene,triangle,camera_capture), receive=receives_shadow(scene,triangle,camera_capture);
            if (!cast && !receive) continue;
            const auto include=[&](Vec3 world) {
                const auto p = project(world);
                for (std::size_t axis=0;axis<p.size();++axis) {
                    lo[axis] = std::min(lo[axis],p[axis]);
                    hi[axis] = std::max(hi[axis],p[axis]);
                }
            };
            for (std::size_t i=0;i<3;++i) {
                include(positions.point(scene,tri,i,cast));
                if (cast && receive && positions.distinct(scene,tri)) include(positions.point(scene,tri,i,false));
            }
        }
        const double longest = std::max({hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2]});
        if (longest == 0) return; // Entirely degenerate geometry.
        for (std::size_t i = 0; i < inv_half.size(); ++i) {
            center[i] = (lo[i] + hi[i]) * 0.5;
            const double span = std::max(hi[i] - lo[i], longest * 1.0e-5);
            // Three guard texels on each edge for PCF; pad Z beyond both extrema.
            inv_half[i] = (i == 2 ? 1.98 : 2.0 * (1.0 - 6.0 / map_size)) / span;
        }
    }

    Point project(Vec3 p) const {
        const Point d{p.x - origin[0], p.y - origin[1], p.z - origin[2]};
        return {axes[0][0]*d[0] + axes[0][1]*d[1] + axes[0][2]*d[2],
                axes[1][0]*d[0] + axes[1][1]*d[1] + axes[1][2]*d[2],
                axes[2][0]*d[0] + axes[2][1]*d[1] + axes[2][2]*d[2]};
    }

    Clip clip(Vec3 p,bool receives) const {
        const auto d = project(p);
        return {float((d[0] - center[0])*inv_half[0]), float((d[1] - center[1])*inv_half[1]),
                float((d[2] - center[2])*inv_half[2]), receives ? 1.f : 0.f};
    }
};
// Raw value fingerprints, not object representations (no padding, stale capacity,
// or allocator addresses). Texture bytes use the existing explicit invalidation API.
struct TemporalFingerprint {
    std::uint64_t value = 0xcbf29ce484222325ULL;
    void add(std::uint64_t word) { value = (value ^ word) * 0x100000001b3ULL; }
    void scalar(float v) {
        std::uint32_t word;
        std::memcpy(&word, &v, sizeof(word));
        add(word);
    }
    void scalar(double v) {
        std::uint64_t word;
        std::memcpy(&word, &v, sizeof(word));
        add(word);
    }
    void vector(Vec3 v) { scalar(v.x); scalar(v.y); scalar(v.z); }
};

inline std::uint64_t temporal_appearance(const RenderScene& scene, bool capture=false) {
    TemporalFingerprint hash;
    const auto add_light = [&](const SceneLight& light) {
        hash.add(static_cast<unsigned>(light.kind));
        if (light.kind != SceneLightKind::Omni) hash.vector(light.direction);
        hash.vector(light.color);
        hash.scalar(light.intensity);
        hash.add(light.shadows);
        if (light.kind == SceneLightKind::Directional) {
            if (scene.sky) hash.scalar(light.angular_diameter_degrees);
        } else {
            hash.vector(light.position);
            hash.scalar(light.range);
            hash.scalar(light.decay);
            if (light.kind == SceneLightKind::Spot) {
                hash.scalar(light.spot_angle_degrees);
                hash.scalar(light.spot_attenuation);
            }
        }
    };
    add_light(scene.light);
    hash.add(scene.additional_lights.size());
    for (const auto& light : scene.additional_lights) add_light(light);
    for (const auto& value : scene.shader_globals)
        for(unsigned col=0;col<value.columns;++col) for(auto c:value.value.slots[col].words) hash.add(c);
    // Shader displacement may change with model-local pose even when the
    // corresponding authored world vertices are identical.
    hash.add(scene.models.size());
    for (const auto& model : scene.models) {
        for (double x : model.world_from_model) hash.scalar(x);
        for (float x : model.instance_custom) hash.scalar(x);
        hash.add(model.visible);
    }
    hash.add(scene.model_vertices.size());
    // Only the retained worker has a session-local, monotonically advancing
    // pose serial. Preserve value-based history for TAA and mutable callers.
    if (capture && scene.retained_pose_serial) hash.add(scene.retained_pose_serial);
    else for (const auto& tri : scene.model_vertices) for (const auto& v : tri) {
        hash.vector(v.position);
        hash.vector(v.normal);
    }
    hash.add(scene.sky.has_value());
    if (scene.sky) {
        const auto& sky = *scene.sky;
        if (sky.code) {
            for (const unsigned char c : sky.code->asset_id) hash.add(c);
            const auto time = sky.code->metadata.find("usesTime");
            if (time != sky.code->metadata.end() && time->second == "1") hash.scalar(scene.shader_time);
        }
        for (const auto& uniform : sky.uniforms)
            for(unsigned col=0;col<uniform.columns;++col) for(auto c:uniform.value.slots[col].words) hash.add(c);
    }
    hash.add(scene.materials.size());
    for (const auto& material : scene.materials) {
        for (float c : material.base_color) hash.scalar(c);
        hash.add(material.base_texture);
        hash.add(material.lightmap);
        hash.add(material.normal_texture);
        hash.scalar(material.normal_scale);
        hash.scalar(material.anisotropy);
        for (float x:material.anisotropy_flow) hash.scalar(x);
        hash.scalar(material.roughness);
        hash.scalar(material.clearcoat);
        hash.scalar(material.clearcoat_roughness);
        for (float x:material.transmission_tint) hash.scalar(x);
        hash.scalar(material.transmission_depth);
        hash.scalar(material.transmission_boost);
        hash.add(material.blend);
        hash.add(material.vertex_color_as_albedo);
        hash.add(material.alpha_cutoff.has_value());
        if (material.alpha_cutoff) hash.scalar(*material.alpha_cutoff);
        hash.add(material.toon_ramp.size());
        for (const auto& band : material.toon_ramp) {
            hash.scalar(band.min_dot);
            hash.vector(band.color);
        }
        hash.add(material.fragment.size());
        for (const auto& node : material.fragment) {
            hash.add(static_cast<unsigned>(node.op));
            for (const auto ref : node.refs) hash.add(ref);
            hash.vector(node.literal);
        }
        hash.add(material.shader.has_value());
        if (material.shader) {
            const auto& shader=*material.shader;
            if (shader.code) for (const unsigned char c : shader.code->asset_id) hash.add(c);
            if (shader.code && shader.code->metadata.count("uses_time")) hash.scalar(scene.shader_time);
            for (const auto& uniform : shader.uniforms)
                for(unsigned col=0;col<uniform.columns;++col) for(auto c:uniform.value.slots[col].words) hash.add(c);
            if (shader.code) for (std::size_t i=0;i<shader.code->spatial_samplers.size();++i)
                hash.add(shader.spatial_textures[i]);
        }
        hash.add(material.toon_outline.has_value());
        if (const auto& outline = material.toon_outline) {
            hash.scalar(outline->thickness);
            hash.vector(outline->color);
        }
        hash.add(material.toon_interior_ink.has_value());
        if (const auto& ink = material.toon_interior_ink) {
            hash.scalar(ink->width_px);
            hash.vector(ink->color);
            hash.scalar(ink->crease_degrees);
            hash.add(ink->material_boundary);
        }
        hash.add(material.ink_source_slot.has_value());
        if (material.ink_source_slot) hash.add(*material.ink_source_slot);
        hash.add(material.base_sampler.has_value());
        if (const auto& sampler = material.base_sampler) {
            hash.add(static_cast<unsigned>(sampler->wrap_s));
            hash.add(static_cast<unsigned>(sampler->wrap_t));
            hash.add(static_cast<unsigned>(sampler->min_filter));
            hash.add(static_cast<unsigned>(sampler->mag_filter));
        }
    }
    return hash.value;
}

struct TemporalGeometry {
    std::uint64_t positions, varying, attributes;
};

inline TemporalGeometry temporal_geometry(const SceneTriangle& triangle) {
    TemporalFingerprint positions, varying, attributes;
    attributes.add(triangle.material);
    attributes.add(triangle.model);
    attributes.add(triangle.model_vertices);
    attributes.add(triangle.render_layers);
    attributes.add(triangle.casts_shadow);
    attributes.add(triangle.receives_shadow);
    attributes.add(triangle.point_count);
    for (const auto& v : triangle.vertices) {
        positions.vector(v.position);
        varying.vector(v.normal);
        attributes.scalar(v.uv.u);
        attributes.scalar(v.uv.v);
        attributes.scalar(v.uv2.u);
        attributes.scalar(v.uv2.v);
    }
    return {positions.value, varying.value, attributes.value};
}

inline std::uint64_t authored_vertex_capture_key(const RenderScene& scene,const CameraView& view,bool shadows) {
    TemporalFingerprint hash{temporal_appearance(scene,true)};
    hash.add(shadows);
    for (double value:view.projection_rows()) hash.scalar(value);
    hash.add(view.cull_mask());
    hash.add(view.viewport().width);
    hash.add(view.viewport().height);
    hash.add(scene.triangles.size());
    // The worker never changes material IDs, layers, UVs or shadow flags
    // while retaining topology. Camera, light and uniform changes still count.
    if (scene.retained_pose_serial) return hash.value;
    for (std::size_t i=0;i<scene.triangles.size();++i) {
        const auto& triangle=scene.triangles[i];
        if (!uses_shader_vertex(scene.materials[triangle.material])) continue;
        hash.add(i);
        hash.add(temporal_geometry(triangle).attributes);
    }
    return hash.value;
}

inline bool same_temporal_camera(const Camera& a, const Camera& b) {
    const auto equal = [](Vec3 x, Vec3 y) { return x.x == y.x && x.y == y.y && x.z == y.z; };
    return a.cull_mask == b.cull_mask && a.ambient == b.ambient && a.projection == b.projection &&
        a.near_plane == b.near_plane && a.far_plane == b.far_plane &&
        (a.projection == ProjectionKind::perspective ? a.fov_y_degrees == b.fov_y_degrees :
            a.ortho_height == b.ortho_height) && equal(a.eye, b.eye) && equal(a.target, b.target) && equal(a.up, b.up);
}

// Bottom-left framebuffer coordinates. Include old AND new coverage; this also
// rejects departing/disoccluded pixels where current opaque depth cannot help,
// and translucent layers which deliberately don't write depth in the scene pass.
struct TemporalRect {
    std::array<float, 4> edges{};
    bool empty() const { return edges[0] >= edges[2] || edges[1] >= edges[3]; }
    void include(const TemporalRect& other) {
        if (other.empty()) return;
        if (empty()) { *this = other; return; }
        for (int i = 0; i < 2; ++i) edges[i] = std::min(edges[i], other.edges[i]);
        for (int i = 2; i < 4; ++i) edges[i] = std::max(edges[i], other.edges[i]);
    }
};

using TemporalTriangleClip = std::array<std::array<float, 4>, 3>;

inline TemporalRect temporal_bounds(const TemporalTriangleClip& clip, const CameraView& view) {
    const auto size = view.viewport();
    const auto width = static_cast<float>(size.width), height = static_cast<float>(size.height);
    constexpr auto infinity = std::numeric_limits<double>::infinity();
    double left = infinity, bottom = infinity, right = -infinity, top = -infinity;
    for (const auto& p : clip) {
        // A triangle touching the eye plane can project across the whole frame.
        if (!(p[3] > 0)) return {{0, 0, width, height}};
        const auto x = (double(p[0]) / p[3] + 1) * width * .5;
        const auto y = (double(p[1]) / p[3] + 1) * height * .5;
        left = std::min(left, x); right = std::max(right, x);
        bottom = std::min(bottom, y); top = std::max(top, y);
    }
    // Cover subpixel jitter, sample positions, and float rasterization rounding.
    return {{static_cast<float>(std::clamp(left - 2, 0.0, double(width))),
             static_cast<float>(std::clamp(bottom - 2, 0.0, double(height))),
             static_cast<float>(std::clamp(right + 2, 0.0, double(width))),
             static_cast<float>(std::clamp(top + 2, 0.0, double(height)))}};
}

inline const SceneLight& light_at(const RenderScene& scene, int index) {
    return index == 0 ? scene.light : scene.additional_lights[static_cast<std::size_t>(index - 1)];
}

inline int shadow_light(const RenderScene& scene) {
    // The directional map represents the first enabled directional source.
    for (std::size_t i = 0; i <= scene.additional_lights.size(); ++i) {
        const auto& light = light_at(scene, static_cast<int>(i));
        if (light.kind == SceneLightKind::Directional && light.intensity > 0 &&
            (light.color.x > 0 || light.color.y > 0 || light.color.z > 0))
            return static_cast<int>(i);
    }
    return -1;
}

inline bool directional_shadow_requested(const RenderScene& scene,const CameraView& view,bool camera_capture) {
    return shadow_light(scene)>=0 && shadow_receiver_present(scene,view,camera_capture) &&
        std::any_of(scene.triangles.begin(),scene.triangles.end(),[&](const auto& triangle) {
            return casts_shadow(scene,triangle,camera_capture);
        });
}

struct TemporalState {
    static constexpr int phases = 8; // Keep the GLSL age limit in sync.
    struct TriangleState {
        TemporalGeometry geometry;
        TemporalTriangleClip clip;
        bool blend;
    };
    std::vector<TriangleState> previous;
    std::vector<TemporalTriangleClip> previous_clip;
    Camera camera{};
    std::uint64_t appearance = 0;
    TemporalRect moving, rejected;
    bool valid = false, motion_stream = false;
    bool authored_geometry = false;
    int phase = 0, remaining = 0;

    void reset() { valid = motion_stream = false; moving = rejected = {}; phase = remaining = 0; }
    void begin(const RenderScene& scene, const CameraView& view, const Camera& next_camera, bool shadows) {
        const auto next_appearance = temporal_appearance(scene);
        // For authored vertex programs and non-fill coverage, keep subpixel
        // history only when the whole geometry and appearance are unchanged.
        if (!scene.models.empty() || std::any_of(scene.triangles.begin(),scene.triangles.end(),
                [](const auto& row) { return row.point_count!=0; }) ||
            std::any_of(scene.materials.begin(),scene.materials.end(),[](const auto& material) {
                return material.shader && material.shader->code->spatial_wireframe;
            })) {
            TemporalFingerprint key{next_appearance};
            key.add(scene.triangles.size());
            for (const auto& triangle : scene.triangles) {
                const auto geometry=temporal_geometry(triangle);
                key.add(geometry.positions);
                key.add(geometry.varying);
                key.add(geometry.attributes);
            }
            if (!authored_geometry || !same_temporal_camera(camera,next_camera) || key.value!=appearance) reset();
            authored_geometry=true;
            camera=next_camera;
            appearance=key.value;
            if (!valid) remaining=phases;
            return;
        }
        if (authored_geometry) {
            reset();
            authored_geometry=false;
        }
        if (!same_temporal_camera(camera, next_camera) || next_appearance != appearance ||
            previous.size() != scene.triangles.size()) reset();
        camera = next_camera;
        appearance = next_appearance;
        previous.resize(scene.triangles.size());
        moving = rejected = {};
        motion_stream = false;
        const auto local_light_shadows = [](const SceneLight& light) {
            return light.shadows && (light.kind == SceneLightKind::Omni || light.kind == SceneLightKind::Spot);
        };
        const bool nonlocal = shadows || local_light_shadows(scene.light) ||
            std::any_of(scene.additional_lights.begin(), scene.additional_lights.end(), local_light_shadows) ||
            std::any_of(scene.materials.begin(), scene.materials.end(),
            [](const SceneMaterial& material) { return material.toon_outline || material.toon_interior_ink; });
        bool changed = false;
        for (std::size_t i = 0; i < previous.size(); ++i) {
            auto& old = previous[i];
            const auto& triangle = scene.triangles[i];
            const auto next = temporal_geometry(triangle);
            const bool moved = next.positions != old.geometry.positions;
            const bool attributes_changed = next.attributes != old.geometry.attributes;
            const bool normals_changed = next.varying != old.geometry.varying;
            const bool blend = scene.materials[triangle.material].blend;
            changed |= moved || attributes_changed || normals_changed;
            if (!nonlocal && valid && moved && !blend && !old.blend && !attributes_changed && !motion_stream) {
                motion_stream = true;
                previous_clip.resize(previous.size());
                // Earlier opaque entries with valid correspondence did not move.
                for (std::size_t j = 0; j < i; ++j) previous_clip[j] = previous[j].clip;
            }
            if (motion_stream) previous_clip[i] = old.clip;
            if (!valid || moved) {
                TemporalTriangleClip clip;
                for (std::size_t j = 0; j < clip.size(); ++j) clip[j] = narrow_clip(view.clip(triangle.vertices[j].position));
                if (valid) {
                    auto bounds = temporal_bounds(old.clip, view);
                    bounds.include(temporal_bounds(clip, view));
                    moving.include(bounds);
                    if (blend || old.blend || attributes_changed) rejected.include(bounds);
                }
                old.clip = clip;
            } else if (attributes_changed || normals_changed) {
                rejected.include(temporal_bounds(old.clip, view));
            }
            old.geometry = next;
            old.blend = blend;
        }
        if (moving.empty()) motion_stream = false;
        // Shell expansion, topology-derived ink and cast receivers can lie
        // outside a moving triangle's original coverage.
        if (changed && nonlocal) reset();
        if (!valid || !moving.empty() || !rejected.empty()) remaining = phases;
    }

    std::array<float, 4> jitter(Viewport size) const {
        // Center first (new viewport or camera cut); the other seven offsets
        // have zero mean. Every sample remains within the destination pixel.
        constexpr float offset[phases][2] = {
            {0, 0}, {-.375f, -.125f}, {.125f, .375f}, {.375f, -.25f},
            {-.125f, -.375f}, {.375f, .125f}, {-.375f, .25f}, {0, 0}
        };
        return {2 * offset[phase][0] / size.width, 2 * offset[phase][1] / size.height,
                static_cast<float>(size.width), static_cast<float>(size.height)};
    }
    void advance() {
        valid = true;
        phase = (phase + 1) % phases;
        if (remaining > 0) --remaining;
    }
};

} // namespace domiro::scene_effects
