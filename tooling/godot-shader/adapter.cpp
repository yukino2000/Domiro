// SPDX-License-Identifier: MIT
#include "host_blit.hpp"
#include "host_canvas.hpp"
#include "host_fog.hpp"
#include "host_particles.hpp"
#include "host_sky.hpp"
#include "host_spatial.hpp"
#include "preprocess_input.hpp"
#include "servers/rendering/shader_preprocessor.h"
#include "servers/rendering/shader_types.h"

#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <locale>
#include <optional>
#include <sstream>
#include <string_view>
#include <vector>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

using SL = ShaderLanguage;
using namespace domiro_shader;

namespace {
constexpr size_t max_source = 256 * 1024;
constexpr size_t max_uniforms = 16;
constexpr size_t max_material_samplers = 4;
constexpr size_t max_textures = 16;
enum class Scalar { Real, Bool, Int, UInt };
struct UniformType {
    SL::DataType godot;
    const char *name;
    int width;
    Scalar scalar = Scalar::Real;
    int columns = 1;
    int lanes() const { return width * columns; }
};
constexpr UniformType types[] = {
    {SL::TYPE_FLOAT, "float", 1}, {SL::TYPE_VEC2, "vec2", 2},
    {SL::TYPE_VEC3, "vec3", 3}, {SL::TYPE_VEC4, "vec4", 4},
    {SL::TYPE_BOOL, "bool", 1, Scalar::Bool}, {SL::TYPE_INT, "int", 1, Scalar::Int},
    {SL::TYPE_BVEC2, "bvec2", 2, Scalar::Bool}, {SL::TYPE_BVEC3, "bvec3", 3, Scalar::Bool},
    {SL::TYPE_BVEC4, "bvec4", 4, Scalar::Bool},
    {SL::TYPE_IVEC2, "ivec2", 2, Scalar::Int}, {SL::TYPE_IVEC3, "ivec3", 3, Scalar::Int},
    {SL::TYPE_IVEC4, "ivec4", 4, Scalar::Int},
    {SL::TYPE_UINT, "uint", 1, Scalar::UInt}, {SL::TYPE_UVEC2, "uvec2", 2, Scalar::UInt},
    {SL::TYPE_UVEC3, "uvec3", 3, Scalar::UInt}, {SL::TYPE_UVEC4, "uvec4", 4, Scalar::UInt},
    {SL::TYPE_MAT2, "mat2", 2, Scalar::Real, 2}, {SL::TYPE_MAT3, "mat3", 3, Scalar::Real, 3},
    {SL::TYPE_MAT4, "mat4", 4, Scalar::Real, 4},
};
constexpr const char *swizzles[] = { ".x", ".xy", ".xyz", "" };
const HostMode *const hosts[] = {&spatial_mode, &canvas_host, &particles_mode, &sky_mode, &fog_mode, &blit_mode};

struct Binding {
    StringName name;
    const UniformType &type;
    Uniform::Scope scope;
    size_t slot;
    bool source_color = false;
    std::array<SL::Scalar, 16> value{};
};
struct Texture {
    StringName name;
    SL::DataType type;
    Uniform::Hint hint;
    SL::TextureFilter filter;
    SL::TextureRepeat repeat;
    String alias;
};
using Varying = SL::ShaderNode::Varying;
struct ReflectedVarying {
    StringName name;
    String symbol;
    SL::DataType type;
    bool flat;
    int location;
};
struct CompileState {
    const HostMode *host = nullptr;
    HostContext context;
    std::vector<Binding> bindings;
    std::vector<Texture> textures;
    std::vector<ReflectedVarying> varyings;
    std::map<std::string, SL::DataType> global_schema;
    std::string error;
    std::string error_path;
    int line = 0;
};
// One shader per process; keep Godot StringNames inside the core string table's lifetime.
CompileState *state;

std::string json_string(std::string_view value) {
    constexpr char hex[] = "0123456789abcdef";
    std::string out = "\"";
    for (unsigned char c : value) {
        if (c == '"' || c == '\\') {
            out += '\\';
            out += char(c);
        } else if (c < 0x20) {
            out += "\\u00";
            out += hex[c >> 4];
            out += hex[c & 15];
        } else {
            out += char(c);
        }
    }
    out += '"';
    return out;
}

bool reject(std::string message) {
    state->error = std::move(message);
    return false;
}

bool schema_identifier(std::string_view name) {
    const auto alpha = [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; };
    if (name.empty() || name.size() > 64 || !alpha(name.front())) return false;
    for (char c : name.substr(1)) {
        if (!alpha(c) && (c < '0' || c > '9')) return false;
    }
    return true;
}

bool load_schema(const std::filesystem::path &path, CompileState &current) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec)) return reject("expected a regular --globals schema file");
    std::ifstream file(path, std::ios::binary);
    if (!file) return reject("could not open --globals schema");
    std::string bytes(max_source + 1, '\0');
    file.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    if (file.bad() || static_cast<size_t>(file.gcount()) > max_source) return reject("invalid or oversized --globals schema");
    bytes.resize(static_cast<size_t>(file.gcount()));
    std::istringstream rows(std::move(bytes));
    std::string row;
    for (size_t line = 1; std::getline(rows, row); ++line) {
        if (!row.empty() && row.back() == '\r') row.pop_back();
        const auto split = row.find(' ');
        bool accepted = false;
        if (split != std::string::npos) {
            const std::string name = row.substr(0, split);
            const std::string_view type = std::string_view(row).substr(split + 1);
            if (schema_identifier(name)) {
                for (const auto &supported : types) {
                    if (type != supported.name) continue;
                    accepted = current.global_schema.emplace(name, supported.godot).second;
                    break;
                }
            }
        }
        if (!accepted) return reject("invalid or duplicate --globals schema entry at line " + std::to_string(line));
    }
    return true;
}

