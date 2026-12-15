// SPDX-License-Identifier: MIT
#pragma once
#include "pose_assets.hpp"
#include "grabs.hpp"
#include "render.hpp"
#include "packed_geometry.hpp"
#include "scene.hpp"
#include "pose_controls.hpp"
#include "attachment.hpp"
#include <cmath>
#include <limits>
#include <mutex>
#include <string_view>

namespace domiro::player {
inline std::string asset_text(const std::filesystem::path& root,const std::string& name,const std::string& prefix){
    check(name.size()==prefix.size()+64+5&&name.compare(0,prefix.size(),prefix)==0&&name.compare(name.size()-5,5,".json")==0&&name.substr(prefix.size(),64).find_first_not_of("0123456789abcdef")==std::string::npos,"invalid asset object name");
    auto path=root/name;check(std::filesystem::is_regular_file(std::filesystem::symlink_status(path))&&std::filesystem::canonical(path).parent_path()==root,"expected confined regular asset");const auto size=std::filesystem::file_size(path);check(size>0&&size<=64*1024*1024,"asset outside size budget");std::string data(size,'\0');std::ifstream f(path,std::ios::binary);check(static_cast<bool>(f.read(data.data(),static_cast<std::streamsize>(size))),"failed to read asset");return data;
}
struct ClipProgress {
    double seconds, duration, rate;
    bool paused, loop;
};

class PlaybackScene {
    using Asset=std::shared_ptr<const animation::PoseAsset>;
    struct LifecycleSlot {
        grip_detail::TriangleRange span;
        std::vector<Triangle> initial;
        bool mounted = true;
        Clock::time_point resumed{};
    };
    struct ClipClock {
        Clock::time_point anchor{};
        double elapsed = 0, rate = 1;
        bool paused = false, loop = false, seek_end = false;

