// SPDX-License-Identifier: MIT
#include "popup.hpp"
#include <gtk/gtk.h>
#include <iostream>
#include <stdexcept>
#include <chrono>
#include <thread>

namespace {
using namespace domiro::panel;
void require(bool ok, const char* what) { if (!ok) throw std::runtime_error(what); }
GtkWidget* child_of_type(GtkWidget* widget, GType type) {
    if (g_type_is_a(G_OBJECT_TYPE(widget),type)) return widget;
    if (!GTK_IS_CONTAINER(widget)) return nullptr;
    auto* children=gtk_container_get_children(GTK_CONTAINER(widget));
    GtkWidget* found=nullptr;
    for (auto* it=children; it && !found; it=it->next) found=child_of_type(GTK_WIDGET(it->data),type);
    g_list_free(children); return found;
}
template<class F> void until(F condition,const char* msg) {
    const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(2);
    while(std::chrono::steady_clock::now()<end) {
        while(g_main_context_iteration(nullptr,FALSE)) {}
        if(condition()) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(4));
    }
    throw std::runtime_error(msg);
}
void run() {
    require(gtk_init_check(nullptr,nullptr),"GTK display required");
    const auto def=std::make_shared<const Definition>(Definition::parse(R"({"id":"demo","title":"Viewport test","root":{"type":"panel","id":"root","children":[{"type":"scrollList","id":"products","style":{"height":96,"shrink":0},"scroll":{"axis":"vertical","bar":"hidden"},"children":[{"type":"button","id":"first","label":"First","style":{"height":200,"shrink":0}}],"templates":{"product":{"type":"text","id":"caption","label":"😀猫","selectable":true,"style":{"height":42,"shrink":0}}}}]}})"));
    auto popup=mount_popup("sample",def,[](std::string_view){},320,160);
    popup->show();
    require(popup->put_child("products","product","sku-7")==MutationStatus::Applied,"product not mounted");
    const auto id=popup->child_node("products","sku-7","caption"); require(id.has_value(),"missing product caption");
    GtkWidget* sw=nullptr;
    auto* windows=gtk_window_list_toplevels();
    for(auto* it=windows; it && !sw; it=it->next) sw=child_of_type(GTK_WIDGET(it->data),GTK_TYPE_SCROLLED_WINDOW);
    g_list_free(windows); require(sw,"no native viewport");
    auto* viewport=GTK_SCROLLED_WINDOW(sw);
    GtkPolicyType x,y; gtk_scrolled_window_get_policy(viewport,&x,&y);
    require(x==GTK_POLICY_NEVER && y==GTK_POLICY_EXTERNAL,"hidden vertical scrolling policy");
    auto* adj=gtk_scrolled_window_get_vadjustment(viewport);
    until([&]{return gtk_adjustment_get_upper(adj)>200 && gtk_adjustment_get_page_size(adj)>0;},"viewport content did not overflow");
    auto match=popup->find_text("products","猫"); require(match && match->start==2 && match->end==3 && match->node==*id,"UTF-16 scoped match");
    require(popup->scroll_to_node(*id) && gtk_adjustment_get_value(adj)>0,"hidden scrollbar blocked reveal");
    require(popup->select_text(*match),"select failed");
    require(popup->apply({AppendNodeText{*id," abc"}})==MutationStatus::Applied,"append failed");
    auto* label=child_of_type(GTK_WIDGET(gtk_bin_get_child(GTK_BIN(sw))),GTK_TYPE_LABEL);
    // A push button also owns a GtkLabel; use the selectable product widget.
    auto* content=gtk_bin_get_child(GTK_BIN(sw)); auto* widgets=gtk_container_get_children(GTK_CONTAINER(content));
    for(auto* it=widgets;it;it=it->next) if(GTK_IS_LABEL(it->data) && gtk_label_get_selectable(GTK_LABEL(it->data))) label=GTK_WIDGET(it->data);
    g_list_free(widgets); require(label,"missing label");
    int a{},b{}; require(gtk_label_get_selection_bounds(GTK_LABEL(label),&a,&b) && a==1 && b==2,"append lost native selection");
    auto duplicate=popup->find_text("products","猫");
    require(duplicate && !popup->clear_text_selection(*duplicate),"a different find cleared selected text");
    require(popup->clear_text_selection(*match) && !gtk_label_get_selection_bounds(GTK_LABEL(label),&a,&b),"owned selection not cleared");
    require(popup->select_text(*duplicate),"cannot reselect result");
    gtk_label_select_region(GTK_LABEL(label),0,1);
    require(!popup->clear_text_selection(*duplicate) && gtk_label_get_selection_bounds(GTK_LABEL(label),&a,&b) && a==0 && b==1,"manual selection cleared");
    require(popup->remove_child("products","sku-7")==MutationStatus::Applied && !popup->find_text("products","猫"),"removed item found");
}
}
int main() { try { run(); return 0; } catch(const std::exception& e) { std::cerr<<e.what()<<'\n'; return 1; } }