const Texture *find_texture(const StringName &name) {
    for (const auto &texture : state->textures) {
        if (texture.name == name) return &texture;
    }
    return nullptr;
}

bool validate_spatial_varyings(const SL::ShaderNode &shader) {
    int smooth = 0;
    int flat = 0;
    int light = 0;
    for (const auto &entry : shader.varyings) {
        const Varying &v = entry.value;
        if (v.array_size || v.type < SL::TYPE_INT || v.type > SL::TYPE_VEC4) {
            return reject("spatial varying '" + utf8(String(entry.key)) + "': expected a non-array float, int or uint scalar/vector");
        }
        if (v.interpolation != SL::INTERPOLATION_DEFAULT &&
                v.interpolation != SL::INTERPOLATION_FLAT && v.interpolation != SL::INTERPOLATION_SMOOTH) {
            return reject("spatial varying '" + utf8(String(entry.key)) + "': unsupported interpolation qualifier");
        }
        switch (v.stage) {
            case Varying::STAGE_VERTEX:
                if (v.interpolation == SL::INTERPOLATION_FLAT) {
                    if (++flat > 4) return reject("at most 4 flat spatial vertex varyings are supported");
                } else {
                    if (v.type < SL::TYPE_FLOAT) return reject("integer spatial vertex varyings must be flat");
                    if (++smooth > 4) return reject("at most 4 smooth spatial vertex varyings are supported");
                }
                if (smooth + flat > 7) return reject("at most 7 spatial vertex varying locations are supported");
                break;
            case Varying::STAGE_FRAGMENT:
                if (!shader.functions.has("light")) {
                    return reject("spatial varying '" + utf8(String(entry.key)) + "': fragment-written varying requires light()");
                }
                if (++light > 8) return reject("at most 8 spatial fragment-to-light varyings are supported");
                break;
            default:
                return reject("spatial varying '" + utf8(String(entry.key)) + "': expected an assignment in vertex() or fragment()");
        }
    }
    state->varyings.reserve(shader.varyings.size());
    return true;
}
}

