// SPDX-License-Identifier: MIT
#pragma once
#include <gtk/gtk.h>
#include <optional>
#include <string>

namespace osr {
// CefRunMessageLoop already dispatches GTK's default GLib context on the UI
// thread. Never start a nested loop here: the page can close while we wait.
class LoopbackPrompt {
 public:
  LoopbackPrompt() = default;
  LoopbackPrompt(const LoopbackPrompt&) = delete;
  LoopbackPrompt& operator=(const LoopbackPrompt&) = delete;
  ~LoopbackPrompt() { cancel(); }

  bool begin(const std::string& identity) {
    cancel();
    if (!gtk_init_check(nullptr, nullptr)) return false;
    const bool zh = g_str_has_prefix(g_get_language_names()[0], "zh");
    dialog_ = gtk_message_dialog_new(nullptr, GtkDialogFlags{}, GTK_MESSAGE_WARNING, GTK_BUTTONS_NONE,
        "%s", zh ? "允许此页面连接本机服务吗？" : "Allow this page to connect to services on this computer?");
    if (!dialog_) return false;
    gtk_window_set_title(GTK_WINDOW(dialog_), zh ? "Domiro — 本机访问权限" : "Domiro — Local access");
    gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(dialog_), "%s\n\n%s", identity.c_str(), zh ?
        "仅在本次页面打开期间有效，涵盖 localhost 的所有端口，不包括局域网其他设备。\n\n仅在信任此应用时选择“允许”。" :
        "This covers all localhost ports while this page is open, not other devices on your network.\n\n"
        "Choose Allow only if you trust this application.");
    auto* dialog = GTK_DIALOG(dialog_);
    auto* deny = gtk_dialog_add_button(dialog, zh ? "拒绝" : "Deny", GTK_RESPONSE_REJECT);
    gtk_dialog_add_button(dialog, zh ? "允许" : "Allow", GTK_RESPONSE_ACCEPT);
    gtk_dialog_set_default_response(dialog, GTK_RESPONSE_REJECT);
    gtk_widget_grab_focus(deny);
    g_signal_connect(dialog_, "destroy", G_CALLBACK(gtk_widget_destroyed), &dialog_);
    g_signal_connect(dialog_, "response", G_CALLBACK(onResponse), this);
    gtk_widget_show_all(dialog_);
    return true;
  }

  std::optional<bool> result() const {
    if (dialog_) return std::nullopt;
    return allowed_;
  }

  void cancel() {
    if (dialog_) gtk_widget_destroy(dialog_);
    allowed_ = false;
  }

 private:
  static void onResponse(GtkDialog* dialog, gint response, gpointer data) {
    static_cast<LoopbackPrompt*>(data)->allowed_ = response == GTK_RESPONSE_ACCEPT;
    gtk_widget_destroy(GTK_WIDGET(dialog));
  }

  GtkWidget* dialog_ = nullptr;
  bool allowed_ = false;
};
} // namespace osr
