// SPDX-License-Identifier: MIT
#pragma once
#include "../runtime/scene.hpp"
#include "scene_hierarchy.hpp"
#include "property_clip.hpp"
#include "shader_uniform_access.hpp"

namespace domiro::player {

// Slots and schemas are fixed at admission: material uniforms are shared,
// while instance uniforms keep their own default/value on each clone.
class MaterialUniformBindings {
    using Key = std::pair<std::size_t,std::string>; // original material, occurrence
    std::size_t original_ = 0;
    std::map<Key,std::size_t> clones_;
    std::set<std::size_t> slots_;

    static std::size_t uniformIndex(const SceneMaterial& material, std::string_view name) {
        check(material.shader.has_value(), "property uniform requires a material shader");
        return reflectedUniform(material.shader->uniforms,name);
    }

public:
    struct Binding { std::size_t source, material, uniform; };

    bool uses(std::size_t slot) const { return slots_.count(slot) != 0; }
    bool hasOverrides(std::size_t slot) const {
        const auto it = clones_.lower_bound({slot,{}});
        return it != clones_.end() && it->first.first == slot;
    }

    Binding bind(RenderScene& scene, const SceneHierarchy& hierarchy, const animation::PropertyUniformTarget& t) {
        if (!original_) original_ = scene.materials.size();
        check(t.slot > 0 && t.slot < original_, "property uniform requires an original material slot");
        const auto uniform = uniformIndex(scene.materials[t.slot], t.name);
        const auto& uniforms = scene.materials[t.slot].shader->uniforms;
        check(t.components==uniforms[uniform].components && t.scalar==uniforms[uniform].scalar && t.columns==uniforms[uniform].columns,
              "property uniform type differs from shader declaration");
        check(uniforms[uniform].scope == (t.instance.empty() ? ShaderUniformScope::Material : ShaderUniformScope::Instance),
              "property uniform scope differs from shader declaration");
        if (t.instance.empty()) {
            check(uses(t.slot) || std::any_of(scene.triangles.begin(),scene.triangles.end(),[&](const auto& tri) {
                return tri.material == t.slot;
            }), "property uniform material is not rendered");
            slots_.insert(t.slot);
            return {t.slot,t.slot,uniform};
        }
        const Key key{t.slot,t.instance};
        if (const auto found = clones_.find(key); found != clones_.end())
            return {t.slot,found->second,uniform};
        const auto* node = hierarchy.find(t.instance);
        check(node && node->count && node->offset <= scene.triangles.size() &&
              node->count <= scene.triangles.size() - node->offset, "invalid property uniform occurrence");
        const auto last = scene.triangles.begin() + node->offset + node->count;
        const auto first = std::find_if(scene.triangles.begin() + node->offset, last, [&](const auto& tri) {
            return tri.material == t.slot;
        });
        check(first != last, "material is not rendered in the selected uniform occurrence");
        check(scene.materials.size() < max_scene_materials,"too many materials after shader uniform overrides");
        slots_.insert(t.slot);
        auto material = scene.materials[t.slot];
        material.ink_source_slot = t.slot;
        const auto it = clones_.emplace(key,scene.materials.size()).first;
        try { scene.materials.push_back(std::move(material)); }
        catch (...) { clones_.erase(it); throw; }
        for (auto i = first; i != last; ++i) if (i->material == t.slot) i->material = it->second;
        return {t.slot,it->second,uniform};
    }

    animation::PropertyUniformValue read(const RenderScene& scene, Binding b) const {
        const auto& uniform=scene.materials[b.material].shader->uniforms[b.uniform];
        return readUniform(uniform.value.slots.data(),uniform.components,uniform.scalar,uniform.columns);
    }

    bool write(RenderScene& scene, Binding b, const animation::PropertyUniformValue& v) {
        const auto assign = [&](std::size_t slot) {
            auto& uniform=scene.materials[slot].shader->uniforms[b.uniform];
            return writeUniform(uniform.value.slots.data(),uniform.components,uniform.scalar,uniform.columns,v);
        };
        bool dirty = assign(b.material);
        if (b.material == b.source)
            for (auto it = clones_.lower_bound({b.source,{}}); it != clones_.end() && it->first.first == b.source; ++it)
                dirty |= assign(it->second);
        return dirty;
    }

    void loadOverrides(const Json& manifest, SceneAsset* asset, const SceneHierarchy& hierarchy) {
        const auto rows = manifest.find("materialUniformOverrides");
        if (rows == manifest.end()) return;
        check(asset && rows->is_array() && !rows->empty() && rows->size() <= 4096, "invalid materialUniformOverrides");
        auto& scene = asset->scene;
        std::set<Key> seen;
        for (const auto& row : *rows) {
            keys(row,{"instance","slot","uniforms"});
            const auto instance = grip_detail::selector(row.at("instance"));
            const auto slot = grip_detail::index(row.at("slot"));
            check(slot > 0 && slot < (original_ ? original_ : scene.materials.size()),"invalid shader uniform override slot");
            check(seen.emplace(slot,instance).second,"duplicate shader uniform override occurrence and material");
            const auto& uniforms = row.at("uniforms");
            check(uniforms.is_object() && !uniforms.empty(),"expected named material uniform overrides");
            for (const auto& [name, raw] : uniforms.items()) {
                const auto index = uniformIndex(scene.materials[slot], name);
                const auto& u=scene.materials[slot].shader->uniforms[index];
                const animation::PropertyUniformTarget target{slot,u.components,name,instance,
                    animation::PropertyShaderHost::Material,{},u.scalar,u.columns};
                const auto sample=animation::parseUniformValue(target,raw.dump());
                write(scene,bind(scene,hierarchy,target),sample);
            }
        }
    }
};
} // namespace domiro::player