        double time(Clock::time_point now) const noexcept {
            if (paused || now <= anchor) return elapsed;
            return elapsed + rate * std::chrono::duration<double>(now-anchor).count();
        }
        void rebase(Clock::time_point now) noexcept { elapsed = time(now); anchor = now; }
    };
    struct ClipSnapshot {
        ClipClock clock;
        std::string_view name; // Borrows a clip name from a prepared asset.
        double duration;
    };
    struct ClipTransport {
        ClipClock clock;
        std::string_view name;
        std::optional<double> duration; // Engaged only for aligned clips.
        std::size_t remaining = 0;
        double frame_time = 0;
        std::optional<ClipSnapshot> snapshot; // Access only under clip_snapshot_mutex_.
    };
    struct Occurrence {
        std::string id,mesh;Asset asset;animation::PoseInstance pose;std::array<double,12> transform;size_t offset;
        ClipTransport* transport;
        const animation::PoseClipInfo* clip = nullptr;
        std::optional<double> sampled_time{};
        std::vector<Vec3> world;
        // An exact Dynamics writer owns the displayed local joints; followers
        // keep their own skeleton identity, skin weights, binds and morphs.
        const Occurrence* pose_writer = nullptr;
        std::optional<animation::SkeletonInstance> follower_pose{};
        bool sampled_this_frame = false;
        bool was_composed = false;
        LifecycleSlot* lifecycle = nullptr;
        bool has_shader_inputs = false;
    };
    struct Attachment {
        std::string target;
        const Occurrence* source;
        std::size_t joint;
        attachment_detail::Geometry geometry;
    };
    std::vector<Triangle> triangles_;
    std::vector<Occurrence> objects_;
    std::uint64_t poseRevision_ = 0;
    std::uint64_t staticRevision_ = 0;
    std::map<std::string,ClipTransport,std::less<>> transports_;
    mutable std::mutex clip_snapshot_mutex_;
    std::vector<animation::Mat4> follower_palette_;
    std::vector<animation::Vec3> follower_positions_;
    mutable std::vector<animation::Mat4> display_position_palette_;
    mutable std::vector<animation::Vec3> display_skin_positions_;
    struct ModelFrame {
        std::array<double,12> bind, base;
    };
    std::vector<ModelFrame> shader_frames_;
    std::vector<ParticleModelAffine> collision_bases_;
    mutable std::vector<animation::Mat4> display_normal_palette_;
    mutable std::vector<animation::Vec3> display_skin_normals_;
    mutable std::vector<Vec3> display_world_normals_;
    std::vector<Attachment> attachments_;
    std::vector<Triangle> attachment_pending_;
    std::map<std::string, LifecycleSlot, std::less<>> lifecycle_;
    std::size_t inactive_ = 0;
    std::vector<Triangle> masked_pick_;
    // Destroy the adapter before its borrowed poses and triangle vector.
    std::unique_ptr<SceneDynamics> grabs_;
    bool passiveOnly_ = false;
    Clock::time_point last_=Clock::now(),last_grip_=last_;
    bool grip_dirty_=false;
    static const animation::PoseClipInfo* findClip(const Occurrence& o, std::string_view clip) {
        const auto& clips = o.asset->clips();
        const auto it = std::find_if(clips.begin(),clips.end(),[&](const auto& c){ return c.name == clip; });
        return it == clips.end() ? nullptr : &*it;
    }
    const ClipTransport* activeTransport(std::string_view instance, std::string_view clip) const {
        const auto it = transports_.find(instance);
        return it != transports_.end() && it->second.remaining && it->second.name == clip
            ? &it->second : nullptr;
    }
    ClipTransport* editTransport(std::string_view instance, std::string_view clip, Clock::time_point now) {
        const auto* state = activeTransport(instance,clip);
        if (!state || now < last_ || now < state->clock.anchor || !state->duration) return nullptr;
        return &transports_.find(instance)->second;
    }
    void publishClipSnapshot(ClipTransport& transport) {
        const std::lock_guard<std::mutex> lock(clip_snapshot_mutex_);
        if (transport.duration)
            transport.snapshot = ClipSnapshot{transport.clock,transport.name,*transport.duration};
        else
            transport.snapshot.reset();
    }
    void finishClipMesh(Occurrence& o) {
        if (!o.clip) return;
        o.clip = nullptr;
        o.sampled_time.reset();
        auto& transport = *o.transport;
        if (--transport.remaining == 0) {
            if (transport.duration) {
                transport.duration.reset();
                publishClipSnapshot(transport);
            }
            transport.clock = {};
            transport.name = {};
        }
    }
    const Occurrence* occurrence(std::string_view instance, std::string_view mesh) const {
        const auto found = std::find_if(objects_.begin(), objects_.end(), [&](const Occurrence& o) {
            return o.id == instance && o.mesh == mesh;
        });
        return found == objects_.end() ? nullptr : &*found;
    }
    const animation::SkeletonInstance* physicsPose(const Occurrence& o) const {
        if (!grabs_) return nullptr;
        const auto& writer = o.pose_writer ? *o.pose_writer : o;
        return grabs_->interaction.displayedPose(writer.id, writer.pose);
    }
    animation::Mat4 worldFromJoint(const Occurrence& source, std::size_t joint,
                                  const animation::SkeletonInstance& sampled) const {
        const auto* displayed = physicsPose(source);
        const auto& pose = displayed ? *displayed : sampled;
        return attachment_detail::affine(source.transform) * source.asset->modelFromRig() * pose.jointGlobals()[joint];
    }
    bool updateAttachments() {
        bool dirty = false;
        for (auto& a : attachments_) {
            const auto joint = worldFromJoint(*a.source, a.joint, a.source->pose.sampledSkeleton());
            if (const auto world = a.geometry.stage(joint, attachment_pending_)) {
                a.geometry.publish(*world, attachment_pending_, triangles_);
                dirty = true;
            }
        }
        return dirty;
    }
    void loadAttachments(const Json& rows, const Json& manifest) {
        check(rows.is_array() && !rows.empty() && rows.size() <= 64, "invalid attachment inventory");
        // The packer owns static mesh-to-slot provenance; native owns writer
        // exclusivity and disallows aliases into any dynamic triangle range.
        std::map<std::size_t,std::size_t> occupied;
        auto reserve = [&](grip_detail::TriangleRange r) {
            if (!r.count) return;
            const auto next = occupied.lower_bound(r.offset);
            check((next == occupied.end() || r.offset+r.count <= next->first) &&
                  (next == occupied.begin() || std::prev(next)->second <= r.offset),
                  "attachment overlaps another triangle writer");
            occupied.emplace(r.offset, r.offset+r.count);
        };
        for (const auto& o : objects_) reserve({o.offset,o.asset->triangles().size()});
        std::set<std::string> static_targets;
        if (grabs_ && manifest.contains("interaction")) {
            for (const auto r : grabs_->static_spans) reserve(r);
            const auto& interaction = manifest.at("interaction");
            if (const auto grabs = interaction.find("grabs"); grabs != interaction.end()) {
                for (const auto& row : *grabs) if (row.at("mode") == "static")
                    static_targets.insert(row.at("instance").get<std::string>());
            }
        }
        auto selector = [](const Json& value) {
            auto name = grip_detail::selector(value);
            check(std::none_of(name.begin(), name.end(), [](unsigned char c) { return c < 32 || c == 127; }),
                  "attachment selector contains control characters");
            return name;
        };
        std::set<std::pair<std::string,std::string>> used;
        for (const auto& row : rows) {
            keys(row, {"instance","mesh","ranges","source","jointFromModel","modelFromWorld"});
            const auto target = selector(row.at("instance")), mesh = selector(row.at("mesh"));
            check(used.emplace(target,mesh).second, "duplicate attachment target mesh");
            check(!occurrence(target,mesh), "attachment target mesh is deformed");
            check(static_targets.find(target) == static_targets.end(), "attachment target has a static grab writer");
            const auto& source = row.at("source");
            keys(source, {"instance","mesh","joint"});
            const auto id = selector(source.at("instance"));
            check(id != target, "attachment source and target must be different instances");
            const auto* o = occurrence(id,selector(source.at("mesh")));
            check(o != nullptr, "unknown attachment source mesh occurrence");
            const auto joint = o->asset->jointIndex(selector(source.at("joint")));
            check(joint.has_value(), "unknown attachment source joint");
            auto ranges = grip_detail::ranges(row.at("ranges"),triangles_.size());
            for (const auto r : ranges) reserve(r);
            attachments_.push_back({target,o,*joint,attachment_detail::Geometry(
                std::move(ranges),attachment_detail::readAffine(row.at("jointFromModel")),
                attachment_detail::readAffine(row.at("modelFromWorld")),triangles_)});
        }
        updateAttachments();
    }
    static Vec3 toWorld(const std::array<double, 12>& m, animation::Vec3 p) {
        const auto coordinate = [&](std::size_t row) {
            const double v = m[row]*p.x + m[row+1]*p.y + m[row+2]*p.z + m[row+3];
            check(std::abs(v) <= std::numeric_limits<float>::max(), "deformed position outside render range");
            return static_cast<float>(v);
        };
        return {coordinate(0), coordinate(4), coordinate(8)};
    }
    static void worldPositions(const Occurrence& o, const std::vector<animation::Vec3>& positions,
                               std::vector<Vec3>& world) {
        world.resize(positions.size());
        for (std::size_t i = 0; i < positions.size(); ++i) world[i] = toWorld(o.transform, positions[i]);
    }
    void publishTriangles(const Occurrence& o) noexcept {
        ++poseRevision_;
        const auto& indices = o.asset->triangles();
        for (std::size_t t = 0; t < indices.size(); ++t)
            for (std::size_t j = 0; j < 3; ++j) triangles_[o.offset+t][j] = o.world[indices[t][j]];
    }
    void apply(Occurrence& o) {
        worldPositions(o, o.pose.positions(), o.world);
        publishTriangles(o);
    }
    void evaluateDisplayed(Occurrence& o, const animation::PoseInstance& skin,
                           const animation::SkeletonInstance& displayed, std::vector<Vec3>& world) {
        const auto* pose = &displayed;
        if (o.follower_pose) {
            o.follower_pose->setLocalPose(displayed.localPose());
            pose = &*o.follower_pose;
        }
        skin.evaluatePose(*pose, follower_palette_, follower_positions_);
        worldPositions(o, follower_positions_, world);
    }
    void linkPoseWriters() {
        for (const auto& [id, mesh] : grabs_->pose_writers) {
            const auto* writer = occurrence(id, mesh);
            check(writer != nullptr, "missing interaction pose writer");
            for (auto& o : objects_) {
                if (o.id != id || o.transform != writer->transform || !o.asset->sharesRigSpace(*writer->asset)) continue;
                check(o.pose_writer == nullptr, "competing pose writers for one compatible rig");
                o.pose_writer = writer;
                if (&o != writer) {
                    o.follower_pose.emplace(o.asset->skeleton());
                    if (const auto* displayed = physicsPose(o)) {
                        o.was_composed = true;
                        evaluateDisplayed(o, o.pose, *displayed, o.world);
                        publishTriangles(o);
                    }
                }
            }
        }
    }
    static void mask(grip_detail::TriangleRange span, std::vector<Triangle>& triangles) noexcept {
        std::fill_n(triangles.begin()+span.offset, span.count, Triangle{});
    }
    void loadLifecycle(const Json& rows, const Json& manifest) {
        check(rows.is_array() && !rows.empty() && rows.size() <= 64, "invalid lifecycle model inventory");
        std::map<std::size_t,std::size_t> occupied;
        for (const auto& row : rows) {
            keys(row, {"id","triangleOffset","triangleCount"});
            const auto name = id(row.at("id"));
            const auto offset = grip_detail::index(row.at("triangleOffset"));
            const auto count = grip_detail::index(row.at("triangleCount"));
            check(count && offset <= triangles_.size() && count <= triangles_.size()-offset,
                  "lifecycle model range outside scene");
            const auto next = occupied.lower_bound(offset);
            check((next == occupied.end() || offset+count <= next->first) &&
                  (next == occupied.begin() || std::prev(next)->second <= offset),
                  "overlapping lifecycle model ranges");
            occupied.emplace(offset, offset+count);
            check(lifecycle_.try_emplace(name,LifecycleSlot{{offset,count},{}}).second, "duplicate lifecycle model");
        }
        auto verifySpan = [&](std::string_view owner, grip_detail::TriangleRange span) {
            if (!span.count) return;
            if (const auto named = lifecycle_.find(owner); named != lifecycle_.end()) {
                const auto r = named->second.span;
                check(r.offset <= span.offset && span.offset+span.count <= r.offset+r.count,
                      "lifecycle model range does not contain its writer span");
            }
            auto i = occupied.lower_bound(span.offset);
            if (i != occupied.begin() && std::prev(i)->second > span.offset) --i;
            if (i != occupied.end() && i->first < span.offset+span.count) {
                const auto named = lifecycle_.find(owner);
                check(named != lifecycle_.end() && named->second.span.offset == i->first,
                      "lifecycle model range overlaps another occurrence");
            }
        };
        for (auto& o : objects_) {
            verifySpan(o.id,{o.offset,o.asset->triangles().size()});
            if (const auto found = lifecycle_.find(o.id); found != lifecycle_.end()) o.lifecycle = &found->second;
        }
        if (grabs_) for (const auto& [name, spans] : grabs_->static_occurrences)
            for (const auto span : spans) verifySpan(name,span);
        if (const auto models = manifest.find("behaviorModels"); models != manifest.end()) {
            for (const auto& row : *models) {
                const auto name = row.at("id").get<std::string>();
                const auto offset = grip_detail::index(row.at("triangleOffset"));
                const auto count = grip_detail::index(row.at("triangleCount"));
                check(offset <= triangles_.size() && count <= triangles_.size()-offset,
                      "compiled model range outside scene");
                verifySpan(name,{offset,count});
                if (const auto found = lifecycle_.find(name); found != lifecycle_.end()) {
                    const auto r = found->second.span;
                    check(offset == r.offset && count == r.count, "lifecycle range differs from compiled model range");
                }
            }
        }
        if (const auto attachments = manifest.find("attachments"); attachments != manifest.end())
            for (const auto& row : *attachments) {
                check(!hasLifecycleSlot(row.at("instance").get<std::string>()) &&
                      !hasLifecycleSlot(row.at("source").at("instance").get<std::string>()),
                      "lifecycle conflicts with attachment source or target");
                for (const auto r : grip_detail::ranges(row.at("ranges"),triangles_.size())) verifySpan({},r);
            }
        for (auto& pair : lifecycle_) {
            auto& slot = pair.second;
            const auto begin = triangles_.begin()+slot.span.offset;
            slot.initial.assign(begin,begin+slot.span.count);
        }
    }
    friend void validate_pose_control(const PlaybackScene&, const PoseControlCommand&);
public:
    PlaybackScene(const std::filesystem::path& root,const Json& m):PlaybackScene(root,m,packed::load(root/"scene.tri")) {}
    PlaybackScene(const std::filesystem::path& root,const Json& m,const std::shared_ptr<const packed::Geometry>& geometry)
        :triangles_(geometry ? packed::expand(*geometry) : read_triangles(root/"scene.tri")){
        std::size_t animated=0;
        if(const auto found=m.find("deformation");found!=m.end()){
            const auto& rows=*found;
            check(rows.is_array()&&rows.size()<=8192,"invalid pose inventory");
            std::map<std::string,Asset> cache;
            std::map<std::string,std::uint32_t> bound;
            std::set<std::pair<std::string,std::string>> used;
            std::map<size_t,size_t> ranges;
            objects_.reserve(rows.size());
            for(const auto& row:rows){
                const auto name=row.at("resource").get<std::string>();
                auto& asset=cache[name];
                if(geometry){
                    const auto offset=grip_detail::index(row.at("triangleOffset"));
                    const auto& draws=geometry->occurrences;
                    auto occurrence=std::lower_bound(draws.begin(),draws.end(),offset,
                        [](const auto& draw,std::size_t start){return draw.first<start;});
                    check(occurrence!=draws.end() && occurrence->first==offset && occurrence->animated &&
                          occurrence->transform==row.at("transform").get<std::array<double,12>>(),"invalid indexed pose occurrence");
                    const auto index=occurrence->mesh;
                    ++animated;
                    if(!asset){
                        const auto bytes=asset_text(root,name,"pose-");
                        check(behavior::sha256(bytes.data(),bytes.size())==name.substr(5,64),"indexed pose SHA-256 mismatch");
                        asset=animation::preparePoseAsset(bytes,geometry->meshes[index],geometry->digest,index);
                        bound.emplace(name,index);
                    }else check(bound.at(name)==index,"pose reused with different geometry");
                }else if(!asset)asset=animation::preparePoseAsset(asset_text(root,name,"pose-"));
                const auto instance=row.at("instance").get<std::string>(),mesh=row.at("mesh").get<std::string>();
                check(used.emplace(instance,mesh).second,"duplicate deformed occurrence");
                const auto off=grip_detail::index(row.at("triangleOffset")),count=grip_detail::index(row.at("triangleCount"));
                check(count==asset->triangles().size()&&off<=triangles_.size()&&count<=triangles_.size()-off,"invalid pose triangle range");
                if(count){
                    const auto next=ranges.lower_bound(off);
                    check((next==ranges.end()||off+count<=next->first)&&(next==ranges.begin()||std::prev(next)->second<=off),"overlapping pose ranges");
                    ranges.emplace(off,off+count);
                }
                const auto& tr=row.at("transform");
                check(tr.is_array()&&tr.size()==12,"invalid occurrence transform");
                const auto mat=tr.get<std::array<double,12>>();
                for(auto v:mat)check(std::isfinite(v),"nonfinite occurrence transform");
                auto& transport = transports_.try_emplace(instance).first->second;
                objects_.push_back({instance,mesh,asset,animation::PoseInstance(asset),mat,off,&transport,nullptr,{},{}});
                apply(objects_.back());
            }
        }
        if(geometry) check(animated==static_cast<std::size_t>(std::count_if(geometry->occurrences.begin(),geometry->occurrences.end(),
            [](const auto& occurrence){return occurrence.animated;})),"missing indexed pose");
        if(m.contains("interaction")||m.contains("jointChains")){
            std::vector<GripOccurrence> occurrences;
            occurrences.reserve(objects_.size());
            for(auto& o:objects_)occurrences.push_back({o.id,o.mesh,o.asset,o.pose,o.transform,{o.offset,o.asset->triangles().size()}});
            grabs_=std::make_unique<SceneDynamics>(m,triangles_,occurrences);
            passiveOnly_ = !m.contains("interaction");
            linkPoseWriters();
        }
        if (const auto rows = m.find("attachments"); rows != m.end()) loadAttachments(*rows, m);
        if (const auto rows = m.find("lifecycleModels"); rows != m.end()) loadLifecycle(*rows,m);
        last_=last_grip_=Clock::now();
    }
    PlaybackScene(const PlaybackScene&)=delete;
    PlaybackScene& operator=(const PlaybackScene&)=delete;

