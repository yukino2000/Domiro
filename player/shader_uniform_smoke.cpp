// SPDX-License-Identifier: MIT
#include "playback.hpp"
#include "property_playback.hpp"
#include "gpu.hpp"
#include "light_pose_frame.hpp"
#include <iostream>
#include "package_verification.hpp"

using namespace domiro;
using namespace domiro::player;

int main(int argc, char** argv) try {
    const auto sample = argc==5 ? std::string_view(argv[4]) : std::string_view{};
    const bool sample_time=sample=="--sample-shader-time", sample_discrete=sample=="--sample-discrete";
    const bool sample_lights=sample=="--sample-light-motion";
    if (argc != 4 && !sample_time && !sample_discrete && !sample_lights)
        throw std::invalid_argument("usage: domiro-shader-uniform-smoke MANIFEST BACKEND OUTPUT_DIR [--sample-shader-time|--sample-discrete|--sample-light-motion]");
    const auto manifest = std::filesystem::canonical(std::filesystem::u8path(argv[1]));
    const auto output = std::filesystem::u8path(argv[3]);
    std::ifstream in(manifest,std::ios::binary);
    const std::string bytes{std::istreambuf_iterator<char>(in),{}};
    const auto m = Json::parse(bytes);
    const auto package = !sample_lights || m.contains("shaderPrograms")
        ? package_verification::readShaderPackage(manifest,bytes)
        : std::nullopt;
    check(package.has_value()||sample_lights,"shader fixture did not contain verified programs");
    const auto cfg = config(m);
    PlaybackScene playback(manifest.parent_path(), m);
    const auto scenePath=manifest.parent_path()/m.at("renderScene").get<std::string>();
    const auto loadScene=[&]{return package ? read_scene(scenePath,&package->programs,package->scene) : read_scene(scenePath);};
    auto scene=loadScene();
    SceneHierarchy hierarchy(m, playback.triangles().size());
    PropertyPlayback properties;
    for(auto& q:scene.canvas.quads)
        properties.registerShaderHost(animation::PropertyShaderHost::CanvasItem,q.id,q.draw.program->uniforms,q.draw.values);
    properties.load(m, playback, &scene, hierarchy, {}, {});
    RenderOptions options;
    options.backend = parse_render_backend(argv[2]);
    if(!scene.canvas.quads_have_gl()){
        check(options.backend!=RenderBackend::OpenGL,"canvas_item quad package lacks OpenGL stages; rebuild it");
        options.backend=RenderBackend::Vulkan;
    }
    std::optional<RenderScene> worker;
    if(sample_lights)worker.emplace(scene.scene);
    ViewportLayers layers;
    options.viewport_layers=&layers;
    RenderSession renderer(worker?*worker:scene.scene, options);
    std::cout << format_render_device(renderer.device());
    const auto draw = [&](const char* file,const LightPoseFrame* queued=nullptr) {
        if(worker){
            if(queued)queued->apply(*worker);
            else LightPoseFrame(scene.scene).apply(*worker);
        }
        layers.hud.clear();
        for(const auto& q:scene.canvas.quads)
            layers.hud.push_back(canvas_scene::snapshot(q,scene.scene.shader_globals));
        auto pixels=renderer.render_final(cfg.width,cfg.height,scene.camera);
        write_tga(output / file,pixels);
    };
    const auto binding = std::find_if(cfg.bindings.begin(),cfg.bindings.end(),[](const auto& b){return b.action=="change";});
    check(binding!=cfg.bindings.end()&&!binding->propertyClip.empty(),"missing change property.play binding");
    const auto start = Clock::time_point{};
    const auto tick = [&](std::chrono::milliseconds elapsed) {
        return properties.advance(start + elapsed, playback, &scene,
            [](const auto&,const auto&,const auto&,bool){throw std::logic_error("unexpected panel in uniform fixture");});
    };
    draw("rest.tga");
    properties.play(binding->propertyClip,binding->loop,start);
    using namespace std::chrono_literals;
    tick(0ms);
    draw("first.tga");
    if(sample_discrete){
        check(!tick(749ms),"a discrete sample changed before its authored key");
        draw("before.tga");
        check(tick(750ms),"a discrete sample did not change at its exact key");
    }
    check(tick(1s)!=sample_discrete,"half frame did not match its expected invalidation");
    draw("half.tga");
    const auto queued=sample_lights?std::optional<LightPoseFrame>{LightPoseFrame(scene.scene)}:std::nullopt;
    if(sample_discrete){
        check(tick(1500ms),"boolean transition did not invalidate the frame");
        draw("boolean.tga");
    }
    check(tick(2s)&&!properties.active(),"endpoint must change once and then stop updating");
    draw("end.tga");
    if(queued)draw("queued.tga",&*queued);
    check(!tick(3s),"inactive property clip dirtied a frame");
    draw("held.tga");
    if((sample_lights||!scene.scene.shader_globals.empty())&&!canvas){
        // A fresh load/session after the first is mutated, in the same process.
        auto independent=loadScene();
        PropertyPlayback clean;
        clean.load(m,playback,&independent,hierarchy,{},{});
        RenderSession separate(independent.scene,options);
        write_tga(output/"independent.tga",separate.render_final(cfg.width,cfg.height,independent.camera));
    }
    properties.play(binding->propertyClip,binding->loop,start + std::chrono::seconds(4));
    check(tick(4s),"replay failed to publish its first sample");
    draw("replay.tga");
    if (sample_time) {
        scene.scene.shader_time=1.0f;
        draw("time.tga");
        draw("time-held.tga");
    }
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
