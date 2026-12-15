// SPDX-License-Identifier: MIT
#include "anchor.hpp"
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <thread>
#ifdef _WIN32
#include <imm.h>
#else
#include <gtk/gtk.h>
#include <gdk/gdkx.h>
#endif

namespace domiro::panel { extern thread_local unsigned layout_computes_for_test; }
namespace {
using namespace domiro::panel;
using namespace std::chrono_literals;
void check(bool ok, const char* why) { if (!ok) throw std::runtime_error(why); }

#ifdef _WIN32
struct Native {
    HWND host{}, panel{}, edit{}, list{};
    Native() {
        SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        host = CreateWindowExW(0, L"STATIC", L"Combined reading test", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                               50, 50, 680, 460, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        check(host != nullptr, "cannot create Win32 viewport");
        ShowWindow(host, SW_SHOWNORMAL);
    }
    ~Native() { DestroyWindow(host); }
    AnchorHost target() { return {host, true}; }
    void bind() {
        panel = FindWindowExW(host, nullptr, L"Domiro.NativePanel", nullptr);
        edit = FindWindowExW(panel, nullptr, L"EDIT", nullptr);
        list = FindWindowExW(panel, nullptr, L"STATIC", L"entry-18");
        check(panel && edit && list, "native card controls missing");
        SetFocus(edit);
        SetWindowTextW(edit, L"private draft");
        SendMessageW(edit, EM_SETSEL, 2, 6);
    }
    void pump(Popup& popup) {
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
            if (!popup.handle_message(msg)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    }
    int reading_y() const {
        RECT r{};
        check(GetWindowRect(list, &r) != FALSE, "reading bounds unavailable");
        POINT p{r.left, r.top};
        check(ScreenToClient(panel, &p) != FALSE, "reading position unavailable");
        return p.y;
    }
    int width() const {
        RECT bounds{};
        GetWindowRect(edit, &bounds);
        return MulDiv(bounds.right - bounds.left, 96, GetDpiForWindow(edit));
    }
    bool stable() const {
        wchar_t text[32]{};
        DWORD from{}, to{};
        GetWindowTextW(edit, text, 32);
        SendMessageW(edit, EM_GETSEL, reinterpret_cast<WPARAM>(&from), reinterpret_cast<LPARAM>(&to));
        return FindWindowExW(host, nullptr, L"Domiro.NativePanel", nullptr) == panel &&
               FindWindowExW(panel, nullptr, L"EDIT", nullptr) == edit &&
               FindWindowExW(panel, nullptr, L"STATIC", L"entry-18") == list && GetFocus() == edit &&
               std::wstring_view(text) == L"private draft" && from == 2 && to == 6 && width() == 240;
    }
    void theme() const {
        LOGFONTW font{};
        auto handle = reinterpret_cast<HFONT>(SendMessageW(edit, WM_GETFONT, 0, 0));
        check(handle && GetObjectW(handle, sizeof(font), &font) == sizeof(font) &&
              font.lfHeight == -MulDiv(18, GetDpiForWindow(edit), 96), "native EDIT font did not use explicit theme override");
    }
    void begin() { SendMessageW(edit, WM_IME_STARTCOMPOSITION, 0, 0); }
    void end() { SendMessageW(edit, WM_IME_ENDCOMPOSITION, 0, 0); }
    void submit(Popup& popup) {
        MSG msg{}; msg.hwnd = edit; msg.message = WM_KEYDOWN; msg.wParam = VK_RETURN;
        popup.handle_message(msg);
        msg.message = WM_KEYUP; popup.handle_message(msg);
    }
};
#else
GtkWidget* find(GtkWidget* widget, GType type, const char* label = nullptr) {
    if (g_type_is_a(G_OBJECT_TYPE(widget), type) &&
        (!label || std::string_view(gtk_label_get_text(GTK_LABEL(widget))) == label)) return widget;
    if (!GTK_IS_CONTAINER(widget)) return nullptr;
    auto* children = gtk_container_get_children(GTK_CONTAINER(widget));
    GtkWidget* result = nullptr;
    for (auto* it = children; it && !result; it = it->next) result = find(GTK_WIDGET(it->data), type, label);
    g_list_free(children);
    return result;
}
struct Native {
    GtkWidget *host{}, *overlay{}, *panel{}, *edit{}, *list{};
    std::string preedit;
    unsigned began = 0, ended = 0;
    bool real_x11;
    explicit Native(bool real) : real_x11(real) {
        check(gtk_init_check(nullptr, nullptr), "GTK display unavailable");
        host = gtk_window_new(GTK_WINDOW_TOPLEVEL);
        gtk_window_set_title(GTK_WINDOW(host), "Combined reading test");
        gtk_window_set_default_size(GTK_WINDOW(host), 680, 460);
        overlay = gtk_overlay_new();
        gtk_container_add(GTK_CONTAINER(host), overlay);
        gtk_container_add(GTK_CONTAINER(overlay), gtk_drawing_area_new());
        gtk_widget_show_all(host);
    }
    ~Native() { gtk_widget_destroy(host); }
    AnchorHost target() { return {GTK_WINDOW(host), true}; }
    void bind() {
        panel = find(overlay, GTK_TYPE_EVENT_BOX);
        edit = find(panel, GTK_TYPE_ENTRY);
        list = find(panel, GTK_TYPE_LABEL, "entry-18");
        check(panel && edit && list, "native card controls missing");
        g_signal_connect(edit, "preedit-changed", G_CALLBACK(+[](GtkEntry*, const gchar* text, gpointer arg) {
            auto& self = *static_cast<Native*>(arg);
            if (self.preedit.empty() && text && *text) ++self.began;
            if (!self.preedit.empty() && (!text || !*text)) ++self.ended;
            self.preedit = text ? text : "";
        }), this);
        gtk_widget_grab_focus(edit);
        gtk_entry_set_text(GTK_ENTRY(edit), "private draft");
        gtk_editable_select_region(GTK_EDITABLE(edit), 2, 6);
    }
    void pump(Popup&) { while (g_main_context_pending(nullptr)) g_main_context_iteration(nullptr, FALSE); }
    int reading_y() const {
        gint x{}, y{};
        check(gtk_widget_translate_coordinates(list, panel, 0, 0, &x, &y), "reading position unavailable");
        return y;
    }
    int width() const { return gtk_widget_get_allocated_width(edit); }
    bool stable() const {
        gint from{}, to{};
        return find(overlay, GTK_TYPE_EVENT_BOX) == panel && find(panel, GTK_TYPE_ENTRY) == edit &&
               find(panel, GTK_TYPE_LABEL, "entry-18") == list && gtk_window_get_focus(GTK_WINDOW(host)) == edit &&
               std::string_view(gtk_entry_get_text(GTK_ENTRY(edit))) == "private draft" && width() == 240 &&
               gtk_editable_get_selection_bounds(GTK_EDITABLE(edit), &from, &to) && from == 2 && to == 6;
    }
    void theme() const {
        auto* context = gtk_widget_get_style_context(edit);
        const auto state = gtk_style_context_get_state(context);
        PangoFontDescription* font = nullptr;
        GdkRGBA color{};
        gtk_style_context_get(context, state, "font", &font, nullptr);
        gtk_style_context_get_color(context, state, &color);
        const auto size = font ? pango_font_description_get_size(font) : 0;
        const bool absolute = font && pango_font_description_get_size_is_absolute(font);
        const auto dpi = pango_cairo_context_get_resolution(gtk_widget_get_pango_context(edit));
        const auto px = size / static_cast<double>(PANGO_SCALE) * (absolute ? 1.0 : (dpi > 0 ? dpi : 96.0) / 72);
        const bool correct = font && std::abs(px - 18.0) < 0.1 &&
                             std::lround(color.red * 255) == 0x34 && std::lround(color.green * 255) == 0x56 &&
                             std::lround(color.blue * 255) == 0x78;
        if (font) pango_font_description_free(font);
        if (!correct) std::cerr << "GTK edit font px=" << px << " rgb=" << color.red << ',' << color.green << ',' << color.blue << '\n';
        check(correct, "native GtkEntry font/color did not use authored precedence");
    }
    void key(const char* keys) {
        check(GDK_IS_X11_DISPLAY(gtk_widget_get_display(host)), "--real-x11 needs X11");
        // Use only on a private Xvfb display; do not inject into the user's session.
        check(std::getenv("DOMIRO_TEST_PRIVATE_X11") != nullptr, "--real-x11 requires private display acknowledgement");
        const auto xid = gdk_x11_window_get_xid(gtk_widget_get_window(host));
        const auto command = "xdotool windowfocus --sync " + std::to_string(xid) + " key --clearmodifiers " + keys;
        check(std::system(command.c_str()) == 0, "X11 key injection failed");
    }
    void begin() {
        if (real_x11) key("ctrl+shift+u 4 1");
        else g_signal_emit_by_name(edit, "preedit-changed", "u41");
    }
    void end() {
        if (real_x11) key("Escape"); // Keep the selected committed draft unchanged.
        else g_signal_emit_by_name(edit, "preedit-changed", "");
    }
    void submit(Popup&) { g_signal_emit_by_name(edit, "activate"); }
};
#endif

void verify(bool real_x11) {
#ifdef _WIN32
    (void)real_x11;
    Native native;
#else
    Native native(real_x11);
#endif
    std::string authored = R"({"id":"card","title":"Reading card","theme":{"gap":23,
      "defaults":{"row":{"gap":12},"textInput":{"fontSize":16,"color":"#123456"}},
      "styles":{"actionRow":{"gap":8},"writer":{"fontSize":17,"color":"#345678"}}},
      "root":{"type":"panel","id":"editor","style":{"gap":8,"fontFamily":"Sans"},"children":[
      {"id":"history","type":"scrollList","style":{"height":132,"shrink":0},"scroll":{"bar":"hidden"},
       "templates":{"line":{"id":"line","type":"text","label":"New line","style":{"height":24}}},"children":[)";
    for (int i = 0; i < 64; ++i) {
        if (i) authored += ',';
        const auto key = "entry-" + std::to_string(i);
        authored += "{\"id\":\"" + key + "\",\"type\":\"text\",\"label\":\"" + key + "\",\"style\":{\"height\":24}}";
    }
    authored += R"(]},{"type":"row","id":"actions","styleName":"actionRow","children":[
      {"type":"textInput","id":"draft","label":"Draft","styleName":"writer","style":{"height":34,"grow":1,"fontSize":18}},
      {"type":"button","id":"attach","label":"+","style":{"height":34,"width":40,"shrink":0}},
      {"type":"button","id":"send","label":"Send","style":{"height":34,"width":64,"shrink":0}}]}]}})";
    auto definition = std::make_shared<const Definition>(Definition::parse(authored));
    const auto& writer = definition->nodes[67];
    check(definition->nodes[66].style.gap == 8 && writer.appearance.font_size == 18 &&
          writer.appearance.font_family == "Sans" && writer.appearance.color == 0x345678,
          "theme default/named/inline/inherited precedence did not resolve");
    unsigned submitted = 0;
    bool focus_leak = false;
    AnchorRect rect{16, 24, 360, 186};
    auto panel = mount_anchored(native.target(), rect, "reading", definition, [&](std::string_view event) {
        if (event.find("private draft") != std::string_view::npos) focus_leak = true;
    });
    panel->set_local_handler([&](const LocalControlEvent& event) {
        if (event.target == "draft" && event.signal == LocalControlSignal::Submitted) ++submitted;
    });
    const auto wait = [&](auto ready, const char* why) {
        for (auto end = std::chrono::steady_clock::now() + 3s; std::chrono::steady_clock::now() < end;) {
            native.pump(*panel);
            if (ready()) return;
            std::this_thread::sleep_for(10ms);
        }
        throw std::runtime_error(why);
    };
    panel->show();
    wait([&] { return panel->placed(rect); }, "initial card placement never landed");
    native.bind();
    native.theme();
    const auto initial_y = native.reading_y();
    check(panel->scroll_to_node("entry-18"), "could not scroll to known reading node");
    wait([&] { return native.reading_y() < initial_y; }, "native scroll did not move the reading node");
    const auto reading_y = native.reading_y();
    check(native.stable(), "initial native input identity/focus/selection or themed width incorrect");
    native.begin();
