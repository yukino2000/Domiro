#pragma once

#include "camera.hpp"
#include "scene_shader.hpp"
#include "scene_blit.hpp"
#include "scene_particles.hpp"
#include "scene_fog.hpp"
#include "canvas_scene.hpp"

#include <algorithm>
#include <optional>
#include <string_view>

namespace domiro {

struct Uv { float u = 0, v = 0; }; // Top-left, normalized; values outside [0,1] use the sampler's wrap mode.
struct SceneVertex { Vec3 position{}, normal{}; Uv uv{}, uv2{}; };
using MeshChannelValue = std::array<float,4>;
using SkinChannelValue = std::array<std::uint16_t,4>;
inline constexpr unsigned float_mesh_channel_count=5, mesh_channel_count=7;
inline constexpr unsigned bone_indices_lane=5, bone_weights_lane=6, bone_channel_mask=0x60;
inline constexpr std::size_t mesh_channel_stride(unsigned lane) {
    return lane<float_mesh_channel_count ? sizeof(MeshChannelValue) : sizeof(SkinChannelValue);
}
inline constexpr std::size_t max_mesh_channel_values=4'194'304;
inline constexpr MeshChannelValue mesh_channel_default(std::size_t lane) {
    return lane==0 ? MeshChannelValue{1,1,1,1} : MeshChannelValue{};
}
inline constexpr std::uint32_t no_scene_model = UINT32_MAX;
struct SceneModelVertex { Vec3 position{}, normal{}; };
struct SceneModel {
    std::array<double, 12> world_from_model{1,0,0,0, 0,1,0,0, 0,0,1,0}; // Row-major affine, current pose.
    std::uint32_t first_triangle = no_scene_model;
    bool visible = true;
    MeshChannelValue instance_custom{}; // Immutable occurrence data; not a material uniform.
};
struct SceneTriangle {
    std::array<SceneVertex, 3> vertices;
    std::size_t material = 0;
    std::uint32_t model = no_scene_model, model_vertices = no_scene_model;
    std::uint32_t render_layers = 1;
    bool casts_shadow = false, receives_shadow = false;
    std::uint8_t point_count = 0; // Zero means triangle; otherwise 1..3 actual point vertices in this row.
};
inline std::size_t draw_vertex_count(const std::vector<SceneTriangle>& rows, std::size_t first, std::size_t count) {
    const auto last = rows[first+count-1].point_count;
    return (count-1)*3 + (last ? last : 3);
}
struct SceneTexture {
    int width, height;
    std::vector<Pixel> pixels;
    std::optional<DrawableSpec> drawable{};
    bool camera_capture = false;
    bool camera_resident = false; // An immutable, independently indexed sRGB base texture.
    std::shared_ptr<const std::vector<Frame>> resident_mips{}; // Shared immutable tail; level zero remains above.
    bool diffuse_bake = false; // Digest-verified RGBE data, never a color/legacy lightmap source.
    bool streaming_feedback = false; // Shader sampler only; never shares a camera-only slot.
    std::string web_id{}; // Spatial sampler only. Pixels come from the current web frame, not this scene.
    DrawableFormat drawable_format() const { return drawable ? drawable->format : DrawableFormat::rgba8; }
};

enum class SamplerWrap { repeat, mirrored_repeat, clamp_to_edge, count };
enum class SamplerMag { nearest, linear, count };
enum class SamplerMin {
    nearest, linear, nearest_mipmap_nearest, linear_mipmap_nearest,
    nearest_mipmap_linear, linear_mipmap_linear, count,
};
struct BaseSampler {
    SamplerWrap wrap_s, wrap_t;
    SamplerMin min_filter;
    SamplerMag mag_filter;
};

inline constexpr std::size_t max_toon_bands = 8;

struct ToonBand {
    float min_dot;
    Vec3 color; // Linear RGB multipliers for direct irradiance only.
};

// Scene v4's straight-line RGB expression. Every operand accessible to an
// operation must refer to a prior row; the last row supplies final linear RGB.
// Values are also the instruction tags of the fixed OpenGL shader.
enum class FragmentOp {
    base_color = 0, direct_light = 1, baked_light = 2, normal = 3, constant = 4,
    add = 5, mul = 6, mix = 7, clamp = 8,
};
struct FragmentNode {
    FragmentOp op;
    std::array<int, 3> refs{};
    Vec3 literal{};
};
inline constexpr std::size_t max_fragment_nodes = 16;

inline int fragment_arity(FragmentOp op) {
    switch (op) {
    case FragmentOp::base_color: case FragmentOp::direct_light: case FragmentOp::baked_light:
    case FragmentOp::normal: case FragmentOp::constant: return 0;
    case FragmentOp::add: case FragmentOp::mul: return 2;
    case FragmentOp::mix: return 3;
    case FragmentOp::clamp: return 1;
    }
    return -1;
}

inline void validate_fragment_program(const std::vector<FragmentNode>& nodes) {
    if (nodes.size() > max_fragment_nodes) throw std::invalid_argument("fragment program exceeds 16 nodes");
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        const auto& node = nodes[i];
        const int arity = fragment_arity(node.op);
        if (arity < 0) throw std::invalid_argument("unknown fragment opcode");
        for (int k = 0; k < arity; ++k) {
            if (node.refs[k] < 0 || static_cast<std::size_t>(node.refs[k]) >= i) {
                throw std::invalid_argument("fragment operands must refer to earlier nodes");
            }
        }
        if (node.op == FragmentOp::constant) {
            for (const float c : {node.literal.x, node.literal.y, node.literal.z}) {
                if (!(c >= 0 && c <= 1)) throw std::invalid_argument("fragment constant RGB must be between 0 and 1");
            }
        }
    }
}