// Hooks called only from the isolated upstream ShaderCompiler build.
void domiro_shader_parse_error(const String &message, int line, const String &path) {
    state->line = line;
    state->error_path = utf8(path);
    reject(utf8(message));
}

SL::DataType domiro_global_uniform_type(const StringName &name) {
    const auto found = state->global_schema.find(utf8(String(name)));
    return found == state->global_schema.end() ? SL::TYPE_MAX : found->second;
}

void domiro_shader_varying(const StringName &name, const String &symbol, const Varying &varying, int location) {
    if (state->host->mode != RSE::SHADER_SPATIAL) return;
    for (const auto &emitted : state->varyings) {
        if (emitted.symbol == symbol) {
            reject("spatial varying '" + utf8(String(name)) + "': duplicate generated symbol '" + utf8(symbol) + "'");
            return;
        }
    }
    state->varyings.push_back({name, symbol, varying.type, varying.interpolation == SL::INTERPOLATION_FLAT, location});
}

bool domiro_shader_validate(const SL::ShaderNode &shader) {
    const HostContext &context = state->context;
    if (!state->host->validate(shader, state->context, state->error)) return false;
    if (!context.allow_varyings && !shader.varyings.is_empty()) {
        return reject("custom varyings are not supported by the " + std::string(state->host->name) + " profile");
    }
    if (state->host->mode == RSE::SHADER_SPATIAL && !validate_spatial_varyings(shader)) return false;
    // Insertion order is the source declaration order, unlike material-only prop_order.
    for (const auto &entry : shader.uniforms) {
        const Uniform &u = entry.value;
        const std::string name = utf8(String(entry.key));
        if (name.size() > 64) return reject("uniform '" + name + "': identifier exceeds 64 bytes");
        if (u.scope == Uniform::SCOPE_GLOBAL && !u.default_value.is_empty()) {
            return reject("global uniform '" + name + "' cannot declare a shader default");
        }
        if (u.is_texture()) {
            if (u.array_size || u.scope != Uniform::SCOPE_LOCAL) {
                return reject("texture uniform '" + name + "' must be a non-array material sampler");
            }
            if (u.type != SL::TYPE_SAMPLER2D) return reject("texture uniform '" + name + "': only sampler2D host bindings are supported");
            const bool screen = u.hint == Uniform::HINT_SCREEN_TEXTURE &&
                (state->host->mode == RSE::SHADER_SPATIAL || state->host->mode == RSE::SHADER_CANVAS_ITEM);
            const bool depth = u.hint == Uniform::HINT_DEPTH_TEXTURE && state->host->mode == RSE::SHADER_SPATIAL;
            const bool normal_roughness = u.hint == Uniform::HINT_NORMAL_ROUGHNESS_TEXTURE &&
                    state->host->mode == RSE::SHADER_SPATIAL;
            const bool viewport = screen || depth || normal_roughness;
            if (viewport && (u.use_color || u.property_usage != PROPERTY_USAGE_DEFAULT)) {
                return reject("viewport texture sampler '" + name + "' cannot use an additional color or property hint");
            }
            // Viewport samplers have their own defaults, not material sampler settings.
            const auto filter = u.filter == SL::FILTER_DEFAULT ? (viewport ? SL::FILTER_NEAREST : context.defaults.default_filter) : u.filter;
            const auto repeat = u.repeat == SL::REPEAT_DEFAULT ? (viewport ? SL::REPEAT_DISABLE : context.defaults.default_repeat) : u.repeat;
            if ((depth || normal_roughness) && (filter != SL::FILTER_NEAREST || repeat != SL::REPEAT_DISABLE)) {
                return reject(std::string(depth ? "depth" : "normal/roughness") + " texture sampler '" + name +
                        "' requires filter_nearest and repeat_disable");
            }
            if (screen && (filter != SL::FILTER_NEAREST && filter != SL::FILTER_LINEAR &&
                    filter != SL::FILTER_NEAREST_MIPMAP && filter != SL::FILTER_LINEAR_MIPMAP)) {
                return reject("screen texture sampler '" + name + "': unsupported filter");
            }
            if (screen && state->host->mode == RSE::SHADER_CANVAS_ITEM) {
                const auto slot = state->textures.size();
                if (slot == max_material_samplers) return reject("at most four canvas screen samplers are supported");
                state->textures.push_back({entry.key, u.type, u.hint, filter, repeat, String("domiroScreen") + itos(slot)});
                continue;
            }
            if (context.allow_material_samplers) {
                const bool normal = state->host->mode == RSE::SHADER_SPATIAL && u.hint == Uniform::HINT_NORMAL;
                if ((!viewport && !normal && u.hint != Uniform::HINT_NONE) ||
                        (normal && u.use_color) || u.property_usage != PROPERTY_USAGE_DEFAULT) {
                    return reject("texture uniform '" + name + "': unsupported spatial sampler hint");
                }
                if (filter != SL::FILTER_NEAREST && filter != SL::FILTER_LINEAR &&
                        filter != SL::FILTER_NEAREST_MIPMAP && filter != SL::FILTER_LINEAR_MIPMAP) {
                    return reject("texture uniform '" + name + "': unsupported spatial sampler filter");
                }
                if (repeat != SL::REPEAT_DISABLE && repeat != SL::REPEAT_ENABLE) {
                    return reject("texture uniform '" + name + "': unsupported spatial sampler repeat mode");
                }
                const auto slot = state->textures.size();
                if (slot == max_material_samplers) return reject("at most four spatial material samplers are supported");
                // Godot keeps sampler source_color separately from the mutually exclusive texture hints.
                const auto hint = viewport || normal ? u.hint : u.use_color ? Uniform::HINT_SOURCE_COLOR : Uniform::HINT_NONE;
                state->textures.push_back({entry.key, u.type, hint, filter, repeat, String("godotSampler") + itos(slot)});
                continue;
            }
            const auto alias = context.texture_aliases.find(u.hint);
            if (alias == context.texture_aliases.end() || alias->second.empty()) {
                return reject("texture uniform '" + name + "' has no scalar material sampler backing in the " + state->host->name + " profile");
            }
            String symbol(alias->second.c_str());
            for (const auto &previous : state->textures) {
                if (previous.hint != u.hint) continue;
                if (previous.filter == filter && previous.repeat == repeat) {
                    symbol = previous.alias;
                    break;
                }
                // The image slot is the same, not necessarily the sampler.
                symbol = String(alias->second.c_str()) + "_alt" + itos(state->textures.size());
            }
            if (state->textures.size() == max_textures) return reject("at most 16 texture uniforms are supported");
            state->textures.push_back({entry.key, u.type, u.hint, filter, repeat, symbol});
            continue;
        }
        const UniformType *type = nullptr;
        for (const auto &supported : types) {
            if (supported.godot == u.type) {
                type = &supported;
                break;
            }
        }
        if (u.array_size || !type) {
            return reject("uniform '" + name + "': expected a supported non-array scalar, vector or matrix");
        }
        // hint_enum is an inspector label list, not a constraint on integer assignments.
        const bool color_hint = u.hint == Uniform::HINT_SOURCE_COLOR || u.hint == Uniform::HINT_COLOR_CONVERSION_DISABLED;
        if (!color_hint && u.hint != Uniform::HINT_NONE && u.hint != Uniform::HINT_RANGE && u.hint != Uniform::HINT_ENUM) {
            return reject("uniform '" + name + "': unsupported uniform hint");
        }
        const auto slot = state->bindings.empty() ? size_t(0) :
                state->bindings.back().slot + state->bindings.back().type.columns;
        if (slot + type->columns > max_uniforms) return reject("at most 16 non-texture uniform slots are supported");
        Binding binding{entry.key, *type, u.scope, slot};
        binding.source_color = u.hint == Uniform::HINT_SOURCE_COLOR;
        const bool has_default = !u.default_value.is_empty();
        if (has_default && u.default_value.size() != type->lanes()) {
            return reject("uniform '" + name + "': unexpected reflected default width");
        }
        for (int i = 0; i < type->lanes(); ++i) {
            switch (type->scalar) {
                case Scalar::Bool:
                    binding.value[i].boolean = has_default && u.default_value[i].boolean;
                    break;
                case Scalar::Int:
                    binding.value[i].sint = has_default ? u.default_value[i].sint : 0;
                    break;
                case Scalar::UInt:
                    binding.value[i].uint = has_default ? u.default_value[i].uint : 0;
                    break;
                case Scalar::Real: {
                    const float value = has_default ? u.default_value[i].real :
                            float((type->columns > 1 && i / type->width == i % type->width) || (color_hint && i == 3));
                    if (!std::isfinite(value)) return reject("uniform '" + name + "': default must be finite binary32");
                    binding.value[i].real = value;
                    break;
                }
            }
        }
        state->bindings.push_back(std::move(binding));
    }
    return true;
}