    // UI thread only. Slots preserve triangle indices and borrowed PoseInstance
    // addresses. An undeclared ID cannot be mounted/unmounted here.
    bool hasLifecycleSlot(std::string_view id) const noexcept { return lifecycle_.find(id) != lifecycle_.end(); }
    bool mounted(std::string_view id) const noexcept {
        const auto found = lifecycle_.find(id);
        return found == lifecycle_.end() || found->second.mounted;
    }
    std::optional<std::string_view> capturedInstance() const noexcept {
        if (grabs_) if (const auto captured = grabs_->interaction.capture()) return captured->instance;
        return std::nullopt;
    }
    bool deactivate(std::string_view id) {
        const auto found = lifecycle_.find(id);
        if (found == lifecycle_.end() || !found->second.mounted) return false;
        if (grabs_) grabs_->interaction.retire(id);
        stopClip(id);
        found->second.mounted = false;
        ++inactive_;
        mask(found->second.span,triangles_);
        grip_dirty_ = true;
        return true;
    }
    bool reactivate(std::string_view id) {
        const auto found = lifecycle_.find(id);
        if (found == lifecycle_.end() || found->second.mounted) return false;
        auto& slot = found->second;
        struct Fresh {
            Occurrence& occurrence;
            animation::PoseInstance pose;
            std::vector<Vec3> world;
        };
        std::vector<Fresh> fresh;
        for (auto& o : objects_) if (o.lifecycle == &slot) {
            auto& next = fresh.emplace_back(Fresh{o,animation::PoseInstance(o.asset),{}});
            worldPositions(o,next.pose.positions(),next.world);
        }
        std::copy(slot.initial.begin(),slot.initial.end(),triangles_.begin()+slot.span.offset);
        for (auto& row : fresh) {
            auto& o = row.occurrence;
            o.pose.swapState(row.pose);
            o.world.swap(row.world);
            o.sampled_this_frame = o.was_composed = false;
            publishTriangles(o);
        }
        try {
            if (grabs_) grabs_->interaction.restart(id);
        } catch (...) {
            grabs_->interaction.retire(id);
            mask(slot.span,triangles_);
            throw;
        }
        slot.resumed = std::max(last_,Clock::now());
        slot.mounted = true;
        --inactive_;
        grip_dirty_ = true;
        return true;
    }
    void suppressInactive(std::vector<Triangle>& geometry) const {
        if (!inactive_) return;
        check(geometry.size() == triangles_.size(), "lifecycle geometry size mismatch");
        for (const auto& [id, slot] : lifecycle_) if (!slot.mounted) mask(slot.span,geometry);
    }

