// SPDX-License-Identifier: MIT
#include "pose_assets.hpp"
#include "../runtime/packed_geometry.hpp"
#include <json.hpp>

#include <charconv>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <limits>
#include <locale>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {
using namespace domiro::animation;
using Json = nlohmann::json;
namespace fs = std::filesystem;
constexpr std::string_view coordinate_system = "right-handed-y-up";

[[noreturn]] void invalid(std::string_view field, std::string_view message) {
    throw std::runtime_error(std::string(field) + ": " + std::string(message));
}

std::string readFile(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) invalid(path.u8string(), "cannot open JSON input");
    std::string contents{std::istreambuf_iterator<char>(in), {}};
    if (in.bad()) invalid(path.u8string(), "cannot read JSON input");
    return contents;
}

std::string readPackedPoseFile(const fs::path& path) {
    auto size = fs::file_size(path);
    if (!size || size > 64*1024*1024) invalid("--asset", "packed pose outside size budget");
    std::string contents(static_cast<std::size_t>(size),'\0');
    std::ifstream in(path,std::ios::binary);
    if (!in.read(contents.data(),static_cast<std::streamsize>(size)) ||
        in.peek() != std::char_traits<char>::eof() || in.bad()) invalid("--asset", "cannot read packed pose");
    return contents;
}

void writeJson(std::ostream& out, const PoseAsset& mesh, const std::vector<Vec3>& positions) {
    out << std::setprecision(std::numeric_limits<double>::max_digits10)
        << "{\"version\":1,\"coordinateSystem\":\"" << coordinate_system << "\",\"sourceVertexIds\":[";
    for (std::size_t i = 0; i < mesh.sourceVertexIds().size(); ++i) {
        if (i) out << ',';
        out << Json(mesh.sourceVertexIds()[i]);
    }
    out << "],\"positions\":[";
    for (std::size_t i = 0; i < positions.size(); ++i) {
        if (i) out << ',';
        const auto [x, y, z] = positions[i];
        out << '[' << x << ',' << y << ',' << z << ']';
    }
    out << "],\"triangles\":[";
    for (std::size_t i = 0; i < mesh.triangles().size(); ++i) {
        if (i) out << ',';
        const auto [a, b, c] = mesh.triangles()[i];
        out << '[' << a << ',' << b << ',' << c << ']';
    }
    out << "]}\n";
}

void writeTriangles(std::ostream& out, const PoseAsset& mesh, const std::vector<Vec3>& positions) {
    out << std::setprecision(std::numeric_limits<float>::max_digits10) << "DOMIRO_TRIANGLES 1\n";
    for (const auto& indices : mesh.triangles()) {
        for (std::size_t i = 0; i < indices.size(); ++i) {
            if (i) out << ' ';
            const auto [x, y, z] = positions[indices[i]];
            out << static_cast<float>(x) << ' ' << static_cast<float>(y) << ' ' << static_cast<float>(z);
        }
        out << '\n';
    }
}

struct Flags {
    fs::path asset, mesh, rig, skin, clip, output, geometry;
    std::string mesh_path;
    double time = std::numeric_limits<double>::quiet_NaN();
    Playback playback = Playback::Clamp;
    bool triangles = false;
};

void usage() {
    std::cerr << "Usage: domiro-pose --mesh <compiled.json> --rig <rig.json> --skin <skin.json>\n"
                 "                   --clip <clip.json> --time <seconds> [--mesh-path <path>]\n"
                 "       domiro-pose --asset <compiled.pose.json> [--geometry <scene.tri>] [--clip <name> --time <seconds>]\n"
                 "       Either mode: [--loop] [--format json|tri] [--output <new-file>]\n";
}

#ifdef _WIN32
using Arg = wchar_t;
#else
using Arg = char;
#endif