#ifndef _WIN32
    wait([&] { return native.began == 1 && !native.preedit.empty(); }, "GTK input method did not start preedit");
    const auto composition = native.preedit;
#endif
    native.submit(*panel);
    check(!submitted, "preedit allowed submit before updates");
    const auto computes = layout_computes_for_test;
    for (int i = 0; i < 12; ++i) {
        check(panel->apply({SetText{"entry-63", "updated " + std::to_string(i)}}) == MutationStatus::Applied,
              "live history update failed");
        rect.x += 5;
        rect.y += (i % 2 == 0 ? 7 : -3);
        panel->place(rect);
        wait([&] { return panel->placed(rect); }, "translated card not positioned natively");
        check(native.reading_y() == reading_y, "translation/update lost reading position");
        check(native.stable(), "update/move changed draft identity, focus, text, selection or size");
#ifndef _WIN32
        check(native.preedit == composition && native.ended == 0, "history/move ended or changed GTK preedit");
#endif
    }
    check(layout_computes_for_test == computes, "same-size placement and data updates recomputed Taffy layout");
    check(panel->put_child("history", "line", "new") == MutationStatus::Applied &&
          panel->remove_child("history", "new") == MutationStatus::Applied,
          "keyed reading updates failed");
    wait([&] { return native.reading_y() == reading_y; }, "keyed updates lost reading position");
    check(native.stable(), "keyed updates disturbed the native draft");
    native.submit(*panel);
    check(!submitted, "preedit was lost during reading/translation");
    native.end();