    bool hasAnchor(std::string_view instance, std::string_view mesh, std::string_view joint) const {
        if (!mounted(instance)) return false;
        const auto* o = occurrence(instance, mesh);
        return o && o->asset->jointIndex(joint).has_value();
    }
    struct JointAddress { std::size_t occurrence, joint; };
    JointAddress resolveJointAddress(std::string_view instance, std::string_view mesh, std::string_view joint) const {
        const auto* o = occurrence(instance, mesh);
        check(o != nullptr, "unknown particle source mesh occurrence");
        const auto index = o->asset->jointIndex(joint);
        check(index.has_value(), "unknown particle source joint");
        return {static_cast<std::size_t>(o-objects_.data()),*index};
    }
    animation::Mat4 jointWorldTransform(JointAddress address) const {
        const auto& o=objects_.at(address.occurrence);
        return worldFromJoint(o,address.joint,o.pose.sampledSkeleton());
    }
    // A joint-local point in the last published scene pose, before any separate
    // Live/ModelMotion behavior translation. No vertex weights or inverse bind.
    Vec3 worldAnchor(std::string_view instance, std::string_view mesh, std::string_view joint,
                     Vec3 localPoint) const {
        check(mounted(instance), "anchor occurrence is inactive");
        const auto* o = occurrence(instance, mesh);
        check(o != nullptr, "unknown anchor occurrence");
        const auto index = o->asset->jointIndex(joint);
        check(index.has_value(), "unknown anchor joint");
        check(std::isfinite(localPoint.x) && std::isfinite(localPoint.y) && std::isfinite(localPoint.z),
              "nonfinite anchor point");
        return attachment_detail::renderPoint(worldFromJoint(*o,*index,o->pose.sampledSkeleton())
            .transformPoint({localPoint.x,localPoint.y,localPoint.z}));
    }

    bool hasAttachments() const noexcept { return !attachments_.empty(); }
    bool conflictsWithAttachmentWriter(std::string_view instance) const noexcept {
        return std::any_of(attachments_.begin(),attachments_.end(),
            [&](const Attachment& a) { return a.target == instance || a.source->id == instance; });
    }
    bool allowsStaticTransform(const std::string& id,std::size_t offset,std::size_t count,const Json& manifest) const {
        if(!count||offset>triangles_.size()||count>triangles_.size()-offset||conflictsWithAttachmentWriter(id))return false;
        const grip_detail::TriangleRange span{offset,count};
        if (hasLifecycleSlot(id)) return false;
        for (const auto& pair : lifecycle_) if (grip_detail::overlaps(span,pair.second.span)) return false;
        for(const auto& o:objects_)
            if(o.id==id||grip_detail::overlaps(span,{o.offset,o.asset->triangles().size()}))return false;
        if(grabs_)for(const auto r:grabs_->static_spans)if(grip_detail::overlaps(span,r))return false;
        if(const auto rows=manifest.find("attachments");rows!=manifest.end())
            for(const auto& a:*rows)for(auto r:grip_detail::ranges(a.at("ranges"),triangles_.size()))
                if(grip_detail::overlaps(span,r))return false;
        if(const auto rows=manifest.find("behaviorModels");rows!=manifest.end()){
            const auto row=std::find_if(rows->begin(),rows->end(),[&](const auto& r){return r.at("id")==id;});
            if(row==rows->end()||row->at("triangleOffset")!=offset||row->at("triangleCount")!=count)return false;
        }
        return true;
    }
    void bindShaderModels(const RenderScene& draw) {
        collision_bases_.reserve(draw.particle_collision_models.size());
        for (const auto& model : draw.particle_collision_models) collision_bases_.push_back(model.bind);
        shader_frames_.reserve(draw.models.size());
        for (const auto& model : draw.models)
            shader_frames_.push_back({model.world_from_model, model.world_from_model});
        for (auto& o : objects_) {
            const auto first = draw.triangles.begin() + o.offset;
            o.has_shader_inputs = std::any_of(first, first + o.asset->triangles().size(), [](const auto& t) {
                return t.model != no_scene_model;
            });
        }
    }

