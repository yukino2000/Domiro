#include "render.hpp"
#include "gpu.hpp"
#include "scene.hpp"
#include "package_verification.hpp"

#include <exception>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {

template<class Char>
int parse_extent(std::basic_string_view<Char> text) {
    int size = 0;
    for (const auto c : text) {
        if (c < '0' || c > '9' || size > (domiro::max_extent - (c - '0')) / 10) {
            throw std::runtime_error("width and height must be integers from 1 to 8192");
        }
        size = size * 10 + (c - '0');
    }
    if (size == 0) {
        throw std::runtime_error("width and height must be integers from 1 to 8192");
    }
    return size;
}

#ifdef _WIN32
using Arg = wchar_t;
#define ARG(text) L##text
#else
using Arg = char;
#define ARG(text) text
#endif

int usage() {
    std::cerr << "Usage: domiro-render [--gpu] <input> <output.tga> [width height]\n"
              << "       domiro-render [--gpu] --show <input> [width height]\n"
              << "       domiro-render --gpu --scene <scene.draw> <output.tga> [width height]\n"
              << "       domiro-render --gpu-info [--gpu-backend auto|vulkan|opengl]\n"
              << "Default: CPU reference. --gpu selects hardware Vulkan first, with OpenGL fallback only\n"
              << "when Vulkan is unavailable. Use --gpu-backend vulkan or opengl to disable fallback.\n"
              << "Software: --allow-software-gl; --allow-software-vulkan (requires explicit Vulkan).\n"
              << "Raw local GLSL (OpenGL only): --trusted-shaders <vertex.glsl> <fragment.glsl>.\n"
              << "Packaged shaders: --gpu --scene <package/scene.render> <output.tga> (reads the adjacent manifest).\n"
              << "Shader inputs: location 0 normalized vec3 position, location 1 vec3 face normal.\n"
              << "Fragment output: location 0 straight RGBA. Nearest fragment wins; no layer blending.\n"
              << "Only use trusted local GLSL; native driver execution is not sandboxed.\n";
    return 2;
}

int run(int argc, Arg** argv) {
    bool gpu = false, show = false, lit_scene = false, info = false, backend_set = false;
    domiro::RenderOptions options;
    int pos = 1;
    for (; pos < argc; ++pos) {
        const std::basic_string_view<Arg> arg{argv[pos]};
        if (arg == ARG("--")) {
            ++pos;
            break;
        }
        if (arg == ARG("--gpu") && !gpu) gpu = true;
        else if (arg == ARG("--show") && !show) show = true;
        else if (arg == ARG("--scene") && !lit_scene) lit_scene = true;
        else if (arg == ARG("--gpu-info") && !info) info = true;
        else if (arg == ARG("--gpu-backend") && !backend_set) {
            if (argc - pos < 2) return usage();
            options.backend = domiro::parse_render_backend(std::filesystem::path(argv[++pos]).string());
            backend_set = true;
        } else if (arg == ARG("--allow-software-gl") && !options.allow_software) options.allow_software = true;
        else if (arg == ARG("--allow-software-vulkan") && !options.allow_software_vulkan) options.allow_software_vulkan = true;
        else if (arg == ARG("--trusted-shaders") && options.vertex_shader.empty()) {
            if (argc - pos < 3) return usage();
            options.vertex_shader = argv[++pos];
            options.fragment_shader = argv[++pos];
            if (options.vertex_shader.empty() || options.fragment_shader.empty()) return usage();
        } else if (arg.size() >= 2 && arg.substr(0, 2) == ARG("--")) return usage();
        else break;
    }
    if (info) {
        if (pos != argc || gpu || show || lit_scene || !options.vertex_shader.empty()) return usage();
        std::cout << domiro::format_render_device(domiro::query_render_device(options));
        return 0;
    }
    if (!gpu && (backend_set || options.allow_software || options.allow_software_vulkan ||
                 !options.vertex_shader.empty() || lit_scene)) return usage();
    if (lit_scene && !options.vertex_shader.empty()) return usage();
    const int required = show ? 1 : 2;
    const int remaining = argc - pos;
    if (remaining != required && remaining != required + 2) return usage();
    const int width = remaining > required ? parse_extent(std::basic_string_view<Arg>{argv[pos + required]})
                                          : domiro::default_extent;
    const int height = remaining > required ? parse_extent(std::basic_string_view<Arg>{argv[pos + required + 1]})
                                           : domiro::default_extent;
    if (static_cast<std::uint64_t>(width) * height > domiro::max_pixels) {
        throw std::runtime_error("image exceeds the 16777216-pixel limit");
    }
#ifndef DOMIRO_RENDER_WINDOW
    if (show) {
        throw std::runtime_error("native window presentation is not built for this platform; use TGA output");
    }
#endif
    domiro::RenderDevice device;
    const auto frame = [&]() {
        if (lit_scene) {
            const auto path = std::filesystem::absolute(argv[pos]);
            std::optional<domiro::package_verification::ShaderPackage> shaders;
            if (path.filename() == "scene.render") {
                const auto manifest = path.parent_path() / "app.manifest.json";
                if (std::filesystem::exists(std::filesystem::symlink_status(manifest)))
                    shaders = domiro::package_verification::readShaderPackageFile(manifest);
            }
            const auto asset = shaders ? domiro::read_scene(path, &shaders->programs, shaders->scene) : domiro::read_scene(path);
            if (asset.canvas.quads.empty()) return domiro::render_gpu(asset.scene,width,height,options,asset.camera,&device);
            auto selected=options;
            if (!asset.canvas.quads_have_gl()) {
                if (selected.backend==domiro::RenderBackend::OpenGL)
                    throw std::invalid_argument("canvas_item quad package lacks OpenGL stages; rebuild it");
                selected.backend=domiro::RenderBackend::Vulkan;
            }
            domiro::ViewportLayers layers;
            for (const auto& q:asset.canvas.quads) {
                auto item=domiro::canvas_scene::snapshot(q,asset.scene.shader_globals);
                bool reserved=false;
                if(shaders) for(const auto& [camera,post]:shaders->cameraEffects) {
                    if(q.id!=post)continue;
                    reserved=true;
                    if(camera==shaders->primaryCamera){
                        item.transform={1,0,0,1,0,0};
                        item.projection={};
                        item.clip.reset();
                        item.size={float(width),float(height)};
                        layers.post.push_back(std::move(item));
                    }
                }
                if(!reserved) layers.hud.push_back(std::move(item));
            }
            selected.viewport_layers=&layers;
            return domiro::render_gpu(asset.scene,width,height,selected,asset.camera,&device);
        }
        const auto triangles = domiro::read_triangles(argv[pos]);
        if (gpu) return domiro::render_gpu(triangles, width, height, options, &device);
        return domiro::render(triangles, width, height);
    }();
#ifdef DOMIRO_RENDER_WINDOW
    if (show) {
        if (gpu) std::cerr << domiro::format_render_device(device);
        domiro::show_window(frame);
        return 0;
    }
#endif
    domiro::write_tga(argv[pos + 1], frame);
    if (gpu) std::cerr << domiro::format_render_device(device);
    return 0;
}

} // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t** argv) {
#else
int main(int argc, char** argv) {
#endif
    try {
        return run(argc, argv);
    } catch (const std::exception& error) {
        std::cerr << "domiro-render: " << error.what() << '\n';
        return 1;
    }
}
