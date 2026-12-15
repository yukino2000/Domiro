// SPDX-License-Identifier: MIT
#pragma once

#include "../runtime/scene.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <functional>
#include <iterator>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace domiro::player {

// One registry per scene. Prepare all selectors before opening the renderer;
// triangle order and the material inventory must stay structurally stable afterward.
class MaterialTints {
    using Rgb = std::array<float, 3>;
    struct Tint {
        std::size_t material;
        Rgb compiled;
    };
    struct Occurrence {
        std::size_t offset, end;
        std::map<std::size_t, Tint> slots;
    };
    std::optional<std::size_t> original_materials_;
    std::map<std::string, Occurrence, std::less<>> occurrences_;
    std::map<std::size_t, std::size_t> ranges_; // start -> exclusive end, disjoint

    static Rgb rgb_of(const SceneMaterial& material) {
        const auto& rgba = material.base_color;
        return {rgba[0], rgba[1], rgba[2]};
    }

public:
    void prepare(RenderScene& scene, std::string_view instance, std::size_t slot,
                 std::size_t offset, std::size_t count) {
        if (instance.empty() || !count || offset > scene.triangles.size() || count > scene.triangles.size() - offset) {
            throw std::invalid_argument("invalid material tint occurrence range");
        }
        const auto original_count = original_materials_.value_or(scene.materials.size());
        if (slot >= original_count || slot >= scene.materials.size()) {
            throw std::invalid_argument("material tint requires an original material slot");
        }
        const auto end = offset + count;
        auto owner = occurrences_.find(instance);
        const bool new_owner = owner == occurrences_.end();
        if (new_owner) {
            const auto next = ranges_.lower_bound(offset);
            if ((next != ranges_.end() && next->first < end) ||
                (next != ranges_.begin() && std::prev(next)->second > offset)) {
                throw std::invalid_argument("material tint occurrence ranges overlap");
            }
        } else {
            if (owner->second.offset != offset || owner->second.end != end) {
                throw std::invalid_argument("material tint occurrence has conflicting ranges");
            }
            if (owner->second.slots.find(slot) != owner->second.slots.end()) return;
        }
        if (scene.materials.size() >= max_scene_materials) {
            throw std::invalid_argument("too many materials after instance tints");
        }
        const auto last = scene.triangles.begin() + end;
        const auto first = std::find_if(scene.triangles.begin() + offset, last,
                                        [slot](const SceneTriangle& t) { return t.material == slot; });
        if (first == last) throw std::invalid_argument("material tint slot does not occur in this instance");

        auto material = scene.materials[slot];
        material.ink_source_slot = slot;
        const Tint tint{scene.materials.size(), rgb_of(material)};
        // Finish every fallible insertion before redirecting triangles.
        if (new_owner) {
            owner = occurrences_.emplace(std::string(instance), Occurrence{offset, end, {}}).first;
        }
        try {
            if (new_owner) ranges_.emplace(offset, end);
            owner->second.slots.emplace(slot, tint);
            scene.materials.push_back(std::move(material));
        } catch (...) {
            if (new_owner) {
                ranges_.erase(offset);
                occurrences_.erase(owner);
            } else {
                owner->second.slots.erase(slot);
            }
            throw;
        }
        original_materials_ = original_count;
        for (auto it = first; it != last; ++it) if (it->material == slot) it->material = tint.material;
    }

    bool apply(RenderScene& scene, std::string_view instance, std::size_t slot,
               const std::optional<std::array<float, 3>>& rgb) const {
        const auto owner = occurrences_.find(instance);
        if (owner == occurrences_.end()) throw std::invalid_argument("unknown material tint occurrence");
        const auto selected = owner->second.slots.find(slot);
        if (selected == owner->second.slots.end()) throw std::invalid_argument("unknown material tint slot");
        const auto& tint = selected->second;
        const auto& next = rgb ? *rgb : tint.compiled;
        for (float v : next) if (!(v >= 0.0f && v <= 1.0f)) throw std::invalid_argument("material tint RGB must be in [0,1]");
        auto& material = scene.materials.at(tint.material);
        if (rgb_of(material) == next) return false;
        std::copy(next.begin(), next.end(), material.base_color.begin());
        return true;
    }
};

} // namespace domiro::player