    // Only for prevalidated, disjoint property spans. Start from immutable
    // baked rest positions and normals even when replaying or looping.
    void applyStaticTransform(std::size_t offset,const std::vector<Triangle>& bind,const std::vector<Triangle>& normals,
                              const std::array<double,3>& pivot,animation::Vec3 origin,
                              animation::Vec3 translation,const animation::Mat4* delta,
                              const animation::NormalTransform& normalDelta,RenderScene* rich) {
        ++staticRevision_;
        const auto transformed=[&](const ParticleModelAffine& rest) {
            auto world=attachment_detail::affine(rest);
            if (delta) {
                world.elements[3]-=pivot[0]; world.elements[7]-=pivot[1]; world.elements[11]-=pivot[2];
                world=*delta*world;
                world.elements[3]+=origin.x; world.elements[7]+=origin.y; world.elements[11]+=origin.z;
            } else {
                world.elements[3]+=translation.x; world.elements[7]+=translation.y; world.elements[11]+=translation.z;
            }
            ParticleModelAffine next;
            std::copy_n(world.elements.begin(),next.size(),next.begin());
            return next;
        };
        if (rich) {
            const auto first = std::lower_bound(rich->models.begin(), rich->models.end(), offset,
                [](const SceneModel& model, std::size_t t) { return model.first_triangle < t; });
            for (auto model = first; model != rich->models.end() && model->first_triangle < offset+bind.size(); ++model) {
                auto& frame = shader_frames_[model-rich->models.begin()];
                frame.base=transformed(frame.bind);
            }
            for (std::size_t i=0;i<collision_bases_.size();++i) {
                const auto& model=rich->particle_collision_models[i];
                if (model.first>=offset && model.first+model.count<=offset+bind.size())
                    collision_bases_[i]=transformed(model.bind);
            }
        }
        for(std::size_t t=0;t<bind.size();++t)for(std::size_t k=0;k<3;++k){
            const auto p=bind[t][k];
            Vec3 world;
            if(delta){
                const auto v=delta->transformPoint({p.x-pivot[0],p.y-pivot[1],p.z-pivot[2]});
                world={float(v.x+origin.x),float(v.y+origin.y),float(v.z+origin.z)};
            }else world={float(p.x+translation.x),float(p.y+translation.y),float(p.z+translation.z)};
            triangles_[offset+t][k]=world;
            if(rich){
                const auto n=normals[t][k];
                auto& dst=rich->triangles[offset+t].vertices[k];
                dst.position=world;
                if(delta){
                    const auto normal=normalDelta.apply({n.x,n.y,n.z});
                    dst.normal={float(normal.x),float(normal.y),float(normal.z)};
                }else dst.normal=n;
            }
        }
    }

    bool hasGrabs()const noexcept{return grabs_&&grabs_->pointer_grants;}
    void bindChainMotion(const Json& manifest, const RenderScene* draw) {
        if (grabs_) grabs_->bindMotion(manifest,draw ? &draw->shader_globals : nullptr);
    }
    void sampleChainMotion() {
        if (grabs_) grabs_->sampleMotion();
    }
    template<class Observe>
    void observeStaticGrabs(Observe&& observe)const{
        // Pointer moves commit the static mesh synchronously. Sample once
        // before update() consumes the change, never on idle behavior ticks.
        if(!grip_dirty_||!grabs_)return;
        for(const auto& entry:grabs_->static_occurrences)
            observe(entry.first,grabs_->interaction.staticTranslation(entry.first));
    }
    // The first surface routes its mouse here; platform capture is acquired
    // only after pointerPress succeeds and released on pointerRelease/Cancel.
    bool pointerPress(const CameraView& camera,double x,double y){
        return pointerPress(camera,x,y,triangles_);
    }
    bool pointerPress(const CameraView& camera,double x,double y,const std::vector<Triangle>& pickGeometry,
                      std::optional<std::size_t> rasterOwner=std::nullopt,
                      const RenderScene* rich=nullptr){
        if(!hasGrabs())return false;
        const bool was_active=grabs_->interaction.active();
        const auto hidden=[&](const SceneTriangle& tri){
            return (tri.render_layers & camera.cull_mask())==0 || shadow_composite(rich->materials.at(tri.material));
        };
        if(rich)check(rich->triangles.size()==pickGeometry.size(),"render layers do not match pick geometry");
        const bool masked=rich&&std::any_of(rich->triangles.begin(),rich->triangles.end(),hidden);
        if (masked || (inactive_ && &pickGeometry != &triangles_)) {
            masked_pick_ = pickGeometry;
            suppressInactive(masked_pick_);
            if(masked)for(std::size_t i=0;i<masked_pick_.size();++i)
                if(hidden(rich->triangles[i]))masked_pick_[i]={};
            if (!grabs_->interaction.press({},camera,x,y,masked_pick_,rasterOwner)) return false;
        } else if(!grabs_->interaction.press({},camera,x,y,pickGeometry,rasterOwner))return false;
        if(!was_active)last_grip_=Clock::now();
        return true;
    }
    bool pointerMove(const CameraView& camera,double x,double y){
        if(!grabs_||!grabs_->interaction.move({},camera,x,y))return false;
        grip_dirty_|=!grabs_->interaction.capture()->body.has_value();
        return true;
    }
    bool pointerRelease(){return grabs_&&grabs_->interaction.release({});}
    bool pointerCancel(){return grabs_&&grabs_->interaction.cancelAll();}

private:
    // Stage every mesh and displayed attachment before committing a pose edit.
    template<class Edit>
    void publishPoseEdit(std::string_view instance, Edit edit) {
        struct Staged {
            Occurrence& occurrence;
            animation::PoseInstance pose;
            std::vector<Vec3> world;
        };
        std::vector<Staged> staged;
        staged.reserve(static_cast<std::size_t>(std::count_if(objects_.begin(), objects_.end(),
            [&](const Occurrence& o) { return o.id == instance; })));
        for (auto& o : objects_) {
            if (o.id != instance) continue;
            auto& next = staged.emplace_back(Staged{o, o.pose, {}});
            edit(o,next.pose);
            // Also validate the animation source for a future ragdoll handoff.
            worldPositions(o, next.pose.positions(), next.world);
            if (const auto* rigid = physicsPose(o)) {
                evaluateDisplayed(o, next.pose, *rigid, next.world);
            }
        }
        struct PendingAttachment {
            Attachment& attachment;
            animation::Mat4 world;
            std::vector<Triangle> triangles;
        };
        std::vector<PendingAttachment> pending;
        for (auto& a : attachments_) {
            if (a.source->id != instance) continue;
            const auto entry = std::find_if(staged.begin(),staged.end(),
                [&](const Staged& s) { return &s.occurrence == a.source; });
            check(entry != staged.end(), "missing staged attachment source");
            std::vector<Triangle> triangles;
            const auto joint = worldFromJoint(*a.source,a.joint,entry->pose.sampledSkeleton());
            if (const auto world = a.geometry.stage(joint,triangles))
                pending.push_back({a,*world,std::move(triangles)});
        }
        for (auto& next : staged) {
            auto& o = next.occurrence;
            o.pose.swapState(next.pose);
            o.world.swap(next.world);
            publishTriangles(o);
        }
        for (auto& a : pending) a.attachment.geometry.publish(a.world,a.triangles,triangles_);
        grip_dirty_ = true;
    }

public:
    bool applyControl(const PoseControlCommand& command) {
        if (!mounted(command.instance)) return false;
        validate_pose_control(*this,command);
        publishPoseEdit(command.instance,[&](const Occurrence& o, animation::PoseInstance& pose) {
            if (const auto* parameter = std::get_if<animation::GraphParameter>(&command.value)) {
                pose.setGraphParameter(command.key,*parameter);
                if (!o.clip) { pose.stepGraph(0); return; }
            } else if (const auto* morph = std::get_if<std::optional<double>>(&command.value)) {
                pose.setMorphOverride(command.key,*morph);
            } else {
                const auto& goal = std::get<std::optional<PoseControlCommand::IkGoal>>(command.value);
                if (goal) pose.setIkGoal(command.key,goal->target,goal->pole);
                else pose.clearIkGoal(command.key);
            }
            pose.refresh();
        });
        return true;
    }

