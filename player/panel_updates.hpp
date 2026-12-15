// SPDX-License-Identifier: MIT
#pragma once

#include "json.hpp"
#include "panel_data.hpp"
#include "popup.hpp"

#include <algorithm>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace domiro::player {

struct ChildUpdate {
    enum class Op { Put, Remove, Set, Append };
    Op op;
    std::string target, key, field, text;
};
using PanelPatch = std::variant<panel::Mutation, ChildUpdate>;

class PanelUpdate {
public:
    std::string action, marker, panel;

    // Called during the borrowing marker callback. Only these bounded values
    // are copied; the resulting mutation owns its strings across threads.
    std::optional<PanelPatch> project(const nlohmann::json& validated_args) const {
        if (!validated_args.is_object()) return std::nullopt;
        const auto field = [&](const std::string& name) -> const std::string* {
            auto it = validated_args.find(name);
            return it == validated_args.end() ? nullptr : it->get_ptr<const std::string*>();
        };
        if (kind_ == Kind::SetPresence) {
            const auto* value = field(state_arg_);
            if (!value) return std::nullopt;
            const auto state = panel::parse_presence(*value);
            if (!state) return std::nullopt;
            return panel::Mutation{panel::SetPresence{target_, *state}};
        }
        const auto* text = text_arg_.empty() ? nullptr : field(text_arg_);
        if (!text_arg_.empty() && (!text || !(selectable_ ? panel::valid_selectable_text(*text) : panel::valid_display(*text)))) return std::nullopt;
        if (child_op_) {
            const auto* key = field(key_arg_);
            if (!key || !panel::valid_key(*key)) return std::nullopt;
            return ChildUpdate{*child_op_, target_, *key, child_field_, text ? *text : std::string{}};
        }
        if (kind_ == Kind::SetText) return panel::Mutation{panel::SetText{target_, *text}};
        return panel::Mutation{panel::AppendNodeText{target_, *text}};
    }

private:
    enum class Kind { SetText, AppendText, SetPresence };
    Kind kind_{};
    std::string target_, text_arg_, key_arg_, state_arg_;
    std::optional<ChildUpdate::Op> child_op_;
    std::string child_field_;
    bool selectable_ = false;
    PanelUpdate() = default;
    friend PanelUpdate parse_panel_update(const nlohmann::json&, const nlohmann::json&, const panel::Definition&);
};

