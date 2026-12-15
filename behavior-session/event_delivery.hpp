// SPDX-License-Identifier: MIT
#pragma once
#include "../js-host/framework_event_types.hpp"
#include "../js-host/js_host.h"
#include "../runtime-host/vendor/json.hpp"
#include <algorithm>
#include <deque>
#include <iterator>
#include <map>
#include <utility>
#include <vector>

namespace domiro {
inline bool replaceableSurfaceInput(std::string_view type,std::string_view phase) noexcept {
    return (type=="input.pointer"&&(phase=="move"||phase=="drag")) ||
           (type=="input.key"&&phase=="repeat");
}

// Keep the latest sample per stream in a contiguous burst. At capacity,
// terminal input may shed samples but never unrelated or discrete events.
template<class Queue>
void compactSurfaceInputQueue(Queue& queue,std::string_view type,const nlohmann::json& data,
                              std::size_t needed,std::size_t limit) {
    if(!needed||(type!="input.pointer"&&type!="input.key"))return;
    const auto phase=data.find("phase");
    if(phase==data.end()||!phase->is_string())return;
    const auto& name=phase->template get_ref<const std::string&>();
    const auto sample=[](const auto& row){
        const auto p=row.data.find("phase");
        return p!=row.data.end()&&p->is_string()&&
               replaceableSurfaceInput(row.type,p->template get_ref<const std::string&>());
    };
    if(replaceableSurfaceInput(type,name)){
        const auto surface=data.find("surface");
        const char* detail=type=="input.key"?"key":"button";
        const auto component=data.find("component");
        const auto key=data.find(detail);
        if(surface==data.end()||key==data.end())return;
        auto first=queue.end();
        while(first!=queue.begin()&&sample(*std::prev(first)))--first;
        queue.erase(std::remove_if(first,queue.end(),[&](const auto& row){
            return row.type==type&&row.data.at("phase")==*phase&&row.data.contains("surface")&&
                   row.data.at("surface")==*surface&&row.data.contains(detail)&&row.data.at(detail)==*key&&
                   (component==data.end()?!row.data.contains("component"):
                    row.data.contains("component")&&row.data.at("component")==*component);
        }),queue.end());
    }else if((name=="up"||name=="cancel"||name=="leave")&&queue.size()+needed>limit){
        auto excess=queue.size()+needed-limit;
        if(static_cast<std::size_t>(std::count_if(queue.begin(),queue.end(),sample))<excess)return;
        queue.erase(std::remove_if(queue.begin(),queue.end(),[&](const auto& row){
            if(!excess||!sample(row))return false;
            --excess;
            return true;
        }),queue.end());
    }
}

// Callers own the thread/mutex. Tokens are captured at admission, never looked
// up again by name: an event pending at unmount cannot reach a later mount.
template<class Occurrence> struct EventDelivery {
    using Json = nlohmann::json;
    using Targets = std::vector<std::string>;
    std::map<std::string, Targets, std::less<>> publicRoutes;
    std::map<behavior::FrameworkEventKey, Targets, std::less<>> localRoutes, frameworkRoutes;
    struct Item { Occurrence token; std::string type; Json data; };
    std::deque<Item> pending, connection;

    template<class Resolve>
    bool offer(const Targets& targets, std::string_view type, const Json& data, Resolve resolve) {
        if (type == "connection.changed") {
            std::deque<Item> latest;
            for (const auto& id : targets) if (auto token = resolve(id))
                latest.push_back({*token, std::string(type), data});
            connection.swap(latest);
            return !connection.empty();
        }
        const auto group = behavior::frameworkEvent(type);
        const bool inbound = group == behavior::FrameworkEvent::message || group == behavior::FrameworkEvent::webMessage;
        const std::size_t limit = group != behavior::FrameworkEvent::none && !inbound ? 256u : DOMIRO_JS_MESSAGE_LIMIT;
        if(group==behavior::FrameworkEvent::inputPointer||group==behavior::FrameworkEvent::inputKey){
            const auto needed=std::count_if(targets.begin(),targets.end(),[&](const auto& id){return bool(resolve(id));});
            compactSurfaceInputQueue(pending,type,data,static_cast<std::size_t>(needed),limit);
            if(pending.size()+static_cast<std::size_t>(needed)>limit)return false;
        }
        const auto prior = pending.size();
        try {
            for (const auto& id : targets) if (auto token = resolve(id)) {
                if (pending.size() >= limit) {
                    // Inbound messages are admitted atomically for this runtime.
                    if (inbound)
                        while (pending.size() > prior) pending.pop_back();
                    break;
                }
                pending.push_back({*token, std::string(type), data});
            }
        } catch (...) {
            while (pending.size() > prior) pending.pop_back();
            throw;
        }
        return pending.size() != prior;
    }

    template<class Owner>
    void pump(Owner& owner, std::size_t capacity) {
        std::size_t count = 0;
        const auto drain = [&](auto& queue, std::size_t limit) {
            while (!queue.empty() && count < limit) {
                const auto& row = queue.front();
                count += owner.enqueue(row.token, row.type, row.data);
                queue.pop_front();
            }
        };
        drain(pending, connection.empty() ? capacity : capacity - 1);
        drain(connection, capacity);
    }
};
}