    // A tool targets an instance, not a render mesh. All its meshes must
    // carry the same local clock and ordered marker table.
    Asset markedClip(const std::string& instance,const std::string& clip,const std::string& marker)const{
        check(mounted(instance),"marked clip occurrence is inactive");
        Asset result;
        const animation::PoseClipInfo* first=nullptr;
        for(const auto& o:objects_)if(o.id==instance){
            const auto& clips=o.asset->clips();
            auto it=std::find_if(clips.begin(),clips.end(),[&](const auto& info){return info.name==clip;});
            check(it!=clips.end(),"unknown clip on playback instance");
            if(!first){
                check(std::any_of(it->markers.begin(),it->markers.end(),[&](const auto& m){return m.name==marker;}),"missing awaited clip marker");
                first=&*it;result=o.asset;
            }else{
                check(it->duration==first->duration&&it->markers.size()==first->markers.size()&&std::equal(it->markers.begin(),it->markers.end(),first->markers.begin(),[](const auto& a,const auto& b){return a.time==b.time&&a.name==b.name;}),"inconsistent clip marker timeline across instance meshes");
            }
        }
        check(bool(result),"unknown marked clip instance");
        return result;
    }
    void stopClip(std::string_view instance) {
        for (auto& o : objects_) if (o.id == instance) finishClipMesh(o);
    }
    bool canPlay(std::string_view instance, std::string_view clip) const {
        if (!mounted(instance)) return false;
        bool found = false;
        for (const auto& o : objects_) if (o.id == instance) {
            if (!findClip(o,clip)) return false;
            found = true;
        }
        return found;
    }
    std::optional<double> commonClipDuration(std::string_view instance, std::string_view clip) const {
        std::optional<double> duration;
        for (const auto& o : objects_) if (o.id == instance) {
            const auto* info = findClip(o,clip);
            if (!info || (duration && *duration != info->duration)) return std::nullopt;
            duration = info->duration;
        }
        return duration;
    }
    void play(std::string_view instance, std::string_view clip, bool loop, Clock::time_point now=Clock::now()) {
        check(canPlay(instance,clip),"unknown clip for pose instance");
        auto& transport = transports_.find(instance)->second;
        transport.clock = {};
        transport.clock.anchor = now;
        transport.clock.loop = loop;
        transport.remaining = 0;
        transport.duration = commonClipDuration(instance,clip);
        for (auto& o : objects_) if (o.transport == &transport) {
            o.clip = findClip(o,clip);
            transport.name = o.clip->name;
            o.sampled_time.reset();
            ++transport.remaining;
        }
        publishClipSnapshot(transport);
    }
    // Read before update(): the endpoint crossing may end this playback.
    std::optional<double> playbackTime(std::string_view instance, std::string_view clip,
                                       Clock::time_point now=Clock::now()) const {
        if (const auto* state = activeTransport(instance,clip)) return state->clock.time(now);
        return std::nullopt;
    }
    // Serving-thread safe while the scene is alive. Clip inventory and name
    // storage are stable after construction. Only committed clock changes
    // update the snapshot; no pose reads or frame synchronization here.
    std::optional<ClipProgress> queryClip(std::string_view instance,std::string_view clip) const {
        const auto it = transports_.find(instance);
        if (it == transports_.end()) return std::nullopt;
        const std::lock_guard<std::mutex> lock(clip_snapshot_mutex_);
        const auto& snapshot = it->second.snapshot;
        if (!snapshot || snapshot->name != clip) return std::nullopt;
        const auto& clock = snapshot->clock;
        const auto duration = snapshot->duration, elapsed = clock.time(Clock::now());
        const bool exact_seek_end = clock.seek_end && elapsed == duration;
        const auto phase = clock.loop && duration > 0 && !exact_seek_end
            ? std::fmod(elapsed,duration) : std::min(elapsed,duration);
        return ClipProgress{phase,duration,clock.rate,clock.paused,clock.loop};
    }
    bool pauseClip(std::string_view instance, std::string_view clip, Clock::time_point now=Clock::now()) {
        auto* state = editTransport(instance,clip,now);
        if (!state) return false;
        if (!state->clock.paused) {
            state->clock.rebase(now);
            state->clock.paused = true;
            publishClipSnapshot(*state);
        }
        return true;
    }
    bool resumeClip(std::string_view instance, std::string_view clip, Clock::time_point now=Clock::now()) {
        auto* state = editTransport(instance,clip,now);
        if (!state) return false;
        if (state->clock.paused) {
            state->clock.rebase(now);
            state->clock.paused = false;
            publishClipSnapshot(*state);
        }
        return true;
    }
    bool setClipRate(std::string_view instance, std::string_view clip, double rate, Clock::time_point now=Clock::now()) {
        if (!std::isfinite(rate) || rate < 0.125 || rate > 8) return false;
        auto* state = editTransport(instance,clip,now);
        if (!state) return false;
        state->clock.rebase(now);
        state->clock.rate = rate;
        publishClipSnapshot(*state);
        return true;
    }
    bool seekClip(std::string_view instance, std::string_view clip, double seconds, Clock::time_point now=Clock::now()) {
        if (!std::isfinite(seconds) || seconds < 0) return false;
        auto* state = editTransport(instance,clip,now);
        if (!state || seconds > *state->duration) return false;
        try {
            // A seek presents the inclusive local endpoint, even on a loop;
            // only subsequent advancement wraps. No marker dispatch here.
            publishPoseEdit(instance,[&](const Occurrence&, animation::PoseInstance& pose) {
                pose.sample(clip,seconds,animation::Playback::Clamp);
            });
        } catch (const std::invalid_argument&) {
            return false;
        }
        state->clock.elapsed = seconds;
        state->clock.anchor = now;
        state->clock.seek_end = state->clock.loop && seconds == *state->duration;
        for (auto& o : objects_) if (o.transport == state) o.sampled_time = seconds;
        publishClipSnapshot(*state);
        return true;
    }
    bool update(){return update(Clock::now());}
    // Optional failures are reported to the owner of an awaited clip: never
    // acknowledge a marker in a frame that couldn't produce its pose.
    bool update(Clock::time_point now,std::vector<std::string_view>* failedClips=nullptr){
        check(now>=last_,"playback time must not move backward");
        bool dirty=std::exchange(grip_dirty_,false);
        const double delta=std::chrono::duration<double>(now-last_).count();last_=now;
        for (auto& entry : transports_) if (entry.second.remaining)
            entry.second.frame_time = entry.second.clock.time(now);
        for(auto& o:objects_){
            if (o.lifecycle && !o.lifecycle->mounted) continue;
            try {
                if (o.clip) {
                    const auto& state = *o.transport;
                    const auto sec = state.frame_time;
                    const bool done = o.clip->duration == 0 || (!state.clock.loop && sec >= o.clip->duration);
                    if (o.sampled_time == sec) {
                        if (done) finishClipMesh(o);
                        continue;
                    }
                    o.pose.sample(o.clip->name,sec,state.clock.loop?animation::Playback::Loop:animation::Playback::Clamp);
                    o.sampled_time = sec;
                    if (done) finishClipMesh(o);
                }
                else if(o.asset->hasGraph()){
                    const double elapsed = o.lifecycle ? std::chrono::duration<double>(now-o.lifecycle->resumed).count() : delta;
                    if(!o.pose.stepGraphChanged(std::clamp(elapsed,0.0,delta)))continue;
                }
                else continue;
            } catch (const animation::PoseEvaluationError&) {
                if(failedClips&&o.clip)failedClips->emplace_back(o.id);
                // A moving chain may leave reach after an accepted control.
                // Retain the last valid animation frame; a later goal/clear
                // can recover, and owned physics still advances below.
                continue;
            }
            if(o.follower_pose){o.sampled_this_frame=true;continue;}
            if(!physicsPose(o)){apply(o);dirty=true;}
        }
        if(grabs_){
            const double grip_delta=std::chrono::duration<double>(now-last_grip_).count();
            last_grip_=now;
            const bool advanced=grabs_->interaction.advance(grip_delta);
            if (advanced) ++poseRevision_;
            dirty|=advanced;
            for(auto& o:objects_){
                if (o.lifecycle && !o.lifecycle->mounted) continue;
                if(!o.follower_pose)continue;
                const bool sampled=std::exchange(o.sampled_this_frame,false);
                const auto* displayed=physicsPose(o);
                const bool composed=std::exchange(o.was_composed, displayed != nullptr);
                if(displayed){
                    if(!advanced&&!sampled&&composed)continue;
                    evaluateDisplayed(o,o.pose,*displayed,o.world);
                    publishTriangles(o);
                    dirty=true;
                }else if(sampled||composed){
                    // Includes the tick that completed the writer's return.
                    apply(o);
                    dirty=true;
                }
            }
        }
        dirty |= updateAttachments();
        return dirty;
    }
    bool active()const{
        return grip_dirty_||(grabs_&&grabs_->interaction.active())||
            std::any_of(objects_.begin(),objects_.end(),[](const auto& o){
                return (!o.lifecycle || o.lifecycle->mounted) && (o.clip
                    ? !o.transport->clock.paused || o.sampled_time != o.transport->clock.elapsed ||
                          o.clip->duration == 0 || (!o.transport->clock.loop && o.transport->clock.elapsed >= o.clip->duration)
                    : o.asset->hasGraph());
            });
    }
private:
    struct PresentedSkin {
        const std::vector<animation::Vec3>* positions = nullptr;
        const std::vector<animation::Vec3>* normals = nullptr;
        bool composed = false;
    };
    PresentedSkin presentedSkin(const Occurrence& o, bool mounted = true) const {
        if (!mounted) return {};
        const auto& sampledNormals = o.pose.normals();
        PresentedSkin skin{o.has_shader_inputs ? &o.pose.positions() : nullptr,
                           sampledNormals.empty() ? nullptr : &sampledNormals};
        if (const auto* displayed = o.pose_writer ? physicsPose(o) : nullptr) {
            skin.composed = true;
            // Followers apply the writer's joints with their own skin and morphs.
            const auto& pose = o.follower_pose ? *o.follower_pose : *displayed;
            if (skin.positions) {
                o.pose.evaluatePose(pose, display_position_palette_, display_skin_positions_);
                skin.positions = &display_skin_positions_;
            }
            if (skin.normals) {
                o.pose.evaluatePoseNormals(pose, display_normal_palette_, display_skin_normals_);
                skin.normals = &display_skin_normals_;
            }
        }
        return skin;
    }

public:
    // A render worker with its own persistent base mesh only needs the
    // changing vertices. Immutable indices stay shared with the pose asset.
    // World-space snapshots still need the expanded static spans. An all-local
    // shader pass instead uses the same bound mesh and an updated model matrix.
    bool poseOnlyGeometry() const noexcept {
        return staticRevision_ == 0 && indexedModelGeometry();
    }
    bool indexedModelGeometry() const noexcept {
        return (!grabs_ || (passiveOnly_ && !hasGrabs())) &&
               attachments_.empty() && lifecycle_.empty();
    }
    std::uint64_t staticRevision() const noexcept { return staticRevision_; }
    void copyShaderModels(std::vector<SceneModel>& models) const {
        check(models.size()==shader_frames_.size(),"inconsistent shader model inventory");
        for(std::size_t i=0;i<models.size();++i) models[i].world_from_model=shader_frames_[i].base;
    }
    struct IndexedFrame {
        using Vertex = RenderScene::PoseVertex;
        struct Mesh {
            Asset asset;
            std::size_t offset;
            std::vector<Vertex> vertices;
        };
        std::vector<Mesh> meshes;
        std::uint64_t revision = 0;
        bool localOnly = false;

