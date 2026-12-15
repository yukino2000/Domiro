// SPDX-License-Identifier: MIT
#include "bytecode_cache.hpp"
#include "bytecode_platform.hpp"
#include "behavior_digest.hpp"
#include "js_host_bytecode.h"
#include "package_verification.hpp"
#include "../runtime-host/vendor/json.hpp"
#include <utility>

namespace domiro {
namespace {
using namespace bytecode_detail;
using Json = nlohmann::json;
constexpr std::size_t compilerLimit = 512 * 1024 * 1024;
constexpr std::size_t artifactLimit = 4 * DOMIRO_JS_BYTECODE_LIMIT + 128 * 1024;

std::string digest(std::string_view bytes) { return behavior::sha256(bytes.data(), bytes.size()); }

unsigned digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    throw std::runtime_error("invalid local behavior cache encoding");
}
std::string unhex(std::string_view text) {
    require(text.size() % 2 == 0);
    std::string result(text.size() / 2, '\0');
    for (std::size_t i = 0; i < result.size(); ++i)
        result[i] = static_cast<char>((digit(text[2 * i]) << 4) | digit(text[2 * i + 1]));
    return result;
}
std::string mac(std::string_view key, std::string_view context, std::string_view payload) {
    require(key.size() == 32);
    std::string inner(64, '\x36'), outer(64, '\x5c');
    for (std::size_t i = 0; i < key.size(); ++i) { inner[i] ^= key[i]; outer[i] ^= key[i]; }
    inner.append(context);
    inner.append(payload);
    outer.append(unhex(digest(inner)));
    return digest(outer);
}
bool authentic(std::string_view expected, std::string_view value) {
    if (expected.size() != value.size()) return false;
    unsigned diff = 0;
    for (std::size_t i = 0; i < expected.size(); ++i) diff |= expected[i] ^ value[i];
    return diff == 0;
}

struct Scratch {
    fs::path path;
    explicit Scratch(const fs::path& cache) {
        const auto entropy = randomBytes();
        path = cache / ("work-" + behavior::hexBytes(reinterpret_cast<const std::uint8_t*>(entropy.data()), 16));
#ifdef _WIN32
        require(CreateDirectoryW(path.c_str(), nullptr));
#else
        require(::mkdir(path.c_str(), 0700) == 0);
#endif
    }
    ~Scratch() {
        std::error_code error;
        fs::remove_all(path, error);
    }
};

std::string readKey(const fs::path& root, bool populate) {
    const auto path = root / "secret.key";
    if (populate && fs::symlink_status(path).type() == fs::file_type::not_found) {
        Scratch scratch(root);
        const auto temporary = scratch.path / "key";
        writeNew(temporary, randomBytes());
        (void)publish(temporary, path, false); // Another producer may win; never replace a key.
    }
    auto key = readFile(path, 32, true);
    require(key.size() == 32);
    return key;
}

struct Binding {
    std::string sourceHash, imageHash, bytes;
};
struct Artifact {
    std::string fingerprint;
    std::vector<Binding> parts;
};
Artifact decode(std::string_view raw, const Json& request, std::string_view expectedFingerprint = {}) {
    const auto doc = Json::parse(raw, [](int depth, Json::parse_event_t, Json&) { require(depth <= 8); return true; });
    require(doc.is_object() && doc.size() == 4 && doc.at("format") == "domiro.behavior.bytecode/1" &&
            doc.at("releaseId") == request.at("releaseId"));
    const auto& fingerprint = doc.at("buildFingerprint").get_ref<const std::string&>();
    require(!fingerprint.empty() && fingerprint.size() <= 256 &&
            (expectedFingerprint.empty() || expectedFingerprint == fingerprint));
    const auto& rows = doc.at("bindings");
    const auto& bindings = request.at("behaviors");
    require(rows.is_array() && rows.size() == bindings.size());
    Artifact result{std::string(fingerprint), {}};
    result.parts.reserve(rows.size());
    std::size_t total = 0;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const auto& row = rows.at(i); const auto& binding = bindings.at(i);
        const auto sourceHash = digest(binding.at("source").get_ref<const std::string&>());
        require(row.is_object() && row.size() == 5 && row.at("model") == binding.at("model") &&
                row.at("label") == binding.at("label") && row.at("sourceSha256") == sourceHash);
        const auto& hex = row.at("bytecodeHex").get_ref<const std::string&>();
        require(!hex.empty() && hex.size() <= 2 * DOMIRO_JS_BYTECODE_LIMIT);
        auto bytes = unhex(hex);
        total += bytes.size();
        require(total <= 2 * DOMIRO_JS_BYTECODE_LIMIT);
        auto imageHash = digest(bytes);
        require(row.at("bytecodeSha256") == imageHash);
        result.parts.push_back({sourceHash, std::move(imageHash), std::move(bytes)});
    }
    return result;
}

std::string runtimeFingerprint(const package_verification::BehaviorComponent& component) {
    const package_verification::LoadedBehaviorComponent library(component);
    const auto query = reinterpret_cast<DomiroBehaviorQueryV1>(library.symbol(DOMIRO_BEHAVIOR_COMPONENT_SYMBOL));
    const auto* api = query ? query() : nullptr;
    require(api && api->abi_version == DOMIRO_BEHAVIOR_COMPONENT_ABI &&
            api->struct_size >= offsetof(DomiroBehaviorComponentV1, create_with_capabilities) && api->build_fingerprint);
    return api->build_fingerprint;
}

