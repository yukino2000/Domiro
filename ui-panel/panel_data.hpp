// SPDX-License-Identifier: MIT
#pragma once
#include "panel.hpp"
#include <map>
#include <type_traits>

namespace domiro::panel {
inline constexpr std::size_t text_bytes_per_node = 64 * 1024, text_bytes_per_panel = 1024 * 1024;
inline bool valid_utf8_display(std::string_view text, bool multiline) {
    for (std::size_t i = 0; i < text.size();) {
        auto c = static_cast<unsigned char>(text[i++]);
        if (c < 0x80) {
            if (c < 0x20 && c != '\t' && !(multiline && (c == '\r' || c == '\n'))) return false;
            if (multiline && c == 0x7f) return false;
            continue;
        }
        unsigned count, value, min;
        if (c >= 0xc2 && c <= 0xdf) { count = 1; value = c & 31; min = 0x80; }
        else if (c >= 0xe0 && c <= 0xef) { count = 2; value = c & 15; min = 0x800; }
        else if (c >= 0xf0 && c <= 0xf4) { count = 3; value = c & 7; min = 0x10000; }
        else return false;
        if (count > text.size() - i) return false;
        while (count--) {
            c = static_cast<unsigned char>(text[i++]);
            if ((c & 0xc0) != 0x80) return false;
            value = (value << 6) | (c & 63);
        }
        if (value < min || value > 0x10ffff || (value >= 0xd800 && value <= 0xdfff)) return false;
        if (multiline && value >= 0x80 && value <= 0x9f) return false;
    }
    return true;
}
inline bool valid_display(std::string_view text) {
    return text.size() <= 1024 && valid_utf8_display(text, false);
}
inline bool valid_selectable_text(std::string_view text) {
    return text.size() <= text_bytes_per_node && valid_utf8_display(text, true);
}
inline bool valid_key(std::string_view key) {
    return !key.empty() && key.size() <= 128 && key.find('\t') == std::string_view::npos && valid_display(key);
}

class Data {
public:
    explicit Data(const Definition& def) : def_(def) {
        for (std::size_t i = 0; i < def.nodes.size(); ++i) add_node(i);
    }
    void add_node(std::size_t i) {
        if (content_.size() <= i) content_.resize(i + 1);
        const auto& node = def_.nodes[i];
        ids_.emplace(node.id, i);
        if (node.selectable) {
            content_[i] = node.label;
            bytes_ += node.label.size();
        }
    }
    void forget_node(std::size_t i) {
        ids_.erase(def_.nodes[i].id);
        bytes_ -= content_[i].size();
        content_[i].clear();
    }
    std::size_t text_bytes() const { return bytes_; }
    const std::string& content(std::size_t i) const { return content_[i]; }
    MutationStatus set_text_status(std::size_t i, std::string_view value) const {
        return set_text_status(i, value, bytes_, content_[i].size());
    }

    template<class Replace, class PresenceUpdate, class Append = std::nullptr_t>
    MutationStatus apply(const std::vector<Mutation>& batch, Replace replace, PresenceUpdate update_presence,
                         Append append = nullptr) {
        using S = MutationStatus;
        if (batch.size() > 64) return S::Limit;
        struct TextChange { bool replace = false; std::string value; };
        std::map<std::size_t, TextChange> changes;
        std::map<std::size_t, std::string_view> captions;
        std::map<std::size_t, Presence> presence;
        auto bytes = bytes_;
        for (const auto& op : batch) {
            const auto status = std::visit([&](const auto& entry) -> S {
                using T = std::decay_t<decltype(entry)>;
                if (entry.target.empty() || entry.target.size() > 512 || !valid_display(entry.target)) return S::Invalid;
                const auto found = ids_.find(entry.target);
                if (found == ids_.end()) return S::UnknownTarget;
                const auto i = found->second;
                const auto& node = def_.nodes[i];
                if constexpr (std::is_same_v<T, SetPresence>) {
                    if (!can_set_presence(node)) return S::WrongKind;
                    switch (entry.state) {
                    case Presence::Visible: case Presence::Hidden: case Presence::Collapsed: case Presence::Unmounted:
                        presence[i] = entry.state;
                        return S::Applied;
                    default: return S::Invalid;
                    }
                } else {
                    if (node.kind != Kind::Text) return S::WrongKind;
                    if (!node.selectable) {
                        if constexpr (std::is_same_v<T, AppendNodeText>) return S::WrongKind;
                        const auto status = set_text_status(i, entry.text, bytes, 0);
                        if (status != S::Applied) return status;
                        captions[i] = entry.text;
                        return S::Applied;
                    }
                    if constexpr (!std::is_same_v<T, SetText>) {
                        if (entry.text.size() > text_bytes_per_node) return S::Limit;
                        if (!valid_selectable_text(entry.text)) return S::Invalid;
                    }
                    auto& change = changes[i];
                    const auto prior = change.value.size() + (change.replace ? 0 : content_[i].size());
                    if constexpr (std::is_same_v<T, SetText>) {
                        const auto status = set_text_status(i, entry.text, bytes, prior);
                        if (status != S::Applied) return status;
                        bytes = bytes - prior + entry.text.size();
                        change = {true, entry.text};
                    } else {
                        if (prior + entry.text.size() > text_bytes_per_node) return S::Limit;
                        bytes += entry.text.size();
                        change.value += entry.text;
                    }
                    return bytes <= text_bytes_per_panel ? S::Applied : S::Limit;
                }
            }, op);
            if (status != S::Applied) return status;
        }
        for (const auto& [i, value] : captions) replace(i, value);
        for (auto& [i, change] : changes) {
            if (change.replace) {
                replace(i, change.value);
                content_[i] = std::move(change.value);
            } else if (!change.value.empty()) {
                if constexpr (!std::is_same_v<Append, std::nullptr_t>) {
                    append(i, std::string_view(content_[i]), std::string_view(change.value));
                    content_[i] += change.value;
                } else {
                    content_[i] += change.value;
                    replace(i, content_[i]);
                }
            }
        }
        bytes_ = bytes;
        if (!presence.empty()) update_presence(presence);
        return S::Applied;
    }
private:
    MutationStatus set_text_status(std::size_t i, std::string_view value, std::size_t total, std::size_t prior) const {
        using S = MutationStatus;
        const auto& node = def_.nodes[i];
        if (node.kind != Kind::Text) return S::WrongKind;
        if (!node.selectable) return valid_display(value) ? S::Applied : S::Invalid;
        if (value.size() > text_bytes_per_node) return S::Limit;
        if (!valid_selectable_text(value)) return S::Invalid;
        return total - prior + value.size() <= text_bytes_per_panel ? S::Applied : S::Limit;
    }

    const Definition& def_;
    std::map<std::string, std::size_t, std::less<>> ids_;
    std::vector<std::string> content_;
    std::size_t bytes_ = 0;
};
} // namespace domiro::panel
