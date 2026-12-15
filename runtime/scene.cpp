#include "scene.hpp"
#include "scene_shader_asset.hpp"
#include "scene_particle_wire.hpp"
#include "particle_collision_model.hpp"
#include "scene_particle_visual.hpp"
#include "scene_shader_texture.hpp"
#include "scene_texture_residency.hpp"
#include "scene_stencil.hpp"
#include "scene_indexed.hpp"
#include "../js-host/behavior_digest.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <fstream>
#include <stdexcept>
#include <set>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace domiro {
namespace {

void require(bool valid, const char* error) {
    if (!valid) throw std::runtime_error(error);
}
class SceneSnapshotBuffer final : public std::streambuf {
public:
    explicit SceneSnapshotBuffer(std::string_view bytes) {
        // The get area is read-only; no put area is supplied.
        if (!bytes.empty()) {
            auto* start=const_cast<char*>(bytes.data());
            setg(start,start,start+bytes.size());
        }
    }
};
bool next_line(std::istream& input, std::string& text, std::size_t limit = 1024) {
    // One extra byte for CRLF, one for the terminator.
    char buffer[2048 + 2];
    if (!input.getline(buffer, static_cast<std::streamsize>(limit + 2))) {
        if (input.eof() && !input.bad() && input.gcount() == 0) return false;
        throw std::runtime_error("unreadable scene line or line exceeds byte limit");
    }
    const auto size = static_cast<std::size_t>(input.gcount()) - (input.eof() ? 0 : 1);
    text.assign(buffer, size);
    if (!text.empty() && text.back() == '\r') text.pop_back();
    require(text.size() <= limit, "line exceeds scene byte limit");
    require(std::all_of(text.begin(), text.end(), [](unsigned char c) { return c == '\t' || (c >= 32 && c <= 126); }),
            "scene must be ASCII text");
    return true;
}

std::filesystem::path texture_path(const std::filesystem::path& root, std::string_view token) {
    require(!token.empty() && token.front() != '/' && token.back() != '/' && token.find("//") == token.npos,
            "texture path must be slash-delimited and relative");
    for (const char c : token) {
        require((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                c == '/' || c == '_' || c == '-' || c == '.', "texture path contains unsupported characters");
    }
    const std::filesystem::path relative{token};
    for (const auto& part : relative) require(part != "." && part != "..", "texture path cannot contain dot segments");
    auto result = std::filesystem::canonical(root / relative);
    const auto mismatch = std::mismatch(root.begin(), root.end(), result.begin(), result.end());
    require(mismatch.first == root.end() && std::filesystem::is_regular_file(result), "texture escapes scene root or is not a regular file");
    return result;
}

SceneTexture read_texture(std::istream& input, std::uint64_t& remaining) {
    std::array<unsigned char, 18> h{};
    require(bool(input.read(reinterpret_cast<char*>(h.data()), h.size())), "invalid TGA texture header");
    const int w = h[12] | h[13] << 8, height = h[14] | h[15] << 8;
    require(h[1] == 0 && (h[2] == 2 || h[2] == 10) && (h[16] == 24 || h[16] == 32) &&
            (h[17] == 0x20 || (h[16] == 32 && h[17] == 0x28)),
            "texture must be raw or RLE top-left BGR24 or BGRA32 TGA");
    require(w > 0 && height > 0 && w <= max_texture_extent && height <= max_texture_extent, "invalid texture extent");
    const auto size = static_cast<std::size_t>(w) * height;
    require(size <= remaining, "scene exceeds texture pixel budget");
    remaining -= size;
    input.ignore(h[0]);
    SceneTexture texture{w, height, std::vector<Pixel>(size)};
    if (h[2] == 10) {
        // Type 10 packets contain 1..128 pixels. Reject row overflow before
        // touching the destination, even when the packet fits the entire image.
        const auto stride = h[16] / 8;
        std::array<unsigned char, 128 * 4> packet;
        for (int y = 0; y < height; ++y) {
            auto* out = texture.pixels.data() + y * w;
            for (int x = 0; x < w;) {
                const auto tag = input.get();
                require(tag != std::istream::traits_type::eof(), "truncated TGA packet");
                const int count = (tag & 127) + 1;
                require(count <= w - x, "TGA packet crosses scanline");
                const bool repeat = (tag & 128) != 0;
                require(bool(input.read(reinterpret_cast<char*>(packet.data()), (repeat ? 1 : count) * stride)),
                        "truncated TGA packet pixels");
                const auto pixel = [&](int i) {
                    const auto* p = packet.data() + i * stride;
                    return Pixel{p[0], p[1], p[2], static_cast<unsigned char>(h[17] == 0x28 ? p[3] : 255)};
                };
                if (repeat) std::fill_n(out + x, count, pixel(0));
                else for (int i = 0; i < count; ++i) out[x + i] = pixel(i);
                x += count;
            }
        }
    } else if (h[16] == 32) {
        require(bool(input.read(reinterpret_cast<char*>(texture.pixels.data()), static_cast<std::streamsize>(size * 4))),
                "truncated BGRA texture");
        if (h[17] == 0x20) for (auto& p : texture.pixels) p.a = 255;
    } else {
        std::vector<unsigned char> row(static_cast<std::size_t>(w) * 3);
        for (int y = 0; y < height; ++y) {
            require(bool(input.read(reinterpret_cast<char*>(row.data()), static_cast<std::streamsize>(row.size()))), "truncated BGR texture");
            for (int x = 0; x < w; ++x) texture.pixels[y * w + x] = {row[x*3], row[x*3+1], row[x*3+2], 255};
        }
    }
    return texture;
}

SceneTexture read_texture(const std::filesystem::path& path, std::uint64_t& remaining) {
    std::ifstream input(path, std::ios::binary);
    return read_texture(input,remaining);
}

SceneTexture read_hashed_texture(const std::filesystem::path& root, std::string_view name,
                                 std::uint64_t& remaining, bool diffuse) {
    require(name.size()==76 && name.substr(0,8)=="texture-" && name.substr(72)==".tga" &&
            name.substr(8,64).find_first_not_of("0123456789abcdef")==name.npos,
            diffuse ? "expected a content-addressed baked GI TGA" : "expected a content-addressed camera-resident TGA");
    const auto path=root/std::filesystem::path(name);
    require(std::filesystem::is_regular_file(std::filesystem::symlink_status(path)),
            "hashed TGA must be a regular package file");
    const auto len=std::filesystem::file_size(path);
    const auto extent=diffuse?64:max_resident_texture_extent;
    const auto cap=std::uint64_t(extent)*extent*4+(diffuse?18:65536);
    require(len>=18 && len<=cap,"hashed TGA exceeds its byte budget");
    std::string bytes(static_cast<std::size_t>(len),'\0');
    std::ifstream input(path,std::ios::binary);
    require(bool(input.read(bytes.data(),static_cast<std::streamsize>(len))) && input.peek()==EOF,
            "hashed TGA changed during loading");
    require(behavior::sha256(bytes.data(),bytes.size())==name.substr(8,64),
            diffuse ? "baked GI TGA SHA-256 mismatch" : "camera-resident TGA SHA-256 mismatch");
    SceneSnapshotBuffer buffer(bytes);
    std::istream sealed(&buffer);
    auto texture=read_texture(sealed,remaining);
    require(std::max(texture.width,texture.height)<=extent,"hashed TGA exceeds its extent budget");
    if (diffuse) {
        require(bytes[0]==0 && bytes[2]==2 && static_cast<unsigned char>(bytes[16])==32 &&
            static_cast<unsigned char>(bytes[17])==0x28 && len==18+4*texture.pixels.size(),"invalid baked GI RGBE TGA");
        require(std::none_of(texture.pixels.begin(),texture.pixels.end(),[](auto p) {
            const auto max_rgb=std::max({p.r,p.g,p.b});
            return p.a ? !max_rgb || std::ldexp(float(max_rgb),int(p.a)-136)>65504 : max_rgb!=0;
        }),"invalid baked GI RGBE irradiance");
        texture.diffuse_bake=true;
    } else {
        texture.camera_resident=true;
        texture.resident_mips=build_resident_mips(texture);
    }
    return texture;
}

template<class T> T read_scalar(std::string_view& line) {
    const auto first_field = line.find_first_not_of(" \t");
    require(first_field != line.npos, "missing field");
    line.remove_prefix(first_field);
    const auto field = line.substr(0, line.find_first_of(" \t"));
    line.remove_prefix(field.size());
    if constexpr (std::is_same_v<T, std::string_view>) {
        return field;
    } else {
        const auto* first = field.data();
        const auto* last = first + field.size();
        if (*first == '+') {
            ++first;
            require(first != last && *first != '-', "malformed numeric field");
        }
        T value{};
        const auto parsed = std::from_chars(first, last, value);
        require(parsed.ec == std::errc{} && parsed.ptr == last, "malformed numeric field");
        return value;
    }
}
float real(std::string_view& line) {
    const auto value = read_scalar<float>(line);
    require(std::isfinite(value), "non-finite float");
    return value;
}
Vec3 vec(std::string_view& line) { return {real(line), real(line), real(line)}; }

bool valid_light_id(std::string_view bytes) {
    const auto trim_space=[](std::uint32_t cp) {
        return cp==0x20 || cp==0xa0 || cp==0x1680 || (cp>=0x2000 && cp<=0x200a) ||
            cp==0x2028 || cp==0x2029 || cp==0x202f || cp==0x205f || cp==0x3000 || cp==0xfeff;
    };
    for (std::size_t i=0;i<bytes.size();) {
        const bool first=i==0;
        const auto b=static_cast<unsigned char>(bytes[i++]);
        const unsigned width=b<0x80?1:b>=0xc2&&b<=0xdf?2:b>=0xe0&&b<=0xef?3:b>=0xf0&&b<=0xf4?4:0;
        if (!width || width-1>bytes.size()-i) return false;
        std::uint32_t cp=width==1?b:b&((1u<<(7-width))-1u);
        for (unsigned j=1;j<width;++j) {
            const auto continuation=static_cast<unsigned char>(bytes[i++]);
            if ((continuation&0xc0)!=0x80) return false;
            cp=(cp<<6)|(continuation&0x3f);
        }
        constexpr std::uint32_t shortest[]{0,0,0x80,0x800,0x10000};
        if (cp<shortest[width] || cp>0x10ffff || (cp>=0xd800 && cp<=0xdfff) || cp<0x20 || cp==0x7f ||
            ((first || i==bytes.size()) && trim_space(cp))) return false;
    }
    return !bytes.empty();
}

void read_camera_lens(Camera& camera, std::string_view& line) {
    const auto kind = read_scalar<std::string_view>(line);
    require(kind == "ortho" || kind == "perspective", "expected ortho or perspective camera");
    camera.projection = kind == "ortho" ? ProjectionKind::orthographic : ProjectionKind::perspective;
    camera.eye = vec(line); camera.target = vec(line); camera.up = vec(line);
    const double size = read_scalar<double>(line);
    if (kind == "ortho") camera.ortho_height = size;
    else camera.fov_y_degrees = size;
    camera.near_plane = read_scalar<double>(line);
    camera.far_plane = read_scalar<double>(line);
}

template<class Enum, std::size_t N>
Enum read_sampler_field(std::string_view& line, const std::array<std::string_view, N>& names, const char* error) {
    static_assert(N == static_cast<std::size_t>(Enum::count));
    const auto token = read_scalar<std::string_view>(line);
    const auto found = std::find(names.begin(), names.end(), token);
    require(found != names.end(), error);
    return static_cast<Enum>(found - names.begin());
}

BaseSampler read_base_sampler(std::string_view& line) {
    constexpr std::array<std::string_view, 3> wrap{"repeat", "mirroredRepeat", "clampToEdge"};
    constexpr std::array<std::string_view, 6> min_filter{"nearest", "linear", "nearestMipmapNearest",
        "linearMipmapNearest", "nearestMipmapLinear", "linearMipmapLinear"};
    constexpr std::array<std::string_view, 2> mag_filter{"nearest", "linear"};
    return {
        read_sampler_field<SamplerWrap>(line, wrap, "invalid BASE_SAMPLER wrapS"),
        read_sampler_field<SamplerWrap>(line, wrap, "invalid BASE_SAMPLER wrapT"),
        read_sampler_field<SamplerMin>(line, min_filter, "invalid BASE_SAMPLER minFilter"),
        read_sampler_field<SamplerMag>(line, mag_filter, "invalid BASE_SAMPLER magFilter"),
    };
}

FragmentOp fragment_op(std::string_view name) {
    using Op = FragmentOp;
    constexpr std::pair<std::string_view, Op> ops[] = {
        {"baseColor", Op::base_color}, {"directLight", Op::direct_light}, {"bakedLight", Op::baked_light},
        {"normal", Op::normal}, {"constant", Op::constant}, {"add", Op::add}, {"mul", Op::mul},
        {"mix", Op::mix}, {"clamp", Op::clamp},
    };
    for (const auto& [key, op] : ops) if (key == name) return op;
    throw std::invalid_argument("unknown fragment opcode");
}

void read_fragment(std::string_view& line, std::vector<FragmentNode>& nodes) {
    const int count = read_scalar<int>(line);
    require(count >= 1 && count <= static_cast<int>(max_fragment_nodes), "fragment program must contain 1 to 16 nodes");
    nodes.reserve(static_cast<std::size_t>(count));
    for (int i = 0; i < count; ++i) {
        FragmentNode node{fragment_op(read_scalar<std::string_view>(line))};
        if (node.op == FragmentOp::constant) node.literal = vec(line);
        for (int k = 0; k < fragment_arity(node.op); ++k) node.refs[k] = read_scalar<int>(line);
        nodes.push_back(node);
    }
    validate_fragment_program(nodes);
}

} // namespace

SceneAsset read_scene(const std::filesystem::path& path,
                      const AuthorizedShaderAssets* authorized_shaders,
                      std::optional<std::string_view> verified_scene, std::shared_ptr<const packed::Geometry> geometry) {
    require(!authorized_shaders || verified_scene.has_value(),"authorized shader programs require exact scene bytes");
    std::ifstream file;
    SceneSnapshotBuffer buffer(verified_scene.value_or(std::string_view{}));
    std::istream snapshot(&buffer);
    if (!verified_scene) {
        file.open(path,std::ios::binary);
        require(bool(file),"cannot open scene input");
    }
    auto& input=verified_scene?snapshot:static_cast<std::istream&>(file);
    std::string text;
    require(next_line(input, text) &&
            (text == "DOMIRO_SCENE 1" || text == "DOMIRO_SCENE 2" ||
             text == "DOMIRO_SCENE 3" || text == "DOMIRO_SCENE 4" || text == "DOMIRO_SCENE 5" ||
             text == "DOMIRO_SCENE 6" || text == "DOMIRO_SCENE 7" || text == "DOMIRO_SCENE 8" ||
             text == "DOMIRO_SCENE 9" || text == "DOMIRO_SCENE 10" || text == "DOMIRO_SCENE 11" ||
             text == "DOMIRO_SCENE 12" || text == "DOMIRO_SCENE 13" || text == "DOMIRO_SCENE 14" ||
             text == "DOMIRO_SCENE 15" || text == "DOMIRO_SCENE 16" || text == "DOMIRO_SCENE 17" ||
             text == "DOMIRO_SCENE 18" || text == "DOMIRO_SCENE 19"),
            "unsupported DOMIRO_SCENE version (expected 1 through 19)");
    const bool scene_v19 = text == "DOMIRO_SCENE 19";
    const bool scene_v18 = scene_v19 || text == "DOMIRO_SCENE 18";
    const bool scene_v17 = scene_v18 || text == "DOMIRO_SCENE 17";
    const bool scene_v16 = scene_v17 || text == "DOMIRO_SCENE 16";
    const bool scene_v15 = scene_v16 || text == "DOMIRO_SCENE 15";
    const bool scene_v14 = scene_v15 || text == "DOMIRO_SCENE 14";
    const bool scene_v13 = scene_v14 || text == "DOMIRO_SCENE 13";
    const bool scene_v12 = scene_v13 || text == "DOMIRO_SCENE 12";
    const bool scene_v11 = scene_v12 || text == "DOMIRO_SCENE 11";
    const bool scene_v10 = scene_v11 || text == "DOMIRO_SCENE 10";
    const bool shader_hosts = scene_v10 || text == "DOMIRO_SCENE 9";
    const bool multiple_lights = text != "DOMIRO_SCENE 1";
    const bool shader_models = shader_hosts || text == "DOMIRO_SCENE 8";
    const bool material_shader = shader_models || text == "DOMIRO_SCENE 7";
    const bool material_v6 = material_shader || text == "DOMIRO_SCENE 6";
    const bool material_extensions = material_v6 || text == "DOMIRO_SCENE 5";
    const bool authored_fragment = material_extensions || text == "DOMIRO_SCENE 4";
    const bool authored_toon = authored_fragment || text == "DOMIRO_SCENE 3";
    const auto root = std::filesystem::canonical(std::filesystem::absolute(path).parent_path());
    SceneAsset asset;
    auto& scene = asset.scene;
    bool camera_seen = false, light_seen = false;
    auto remaining = max_scene_texture_pixels;
    bool camera_mask_seen = false;
    bool camera_exposure_seen = false;
    std::size_t camera_pixels = 0;
    std::set<std::string> camera_texture_ids;
    std::set<std::size_t> used_camera_textures;
    std::map<std::string_view,ShaderProgram> shader_cache;
    std::set<std::string_view> consumed_authorized;
    std::vector<bool> sealed_textures;
    std::set<std::string> resident_digests;
    std::size_t particle_visual_triangles = 0;
    const auto load_authorized = [&](std::string_view name) -> const AuthorizedShaderAssets::value_type& {
        require(authorized_shaders, "authored GPU shader programs require package authorization");
        const auto asset = authorized_shaders->find(name);
        require(asset != authorized_shaders->end(), "artifact not in authorized package snapshot");
        consumed_authorized.insert(asset->first);
        return *asset;
    };
    const auto load_shader = [&](std::string_view name, ShaderMode expected) -> const ShaderProgram& {
        const auto& [stable, bytes] = load_authorized(name);
        auto item=shader_cache.find(stable);
        if (item==shader_cache.end()) {
            require(shader_cache.size()<max_scene_shaders,"too many scene shader programs");
            item=shader_cache.emplace(stable,shader_asset::read(stable,bytes,expected)).first;
        }
        require(item->second.code->mode == expected, "shader artifact has a different host mode");
        return item->second;
    };
    std::map<std::string_view,std::shared_ptr<const CanvasProgram>> canvas_programs;
    std::map<int,std::shared_ptr<const Frame>> canvas_textures;
    bool canvas_projection=false;
    std::set<std::string> canvas_light_names;
    const auto canvas_texture=[&](int index) {
        require(static_cast<std::size_t>(index)<sealed_textures.size() && sealed_textures[index],
            "canvas texture must reference a prior sealed texture");
        if (const auto it=canvas_textures.find(index);it!=canvas_textures.end()) return it->second;
        const auto& texture=scene.textures[index];
        return canvas_textures.emplace(index,std::make_shared<const Frame>(
            Frame{texture.width,texture.height,texture.pixels})).first->second;
    };
    bool indexed=false;
    packed::Draws draws;
    for (std::size_t number = 2;; ++number) {
        try {
            if (!next_line(input, text, scene_v13 ? 4096 : authored_fragment ? 2048 : 1024)) break;
            std::string_view line(text);
            const auto tag = read_scalar<std::string_view>(line);
            if (tag == "ambient" || tag == "camera_ambient") {
                auto& target = tag == "ambient" ? scene.ambient : asset.camera.ambient;
                require(shader_hosts && !target && (tag == "ambient" || camera_seen), "unexpected or duplicate ambient record");
                const auto enabled = read_scalar<std::string_view>(line);
                const auto source = read_scalar<std::string_view>(line);
                require((enabled=="0" || enabled=="1") && (source=="color" || source=="sky"), "invalid ambient mode");
                target = AmbientEnvironment{enabled=="1", source=="sky" ? AmbientSource::Sky : AmbientSource::Color,
                    vec(line), real(line)};
                require(target->valid(), "invalid ambient color or intensity");
                if (tag == "ambient" && line.find_first_not_of(" \t") != line.npos) {
                    require(read_scalar<std::string_view>(line) == "INHERITED", "invalid ambient provenance");
                    scene.ambient_inherited = true;
                }
            } else if (tag == "shader_global") {
                require(shader_hosts && authorized_shaders && scene.shader_globals.size()<128,
                        "shader globals require an authorized DOMIRO_SCENE 9 package (limit 128)");
                const auto name=read_scalar<std::string_view>(line);
                constexpr std::string_view alpha="ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_",
                                           alnum="ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_0123456789";
                require(!name.empty() && name.size()<=96 && alpha.find(name.front())!=alpha.npos &&
                        name.find_first_not_of(alnum)==name.npos &&
                        (scene.shader_globals.empty() || scene.shader_globals.back().name<name),
                        "shader global names must be valid, unique and sorted");
                ShaderUniform u{std::string(name),1,ShaderUniformScope::Global,{}};
                shader_asset::uniform_type(u,read_scalar<std::string_view>(line));
                u.value=shader_asset::uniform_value(line,u);
                scene.shader_globals.push_back(std::move(u));
            } else if (tag == "reflection_probe") {
                require(scene_v15 && scene.reflection_probes.size()<max_room_reflections,"invalid static reflection probe declaration");
                const auto id=read_scalar<std::string_view>(line);
                constexpr std::string_view alpha="ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
                require(!id.empty() && id.size()<=64 && alpha.find(id.front())!=alpha.npos &&
                    id.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-")==id.npos &&
                    std::none_of(scene.reflection_probes.begin(),scene.reflection_probes.end(),[&](const auto& p){return id==p.id;}),
                    "invalid or duplicate reflection probe ID");
                const auto lower=vec(line),upper=vec(line);
                require(lower.x<upper.x && lower.y<upper.y && lower.z<upper.z,"invalid reflection probe bounds");
                const auto tex=read_scalar<std::size_t>(line);
                require(tex<sealed_textures.size() && sealed_textures[tex] && scene.textures[tex].width==room_reflection_tile &&
                    scene.textures[tex].height==room_reflection_tile*room_reflection_levels,"invalid sealed room reflection atlas");
                scene.reflection_probes.push_back({std::string(id),lower,upper,tex});
            } else if (tag == "fog_volume") {
                require(shader_hosts,"fog_volume requires DOMIRO_SCENE 9");
                read_fog_record(scene.fog,line,load_shader);
            } else if (tag == "particles") {
                require(shader_hosts && scene.particles.size() < max_particle_emitters,
                        "particles require DOMIRO_SCENE 9 and support at most eight emitters");
                auto particle = read_particle_emitter(line,read_scalar<std::string_view>,load_shader,
                                                      read_scalar<std::uint32_t>,real);
                require(std::none_of(scene.particles.begin(),scene.particles.end(),
                                     [&](const auto& other) { return other.id == particle.id; }),
                        "duplicate particle emitter id");
                scene.particles.push_back(std::move(particle));
            } else if (tag == "particle_collision" || tag == "particle_collider" || tag == "particle_attractor") {
                require(shader_hosts,"particle fields require DOMIRO_SCENE 9");
                const auto id = read_scalar<std::string_view>(line);
                auto emitter = std::find_if(scene.particles.begin(),scene.particles.end(),
                                            [&](const auto& p) { return p.id == id; });
                require(emitter != scene.particles.end(),"particle field references an undeclared emitter");
                read_particle_field_record(*emitter,tag,line,read_scalar<std::string_view>,real);
            } else if (tag == "particle_model_collider") {
                require(shader_hosts && authorized_shaders && verified_scene,"model collision requires an authenticated scene");
                const auto emitter_id=read_scalar<std::string_view>(line), instance=read_scalar<std::string_view>(line);
                const auto e=std::find_if(scene.particles.begin(),scene.particles.end(),[&](const auto& p){return p.id==emitter_id;});
                const auto mode=read_scalar<std::uint32_t>(line);
                require(e!=scene.particles.end() && particle_model_id(instance) && mode<=1 &&
                    e->model_colliders.size()<max_particle_colliders &&
                    std::none_of(e->model_colliders.begin(),e->model_colliders.end(),[&](const auto& s){return s.instance==instance;}),
                    "invalid particle model collider selection");
                e->model_colliders.push_back({std::string(instance),mode==1});
            } else if (tag == "particle_collision_model") {
                require(shader_hosts && authorized_shaders && verified_scene &&
                    scene.particle_collision_models.size()<max_particle_collision_models,
                    "model collision requires an authenticated scene and supports at most 16 selected meshes");
                auto& m=scene.particle_collision_models.emplace_back();
                m.instance=read_scalar<std::string_view>(line);
                m.first=read_scalar<std::uint32_t>(line);
                m.count=read_scalar<std::uint32_t>(line);
                const auto mode=read_scalar<std::uint32_t>(line);
                require(mode<=1,"invalid particle collision model deformation mode");
                m.deformed=mode==1;
                for (auto& v : m.bind) v=read_scalar<double>(line);
            } else if (tag == "particle_draw_mesh" || tag == "particle_draw_tri" || tag == "particle_draw" ||
                       tag == "particle_trail" || tag == "particle_trail_material" || tag == "particle_emitter_params") {
                require(shader_hosts && authorized_shaders && verified_scene,"particle visuals require an authenticated DOMIRO_SCENE 9");
                read_particle_visual(scene,tag,line,particle_visual_triangles,read_scalar<std::string_view>,
                    read_scalar<std::uint32_t>,real);
            } else if (tag == "particle_source") {
                require(shader_hosts && authorized_shaders && verified_scene,"particle source requires an authenticated scene");
                const auto id = read_scalar<std::string_view>(line);
                auto found = std::find_if(scene.particles.begin(),scene.particles.end(),[&](const auto& e){return e.id==id;});
                require(found!=scene.particles.end() && !found->source,"invalid or duplicate particle source emitter");
                const auto selector = [&](std::size_t max) {
                    const auto hex = read_scalar<std::string_view>(line);
                    require(!hex.empty() && hex.size()%2==0 && hex.size()<=2*max,"invalid particle source selector");
                    std::string value(hex.size()/2,'\0');
                    for (std::size_t i=0;i<value.size();++i) {
                        const auto c=shader_asset::byte(hex,i);
                        require(c>=32 && c!=127,"control in particle source selector");
                        value[i]=static_cast<char>(c);
                    }
                    return value;
                };
                found->source = ParticleSource{selector(256),selector(1024),selector(256)};
            } else if (tag == "particle_subemitter") {
                require(shader_hosts,"particle subEmitter requires DOMIRO_SCENE 9");
                const auto id = read_scalar<std::string_view>(line);
                auto emitter = std::find_if(scene.particles.begin(),scene.particles.end(),
                                            [&](const auto& p) { return p.id == id; });
                require(emitter != scene.particles.end(),"particle subEmitter references an undeclared producer");
                require(emitter->sub_emitter.empty(),"duplicate particle subEmitter link");
                emitter->sub_emitter = read_scalar<std::string_view>(line);
                require(!emitter->sub_emitter.empty(),"missing particle subEmitter target");
            } else if (tag == "sky") {
                require(shader_hosts, "sky requires DOMIRO_SCENE 9");
                require(!scene.sky, "duplicate environment sky");
                auto sky = SkyProgram{load_shader(read_scalar<std::string_view>(line), ShaderMode::Sky)};
                const auto count = read_scalar<int>(line);
                const auto local = std::count_if(sky.uniforms.begin(), sky.uniforms.end(),
                    [](const auto& uniform) { return uniform.scope == ShaderUniformScope::Material; });
                require(count >= 0 && count == local, "sky local uniform value count differs from reflection");
                for (auto& uniform : sky.uniforms) {
                    require(uniform.scope != ShaderUniformScope::Instance, "sky has no instance uniforms");
                    if (uniform.scope == ShaderUniformScope::Global) continue;
                    uniform.value=shader_asset::uniform_value(line,uniform);
                }
                scene.sky = std::move(sky);
            } else if (tag == "camera") {
                require(!camera_seen, "duplicate camera");
                camera_seen = true;
                read_camera_lens(asset.camera, line);
                (void)CameraView(asset.camera, {1, 1});
            } else if (tag == "camera_mask") {
                require(shader_hosts && camera_seen && !camera_mask_seen, "unexpected or duplicate camera mask");
                camera_mask_seen = true;
                asset.camera.cull_mask = read_scalar<std::uint32_t>(line);
            } else if (tag == "camera_exposure") {
                require(shader_hosts && camera_seen && !camera_exposure_seen, "unexpected or duplicate camera exposure");
                camera_exposure_seen = true;
                asset.camera.exposure = real(line);
                (void)CameraView(asset.camera,{1,1});
            } else if (tag == "web_texture") {
                require(shader_hosts && authorized_shaders && verified_scene, "web textures require an authenticated DOMIRO_SCENE 9");
                require(scene.textures.size() < max_scene_textures, "too many scene textures");
                const auto id = read_scalar<std::string_view>(line);
                const auto w = read_scalar<int>(line), h = read_scalar<int>(line);
                require(valid_web_texture(id,w,h), "invalid web texture ID or extent");
                const auto size = std::size_t(w)*h;
                require(size <= remaining, "scene exceeds texture pixel budget");
                remaining -= size;
                scene.textures.push_back({w,h,{}});
                scene.textures.back().web_id = id;
                sealed_textures.push_back(false);
            } else if (tag == "camera_texture") {
                require(shader_hosts && authorized_shaders && verified_scene, "camera textures require an authenticated DOMIRO_SCENE 9");
                require(scene.camera_textures.size() < max_camera_textures && scene.textures.size() < max_scene_textures,
                        "too many camera textures");
                const auto id = read_scalar<std::string_view>(line);
                require(!id.empty() && id.size() <= 96 &&
                    id.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._:-") == id.npos &&
                    camera_texture_ids.emplace(id).second, "invalid or duplicate camera texture ID");
                const auto w = read_scalar<int>(line), h = read_scalar<int>(line);
                require(w > 0 && h > 0 && w <= max_camera_texture_extent && h <= max_camera_texture_extent,
                        "invalid camera texture extent");
                const auto size = std::size_t(w)*h;
                camera_pixels += size;
                require(camera_pixels <= max_camera_texture_pixels && size <= remaining, "camera texture pixel budget exceeded");
                remaining -= size;
                Camera camera;
                camera.cull_mask = read_scalar<std::uint32_t>(line);
                camera.exposure = real(line);
                require(camera.exposure > 0 && camera.exposure <= 65504, "invalid camera texture exposure");
                read_camera_lens(camera, line);
                if (line.find_first_not_of(" \t") != line.npos) {
                    require(read_scalar<std::string_view>(line) == "AMBIENT", "expected camera texture AMBIENT");
                    const auto enabled = read_scalar<unsigned>(line);
                    const auto source = read_scalar<std::string_view>(line);
                    require(enabled <= 1 && (source=="sky" || source=="color"), "invalid camera texture ambient source");
                    camera.ambient = AmbientEnvironment{enabled!=0, source=="sky" ? AmbientSource::Sky : AmbientSource::Color,
                        vec(line), real(line)};
                    require(camera.ambient->valid(), "invalid camera texture ambient values");
                }
                (void)CameraView(camera, {w,h});
                scene.camera_textures.push_back({scene.textures.size(), std::move(camera)});
                scene.textures.push_back({w,h,{},std::nullopt,true});
                sealed_textures.push_back(false);
            } else if (tag == "light3") {
                require(scene_v10 && scene.additional_lights.size() < max_scene_lights - 1, "invalid typed scene light");
                SceneLight light;
                const auto encoded = read_scalar<std::string_view>(line);
                require(!encoded.empty() && encoded.size() <= 512 && encoded.size() % 2 == 0, "invalid scene light ID");
                light.id.reserve(encoded.size()/2);
                for (std::size_t i=0;i<encoded.size()/2;++i)
                    light.id.push_back(static_cast<char>(shader_asset::byte(encoded,i)));
                require(valid_light_id(light.id), "invalid UTF-8 scene light ID");
                require((!light_seen || scene.light.id != light.id) && std::none_of(scene.additional_lights.begin(),
                    scene.additional_lights.end(),[&](const auto& other) { return other.id == light.id; }), "duplicate scene light ID");
                const auto kind = read_scalar<std::string_view>(line);
                require(kind == "directional" || kind == "omni" || kind == "spot", "invalid scene light kind");
                light.kind = kind == "directional" ? SceneLightKind::Directional :
                    kind == "omni" ? SceneLightKind::Omni : SceneLightKind::Spot;
                light.color = vec(line);
                light.intensity = real(line);
                const auto enabled = read_scalar<unsigned>(line);
                require(enabled <= 1 && light.intensity >= 0 && light.color.x >= 0 && light.color.x <= 1 &&
                    light.color.y >= 0 && light.color.y <= 1 && light.color.z >= 0 && light.color.z <= 1,
                    "invalid scene light color, intensity or shadow switch");
                light.shadows = enabled != 0;
                if (light.kind == SceneLightKind::Directional) {
                    light.direction = vec(line);
                    light.angular_diameter_degrees = real(line);
                    require(light.angular_diameter_degrees >= 0 &&
                        light.angular_diameter_degrees <= max_directional_light_angular_diameter_degrees,
                        "light SIZE must be a finite angular diameter in [0,90] degrees");
                } else {
                    light.position = vec(line);
                    light.range = real(line);
                    light.decay = real(line);
                    require(light.range >= .001f && light.decay >= -4.f && light.decay <= 4.f,
                        "invalid local light range or decay");
                    if (light.kind == SceneLightKind::Spot) {
                        light.direction = vec(line);
                        light.spot_angle_degrees = real(line);
                        light.spot_attenuation = real(line);
                        require(light.spot_angle_degrees > 0 && light.spot_angle_degrees <= 89 &&
                            light.spot_attenuation > 0 && std::isfinite(1.f/light.spot_attenuation),
                            "invalid spot light cone");
                    }
                }
                if (light.kind != SceneLightKind::Omni) {
                    auto& d=light.direction;
                    const auto length=std::hypot(double(d.x),double(d.y),double(d.z));
                    require(length>0, "invalid scene light direction");
                    d={float(d.x/length),float(d.y/length),float(d.z/length)};
                }
                if (light_seen) scene.additional_lights.push_back(std::move(light));
                else scene.light = std::move(light);
                light_seen = true;
            } else if (tag == "light") {
                require(multiple_lights || !light_seen, "duplicate light in DOMIRO_SCENE 1");
                require(scene.additional_lights.size() < max_scene_lights - 1, "too many directional lights");
                SceneLight light{vec(line), vec(line), real(line)};
                const auto& dir = light.direction;
                const auto& rgb = light.color;
                const auto intensity = light.intensity;
                require(std::hypot(dir.x, dir.y, dir.z) > 0 && intensity >= 0 &&
                        rgb.x >= 0 && rgb.x <= 1 && rgb.y >= 0 && rgb.y <= 1 && rgb.z >= 0 && rgb.z <= 1,
                        "invalid directional light");
                if (line.find_first_not_of(" \t") != line.npos) {
                    require(shader_hosts && read_scalar<std::string_view>(line) == "SIZE",
                            "expected a SIZE light extension in DOMIRO_SCENE 9");
                    const auto degrees = read_scalar<double>(line);
                    require(degrees >= 0 && degrees <= max_directional_light_angular_diameter_degrees,
                            "light SIZE must be a finite angular diameter in [0,90] degrees");
                    light.angular_diameter_degrees = static_cast<float>(degrees);
                }
                if (light_seen) scene.additional_lights.push_back(light);
                else scene.light = light;
                light_seen = true;
            } else if (tag == "resident_texture") {
                require(scene_v12 && scene.textures.size()<max_scene_textures &&
                        resident_digests.size()<max_resident_textures,"unexpected or excessive camera-resident textures");
                const auto name=read_scalar<std::string_view>(line);
                require(resident_digests.emplace(name).second,"duplicate camera-resident texture digest");
                scene.textures.push_back(read_hashed_texture(root,name,remaining,false));
                sealed_textures.push_back(false); // Separate data-only slot, never a shader/drawable source.
            } else if (tag == "feedback_texture") {
                require(scene_v19 && scene.textures.size()<max_scene_textures &&
                        resident_digests.size()<max_resident_textures,"unexpected or excessive STREAMING_LOD textures");
                const auto name=read_scalar<std::string_view>(line);
                require(resident_digests.emplace("feedback:"+std::string(name)).second,"duplicate STREAMING_LOD digest");
                const auto& bytes=load_authorized(name).second;
                SceneSnapshotBuffer source(bytes);
                std::istream decoded(&source);
                auto t=read_texture(decoded,remaining);
                require(std::max(t.width,t.height)<=max_resident_texture_extent,"STREAMING_LOD texture exceeds 2048 pixels per axis");
                t.camera_resident=true;
                t.streaming_feedback=true;
                t.resident_mips=build_resident_mips(t);
                scene.textures.push_back(std::move(t));
                sealed_textures.push_back(false); // Only eligible spatial material samplers may bind this slot.
            } else if (tag == "gi_texture") {
                require(scene_v17 && scene.textures.size()<max_scene_textures &&
                    std::count_if(scene.textures.begin(),scene.textures.end(),[](const auto& t){return t.diffuse_bake;})<9,
                    "unexpected or excessive baked GI textures");
                scene.textures.push_back(read_hashed_texture(root,read_scalar<std::string_view>(line),remaining,true));
                sealed_textures.push_back(false);
            } else if (tag == "texture" || tag == "sealed_texture") {
                require(scene.textures.size() < max_scene_textures, "too many scene textures");
                const auto name = read_scalar<std::string_view>(line);
                const bool sealed = tag == "sealed_texture";
                if (sealed) {
                    require(shader_hosts && name.size()==76 && name.substr(0,8)=="texture-" &&
                        name.substr(72)==".tga" && name.substr(8,64).find_first_not_of("0123456789abcdef")==name.npos,
                        "expected a sealed TGA texture in DOMIRO_SCENE 9");
                    const auto& bytes = load_authorized(name).second;
                    SceneSnapshotBuffer texture_buffer(bytes);
                    std::istream texture(&texture_buffer);
                    scene.textures.push_back(read_texture(texture,remaining));
                } else {
                    scene.textures.push_back(read_texture(texture_path(root,name),remaining));
                }
                sealed_textures.push_back(sealed);
            } else if (tag == "drawable_format") {
                const auto index=read_scalar<std::size_t>(line);
                require(shader_hosts && index<sealed_textures.size() && sealed_textures[index] &&
                    !scene.textures[index].drawable, "invalid, duplicate or unsealed drawable format declaration");
                const auto name=read_scalar<std::string_view>(line);
                const auto match=std::find(drawable_format_names.begin(),drawable_format_names.end(),name);
                require(match!=drawable_format_names.end(),"unknown texture_blit drawable format");
                auto& drawable=scene.textures[index].drawable.emplace();
                drawable.format=static_cast<DrawableFormat>(match-drawable_format_names.begin());
                if (line.find_first_not_of(" \t")!=line.npos) {
                    require(read_scalar<std::string_view>(line)=="seed","invalid drawable format option");
                    for (auto& c : drawable.initial_color.emplace()) {
                        c=real(line);
                        require(valid_drawable_seed(c,drawable.format),"drawable seed is outside its format range");
                    }
                }
            } else if (tag=="canvas_quad"||tag=="canvas_masked_quad"||tag=="canvas_node"||tag=="canvas_light"||
                       tag=="canvas_quad_maps"||tag=="canvas_masked_quad_maps"||tag=="canvas_node_maps"||
                       tag=="canvas_light_v2"||tag=="canvas_occluder"||tag=="canvas_projection") {
                require(shader_hosts && verified_scene && authorized_shaders, "canvas records require authorized DOMIRO_SCENE 9");
                const auto name_token = [&]{ return read_scalar<std::string_view>(line); };
                const auto integer = [&]{ return read_scalar<int>(line); };
                const auto scalar = [&]{ return real(line); };
                if (tag=="canvas_light"||tag=="canvas_light_v2") {
                    canvas_scene::read_light(asset.canvas.lights,canvas_light_names,tag=="canvas_light_v2",
                        name_token,integer,scalar,canvas_texture);
                } else if (tag=="canvas_occluder") {
                    canvas_scene::read_occluder(asset.canvas,name_token,integer,scalar);
                } else if (tag=="canvas_projection") {
                    require(!std::exchange(canvas_projection,true),"duplicate canvas projection");
                    auto& p=asset.canvas.projection;
                    for(auto& q:p.origin) { q=scalar(); require(std::abs(q)<=32768,"invalid canvas projection origin"); }
                    p.zoom=scalar(); require(p.zoom>=.125f&&p.zoom<=8,"invalid canvas projection zoom");
                } else {
                    const int mask = tag=="canvas_masked_quad"||tag=="canvas_masked_quad_maps" ? integer() : 1;
                    const bool maps=tag=="canvas_quad_maps"||tag=="canvas_masked_quad_maps"||tag=="canvas_node_maps";
                    canvas_scene::read(asset.canvas,tag=="canvas_node"||tag=="canvas_node_maps",maps,mask,name_token,integer,scalar,
                        [&](const ShaderUniform& uniform){return shader_asset::uniform_value(line,uniform);},
                        [&](std::string_view name){
                        if (const auto it=canvas_programs.find(name);it!=canvas_programs.end()) return it->second;
                        const auto& loaded=load_shader(name,ShaderMode::CanvasItem);
                        return canvas_programs.emplace(loaded.code->asset_id,canvas_scene::program(loaded)).first->second;
                    },canvas_texture);
                }
            } else if (tag == "texture_blit") {
                require(shader_hosts && scene.texture_blits.size()<max_texture_blits,"invalid texture_blit declaration");
                TextureBlitPass pass;
                const auto id=read_scalar<std::string_view>(line);
                const auto alpha = [](char c) { return (c>='a' && c<='z') || (c>='A' && c<='Z') || c=='_'; };
                require(id.size()<=64 && alpha(id.front()) && std::all_of(id.begin(),id.end(),[&](char c) {
                    return alpha(c) || (c>='0' && c<='9') || c=='-';
                }) && std::none_of(scene.texture_blits.begin(),scene.texture_blits.end(),[&](const auto& p) { return p.id==id; }),
                    "invalid or duplicate texture_blit id");
                pass.id=id;
                pass.shader=load_shader(read_scalar<std::string_view>(line),ShaderMode::TextureBlit);
                for (auto& x : pass.rect) x=read_scalar<int>(line);
                for (auto& c : pass.modulate) c=real(line);
                for (auto& s : pass.sources) s=read_scalar<int>(line);
                const auto targets=read_scalar<unsigned>(line);
                require(targets>=1 && targets<=4,"texture_blit requires 1 to 4 targets");
                for (unsigned i=0;i<targets;++i) pass.targets.push_back(read_scalar<int>(line));
                const auto count=read_scalar<unsigned>(line);
                require(count==pass.shader.uniforms.size(),"texture_blit uniform value count differs from reflection");
                for (auto& u : pass.shader.uniforms) {
                    require(u.scope!=ShaderUniformScope::Instance,"texture_blit does not accept instance uniforms");
                    if (u.scope==ShaderUniformScope::Global) continue;
                    u.value=shader_asset::uniform_value(line,u);
                }
                if (line.find_first_not_of(" \t")!=line.npos) {
                    require(read_scalar<std::string_view>(line)=="mip","invalid texture_blit option");
                    pass.target_mip=read_scalar<unsigned>(line);
                }
                decode_blit_metadata(pass);
                validate_blit_pass(pass);
                scene.texture_blits.push_back(std::move(pass));
            } else if (tag == "material") {
                require(scene.materials.size() < max_scene_materials, "too many scene materials");
                const auto kind = read_scalar<std::string_view>(line);
                const bool masked = kind == "mask";
                require(kind == "opaque" || kind == "blend" || masked, "expected opaque, blend, or mask material");
                require(!masked || material_v6, "MASK materials require DOMIRO_SCENE 6");
                SceneMaterial material;
                material.blend = kind == "blend";
                for (auto& channel : material.base_color) {
                    channel = real(line);
                    require(channel >= 0 && channel <= 1, "material channel must be between 0 and 1");
                }
                material.base_texture = read_scalar<int>(line);
                material.lightmap = read_scalar<int>(line);
                const auto next_extension = [&] {
                    return line.find_first_not_of(" \t") == line.npos ?
                        std::string_view{} : read_scalar<std::string_view>(line);
                };
                if (line.find_first_not_of(" \t") != line.npos) {
                    auto extension = next_extension();
                    if (extension == "toon") {
                        require(authored_toon, "toon ramps require DOMIRO_SCENE 3 or later");
                        const int count = read_scalar<int>(line);
                        require(count >= 1 && count <= static_cast<int>(max_toon_bands), "toon ramp must contain 1 to 8 bands");
                        material.toon_ramp.reserve(static_cast<std::size_t>(count));
                        for (int i = 0; i < count; ++i) material.toon_ramp.push_back({real(line), vec(line)});
                        validate_toon_ramp(material.toon_ramp);
                        extension = next_extension();
                    }
                    if (extension == "frag") {
                        require(authored_fragment, "fragment programs require DOMIRO_SCENE 4 or later");
                        read_fragment(line, material.fragment);
                        extension = next_extension();
                    }
                    if (extension == "outline") {
                        require(material_extensions, "toon outlines require DOMIRO_SCENE 5");
                        material.toon_outline = ToonOutline{real(line), vec(line)};
                        extension = next_extension();
                    }
                    if (extension == "BASE_SAMPLER") {
                        require(material_extensions, "base samplers require DOMIRO_SCENE 5");
                        require(material.base_texture >= 0, "BASE_SAMPLER requires a base texture");
                        material.base_sampler = read_base_sampler(line);
                        extension = next_extension();
                    }
                    if (extension == "MASK") {
                        require(material_v6, "MASK materials require DOMIRO_SCENE 6");
                        require(masked, "MASK cutoff requires mask material");
                        material.alpha_cutoff = real(line);
                        extension = next_extension();
                    }
                    if (extension == "INK") {
                        require(material_v6, "INK materials require DOMIRO_SCENE 6");
                        const float width = real(line);
                        const Vec3 color = vec(line);
                        const float crease = real(line);
                        const auto boundary = read_scalar<std::string_view>(line);
                        require(boundary == "0" || boundary == "1", "INK materialBoundary must be 0 or 1");
                        material.toon_interior_ink = ToonInteriorInk{width, color, crease, boundary == "1"};
                        extension = next_extension();
                    }
                    const bool has_surface = extension == "SURFACE";
                    if (has_surface) {
                        require(scene_v10, "SURFACE materials require DOMIRO_SCENE 10");
                        material.normal_texture = read_scalar<int>(line);
                        material.normal_scale = real(line);
                        material.anisotropy = real(line);
                        material.anisotropy_flow = {real(line), real(line)};
                        material.roughness = real(line);
                        material.clearcoat = real(line);
                        material.clearcoat_roughness = real(line);
                        const auto unit = [](float value) { return value >= 0 && value <= 1; };
                        require(material.normal_texture >= -1 && unit(material.normal_scale) &&
                                (material.normal_texture >= 0 || material.normal_scale == 1), "invalid SURFACE normal map or scale");
                        require(material.anisotropy >= -1 && material.anisotropy <= 1 &&
                                (material.anisotropy_flow[0] != 0 || material.anisotropy_flow[1] != 0), "invalid SURFACE anisotropy");
                        require(unit(material.roughness) && unit(material.clearcoat) &&
                                unit(material.clearcoat_roughness), "invalid SURFACE roughness or clearcoat");
                        extension = next_extension();
                    }
                    const bool has_transmission = extension == "TRANSMITTANCE";
                    if (has_transmission) {
                        require(scene_v10 && !material.blend && !masked, "TRANSMITTANCE requires an opaque v10 material");
                        for (auto& c:material.transmission_tint) {
                            c=real(line);
                            require(c>=0 && c<=1,"invalid TRANSMITTANCE color or amount");
                        }
                        material.transmission_depth=real(line);
                        material.transmission_boost=real(line);
                        require(material.transmission_depth>0 && material.transmission_boost>=0 &&
                            material.transmission_boost<=1,"invalid TRANSMITTANCE depth or boost");
                        extension=next_extension();
                    }
                    if (extension == "SHADER") {
                        require(material_shader, "authored shaders require DOMIRO_SCENE 7 or newer");
                        require(!has_surface && !has_transmission, "builtin surface settings cannot be combined with a Godot shader");
                        material.shader=load_shader(read_scalar<std::string_view>(line),ShaderMode::Spatial);
                        const auto count=read_scalar<int>(line);
                        require(count>=0 && static_cast<std::size_t>(count)==material.shader->uniforms.size(),
                            "shader uniform value count differs from reflection");
                        for (auto& uniform : material.shader->uniforms) {
                            if (uniform.scope==ShaderUniformScope::Global) continue;
                            const auto value=shader_asset::uniform_value(line,uniform);
                            require(uniform.scope==ShaderUniformScope::Material || uniform.value==value,
                                "scene material cannot override an instance uniform default");
                            uniform.value=value;
                        }
                        require(scene_v14 || !material.shader->code->spatial_wireframe,
                            "wireframe material requires DOMIRO_SCENE 14");
                        require(scene_v14 || !material.shader->code->spatial_shadow_vertex,
                            "IN_SHADOW_PASS vertex geometry requires DOMIRO_SCENE 14");
                        require(scene_v16 || !(material.shader->code->vertex_channels & bone_channel_mask),
                            "bone shader inputs require DOMIRO_SCENE 16");
                        const bool depth_disabled=material.shader->code->spatial_depth_test_disabled;
                        require(scene_v18 || !depth_disabled,"depth_test_disabled requires DOMIRO_SCENE 18");
                        require(material.fragment.empty() && material.toon_ramp.empty() && !material.blend && !masked &&
                            material.base_texture<0 && material.lightmap<0 && !material.toon_outline &&
                            !material.toon_interior_ink && material.base_color==std::array<float,4>{1,1,1,1},
                            "authored shader conflicts with a legacy material style");
                        material.blend=material.shader->code->spatial_color.alpha_queue(material.shader->code->uses_alpha) ||
                            material.shader->code->reads_screen() ||
                            material.shader->code->reads_depth() || material.shader->code->reads_normal_roughness() || depth_disabled;
                        extension=next_extension();
                        const auto reflected=material.shader->code->spatial_samplers.size();
                        if (reflected) {
                            require(shader_hosts && extension=="SAMPLERS",
                                "spatial shader samplers require SAMPLERS in authorized DOMIRO_SCENE 9");
                            const auto bindings=read_scalar<unsigned>(line);
                            require(bindings==reflected,"spatial sampler bindings differ from reflection");
                            for (unsigned i=0;i<bindings;++i) {
                                if (material.shader->code->spatial_samplers[i].screen) {
                                    require(shader_asset::token(line)=="screen","screen sampler must bind only the owned viewport");
                                    continue;
                                }
                                if (material.shader->code->spatial_samplers[i].depth) {
                                    require(shader_asset::token(line)=="depth","depth sampler must bind only the owned viewport");
                                    continue;
                                }
                                if (material.shader->code->spatial_samplers[i].normal_roughness) {
                                    require(shader_asset::token(line)=="normal_roughness",
                                        "normal/roughness sampler must bind only the owned viewport");
                                    continue;
                                }
                                const auto index=read_scalar<int>(line);
                                require(index>=0 && std::size_t(index)<sealed_textures.size() &&
                                    (sealed_textures[index] || scene.textures[index].camera_capture ||
                                     scene.textures[index].streaming_feedback || !scene.textures[index].web_id.empty()),
                                    "spatial sampler must reference a prior sealed, camera or web texture");
                                if (scene.textures[index].camera_capture) {
                                    require(material.shader->code->spatial_samplers[i].srgb,
                                        "camera texture requires a source_color sampler");
                                    used_camera_textures.insert(index);
                                }
                                material.shader->spatial_textures[i]=index;
                            }
                            extension=next_extension();
                        }
                        require((extension=="DEPTH_TEST_DISABLED")==depth_disabled,
                            "depth_test_disabled material directive differs from its authenticated shader");
                        if (depth_disabled) extension=next_extension();
                        const bool fragment_depth=uses_fragment_depth(material);
                        require((extension=="FRAGMENT_DEPTH")==fragment_depth,
                            "FRAGMENT_DEPTH material directive differs from its authenticated shader");
                        if (fragment_depth) extension=next_extension();
                        require((extension=="VERTEX_LIGHTING")==material.shader->code->spatial_vertex_lighting,
                            "VERTEX_LIGHTING material directive differs from its authenticated shader");
                        if (material.shader->code->spatial_vertex_lighting) extension=next_extension();
                        const bool custom=material.shader->code->spatial_instance_custom;
                        require((extension=="INSTANCE_CUSTOM")==custom,
                            "INSTANCE_CUSTOM material directive differs from its authenticated shader");
                        if (custom) extension=next_extension();
                        const bool fog_override=material.shader->code->spatial_fog_override;
                        require((extension=="FOG_OVERRIDE")==fog_override,
                            "FOG_OVERRIDE material directive differs from its authenticated shader");
                        if (fog_override) extension=next_extension();
                        const auto color_policy=material.shader->code->spatial_color;
                        require((extension=="SPATIAL_COVERAGE")==color_policy.nondefault(),
                            "SPATIAL_COVERAGE material directive differs from its authenticated shader");
                        if (color_policy.nondefault()) {
                            const auto blend=read_scalar<std::string_view>(line);
                            const auto flags=read_scalar<unsigned>(line);
                            const auto samples=read_scalar<unsigned>(line);
                            require(blend==spatial_blend_names[static_cast<unsigned>(color_policy.blend)] &&
                                    flags==color_policy.flags && samples==static_cast<unsigned>(color_policy.samples),
                                    "SPATIAL_COVERAGE material values differ from its authenticated shader");
                            extension=next_extension();
                        }
                        if (extension=="OCCLUSION") {
                            const auto profile=read_scalar<std::string_view>(line);
                            material.stencil_bits=profile=="bits";
                            require(profile==scene_stencil::wire_profile(material),"OCCLUSION directive differs from its shader");
                            require(!material.stencil_bits || (material.shader->code->stencil.op!=SpatialStencilOp::None &&
                                material.shader->code->stencil.op!=SpatialStencilOp::WriteDepthFail &&
                                !material.shader->code->occlusion_visual_only()),"invalid stencilBits material");
                            extension=next_extension();
                        } else require(scene_stencil::wire_profile(material).empty(),"missing required OCCLUSION material directive");
                    }
                    if (extension == "VERTEX_COLOR_AS_ALBEDO") {
                        require(scene_v13 && !material.shader && !material.shadow_only,
                            "VERTEX_COLOR_AS_ALBEDO requires a DOMIRO_SCENE 13+ builtin material");
                        material.vertex_color_as_albedo = true;
                        extension = next_extension();
                    }
                    if (extension=="BAKED_GI") {
                        require(scene_v17 && !masked && !material.blend && !material.shader && !has_surface &&
                            material.lightmap>=0 && material.toon_ramp.empty() && material.fragment.empty() &&
                            !material.toon_outline && !material.toon_interior_ink,"invalid baked GI material");
                        const auto mode=read_scalar<std::string_view>(line);
                        require(mode=="uv2" || mode=="grid","baked GI mode must be uv2 or grid");
                        if (mode=="grid") {
                            material.diffuse_min=vec(line);material.diffuse_max=vec(line);
                            for (int& dim:material.diffuse_dims) {
                                dim=read_scalar<int>(line);
                                require(dim>=2 && dim<=6,"baked GI grid dimension must be in [2,6]");
                            }
                            const auto lo=material.diffuse_min, hi=material.diffuse_max;
                            require(std::max({std::abs(lo.x),std::abs(lo.y),std::abs(lo.z),
                                std::abs(hi.x),std::abs(hi.y),std::abs(hi.z)})<=10000 &&
                                hi.x-lo.x>=.01f && hi.y-lo.y>=.01f && hi.z-lo.z>=.01f,"invalid baked GI grid extent");
                        }
                        material.baked_diffuse=true;
                        extension=next_extension();
                    }
                    if (extension == "SHADOW_ONLY") {
                        require(scene_v10 && material.blend && !material.shader && !masked && !material.vertex_color_as_albedo &&
                            !material.base_sampler && !has_surface && !material.alpha_cutoff && material.fragment.empty() &&
                            material.toon_ramp.empty() && material.base_texture<0 && material.lightmap<0 &&
                            !material.toon_outline && !material.toon_interior_ink &&
                            material.base_color==std::array<float,4>{1,1,1,1}, "invalid shadowOnly material");
                        material.shadow_only=true;
                        extension=next_extension();
                    }
                    require(extension.empty(), "unexpected trailing scene fields (unknown material extension)");
                }
                require(!masked || material.alpha_cutoff.has_value(), "mask material requires MASK cutoff");
                validate_mask_cutout(material);
                validate_toon_outline(material);
                validate_toon_interior_ink(material);
                scene.materials.push_back(std::move(material));
            } else if (tag=="geometry") {
                require(number==2 && !indexed,"duplicate or misplaced geometry inventory");
                if(!geometry) geometry=packed::load(root/"scene.tri");
                require(geometry && read_scalar<std::string_view>(line)==geometry->digest,"indexed geometry SHA-256 mismatch");
                indexed=true;
                scene.triangles.reserve(geometry->rows);
            } else if (tag=="indexed_repeat") {
                require(indexed,"missing indexed geometry");
                draws.repeat(scene,*geometry);
            } else if (tag=="indexed") {
                require(indexed,"missing indexed geometry");
                const auto count=read_scalar<std::uint32_t>(line);
                const auto material=read_scalar<std::uint32_t>(line);
                const auto layers=read_scalar<std::uint32_t>(line);
                const auto shadows=read_scalar<unsigned>(line);
                const auto mask=read_scalar<unsigned>(line);
                require((!mask || scene_v13) && (!(mask&bone_channel_mask) || scene_v16) &&
                        (!shadows || scene_v10) && (layers==1 || shader_hosts),"invalid indexed scene version");
                draws.append(scene,*geometry,count,material,layers,shadows,mask);
            } else if (tag == "triangle" || (scene_v11 && tag == "points")) {
                require(!indexed,"cannot mix indexed and text geometry");
                require(scene.triangles.size() < max_scene_triangles, "too many scene triangles");
                SceneTriangle triangle;
                if (tag == "points") {
                    const auto count = read_scalar<unsigned>(line);
                    require(count >= 1 && count <= 3, "invalid scene point row count");
                    triangle.point_count = static_cast<std::uint8_t>(count);
                }
                const std::size_t vertex_count = triangle.point_count ? triangle.point_count : 3;
                const auto material = read_scalar<int>(line);
                require(material >= 0, "invalid triangle material index");
                triangle.material = static_cast<std::size_t>(material);
                for (std::size_t i=0; i<vertex_count; ++i) {
                    auto& vertex=triangle.vertices[i];
                    vertex.position = vec(line); vertex.normal = vec(line);
                    vertex.uv = {real(line), real(line)};
                    vertex.uv2 = {real(line), real(line)};
                }
                std::fill(triangle.vertices.begin()+vertex_count,triangle.vertices.end(),triangle.vertices[0]);
                const auto next_extension = [&] {
                    return line.find_first_not_of(" \t")==line.npos ? std::string_view{} : read_scalar<std::string_view>(line);
                };
                auto extension = next_extension();
                if (shader_models && extension == "MODEL") {
                    triangle.model = read_scalar<std::uint32_t>(line);
                    require(!scene.models.empty() && triangle.model == scene.models.size()-1, "triangle uses an undeclared shader model frame");
                    require(triangle.material < scene.materials.size(), "unknown shader triangle material");
                    const auto& program=scene.materials[triangle.material].shader;
                    if (program && program->code->uses_vertex) {
                        triangle.model_vertices = static_cast<std::uint32_t>(scene.model_vertices.size());
                        auto& local = scene.model_vertices.emplace_back();
                        for (std::size_t i=0; i<vertex_count; ++i) {
                            auto& vertex=local[i];
                            vertex.position = vec(line); vertex.normal = vec(line);
                        }
                        std::fill(local.begin()+vertex_count,local.end(),local[0]);
                    }
                    auto& model = scene.models.back();
                    if (model.first_triangle == no_scene_model)
                        model.first_triangle = static_cast<std::uint32_t>(scene.triangles.size());
                    extension = next_extension();
                }
                if (shader_hosts && extension == "LAYERS") {
                    triangle.render_layers = read_scalar<std::uint32_t>(line);
                    extension = next_extension();
                }
                if (scene_v10 && extension == "SHADOW") {
                    const auto cast = read_scalar<unsigned>(line), receive = read_scalar<unsigned>(line);
                    require(cast <= 1 && receive <= 1, "invalid triangle shadow switches");
                    triangle.casts_shadow = cast != 0;
                    triangle.receives_shadow = receive != 0;
                    extension = next_extension();
                }
                if (scene_v13 && extension=="ATTRS") {
                    require(triangle.material<scene.materials.size(),"vertex channels require a known material");
                    const auto allowed = material_mesh_channels(scene.materials[triangle.material]);
                    const auto mask=read_scalar<unsigned>(line);
                    require(mask>0 && (mask & ~allowed)==0, "vertex channels must match the material's inputs");
                    const auto begin=scene.triangles.size()*3;
                    std::size_t lanes=0;
                    for (std::size_t lane=0;lane<mesh_channel_count;++lane)
                        lanes+= scene.mesh_channel(static_cast<unsigned>(lane)).count!=0 || (mask & (1u<<lane));
                    require((begin+3)*lanes<=max_mesh_channel_values,"scene vertex channel budget exceeded");
                    for (std::size_t lane=0; lane<mesh_channel_count; ++lane) if (mask & (1u<<lane)) {
                        if (lane>=float_mesh_channel_count) {
                            auto& values=scene.skin_channels[lane-bone_indices_lane];
                            values.resize(begin+3);
                            for (std::size_t i=0;i<vertex_count;++i) {
                                auto& value=values[begin+i];
                                unsigned sum=0;
                                for (auto& item:value) {
                                    const auto code=read_scalar<unsigned>(line);
                                    require(code<=65535,"bone shader input outside UINT16/UNORM16");
                                    item=static_cast<std::uint16_t>(code);
                                    sum+=code;
                                }
                                if (lane==bone_weights_lane)
                                    require(!sum || (sum>=65531 && sum<=65535 &&
                                        std::is_sorted(value.begin(),value.end(),std::greater<>{})),
                                        "invalid normalized bone weight tuple");
                            }
                            continue;
                        }
                        auto& values=scene.vertex_channels[lane];
                        values.resize(begin+3,mesh_channel_default(lane));
                        for (std::size_t i=0;i<vertex_count;++i) for (auto& channel:values[begin+i]) {
                            channel=real(line);
                            require(lane!=0 || (channel>=0 && channel<=1), "COLOR must contain linear RGBA in [0,1]");
                        }
                    }
                    extension=next_extension();
                }
                require(extension.empty(), "invalid triangle extension");
                scene.triangles.push_back(triangle);
            } else if (tag == "shader_model") {
                require(shader_models && scene.models.size() < max_scene_triangles, "invalid shader model declaration");
                require(scene.models.empty() || scene.models.back().first_triangle != no_scene_model, "unused shader model frame");
                auto& model = scene.models.emplace_back();
                auto& rows = model.world_from_model;
                for (auto& value : rows) {
                    value = read_scalar<double>(line);
                    require(std::isfinite(value) && std::abs(value) <= std::numeric_limits<float>::max(),
                            "shader model affine outside floating point range");
                }
                const auto& r = rows;
                const double determinant = r[0]*(r[5]*r[10]-r[6]*r[9])
                                         - r[1]*(r[4]*r[10]-r[6]*r[8])
                                         + r[2]*(r[4]*r[9]-r[5]*r[8]);
                require(determinant != 0, "singular shader model affine");
                if (line.find_first_not_of(" \t") != line.npos) {
                    require(authorized_shaders && verified_scene &&
                        read_scalar<std::string_view>(line) == "INSTANCE_CUSTOM", "invalid shader model extension");
                    for (auto& value : model.instance_custom) value=real(line);
                }
            } else {
                throw std::runtime_error("unknown scene record");
            }
            require(line.find_first_not_of(" \t") == line.npos, "unexpected trailing scene fields");
        } catch (const std::runtime_error& error) {
            throw std::runtime_error("scene line " + std::to_string(number) + ": " + error.what());
        } catch (const std::invalid_argument& error) {
            throw std::runtime_error("scene line " + std::to_string(number) + ": " + error.what());
        }
    }
    require(!geometry || (indexed && geometry->rows==scene.triangles.size()),"incomplete indexed geometry");
    require(scene.sky || ((!scene.ambient || scene.ambient->source != AmbientSource::Sky) &&
        (!asset.camera.ambient || asset.camera.ambient->source != AmbientSource::Sky)),
        "ambient source sky requires an authenticated sky program");
    if (scene.ambient_inherited) {
        const AmbientEnvironment implicit{true,scene.sky ? AmbientSource::Sky : AmbientSource::Color,{},1};
        require(scene.ambient && *scene.ambient==implicit,"invalid inherited ambient defaults");
    }
    (void)particle_graph(scene.particles);
    require((asset.canvas.lights.empty()&&asset.canvas.occluders.empty()&&!canvas_projection)||!asset.canvas.quads.empty(),
        "canvas projection, lights and occluders require scene quads");
    canvas_scene::refresh_environment(asset.canvas);
    require(!authorized_shaders || authorized_shaders->size()==consumed_authorized.size(),"unused authorized shader artifact");
    std::set<std::string_view> used_globals;
    for (const auto& item : shader_cache) for (const auto& u : item.second.uniforms) {
        if (u.scope != ShaderUniformScope::Global) continue;
        const auto match=std::lower_bound(scene.shader_globals.begin(),scene.shader_globals.end(),u.name,
            [](const ShaderUniform& global,const std::string& name){return global.name<name;});
        require(match!=scene.shader_globals.end() && match->name==u.name && same_shader_type(*match,u),
                "global shader uniform differs from the project declaration");
        used_globals.insert(u.name);
    }
    require(used_globals.size()==scene.shader_globals.size(),"unused project shader global");
    require(used_camera_textures.size()==scene.camera_textures.size(), "unused camera texture in scene");
    const auto valid_texture = [&](int index) { return index == -1 || (index >= 0 &&
        static_cast<std::size_t>(index) < scene.textures.size() && !scene.textures[index].camera_capture &&
        scene.textures[index].web_id.empty()); };
    const auto resident = [&](int index) {
        return index>=0 && static_cast<std::size_t>(index)<scene.textures.size() && scene.textures[index].camera_resident;
    };
    require(!scene_v12 || scene_v13 || !resident_digests.empty(),"DOMIRO_SCENE 12 requires camera-resident textures");
    const auto used=[](const auto& values){return !values.empty();};
    const auto active_channels=std::count_if(scene.vertex_channels.begin(),scene.vertex_channels.end(),used)+
        std::count_if(scene.skin_channels.begin(),scene.skin_channels.end(),used);
    require(scene.triangles.size()*3*active_channels<=max_mesh_channel_values,"scene vertex channel budget exceeded");
    for (std::size_t lane=0;lane<float_mesh_channel_count;++lane)
        if (!scene.vertex_channels[lane].empty())
            scene.vertex_channels[lane].resize(scene.triangles.size()*3,mesh_channel_default(lane));
    for (auto& lane:scene.skin_channels) if (!lane.empty()) lane.resize(scene.triangles.size()*3);
    std::array<bool,max_scene_textures> used_resident{};
    std::array<bool,max_scene_textures> used_bakes{};
    const auto diffuse = [&](int index) {
        return index>=0 && static_cast<std::size_t>(index)<scene.textures.size() && scene.textures[index].diffuse_bake;
    };
    for (const auto& material : scene.materials) {
        require(valid_texture(material.base_texture) && valid_texture(material.lightmap), "unknown texture index in scene material");
        require(!diffuse(material.base_texture) && !diffuse(material.normal_texture) &&
            diffuse(material.lightmap)==material.baked_diffuse,"baked GI texture used by the wrong material slot");
        if(material.baked_diffuse) {
            const auto& t=scene.textures[material.lightmap];
            const auto dims=material.diffuse_dims;
            require(dims[0] ? t.width==dims[0]*dims[1] && t.height==dims[2]*6 :
                t.width==t.height && (t.width==16 || t.width==32 || t.width==64),"baked GI texture extent does not match its receiver");
            used_bakes[material.lightmap]=true;
        }
        require(!resident(material.lightmap) && !resident(material.normal_texture),
                "camera-resident textures may only be used as a builtin base texture");
        if (resident(material.base_texture)) {
            require(!scene.textures[material.base_texture].streaming_feedback && !material.blend && !material.alpha_cutoff && !material.shader,
                    "camera-resident base texture requires builtin opaque material");
            used_resident[material.base_texture]=true;
        }
        if (material.shader) {
            const auto& program=*material.shader;
            bool bound=false;
            for (std::size_t i=0;i<program.code->spatial_samplers.size();++i) {
                const auto index=program.spatial_textures[i];
                if (!resident(index)) continue;
                require(scene_v19 && scene.textures[index].streaming_feedback && program.code->spatial_streaming_feedback &&
                        program.code->spatial_samplers[i].srgb,"STREAMING_LOD requires an explicit resident source_color binding");
                used_resident[index]=true;
                bound=true;
            }
            require(bound==program.code->spatial_streaming_feedback,"STREAMING_LOD requires a v19 feedback texture binding");
        }
    }
    for (std::size_t i=0;i<scene.textures.size();++i)
        require(!scene.textures[i].camera_resident || used_resident[i],"unused camera-resident texture");
    for (std::size_t i=0;i<scene.textures.size();++i)
        require(!scene.textures[i].diffuse_bake || used_bakes[i],"unused baked GI texture");
    std::array<bool, max_scene_textures> normal_textures{};
    for (const auto& material : scene.materials) if (material.normal_texture >= 0) {
        const auto i = material.normal_texture;
        require(valid_texture(i) && !scene.textures[i].drawable, "SURFACE normal map must be a static TGA texture");
        normal_textures[i] = true;
    }
    std::vector<bool> reflection_textures(scene.textures.size());
    for (const auto& probe:scene.reflection_probes) {
        const auto& texture=scene.textures[probe.texture];
        require(!texture.drawable && !texture.camera_resident,"room reflection atlas must be immutable");
        reflection_textures[probe.texture]=true;
    }
    validate_particle_visuals(scene,sealed_textures);
    std::vector<bool> used_drawables(scene.textures.size());
    for (const auto& pass : scene.texture_blits) {
        const auto sealed = [&](int index) {
            return index>=0 && static_cast<std::size_t>(index)<sealed_textures.size() && sealed_textures[index];
        };
        for (const auto i : pass.sources) if (i!=-1) {
            require(sealed(i),"texture_blit source is not a sealed texture");
            used_drawables[i]=true;
        }
        for (const auto i : pass.targets) {
            require(sealed(i),"texture_blit target is not a sealed texture");
            require(!normal_textures[i],"a SURFACE normal map cannot be a texture_blit target");
            require(!reflection_textures[i],"a room reflection atlas cannot be a texture_blit target");
            used_drawables[i]=true;
        }
        const auto& size=scene.textures[pass.targets.front()];
        for (const auto i : pass.targets) {
            const auto& target=scene.textures[i];
            require(target.width==size.width && target.height==size.height,"texture_blit target extents differ");
            require(target.drawable_format()==size.drawable_format(),"texture_blit target drawable formats differ");
        }
        if (size.drawable_format()==DrawableFormat::rgba8_srgb)
            require(pass.shader.code->metadata.count("srgb_output"),"texture_blit sRGB target requires an sRGB-capable program");
        require(pass.target_mip<=blit_max_mip(size.width,size.height),
                "texture_blit target mip exceeds the drawable mip chain");
        const auto& r=pass.rect;
        require(std::int64_t(r[0])+r[2]<=size.width && std::int64_t(r[1])+r[3]<=size.height,
                "texture_blit rect is outside the target");
    }
    for (std::size_t i=0;i<scene.textures.size();++i) if (scene.textures[i].drawable) {
        require(used_drawables[i],"unused texture_blit drawable format");
        require(!canvas_textures.count(static_cast<int>(i)),"typed drawable cannot be used as a canvas texture");
    }
    for (const auto& material : scene.materials) if (material.shader)
        for (const auto i : material.shader->spatial_textures) if (i>=0)
            require(!scene.textures[i].drawable,"drawable texture cannot be a spatial sampler input");
    validate_spatial_shader_textures(scene);
    const bool room_programs=!scene.reflection_probes.empty();
    require(!room_programs || std::any_of(scene.materials.begin(),scene.materials.end(),[](const auto& m) {
        return m.shader && m.shader->code->sky_environment;
    }),"room reflection probes require an environment-lit spatial material");
    for (const auto& m:scene.materials) if (m.shader && m.shader->code->sky_environment)
        require((m.shader->code->metadata.find("room_reflection")!=m.shader->code->metadata.end())==room_programs,
            "room reflection shader ABI does not match sealed probe inventory");
    require(!scene_v18 || scene_v19 || std::any_of(scene.materials.begin(),scene.materials.end(),[](const auto& m) {
        return m.shader && m.shader->code->spatial_depth_test_disabled;
    }),"DOMIRO_SCENE 18 requires a depth_test_disabled material");
    require(!scene_v19 || std::any_of(scene.textures.begin(),scene.textures.end(),[](const auto& t){return t.streaming_feedback;}),
            "DOMIRO_SCENE 19 requires STREAMING_LOD texture feedback");
    require(!scene.fog || !has_shadow_composite(scene),"shadow compositing does not support volumetric fog");
    require(scene.models.empty() || scene.models.back().first_triangle != no_scene_model, "unused shader model frame");
    for (const auto& triangle : scene.triangles) {
        require(triangle.material < scene.materials.size(), "unknown material index in scene triangle");
        const auto& material = scene.materials[triangle.material];
        const auto& shader = material.shader;
        require(!shadow_composite(material) || (!triangle.point_count && triangle.receives_shadow && !triangle.casts_shadow),
                "shadow compositor requires triangle mesh with receiveShadow and without castShadow");
        if (triangle.point_count) {
            require(!shader || !shader->code->spatial_vertex_lighting,"vertex_lighting requires triangles");
            require(!shader || !shader->code->spatial_streaming_feedback,"STREAMING_LOD requires triangles");
            require(!resident(material.base_texture),"point geometry cannot use a camera-resident base texture");
            require(!shader || !shader->code->spatial_shadow_vertex,"IN_SHADOW_PASS vertex geometry requires triangles");
            require(!material.blend && material.lightmap<0 && material.normal_texture<0 &&
                !material.toon_outline && !material.toon_interior_ink && !triangle.casts_shadow,
                "unsupported point material or shadow cast");
        } else require(!shader || !(shader->code->spatial_point_size || shader->code->spatial_point_coord),
                       "POINT_SIZE and POINT_COORD require a point mesh");
        const bool vertex = shader && shader->code->uses_vertex;
        const bool model = vertex || (shader && (shader->code->spatial_fragment_model ||
            (!scene.reflection_probes.empty() && shader->code->sky_environment)));
        require((triangle.model != no_scene_model) == model, "spatial shader triangle must have its own model inputs");
        require((triangle.model_vertices != no_scene_model) == vertex, "vertex shader triangle must have its own local geometry");
    }
    if (!scene.particle_collision_models.empty() || std::any_of(scene.particles.begin(),scene.particles.end(),
        [](const auto& e){return !e.model_colliders.empty();})) finish_particle_collision_models(scene);
    scene_stencil::validate(scene);
    scene_stencil::validate_occlusion(scene);
    validate_fragment_depth_scene(scene);
    validate_spatial_color_scene(scene);
    return asset;
}

} // namespace domiro
