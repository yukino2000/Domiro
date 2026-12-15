// SPDX-License-Identifier: MIT
#include "popup.hpp"
#include <iostream>
#include <stdexcept>
#ifdef _WIN32
#include <windows.h>
#else
#include <gtk/gtk.h>
#endif

namespace {
using namespace domiro::panel;
void check(bool value, const char* why) { if (!value) throw std::runtime_error(why); }
constexpr auto title = "Native presence regression";
#ifdef _WIN32
using Native = HWND;
Native window() { return FindWindowW(L"Domiro.NativePanel", L"Native presence regression"); }
Native draft(Native root) { return FindWindowExW(root, nullptr, L"EDIT", nullptr); }
Native attachment(Native root) { return FindWindowExW(root, nullptr, L"BUTTON", L"+"); }
Native focused(Native) { return GetFocus(); }
void enter_draft(Native edit) { SetFocus(edit); SetWindowTextW(edit, L"draft abc"); SendMessageW(edit, EM_SETSEL, 2, 5); }
bool has_draft(Native edit) {
    wchar_t word[20]{};
    DWORD from{}, to{};
    GetWindowTextW(edit, word, 20);
    SendMessageW(edit, EM_GETSEL, reinterpret_cast<WPARAM>(&from), reinterpret_cast<LPARAM>(&to));
    return std::wstring_view(word) == L"draft abc" && from == 2 && to == 5;
}
int width(Native widget) {
    RECT bounds{};
    check(GetWindowRect(widget, &bounds), "cannot read HWND rectangle");
    return MulDiv(bounds.right - bounds.left, 96, GetDpiForWindow(widget));
}
void preedit(Native edit, bool active) { SendMessageW(edit, active ? WM_IME_STARTCOMPOSITION : WM_IME_ENDCOMPOSITION, 0, 0); }
void submit(Popup& popup, Native edit) {
    MSG msg{}; msg.hwnd = edit; msg.message = WM_KEYDOWN; msg.wParam = VK_RETURN;
    popup.handle_message(msg);
    msg.message = WM_KEYUP;
    popup.handle_message(msg);
}
bool visible(Native widget) { return IsWindowVisible(widget); }
bool unavailable(Native widget) { return !IsWindowVisible(widget) && !IsWindowEnabled(widget); }
void click(Native root, Native widget, int id) { SendMessageW(root, WM_COMMAND, MAKEWPARAM(id, BN_CLICKED), reinterpret_cast<LPARAM>(widget)); }
void pump() {}
#else
using Native = GtkWidget*;
Native window() {
    auto* windows = gtk_window_list_toplevels();
    Native found = nullptr;
    for (auto* i = windows; i; i = i->next) {
        auto* widget = GTK_WIDGET(i->data);
        if (const auto* label = gtk_window_get_title(GTK_WINDOW(widget)); label && std::string_view(label) == title) found = widget;
    }
    g_list_free(windows);
    return found;
}
Native find(Native root, bool edit) {
    if (edit ? GTK_IS_ENTRY(root) : GTK_IS_BUTTON(root) && std::string_view(gtk_button_get_label(GTK_BUTTON(root))) == "+") return root;
    if (!GTK_IS_CONTAINER(root)) return nullptr;
    auto* children = gtk_container_get_children(GTK_CONTAINER(root));
    Native found = nullptr;
    for (auto* i = children; i && !found; i = i->next) found = find(GTK_WIDGET(i->data), edit);
    g_list_free(children);
    return found;
}
Native draft(Native root) { return find(root, true); }
Native attachment(Native root) { return find(root, false); }
Native focused(Native root) { return gtk_window_get_focus(GTK_WINDOW(root)); }
void enter_draft(Native edit) {
    gtk_widget_grab_focus(edit);
    gtk_entry_set_text(GTK_ENTRY(edit), "draft abc");
    gtk_editable_select_region(GTK_EDITABLE(edit), 2, 5);
}
bool has_draft(Native edit) {
    gint from{}, to{};
    return std::string_view(gtk_entry_get_text(GTK_ENTRY(edit))) == "draft abc" &&
           gtk_editable_get_selection_bounds(GTK_EDITABLE(edit), &from, &to) && from == 2 && to == 5;
}
int width(Native widget) { return gtk_widget_get_allocated_width(widget); }
void preedit(Native edit, bool active) { g_signal_emit_by_name(edit, "preedit-changed", active ? "preedit" : ""); }
void submit(Popup&, Native edit) { g_signal_emit_by_name(edit, "activate"); }
bool visible(Native widget) { return gtk_widget_get_mapped(widget); }
bool unavailable(Native widget) { return !visible(widget) && !gtk_widget_get_can_focus(widget) && !gtk_widget_is_sensitive(widget); }
void click(Native, Native widget, int) { gtk_button_clicked(GTK_BUTTON(widget)); }
void pump() { while (g_main_context_pending(nullptr)) g_main_context_iteration(nullptr, FALSE); }
#endif

void verify() {
#ifdef _WIN32
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
#else
    check(gtk_init_check(nullptr, nullptr), "GTK display unavailable");
#endif
    for (std::string_view node : {
        R"({"id":"old","type":"form","on":{"submit":"save"}})",
        R"({"id":"old","type":"textInput","label":"Draft","required":false,"style":{"height":24}})",
        R"({"id":"old","type":"textInput","label":"Draft","clearOnSubmit":false,"style":{"height":24}})",
        R"({"id":"old","type":"button","label":"Save","roleAction":"submit","style":{"height":24}})"}) {
        bool rejected = false;
        try {
            Definition::parse(std::string(R"({"id":"test","title":"Old grammar","root":{"type":"panel","id":"root","children":[)")
                              + std::string(node) + "]}}");
        } catch (const std::runtime_error&) { rejected = true; }
        check(rejected, "obsolete form grammar accepted");
    }
    const auto def = std::make_shared<const Definition>(Definition::parse(R"({
        "id":"native-presence","title":"Native presence regression","root":{"type":"panel","id":"root","children":[
          {"type":"row","id":"row","style":{"gap":8},"children":[
            {"type":"textInput","id":"draft","label":"Draft","style":{"height":32,"grow":1}},
            {"type":"button","id":"attachment","label":"+","style":{"width":40,"height":32,"shrink":0}},
            {"type":"button","id":"save","label":"Save","style":{"width":64,"height":32,"shrink":0}}
          ]}
        ]}})"));
    int submits = 0, activations = 0, changes = 0;
    bool focus_leak = false;
    auto popup = mount_popup("retained-instance", def, [&](std::string_view event) {
        if (event.find("draft abc") != std::string_view::npos) focus_leak = true;
    }, 360, 144);
    popup->set_local_handler([&](const LocalControlEvent& event) {
        if (event.target == "draft" && event.signal == LocalControlSignal::Changed) ++changes;
        if (event.target == "draft" && event.signal == LocalControlSignal::Submitted) ++submits;
        if (event.target == "attachment" && event.signal == LocalControlSignal::Pressed) ++activations;
    });
    const auto mutate = [&](Presence state) {
        check(popup->apply({SetPresence{"attachment", state}}) == MutationStatus::Applied, "presence update rejected");
        pump();
    };
    popup->show();
    pump();
    const auto top = window();
    check(top != nullptr && popup->visible(), "native panel not visible");
    const auto edit = draft(top), old_button = attachment(top);
    check(edit && old_button && visible(old_button), "native controls missing");
#ifdef _WIN32
    const int old_id = GetDlgCtrlID(old_button);
#else
    const int old_id = 0;
    g_object_ref(old_button); // Even retained external refs must not call the Popup after unmount.
#endif
    enter_draft(edit);
    pump();
    const int original_changes = changes;
    const int narrow = width(edit);
    check(narrow == 240 && width(old_button) == 40, "Taffy visible slot or gap mismatch");
    check(has_draft(edit) && focused(top) == edit, "could not select native draft");
    const auto unchanged = [&] {
        check(draft(top) == edit && focused(top) == edit && has_draft(edit), "draft identity, focus, text or selection changed");
        check(!submits && !activations && changes == original_changes, "presence update emitted a control intent");
    };
    check(popup->can_write_node_text("draft", "replacement") &&
          popup->can_write_node_text("draft", std::string(4096, 'a')) &&
          !popup->can_write_node_text("draft", std::string(4097, 'a')) &&
          !popup->can_write_node_text("draft", "new\nline") &&
          !popup->can_write_node_text("draft", "\xc0\x80") &&
          !popup->can_write_node_text("attachment", "replacement") &&
          !popup->can_write_node_text("missing", "replacement"), "native preflight accepted an invalid entry write");
    unchanged();
    check(popup->apply({SetPresence{"attachment", Presence::Hidden}, SetPresence{"draft", Presence::Unmounted}})
          == MutationStatus::WrongKind && visible(old_button), "invalid batch partially applied or targeted draft");
    preedit(edit, true);
    check(!popup->can_write_node_text("draft", "") && !popup->clear_node_text("draft"),
          "native preflight or write accepted active composition");
    mutate(Presence::Hidden);
    check(attachment(top) == old_button && unavailable(old_button) && width(edit) == narrow, "hidden released space or kept input");
    click(top, old_button, old_id);
    unchanged();
    mutate(Presence::Collapsed);
    check(attachment(top) == old_button && unavailable(old_button) && width(edit) == 288, "collapsed replaced button or retained space");
    mutate(Presence::Visible);
    check(attachment(top) == old_button && visible(old_button) && width(edit) == narrow, "collapsed failed to retain control");
    mutate(Presence::Unmounted);
    check(!attachment(top) && width(edit) == 288, "unmounted button still attached or reserves space");
#ifdef _WIN32
    check(!IsWindow(old_button), "unmounted HWND still alive");
#else
    check(!gtk_widget_get_parent(old_button), "unmounted GtkButton still parented");
#endif
    mutate(Presence::Visible);
    const auto new_button = attachment(top);
    check(new_button && new_button != old_button && visible(new_button) && width(edit) == narrow, "remount did not create a fresh button in the authored slot");
#ifdef _WIN32
    check(GetDlgCtrlID(new_button) != old_id, "remount reused notification identity");
    click(top, new_button, old_id); // Even a reused HWND cannot admit the old notification ID.
#endif
    click(top, old_button, old_id);
    submit(*popup, edit);
    unchanged(); // Synthetic native preedit notification must survive every unrelated transaction.
    preedit(edit, false);
    submit(*popup, edit);
    check(submits == 1 && popup->read_node_text("draft") == "draft abc" && !focus_leak,
          "entry submit did not preserve private draft");
#ifdef _WIN32
    click(top, new_button, GetDlgCtrlID(new_button));
#else
    click(top, new_button, 0);
    g_object_unref(old_button);
#endif
    check(activations == 1, "fresh button did not activate exactly once");
    const int before_clear = changes;
    check(popup->can_write_node_text("draft", "") && popup->clear_node_text("draft") &&
          popup->read_node_text("draft") == "" && changes == before_clear,
          "explicit entry clear emitted a control intent or failed");
    std::cout << "native widths 240/240/288/288/240; sibling identity/focus/text/selection, preedit gate, stale callback rejection and submit verified\n";
}
}
int main() {
    try { verify(); }
    catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