struct ToonOutline {
    float thickness; // World-space normal displacement.
    Vec3 color; // Unlit linear RGB.
};

struct ToonInteriorInk {
    float width_px; // Stroke extends this far onto the opted-in side.
    Vec3 color; // Unlit linear RGB.
    float crease_degrees; // Zero disables geometric creases.
    bool material_boundary;
};

struct SceneMaterial {
    std::array<float, 4> base_color{1, 1, 1, 1}; // Linear RGBA factor.
    int base_texture = -1, lightmap = -1; // sRGB UV0 and linear UV2, respectively.
    bool blend = false;
    std::vector<ToonBand> toon_ramp{}; // Empty selects the legacy ramp.
    std::vector<FragmentNode> fragment{}; // Empty preserves the legacy diffuse formula.
    std::optional<ToonOutline> toon_outline;
    std::optional<BaseSampler> base_sampler; // Empty uses the project's default filtering and clamp wrapping.
    std::optional<float> alpha_cutoff; // MASK: discard below effective base alpha, then write opaque depth.
    std::optional<ToonInteriorInk> toon_interior_ink;
    std::optional<std::size_t> ink_source_slot; // Tint clones retain authored material identity.
    std::optional<ShaderProgram> shader;
    int normal_texture = -1; // Linear tangent-space UV0.
    float normal_scale = 1, anisotropy = 0;
    std::array<float, 2> anisotropy_flow{1, 0};
    float roughness = .4f, clearcoat = 0, clearcoat_roughness = .5f;
    std::array<float,4> transmission_tint{}; // Linear RGB, amount.
    float transmission_depth = 0, transmission_boost = 0;
    bool shadow_only = false;
    bool baked_diffuse = false;
    std::array<int,3> diffuse_dims{};
    Vec3 diffuse_min{}, diffuse_max{};
    bool stencil_bits = false;
    bool vertex_color_as_albedo = false;
};

inline unsigned material_mesh_channels(const SceneMaterial& material) {
    return material.vertex_color_as_albedo ? 1u : material.shader ? material.shader->code->vertex_channels : 0u;
}

inline bool uses_fragment_depth(const SceneMaterial& material) {
    return material.shader && material.shader->code && material.shader->code->spatial_fragment_depth;
}

inline bool shadow_composite(const SceneMaterial& material) {
    return material.shadow_only || (material.shader && material.shader->code && material.shader->code->shadow_to_opacity);
}

inline void validate_mask_cutout(const SceneMaterial& material) {
    if (!material.alpha_cutoff) return;
    if (material.blend) throw std::invalid_argument("MASK cutoff cannot be combined with blend");
    if (!(*material.alpha_cutoff >= 0 && std::isfinite(*material.alpha_cutoff))) {
        throw std::invalid_argument("MASK cutoff must be a nonnegative finite float");
    }
}

inline void validate_toon_outline(const SceneMaterial& material) {
    if (!material.toon_outline) return;
    const auto& [thickness, color] = *material.toon_outline;
    if (material.blend || material.alpha_cutoff) throw std::invalid_argument("toon outline requires an opaque material");
    if (!(thickness > 0 && thickness <= 1)) throw std::invalid_argument("toon outline thickness must be in (0,1]");
    for (const float c : {color.x, color.y, color.z}) {
        if (!(c >= 0 && c <= 1)) throw std::invalid_argument("toon outline RGB must be between 0 and 1");
    }
}

