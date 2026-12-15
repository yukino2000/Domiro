// SPDX-License-Identifier: MIT
#pragma once
#include "skeleton_animation.hpp"
#include "../runtime/shader_uniform_type.hpp"
#include <string>
#include <string_view>
#include <variant>

namespace domiro::animation {

enum class PropertyKind { ModelRotation, ModelPosition, ModelScale, MaterialOpacity, PanelPosition, PanelScale, PanelRotation,
                          MaterialUniform, ShaderUniform, CanvasLightPosition, CanvasLightEnabled,
                          CanvasOccluderPosition, CanvasOccluderEnabled, LightPosition, LightDirection, CameraView };
enum class PropertyShaderHost { Material, FogVolume, Sky, CanvasItem, PanelNode, ParticleEmitter, TextureBlit, Global };
std::string_view shaderHostSelector(PropertyShaderHost host);
inline constexpr double maxPanelPositionDip = 16384, maxPanelScale = 8, maxPanelRotationDegrees = 360000;
struct PropertyModelTarget {
    std::size_t triangleOffset, triangleCount;
    std::array<double,3> pivot;
    // Row-major world-space linear maps: basis = parentBasis * rest rotation.
    std::array<double,9> basis, parentBasis, inverseBasis;
};
struct PropertyMaterialTarget { std::size_t slot; };
struct PropertyUniformTarget {
    std::size_t slot, components;
    std::string name, instance; // Empty instance means the shared resource.
    PropertyShaderHost host = PropertyShaderHost::Material;
    std::string node;
    ShaderScalar scalar = ShaderScalar::Float;
    std::size_t columns = 1;
};
struct PropertyUniformValue {
    std::array<double,16> data{}; // Compact column-major for matrices.
    using Bools = std::array<bool,4>;
    using Ints = std::array<std::int32_t,4>;
    using UInts = std::array<std::uint32_t,4>;
    std::variant<std::monostate,Bools,Ints,UInts> discrete;
};
struct PropertyPanelTarget { bool travel; std::string node; };
struct PropertyCanvasTarget {};
struct PropertyLightTarget {};
struct PropertyCameraTarget { bool perspective; };
struct CameraPose {
    std::array<double,3> focus;
    Quaternion rotation;
    double distance, size;
};
inline bool canvasVisibility(PropertyKind k) {
    return k==PropertyKind::CanvasLightEnabled || k==PropertyKind::CanvasOccluderEnabled;
}
struct PropertyTarget {
    PropertyKind kind;
    std::string id;
    std::variant<PropertyModelTarget,PropertyMaterialTarget,PropertyPanelTarget,PropertyUniformTarget,PropertyCanvasTarget,PropertyLightTarget,PropertyCameraTarget> metadata;
};
using PropertyValue = std::variant<Quaternion,double,std::array<double,2>,std::array<double,3>,PropertyUniformValue,CameraPose>;

class PropertyClip {
public:
    std::string_view id() const noexcept { return id_; }
    double duration() const noexcept { return duration_; }
    const std::vector<PropertyTarget>& targets() const noexcept { return targets_; }

    // Caller owns its clock and output. Results align with targets() in
    // authored order. Clamp includes the endpoint; Loop wraps to the start.
    void sample(double seconds, Playback mode, std::vector<PropertyValue>& output) const;

private:
    template<class T> struct Channel { std::vector<Key<T>> keys; bool step; };
    using Track = std::variant<Channel<Quaternion>,Channel<double>,Channel<std::array<double,2>>,
                               Channel<std::array<double,3>>,Channel<PropertyUniformValue>,Channel<CameraPose>>;
    PropertyClip() = default;
    std::string id_;
    double duration_ = 0;
    std::vector<PropertyTarget> targets_;
    std::vector<Track> tracks_;
    friend std::vector<PropertyClip> parsePropertyClips(std::string_view arrayJson);
};

// Parse the compiled propertyClips array (omit the manifest field when absent).
// Scene-wide target existence and writer ownership are checked by the player.
std::vector<PropertyClip> parsePropertyClips(std::string_view arrayJson);
// The same validators used for authored keys, for scoped runtime access.
PropertyTarget parsePropertyTarget(std::string_view json);
PropertyValue parsePropertyValue(const PropertyTarget&, const double* components, std::size_t count);
PropertyValue parsePropertyValue(const PropertyTarget&, const bool* components, std::size_t count);
PropertyUniformValue parseUniformValue(const PropertyUniformTarget&,std::string_view json);

} // namespace domiro::animation