        void apply(RenderScene& draw) const {
            check(!localOnly,"local shader pose cannot be expanded into a world snapshot");
            for (const auto& mesh : meshes) {
                const auto& indices = mesh.asset->triangles();
                for (std::size_t t=0;t<indices.size();++t) {
                    auto& row = draw.triangles[mesh.offset+t];
                    auto* local = row.model_vertices == no_scene_model
                        ? nullptr : &draw.model_vertices[row.model_vertices];
                    for (unsigned j=0;j<3;++j) {
                        const auto& v = mesh.vertices[indices[t][j]];
                        row.vertices[j].position = v.world.position;
                        row.vertices[j].normal = v.world.normal;
                        if (local) (*local)[j] = v.local;
                    }
                }
            }
        }
    };
    std::uint64_t poseRevision() const noexcept { return poseRevision_; }
    void captureIndexedFrame(IndexedFrame& frame, bool localOnly=false) const {
        frame.localOnly=localOnly;
        frame.meshes.resize(objects_.size());
        std::size_t slot = 0;
        for (const auto& o : objects_) {
            auto& mesh = frame.meshes[slot++];
            mesh.asset = o.asset;
            mesh.offset = o.offset;
            mesh.vertices.resize(o.world.size());
            const auto [positions, normals, composed] = presentedSkin(o);
            if (localOnly) {
                check(positions && positions->size()==o.world.size(),"missing presented shader pose");
                for (std::size_t i=0;i<positions->size();++i) {
                    const auto n=normals ? (*normals)[i] : animation::Vec3{};
                    mesh.vertices[i].local={attachment_detail::renderPoint((*positions)[i]),{float(n.x),float(n.y),float(n.z)}};
                }
                continue;
            }
            const bool exactWriter = composed && !o.follower_pose;
            const auto world = normals ? attachment_detail::affine(o.transform).normalTransform()
                                       : animation::NormalTransform{};
            for (std::size_t i=0;i<o.world.size();++i) {
                const auto n = normals ? (*normals)[i] : animation::Vec3{};
                const auto wn = world.apply(n);
                auto& v = mesh.vertices[i];
                v.world.normal = {float(wn.x),float(wn.y),float(wn.z)};
                if (!exactWriter) v.world.position = o.world[i];
                if (positions)
                    v.local = {attachment_detail::renderPoint((*positions)[i]), {float(n.x),float(n.y),float(n.z)}};
            }
            if (exactWriter) {
                // Dynamics publishes the writer directly; o.world only tracks
                // animation and followers. Gather by the immutable pose indices.
                const auto& indices = o.asset->triangles();
                for (std::size_t t = 0; t < indices.size(); ++t)
                    for (std::size_t j = 0; j < 3; ++j)
                        mesh.vertices[indices[t][j]].world.position = triangles_[o.offset+t][j];
            }
        }
        frame.revision = poseRevision_;
    }
    void syncDeformedPositions(RenderScene& draw)const{
        for (std::size_t i=0;i<collision_bases_.size();++i) {
            const auto& m=draw.particle_collision_models[i];
            auto& p=draw.particle_collision_pose[i];
            p={collision_bases_[i],mounted(m.instance)};
            if (grabs_ && grabs_->static_occurrences.count(m.instance)) {
                const auto d=grabs_->interaction.staticTranslation(m.instance);
                p.world[3]+=d.x; p.world[7]+=d.y; p.world[11]+=d.z;
            }
        }
        for (std::size_t i = 0; i < shader_frames_.size(); ++i) {
            auto& frame = draw.models[i];
            frame.world_from_model = shader_frames_[i].base;
            frame.visible = true;
        }
        for (const auto& o : objects_) {
            const auto& indices = o.asset->triangles();
            const auto skin = presentedSkin(o, !o.lifecycle || o.lifecycle->mounted);
            const auto* normals = skin.normals;
            const auto* positions = skin.positions;
            if (normals) {
                const auto world = attachment_detail::affine(o.transform).normalTransform();
                display_world_normals_.resize(normals->size());
                for (std::size_t i = 0; i < normals->size(); ++i) {
                    const auto n = world.apply((*normals)[i]);
                    display_world_normals_[i] = {float(n.x), float(n.y), float(n.z)};
                }
            }
            for (std::size_t t = 0; t < indices.size(); ++t) {
                auto& triangle = draw.triangles[o.offset+t];
                for (std::size_t j = 0; j < 3; ++j) {
                    const auto index = indices[t][j];
                    auto& v = triangle.vertices[j];
                    v.position = triangles_[o.offset+t][j];
                    v.normal = normals ? display_world_normals_[index] : Vec3{};
                    if (positions && triangle.model_vertices != no_scene_model) {
                        auto& local = draw.model_vertices[triangle.model_vertices][j];
                        local.position = attachment_detail::renderPoint((*positions)[index]);
                        const auto n = normals ? (*normals)[index] : animation::Vec3{};
                        local.normal = {float(n.x),float(n.y),float(n.z)};
                    }
                }
            }
        }
        // A pure world translation leaves material vertex normals unchanged.
        if(grabs_)for(const auto span:grabs_->static_spans)for(size_t t=span.offset;t<span.offset+span.count;++t){
            for(size_t j=0;j<3;++j)draw.triangles[t].vertices[j].position=triangles_[t][j];
        }
        if (grabs_ && !draw.models.empty()) for (const auto& [id, spans] : grabs_->static_occurrences) {
            const auto d = grabs_->interaction.staticTranslation(id);
            for (const auto span : spans) {
                auto it = std::lower_bound(draw.models.begin(), draw.models.end(), span.offset,
                    [](const SceneModel& model, std::size_t t) { return model.first_triangle < t; });
                for (; it != draw.models.end() && it->first_triangle < span.offset+span.count; ++it) {
                    auto& r = it->world_from_model;
                    r[3] += d.x; r[7] += d.y; r[11] += d.z;
                }
            }
        }
        for (const auto& a : attachments_) a.geometry.sync(triangles_,draw);
        for (const auto& [id, slot] : lifecycle_)
            for (std::size_t t=slot.span.offset; t<slot.span.offset+slot.span.count; ++t) {
                auto& triangle = draw.triangles[t];
                if (triangle.model != no_scene_model) draw.models[triangle.model].visible = slot.mounted;
                for (std::size_t j=0;j<3;++j) triangle.vertices[j].position=triangles_[t][j];
            }
    }
    const std::vector<Triangle>& triangles()const{return triangles_;}
};

inline void validate_pose_control(const PlaybackScene& scene, const PoseControlCommand& command) {
    bool found = false;
    for (const auto& o : scene.objects_) {
        if (o.id != command.instance) continue;
        found = true;
        if (const auto* parameter = std::get_if<animation::GraphParameter>(&command.value)) {
            const auto declared = o.asset->graphParameterDefault(command.key);
            check(declared && declared->index() == parameter->index(),
                  "pose graph parameter is missing or has a different type on an instance mesh");
        } else if (std::holds_alternative<std::optional<double>>(command.value)) {
            check(o.asset->hasMorph(command.key), "pose morph is missing on an instance mesh");
        } else {
            check(o.asset->hasIk(command.key), "pose IK chain is missing on an instance mesh");
        }
    }
    check(found, "unknown deformable instance for pose control");
}
}
