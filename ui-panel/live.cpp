// SPDX-License-Identifier: MIT
#include "popup.hpp"
#ifndef _WIN32
#include <gtk/gtk.h>
#endif
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <utility>

namespace {
using namespace domiro::panel;
struct Feed {
    std::unique_ptr<Popup> panel;
    unsigned step = 0;
    void tick() {
        ++step;
        const auto key = "row-" + std::to_string(step);
        if (panel->put_child("feed", "line", key) != MutationStatus::Applied)
            throw std::runtime_error("cannot insert live line");
        const auto line = panel->child_node("feed", key, "line");
        if (!line || panel->apply({SetText{"status", "Feed updates: " + std::to_string(step)},
                                  SetText{*line, "Record " + std::to_string(step)}}) != MutationStatus::Applied)
            throw std::runtime_error("cannot update live line");
        if (step > 300 && panel->remove_child("feed", "row-" + std::to_string(step - 300)) != MutationStatus::Applied)
            throw std::runtime_error("cannot remove old live line");
    }
};
int run(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) throw std::runtime_error("cannot open live.panel.json");
    std::string source(256 * 1024 + 1, '\0');
    file.read(source.data(), static_cast<std::streamsize>(source.size()));
    source.resize(static_cast<std::size_t>(file.gcount()));
    auto def = std::make_shared<const Definition>(Definition::parse(source));
#ifndef _WIN32
    if (!gtk_init_check(nullptr, nullptr)) throw std::runtime_error("GTK display unavailable");
#endif
    Feed feed;
    feed.panel = mount_popup("local-feed", def, [](std::string_view event) { std::cout << event << std::endl; }, 480, 300);
    feed.panel->set_local_handler([](const LocalControlEvent& event) {
        if (event.signal != LocalControlSignal::Changed)
            std::cout << (event.signal == LocalControlSignal::Submitted ? "entry.submit " : "button.press ")
                      << event.target << '\n';
    });
    for (int i = 0; i < 40; ++i) feed.tick();
    feed.panel->show();
#ifdef _WIN32
    auto timer = SetTimer(nullptr, 0, 180, nullptr);
    if (!timer) throw std::runtime_error("cannot create sample timer");
    struct Stop { UINT_PTR id; ~Stop() { KillTimer(nullptr, id); } } stop{timer};
    MSG msg{};
    BOOL next;
    while ((next = GetMessageW(&msg, nullptr, 0, 0)) > 0 && feed.panel->visible()) {
        if (!msg.hwnd && msg.message == WM_TIMER && msg.wParam == timer) feed.tick();
        else if (!feed.panel->handle_message(msg)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    }
    return next < 0 ? 1 : 0;
#else
    std::exception_ptr failure;
    struct Loop { Feed& feed; std::exception_ptr& failure; } loop{feed, failure};
    g_timeout_add(180, [](gpointer ptr) -> gboolean {
        auto& loop = *static_cast<Loop*>(ptr);
        try {
            if (loop.feed.panel->visible()) { loop.feed.tick(); return G_SOURCE_CONTINUE; }
        } catch (...) { loop.failure = std::current_exception(); }
        gtk_main_quit();
        return G_SOURCE_REMOVE;
    }, &loop);
    gtk_main();
    if (failure) std::rethrow_exception(failure);
    return 0;
#endif
}
}

#ifdef _WIN32
int wmain(int argc, wchar_t** argv) {
#else
int main(int argc, char** argv) {
#endif
    if (argc != 2) { std::cerr << "usage: domiro-live-panel <live.panel.json>\n"; return 2; }
    try { return run(argv[1]); }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