String domiro_uniform_expression(const StringName &name) {
    for (size_t i = 0; i < state->bindings.size(); ++i) {
        const Binding &binding = state->bindings[i];
        if (binding.name == name) {
            const String slot = itos(binding.slot);
            if (binding.type.columns > 1) {
                String expression = String(binding.type.name) + "(";
                for (int col = 0; col < binding.type.columns; ++col) {
                    if (col) expression += ",";
                    expression += String("domiro_float_uniform(") + itos(binding.slot + col) + ")" +
                            swizzles[binding.type.width - 1];
                }
                return expression + ")";
            }
            if (binding.type.godot == SL::TYPE_BOOL) return String("domiro_bool_uniform(") + slot + ")";
            if (binding.type.godot == SL::TYPE_INT) return String("domiro_int_uniform(") + slot + ")";
            const char *accessor = binding.type.scalar == Scalar::Bool ? "(domiro_bvec_uniform(" :
                    binding.type.scalar == Scalar::Int ? "(domiro_ivec_uniform(" :
                    binding.type.scalar == Scalar::UInt ? "(domiro_uvec_uniform(" : "(domiro_float_uniform(";
            return String(accessor) + slot + ")" + swizzles[binding.type.width - 1] + ")";
        }
    }
    reject("internal shader error: uniform was not reflected");
    return {};
}