inline void validate_toon_interior_ink(const SceneMaterial& material) {
    if (!material.toon_interior_ink) return;
    const auto& [width, color, crease, boundary] = *material.toon_interior_ink;
    if (material.blend || material.alpha_cutoff) throw std::invalid_argument("toon interior ink requires an opaque material");
    if (!(width >= 0.5f && width <= 16)) throw std::invalid_argument("toon interior ink widthPx must be in [0.5,16]");
    if (!(crease == 0 || (crease >= 1 && crease <= 179)) || (!boundary && crease == 0)) {
        throw std::invalid_argument("toon interior ink requires material boundaries or a crease threshold in [1,179]");
    }
    for (const float c : {color.x, color.y, color.z}) {
        if (!(c >= 0 && c <= 1)) throw std::invalid_argument("toon interior ink RGB must be between 0 and 1");
    }
}

inline void validate_toon_ramp(const std::vector<ToonBand>& ramp) {
    if (ramp.empty()) return;
    if (ramp.size() > max_toon_bands) throw std::invalid_argument("toon ramp must contain 1 to 8 bands");
    if (ramp.front().min_dot != -1) throw std::invalid_argument("toon ramp must start at minDot -1");
    float previous = -2;
    for (const auto& band : ramp) {
        if (!(band.min_dot > previous && band.min_dot <= 1)) {
            throw std::invalid_argument("toon ramp minDot values must strictly increase through 1");
        }
        for (const float c : {band.color.x, band.color.y, band.color.z}) {
            if (!(c >= 0 && c <= 1)) throw std::invalid_argument("toon ramp RGB must be between 0 and 1");
        }
        previous = band.min_dot;
    }
}
inline constexpr float max_directional_light_angular_diameter_degrees = 90;
enum class SceneLightKind : std::uint8_t { Directional, Omni, Spot };
struct SceneLight {
    Vec3 direction{-0.4f, 0.3f, 0.8660254f}; // Toward a directional source; out of a spot source.
    Vec3 color{1, 1, 1}; // Linear RGB.
    float intensity = 1;
    float angular_diameter_degrees = 0;
    SceneLightKind kind = SceneLightKind::Directional;
    Vec3 position{};
    float range = 5, decay = 1;
    float spot_angle_degrees = 45, spot_attenuation = 1;
    bool shadows = false;
    std::string id;
};
struct SkyProgram : ShaderProgram {};

struct SceneCameraTexture {
    std::size_t slot;
    Camera camera;
};

inline constexpr int room_reflection_tile=64, room_reflection_levels=8;
inline constexpr std::size_t max_room_reflections=4;
struct RoomReflection {
    std::string id;
    Vec3 lower,upper;
    std::size_t texture;
};

struct RenderScene {
    std::vector<SceneTexture> textures;
    std::vector<SceneMaterial> materials;
    std::vector<SceneTriangle> triangles; // Source order preserved, including under depth sorting.
    std::vector<SceneCameraTexture> camera_textures;
    SceneLight light;
    std::vector<SceneLight> additional_lights;
    // Populated only for shader geometry. Keep ordinary world vertices for
    // existing renderers, admission and rigid interaction.
    std::vector<SceneModel> models;
    std::vector<std::array<SceneModelVertex, 3>> model_vertices;
    // Immutable draw-corner order (triangle/point row * 3 + corner).
    // A lane without authored non-default data owns no CPU or GPU array.
    std::array<std::vector<MeshChannelValue>,float_mesh_channel_count> vertex_channels;
    // Original UINT16 palette indices and UNORM16 weights, independent of pose.
    std::array<std::vector<SkinChannelValue>,2> skin_channels;

    struct ChannelView { const void* values; std::size_t count; };
    ChannelView mesh_channel(unsigned lane) const {
        if (lane<float_mesh_channel_count) return {vertex_channels[lane].data(),vertex_channels[lane].size()};
        const auto& skin=skin_channels[lane-bone_indices_lane];
        return {skin.data(),skin.size()};
    }
    std::optional<SkyProgram> sky;
    std::vector<RoomReflection> reflection_probes;
    std::optional<AmbientEnvironment> ambient; // Build-time global/project fields; selected camera may override.
    bool ambient_inherited = false; // Camera-only configuration must not opt siblings into builtin sky lighting.
    std::optional<FogScene> fog;
    std::vector<TextureBlitPass> texture_blits;
    std::vector<ShaderUniform> shader_globals; // Project defaults/current values, never stored in local host slots.
    float shader_time = 0; // Deterministic host timestamp in seconds; offline default is time zero.
    std::vector<ParticleEmitter> particles;
    std::vector<ParticleCollisionModel> particle_collision_models;
    std::vector<ParticleCollisionPose> particle_collision_pose;
    std::vector<ParticleDrawMesh> particle_draw_meshes;
    std::uint32_t particle_tick = 0;
    // Worker-private contract. Nonzero means the same indexed topology, UVs,
    // visibility, program bindings and model transforms for the session. Only
    // pose streams change (new serial), never inferred from buffer addresses.
    std::uint64_t retained_pose_serial = 0;
    // Optional shader-local overlay, borrowed until the worker replaces its
    // immutable packet. The base draw remains valid at the initial pose.
    struct PoseVertex { SceneModelVertex world, local; };
    struct PoseSpan {
        std::size_t first, count;
        const std::array<std::size_t,3>* triangles;
        const PoseVertex* vertices;
        std::size_t vertex_count;
    };
    std::vector<PoseSpan> shader_pose;
};
inline bool has_shadow_composite(const RenderScene& scene) {
    return std::any_of(scene.materials.begin(),scene.materials.end(),shadow_composite);
}
inline bool has_skin_diffusion(const RenderScene& scene) {
    return std::any_of(scene.materials.begin(),scene.materials.end(),[](const SceneMaterial& m) {
        return m.shader && m.shader->code->spatial_skin_diffusion;
    });
}
inline bool has_camera_resident_textures(const RenderScene& scene) {
    return std::any_of(scene.textures.begin(),scene.textures.end(),[](const auto& t){return t.camera_resident;});
}
inline bool has_fragment_depth(const RenderScene& scene) {
    return std::any_of(scene.materials.begin(),scene.materials.end(),uses_fragment_depth);
}