// Resolve selected_tool by action and definition by the exact panel instance
// ID before calling. Definition::id may differ from the instance ID.
inline PanelUpdate parse_panel_update(const nlohmann::json& row, const nlohmann::json& selected_tool,
                                      const panel::Definition& definition) {
    using Json = nlohmann::json;
    const auto require = [](bool valid, const char* error) { if (!valid) throw std::invalid_argument(error); };
    const auto get = [](const Json& object, const char* name) -> const Json& {
        static const Json absent;
        const auto it = object.find(name);
        return it == object.end() ? absent : *it;
    };
    const auto bounded = [&](const char* name, std::size_t max) -> const std::string& {
        const auto* value = get(row, name).get_ptr<const std::string*>();
        require(value && !value->empty() && value->size() <= max && value->find('\0') == std::string::npos,
                "invalid panel.update string field");
        return *value;
    };
    require(row.is_object() && row.size() >= 7 && row.size() <= 10 && get(row, "op") == "panel.update",
            "invalid panel.update declaration");
    PanelUpdate update;
    update.action = bounded("action", 128);
    update.marker = bounded("marker", 256);
    update.panel = bounded("panel", 96);
    require(update.panel.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.:") == std::string::npos,
            "invalid panel.update panel ID");
    update.target_ = bounded("target", 128);
    require(panel::valid_key(update.target_), "invalid panel.update target ID");
    const auto& mutation = get(row, "mutation");
    const bool set = mutation == "setText";
    const bool presence = mutation == "setPresence";
    const bool append = mutation == "appendText";
    const bool create_child = mutation == "putChild", remove_child = mutation == "removeChild";
    const bool child_text = row.contains("node");
    require(set || append || presence || create_child || remove_child, "invalid panel.update mutation");
    require(!child_text || (set || append), "child node field requires setText or appendText");
    for (auto it = row.begin(); it != row.end(); ++it) {
        const auto& name = it.key();
        require(name == "action" || name == "marker" || name == "op" || name == "panel" || name == "target" || name == "mutation" ||
                ((set || append) && name == "textArg") ||
                ((child_text || create_child || remove_child) && name == "keyArg") ||
                (child_text && name == "node") || (create_child && name == "template") ||
                (presence && name == "stateArg"),
                "unexpected panel.update field");
    }
    update.kind_ = presence ? PanelUpdate::Kind::SetPresence : set ? PanelUpdate::Kind::SetText : PanelUpdate::Kind::AppendText;
    const auto entry = std::find_if(definition.nodes.begin(), definition.nodes.end(), [&](const auto& node){return node.id == update.target_;});
    require(entry != definition.nodes.end(), "unknown panel.update target");
    if (create_child || remove_child || child_text) {
        require(entry->scroll.has_value(), "keyed child mutation requires a scrollList");
        using C = ChildUpdate::Op;
        update.child_op_ = create_child ? C::Put : remove_child ? C::Remove : set ? C::Set : C::Append;
        if (create_child) {
            update.child_field_ = bounded("template", 128);
            require(entry->templates.count(update.child_field_) != 0, "unknown child template");
        }
        if (child_text) {
            update.child_field_ = bounded("node", 128);
            bool valid = false;
            for (const auto& [name, shape] : entry->templates) {
                (void)name;
                for (const auto& node : shape->nodes)
                    if (node.id == update.child_field_ && node.kind == panel::Kind::Text && (set || node.selectable)) {
                        valid = true;
                        update.selectable_ |= node.selectable;
                    }
            }
            require(valid, "unknown or incompatible text node in scrollList templates");
        }
    } else if (presence) {
        require(panel::can_set_presence(*entry), "unknown or incompatible panel.update target");
    } else {
        require(entry->kind == panel::Kind::Text && (!append || entry->selectable), "expected compatible text node");
        update.selectable_ = entry->selectable;
    }
    require(get(selected_tool, "name") == update.action, "panel.update action does not match selected tool");
    const auto& schema = get(selected_tool, "inputSchema");
    const auto& properties = get(schema, "properties");
    require(get(schema, "type") == "object" && properties.is_object(), "panel.update requires declared action properties");
    const auto& required_args = get(schema, "required");
    const auto string_arg = [&](const char* name, bool mandatory) -> const std::string& {
        const auto& arg = bounded(name, 128);
        const auto it = properties.find(arg);
        require(panel::valid_key(arg) && it != properties.end() && get(*it, "type") == "string",
                "panel.update argument must be a declared top-level string");
        require(!mandatory || (required_args.is_array() &&
                std::find(required_args.begin(), required_args.end(), arg) != required_args.end()),
                "panel.update argument must reference a required input");
        return arg;
    };
    if (set || append) update.text_arg_ = string_arg("textArg", true);
    if (presence) update.state_arg_ = string_arg("stateArg", true);
    if (child_text || create_child || remove_child)
        update.key_arg_ = string_arg("keyArg", true);

    // Only the action plan's actual emit nodes count, not arbitrary nested
    // JSON fields. Mirror RunHost's plan node/depth limits.
    std::vector<std::pair<const Json*, std::size_t>> pending{{&get(get(selected_tool, "plan"), "root"), 1}};
    std::size_t seen = 0;
    bool declared = false;
    while (!pending.empty()) {
        const auto [node, depth] = pending.back();
        pending.pop_back();
        require(depth <= 14 && ++seen <= 256, "panel.update action plan exceeds limits");
        const auto& op = get(*node, "op");
        if (op == "emit" && get(*node, "marker") == update.marker) declared = true;
        if (op != "sequence" && op != "parallel") continue;
        const auto& children = get(*node, "children");
        require(children.is_array() && children.size() + pending.size() <= 256 - seen,
                "invalid panel.update action plan children");
        for (const auto& child : children) pending.emplace_back(&child, depth + 1);
    }
    require(declared, "panel.update marker is not declared by the selected action");
    return update;
}

using PanelPopupCache = std::map<std::string, std::unique_ptr<panel::Popup>>;

// UI thread only. The factory must return a newly mounted, initially hidden
// popup bound to this exact instance. Keep its snapshot in the normal show/hide
// cache only after a first successful update; never reveal or focus it here.
template<class MountHidden>
panel::MutationStatus apply_panel_update(PanelPopupCache& popups, const std::string& panel_id,
                                         PanelPatch mutation, MountHidden&& mount) {
    const auto apply = [&](panel::Popup& popup) {
        using S = panel::MutationStatus;
        if (const auto* simple = std::get_if<panel::Mutation>(&mutation)) return popup.apply({*simple});
        const auto& child = std::get<ChildUpdate>(mutation);
        switch (child.op) {
        case ChildUpdate::Op::Put: return popup.put_child(child.target, child.field, child.key);
        case ChildUpdate::Op::Remove: return popup.remove_child(child.target, child.key);
        case ChildUpdate::Op::Set: case ChildUpdate::Op::Append: {
            const auto node = popup.child_node(child.target, child.key, child.field);
            if (!node) return S::UnknownKey;
            if (child.op == ChildUpdate::Op::Set) return popup.apply({panel::SetText{*node, child.text}});
            return popup.apply({panel::AppendNodeText{*node, child.text}});
        }
        }
        return S::Invalid;
    };
    auto found = popups.find(panel_id);
    if (found != popups.end()) return apply(*found->second);
    auto popup = std::forward<MountHidden>(mount)(panel_id);
    if (!popup || popup->visible()) throw std::logic_error("panel.update requires an initially hidden popup");
    const auto status = apply(*popup);
    if (status == panel::MutationStatus::Applied) popups.emplace(panel_id, std::move(popup));
    return status;
}

} // namespace domiro::player