#ifndef _WIN32
    wait([&] { return native.ended == 1 && native.preedit.empty(); }, "GTK input method did not finish preedit");
    if (real_x11) {
        native.key("Return");
        wait([&] { return submitted != 0; }, "native Return did not submit after preedit");
    } else {
        native.submit(*panel);
    }
#else
    native.submit(*panel);
#endif
    check(submitted == 1 && panel->read_node_text("draft") == "private draft" && !focus_leak,
          "one post-preedit intent expected without changing or disclosing the draft");
    ++rect.width;
    panel->place(rect);
    wait([&] { return panel->placed(rect) && native.width() == 241; }, "width change did not reflow native card");
    check(layout_computes_for_test > computes, "test counter missed actual Taffy resize compute");
    std::cout << "entry-18 reading position held across 12 updates/translations and keyed churn; draft width=240; submits=1; "
              << (real_x11 ? "real GTK X11 Unicode preedit" : "synthetic native preedit notification") << '\n';
}
}
int main(int argc, char** argv) {
    try {
        const bool real = argc == 2 && std::string_view(argv[1]) == "--real-x11";
        check(argc == 1 || real, "usage: domiro-panel-reading-test [--real-x11]");
#ifdef _WIN32
        check(!real, "--real-x11 only available on Linux");
#endif
        verify(real);
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
