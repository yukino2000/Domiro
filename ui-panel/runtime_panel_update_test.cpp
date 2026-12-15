// SPDX-License-Identifier: MIT
#include "../player/panel_updates.hpp"
#ifndef _WIN32
#include <gtk/gtk.h>
#endif
#include <iostream>

namespace {
using namespace domiro;
using nlohmann::json;
using player::parse_panel_update;
using panel::MutationStatus;

void check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

template<class Function> void rejects(Function f, const char* message) {
    try { f(); } catch (const std::invalid_argument&) { return; }
    throw std::runtime_error(message);
}

#ifdef _WIN32
HWND native_window() { return FindWindowW(L"Domiro.NativePanel", L"Runtime update test"); }
using Native = HWND;
std::wstring display(HWND top) {
    wchar_t text[128]{};
    auto label = FindWindowExW(top, nullptr, L"STATIC", nullptr);
    GetWindowTextW(label, text, 128);
    return text;
}
#define NATIVE_TEXT(x) L##x
#else
using Native = GtkWidget*;
GtkWidget* native_window() {
    auto* windows = gtk_window_list_toplevels();
    GtkWidget* result = nullptr;
    for (auto* entry = windows; entry; entry = entry->next) {
        auto* window = GTK_WINDOW(entry->data);
        const auto* title = gtk_window_get_title(window);
        if (title && std::string_view(title) == "Runtime update test") result = GTK_WIDGET(window);
    }
    g_list_free(windows);
    return result;
}
GtkWidget* find(GtkWidget* parent, GType type) {
    if (g_type_is_a(G_OBJECT_TYPE(parent), type)) return parent;
    if (!GTK_IS_CONTAINER(parent)) return nullptr;
    auto* children = gtk_container_get_children(GTK_CONTAINER(parent));
    GtkWidget* match = nullptr;
    for (auto* i = children; i && !match; i = i->next) match = find(GTK_WIDGET(i->data), type);
    g_list_free(children);
    return match;
}
std::string display(GtkWidget* top) {
    return gtk_label_get_text(GTK_LABEL(find(top, GTK_TYPE_LABEL)));
}
#define NATIVE_TEXT(x) x
#endif

void test() {
#ifndef _WIN32
    check(gtk_init_check(nullptr, nullptr), "GTK test requires a display");
#endif
    const auto def = std::make_shared<const panel::Definition>(panel::Definition::parse(R"({
      "id":"reusable","title":"Runtime update test","root":{"type":"column","id":"root","children":[
        {"type":"text","id":"status","label":"original","style":{"height":30}},
        {"type":"textInput","id":"draft","label":"Draft","style":{"height":28}},
        {"type":"scrollList","id":"history","style":{"height":100},"templates":{
          "line":{"type":"text","id":"body","label":"Initial line","style":{"height":24}}}}
      ]}})"));
    const auto tool = json::parse(R"({"name":"refresh","inputSchema":{"type":"object",
       "required":["body","rowId"],"properties":{"body":{"type":"string"},"rowId":{"type":"string"},
       "ahead":{"type":"string"},"count":{"type":"number"},"private":{"type":"object"}}},
       "plan":{"root":{"op":"sequence","children":[{"op":"emit","marker":"arrival"}]}}})");
    const auto set_decl = json::parse(R"({"action":"refresh","marker":"arrival","op":"panel.update",
        "panel":"instance-one","target":"status","mutation":"setText","textArg":"body"})");
    auto put_decl = set_decl;
    put_decl["target"] = "history"; put_decl["mutation"] = "putChild";
    put_decl["keyArg"] = "rowId"; put_decl["template"] = "line"; put_decl.erase("textArg");
    auto remove_decl = put_decl;
    remove_decl["mutation"] = "removeChild"; remove_decl.erase("template");
    auto line_decl = set_decl;
    line_decl["target"] = "history"; line_decl["node"] = "body"; line_decl["keyArg"] = "rowId";
    auto bad = set_decl; bad["target"] = "draft";
    rejects([&] { parse_panel_update(bad, tool, *def); }, "must not allow draft updates");
    bad = set_decl; bad["textArg"] = "count";
    rejects([&] { parse_panel_update(bad, tool, *def); }, "accepted non-string arg declaration");
    bad["textArg"] = "ahead";
    rejects([&] { parse_panel_update(bad, tool, *def); }, "accepted optional required source");
    bad = set_decl; bad["beforeArg"] = "ahead";
    rejects([&] { parse_panel_update(bad, tool, *def); }, "accepted field outside op contract");
    bad = set_decl; bad["marker"] = "other";
    rejects([&] { parse_panel_update(bad, tool, *def); }, "accepted undeclared marker");

    const auto set = parse_panel_update(set_decl, tool, *def);
    const auto put = parse_panel_update(put_decl, tool, *def);
    const auto remove = parse_panel_update(remove_decl, tool, *def);
    const auto line = parse_panel_update(line_decl, tool, *def);
    check(!set.project(json{{"body", 1}}) && !set.project(json::object()), "bad value must not project");
    check(!put.project(json{{"rowId", 7}}) && !line.project(json{{"body", "Text"}}),
          "missing or non-string child key projected");
    check(!set.project(json{{"body", std::string(1025, 'a')}}), "oversize display value must not project");

    player::PanelPopupCache popups;
    int intents = 0, emits = 0;
    const auto mount = [&](const std::string& instance) {
        auto popup = panel::mount_popup(instance, def, [&](std::string_view) { ++emits; });
        popup->set_local_handler([&](const panel::LocalControlEvent&) { ++intents; });
        return popup;
    };
    const auto update = [&](const player::PanelUpdate& b, const json& args) {
        auto mutation = b.project(args);
        check(mutation.has_value(), "projection rejected valid inputs");
        return player::apply_panel_update(popups, b.panel, std::move(*mutation), mount);
    };
    auto active = native_window();
    check(!active, "unexpected active test window");
    check(update(remove, {{"rowId", "missing"}}) == MutationStatus::UnknownKey &&
          popups.empty() && !native_window(), "failed first update must not keep a mounted instance");
    check(update(set, {{"body", "Dynamic label"}, {"private", {{"credential", "DO NOT COPY"}}}}) == MutationStatus::Applied,
          "display update failed");
    auto native = native_window();
    auto& popup = *popups.at(set.panel);
    check(native && !popup.visible() && display(native) == NATIVE_TEXT("Dynamic label"), "hidden snapshot not updated");
    check(popup.can_write_node_text("status", "New caption") &&
          !popup.can_write_node_text("status", "Invalid\ncaption") &&
          !popup.can_write_node_text("status", std::string(1025, 'a')) &&
          popup.read_node_text("status") == "Dynamic label", "caption preflight ignored limits or mutated hidden content");
    check(update(put, {{"rowId", "new"}}) == MutationStatus::Applied &&
          update(line, {{"body", "Dynamic line"}, {"rowId", "new"}, {"private", "unused"}}) == MutationStatus::Applied,
          "child update failed");
    const auto child = popup.child_node("history", "new", "body");
    check(child && popup.read_node_text(*child) == "Dynamic line", "native child text mismatch");
    check(!popup.visible() && native_window() == native && intents == 0 && emits == 0, "update revealed/rebuilt popup or emitted event");
    popup.show();
    check(popup.visible() && native_window() == native && display(native) == NATIVE_TEXT("Dynamic label") &&
          popup.read_node_text(*child) == "Dynamic line", "first show did not reuse hidden state");
    popup.hide();
    check(update(remove, {{"rowId", "new"}}) == MutationStatus::Applied &&
          !popup.read_node_text(*child) && !popup.can_write_node_text(*child, "Removed"),
          "removed child remained addressable as native text");
}

