// SPDX-License-Identifier: MIT
#pragma once
#include "panel_data.hpp"

namespace domiro::panel {

class ChildInstances {
public:
    struct Instance {
        std::string type;
        std::size_t first, count;
    };

    template<class Mount>
    MutationStatus put(Definition& def, Layout& layout, Data& data, std::size_t parent,
                       std::string_view type, std::string_view key, Mount mount) {
        using S = MutationStatus;
        if (!valid_key(key) || !valid_key(type)) return S::Invalid;
        if (parent == none) return S::UnknownTarget;
        if (!def.nodes[parent].scroll) return S::WrongKind;
        const auto it = def.nodes[parent].templates.find(type);
        if (it == def.nodes[parent].templates.end()) return S::UnknownKey;
        const auto identity = std::make_pair(parent, std::string(key));
        const auto existing = children_.find(identity);
        if (existing != children_.end()) return existing->second.type == type ? S::Applied : S::Invalid;
        const auto shape = it->second;
        const auto count = shape->nodes.size();
        auto bytes = data.text_bytes();
        for (const auto& node : shape->nodes) if (node.selectable) bytes += node.label.size();
        if (bytes > text_bytes_per_panel) return S::Limit;
        if (next_ == UINT64_MAX) return S::Limit;

        // Reuse a sufficiently large contiguous free range after its parent.
        // IDs are never reused; stale event/node handles cannot target a reinserted child.
        auto first = def.nodes.size();
        for (auto f = free_.upper_bound(parent); f != free_.end(); ++f) {
            if (f->second < count) continue;
            first = f->first;
            const auto tail = f->second - count;
            free_.erase(f);
            if (tail) free_.emplace(first + count, tail);
            break;
        }
        if (first + count > 1024) return S::Limit;
        if (first + count > def.nodes.size()) def.nodes.resize(first + count);
        const auto prefix = "#node-" + std::to_string(++next_) + "/";
        for (std::size_t n = 0; n < count; ++n) {
            auto node = shape->nodes[n];
            node.id = prefix + node.id;
            node.parent = n == 0 ? parent : first + node.parent;
            const auto index = first + n;
            def.nodes[index] = std::move(node);
            layout.append_node(index);
            data.add_node(index);
            mount(index);
        }
        children_.emplace(identity, Instance{std::string(type), first, count});
        return S::Applied;
    }

    template<class Unmount>
    MutationStatus remove(Definition& def, Layout& layout, Data& data, std::size_t parent,
                          std::string_view key, Unmount unmount) {
        using S = MutationStatus;
        if (!valid_key(key)) return S::Invalid;
        if (parent == none) return S::UnknownTarget;
        if (!def.nodes[parent].scroll) return S::WrongKind;
        const auto it = children_.find({parent, std::string(key)});
        if (it == children_.end()) return S::UnknownKey;
        auto [type, first, count] = it->second;
        for (auto i = first + count; i-- > first;) {
            unmount(i);
            data.forget_node(i);
        }
        layout.remove_nodes(first, count);
        for (std::size_t i = first; i < first + count; ++i) {
            def.nodes[i] = Node{};
            def.nodes[i].parent = parent;
        }
        children_.erase(it);
        auto after = free_.lower_bound(first);
        if (after != free_.end() && first + count == after->first) {
            count += after->second;
            free_.erase(after);
        }
        auto before = free_.lower_bound(first);
        if (before != free_.begin()) {
            --before;
            if (before->first + before->second == first) {
                first = before->first;
                count += before->second;
                free_.erase(before);
            }
        }
        free_.emplace(first, count);
        return S::Applied;
    }

    std::optional<std::string> node(const Definition& def, std::size_t parent, std::string_view key,
                                    std::string_view local) const {
        if (!valid_key(key) || !valid_key(local)) return {};
        const auto it = children_.find({parent, std::string(key)});
        if (it == children_.end()) return {};
        const auto first = it->second.first;
        for (auto i = first; i < first + it->second.count; ++i) {
            const auto& id = def.nodes[i].id;
            if (std::string_view(id).substr(id.find('/') + 1) == local) return id;
        }
        return {};
    }

private:
    std::map<std::pair<std::size_t, std::string>, Instance> children_;
    std::map<std::size_t, std::size_t> free_;
    std::uint64_t next_ = 0;
};
} // namespace domiro::panel
