// SPDX-License-Identifier: MIT
#pragma once
#include "../runtime/scene_shader.hpp"
#include "property_clip.hpp"
#include <algorithm>
#include <functional>
#include <limits>
#include <utility>

namespace domiro::player {

inline std::size_t reflectedUniform(const std::vector<ShaderUniform>& uniforms, std::string_view name) {
    const auto it = std::find_if(uniforms.begin(), uniforms.end(), [&](const auto& u) { return u.name == name; });
    if (it == uniforms.end()) throw std::invalid_argument("property uniform name not declared by shader");
    return std::size_t(it - uniforms.begin());
}

inline float uniformComponent(double n) {
    if (!std::isfinite(n) || std::abs(n) > std::numeric_limits<float>::max())
        throw std::invalid_argument("shader uniform outside binary32 range");
    return static_cast<float>(n);
}

// Used by both authored clips and explicitly granted runtime property access.
inline animation::PropertyUniformValue readUniform(const ShaderSlot* slots,std::size_t width,ShaderScalar scalar,std::size_t columns) {
    const auto& value=slots[0];
    if (scalar==ShaderScalar::Bool) {
        animation::PropertyUniformValue::Bools lanes{};
        for(std::size_t i=0;i<width;++i) lanes[i]=value.integer(i)!=0;
        return {{},lanes};
    }
    if (scalar==ShaderScalar::Int) {
        animation::PropertyUniformValue::Ints lanes{};
        for(std::size_t i=0;i<width;++i) lanes[i]=value.integer(i);
        return {{},lanes};
    }
    if (scalar==ShaderScalar::UInt) {
        animation::PropertyUniformValue::UInts lanes{};
        for(std::size_t i=0;i<width;++i) lanes[i]=value.unsigned_integer(i);
        return {{},lanes};
    }
    animation::PropertyUniformValue result;
    for(std::size_t col=0;col<columns;++col)for(std::size_t row=0;row<width;++row)
        result.data[col*width+row]=slots[col].real(row);
    return result;
}
inline bool writeUniform(ShaderSlot* dst,std::size_t width,ShaderScalar scalar,std::size_t columns,const animation::PropertyUniformValue& sample) {
    ShaderParameterValue next;
    auto& packed=next.slots[0];
    if (width<1 || width>4 || columns<1 || columns>4) throw std::logic_error("invalid bound uniform shape");
    if (scalar==ShaderScalar::Bool) {
        const auto& lanes=std::get<animation::PropertyUniformValue::Bools>(sample.discrete);
        for(std::size_t i=0;i<width;++i) packed.set_integer(lanes[i],i);
    } else if (scalar==ShaderScalar::Int) {
        const auto& lanes=std::get<animation::PropertyUniformValue::Ints>(sample.discrete);
        for(std::size_t i=0;i<width;++i) packed.set_integer(lanes[i],i);
    } else if (scalar==ShaderScalar::UInt) {
        const auto& lanes=std::get<animation::PropertyUniformValue::UInts>(sample.discrete);
        for(std::size_t i=0;i<width;++i) packed.set_unsigned_integer(lanes[i],i);
    } else {
        if (!std::holds_alternative<std::monostate>(sample.discrete))
            throw std::logic_error("invalid bound uniform type");
        for(std::size_t col=0;col<columns;++col)for(std::size_t row=0;row<width;++row)
            next.set_real(row,uniformComponent(sample.data[col*width+row]),col);
    }
    if (std::equal(next.slots.begin(),next.slots.begin()+columns,dst)) return false;
    std::copy_n(next.slots.begin(),columns,dst);
    return true;
}

// The presentation owner registers stable program storage before binding.
// Bytecode may be shared by any number of host objects; values never are.
class ShaderHostUniformBindings {
    using Host = animation::PropertyShaderHost;
    using Key = std::tuple<Host,std::string,std::string>;
    struct Entry {
        const std::vector<ShaderUniform>* declarations;
        std::vector<ShaderUniform>* editable;
        ShaderValues* packed;
        std::function<void()> changed;
        std::size_t destination;
    };
    std::map<Key,Entry> hosts_;

    void insert(Host host, std::string id, std::string node, const std::vector<ShaderUniform>& declarations,
                std::vector<ShaderUniform>* editable, ShaderValues* packed, std::function<void()> changed) {
        if (packed && shader_slot_offset(declarations,declarations.size()) > packed->size())
            throw std::invalid_argument("shader host uniform slot limit exceeded");
        if (!hosts_.try_emplace({host,std::move(id),std::move(node)},
                Entry{&declarations,editable,packed,std::move(changed),hosts_.size()}).second)
            throw std::invalid_argument("duplicate shader property host ID");
    }

public:
    struct Binding {
        ShaderSlot* values;
        ShaderScalar scalar;
        std::size_t width, columns, destination;
        const std::function<void()>* changed;

        animation::PropertyUniformValue read() const { return readUniform(values,width,scalar,columns); }
        bool write(const animation::PropertyUniformValue& sample) const {
            const bool dirty=writeUniform(values,width,scalar,columns,sample);
            if (dirty && *changed) (*changed)();
            return dirty;
        }
    };

    void add(Host host, std::string id, std::vector<ShaderUniform>& uniforms, std::function<void()> changed={}) {
        insert(host,std::move(id),{},uniforms,&uniforms,nullptr,std::move(changed));
    }
    void addPacked(Host host, std::string id, std::string node, const std::vector<ShaderUniform>& declarations,
                   ShaderValues& values, std::function<void()> changed) {
        insert(host,std::move(id),std::move(node),declarations,nullptr,&values,std::move(changed));
    }
    Binding bind(const std::string& id, const animation::PropertyUniformTarget& target) const {
        const auto found=hosts_.find({target.host,id,target.node});
        if (found==hosts_.end()) throw std::invalid_argument("unknown shader property host");
        const auto& host=found->second;
        const auto slot=reflectedUniform(*host.declarations,target.name);
        const auto& u=(*host.declarations)[slot];
        if (u.components!=target.components || u.scalar!=target.scalar || u.columns!=target.columns)
            throw std::invalid_argument("property uniform type differs from shader declaration");
        checkScope(target.host,u.scope);
        auto* value=host.packed?host.packed->data()+shader_slot_offset(*host.declarations,slot):
                                (*host.editable)[slot].value.slots.data();
        return {value,u.scalar,u.components,u.columns,host.destination,&host.changed};
    }
private:
    static void checkScope(Host kind, ShaderUniformScope scope) {
        const bool canvas=kind==Host::CanvasItem || kind==Host::PanelNode;
        if (kind==Host::Global ? scope!=ShaderUniformScope::Global :
                (scope!=ShaderUniformScope::Material && !(canvas && scope==ShaderUniformScope::Instance)))
            throw std::invalid_argument("property uniform scope differs from shader declaration");
    }
};
} // namespace domiro::player