Flags readFlags(int argc, Arg** argv) {
    Flags flags;
    bool has_format = false;
    for (int i = 1; i < argc; ++i) {
        const auto key = fs::path(argv[i]).u8string();
        if (key == "--loop") {
            if (flags.playback == Playback::Loop) invalid(key, "duplicate flag");
            flags.playback = Playback::Loop;
            continue;
        }
        if (++i == argc) invalid(key, "expected a value");
        const fs::path value = argv[i];
        if (value.empty()) invalid(key, "expected a nonempty value");
        fs::path* path = nullptr;
        if (key == "--mesh") path = &flags.mesh;
        else if (key == "--rig") path = &flags.rig;
        else if (key == "--skin") path = &flags.skin;
        else if (key == "--clip") path = &flags.clip;
        else if (key == "--output") path = &flags.output;
        else if (key == "--asset") path = &flags.asset;
        else if (key == "--geometry") path = &flags.geometry;
        if (path) {
            if (!path->empty()) invalid(key, "duplicate flag");
            *path = value;
        } else if (key == "--time") {
            if (std::isfinite(flags.time)) invalid(key, "duplicate flag");
            const auto input = value.u8string();
            const auto end = input.data() + input.size();
            const auto parsed = std::from_chars(input.data(), end, flags.time, std::chars_format::general);
            if (parsed.ec != std::errc{} || parsed.ptr != end || !std::isfinite(flags.time)) invalid(key, "expected finite seconds");
        } else if (key == "--mesh-path") {
            if (!flags.mesh_path.empty()) invalid(key, "duplicate flag");
            flags.mesh_path = value.u8string();
        } else if (key == "--format") {
            if (has_format) invalid(key, "duplicate flag");
            const auto format = value.u8string();
            if (format != "json" && format != "tri") invalid(key, "expected json or tri");
            flags.triangles = format == "tri";
            has_format = true;
        } else {
            invalid(key, "unknown option");
        }
    }
    if (flags.asset.empty() && !flags.geometry.empty()) invalid("--geometry", "requires --asset");
    if (!flags.asset.empty()) {
        if (!flags.mesh.empty() || !flags.rig.empty() || !flags.skin.empty() || !flags.mesh_path.empty()) {
            invalid("options", "--asset cannot be combined with mesh or binding inputs");
        }
        const bool named_clip = !flags.clip.empty();
        if (named_clip != std::isfinite(flags.time) || (!named_clip && flags.playback == Playback::Loop)) {
            invalid("options", "supply both --clip and --time to sample an animation");
        }
    } else if (flags.mesh.empty() || flags.rig.empty() || flags.skin.empty() ||
               flags.clip.empty() || !std::isfinite(flags.time)) {
        invalid("options", "--mesh, --rig, --skin, --clip and --time are required without --asset");
    }
    return flags;
}

void run(const Flags& flags) {
    const auto asset = [&] {
        if (flags.asset.empty()) {
            return preparePoseAsset(readFile(flags.mesh),readFile(flags.rig),readFile(flags.skin),
                                    readFile(flags.clip),flags.mesh_path);
        }
        if (flags.geometry.empty()) return preparePoseAsset(readFile(flags.asset));
        const auto content = readPackedPoseFile(flags.asset);
        const auto geometry = domiro::packed::load(flags.geometry);
        if (!geometry) invalid("--geometry", "expected indexed scene.tri for domiro.pose/3");
        return preparePoseAsset(content,geometry->meshes,geometry->digest);
    }();
    PoseInstance instance(asset);
    if (!flags.clip.empty()) {
        instance.sample(flags.asset.empty() ? "clip" : flags.clip.u8string(), flags.time, flags.playback);
    }
    const auto& positions = instance.positions();
    const double limit = flags.triangles ? std::numeric_limits<float>::max() : std::numeric_limits<double>::max();
    for (const auto [x, y, z] : positions) {
        if (!(std::abs(x) <= limit && std::abs(y) <= limit && std::abs(z) <= limit)) {
            invalid("sample", "deformed position out of range for output format");
        }
    }
    if (flags.triangles && asset->triangles().size() > 1'000'000) invalid("sample", "renderer triangle limit exceeded");
    std::ofstream file;
    if (!flags.output.empty()) {
        if (fs::exists(fs::symlink_status(flags.output))) invalid("--output", "output already exists");
        file.open(flags.output, std::ios::binary);
        if (!file) invalid("--output", "cannot open output");
    }
    auto& out = flags.output.empty() ? std::cout : static_cast<std::ostream&>(file);
    out.imbue(std::locale::classic());
    if (flags.triangles) writeTriangles(out, *asset, positions);
    else writeJson(out, *asset, positions);
    if (file.is_open()) file.close();
    else out.flush();
    if (!out) invalid("output", "write failed");
}
} // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t** argv) {
#else
int main(int argc, char** argv) {
#endif
    if (argc == 2 && fs::path(argv[1]).u8string() == "--help") {
        usage();
        return 0;
    }
    Flags flags;
    try {
        flags = readFlags(argc, argv);
    } catch (const std::exception& error) {
        std::cerr << "domiro-pose: " << error.what() << '\n';
        usage();
        return 2;
    }
    try {
        run(flags);
    } catch (const std::exception& error) {
        std::cerr << "domiro-pose: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
