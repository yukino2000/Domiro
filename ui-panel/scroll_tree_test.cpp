// SPDX-License-Identifier: MIT
#include "popup.hpp"
#include "win32_text.hpp"
#include <windowsx.h>
#include <commctrl.h>
#include <exception>
#include <iostream>
#include <thread>

using namespace domiro::panel;
namespace {
void check(bool condition, const char* why) { if (!condition) throw std::runtime_error(why); }
RECT bounds(HWND child, HWND parent) {
    RECT r{};
    if (GetWindowRect(child, &r)) MapWindowPoints(nullptr, parent, reinterpret_cast<POINT*>(&r), 2);
    return r;
}
void verify_dpi_reading_anchor() {
    std::string source = R"({"id":"dpi","title":"Private DPI reading anchor","root":{"type":"panel","id":"root","children":[
      {"type":"scrollList","id":"history","style":{"height":96,"shrink":0},"scroll":{"bar":"always","followEnd":true},"children":[)";
    for (int i = 0; i < 24; ++i) {
        if (i) source += ',';
        const auto id = "entry-" + std::to_string(i);
        source += "{\"id\":\"" + id + "\",\"type\":\"text\",\"label\":\"" + id +
            "\",\"style\":{\"height\":24,\"shrink\":0}}";
    }
    source += R"(]},{"type":"textInput","id":"draft","label":"Draft","style":{"height":30}}]}})";
    auto def = std::make_shared<const Definition>(Definition::parse(source));
    auto popup = mount_popup("dpi", def, [](std::string_view) {}, 340, 165, true);
    popup->show();
    const auto host = FindWindowW(L"Domiro.NativePanel", L"Private DPI reading anchor");
    const auto bar = FindWindowExW(host, nullptr, L"SCROLLBAR", nullptr);
    const auto row = FindWindowExW(host, nullptr, L"STATIC", L"entry-9");
    const auto edit = FindWindowExW(host, nullptr, L"EDIT", nullptr);
    check(host && bar && row && edit, "missing native DPI fixture controls");
    const auto position = [&] {
        SCROLLINFO info{sizeof(info), SIF_POS, 0, 0, 0, 0, 0};
        check(GetScrollInfo(bar, SB_CTL, &info), "missing native scroll position");
        return info.nPos;
    };
    RECT frame{};
    check(GetWindowRect(host, &frame), "missing DPI fixture bounds");
    const auto change_dpi = [&](int dpi) {
        const RECT suggested{frame.left, frame.top, frame.left + MulDiv(340, dpi, 96),
            frame.top + MulDiv(165, dpi, 96)};
        // A synthetic per-monitor notification, delivered to the actual native
        // popup on the inactive desktop. No monitor config/input is changed.
        SendMessageW(host, WM_DPICHANGED, MAKEWPARAM(dpi, dpi), reinterpret_cast<LPARAM>(&suggested));
    };
    change_dpi(96);
    SendMessageW(host, WM_VSCROLL, SB_TOP, reinterpret_cast<LPARAM>(bar));
    for (int i = 0; i < 11; ++i) SendMessageW(host, WM_VSCROLL, SB_LINEDOWN, reinterpret_cast<LPARAM>(bar));
    check(position() == 220 && bounds(row, host).top == -4, "expected entry-9 clipped by four pixels at 96 DPI");
    SetWindowTextW(edit, L"held draft");
    SendMessageW(edit, EM_SETSEL, 2, 6);
    change_dpi(144);
    check(position() == 330 && bounds(row, host).top == -6, "144 DPI lost first visible row or logical inset");
    change_dpi(96);
    check(position() == 220 && bounds(row, host).top == -4, "96 DPI return lost first visible row or logical inset");
    DWORD start{}, end{};
    SendMessageW(edit, EM_GETSEL, reinterpret_cast<WPARAM>(&start), reinterpret_cast<LPARAM>(&end));
    check(edit == FindWindowExW(host, nullptr, L"EDIT", nullptr) && start == 2 && end == 6 &&
          popup->read_node_text("draft") == "held draft", "DPI relayout replaced or disturbed the native draft");
    SendMessageW(host, WM_VSCROLL, SB_BOTTOM, reinterpret_cast<LPARAM>(bar));
    change_dpi(144);
    check(position() == (24 * 24 - 96) * 3 / 2, "DPI relayout lost follow-end");
}

struct ScrollProbe {
    unsigned paints = 0, formats = 0;
    static LRESULT CALLBACK track(HWND hwnd, UINT msg, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR data) {
        auto& probe = *reinterpret_cast<ScrollProbe*>(data);
        if (msg == WM_PAINT) ++probe.paints;
        if (msg == EM_SETTARGETDEVICE || msg == EM_SETRECT || msg == EM_SETRECTNP) ++probe.formats;
        return DefSubclassProc(hwnd, msg, w, l);
    }
};

void verify_reading_damage() {
    ScrollProbe header, content;
    auto def = std::make_shared<const Definition>(Definition::parse(R"({
      "id":"read","title":"Reading damage",
      "root":{"type":"column","id":"root","style":{"backgroundColor":"#FFFFFF"},"children":[
        {"type":"button","id":"nav","label":"Navigation","style":{"height":32,"backgroundColor":"#EBEBEB"}},
        {"type":"scrollList","id":"feed","style":{"height":184,"shrink":0},"scroll":{"bar":"always"},"children":[
          {"type":"text","id":"body","label":"\u4e2d\n\u6587\n\u6d4b\n\u91cf\n\u884c\n\u5c3e","selectable":true,
           "style":{"fontFamily":"Microsoft YaHei UI","fontSize":14,"shrink":0}},
          {"type":"column","id":"space","style":{"height":300,"shrink":0},"children":[]},
          {"type":"button","id":"far","label":"Far","style":{"height":40,"shrink":0}}
        ]}]}})"));
    auto popup = mount_popup("read", def, [](std::string_view) {}, 550, 250, true);
    popup->show();
    const auto host = FindWindowW(L"Domiro.NativePanel", L"Reading damage");
    const auto bar = FindWindowExW(host, nullptr, L"SCROLLBAR", nullptr);
    const auto body = FindWindowExW(host, nullptr, MSFTEDIT_CLASS, nullptr);
    const auto nav = FindWindowExW(host, nullptr, L"BUTTON", L"Navigation");
    const auto distant = FindWindowExW(host, nullptr, L"BUTTON", L"Far");
    check(host && bar && body && nav && distant, "missing reading fixture");
    auto fits = [&] {
        const auto lines = SendMessageW(body, EM_GETLINECOUNT, 0, 0);
        POINT last{}, prior{};
        SendMessageW(body, EM_POSFROMCHAR, reinterpret_cast<WPARAM>(&last), SendMessageW(body, EM_LINEINDEX, lines-1, 0));
        SendMessageW(body, EM_POSFROMCHAR, reinterpret_cast<WPARAM>(&prior), SendMessageW(body, EM_LINEINDEX, lines-2, 0));
        RECT client{};
        GetClientRect(body, &client);
        std::cout << "read: " << lines << " lines, last " << last.y << ", prior " << prior.y
                  << ", client " << client.right << "x" << client.bottom << '\n';
        check(lines >= 6 && last.y > prior.y && last.y + (last.y - prior.y) <= client.bottom &&
              SendMessageW(body, EM_GETFIRSTVISIBLELINE, 0, 0) == 0, "CJK last line clipped");
    };
    fits();
    const auto before = bounds(distant, host);
    const auto start = bounds(body, host);
    SendMessageW(body, EM_SETSEL, 0, 1);
    RedrawWindow(host, nullptr, nullptr, RDW_UPDATENOW | RDW_ALLCHILDREN);
    check(SetWindowSubclass(nav, ScrollProbe::track, 1, reinterpret_cast<DWORD_PTR>(&header)) &&
          SetWindowSubclass(body, ScrollProbe::track, 1, reinterpret_cast<DWORD_PTR>(&content)), "scroll paint probes");
    SendMessageW(host, WM_VSCROLL, SB_LINEDOWN, reinterpret_cast<LPARAM>(bar));
    check(!GetUpdateRect(nav, nullptr, FALSE), "list scroll invalidated stationary navigation");
    check(bounds(body, host).top < start.top && bounds(distant, host).top == before.top, "wrong scrolling child range");
    CHARRANGE sel{};
    SendMessageW(body, EM_EXGETSEL, 0, reinterpret_cast<LPARAM>(&sel));
    check(sel.cpMin == 0 && sel.cpMax == 1, "scroll lost selection");
    SendMessageW(host, WM_VSCROLL, SB_BOTTOM, reinterpret_cast<LPARAM>(bar));
    const auto bottom = bounds(distant, host);
    check(bottom.top >= start.top && bottom.bottom <= bounds(bar, host).bottom, "re-entered row not repositioned");
    SendMessageW(host, WM_VSCROLL, SB_TOP, reinterpret_cast<LPARAM>(bar));
    check(bounds(body, host).top == start.top, "first row did not return");
    fits();
    for (int step = 0; step < 12; ++step) {
        POINT p{12, start.top + 16};
        ClientToScreen(host, &p);
        SendMessageW(host, WM_MOUSEWHEEL, MAKEWPARAM(0, step % 2 ? 120 : -120), MAKELPARAM(p.x,p.y));
    }
    check(!header.paints && !content.formats && content.paints, "pure scroll repainted header or rewrapped text");
    std::cout << "Scroll paints: navigation=" << header.paints << " text=" << content.paints
              << " reformat=" << content.formats << '\n';
    RemoveWindowSubclass(nav, ScrollProbe::track, 1);
    RemoveWindowSubclass(body, ScrollProbe::track, 1);
    std::string paragraph;
    for (int i = 0; i < 256; ++i) paragraph += "\xe4\xb8\xad";
    check(popup->apply({SetText{"body", paragraph}}) == MutationStatus::Applied, "wrapped paragraph rejected");
    fits();
    const auto wide_height = bounds(body, host).bottom - bounds(body, host).top;
    popup->resize(300, 250);
    fits();
    check(bounds(body, host).bottom - bounds(body, host).top > wide_height, "resize kept stale wrap height");
}

void probe(HDESK desktop) {
    check(SetThreadDesktop(desktop), "private desktop unavailable");
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    verify_reading_damage();
    verify_dpi_reading_anchor();
    const auto def = std::make_shared<const Definition>(Definition::parse(R"({"id":"demo","title":"Private scroll tree",
      "root":{"type":"column","id":"root","children":[
       {"type":"textInput","id":"query","label":"Find","style":{"height":24}},
       {"type":"scrollList","id":"catalog","style":{"height":85,"shrink":0},"scroll":{"bar":"always"},"children":[
        {"type":"scrollList","id":"strip","style":{"height":32},"scroll":{"axis":"horizontal","bar":"hidden"},"children":[
          {"type":"row","id":"card","style":{"width":540},"children":[{"type":"button","id":"price","label":"Catalog price","style":{"width":540,"height":28}}]}]},
        {"type":"button","id":"overflow","label":"Catalog extra","style":{"height":100}}]},
       {"type":"scrollList","id":"log","scroll":{"bar":"hidden"},"style":{"height":88,"shrink":0},"templates":{
         "entry":{"type":"column","id":"entry","children":[
          {"type":"text","id":"heading","label":"Instrument","style":{"height":24}},
          {"type":"text","id":"detail","label":"initial","selectable":true}
         ]}}}
      ]}})"));
    auto popup = mount_popup("private", def, [](std::string_view) {}, 365, 260);
    popup->show();
    const auto host = FindWindowW(L"Domiro.NativePanel", L"Private scroll tree");
    const auto price = GetDlgItem(host, 105), query = GetDlgItem(host, 101);
    check(host && price && query, "catalog and search widget missing");
    check(IsWindowVisible(query), "search fixture needs a visible host on the private desktop");
    const auto bar = FindWindowExW(host, nullptr, L"SCROLLBAR", nullptr);
    check(bar && (GetWindowLongPtrW(bar, GWL_STYLE) & SBS_VERT) &&
          !FindWindowExW(host, bar, L"SCROLLBAR", nullptr), "hidden horizontal bar was not independent");
    auto wheel = [&](HWND destination, UINT msg, POINT point, short delta) {
        ClientToScreen(host, &point);
        SendMessageW(destination, msg, MAKEWPARAM(0, delta), MAKELPARAM(point.x, point.y));
    };
    const auto before = bounds(price, host);
    wheel(price, WM_MOUSEHWHEEL, {before.left + 10, before.top + 6}, 120);
    const auto after = bounds(price, host);
    check(after.left < before.left && after.top == before.top, "hidden horizontal axis failed to move actual child");
    const auto region = CreateRectRgn(0, 0, 0, 0);
    GetWindowRgn(price, region);
    RECT clip{};
    GetRgnBox(region, &clip);
    DeleteObject(region);
    check(clip.left > 0 && clip.right - clip.left < after.right - after.left, "nested child region was not clipped");
    SendMessageW(host, WM_VSCROLL, SB_LINEDOWN, reinterpret_cast<LPARAM>(bar));
    check(bounds(price, host).top < after.top, "native scrollbar did not scroll catalog subtree");

    auto put = [&](std::string_view key, std::string text) {
        check(popup->put_child("log", "entry", key) == MutationStatus::Applied, "keyed template insert failed");
        const auto id = popup->child_node("log", key, "detail");
        const auto heading = popup->child_node("log", key, "heading");
        check(id && heading && *id != *heading, "multiple fields in one template did not resolve");
        check(popup->apply({SetText{*id, std::move(text)}, SetText{*heading, "Build output"}}) == MutationStatus::Applied,
              "scoped field updates failed");
        return *id;
    };
    const auto first = put("one", "frame ground \xe4\xb8\xad");
    const auto second = put("two", "frame material");
    const auto third = put("three", "frame compile");
    check(popup->contains_node("log", second) && !popup->contains_node("catalog", second), "incorrect keyed ancestry");
    auto m = popup->find_text("log", "frame");
    check(m && m->node == first, "find did not search first dynamic descendant");
    m = popup->find_text("log", "frame", m);
    check(m && m->node == second, "find did not advance across ordinary siblings");
    m = popup->find_text("log", "frame", m, true);
    check(m && m->node == first, "reverse find skipped the prior child");
    m = popup->find_text("log", "frame", m, true);
    check(m && m->node == third, "reverse find did not wrap");
    check(popup->select_text(*m) && popup->scroll_to_node(third), "match select/scroll composition failed");
    HWND matched{};
    for (auto child = FindWindowExW(host, nullptr, MSFTEDIT_CLASS, nullptr); child;
         child = FindWindowExW(host, child, MSFTEDIT_CLASS, nullptr)) {
        wchar_t sample[32]{};
        GetWindowTextW(child, sample, 32);
        if (std::wstring_view(sample) == L"frame compile") { matched = child; break; }
    }
    check(matched != nullptr, "match did not select a real native RichEdit");
    wchar_t text[32]{};
    SendMessageW(matched, EM_GETSELTEXT, 0, reinterpret_cast<LPARAM>(text));
    check(std::wstring_view(text) == L"frame", "actual native selection differs from matched text");
    const auto prior = bounds(matched, host);
    check(popup->apply({AppendNodeText{third, "\nline two\nline three\nline four\nline five\nline six\nline seven\nmatch deep"}}) == MutationStatus::Applied,
          "incremental addition failed");
    const auto grown = bounds(matched, host);
    SendMessageW(matched, EM_GETSELTEXT, 0, reinterpret_cast<LPARAM>(text));
    check(grown.bottom - grown.top > prior.bottom - prior.top && grown.top == prior.top &&
          std::wstring_view(text) == L"frame", "append lost reading position or selection, or did not produce native rows");
    auto deep = popup->find_text("log", "match deep");
    check(deep && popup->select_text(*deep) && popup->scroll_to_text(*deep), "cannot reveal match inside long node");
    auto glyph_y = [&](const TextMatch& match) {
        POINT point{};
        SendMessageW(matched, EM_POSFROMCHAR, reinterpret_cast<WPARAM>(&point), match.start);
        return bounds(matched, host).top + point.y;
    };
    const auto after_reveal = glyph_y(*deep);
    check(after_reveal < grown.top + 88, "reveal stopped at the top of the long node instead of the matching line");
    check(!popup->clear_text_selection(*m) && popup->clear_text_selection(*deep) &&
          !popup->clear_text_selection(*deep), "selection did not honor match ownership");
    CHARRANGE manual{deep->start, deep->end};
    check(popup->select_text(*deep), "cannot restore native match for manual test");
    SendMessageW(matched, EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&manual));
    check(!popup->clear_text_selection(*deep), "manual reselection of identical range was erased");
    SendMessageW(matched, EM_GETSELTEXT, 0, reinterpret_cast<LPARAM>(text));
    check(std::wstring_view(text) == L"match deep", "manual native selection no longer present");
    check(popup->remove_child("log", "two") == MutationStatus::Applied && !popup->contains_node("log", second),
          "removed keyed node remain addressable");
    check(put("two", "different spelling") != second, "reinsert revived a stale mounted ID");
    std::optional<TextMatch> local;
    popup->set_local_handler([&](const LocalControlEvent& evt) {
        if (evt.target != "query" || evt.signal != LocalControlSignal::Changed) return;
        const auto text = popup->read_node_text(evt.target);
        if (!text) return;
        local = popup->find_text("log", *text);
        if (local) { popup->select_text(*local); popup->scroll_to_node(local->node); }
    });
    SendMessageW(query, WM_CHAR, L'g', 0);
    check(local && local->node == first, "local text intent did not compose with search and scroll");

    auto growing = std::make_shared<const Definition>(Definition::parse(R"({
      "id":"grow","title":"Private flex scroll","root":{"type":"column","id":"root","children":[
        {"type":"text","id":"title","label":"Cards","style":{"height":28}},
        {"type":"scrollList","id":"cards","style":{"grow":1,"basis":0},"scroll":{"followEnd":true},
         "templates":{"record":{"type":"column","id":"item","children":[
           {"type":"text","id":"caption","label":"Card","style":{"height":24}}]}}}]}})"));
    auto grow = mount_popup("grow", growing, [](std::string_view) {}, 410, 204);
    grow->show();
    for (int i = 0; i < 12; ++i)
        check(grow->put_child("cards", "record", std::to_string(i)) == MutationStatus::Applied,
              "insert in flex-sized viewport failed");
    const auto flex_host = FindWindowW(L"Domiro.NativePanel", L"Private flex scroll");
    const auto flex_bar = FindWindowExW(flex_host, nullptr, L"SCROLLBAR", nullptr);
    SCROLLINFO info{sizeof(info), SIF_RANGE | SIF_PAGE | SIF_POS, 0, 0, 0, 0, 0};
    check(flex_bar && GetScrollInfo(flex_bar, SB_CTL, &info) && info.nPos > 0 &&
          info.nPos == info.nMax - static_cast<int>(info.nPage) + 1,
          "auto-height flex viewport grew with content or did not follow tail");
}
}
int main() try {
    const auto name = L"Domiro.Scroll.Test." + std::to_wstring(GetCurrentProcessId());
    const auto desk = CreateDesktopW(name.c_str(), nullptr, nullptr, 0,
        DESKTOP_CREATEWINDOW | DESKTOP_CREATEMENU | DESKTOP_READOBJECTS | DESKTOP_WRITEOBJECTS, nullptr);
    check(desk != nullptr, "cannot create private desktop");
    std::exception_ptr failed;
    std::thread thread([&] { try { probe(desk); } catch (...) { failed = std::current_exception(); } });
    thread.join();
    CloseDesktop(desk);
    if (failed) std::rethrow_exception(failed);
    std::cout << "Native catalog/log scrolling, dynamic nodes, local selection and 96/144 DPI reading anchor verified\n";
    return 0;
} catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
