// SPDX-License-Identifier: MIT
#include "live.hpp"
#include <charconv>
#include <iostream>
#include <map>
#include "package_verification.hpp"
#include "bytecode_cache.hpp"
#include "reflection_capture.hpp"
#include "../js-host/behavior_digest.hpp"
#ifdef _WIN32
#include "action_audio.hpp"
#include <cstdio>
#include <io.h>
#endif
namespace domiro::player {
void showLoginStartupSettings(const std::filesystem::path&,const std::filesystem::path&,const std::string&,const std::string&);
}
namespace domiro::player {int present(const std::filesystem::path&,const std::filesystem::path&,std::string,const Surface&,Live&);}
namespace {
using Path=std::filesystem::path;
Path executablePath(){
#ifdef _WIN32
    std::wstring path(32768,L'\0');const DWORD n=GetModuleFileNameW(nullptr,path.data(),static_cast<DWORD>(path.size()));
    domiro::player::check(n&&n<path.size(),"cannot resolve executable directory");path.resize(n);return std::filesystem::canonical(path);
#else
    return std::filesystem::canonical("/proc/self/exe");
#endif
}
Path executableDirectory(){return executablePath().parent_path();}
std::string manifestBytes(const Path& path){
    domiro::player::check(std::filesystem::file_size(path)<=1024*1024,"manifest too large");
    std::ifstream in(path,std::ios::binary);
    return {std::istreambuf_iterator<char>(in),{}};
}
std::string loginProjectKey(const std::string& id){
    domiro::player::check(!id.empty() && id.size()<=256 &&
        id.find_first_of("\r\n\0",0,3)==std::string::npos,"invalid login project ID");
    return "Domiro-"+domiro::behavior::sha256(id.data(),id.size()).substr(0,32);
}

// Check selectors against actual display bindings before any script factory.
void checkInputRoutes(const domiro::player::Live& live, const domiro::Json& manifest,
                      const domiro::Json& request) {
    using domiro::player::check;
    const auto inspect = [&](const domiro::Json& bindings) {
        for (const auto& binding : bindings) {
            const auto caps = binding.find("capabilities");
            if (caps == binding.end() || !caps->contains("frameworkEvents")) continue;
            for (const auto& selector : caps->at("frameworkEvents")) {
                const auto& type = selector.at("type");
                if (type != "input.pointer" && type != "input.key") continue;
#ifndef _WIN32
                check(false, "surface input requires Windows");
#endif
                const auto& id = selector.at("surface").get_ref<const std::string&>();
                const auto* surface = &live.primary;
                if (surface->id != id) {
                    const auto& peers = surface->secondary;
                    const auto it = std::find_if(peers.begin(), peers.end(), [&](const auto& s) { return s.id == id; });
                    check(it != peers.end(), "unknown input surface");
                    surface = &*it;
                }
                const auto component = selector.find("component");
                if (surface->layer=="regular" && component==selector.end()) continue;
                check(type=="input.key" || component!=selector.end(),"missing input component");
                check(std::any_of(live.inputComponents.begin(),live.inputComponents.end(),[&](const auto& c) {
                    return c.surface==id && (component==selector.end() ||
                        (component->is_string() && c.id==component->get_ref<const std::string&>()));
                }),"unknown component on input surface");
            }
        }
    };
    if (!request.is_null()) inspect(request.at("behaviors"));
    if (manifest.contains("nativeFrame")) inspect(manifest.at("nativeFrame").at("modules"));
}
int start(int argc, Path::value_type** argv){try{
    if(argc>1 && Path(argv[1])=="--gpu-info"){
        domiro::player::check(argc==2 || (argc==4 && Path(argv[2])=="--gpu-backend"),
                              "expected --gpu-info [--gpu-backend auto|vulkan|opengl]");
        domiro::RenderOptions options;
        if(argc==4)options.backend=domiro::parse_render_backend(Path(argv[3]).string());
        std::cout<<domiro::format_render_device(domiro::query_render_device(options));
        return 0;
    }
    // Login settings are an explicit local dialog, never a managed Run option.
    if(argc==2 && Path(argv[1])=="--startup-settings"){
        const auto image=executablePath();
        const auto root=image.parent_path();
#ifdef _WIN32
        const auto player=root/"domiro-player.exe";
#else
        const auto player=root/"domiro-player";
#endif
        const auto manifest=root/"app.manifest.json";
        for(const auto& path:{player,manifest})
            domiro::player::check(std::filesystem::is_regular_file(std::filesystem::symlink_status(path)),
                                  "startup settings require a standalone app with a regular Player and manifest");
        domiro::player::check(std::filesystem::equivalent(image,player),"startup settings must run from the packaged Player");
        const auto app=domiro::Json::parse(manifestBytes(manifest));
        domiro::player::config(app);
        const auto& id=app.at("projectId").get_ref<const std::string&>();
        domiro::player::showLoginStartupSettings(player,manifest,loginProjectKey(id),id);
        return 0;
    }
    // These local backend diagnostics never come from project data or a managed Run.
    bool allowSoftwareGl=false,allowSoftwareVulkan=false;
    std::map<Path,Path> args;
#ifdef _WIN32
    // Explorer double-click: resolve beside the packaged executable, never
    // the working directory. Use exactly the standalone launch path.
    if(argc==1)args.emplace(L"--standalone",executableDirectory()/L"app.manifest.json");
#endif
    for(int i=1;i<argc;++i){
        const Path option(argv[i]);
        if(option=="--allow-software-gl"&&!allowSoftwareGl){allowSoftwareGl=true;continue;}
        if(option=="--allow-software-vulkan"&&!allowSoftwareVulkan){allowSoftwareVulkan=true;continue;}
        if(option=="--allow-software-gl"||option=="--allow-software-vulkan"||
           i+1>=argc||!args.emplace(option,argv[++i]).second)throw std::invalid_argument("invalid player arguments");
    }
    using namespace domiro::player;
    const auto selectedBackend=args.extract("--gpu-backend");
    auto requested=domiro::RenderBackend::Auto;
    if(selectedBackend){
        const auto& name=selectedBackend.mapped();
        if(name=="vulkan")requested=domiro::RenderBackend::Vulkan;
        else if(name=="opengl")requested=domiro::RenderBackend::OpenGL;
        else check(name=="auto","GPU backend must be auto, vulkan or opengl");
    }
    check((!selectedBackend&&!allowSoftwareGl&&!allowSoftwareVulkan)||args.count("--standalone")||
          (args.count("--render-manifest")&&args.count("--backend")&&args.at("--backend")=="gpu"),
          "GPU options require standalone playback or GPU frame rendering");
    check(!allowSoftwareVulkan||requested==domiro::RenderBackend::Vulkan,
          "--allow-software-vulkan requires explicit --gpu-backend vulkan");
    check(!allowSoftwareGl||requested!=domiro::RenderBackend::Vulkan,
          "--allow-software-gl is not valid with --gpu-backend vulkan");
    const bool inspect=args.count("--check-manifest")!=0,standalone=args.count("--standalone")!=0,frame=args.count("--render-manifest")!=0;
    const auto loginProject=args.extract("--login-project");
    check(!loginProject || (standalone && argc==5),"login startup requires standalone playback only");
    const auto requestedSurface=args.extract("--surface");
    check(!requestedSurface || frame,"--surface requires --render-manifest");
    const auto reflectionCube=args.extract("--reflection-cube");
    check(!reflectionCube || (frame && !requestedSurface && args.count("--backend") && args.at("--backend")=="gpu" &&
        requested==domiro::RenderBackend::Vulkan),"reflection cube requires explicit offline Vulkan rendering");
    const auto sampleTime=args.extract("--sample-time");
    std::optional<double> sampleSeconds;
    if(sampleTime) {
        check(frame && !reflectionCube && args.count("--backend") && args.at("--backend")=="gpu",
              "--sample-time requires a GPU frame export");
        const auto raw=sampleTime.mapped().u8string();
        const auto* begin=reinterpret_cast<const char*>(raw.data());
        const auto* end=begin+raw.size();
        double t=0;
        const auto parsed=std::from_chars(begin,end,t);
        check(parsed.ec==std::errc{} && parsed.ptr==end && std::isfinite(t) && t>=0 && t<=5,
              "--sample-time requires seconds in [0,5]");
        sampleSeconds=t;
    }
    check((inspect||standalone)?args.size()==1:frame?args.size()==3&&args.count("--output")&&args.count("--backend"):args.size()==3&&args.count("--manifest")&&args.count("--run")&&args.count("--endpoint"),"expected a managed Run, --standalone, --render-manifest with --output and --backend, or --check-manifest");
    const Path supplied=std::filesystem::absolute(args.at(inspect?"--check-manifest":standalone?"--standalone":frame?"--render-manifest":"--manifest"));
    const Path manifest=std::filesystem::canonical(supplied);
    const auto bytes=manifestBytes(manifest);
    const auto m=domiro::Json::parse(bytes);const auto cfg=config(m);
    // Replacing the installed folder with a different project must not
    // transfer the user's login choice to that project.
    if(loginProject)check(loginProject.mapped()==Path(loginProjectKey(m.at("projectId").get_ref<const std::string&>())),
                          "login startup project ID mismatch");
    const bool validating=inspect||frame;
    auto shaders=m.contains("shaderPrograms")
        ? domiro::package_verification::readShaderPackage(supplied,bytes)
        : std::nullopt;
    const auto catalogue = !validating && !standalone ? domiro::package_verification::EngineCatalogue::required
                                                     : domiro::package_verification::EngineCatalogue::ifInstalled;
    auto web=domiro::package_verification::readWebPackage(supplied,bytes,catalogue);
    if(web&&frame)throw std::runtime_error("web surfaces require live desktop presentation");
    std::optional<domiro::AuthorizedBehavior> authorized;
    std::optional<std::string> validatedSource;
    std::optional<std::string_view> source;
    if(m.contains("behavior")){
        if(validating){validatedSource=domiro::package_verification::read(supplied,bytes);source=validatedSource.value();}
        else{authorized=domiro::AuthorizedBehavior::read(manifest,bytes);source=authorized.value().source();}
    }
    if(m.contains("nativeFrame") && (validating || source)){
        // Validate both sides of a mixed Run before either factory executes.
        domiro::NativeMotion::validate(supplied,bytes,source);
    }
    std::unique_ptr<domiro::RunRegistration> registration;
    if(standalone)registration=std::make_unique<domiro::RunRegistration>(m.at("projectId").get<std::string>());
    const auto uuid=(inspect||frame)?std::string("00000000-0000-0000-0000-000000000000"):standalone?registration->runId():args.at("--run").string();check(domiro::isUuid(uuid),"invalid Run ID");
    const auto scene=std::filesystem::canonical(manifest.parent_path()/"scene.tri");domiro::player::check(scene.parent_path()==manifest.parent_path()&&std::filesystem::is_regular_file(std::filesystem::symlink_status(manifest.parent_path()/"scene.tri")),"scene escapes package");
#ifdef _WIN32
    std::unique_ptr<domiro::player::ActionAudio> audio;
    if(m.contains("audio"))audio=std::make_unique<domiro::player::ActionAudio>(manifest.parent_path(),m);
#else
    check(!m.contains("audio"),"action audio requires Windows");
#endif
    domiro::player::Live live(manifest.parent_path(),m,cfg,shaders ? &*shaders : nullptr);
    if(web){
        if(!live.rich)throw std::runtime_error("web surfaces require a render scene");
        domiro::player::WebPages::validate(*web,live.rich->canvas,live.rich->scene);
    }
    if(m.contains("nativeFrame"))live.loadNativeQueryScopes(m.at("nativeFrame").at("modules"));
    shaders.reset(); // Scene owns parsed program bytes for the lifetime of the Run.
    live.manifestSnapshot=bytes;
    live.behaviorRunId=uuid;
    live.renderOptions.backend=requested;
    live.renderOptions.allow_software=allowSoftwareGl;
    live.renderOptions.allow_software_vulkan=allowSoftwareVulkan;
    if(live.particleSources.enabled() || m.contains("particleSources")){
        check(live.particleSources.enabled() && m.value("particleSources",false),
              "particleSources must match the sealed emitter inventory");
#ifndef DOMIRO_RENDER_VULKAN
        check(false,"joint-bound particle sources require a Vulkan-enabled Player");
#endif
        check(requested!=domiro::RenderBackend::OpenGL,"particle sources require Vulkan; OpenGL is not supported");
        live.renderOptions.backend=domiro::RenderBackend::Vulkan;
    }
    if(m.contains("environmentLighting")) {
        check(m.at("environmentLighting")==true && live.rich,"invalid packaged environment lighting");
        check(requested!=domiro::RenderBackend::OpenGL,"ambient environment and camera exposure require Vulkan");
        live.renderOptions.backend=domiro::RenderBackend::Vulkan;
    }
    if(live.rich&&std::any_of(live.rich->scene.materials.begin(),live.rich->scene.materials.end(),
                            [](const auto& material){return material.baked_diffuse;})) {
#ifndef DOMIRO_RENDER_VULKAN
        check(false,"baked diffuse GI requires a Vulkan-enabled Player");
#endif
        check(requested!=domiro::RenderBackend::OpenGL,"baked diffuse GI requires Vulkan");
        live.renderOptions.backend=domiro::RenderBackend::Vulkan;
    }
    if(live.rich&&!live.rich->scene.reflection_probes.empty()) {
#ifndef DOMIRO_RENDER_VULKAN
        check(false,"room reflections require a Vulkan-enabled Player");
#endif
        check(requested!=domiro::RenderBackend::OpenGL,"static room reflection probes require Vulkan");
        live.renderOptions.backend=domiro::RenderBackend::Vulkan;
    }
    if(live.rich&&domiro::has_skin_diffusion(live.rich->scene)) {
#ifndef DOMIRO_RENDER_VULKAN
        check(false,"spatial skin diffusion requires a Vulkan-enabled Player");
#endif
        check(requested!=domiro::RenderBackend::OpenGL,"spatial skin diffusion requires Vulkan");
        live.renderOptions.backend=domiro::RenderBackend::Vulkan;
    }
    if(live.rich&&domiro::has_shadow_composite(live.rich->scene)) {
#ifndef DOMIRO_RENDER_VULKAN
        check(false,"shadow compositing requires a Vulkan-enabled Player");
#endif
        check(requested!=domiro::RenderBackend::OpenGL,"shadow compositing requires Vulkan; OpenGL is not supported");
        live.renderOptions.backend=domiro::RenderBackend::Vulkan;
    }
    if(live.rich&&!live.rich->canvas.empty()) {
        const auto& canvas=live.rich->canvas;
        const bool nativeNodes=!validating&&!frame&&!canvas.nodes.empty();
        const bool legacyQuads=!canvas.quads_have_gl();
        if(nativeNodes || legacyQuads) {
            check(requested!=domiro::RenderBackend::OpenGL,nativeNodes?
                "native canvas_item UI nodes require Vulkan":"canvas_item quad package lacks OpenGL stages; rebuild it");
            live.renderOptions.backend=domiro::RenderBackend::Vulkan;
        }
    }
    const auto checkBindings = [&](const domiro::Json& request) {
        checkInputRoutes(live,m,request);
        if(!m.contains("interaction") && !m.contains("attachments") &&
           !m.contains("propertyClips") && !m.contains("scriptProperties")) return;
        // Motion is composed after socket transforms. Do not let a translated
        // source detach its accessory or let two systems position the target.
        const auto separate=[&](const domiro::Json& model){
            live.motion.hierarchy.forSubtree(model.get_ref<const std::string&>(),[&](std::string_view id){
                check(!live.scene.conflictsWithAttachmentWriter(id),"behavior position writer conflicts with rigid attachment");
                check(!live.properties.writes(id),"behavior position writer conflicts with property transform");
                if(m.contains("interaction")&&m.at("interaction").contains("grabs"))
                    for(const auto& g:m.at("interaction").at("grabs"))check(g.at("instance").get_ref<const std::string&>()!=id,"behavior position writer conflicts with grab");
            });
        };
        if(source){
            for(const auto& binding:request.at("behaviors")){
                if(binding.value("controller",false))continue;
                if(binding.contains("capabilities")&&binding.at("capabilities").value("positions",std::string{})=="read")continue;
                separate(binding.at("model")); for(const auto& ref:binding.at("refs"))separate(ref);
            }
        }
        if(m.contains("nativeFrame"))for(const auto& binding:m.at("nativeFrame").at("modules")){
            if(binding.value("controller",false))continue;
            if(!binding.contains("capabilities")||binding.at("capabilities").value("positions",std::string{})!="read")
                separate(binding.at("model"));
            for(const auto& ref:binding.at("refs"))if(ref.at("writable").get<bool>())separate(ref.at("model"));
        }
    };
    if(source || m.contains("nativeFrame")) checkBindings(source ? domiro::Json::parse(*source) : domiro::Json{});
    if(inspect){
        domiro::HostOptions opts;opts.expectedManifest=bytes;domiro::Host validate(uuid,manifest,std::move(opts));
        // Capability checks are against this binary and the actual parsed package.
        domiro::Json capabilities={{"format","domiro.player-check/1"},{"poseAssets",1},{"panelAssets",1},{"programPublisher",1},{"panelUpdates",1},{"cameras",1},{"renderScene",1},{"standaloneRegistration",1},{"behavior",1},{"nativeFrame",1},{"interaction",1}};
        capabilities["renderQuality"]=1;
        capabilities["panelScrollTree"]=1;
#if defined(DOMIRO_RENDER_VULKAN) || defined(DOMIRO_RENDER_OPENGL)
        capabilities["textureResidency"]=1;
        capabilities["qualityEffects"]=1;
#endif
        capabilities["inputComponents"]=1;
#ifdef _WIN32
        capabilities["actionAudio"]=1;
        capabilities["surfaceInput"]=1;
        capabilities["panelContent"]=1;
        capabilities["panelWindowChrome"]=1;
        capabilities["panelTransformTracks"]=1;
        capabilities["panelTransformModes"]=1;
        capabilities["embeddedOverlayPanel"]=1;
        capabilities["panelLocalPointer"]=1;
        capabilities["frameProfiler"]=1;
        capabilities["materialMask"]=1;
        capabilities["materialInteriorInk"]=1;
#endif
        capabilities["regularSurfacePanel"]=1;
        capabilities["skinnedNormals"]=1;
        capabilities["morphNormals"]=1;
        capabilities["jointInterpolation"]=1;
        capabilities["materialOutline"]=1;
        capabilities["multiSurface"]=1;
        capabilities["propertyClips"]=1;
        capabilities["cameraTracks"]=1;
        capabilities["scriptProperties"]=1;
        capabilities["applicationEventListeners"]=1;
        capabilities["shaderUniformBindings"]=1;
        capabilities["shaderHostUniformBindings"]=1;
#if defined(DOMIRO_RENDER_OPENGL) || defined(DOMIRO_RENDER_VULKAN)
        capabilities["materialShader"]=1;
#endif
#ifdef DOMIRO_RENDER_VULKAN
        capabilities["textureBlitShader"]=1;
        capabilities["environmentLighting"]=1;
        capabilities["skyShader"]=1;
        capabilities["fogShader"]=1;
        capabilities["particleShader"]=1;
        capabilities["particleSources"]=1;
#endif
#if defined(DOMIRO_RENDER_VULKAN) || defined(DOMIRO_RENDER_OPENGL)
        capabilities["canvasItemShader"]=1;
        capabilities["cameraPostProcess"]=1;
        capabilities["webSurfaces"]=1;
        capabilities["spatialWeb"]=1;
#endif
        capabilities["hierarchy"]=1;
        capabilities["modelLifecycle"]=1;
        // This binary understands the policy. Authenticated startup separately
        // checks the loaded component ABI before executing any binding.
        capabilities["readonlyBehavior"]=1;
        capabilities["mixedStep"]=1;
        capabilities["panelPresence"]=1;
        capabilities["attachments"]=1;
        capabilities["directExecution"]=1;
        capabilities["loginStartupSettings"]=1;
        capabilities["nativeFrameCapabilities"]=1;
        capabilities["nativeFrameBindings"]=1;
#ifdef _WIN32
        capabilities["windowedStandalone"]=1;
        capabilities["explicitReleaseRun"]=1;
#endif
        capabilities["clipTransport"]=1;
        capabilities["instanceMaterial"]=1;
        capabilities["poseControls"]=1;
        capabilities["jointChains"]=1;
        capabilities["jointChainSprings"]=1;
        if(domiro::capabilities().value("nativeFrameActions",0)==1)capabilities["nativeFrameActions"]=1;
        if(domiro::capabilities().value("nativeFrameEvents",0)==1)capabilities["nativeFrameEvents"]=1;
        if(domiro::capabilities().value("scopedEvents",0)==1)capabilities["scopedEvents"]=1;
        if(domiro::capabilities().value("gripEvents",0)==1)capabilities["gripEvents"]=1;
        if(domiro::capabilities().value("clipMarkerActions",0)==1)capabilities["clipMarkerActions"]=1;
        std::cout<<capabilities.dump()<<'\n';return 0;
    }
    if(frame){
        const auto backend=args.at("--backend");check(backend=="cpu"||backend=="gpu","bad render backend");check(backend=="gpu"||!live.rich,"lit scene requires GPU");
        const auto out=args.at("--output");check(!std::filesystem::exists(out),"frame output exists");
        if(sampleSeconds && live.rich) {
            live.rich->scene.shader_time=static_cast<float>(*sampleSeconds);
            live.rich->scene.particle_tick=static_cast<std::uint32_t>(*sampleSeconds*domiro::particle_hz);
        }
        if(reflectionCube) {
#ifdef DOMIRO_RENDER_VULKAN
            check(bool(live.rich),"reflection capture requires an AppPack GPU scene");
            const auto origin=reflectionCube.mapped().u8string();
            domiro::player::bake_reflection_cube(live.rich->scene,live.renderOptions,
                {reinterpret_cast<const char*>(origin.data()),origin.size()},out);
            return 0;
#else
            check(false,"reflection capture requires a Vulkan-enabled Player");
#endif
        }
        domiro::RenderDevice device;
        const Surface* selected=&cfg;
        if(requestedSurface) {
            const auto name=requestedSurface.mapped().u8string();
            const std::string_view id(reinterpret_cast<const char*>(name.data()),name.size());
            if(id!=cfg.id) {
                const auto it=std::find_if(cfg.secondary.begin(),cfg.secondary.end(),[&](const auto& s){return s.id==id;});
                check(it!=cfg.secondary.end(),"unknown frame export surface");
                selected=&*it;
            }
        }
        domiro::write_tga(out,live.drawView(*selected,selected->width,selected->height,backend=="gpu",true,&device));
        if(backend=="gpu")std::cerr<<domiro::format_render_device(device);
        return 0;
    }
    if(web){
        live.web=std::make_unique<domiro::player::WebPages>(*web,live.rich->canvas,live.rich->scene);
        live.inputSurfaces.insert(live.primary.id);
    }
    if(authorized)live.mountBehavior(authorized->source(),authorized->paired(),m.contains("nativeFrame"),&authorized->component());
    if(m.contains("nativeFrame")){
        live.nativeMotion=std::make_unique<domiro::NativeMotion>(manifest,bytes,source);
        live.bindNativeProperties();
        live.bindNativeQueries();
        live.mountNativeEvents(m);
        if(live.behavior)live.mixed=std::make_unique<domiro::MixedStep>(*live.nativeMotion,*live.behavior,
            [&live](bool success) noexcept {live.finishScriptProperties(success);});
        live.startMotionClock();
    }
    source.reset();authorized.reset();
    live.registration=registration.get();
#ifdef _WIN32
    if(audio){
        if(audio->open()){
            audio->view(live.currentCamera(cfg));
            live.audioPhase=[&](std::string_view type,const domiro::Json& data){audio->phase(type,data);};
            live.audioView=[&](const domiro::Camera* c){audio->view(c);};
        }else std::cerr<<"domiro-player: audio device unavailable; continuing silently\n";
    }
#endif
    return present(manifest,standalone?registration->endpoint():args.at("--endpoint"),uuid,cfg,live);
}catch(const std::exception& e){std::cerr<<"domiro-player: "<<e.what()<<'\n';return 1;}}
}
#ifdef _WIN32
namespace {
// GUI processes inherit redirected pipes/files, but aren't attached to a
// console. Only explicit CLI operations may borrow the caller's terminal.
void useCallerTerminal() {
    if(!AttachConsole(ATTACH_PARENT_PROCESS))return;
    const auto connect=[](FILE* stream,DWORD id,const wchar_t* device,const wchar_t* mode) {
        const int fd=_fileno(stream);
        DWORD consoleMode;
        // Never replace redirected files or pipes.
        if(fd>=0)return;
        if(!GetConsoleMode(GetStdHandle(id),&consoleMode))return;
        _wfreopen(device,mode,stream);
    };
    connect(stdout,STD_OUTPUT_HANDLE,L"CONOUT$",L"w");
    connect(stderr,STD_ERROR_HANDLE,L"CONOUT$",L"w");
}
}
int wmain(int argc,wchar_t** argv){
    if(argc>1){
        const std::wstring_view mode(argv[1]);
        if(mode!=L"--standalone"&&mode!=L"--manifest"&&mode!=L"--startup-settings")useCallerTerminal();
    }
    return start(argc,argv);
}
#else
int main(int argc,char** argv){return start(argc,argv);}
#endif
