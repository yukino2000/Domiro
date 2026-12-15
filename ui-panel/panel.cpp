// SPDX-License-Identifier: MIT
#include "panel.hpp"
#include "json.hpp" // Existing repository MIT-licensed nlohmann/json.
#include "panel_data.hpp"

#include <cmath>
#include <memory>
#include <stdexcept>
#include <utility>

namespace domiro::panel {
namespace {
using Json = nlohmann::json;

void check(DomiroUiLayoutStatus status) {
    if (status != DOMIRO_UI_LAYOUT_OK) throw std::runtime_error("Taffy adapter status " + std::to_string(status));
}

void keys(const Json& obj, std::initializer_list<std::string_view> allowed, const std::string& path) {
    if (!obj.is_object()) throw std::runtime_error(path + " must be an object");
    for (auto i = obj.begin(); i != obj.end(); ++i) {
        bool found = false;
        for (auto key : allowed) found = found || i.key() == key;
        if (!found) throw std::runtime_error(path + ": unknown field " + i.key());
    }
}

std::string text(const Json& v, const char* key, const std::string& path, bool required = true) {
    if (!required && !v.contains(key)) return {};
    if (!v.contains(key) || !v[key].is_string()) throw std::runtime_error(path + ": missing/invalid " + key);
    auto value = v[key].get<std::string>();
    if (value.empty() || value.find('\0') != std::string::npos) throw std::runtime_error(path + ": empty/invalid " + key);
    return value;
}

Kind kind(std::string_view type, const std::string& path) {
    if (type == "panel") return Kind::Panel;
    if (type == "row") return Kind::Row;
    if (type == "column") return Kind::Column;
    if (type == "text") return Kind::Text;
    if (type == "textInput") return Kind::TextInput;
    if (type == "button") return Kind::Button;
    if (type == "scrollList") return Kind::ScrollList;
    throw std::runtime_error(path + ": unsupported type");
}

DomiroUiLayoutStyle style(const Json& v, Kind type, const std::string& path) {
    keys(v, {"width", "height", "minWidth", "minHeight", "maxWidth", "maxHeight", "gap", "grow",
             "shrink", "basis", "visibility", "fontFamily", "fontSize", "color",
             "backgroundColor", "borderColor", "borderWidth", "cornerRadius", "padding", "shadow",
             "focusBorderColor", "hoverBackgroundColor", "pressedBackgroundColor", "disabledBackgroundColor"}, path);
    DomiroUiLayoutStyle s;
    check(domiro_ui_layout_style_default(&s));
    if (type == Kind::Row) s.direction = DOMIRO_UI_LAYOUT_ROW;
    for (const auto& [key, output] : std::initializer_list<std::pair<const char*, float*>>{
        {"width", &s.width}, {"height", &s.height}, {"minWidth", &s.min_width},
        {"minHeight", &s.min_height}, {"maxWidth", &s.max_width}, {"maxHeight", &s.max_height},
        {"gap", &s.gap}, {"grow", &s.grow}, {"shrink", &s.shrink}, {"basis", &s.basis}}) {
        if (!v.contains(key)) continue;
        if (!v[key].is_number()) throw std::runtime_error(path + ": invalid " + key);
        float number = v[key].get<float>();
        if (!std::isfinite(number) || number < 0 || number > 100000) throw std::runtime_error(path + ": out of range " + key);
        *output = number;
    }
    if (v.contains("visibility")) {
        const auto visibility = text(v, "visibility", path);
        if (visibility == "hidden") s.visibility = DOMIRO_UI_LAYOUT_HIDDEN;
        else if (visibility == "collapsed") s.visibility = DOMIRO_UI_LAYOUT_COLLAPSED;
        else if (visibility != "visible") throw std::runtime_error(path + ": invalid visibility");
    }
    return s;
}

std::uint32_t style_color(const Json& v, const char* key, const std::string& path, bool alpha = false) {
    auto s = text(v, key, path);
    if (s.size() != (alpha ? 9u : 7u) || s[0] != '#' ||
        s.find_first_not_of("0123456789abcdefABCDEF", 1) != std::string::npos)
        throw std::runtime_error(path + ": " + key + (alpha ? " must be #RRGGBBAA" : " must be #RRGGBB"));
    return static_cast<std::uint32_t>(std::stoul(s.substr(1), nullptr, 16));
}

float style_length(const Json& v, const char* key, float min, float max, const std::string& path) {
    if (!v.contains(key)) return 0;
    if (v[key].is_number()) {
        const auto n = v[key].get<double>();
        if (std::isfinite(n) && n >= min && n <= max) return static_cast<float>(n);
    }
    throw std::runtime_error(path + ": invalid or out of range " + key);
}

std::optional<SurfaceStyle> read_surface(const Json& v, Kind type, const std::string& path) {
    bool enabled = false;
    for (const auto* key : {"backgroundColor", "borderColor", "borderWidth", "cornerRadius", "padding",
                            "shadow", "focusBorderColor", "hoverBackgroundColor", "pressedBackgroundColor",
                            "disabledBackgroundColor"})
        enabled = enabled || v.contains(key);
    if (!enabled) return std::nullopt;
    if (type == Kind::Text || type == Kind::TextInput || type == Kind::ScrollList)
        throw std::runtime_error(path + ": StyleBox is only supported on containers and buttons");
#ifndef _WIN32
    throw std::runtime_error(path + ": StyleBox requires the Windows native panel");
#endif
    SurfaceStyle out;
    if (v.contains("backgroundColor")) out.background = style_color(v, "backgroundColor", path);
    if (v.contains("borderColor")) out.border = style_color(v, "borderColor", path);
    if (v.contains("focusBorderColor")) out.focus_border = style_color(v, "focusBorderColor", path);
    for (const auto& [key, field] : std::initializer_list<std::pair<const char*, std::optional<std::uint32_t>*>>{
             {"hoverBackgroundColor", &out.hover_background}, {"pressedBackgroundColor", &out.pressed_background},
             {"disabledBackgroundColor", &out.disabled_background}}) {
        if (!v.contains(key)) continue;
        if (type != Kind::Button) throw std::runtime_error(path + ": " + key + " requires button");
        *field = style_color(v, key, path);
    }
    out.border_width = style_length(v, "borderWidth", 0, 16, path);
    out.radius = style_length(v, "cornerRadius", 0, 128, path);
    out.padding = style_length(v, "padding", 0, 128, path);
    if (v.contains("shadow")) {
        const auto& shadow = v["shadow"];
        const auto subpath = path + ".shadow";
        keys(shadow, {"color", "offsetX", "offsetY", "blur"}, subpath);
        out.shadow = SurfaceStyle::Shadow{style_color(shadow, "color", subpath, true),
            style_length(shadow, "offsetX", -64, 64, subpath),
            style_length(shadow, "offsetY", -64, 64, subpath),
            style_length(shadow, "blur", 0, 64, subpath)};
    }
    return out;
}

Appearance read_appearance(const Json& v, Appearance out, const std::string& path) {
    if (v.contains("fontFamily")) {
        out.font_family = text(v, "fontFamily", path);
        if (out.font_family.size() > 31 ||
            out.font_family.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789 -_") != std::string::npos)
            throw std::runtime_error(path + ": invalid fontFamily");
    }
    if (v.contains("fontSize")) {
        if (!v["fontSize"].is_number_integer() || v["fontSize"].get<double>() < 8 || v["fontSize"].get<double>() > 48)
            throw std::runtime_error(path + ": fontSize must be an integer in 8..48");
        out.font_size = v["fontSize"].get<int>();
    }
    if (v.contains("color")) out.color = style_color(v, "color", path);
    return out;
}

void validate_theme(const Json& theme) {
    keys(theme, {"version", "gap", "defaults", "styles"}, "panel.theme");
    if (theme.contains("version") && (!theme["version"].is_number_integer() || theme["version"] != 1))
        throw std::runtime_error("unknown panel theme version");
    if (theme.contains("gap")) style(Json{{"gap", theme["gap"]}}, Kind::Panel, "panel.theme");
    for (const char* category : {"defaults", "styles"}) {
        if (!theme.contains(category)) continue;
        const auto& table = theme[category];
        if (!table.is_object() || table.size() > 128) throw std::runtime_error("invalid panel theme table");
        for (const auto& [name, patch] : table.items()) {
            const std::string path = std::string("panel.theme.") + category + "." + name;
            const auto type = std::string_view(category) == "defaults" ? kind(name, path) : Kind::Panel;
            style(patch, type, path);
            read_surface(patch, type, path);
            read_appearance(patch, {}, path);
        }
    }
}

PanelTransform read_node_transform(const Json& v, const std::string& path) {
    keys(v, {"position", "scale", "rotation"}, path);
    auto number = [&](const Json& value) {
        if (!value.is_number()) throw std::runtime_error(path + ": transform components must be numeric");
        return value.get<double>();
    };
    auto pair = [&](const char* key, double& a, double& b) {
        if (!v.contains(key)) return;
        const auto& value = v.at(key);
        if (!value.is_array() || value.size() != 2) throw std::runtime_error(path + ": transform needs two components");
        a = number(value[0]);
        b = number(value[1]);
    };
    PanelTransform result;
    pair("position", result.x, result.y);
    pair("scale", result.scale_x, result.scale_y);
    if (v.contains("rotation")) result.rotation = number(v["rotation"]);
    if (!valid_node_transform(result)) throw std::runtime_error(path + ": transform components out of range");
    return result;
}

void describe_style(Json& report, const Node& node, const Json& resolved, const Json* parent) {
    const auto set = [&](const char* key, Json value, const char* fallback = "adapter-default") {
        auto source = report.value(key, Json{{"layer", fallback}});
        report[key] = {{"value", std::move(value)}, {"source", std::move(source)}};
    };
    const auto& s = node.style;
    for (const auto& [key, value] : std::initializer_list<std::pair<const char*, float>>{
        {"width", s.width}, {"height", s.height}, {"minWidth", s.min_width}, {"minHeight", s.min_height},
        {"maxWidth", s.max_width}, {"maxHeight", s.max_height}, {"gap", s.gap}, {"grow", s.grow},
        {"shrink", s.shrink}, {"basis", s.basis}}) {
        const auto field = std::string_view(key);
        const bool scroll_min = node.scroll && (field == "minWidth" || field == "minHeight");
        set(key, value == DOMIRO_UI_LAYOUT_AUTO ? Json("auto") : Json(value),
            scroll_min ? "scroll-default" : "adapter-default");
    }
    set("direction", s.direction == DOMIRO_UI_LAYOUT_ROW ? "row" : "column",
        node.scroll && node.scroll->axis == ScrollAxis::Horizontal ? "scroll.axis" :
        node.kind == Kind::Row ? "type" : "adapter-default");
    set("visibility", s.visibility == DOMIRO_UI_LAYOUT_HIDDEN ? "hidden" :
        s.visibility == DOMIRO_UI_LAYOUT_COLLAPSED ? "collapsed" : "visible");
    for (const char* key : {"fontFamily", "fontSize", "color"}) {
        if (resolved.contains(key)) set(key, resolved.at(key));
        else if (parent) {
            report[key] = parent->at(key);
            if (report[key]["source"]["layer"] != "native-default") report[key]["inherited"] = true;
        } else set(key, nullptr, "native-default");
    }
    if (const auto& surface = node.appearance.surface) {
        for (const char* key : {"backgroundColor", "borderColor", "focusBorderColor"})
            set(key, resolved.value(key, Json(nullptr)));
        if (node.kind == Kind::Button)
            for (const char* key : {"hoverBackgroundColor", "pressedBackgroundColor", "disabledBackgroundColor"})
                set(key, resolved.value(key, Json(nullptr)));
        set("borderWidth", surface->border_width);
        set("cornerRadius", surface->radius);
        set("padding", surface->padding);
        if (const auto& shadow = surface->shadow)
            set("shadow", {{"color", resolved.at("shadow").at("color")}, {"offsetX", shadow->offset_x},
                {"offsetY", shadow->offset_y}, {"blur", shadow->blur}});
        else set("shadow", nullptr);
    }
}

void parse_node(Definition& def, const Json& theme, const Json& v, std::size_t parent,
                int depth, const std::string& path, bool template_tree = false,
                Json* trace = nullptr, const Json* parent_style = nullptr) {
    if (depth > 64 || def.nodes.size() >= 1024) throw std::runtime_error(path + ": panel exceeds node/depth limit");
    keys(v, {"id", "type", "label", "style", "styleName", "children", "multiline",
             "transform", "transformMode", "pointer", "scroll", "selectable", "templates"}, path);
    Node node{};
    auto type = text(v, "type", path);
    node.kind = kind(type, path);
    node.id = text(v, "id", path);
    if (!valid_key(node.id) || node.id.compare(0, 6, "#node-") == 0) throw std::runtime_error(path + ": invalid node ID");
    node.parent = parent;
    if (v.contains("selectable")) {
        if (node.kind != Kind::Text || !v["selectable"].is_boolean())
            throw std::runtime_error(path + ": selectable requires a text node and a boolean");
        node.selectable = v["selectable"].get<bool>();
    }
    if (node.kind == Kind::ScrollList) {
        const auto scroll = v.value("scroll", Json::object());
        keys(scroll, {"enabled", "axis", "bar", "followEnd"}, path + ".scroll");
        ScrollOptions options;
        options.enabled = scroll.value("enabled", true);
        options.follow_end = scroll.value("followEnd", false);
        const auto axis = scroll.value("axis", std::string("vertical"));
        if (axis == "horizontal") options.axis = ScrollAxis::Horizontal;
        else if (axis == "both") options.axis = ScrollAxis::Both;
        else if (axis != "vertical") throw std::runtime_error(path + ": invalid scroll axis");
        const auto bar = scroll.value("bar", std::string("auto"));
        if (bar == "always") options.bar = ScrollBar::Always;
        else if (bar == "hidden") options.bar = ScrollBar::Hidden;
        else if (bar != "auto") throw std::runtime_error(path + ": invalid scrollbar mode");
        node.scroll = options;
    } else if (v.contains("scroll") || v.contains("templates")) {
        throw std::runtime_error(path + ": scroll options require scrollList");
    }
    if (v.contains("pointer")) {
        if (v["pointer"] != true) throw std::runtime_error(path + ": pointer requires true");
#ifndef _WIN32
        throw std::runtime_error(path + ": local pointer input requires Windows");
#endif
        node.local_pointer = true;
    }
    if (v.contains("transform")) {
        if (parent == none) throw std::runtime_error(path + ": use the panel declaration for a root transform");
#ifndef _WIN32
        throw std::runtime_error(path + ": node transforms require Windows");
#endif
        node.transform = read_node_transform(v["transform"], path + ".transform");
    }
    if (v.contains("transformMode")) {
        if (parent == none) throw std::runtime_error(path + ": use the panel declaration for a root transformMode");
#ifndef _WIN32
        throw std::runtime_error(path + ": node transformMode requires Windows");
#endif
        const auto mode = text(v, "transformMode", path);
        if (mode == "live") node.transform_mode = TransformMode::Live;
        else if (mode == "snapshot") node.transform_mode = TransformMode::Snapshot;
        else throw std::runtime_error(path + ": invalid transformMode");
    }
    if (node.selectable) {
        if (v.contains("label")) node.label = v["label"].get<std::string>();
    } else node.label = text(v, "label", path, node.control());
    if (!template_tree && parent == none && node.control()) throw std::runtime_error(path + ": root must be a container");
    if (v.contains("label") && !node.control() && !node.scroll) throw std::runtime_error(path + ": container does not accept a label");
    if (v.contains("multiline")) {
        if (node.kind != Kind::TextInput || !v["multiline"].is_boolean())
            throw std::runtime_error(path + ": multiline must be boolean on textInput");
        node.multiline = v["multiline"].get<bool>();
    }
    Json resolved = Json::object();
    Json sources;
    if (trace) sources = Json::object();
    const auto merge = [&](const Json& patch, std::string_view layer, std::string_view name = {}) {
        resolved.update(patch);
        if (trace) {
            Json source{{"layer", layer}};
            if (!name.empty()) source["name"] = name;
            for (const auto& key : patch.items()) sources[key.key()] = source;
        }
    };
    if (!node.control() && theme.contains("gap")) {
        resolved["gap"] = theme["gap"];
        if (trace) sources["gap"] = {{"layer", "theme.gap"}};
    }
    if (theme.contains("defaults") && theme["defaults"].contains(type))
        merge(theme["defaults"][type], "theme.defaults", type);
    if (v.contains("styleName")) {
        auto id = text(v, "styleName", path);
        if (!theme.contains("styles") || !theme["styles"].contains(id)) throw std::runtime_error(path + ": unknown styleName");
        merge(theme["styles"][id], "theme.styles", id);
    }
    auto local = v.value("style", Json::object());
    style(local, node.kind, path + ".style");
    merge(local, "node.style", path);
    node.style = style(resolved, node.kind, path + ".style");
    if (node.scroll) {
        if (node.scroll->axis == ScrollAxis::Horizontal) node.style.direction = DOMIRO_UI_LAYOUT_ROW;
        // A viewport may shrink below its contents. Keep any explicit author minimum.
        if (node.style.min_width == DOMIRO_UI_LAYOUT_AUTO) node.style.min_width = 0;
        if (node.style.min_height == DOMIRO_UI_LAYOUT_AUTO) node.style.min_height = 0;
    }
    node.appearance = read_appearance(resolved, parent == none ? Appearance{} : def.nodes[parent].appearance, path);
    node.appearance.surface = read_surface(resolved, node.kind, path + ".style");
    if (node.selectable && !valid_selectable_text(node.label))
        throw std::runtime_error(path + ": invalid selectable text");
    if (node.control() && !node.selectable && node.style.height == DOMIRO_UI_LAYOUT_AUTO)
        throw std::runtime_error(path + ": native controls require a resolved style.height");
    if (trace) {
        describe_style(sources, node, resolved, parent_style);
        *trace = {{"id", node.id}, {"type", type}, {"style", std::move(sources)}};
    }
    if (node.control() && v.contains("children")) throw std::runtime_error(path + ": controls cannot have children");
    if (v.contains("templates")) {
        if (!node.scroll || template_tree) throw std::runtime_error(path + ": templates require an authored scrollList");
        const auto& templates = v["templates"];
        if (!templates.is_object() || templates.size() > 32)
            throw std::runtime_error(path + ": expected up to 32 named child templates");
        for (const auto& [id, value] : templates.items()) {
            if (!valid_key(id)) throw std::runtime_error(path + ": invalid template ID");
            auto shape = std::make_shared<Definition>();
            auto* template_trace = trace ? &(*trace)["templates"][id] : nullptr;
            parse_node(*shape, theme, value, none, depth + 1, path + ".templates." + id, true, template_trace);
            node.templates.emplace(id, std::move(shape));
        }
    }
    for (const auto& child : def.nodes) if (child.id == node.id) throw std::runtime_error(path + ": duplicate id " + node.id);
    const auto index = def.nodes.size();
    def.nodes.push_back(std::move(node));
    if (!v.contains("children")) return;
    if (!v["children"].is_array()) throw std::runtime_error(path + ".children must be an array");
    std::size_t i = 0;
    for (const auto& child : v["children"]) {
        Json* child_trace = nullptr;
        if (trace) {
            (*trace)["children"].push_back(nullptr);
            child_trace = &(*trace)["children"].back();
        }
        parse_node(def, theme, child, index, depth + 1, path + ".children[" + std::to_string(i++) + "]", template_tree,
            child_trace, trace ? &trace->at("style") : nullptr);
    }
}
} // namespace

bool valid_node_transform(const PanelTransform& transform) noexcept {
    return transform.space == PositionSpace::Relative &&
        std::abs(transform.x) <= 16384 && std::abs(transform.y) <= 16384 &&
        transform.scale_x > 0 && transform.scale_x <= 8 &&
        transform.scale_y > 0 && transform.scale_y <= 8 && std::abs(transform.rotation) <= 360000;
}

bool Node::control() const { return kind == Kind::Text || focusable(); }
bool Node::focusable() const { return kind == Kind::TextInput || kind == Kind::Button || selectable; }

bool can_set_presence(const Node& node) noexcept { return node.kind == Kind::Button; }
std::optional<Presence> parse_presence(std::string_view text) noexcept {
    if (text == "visible") return Presence::Visible;
    if (text == "hidden") return Presence::Hidden;
    if (text == "collapsed") return Presence::Collapsed;
    if (text == "unmounted") return Presence::Unmounted;
    return std::nullopt;
}

namespace {
Definition parse_definition(std::string_view source, Json* trace) {
    if (source.size() > 256 * 1024) throw std::runtime_error("panel source exceeds 256 KiB");
    auto doc = Json::parse(source, [](int depth, Json::parse_event_t, Json&) {
        if (depth > 132) throw std::runtime_error("panel JSON nesting limit exceeded");
        return true;
    });
    keys(doc, {"id", "title", "root", "theme"}, "panel");
    Definition result{text(doc, "id", "panel"), text(doc, "title", "panel"), {}};
    if (!doc.contains("root")) throw std::runtime_error("panel: missing root");
    auto theme = doc.value("theme", Json::object());
    validate_theme(theme);
    Json* root_trace = nullptr;
    if (trace) {
        *trace = {{"id", result.id}};
        root_trace = &(*trace)["root"];
    }
    parse_node(result, theme, doc["root"], none, 1, "panel.root", false, root_trace);
    return result;
}
} // namespace

Definition Definition::parse(std::string_view source) { return parse_definition(source, nullptr); }

std::string inspect_styles(std::string_view source) {
    Json report;
    parse_definition(source, &report);
    return report.dump();
}

Layout::Layout(const Definition& definition) : definition_(definition) {
    std::unique_ptr<DomiroUiLayout, decltype(&domiro_ui_layout_destroy)> tree(domiro_ui_layout_create(), domiro_ui_layout_destroy);
    if (!tree || definition.nodes.empty()) throw std::runtime_error("layout creation failed");
    handles_.resize(definition.nodes.size());
    parents_.reserve(definition.nodes.size());
    boxes_.resize(definition.nodes.size());
    handles_[0] = domiro_ui_layout_root(tree.get());
    check(domiro_ui_layout_set_style(tree.get(), handles_[0], &definition.nodes[0].style));
    for (std::size_t i = 0; i < handles_.size(); ++i) {
        const auto& node = definition.nodes[i];
        parents_.push_back(node.parent);
        if (i != 0) {
            auto style = node.style;
            const auto& parent = definition.nodes[node.parent];
            if (parent.scroll) style.shrink = 0; // The viewport, not the item, absorbs main-axis overflow.
            check(domiro_ui_layout_append(tree.get(), handles_.at(node.parent), &style, &handles_[i]));
        }
        if (!node.control() && node.appearance.surface && node.appearance.surface->padding > 0)
            check(domiro_ui_layout_set_padding(tree.get(), handles_[i], node.appearance.surface->padding));
    }
    tree_ = tree.release();
}
Layout::~Layout() { domiro_ui_layout_destroy(tree_); }

void Layout::append_node(std::size_t index) {
    const auto& node = definition_.nodes.at(index);
    auto style = node.style;
    if (definition_.nodes[node.parent].scroll) style.shrink = 0;
    if (handles_.size() <= index) {
        handles_.resize(index + 1);
        parents_.resize(index + 1);
        boxes_.resize(index + 1);
    }
    parents_[index] = node.parent;
    check(domiro_ui_layout_append(tree_, handles_.at(node.parent), &style, &handles_[index]));
    if (!node.control() && node.appearance.surface && node.appearance.surface->padding > 0)
        check(domiro_ui_layout_set_padding(tree_, handles_[index], node.appearance.surface->padding));
}

void Layout::remove_nodes(std::size_t first, std::size_t count) {
    check(domiro_ui_layout_remove(tree_, handles_.at(first)));
    for (std::size_t i = first; i < first + count; ++i) {
        handles_[i] = 0;
        boxes_[i] = {};
    }
}

void Layout::set_text_height(std::size_t index, float height) {
    const auto& node = definition_.nodes.at(index);
    auto style = node.style;
    style.height = height;
    if (node.parent != none && definition_.nodes[node.parent].scroll) style.shrink = 0;
    check(domiro_ui_layout_set_style(tree_, handles_.at(index), &style));
}

void Layout::set_presence(std::size_t index, Presence state) {
    const auto& node = definition_.nodes.at(index);
    if (!can_set_presence(node)) throw std::invalid_argument("control does not support runtime presence");
    auto style = node.style;
    switch (state) {
    case Presence::Visible: style.visibility = DOMIRO_UI_LAYOUT_VISIBLE; break;
    case Presence::Hidden: style.visibility = DOMIRO_UI_LAYOUT_HIDDEN; break;
    case Presence::Collapsed:
    // Keep an inert Taffy slot to restore authored sibling order on mount.
    case Presence::Unmounted: style.visibility = DOMIRO_UI_LAYOUT_COLLAPSED; break;
    default: throw std::invalid_argument("invalid control presence");
    }
    check(domiro_ui_layout_set_style(tree_, handles_.at(index), &style));
}

#ifdef DOMIRO_PANEL_TEST_COUNTER
thread_local unsigned layout_computes_for_test = 0;
#endif
void Layout::compute(float width, float height) {
#ifdef DOMIRO_PANEL_TEST_COUNTER
    ++layout_computes_for_test;
#endif
    check(domiro_ui_layout_compute(tree_, width, height));
    for (std::size_t i = 0; i < handles_.size(); ++i) {
        if (!handles_[i]) { boxes_[i] = {}; continue; }
        DomiroUiLayoutBox geometry{};
        auto status = domiro_ui_layout_get_box(tree_, handles_[i], &geometry);
        if (status == DOMIRO_UI_LAYOUT_NO_BOX) {
            boxes_[i] = {};
            continue;
        }
        check(status);
        const auto parent = parents_[i] == none ? Box{} : boxes_[parents_[i]];
        boxes_[i] = {parent.x + geometry.x, parent.y + geometry.y, geometry.width,
                     geometry.height, geometry.visibility == DOMIRO_UI_LAYOUT_VISIBLE};
    }
}

Interaction::Interaction(const Definition& def, std::string instance_id, Emit emit)
    : def_(def), id_(std::move(instance_id)), emit_(std::move(emit)) {
    if (id_.empty() || !emit_) throw std::runtime_error("panel requires an instance ID and focus handler");
}

void Interaction::focus(std::size_t node, bool gained) {
    if (node >= def_.nodes.size() || !def_.nodes[node].focusable()) return;
    if (gained) {
        if (focus_ == node) return;
        focus_ = node;
    } else {
        if (focus_ != node) return;
        focus_ = none;
    }
    emit_(Json{{"type", "ui.focus"}, {"seq", ++seq_}, {"panelId", def_.id}, {"instanceId", id_},
               {"controlId", def_.nodes[node].id}, {"focused", gained}}.dump());
}
} // namespace domiro::panel