std::string compilerDigest(const fs::path& path, bool web) {
    require(path.is_absolute() && path.filename() == compilerName);
    const auto bytes = readFile(path, compilerLimit, false);
    require(!bytes.empty());
    const auto hash = digest(bytes);
    const auto catalogue = executableDirectory() / "engines.json";
    if (fs::symlink_status(catalogue).type() != fs::file_type::not_found) {
#ifdef _WIN32
        constexpr auto platform = "win32-x64", name = "domiro-behavior.exe";
#else
        constexpr auto platform = "linux-x64", name = "domiro-behavior";
#endif
        const auto doc = Json::parse(readFile(catalogue, 1024 * 1024, false),
                                     [](int depth, Json::parse_event_t, Json&) { require(depth <= 8); return true; });
        const auto& files = doc.at("platforms").at(platform).at(web ? "web" : "js").at("files");
        require(files.is_array() && files.size() <= 256);
        std::size_t matched = 0;
        for (const auto& item : files) if (item.at("path") == name) {
            ++matched;
            require(item.at("size") == bytes.size() && item.at("sha256") == hash);
        }
        require(matched == 1);
    }
    return hash;
}
} // namespace

struct AuthorizedBehavior::State {
    std::string source;
    package_verification::BehaviorComponent component;
    Artifact artifact;
    std::vector<DomiroBehaviorTrustedBytecode> paired;
    bool hit = false;

    void set(Artifact next, bool cacheHit) {
        std::vector<DomiroBehaviorTrustedBytecode> views;
        views.reserve(next.parts.size());
        artifact = std::move(next);
        for (const auto& part : artifact.parts) {
            views.push_back({artifact.fingerprint.c_str(), part.sourceHash.c_str(), part.imageHash.c_str(),
                             reinterpret_cast<const std::uint8_t*>(part.bytes.data()), part.bytes.size()});
        }
        paired = std::move(views);
        hit = cacheHit;
    }
};

std::optional<AuthorizedBehavior> AuthorizedBehavior::read(const std::filesystem::path& manifest,
    std::string_view exactManifestBytes, BytecodeCacheMode mode, const std::filesystem::path& compiler) {
    auto state = std::make_unique<State>();
    auto source = package_verification::read(manifest, exactManifestBytes, &state->component);
    if (!source) return std::nullopt;
    state->source = std::move(*source);
    const bool populate = mode == BytecodeCacheMode::populate;
    bool invokedCompiler = false;
    try {
        // Runs never execute the compiler or probe an additional runtime DLL.
        // Only a producer with the private key can authorize stencil bytes.
        const auto base = userProfile() / ".domiro";
        const auto cache = base / "stencil-cache-v1";
        privateDirectory(base, populate);
        privateDirectory(cache, populate);
        const auto request = Json::parse(state->source); // Already validated by package_verification.
        const auto context = digest(Json::array({"domiro.local.behavior-stencil-cache/1",
                                                 state->component.sha256, digest(state->source)}).dump());
        const auto entry = cache / (context + ".stencil");
        const auto secret = readKey(cache, populate);
        try {
            const auto content = readFile(entry, artifactLimit + 65, true);
            require(content.size() > 65 && content[64] == '\n');
            const std::string_view view(content);
            const auto payload = view.substr(65);
            require(authentic(mac(secret, context, payload), view.substr(0, 64)));
            state->set(decode(payload, request), true);
        } catch (const std::exception&) {
            if (populate) {
                const auto tool = compiler.empty() ? executableDirectory() / compilerName : compiler;
                const bool web = Json::parse(exactManifestBytes).contains("webSurfaces");
                const auto compilerHash = compilerDigest(tool, web);
                const auto fingerprint = runtimeFingerprint(state->component);
                require(!fingerprint.empty() && fingerprint.size() <= 256);
                Scratch scratch(cache);
                const auto in = scratch.path / "in.json", out = scratch.path / "out.json";
                writeNew(in, state->source);
                invokedCompiler = true;
                compile(tool, tool.parent_path(), in, out);
                auto payload = readFile(out, artifactLimit, true);
                auto decoded = decode(payload, request, fingerprint);
                require(compilerHash == compilerDigest(tool, web));
                const auto freshSource = package_verification::read(manifest, exactManifestBytes);
                require(freshSource && *freshSource == state->source);
                const auto temp = scratch.path / "entry";
                writeNew(temp, mac(secret, context, payload) + '\n' + payload);
                require(publish(temp, entry, true));
                state->set(std::move(decoded), false);
            }
        }
    } catch (const std::exception&) {
        // Missing/mismatched tools, unsupported filesystem, and corrupt cache are source-only.
    }
    // This gate is intentionally outside cache fallback, including after a child compile.
    if (invokedCompiler && package_verification::read(manifest, exactManifestBytes) != std::optional(state->source))
        throw std::runtime_error("packed behavior changed during cache lookup");
    return AuthorizedBehavior(std::move(state));
}

AuthorizedBehavior::AuthorizedBehavior(std::unique_ptr<State> state) : state_(std::move(state)) {}
AuthorizedBehavior::~AuthorizedBehavior() = default;
AuthorizedBehavior::AuthorizedBehavior(AuthorizedBehavior&&) noexcept = default;
AuthorizedBehavior& AuthorizedBehavior::operator=(AuthorizedBehavior&&) noexcept = default;
const std::string& AuthorizedBehavior::source() const noexcept { return state_->source; }
const package_verification::BehaviorComponent& AuthorizedBehavior::component() const noexcept { return state_->component; }
const std::vector<DomiroBehaviorTrustedBytecode>& AuthorizedBehavior::paired() const noexcept { return state_->paired; }
bool AuthorizedBehavior::cacheHit() const noexcept { return state_->hit; }
} // namespace domiro