inline void validate_fragment_depth_scene(const RenderScene& scene,bool temporal = false) {
    if (!has_fragment_depth(scene)) return;
    if (temporal || scene.fog)
        throw std::invalid_argument("authored fragment DEPTH does not support temporal AA or volume fog");
    for (const auto& row:scene.triangles) if (row.material<scene.materials.size() &&
        uses_fragment_depth(scene.materials[row.material]) && (row.point_count || row.casts_shadow || row.receives_shadow))
        throw std::invalid_argument("authored fragment DEPTH requires triangles without castShadow or receiveShadow");
}

inline bool has_spatial_sample_coverage(const RenderScene& scene) {
    return std::any_of(scene.materials.begin(),scene.materials.end(),[](const auto& m) {
        return m.shader && m.shader->code && m.shader->code->spatial_color.sample_coverage();
    });
}

inline void validate_spatial_color_scene(const RenderScene& scene, unsigned samples=0, bool temporal=false) {
    for (const auto& m : scene.materials) if (m.shader && m.shader->code) {
        const auto& code=*m.shader->code;
        if (scene.fog && code.spatial_color.blend!=SpatialBlend::Mix)
            throw std::invalid_argument("non-mix spatial blend modes do not support volume fog");
    }
    if (!has_spatial_sample_coverage(scene)) return;
    if (samples==1) throw std::invalid_argument("spatial alpha-to-coverage requires explicitly enabled MSAA");
    if (temporal || scene.fog || !scene.particles.empty() ||
        std::any_of(scene.triangles.begin(),scene.triangles.end(),[](const auto& row){return row.point_count!=0;}))
        throw std::invalid_argument("spatial alpha-to-coverage does not support temporal AA, fog, particles, or point meshes");
    for (const auto& material : scene.materials) {
        const auto* code=material.shader?material.shader->code.get():nullptr;
        if (material.toon_outline || shadow_composite(material) || (code &&
            (code->spatial_color.blend!=SpatialBlend::Mix || code->stencil.op!=SpatialStencilOp::None ||
             code->spatial_depth_prepass_alpha || code->spatial_depth_test_disabled || code->spatial_depth_test_inverted ||
             code->spatial_fragment_depth || code->spatial_wireframe || code->spatial_skin_diffusion ||
             code->reads_screen() || code->reads_depth() || code->reads_normal_roughness())))
            throw std::invalid_argument("spatial alpha-to-coverage needs a compatible color/ownership pass; incompatible material effects present");
    }
}
struct SceneAsset { RenderScene scene; Camera camera; CanvasScene canvas; };

inline constexpr std::size_t max_scene_textures = 1024, max_scene_materials = 65'536;
inline constexpr std::size_t max_scene_triangles = 1'000'000;
inline constexpr std::size_t max_scene_lights = 8;
inline constexpr int max_texture_extent = 8192;
// Independent of the output framebuffer and the smaller dynamic texture budgets.
inline constexpr std::uint64_t max_scene_texture_pixels = 67'108'864;
inline constexpr int max_resident_texture_extent = 2048;
inline constexpr std::size_t max_resident_textures = 32;
inline constexpr std::size_t max_camera_textures = 4;
inline constexpr int max_camera_texture_extent = 1024;
inline constexpr std::size_t max_camera_texture_pixels = 1'048'576;

namespace packed { struct Geometry; }
SceneAsset read_scene(const std::filesystem::path& path,
                      const AuthorizedShaderAssets* authorized_shaders = nullptr,
                      std::optional<std::string_view> verified_scene = std::nullopt,
                      std::shared_ptr<const packed::Geometry> geometry = {});

} // namespace domiro