String domiro_texture_expression(const StringName &name) {
    if (const auto *texture = find_texture(name)) return texture->alias;
    reject("internal shader error: texture was not reflected");
    return {};
}

bool domiro_combined_sampler(const StringName &name) {
    if (find_texture(name)) return true;
    const auto *sampler = state->context.defaults.custom_samplers.getptr(name);
    return sampler && sampler->is_empty();
}

bool domiro_combined_sampler_argument(const SL::FunctionNode::Argument &arg) {
    if (!SL::is_sampler_type(arg.type)) return false;
    if (arg.tex_builtin_check) return domiro_combined_sampler(arg.tex_builtin);
    return true;
}

// StringName explicitly grants these engine lifecycle functions setup/cleanup access.
void register_core_types() { StringName::setup(); }
void unregister_core_types() { StringName::cleanup(); }

namespace {
void emit_json(const CompileState &compile, const ShaderCompiler::GeneratedCode &generated) {
    std::ostringstream json;
    json.imbue(std::locale::classic());
    json << std::boolalpha << std::setprecision(9) << "{\"mode\":" << json_string(compile.host->name)
         << ",\"uniformSize\":" << (compile.bindings.empty() ? 0 : 256)
         << ",\"uniformDeclarations\":" << json_string(compile.bindings.empty() ? "" : "uvec4 values[16];\n")
         << ",\"uniforms\":[";
    for (size_t slot = 0; slot < compile.bindings.size(); ++slot) {
        const Binding &u = compile.bindings[slot];
        if (slot) json << ',';
        json << "{\"name\":" << json_string(utf8(String(u.name))) << ",\"type\":\"" << u.type.name
             << "\",\"scope\":\"" << (u.scope == Uniform::SCOPE_GLOBAL ? "global" : u.scope == Uniform::SCOPE_INSTANCE ? "instance" : "material")
             << (u.source_color ? "\",\"color\":\"srgb" : "")
             << "\",\"offset\":" << u.slot * 16 << ",\"value\":[";
        for (int i = 0; u.scope != Uniform::SCOPE_GLOBAL && i < u.type.lanes(); ++i) {
            if (i) json << ',';
            switch (u.type.scalar) {
                case Scalar::Bool: json << u.value[i].boolean; break;
                case Scalar::Int: json << u.value[i].sint; break;
                case Scalar::UInt: json << u.value[i].uint; break;
                case Scalar::Real: json << u.value[i].real; break;
            }
        }
        json << "]}";
    }
    json << "],\"textures\":[";
    bool comma = false;
    for (const auto &t : compile.textures) {
        if (comma) json << ',';
        comma = true;
        json << "{\"name\":" << json_string(utf8(String(t.name))) << ",\"type\":" << json_string(utf8(SL::get_datatype_name(t.type)))
             << ",\"hint\":" << json_string(utf8(SL::get_uniform_hint_name(t.hint))) << ",\"alias\":" << json_string(utf8(t.alias))
             << ",\"filter\":" << json_string(utf8(SL::get_texture_filter_name(t.filter)))
             << ",\"repeat\":" << json_string(utf8(SL::get_texture_repeat_name(t.repeat))) << '}';
    }
    json << "],\"varyings\":[";
    comma = false;
    for (const auto &v : compile.varyings) {
        if (comma) json << ',';
        comma = true;
        json << "{\"name\":" << json_string(utf8(String(v.name))) << ",\"symbol\":" << json_string(utf8(v.symbol))
             << ",\"type\":" << json_string(utf8(SL::get_datatype_name(v.type)))
             << ",\"interpolation\":\"" << (v.flat ? "flat" : "smooth")
             << "\",\"storage\":\"" << (v.location < 0 ? "light" : "vertex")
             << "\",\"location\":" << v.location << '}';
    }
    json << "],\"globals\":{\"vertex\":" << json_string(utf8(generated.stage_globals[ShaderCompiler::STAGE_VERTEX]))
         << ",\"fragment\":" << json_string(utf8(generated.stage_globals[ShaderCompiler::STAGE_FRAGMENT]))
         << ",\"compute\":" << json_string(utf8(generated.stage_globals[ShaderCompiler::STAGE_COMPUTE]))
         << "},\"stages\":{";
    comma = false;
    for (const auto &entry : compile.context.actions.entry_point_stages) {
        if (comma) json << ',';
        comma = true;
        const String *body = generated.code.getptr(String(entry.key));
        // A semantically empty Godot body remains an empty ABI stage.
        json << json_string(utf8(String(entry.key))) << ':' << json_string(body && body->strip_edges() != "{\n\t}" ? utf8(*body) : "");
    }
    json << "},\"flags\":{";
    comma = false;
    for (const auto &[name, value] : compile.context.flags) {
        if (comma) json << ',';
        comma = true;
        json << json_string(name) << ':';
        if (const auto *str = std::get_if<std::string>(&value)) json << json_string(*str);
        else if (const auto *number = std::get_if<int>(&value)) json << *number;
        else json << std::get<bool>(value);
    }
    json << "},\"defines\":[";
    comma = false;
    for (const String &define : generated.defines) {
        if (comma) json << ',';
        comma = true;
        json << json_string(utf8(define));
    }
    json << "]}\n";
    std::cout << json.str();
}

int run(const std::filesystem::path &path, const std::optional<std::filesystem::path> &schema,
        const std::string &virtual_path, const std::optional<std::filesystem::path> &include_path) {
    const auto u8_path = path.u8string();
    const std::string display_path(u8_path.begin(), u8_path.end());
    CompileState current;
    state = &current;
    auto fail = [&](const std::string &message) {
        std::cerr << (current.error_path.empty() ? display_path : current.error_path);
        if (current.line > 0) std::cerr << ':' << current.line;
        std::cerr << ": " << message << '\n';
        return 1;
    };
    if (schema && !load_schema(*schema, current)) return fail(current.error);
    PreprocessInput snapshot;
    if (include_path) {
        if (!PreprocessInput::valid_source_path(virtual_path)) return fail("invalid canonical --source-path");
        if (!snapshot.load(*include_path, current.error)) return fail(current.error);
    }
    if (path.extension() != ".gdshader" && path.extension() != ".shader") return fail("expected a .gdshader or .shader input file");
    std::error_code path_error;
    if (!std::filesystem::is_regular_file(path, path_error)) return fail("expected a regular shader file");
    std::ifstream input(path, std::ios::binary);
    if (!input) return fail("could not open shader source");
    std::string bytes(max_source + 1, '\0');
    input.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    const auto size = static_cast<size_t>(input.gcount());
    if (input.bad()) return fail("could not read shader source");
    if (size > max_source) return fail("shader source exceeds 256 KiB");
    bytes.resize(size);
    if (bytes.find('\0') != std::string::npos) return fail("shader source contains a NUL byte");
    String raw_source;
    if (!PreprocessInput::decode(bytes, raw_source)) return fail("invalid UTF-8 shader source");
    String source;
    ShaderPreprocessor preprocessor;
    String preprocess_error;
    ShaderPreprocessor::FilePosition position;
    const String source_path(virtual_path.c_str());
    if (preprocessor.preprocess(raw_source, source_path, source, PreprocessInput::resolve,
                &snapshot, preprocess_error, position) != OK) {
        if (!snapshot.missing.empty()) {
#ifdef _WIN32
            if (_setmode(_fileno(stdout), _O_BINARY) < 0) return fail("could not write missing include path");
#endif
            std::cout << snapshot.missing << '\n';
            return std::cout ? 3 : 1;
        }
        current.line = position.line;
        if (!position.file.is_empty() && (include_path || position.file != source_path)) current.error_path = utf8(position.file);
        return fail(preprocess_error.is_empty() ? "Godot ShaderPreprocessor failed" : utf8(preprocess_error));
    }
    String mode = SL::get_shader_type(source);
    if (mode.is_empty() && source.contains_char('@')) {
        // Upstream's mode probe does not know about the ShaderLanguage include
        // markers. The parser still receives the full source and source locations.
        const std::string processed = utf8(source);
        std::string probe;
        probe.reserve(processed.size());
        for (std::string_view rest = processed; !rest.empty();) {
            const auto newline = rest.find('\n');
            const auto line = rest.substr(0, newline);
            const auto first = line.find_first_not_of(" \t");
            if (first == line.npos || (!line.substr(first).starts_with("@@>") && !line.substr(first).starts_with("@@<"))) {
                probe.append(line);
                probe += '\n';
            }
            rest.remove_prefix(newline == rest.npos ? rest.size() : newline + 1);
        }
        mode = SL::get_shader_type(String::utf8(probe.data(), static_cast<int>(probe.size())));
    }
    for (const auto *host : hosts) {
        if (mode == host->name) { current.host = host; break; }
    }
    if (!current.host) return fail("unsupported shader_type; expected spatial, canvas_item, particles, sky, fog or texture_blit");

    ShaderTypes shader_types;
    ShaderCompiler compiler;
    current.host->configure(current.context);
    auto &context = current.context;
    auto &actions = context.actions;
    auto &defaults = context.defaults;
    defaults.renames["PI"] = "3.14159265358979323846";
    defaults.renames["TAU"] = "6.28318530717958647692";
    defaults.renames["E"] = "2.71828182845904523536";
    context.track_usage("TIME", "usesTime");
    context.track_usage("DISCARD", "usesDiscard");
    HashMap<StringName, Uniform> reflected;
    actions.uniforms = &reflected;
    // Upstream usage tracking includes AST references and stage-function calls.
    std::map<std::string, bool> unsupported;
    auto block_builtin = [&](const StringName &name) {
        if (defaults.renames.has(name)) return;
        auto [entry, inserted] = unsupported.try_emplace(utf8(String(name)), false);
        if (inserted) actions.usage_flag_pointers[name] = &entry->second;
    };
    for (const auto &stage : shader_types.get_functions(current.host->mode)) {
        for (const auto &builtin : stage.value.built_ins) block_builtin(builtin.key);
        for (const auto &func : stage.value.stage_functions) block_builtin(func.key);
    }
    compiler.initialize(defaults);
    ShaderCompiler::GeneratedCode generated;
    if (compiler.compile(current.host->mode, source, &actions, include_path ? source_path : String(), generated) != OK || !current.error.empty()) {
        return fail(current.error.empty() ? "Godot ShaderCompiler failed" : current.error);
    }
    if (!current.textures.empty() && (context.allow_material_samplers || current.host->mode == RSE::SHADER_CANVAS_ITEM)) {
        // Generated globals contain helpers reachable from this stage; this also
        // rejects passing a material sampler to a vertex helper.
        const String *body = generated.code.getptr("vertex");
        const std::string vertex = utf8(generated.stage_globals[ShaderCompiler::STAGE_VERTEX]) + '\n' +
            (body ? utf8(*body) : "");
        constexpr std::string_view identifier_chars = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_";
        for (auto start = vertex.find_first_of(identifier_chars); start != vertex.npos;) {
            const auto end = vertex.find_first_not_of(identifier_chars, start);
            const auto token = std::string_view(vertex).substr(start, end == vertex.npos ? end : end - start);
            for (const auto& texture : current.textures) {
                if (token == utf8(texture.alias)) {
                    return fail("viewport and spatial material samplers are supported only in fragment stages, not vertex()");
                }
            }
            start = vertex.find_first_of(identifier_chars, end);
        }
    }
    if (!context.allow_discard && std::get<bool>(context.flags.at("usesDiscard"))) return fail("unsupported built-in 'DISCARD'");
    for (const auto &[name, used] : unsupported) {
        if (used) return fail("unsupported " + std::string(current.host->name) + " built-in '" + name + "'");
    }
    // Godot's ALPHA usage flag only becomes available after lowering.
    if (context.flags.contains("stencilOp") && !std::get<bool>(context.flags.at("writesAlpha"))) {
        return fail("spatial stencil requires authored ALPHA");
    }
    context.flags["usesVertexTime"] = generated.uses_vertex_time;
    context.flags["usesFragmentTime"] = generated.uses_fragment_time;
    emit_json(current, generated);
    return std::cout ? 0 : 1;
}
}

#ifdef _WIN32
int wmain(int argc, wchar_t **argv) {
#else
int main(int argc, char **argv) {
#endif
    auto usage = []() {
        std::cerr << "usage: domiro-godot-shader <file.gdshader|file.shader> [--globals schema]"
                     " [--source-path res://path --include-snapshot snapshot]\n";
        return 2;
    };
    if (argc < 2) return usage();
    std::optional<std::filesystem::path> schema;
    std::optional<std::filesystem::path> snapshot;
    std::string virtual_path = "res://authored.gdshader";
    int next = 2;
    if (next < argc && std::filesystem::path(argv[next]) == "--globals") {
        if (argc - next < 2) return usage();
        schema.emplace(argv[next + 1]);
        next += 2;
    }
    if (next < argc) {
        if (argc - next != 4 || std::filesystem::path(argv[next]) != "--source-path" ||
                std::filesystem::path(argv[next + 2]) != "--include-snapshot") return usage();
        const auto path = std::filesystem::path(argv[next + 1]).u8string();
        virtual_path.assign(path.begin(), path.end());
        snapshot.emplace(argv[next + 3]);
    }
    register_core_types();
    const int result = run(argv[1], schema, virtual_path, snapshot);
    unregister_core_types();
    return result;
}
