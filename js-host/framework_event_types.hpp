// SPDX-License-Identifier: MIT
#pragma once
#include "input_keys.hpp"
#include <string_view>
#include <optional>
#include <string>
#include <tuple>
namespace domiro::behavior {
enum class FrameworkEvent { none, action, animation, property, panel, connection, message, inputPointer, inputKey, webMessage };
inline FrameworkEvent frameworkEvent(std::string_view type) noexcept {
    if(type=="action.started"||type=="action.completed"||type=="action.interrupted"||type=="action.cancelled"||type=="action.failed")return FrameworkEvent::action;
    if(type=="animation.started"||type=="animation.completed"||type=="animation.interrupted")return FrameworkEvent::animation;
    if(type=="property.started"||type=="property.completed"||type=="property.interrupted")return FrameworkEvent::property;
    if(type=="panel.shown"||type=="panel.hidden")return FrameworkEvent::panel;
    if(type=="connection.changed")return FrameworkEvent::connection;
    if(type=="input.pointer")return FrameworkEvent::inputPointer;
    if(type=="input.key")return FrameworkEvent::inputKey;
    if(type=="web.message")return FrameworkEvent::webMessage;
    if(type.substr(0,8)=="message.")return FrameworkEvent::message;
    return FrameworkEvent::none;
}
inline bool reservedFrameworkEventType(std::string_view type) noexcept {
    return type.substr(0,6)=="input." || frameworkEvent(type)!=FrameworkEvent::none;
}
using FrameworkEventKey = std::tuple<std::string,std::string,std::string>;
inline bool validInputComponentId(std::string_view id) noexcept {
    return !id.empty() && id.size()<=96 &&
           id.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.:-")==id.npos;
}
inline bool validWebPageId(std::string_view id) noexcept {
    return validInputComponentId(id); // Both are portable, case-sensitive surface identifiers.
}
template<class Json> std::optional<FrameworkEventKey> frameworkEventKey(std::string_view type,const Json& data) {
    const auto field=[&](const char* key){return data.at(key).template get<std::string>();};
    switch(frameworkEvent(type)){
        case FrameworkEvent::action:return FrameworkEventKey(type,field("action"),std::string{});
        case FrameworkEvent::animation:return FrameworkEventKey(type,field("instance"),field("clip"));
        case FrameworkEvent::property:return FrameworkEventKey(type,field("clip"),std::string{});
        case FrameworkEvent::panel:return FrameworkEventKey(type,field("panel"),std::string{});
        case FrameworkEvent::inputPointer:{
            const auto part=data.find("component");
            if(part==data.end())return FrameworkEventKey(type,field("surface"),std::string{});
            if(!part->is_string())return std::nullopt;
            const auto& component=part->template get_ref<const std::string&>();
            if(!validInputComponentId(component))
                return std::nullopt;
            return FrameworkEventKey(type,field("surface"),component);
        }
        case FrameworkEvent::inputKey:
            if(data.contains("component"))return std::nullopt;
            return FrameworkEventKey(type,field("surface"),canonicalInputKey(field("key")));
        case FrameworkEvent::webMessage:{
            const auto page=data.find("page");
            if(page==data.end()||!page->is_string())return std::nullopt;
            const auto& id=page->template get_ref<const std::string&>();
            if(!validWebPageId(id))return std::nullopt;
            return FrameworkEventKey(type,id,std::string{});
        }
        case FrameworkEvent::connection:case FrameworkEvent::message:return FrameworkEventKey(type,std::string{},std::string{});
        default:return std::nullopt;
    }
}
inline std::optional<FrameworkEventKey> frameworkInputAnyKey(const FrameworkEventKey& key) {
    const auto& [type,surface,code]=key;
    if(type!="input.key" || !validInputKeyCode(code)) return std::nullopt;
    return FrameworkEventKey(type,surface,"Any");
}
}
