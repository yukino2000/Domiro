// SPDX-License-Identifier: MIT
#pragma once
#include "grabs.hpp"

namespace domiro::player {
// Rows are in scene.tri order; evaluation order is independent of geometry order.
class SceneHierarchy {
public:
    static constexpr std::size_t root=std::numeric_limits<std::size_t>::max();
    struct Node {std::string id; std::size_t parent,offset,count;};
    SceneHierarchy(const Json& manifest,std::size_t count){
        auto table=manifest.find("hierarchy");if(table==manifest.end())return;
        check(table->is_array()&&!table->empty()&&table->size()<=4096,"invalid scene hierarchy inventory");
        std::size_t end=0;
        for(const auto& row:*table){keys(row,{"id","parent","triangleOffset","triangleCount"});
            auto name=grip_detail::selector(row.at("id"));
            const auto offset=grip_detail::index(row.at("triangleOffset")),n=grip_detail::index(row.at("triangleCount"));
            check(offset==end&&n<=count-end,"invalid hierarchy triangle range");end+=n;
            check(slots_.emplace(name,nodes_.size()).second,"duplicate hierarchy instance");
            nodes_.push_back({std::move(name),root,offset,n});
        }
        check(end==count,"incomplete scene hierarchy");
        std::vector<std::vector<std::size_t>> children(nodes_.size());
        for(std::size_t i=0;i<nodes_.size();++i){const auto& parent=table->at(i).at("parent");
            if(parent.is_null()){order_.push_back(i);continue;}
            const auto found=slots_.find(grip_detail::selector(parent));
            check(found!=slots_.end()&&found->second!=i,"unknown or self hierarchy parent");
            nodes_[i].parent=found->second;children[found->second].push_back(i);
        }
        if(order_.size()==nodes_.size()){
            const bool tint=manifest.contains("presentation")&&std::any_of(manifest.at("presentation").at("bindings").begin(),
                manifest.at("presentation").at("bindings").end(),[](const auto& b){return b.at("op")=="material.tint";});
            const bool uniform=manifest.contains("materialUniformOverrides")||
                (manifest.contains("propertyClips")&&std::any_of(manifest.at("propertyClips").begin(),manifest.at("propertyClips").end(),
                    [](const auto& clip){const auto& tracks=clip.at("tracks");return std::any_of(tracks.begin(),tracks.end(),
                        [](const auto& track){const auto& t=track.at("target");return t.contains("instance")&&t.at("kind")=="material.uniform";});}));
            const bool scriptUniform=manifest.contains("scriptProperties")&&std::any_of(manifest.at("scriptProperties").begin(),manifest.at("scriptProperties").end(),
                [](const auto& grant){const auto& t=grant.at("target");return t.contains("instance")&&t.at("kind")=="material.uniform";});
            check(tint||uniform||scriptUniform,"flat hierarchy requires an instance material binding");
        }
        std::vector<unsigned> depth(nodes_.size(),1);
        for(std::size_t i=0;i<order_.size();++i){auto current=order_[i];
            for(auto child:children[current]){depth[child]=depth[current]+1;check(depth[child]<=128,"scene hierarchy depth exceeds 128");order_.push_back(child);}}
        check(order_.size()==nodes_.size(),"cyclic scene hierarchy");
    }
    const std::vector<Node>& nodes()const{return nodes_;}
    const std::vector<std::size_t>& order()const{return order_;}
    const Node* find(std::string_view id)const {
        const auto it=slots_.find(id);
        return it==slots_.end()?nullptr:&nodes_[it->second];
    }
    bool matchesRange(std::string_view id,std::size_t offset,std::size_t count)const{
        if(nodes_.empty())return true; // A flat release need not carry a second inventory.
        const auto found=slots_.find(id);
        return found!=slots_.end()&&nodes_[found->second].offset==offset&&nodes_[found->second].count==count;
    }
    bool isParent(std::string_view id)const{
        const auto it=slots_.find(id);if(it==slots_.end())return false;
        return std::any_of(nodes_.begin(),nodes_.end(),[&](const auto& n){return n.parent==it->second;});
    }
    template<class F> void forSubtree(std::string_view id,F&& f)const{
        if(nodes_.empty()){f(id);return;}
        const auto it=slots_.find(id);check(it!=slots_.end(),"unknown hierarchy motion writer");
        f(nodes_[it->second].id);
        for(auto index:order_)for(auto parent=nodes_[index].parent;parent!=root;parent=nodes_[parent].parent)
            if(parent==it->second){f(nodes_[index].id);break;}
    }
private:
    std::vector<Node> nodes_;
    std::vector<std::size_t> order_;
    std::map<std::string,std::size_t,std::less<>> slots_;
};
}