void text_budget() {
    panel::Definition def{};
    for (int i = 0; i < 17; ++i) {
        panel::Node node{};
        node.kind = panel::Kind::Text;
        node.id = "line-" + std::to_string(i);
        node.selectable = true;
        def.nodes.emplace_back(std::move(node));
    }
    panel::Data data(def);
    const auto apply = [&](const std::vector<panel::Mutation>& batch) {
        return data.apply(batch, [](auto...) {}, [](const auto&) {});
    };
    const std::string full(64 * 1024, 'a');
    std::vector<panel::Mutation> fill;
    for (int i = 0; i < 16; ++i) fill.emplace_back(panel::SetText{def.nodes[i].id, full});
    check(apply(fill) == MutationStatus::Applied, "could not fill selectable-text budget");
    check(data.set_text_status(0, full) == MutationStatus::Applied &&
          data.set_text_status(16, "a") == MutationStatus::Limit &&
          data.set_text_status(0, full + "a") == MutationStatus::Limit,
          "text preflight failed to account for replaced bytes or size limits");
    check(apply({panel::SetText{def.nodes[16].id, "a"}}) == MutationStatus::Limit && data.content(16).empty(),
          "over-budget write and preflight disagreed");
    const std::vector<panel::Mutation> release{
        panel::SetText{def.nodes[0].id, ""}, panel::SetText{def.nodes[16].id, full}};
    check(apply(release) == MutationStatus::Applied && data.content(16) == full &&
          data.set_text_status(0, "a") == MutationStatus::Limit,
          "batch replacement failed to transfer selectable-text capacity");
}
} // namespace

int main() {
    try { test(); text_budget(); }
    catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
    std::cout << "runtime panel update: declaration, projection, native hidden snapshot OK\n";
}
