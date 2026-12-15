// SPDX-License-Identifier: MIT
#include "playback.hpp"
#include "property_playback.hpp"
#include "particle_playback.hpp"
#include "particle_source_motion.hpp"
#include "shader_host_frames.hpp"
#include "gpu.hpp"
#include "package_verification.hpp"
#include <iostream>

using namespace domiro;
using namespace domiro::player;

int main(int argc, char** argv) try {
    const bool mesh_collision=argc==4 && std::string_view(argv[3])=="model-collision";
    const bool moving_source=argc==4 && std::string_view(argv[3])=="moving-source";
    check(argc==3||mesh_collision||moving_source,"usage: domiro-shader-particles-smoke MANIFEST OUTPUT_DIR [model-collision|moving-source]");
    const auto manifest=std::filesystem::canonical(std::filesystem::u8path(argv[1]));
    const auto output=std::filesystem::u8path(argv[2]);
    std::ifstream in(manifest,std::ios::binary);
    const std::string bytes{std::istreambuf_iterator<char>(in),{}};
    const auto package=package_verification::readShaderPackage(manifest,bytes);
    check(package.has_value(),"particle fixture did not contain verified programs");
    const auto m=Json::parse(bytes);
    auto asset=read_scene(manifest.parent_path()/m.at("renderScene").get<std::string>(),&package->programs,package->scene);
    auto& scene=asset.scene;
    const auto cfg=config(m);
    PlaybackScene poses(manifest.parent_path(),m);
    if (mesh_collision) poses.bindShaderModels(scene);
    const SceneHierarchy hierarchy(m,poses.triangles().size());
    PropertyPlayback properties;
    properties.load(m,poses,&asset,hierarchy,{},{});
    const auto binding=std::find_if(cfg.bindings.begin(),cfg.bindings.end(),[](const Binding& b) { return b.action=="change"; });
    if (binding!=cfg.bindings.end()) check(!binding->propertyClip.empty(),"invalid authored change binding");
    const auto at=(mesh_collision||moving_source)?Clock::now():Clock::time_point{};
    RenderOptions options;
    options.backend=RenderBackend::Vulkan;
    RenderSession renderer(scene,options);
    check(!renderer.device().known_software&&renderer.device().backend==RenderBackend::Vulkan,"particle smoke requires Vulkan hardware");
    std::cout << format_render_device(renderer.device());
    auto draw=[&](RenderSession& session,const char* name) { write_tga(output/name,session.render(cfg.width,cfg.height,asset.camera)); };
    if (moving_source) {
        ParticlePlayback clock;
        ParticleSourceMotion sources, startup;
        clock.anchor(at);
        poses.play("mouth","travel",false,at);
        std::vector<ShaderHostFrame> replay;
        for (unsigned tick=0;tick<=53;++tick) {
            const auto now=at+std::chrono::nanoseconds((1000000000ull*tick+59)/60);
            poses.update(now);
            poses.syncDeformedPositions(scene);
            clock.update(scene,now);
            sources.sample(scene,poses,now);
            check(scene.particle_tick==tick,"moving source witness missed a simulation tick");
            if (tick==0 || tick==15) {
                RenderScene staged;
                staged.particles=scene.particles;
                startup.sample(staged,poses,now,nullptr,tick==15);
                for (const auto& p:staged.particles) if (p.source) {
                    const auto& v=p.source_frame->velocity;
                    check(v.x==0 && v.y==0 && v.z==0,"initial committed pose gave a synthetic launch velocity");
                }
            }
            if (tick<=15) replay.emplace_back(scene);
            switch (tick) {
            case 0: draw(renderer,"initial.tga"); break;
            case 15:
                draw(renderer,"outward-birth.tga");
                sources.sample(scene,poses,now); // Doesn't consume the nonzero sample.
                draw(renderer,"same-tick.tga");
                break;
            case 23: draw(renderer,"outward.tga"); break;
            case 38: draw(renderer,"stopped.tga"); break;
            case 53: draw(renderer,"reversed.tga"); break;
            default: (void)renderer.render(cfg.width,cfg.height,asset.camera);
            }
        }
        auto rollback=scene;
        rollback.triangles.clear();
        RenderSession interrupted(rollback,options), continuous(rollback,options);
        auto invalid=asset.camera;
        invalid.ortho_height=1e-40;
        for (std::size_t tick=0;tick<replay.size();++tick) {
            replay[tick].apply(rollback);
            if (tick+1==replay.size()) {
                bool failed=false;
                try { (void)interrupted.render(cfg.width,cfg.height,invalid); }
                catch (const std::invalid_argument&) { failed=true; }
                check(failed,"moving source retry did not abandon command recording");
                draw(interrupted,"retry.tga");
                draw(continuous,"uninterrupted.tga");
            } else {
                (void)interrupted.render(cfg.width,cfg.height,asset.camera);
                (void)continuous.render(cfg.width,cfg.height,asset.camera);
            }
        }
        return 0;
    }
    if (mesh_collision) {
        ParticlePlayback clock;
        clock.anchor(at);
        for (unsigned tick=0;tick<=80;++tick) {
            const auto now=at+std::chrono::nanoseconds((1000000000ull*tick+59)/60);
            if (tick==30) {
                check(binding!=cfg.bindings.end(),"missing authored rigid transform track");
                properties.play(binding->propertyClip,binding->loop,now);
                poses.play("folded","fold",false,now);
                poses.play("bind","fold",false,now);
            }
            poses.update(now);
            properties.advance(now,poses,&asset,[](const auto&,const auto&,const auto&,bool) {
                throw std::logic_error("unexpected panel in particles");
            });
            poses.syncDeformedPositions(scene);
            clock.update(scene,now);
            const auto frame=renderer.render(cfg.width,cfg.height,asset.camera);
            if (tick==20) write_tga(output/"model-rest.tga",frame);
            if (tick==80) {
                write_tga(output/"model-posed.tga",frame);
                write_tga(output/"model-same-tick.tga",renderer.render(cfg.width,cfg.height,asset.camera));
            }
        }
        return 0;
    }
    draw(renderer,"initial.tga");
    if (binding!=cfg.bindings.end()) properties.play(binding->propertyClip,binding->loop,at);
    ParticlePlayback clock;
    clock.anchor(at);
    for (unsigned tick=1;tick<=120;++tick) {
        const auto now=at+std::chrono::nanoseconds((1000000000ull*tick+59)/60);
        properties.advance(now,poses,&asset,[](const auto&,const auto&,const auto&,bool) {
            throw std::logic_error("unexpected panel in particles");
        });
        const auto previous = scene.particle_tick;
        const bool active = clock.active(scene);
        check(clock.update(scene,now)==active && scene.particle_tick==(active ? tick : previous),
              "fixed scene clock lost a tick");
        scene.shader_time = float(tick)/particle_hz;
        if (tick==24) draw(renderer,"before-contact.tga");
        else if (tick==25) draw(renderer,"contact.tga");
        else if (tick==26) draw(renderer,"after-contact.tga");
        else if (tick==30) {
            draw(renderer,"half.tga");
            draw(renderer,"same-tick.tga");
        } else if (tick==37) draw(renderer,"after-child-expiry.tga");
        else if (tick==59) draw(renderer,"before-restart.tga");
        else if (tick==60) draw(renderer,"cycle.tga");
        else if (tick==71) draw(renderer,"after-tail-expiry.tga");
        else if (tick==90) draw(renderer,"late.tga");
        else if (tick==120) draw(renderer,"second-cycle.tga");
        else (void)renderer.render(cfg.width,cfg.height,asset.camera);
    }
    check(!properties.active(),"authored one-second uniform clip still active");
    // Fresh instance, original author values; not a claim of a public transport command.
    auto fresh=read_scene(manifest.parent_path()/m.at("renderScene").get<std::string>(),&package->programs,package->scene);
    RenderSession new_session(fresh.scene,options);
    draw(new_session,"fresh.tga");

    // A particle-only pass can record compute before failing its float draw
    // projection. Retry the same tick and compare with an uninterrupted pool.
    fresh.scene.triangles.clear();
    RenderSession retry(fresh.scene,options);
    (void)retry.render(cfg.width,cfg.height,fresh.camera);
    fresh.scene.particle_tick=30;
    fresh.scene.shader_time = 30.f/particle_hz;
    auto outOfRange=fresh.camera;
    outOfRange.ortho_height=1e-40;
    bool abandoned=false;
    try { (void)retry.render(cfg.width,cfg.height,outOfRange); }
    catch (const std::invalid_argument&) { abandoned=true; }
    check(abandoned,"test camera must abort the particle draw before submission");
    draw(retry,"retry.tga");
    RenderSession uninterrupted(fresh.scene,options);
    draw(uninterrupted,"uninterrupted.tga");
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
