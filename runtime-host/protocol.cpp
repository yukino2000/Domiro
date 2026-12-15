#include "host.hpp"
#include "../behavior-session/scene_behavior.hpp"
#include "../behavior-session/event_delivery.hpp"
#include "../js-host/framework_event_types.hpp"
#include "native_motion.hpp"
#include "mixed_step.hpp"
#include "event_grants.hpp"
#include "package_verification.hpp"
#include "bytecode_cache.hpp"
#include <cstdio>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <initializer_list>
#include <set>
#include <fstream>
#include <random>
#include <stdexcept>
#include <unordered_set>
#include <utility>

namespace domiro {
struct Host::BehaviorState {
    explicit BehaviorState(const AuthorizedBehavior& verified,const std::string& run,
                           SceneBehavior::PublishValidator publish,bool requireMixedStep = false)
        : runtime(std::in_place, verified.source(), verified.paired(), requireMixedStep, nullptr,
            [](void*,const char* binding,const DomiroJsError* error){
                std::fprintf(stderr,"domiro-host: behavior binding '%s' disabled (%s)\n",binding,error->phase);
            },run.c_str(),std::move(publish),&verified.component()),
          interval(std::max(std::chrono::ceil<Clock::duration>(Ms{1}),
              std::chrono::ceil<Clock::duration>(std::chrono::duration<double>(runtime->stepSeconds())))) {
        runtime->setInputPump([this](SceneBehavior& owner){
            std::size_t count=0;
            const auto drain=[&](auto& queue,std::size_t limit){
                while(!queue.empty()&&count<limit){
                    const auto& row=queue.front();
                    count+=owner.enqueue(row.occurrence,row.type,row.data);
                    queue.pop_front();
                }
            };
            drain(pending,connections.empty()?DOMIRO_JS_MESSAGE_LIMIT:DOMIRO_JS_MESSAGE_LIMIT-1);
            drain(connections,DOMIRO_JS_MESSAGE_LIMIT);
        });
    }

    std::optional<SceneBehavior> runtime;
    std::map<behavior::FrameworkEventKey,std::vector<std::string>> frameworkTargets;
    struct Delivery { BehaviorOccurrence occurrence; std::string type; Json data; };
    std::deque<Delivery> pending,connections; // Serving thread only; one latest attachment snapshot per active occurrence.
    Clock::duration interval;
    Time last;
    Time wake;
    Json failure;
};

struct Host::NativeEventState : EventDelivery<NativeMotion::Occurrence> {
    bool offerTo(NativeMotion& runtime,const Targets& ids,std::string_view type,const Json& data){
        return offer(ids,type,data,[&](const auto& id)->std::optional<NativeMotion::Occurrence>{
            const auto token=runtime.occurrence(id);
            return runtime.isCurrent(token)?std::optional{token}:std::nullopt;
        });
    }
};

struct Host::MixedBehaviorState {
    MixedBehaviorState(NativeMotion& native, SceneBehavior& js)
        : coordinator(native, js),
          interval(std::chrono::ceil<Clock::duration>(std::chrono::duration<double>(coordinator.stepSeconds()))),
          behaviorPositions(js.positions()), nativePositions(native.positions()) {
        for (std::size_t i = 0; i < nativePositions.size(); ++i) {
            const auto found = std::find_if(behaviorPositions.begin(), behaviorPositions.end(),
                [&](const BehaviorPosition& row) { return row.id == nativePositions[i].id; });
            if (found == behaviorPositions.end()) continue;
            found->position = nativePositions[i].position;
            mirrored.emplace_back(i, found - behaviorPositions.begin());
        }
    }

    void commit(const NativeMotion& native, const SceneBehavior& js) {
        // The legacy JS status includes the entire scene inventory. Row IDs/order
        // are immutable in a headless Run; only copy committed position values.
        for (std::size_t i = 0; i < behaviorPositions.size(); ++i)
            behaviorPositions[i].position = js.positions()[i].position;
        for (std::size_t i = 0; i < nativePositions.size(); ++i)
            nativePositions[i].position = native.positions()[i].position;
        for (const auto& [nativeIndex, jsIndex] : mirrored)
            behaviorPositions[jsIndex].position = nativePositions[nativeIndex].position;
    }

    void updatePublishedTick() noexcept {
        publishedTicks = coordinator.ticks();
    }

    MixedStep coordinator;
    const Clock::duration interval;
    Time last, wake;
    std::vector<BehaviorPosition> behaviorPositions, nativePositions;
    std::vector<std::pair<std::size_t, std::size_t>> mirrored;
    std::uint64_t publishedTicks = 0;
};
namespace {
constexpr std::size_t maxManifestBytes = 256 * 1024;
constexpr std::size_t maxTools = 64;
constexpr std::size_t maxExecutions = 256;
constexpr std::size_t maxActive = 64;
constexpr int maxJsonDepth = 32;
constexpr std::uint64_t maxSafeInt = 9007199254740991ULL;
constexpr int maxDuration = 3600000;
constexpr std::size_t maxPlanNodes = 256, maxPlanDepth = 14, maxChannels = 32;
constexpr std::size_t maxPublicTypes = 64, maxEventPayload = 2048;
constexpr std::size_t maxGripId = 96, maxGrabSelectors = 256;
constexpr std::size_t maxBehaviorQueue = 32, behaviorBatch = 8, maxBehaviorData = 2048;
constexpr std::size_t maxLifecycleModels = 64;
constexpr std::size_t eventRetention = 256, eventBatch = 64;

bool exactKeys(const Json& value, std::initializer_list<const char*> keys) {
    if (!value.is_object() || value.size() != keys.size()) return false;
    return std::all_of(keys.begin(), keys.end(), [&](const char* key) { return value.contains(key); });
}

bool boundedBehaviorData(const Json& args) {
    if (!args.is_object() || args.size() > 16) return false;
    for (const auto& item : args.items()) {
        const auto& value = item.value();
        if (item.key().empty() || item.key().size() > 128 || item.key().find('\0') != std::string::npos ||
            !(value.is_null() || value.is_boolean() ||
              (value.is_number() && std::isfinite(value.get<double>())) ||
              (value.is_string() && value.get_ref<const std::string&>().size() <= 512 &&
               value.get_ref<const std::string&>().find('\0') == std::string::npos))) return false;
    }
    try { return args.dump().size() <= maxBehaviorData; }
    catch (const Json::type_error&) { return false; }
}

Json parse(std::string_view bytes) {
    using Event = Json::parse_event_t;
    std::vector<std::unordered_set<std::string>> keys;
    return Json::parse(bytes.begin(), bytes.end(), [&](int depth, Event event, Json& node) {
        if (depth >= maxJsonDepth) throw std::runtime_error("JSON nesting limit exceeded");
        switch (event) {
        case Event::object_start: keys.emplace_back(); break;
        case Event::key:
            if (!keys.back().insert(node.get_ref<const std::string&>()).second)
                throw std::runtime_error("duplicate JSON member");
            break;
        case Event::object_end: keys.pop_back(); break;
        default: break;
        }
        return true;
    });
}

const Json& field(const Json& value, const char* name) {
    static const Json missing;
    const auto it = value.find(name);
    return it == value.end() ? missing : *it;
}

bool isString(const Json& value, std::size_t min, std::size_t max) {
    if (!value.is_string()) return false;
    const auto len = value.get_ref<const std::string&>().size();
    return len >= min && len <= max;
}

bool isPlaybackInstance(std::string_view value) {
    return !value.empty() && value.size() <= 96 &&
        value.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._:-") == value.npos;
}

bool isPlaybackClip(std::string_view value) {
    // Compiled clip names are UTF-8 text, not portable ASCII instance IDs.
    // Do not apply the narrower playUntilMarker argument limit to asset names.
    if (value.empty() || std::any_of(value.begin(), value.end(), [](unsigned char c) { return c < 32 || c == 127; }))
        return false;
    // Match the packer's surrounding-whitespace check without normalizing names.
    constexpr std::string_view spaces[] = {" ", "\xc2\xa0", "\xe1\x9a\x80", "\xe2\x80\x80", "\xe2\x80\x81",
        "\xe2\x80\x82", "\xe2\x80\x83", "\xe2\x80\x84", "\xe2\x80\x85", "\xe2\x80\x86", "\xe2\x80\x87",
        "\xe2\x80\x88", "\xe2\x80\x89", "\xe2\x80\x8a", "\xe2\x80\xa8", "\xe2\x80\xa9", "\xe2\x80\xaf",
        "\xe2\x81\x9f", "\xe3\x80\x80", "\xef\xbb\xbf"};
    return std::none_of(std::begin(spaces), std::end(spaces), [&](auto space) {
        return value.size() >= space.size() &&
            (value.substr(0, space.size()) == space || value.substr(value.size() - space.size()) == space);
    });
}

bool isGripPhase(std::string_view phase) {
    return phase == "pressed" || phase == "released" || phase == "cancelled";
}

bool isId(const Json& id) {
    if (id.is_number_unsigned()) return id.get<std::uint64_t>() <= maxSafeInt;
    if (id.is_number_integer()) {
        const auto n = id.get<std::int64_t>();
        return n >= -static_cast<std::int64_t>(maxSafeInt) && n <= static_cast<std::int64_t>(maxSafeInt);
    }
    return isString(id, 1, 128);
}

bool isSchemaType(const Json& value, const std::string& type) {
    if (type == "object") return value.is_object();
    if (type == "array") return value.is_array();
    if (type == "string") return value.is_string();
    if (type == "boolean") return value.is_boolean();
    if (type == "null") return value.is_null();
    if (type == "number") return value.is_number();
    if (type == "integer") {
        if (value.is_number_integer()) return true;
        if (!value.is_number_float()) return false;
        const double n = value.get<double>();
        return std::floor(n) == n;
    }
    return false;
}

// Accept only this explicit JSON Schema subset. Reject anything we would otherwise
// leave unenforced, and require a type for object/array-specific constraints.
bool supportedSchema(const Json& schema) {
    if (schema.is_boolean()) return true;
    if (!schema.is_object()) return false;
    const auto& typeValue = field(schema, "type");
    std::string type;
    if (schema.contains("type")) {
        if (!typeValue.is_string()) return false;
        type = typeValue.get<std::string>();
        if (type != "object" && type != "array" && type != "string" && type != "boolean" &&
            type != "null" && type != "number" && type != "integer") return false;
    }
    for (const auto& entry : schema.items()) {
        const auto& key = entry.key();
        const auto& value = entry.value();
        if (key == "type" || key == "default") continue;
        if (key == "title" || key == "description" || key == "$comment") {
            if (!value.is_string()) return false;
        } else if (key == "examples") {
            if (!value.is_array()) return false;
        } else if (key == "enum") {
            if (!value.is_array() || value.empty() || value.size() > 256) return false;
        } else if (key == "properties") {
            if (type != "object" || !value.is_object()) return false;
            for (const auto& property : value) if (!supportedSchema(property)) return false;
        } else if (key == "required") {
            if (type != "object" || !value.is_array()) return false;
            std::unordered_set<std::string> required;
            for (const auto& name : value) {
                if (!name.is_string() || !required.insert(name.get_ref<const std::string&>()).second)
                    return false;
            }
        } else if (key == "additionalProperties") {
            if (type != "object" || !supportedSchema(value)) return false;
        } else if (key == "items") {
            if (type != "array" || !supportedSchema(value)) return false;
        } else if (key == "minItems" || key == "maxItems") {
            if (type != "array" || !value.is_number_integer() || value < 0 || value > maxSafeInt) return false;
        } else {
            return false;
        }
    }
    if (schema.contains("minItems") && schema.contains("maxItems") && schema.at("minItems") > schema.at("maxItems")) return false;
    return true;
}

bool matchesSchema(const Json& schema, const Json& value) {
    if (schema.is_boolean()) return schema.get<bool>();
    if (schema.contains("type") && !isSchemaType(value, schema.at("type").get_ref<const std::string&>()))
        return false;
    if (const auto options = schema.find("enum"); options != schema.end() &&
        std::find(options->begin(), options->end(), value) == options->end()) return false;
    if (value.is_object()) {
        for (const auto& name : field(schema, "required")) {
            if (!value.contains(name.get_ref<const std::string&>())) return false;
        }
        const auto& properties = field(schema, "properties");
        const auto additional = schema.find("additionalProperties");
        for (const auto& entry : value.items()) {
            const auto property = properties.find(entry.key());
            if (property != properties.end()) {
                if (!matchesSchema(*property, entry.value())) return false;
            } else if (additional != schema.end() && !matchesSchema(*additional, entry.value())) {
                return false;
            }
        }
    } else if (value.is_array()) {
        if ((schema.contains("minItems") && value.size() < schema.at("minItems").get<std::uint64_t>()) ||
            (schema.contains("maxItems") && value.size() > schema.at("maxItems").get<std::uint64_t>())) return false;
        if (const auto item = schema.find("items"); item != schema.end()) {
            for (const auto& element : value) if (!matchesSchema(*item, element)) return false;
        }
    }
    return true;
}

bool isObjectSchema(const Json& schema) {
    return field(schema, "type") == "object" && supportedSchema(schema);
}

int waitDuration(const Json& duration) {
    if (!duration.is_number_integer() || duration < 0 || duration > maxDuration)
        throw std::runtime_error("durationMs must be an integer from 0 to 3600000");
    return duration.get<int>();
}

const actions::PrimitiveKey clipOperation{"playUntilMarker", 1};
const actions::PrimitiveKey playbackOperation{"playback", 1};
constexpr std::size_t maxPresentationTickets = 64;
constexpr std::uint32_t presentationStartRejected = 1, presentationFailed = 2;

std::uint64_t allocatePresentationTicket() {
    static std::atomic<std::uint64_t> next{[] {
        std::random_device random;
        return ((static_cast<std::uint64_t>(random()) << 32 | random()) & (UINT64_MAX >> 1)) | 1;
    }()};
    auto ticket = next.load(std::memory_order_relaxed);
    while (ticket != UINT64_MAX) {
        if (next.compare_exchange_weak(ticket, ticket + 1, std::memory_order_relaxed)) return ticket;
    }
    return 0;
}

struct PlanNode {
    actions::Action action;
    int duration;
    std::set<actions::Channel> presentationChannels;
};

PlanNode readNode(const Json& node, std::size_t depth, std::size_t& nodeCount,
                  std::vector<std::string>& markers, std::size_t& primitiveCount, bool& requiresClip,
                  const std::set<std::string>& playbackMarkers) {
    if (depth > maxPlanDepth || ++nodeCount > maxPlanNodes) throw std::runtime_error("action plan exceeds size limits");
    const auto& op = field(node, "op");
    if (op == "wait" && exactKeys(node, {"op", "durationMs"})) {
        const auto duration = waitDuration(node.at("durationMs"));
        return {actions::Action::wait(static_cast<actions::Tick>(duration)), duration, {}};
    }
    if (op == "emit" && exactKeys(node, {"op", "marker"}) && isString(node.at("marker"), 1, 256)) {
        markers.push_back(node.at("marker").get<std::string>());
        if (playbackMarkers.count(markers.back())) {
            if (++primitiveCount > actions::ActionEngine::max_primitive_nodes)
                throw std::runtime_error("too many native playback steps");
            const auto& marker = markers.back();
            return {actions::Action::sequence({actions::Action::emit(marker),
                        actions::Action::invoke(playbackOperation, {marker}, std::nullopt)}), 0, {}};
        }
        return {actions::Action::emit(markers.back()), 0, {}};
    }
    if (op == "playUntilMarker" && exactKeys(node, {"op", "instance", "clip", "marker", "timeoutMs"})) {
        const auto text = [&](const char* key, std::size_t max) {
            const auto& value = node.at(key);
            if (!isString(value, 1, max) || value.get_ref<const std::string&>().find('\0') != std::string::npos)
                throw std::runtime_error("invalid native presentation action identifier");
            return value.get<std::string>();
        };
        auto marker = text("marker", 256);
        const auto timeout = waitDuration(node.at("timeoutMs"));
        if (!timeout || ++primitiveCount > actions::ActionEngine::max_primitive_nodes)
            throw std::runtime_error("invalid native presentation timeout or node count");
        requiresClip = true;
        auto instance = text("instance", 128);
        auto action = actions::Action::invoke(clipOperation,
            {instance, text("clip", 128), std::move(marker), static_cast<std::int64_t>(timeout)},
            static_cast<actions::Tick>(timeout));
        return {std::move(action), timeout, {{std::move(instance), "clipPlayback"}}};
    }
    const auto& children = field(node, "children");
    const bool parallel = op == "parallel";
    if ((parallel || op == "sequence") && exactKeys(node, {"op", "children"}) &&
        children.is_array() && !children.empty() && children.size() <= maxPlanNodes) {
        std::vector<actions::Action> compiled;
        compiled.reserve(children.size());
        int duration = 0;
        std::set<actions::Channel> presentationChannels;
        for (const auto& child : children) {
            auto item = readNode(child, depth + 1, nodeCount, markers, primitiveCount, requiresClip, playbackMarkers);
            for (const auto& channel : item.presentationChannels) {
                if (!presentationChannels.insert(channel).second && parallel)
                    throw std::runtime_error("parallel native presentation actions cannot share a playback channel");
            }
            compiled.push_back(std::move(item.action));
            duration = parallel ? std::max(duration, item.duration) : duration + item.duration;
            if (duration > maxDuration) throw std::runtime_error("action plan duration exceeds 3600000 ms");
        }
        return {parallel ? actions::Action::parallel(std::move(compiled)) :
                           actions::Action::sequence(std::move(compiled)), duration, std::move(presentationChannels)};
    }
    throw std::runtime_error("invalid or unsupported action plan node");
}

struct CompiledPlan {
    actions::Plan plan;
    int duration;
    std::vector<std::string> markers;
    bool requiresClip = false;
    std::vector<std::string> clipTargets;
};

CompiledPlan compileTool(const Json& tool, const std::set<std::string>& playbackMarkers) {
    if (exactKeys(tool, {"name", "description", "inputSchema", "durationMs"})) {
        const int duration = waitDuration(tool.at("durationMs"));
        return {{actions::Action::wait(static_cast<actions::Tick>(duration)), {}}, duration, {}, false, {}};
    }
    const auto& plan = field(tool, "plan");
    if (!exactKeys(tool, {"name", "description", "inputSchema", "plan"}) ||
        !exactKeys(plan, {"root", "channels", "lane"}))
        throw std::runtime_error("tool must declare exactly one durationMs or plan");
    const auto& lane = plan.at("lane");
    if (lane != "foreground" && lane != "background") throw std::runtime_error("unsupported action lane");
    const auto& entries = plan.at("channels");
    if (!entries.is_array() || entries.size() > maxChannels) throw std::runtime_error("invalid action channels");
    std::vector<actions::Channel> channels;
    std::set<actions::Channel> unique;
    channels.reserve(entries.size());
    for (const auto& entry : entries) {
        if (!exactKeys(entry, {"target", "name"}) || !isString(entry.at("target"), 1, 128) ||
            !isString(entry.at("name"), 1, 128))
            throw std::runtime_error("invalid action channel");
        actions::Channel channel{entry.at("target").get<std::string>(), entry.at("name").get<std::string>()};
        if (!unique.insert(channel).second) throw std::runtime_error("duplicate action channel");
        channels.push_back(std::move(channel));
    }
    std::size_t count = 0, primitiveCount = 0;
    std::vector<std::string> markers;
    bool requiresClip = false;
    auto root = readNode(plan.at("root"), 1, count, markers, primitiveCount, requiresClip, playbackMarkers);
    std::vector<std::string> clipTargets;
    for (const auto& channel : root.presentationChannels) {
        if (unique.insert(channel).second) channels.push_back(channel);
        clipTargets.push_back(channel.target);
    }
    if (channels.size() > maxChannels) throw std::runtime_error("too many action channels including presentation");
    return {{std::move(root.action), std::move(channels),
             lane == "foreground" ? actions::Lane::foreground : actions::Lane::background},
            root.duration, std::move(markers), requiresClip, std::move(clipTargets)};
}

bool isActive(actions::State state) {
    return state == actions::State::accepted || state == actions::State::running;
}

const char* stateName(actions::State state) {
    return state == actions::State::succeeded ? "succeeded" :
           state == actions::State::cancelled ? "cancelled" :
           state == actions::State::failed ? "failed" : "running";
}

const char* cancellationName(actions::Cancellation reason) {
    switch (reason) {
        case actions::Cancellation::preempted: return "preempted";
        case actions::Cancellation::interrupted: return "interrupted";
        case actions::Cancellation::shutdown: return "shutdown";
        default: return "requested";
    }
}

Json actionFailure(const actions::PrimitiveFailure& failure) {
    using Reason = actions::PrimitiveFailureReason;
    const char* reason = "callback_error";
    switch (failure.reason) {
    case Reason::reported: reason = "reported"; break;
    case Reason::callback_error: break;
    case Reason::invalid_result: reason = "invalid_result"; break;
    case Reason::timed_out: reason = "timed_out"; break;
    case Reason::capacity: reason = "capacity"; break;
    case Reason::clock: reason = "clock"; break;
    }
    return {{"operation", failure.operation.name}, {"reason", reason}, {"code", failure.code}};
}

Reply success(const Json& id, Json result, bool stop = false) {
    return {{{"id", id}, {"result", std::move(result)}}, stop};
}

Reply error(const Json& id, const char* code, const char* message) {
    return {{{"id", id}, {"error", {{"code", code}, {"message", message}}}}, false};
}

std::string readManifest(const std::filesystem::path& path) {
    if (!std::filesystem::is_regular_file(path)) throw std::runtime_error("manifest must be a regular file");
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("could not open manifest");
    std::string bytes(maxManifestBytes + 1, '\0');
    input.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    if (input.bad() || static_cast<std::size_t>(input.gcount()) > maxManifestBytes)
        throw std::runtime_error("could not read manifest within size limit");
    bytes.resize(static_cast<std::size_t>(input.gcount()));
    return bytes;
}

Json parseManifest(std::string_view bytes) {
    try {
        return parse(bytes);
    } catch (const std::exception&) {
        throw std::runtime_error("manifest is not valid bounded JSON");
    }
}
}

bool isUuid(std::string_view text) {
    if (text.size() != 36) return false;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (c != '-') return false;
        } else if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) {
            return false;
        }
    }
    return true;
}

Json capabilities() {
    Json result = {{"protocol", "domiro.run/1"}, {"actionPlans", "domiro.action/1"}, {"eventStreams", 1},
                   {"programPublisher", 1}, {"nativeFrame", 1}, {"scopedEvents", 1}, {"clipMarkerActions", 1},
                   {"gripEvents", 1}, {"mixedStep", 1}};
    result["duplexConnect"] = 1;
    result["actionPlaybackLifecycle"] = 1;
    result["nativeFrameActions"] = 1;
    result["nativeFrameEvents"] = 1;
    result["nativeFrameBindings"] = 1;
    result["directExecution"] = 1;
    return result;
}

class Host::ClipMarkerInvocation final : public actions::PrimitiveInvocation {
public:
    ClipMarkerInvocation(Host& host, const actions::PrimitiveArgs& args)
        : host_(host), instance_(std::get<std::string>(args[0])), clip_(std::get<std::string>(args[1])),
          marker_(std::get<std::string>(args[2])), timeout_(static_cast<actions::Tick>(std::get<std::int64_t>(args[3]))) {}

    actions::PrimitiveResult start(const actions::PrimitiveContext& context) override {
        if (!host_.executionOccurrencesCurrent(context.execution)) return actions::PrimitiveFailed{presentationStartRejected};
        {
            const std::lock_guard<std::mutex> lock(host_.presentationMutex_);
            if (host_.stopRequested() || host_.presentationTickets_.size() >= maxPresentationTickets)
                return actions::PrimitiveFailed{presentationStartRejected};
            ticket_ = allocatePresentationTicket();
            if (!ticket_) return actions::PrimitiveFailed{presentationStartRejected};
            host_.presentationTickets_.emplace(ticket_,
                PresentationTicket{context.token, context.execution, context.tick + timeout_});
        }
        if (!host_.options_.onClipStart(ticket_, instance_, clip_, marker_))
            return actions::PrimitiveFailed{presentationStartRejected};
        return actions::PrimitiveAwait{};
    }

    actions::PrimitiveResult step(const actions::PrimitiveContext&) override { return actions::PrimitiveAwait{}; }
    void cancel(actions::PrimitiveEnd, actions::Tick) noexcept override {}
    void terminal(actions::PrimitiveEnd end, actions::Tick) noexcept override {
        if (ticket_) host_.finishClipMarker(ticket_, end == actions::PrimitiveEnd::succeeded);
    }

private:
    Host& host_;
    std::string instance_, clip_, marker_;
    actions::Tick timeout_;
    std::uint64_t ticket_ = 0;
};

class Host::PlaybackInvocation final : public actions::PrimitiveInvocation {
public:
    PlaybackInvocation(Host& host, std::string marker) : host_(host), marker_(std::move(marker)) {}
    actions::PrimitiveResult start(const actions::PrimitiveContext& context) override {
        if (!host_.executionOccurrencesCurrent(context.execution)) return actions::PrimitiveFailed{presentationStartRejected};
        const std::lock_guard<std::mutex> lock(host_.presentationMutex_);
        if (host_.stopRequested() || host_.presentationTickets_.size() >= maxPresentationTickets)
            return actions::PrimitiveFailed{presentationStartRejected};
        ticket_ = allocatePresentationTicket();
        if (!ticket_) return actions::PrimitiveFailed{presentationStartRejected};
        host_.presentationTickets_.emplace(ticket_, PresentationTicket{context.token, context.execution, std::nullopt});
        // Dispatch in marker event order, after earlier instant UI effects in the same tick.
        host_.pendingPlaybackStarts_[context.execution].emplace_back(marker_, ticket_);
        return actions::PrimitiveAwait{};
    }
    actions::PrimitiveResult step(const actions::PrimitiveContext&) override { return actions::PrimitiveAwait{}; }
    void cancel(actions::PrimitiveEnd, actions::Tick) noexcept override {}
    void terminal(actions::PrimitiveEnd end, actions::Tick) noexcept override {
        if (ticket_) host_.finishClipMarker(ticket_, end == actions::PrimitiveEnd::succeeded);
    }
private:
    Host& host_;
    std::string marker_;
    std::uint64_t ticket_ = 0;
};

Host::Host(std::string runId, const std::filesystem::path& manifestPath, HostOptions options)
    : runId_(std::move(runId)), options_(std::move(options)) {
    if (!isUuid(runId_)) throw std::invalid_argument("invalid run UUID");
    if (hasClipPresentation()) {
        using Type = actions::PrimitiveType;
        if (!engine_.register_primitive(clipOperation, {{Type::text, Type::text, Type::text, Type::integer},
                [this](const actions::PrimitiveArgs& args) {
                    return std::make_unique<ClipMarkerInvocation>(*this, args);
                }})) throw std::logic_error("could not register native clip marker action");
        presentationResults_.reserve(maxPresentationTickets);
    }
    if (options_.onPlaybackStart && options_.onClipCancel) {
        if (!engine_.register_primitive(playbackOperation, {{actions::PrimitiveType::text},
                [this](const actions::PrimitiveArgs& args) {
                    return std::make_unique<PlaybackInvocation>(*this, std::get<std::string>(args[0]));
                }})) throw std::logic_error("could not register native playback action");
        presentationResults_.reserve(maxPresentationTickets);
    }
    if ((options_.kind != "headless" && options_.kind != "desktop") ||
        (options_.kind == "headless" && !options_.surfaces.empty()) ||
        (options_.kind == "desktop" && (options_.surfaces.empty() || options_.surfaces.size() > 16)))
        throw std::invalid_argument("invalid run kind or surface count");
    if (options_.renderer) {
        auto& renderer = *options_.renderer;
        if (options_.kind != "desktop" ||
            (renderer.backend != "cpu" && renderer.backend != "opengl" && renderer.backend != "vulkan") ||
            (renderer.backend == "cpu" && !renderer.software) ||
            (!renderer.fallbackReason.empty() && (renderer.backend != "opengl" ||
                (renderer.fallbackReason != "vulkan_platform_unavailable" &&
                 renderer.fallbackReason != "vulkan_no_hardware" &&
                 renderer.fallbackReason != "vulkan_capability_unavailable"))))
            throw std::invalid_argument("invalid desktop renderer descriptor");
        // A driver description is informational. Invalid driver text must not
        // break desktop readiness or become an unbounded status payload.
        if (renderer.device.size() > 256) renderer.device.resize(256);
        for (auto& byte : renderer.device)
            if (static_cast<unsigned char>(byte) < 32 || byte == 127) byte = ' ';
        try { Json(renderer.device).dump(); }
        catch (const Json::type_error&) { renderer.device.clear(); }
    }
    std::unordered_set<std::string> surfaceIds;
    for (const auto& surface : options_.surfaces) {
        if (surface.id.empty() || surface.id.size() > 128 || !surfaceIds.insert(surface.id).second ||
            (surface.layer != "window" && surface.layer != "overlay" && surface.layer != "wallpaper") ||
            surface.width < 1 || surface.width > 16384 || surface.height < 1 || surface.height > 16384)
            throw std::invalid_argument("invalid surface descriptor");
        // Reject malformed UTF-8 now rather than failing to serialize a live status.
        Json(surface.id).dump();
    }
    auto bytes = readManifest(manifestPath);
    if (options_.expectedManifest && *options_.expectedManifest != std::string_view(bytes))
        throw std::runtime_error("manifest changed during desktop initialization");
    options_.expectedManifest.reset();
    const auto manifest = parseManifest(bytes);
    hasJsBehavior_ = manifest.contains("behavior");
    hasNativeFrame_ = manifest.contains("nativeFrame");
    hasWebDeclaration_ = manifest.contains("webSurfaces") || manifest.contains("webComponentSha256") ||
                         manifest.contains("webEngineFiles");
    if (hasJsBehavior_ || hasNativeFrame_ || hasWebDeclaration_) {
        behaviorManifestPath_ = std::filesystem::absolute(manifestPath);
        behaviorManifestBytes_ = std::move(bytes);
    }
    const auto& tools = field(manifest, "tools");
    const auto& project = field(manifest, "projectId");
    if (field(manifest, "format") != "domiro.app/1" || !isString(project, 1, 256) ||
        !tools.is_array() || tools.size() > maxTools) throw std::runtime_error("invalid domiro.app/1 manifest");
    package_verification::validateInputComponents(manifest);
    projectId_ = project.get<std::string>();
    if (manifest.contains("revision")) {
        if (!isString(manifest.at("revision"), 1, 128)) throw std::runtime_error("invalid manifest revision");
        revision_ = manifest.at("revision").get<std::string>();
    }
    if (const auto models = manifest.find("lifecycleModels"); models != manifest.end()) {
        if (!models->is_array() || models->empty() || models->size() > maxLifecycleModels)
            throw std::runtime_error("invalid lifecycleModels inventory");
        for (const auto& row : *models) {
            if (!exactKeys(row, {"id", "triangleOffset", "triangleCount"}) ||
                !isString(row.at("id"), 1, 128) ||
                !row.at("triangleOffset").is_number_unsigned() || !row.at("triangleCount").is_number_unsigned())
                throw std::runtime_error("invalid lifecycle model declaration");
            const auto& id = row.at("id").get_ref<const std::string&>();
            if (id.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.:") != std::string::npos ||
                !occurrences_.emplace(id, OccurrenceState{++occurrenceGeneration_}).second)
                throw std::runtime_error("invalid or duplicate lifecycle model ID");
        }
    }
    tools_.reserve(tools.size());
    std::unordered_set<std::string> names;
    for (const auto& tool : tools) {
        const auto& name = field(tool, "name");
        const auto& description = field(tool, "description");
        const auto& schema = field(tool, "inputSchema");
        const auto path = "tools[" + std::to_string(tools_.size()) + "]: ";
        if (!isString(name, 1, 128) || !isString(description, 0, 4096) || !isObjectSchema(schema))
            throw std::runtime_error(path + "invalid tool metadata or unsupported inputSchema");
        auto actionName = name.get<std::string>();
        if (!names.insert(actionName).second) throw std::runtime_error(path + "duplicate action name");
        try {
            std::set<std::string> playbackMarkers;
            const auto& presentationBindings = field(field(manifest, "presentation"), "bindings");
            if (presentationBindings.is_array()) for (const auto& binding : presentationBindings) {
                const auto& op = field(binding, "op");
                const auto& marker = field(binding, "marker");
                if (field(binding, "action") == actionName && (op == "property.play" || op == "animation.play") &&
                    isString(marker, 1, 256)) playbackMarkers.insert(marker.get<std::string>());
            }
            auto compiled = compileTool(tool, playbackMarkers);
            auto targets = std::move(compiled.clipTargets);
            if (!occurrences_.empty()) {
                const auto& bindings = field(field(manifest, "presentation"), "bindings");
                if (bindings.is_array()) for (const auto& binding : bindings) {
                    if (field(binding, "action") != actionName) continue;
                    const auto& op = field(binding, "op");
                    if (op != "animation.play" && op != "animation.parameter" && op != "animation.ik" &&
                        op != "animation.morph" && op != "animation.pause" && op != "animation.resume" &&
                        op != "animation.seek" && op != "animation.rate") continue;
                    const auto& instance = field(binding, "instance");
                    if (!instance.is_string()) continue; // Player validates the presentation binding.
                    const auto& target = instance.get_ref<const std::string&>();
                    if (occurrences_.find(target) != occurrences_.end() &&
                        std::find(targets.begin(), targets.end(), target) == targets.end())
                        targets.push_back(target);
                }
            }
            tools_.push_back({std::move(actionName), description.get<std::string>(), schema, std::move(compiled.plan),
                              std::move(compiled.markers), Ms{compiled.duration}, compiled.requiresClip,
                              std::move(playbackMarkers), std::move(targets)});
        } catch (const std::runtime_error& e) {
            throw std::runtime_error(path + e.what());
        }
    }
    if (const auto inbound = manifest.find("inboundMessages"); inbound != manifest.end()) {
        if (!inbound->is_array() || inbound->size() > 64) throw std::runtime_error("invalid inbound message catalog");
        for (const auto& row : *inbound) {
            const auto& type = field(row, "type");
            const auto& schema = field(row, "payloadSchema");
            if (!exactKeys(row, {"type", "description", "payloadSchema"}) ||
                !isString(type, 1, 120) || !isString(row.at("description"), 0, 4096) ||
                !isObjectSchema(schema) || field(schema, "additionalProperties") != false)
                throw std::runtime_error("invalid inbound message declaration");
            const auto& name = type.get_ref<const std::string&>();
            if (name.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-") != name.npos ||
                !inboundMessages_.emplace(name, schema).second)
                throw std::runtime_error("invalid or duplicate inbound message type");
        }
    }
    if (!manifest.contains("events")) return;
    const auto& events = manifest.at("events");
    if (!events.is_array() || events.size() > maxPublicTypes) throw std::runtime_error("invalid public events catalog");
    std::unordered_set<std::string> types;
    for (const auto& event : events) {
        const auto path = "events[" + std::to_string(publicEvents_.size()) + "]: ";
        const auto& publisher = field(event, "publisher");
        const bool nativePublisher = exactKeys(publisher, {"program","runtime"}) && field(publisher,"runtime") == "native";
        const bool programRoute = nativePublisher || exactKeys(publisher, {"program"});
        if (!(programRoute
                ? exactKeys(event, {"type", "description", "payloadSchema", "visibility", "scope", "publisher"})
                : exactKeys(event, {"type", "description", "payloadSchema", "visibility", "scope", "publisher", "payload"})) ||
            event.at("visibility") != "public")
            throw std::runtime_error(path + "invalid public event declaration");
        const auto& declaredScope = event.at("scope");
        std::optional<EventScope> scope;
        if (declaredScope != "current-user") {
            const auto validScopeId = [](const Json& value) {
                if (!isString(value, 1, 128)) return false;
                const auto& name = value.get_ref<const std::string&>();
                const auto alphaNum = [](char c) {
                    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
                };
                return alphaNum(name.front()) && std::all_of(name.begin() + 1, name.end(), [&](char c) {
                    return alphaNum(c) || c == '.' || c == '_' || c == '-';
                });
            };
            if (!exactKeys(declaredScope, {"permission", "session"}) ||
                !validScopeId(declaredScope.at("permission")) || !validScopeId(declaredScope.at("session")))
                throw std::runtime_error(path + "invalid event scope");
            scope = EventScope{declaredScope.at("permission").get<std::string>(),
                               declaredScope.at("session").get<std::string>()};
        }
        const auto& type = event.at("type");
        const auto& description = event.at("description");
        const auto& schema = event.at("payloadSchema");
        if (!isString(type, 1, 128) || !isString(description, 0, 4096))
            throw std::runtime_error(path + "invalid public event metadata");
        if (behavior::reservedFrameworkEventType(type.get_ref<const std::string&>()))
            throw std::runtime_error(path + "framework event types cannot be public");
        if (type == "entry.change" || type == "entry.submit" || type == "button.press" || type == "pointer")
            throw std::runtime_error(path + "local UI event types cannot be public");
        if (!isObjectSchema(schema) || field(schema, "additionalProperties") != false)
            throw std::runtime_error(path + "payloadSchema must be a supported object with additionalProperties:false");
        auto name = type.get<std::string>();
        if (!types.insert(name).second) throw std::runtime_error(path + "duplicate public event type");
        auto detail = description.get<std::string>();
        if (programRoute) {
            const auto& program = publisher.at("program");
            if (!isString(program, 1, 128) || program.get_ref<const std::string&>().find('\0') != std::string::npos)
                throw std::runtime_error(path + "invalid program publisher");
            if (nativePublisher) {
                const auto& modules=field(field(manifest,"nativeFrame"),"modules");
                if (!modules.is_array() || std::none_of(modules.begin(),modules.end(),[&](const auto& row){
                    return field(row,"model")==program;
                })) throw std::runtime_error(path+"native publisher references an undeclared native binding");
            }
            publicEvents_.push_back({std::move(name), std::move(detail), schema,
                                     ProgramPublisher{program.get<std::string>(),nativePublisher}, std::move(scope)});
            continue;
        }
        const auto& payload = event.at("payload");
        if (!matchesSchema(schema, payload) || payload.dump().size() > maxEventPayload)
            throw std::runtime_error(path + "invalid static public event payload");
        if (exactKeys(publisher, {"grab"})) {
            const auto& grab = publisher.at("grab");
            if (!exactKeys(grab, {"instance", "phase"}) || !isString(grab.at("instance"), 1, maxGripId) ||
                !grab.at("phase").is_string()) throw std::runtime_error(path + "invalid grip publisher");
            const auto& instance = grab.at("instance").get_ref<const std::string&>();
            const auto& phase = grab.at("phase").get_ref<const std::string&>();
            if (instance.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._:-") != std::string::npos ||
                !isGripPhase(phase)) throw std::runtime_error(path + "invalid grip publisher selector");
            const auto& grabs = field(field(manifest, "interaction"), "grabs");
            if (!grabs.is_array() || grabs.size() > maxGrabSelectors ||
                std::none_of(grabs.begin(), grabs.end(), [&](const Json& selector) {
                    if (field(selector, "instance") != instance) return false;
                    const auto& mode = field(selector, "mode");
                    return mode == "static" || mode == "rig";
                })) throw std::runtime_error(path + "grip publisher references an undeclared grab instance");
            for (const auto& declaration : publicEvents_) {
                const auto* prior = std::get_if<GripPublisher>(&declaration.publisher);
                if (prior && prior->instance == instance && prior->phase == phase)
                    throw std::runtime_error(path + "duplicate grip publisher selector");
            }
            publicEvents_.push_back({std::move(name), std::move(detail), schema,
                                     GripPublisher{instance, phase, payload}, std::move(scope)});
            continue;
        }
        if (!exactKeys(publisher, {"action", "marker"}) || !isString(publisher.at("action"), 1, 128) ||
            !isString(publisher.at("marker"), 1, 256))
            throw std::runtime_error(path + "invalid marker publisher");
        const auto& action = publisher.at("action").get_ref<const std::string&>();
        const auto& marker = publisher.at("marker").get_ref<const std::string&>();
        const auto tool = std::find_if(tools_.begin(), tools_.end(), [&](const Tool& entry) { return entry.name == action; });
        if (tool == tools_.end() || std::find(tool->markers.begin(), tool->markers.end(), marker) == tool->markers.end())
            throw std::runtime_error(path + "public event references an undeclared action marker");
        publicEvents_.push_back({std::move(name), std::move(detail), schema, MarkerPublisher{action, marker, payload}, std::move(scope)});
    }
}

Host::~Host() = default;

void Host::checkManifest(const std::filesystem::path& manifest) {
    const Host check("00000000-0000-0000-0000-000000000000", manifest);
    // Verification and descriptor validation only. Never construct a VM in inspection.
    if (check.hasWebDeclaration_)
        (void)package_verification::readWebPackage(check.behaviorManifestPath_, check.behaviorManifestBytes_);
    std::optional<std::string> verified;
    if (check.hasJsBehavior_)
        verified = package_verification::read(check.behaviorManifestPath_, check.behaviorManifestBytes_);
    if (check.hasNativeFrame_)
        NativeMotion::validate(check.behaviorManifestPath_, check.behaviorManifestBytes_,
                               verified ? std::optional<std::string_view>(*verified) : std::nullopt);
}

void Host::startBehavior() {
    // Validate desktop capability declarations here; the VM remains on its UI thread.
    if (behaviorManifestBytes_.empty()) return;
    std::optional<Json> headlessManifest;
    if (options_.kind == "headless") {
        if (hasWebDeclaration_) throw std::runtime_error("web surfaces require the desktop Player");
        headlessManifest = Json::parse(behaviorManifestBytes_);
        const auto& grants = field(*headlessManifest, "scriptProperties");
        if (grants.is_array() && std::any_of(grants.begin(), grants.end(), [](const auto& grant) {
                return field(field(grant, "target"), "kind") == "component.rect";
            })) throw std::runtime_error("component.rect requires the desktop Player");
    }
    std::optional<AuthorizedBehavior> authorized;
    std::optional<std::string> desktopSource;
    std::optional<std::string_view> verified;
    if (hasJsBehavior_) {
        if (options_.kind == "headless") {
            authorized = AuthorizedBehavior::read(behaviorManifestPath_, behaviorManifestBytes_);
            verified = authorized.value().source();
        } else {
            desktopSource = package_verification::read(behaviorManifestPath_, behaviorManifestBytes_);
            verified = desktopSource.value();
        }
    }
    const bool headlessMixed = hasNativeFrame_ && authorized.has_value();
    const auto requireHeadlessScopes=[](const Json& bindings,const char* language){
        for(const auto& entry:bindings){
            const auto caps=entry.find("capabilities");
            if(caps==entry.end())continue;
            if(caps->contains("projection")||caps->contains("uiText")||
               (caps->contains("localEvents")&&!caps->at("localEvents").empty()))
                throw std::runtime_error(std::string(language)+" desktop capabilities require the desktop Player");
            if(auto selectors=caps->find("frameworkEvents");selectors!=caps->end())
                for(const auto& selector:*selectors){
                    const auto group=behavior::frameworkEvent(selector.at("type").get_ref<const std::string&>());
                    if(group==behavior::FrameworkEvent::panel||group==behavior::FrameworkEvent::animation||
                       group==behavior::FrameworkEvent::property||group==behavior::FrameworkEvent::inputPointer||
                       group==behavior::FrameworkEvent::inputKey||group==behavior::FrameworkEvent::webMessage)
                        throw std::runtime_error(std::string(language)+" desktop framework events require the desktop Player");
                }
        }
    };
    std::optional<Json> source;
    if(verified)source=Json::parse(*verified);
    SceneBehavior::PublishValidator publish;
    if(authorized){
        requireHeadlessScopes(source->at("behaviors"),"script");
        if(std::any_of(publicEvents_.begin(),publicEvents_.end(),[](const auto& event){
            const auto* route=std::get_if<ProgramPublisher>(&event.publisher);
            return route&&!route->native;
        }))publish=[this](std::string_view program,std::string_view type,const Json& data){
            return can_publish_program(program,type,data);
        };
    }
    if(hasNativeFrame_&&headlessManifest)
        requireHeadlessScopes(headlessManifest->at("nativeFrame").at("modules"),"native frame");
    if (hasNativeFrame_ && options_.kind == "desktop") {
        // The desktop owns the runtime; independently authenticate its dispatch allowlist.
        for (auto& binding : package_verification::readNativeFrame(behaviorManifestPath_, behaviorManifestBytes_)) {
            if (!binding.actions.empty())
                nativeFrameActionGrants_.emplace(std::move(binding.model), std::move(binding.actions));
        }
    }
    if (headlessMixed) {
        // Validate the native descriptor and step before mounting JS; the
        // JS component's snapshot check precedes its factories.
        NativeMotion::validate(behaviorManifestPath_, behaviorManifestBytes_, verified);
        behavior_ = std::make_unique<BehaviorState>(*authorized,runId_,std::move(publish),true);
    }
    if (hasNativeFrame_ && options_.kind == "headless") {
        // This constructor checks package integrity before mapping its pinned images.
        nativeFrame_ = std::make_unique<NativeMotion>(behaviorManifestPath_, behaviorManifestBytes_, verified);
        nativeFrameInterval_ = std::chrono::ceil<Clock::duration>(
            std::chrono::duration<double>(nativeFrame_->stepSeconds()));
        mountNativeFrameEvents(*headlessManifest);
    }
    if (source) {
        if(authorized&&!headlessMixed)behavior_=std::make_unique<BehaviorState>(*authorized,runId_,std::move(publish));
        for (const auto& binding : source->at("behaviors")) {
            if (!binding.contains("capabilities")) continue;
            const auto& model = binding.at("model").get_ref<const std::string&>();
            const auto& caps = binding.at("capabilities");
            if (!caps.at("actions").empty())
                behaviorActionGrants_.emplace(model, caps.at("actions").get<std::vector<std::string>>());
            for (const auto& type : caps.at("events"))
                behaviorEventTargets_[type.get<std::string>()].push_back(model);
            if(behavior_&&caps.contains("frameworkEvents"))
                for(const auto& row:caps.at("frameworkEvents")){
                    auto key=behavior::frameworkEventKey(row.at("type").get_ref<const std::string&>(),row);
                    if(key)behavior_->frameworkTargets[*key].push_back(model);
                }
        }
    }
    if (headlessMixed)
        mixedBehavior_ = std::make_unique<MixedBehaviorState>(*nativeFrame_, *behavior_->runtime);
    behaviorManifestBytes_ = {};
}

void Host::mountNativeFrameEvents(const Json& manifest) {
    nativeEvents_=std::make_unique<NativeEventState>();
    for(const auto& entry:manifest.at("nativeFrame").at("modules")){
        const auto& id=entry.at("model").get_ref<const std::string&>();
        const auto caps=entry.find("capabilities");
        if(caps==entry.end())continue;
        if(auto rows=caps->find("events");rows!=caps->end())
            for(const auto& type:*rows)nativeEvents_->publicRoutes[type.get<std::string>()].push_back(id);
        if(auto rows=caps->find("frameworkEvents");rows!=caps->end())
            for(const auto& selector:*rows){
                auto key=behavior::frameworkEventKey(selector.at("type").get_ref<const std::string&>(),selector);
                if(key)nativeEvents_->frameworkRoutes[*key].push_back(id);
            }
    }
    nativeFrame_->setInputPump([this](NativeMotion& owner){nativeEvents_->pump(owner,DOMIRO_JS_MESSAGE_LIMIT);});
    nativeFrame_->setPublishValidator([this](std::string_view id,std::string_view type,const Json& data){
        return can_publish_native_frame(id,type,data);
    });
}

bool Host::routeFrameworkBehaviorEvent(std::string_view type,const Json& data) noexcept {
    if(type=="web.message")return false; // Only the Player's authenticated page ingress can originate this event.
    bool nativeAccepted=false;
    try {
        const auto key=behavior::frameworkEventKey(type,data);
        if(!key)return false;
        if(nativeFrame_&&nativeEvents_&&boundedBehaviorData(data)){
            const auto route=nativeEvents_->frameworkRoutes.find(*key);
            if(route!=nativeEvents_->frameworkRoutes.end())
                nativeAccepted=nativeEvents_->offerTo(*nativeFrame_,route->second,type,data);
        }
        if(!behavior_||!behavior_->runtime)return nativeAccepted;
        const auto route=behavior_->frameworkTargets.find(*key);
        if(route==behavior_->frameworkTargets.end())return nativeAccepted;
        auto& state=*behavior_;
        if(type=="connection.changed"){
            std::deque<BehaviorState::Delivery> latest;
            for(const auto& id:route->second){
                const auto token=state.runtime->occurrence(id);
                if(state.runtime->isCurrent(token))latest.push_back({token,std::string(type),data});
            }
            state.connections.swap(latest);
            return nativeAccepted||!state.connections.empty();
        }
        const auto limit=behavior::frameworkEvent(type)==behavior::FrameworkEvent::message
            ?DOMIRO_JS_MESSAGE_LIMIT:256u;
        const auto prior=state.pending.size();
        const auto needed=std::count_if(route->second.begin(),route->second.end(),
            [&](const auto& id){return state.runtime->modelActive(id);});
        if(!needed||prior+static_cast<std::size_t>(needed)>limit)return nativeAccepted;
        try{
            for(const auto& id:route->second){
                const auto token=state.runtime->occurrence(id);
                if(state.runtime->isCurrent(token))state.pending.push_back({token,std::string(type),data});
            }
        }catch(...){while(state.pending.size()>prior)state.pending.pop_back();throw;}
        return true;
    } catch(...) { return nativeAccepted; }
}

void Host::advanceBehavior(Time now) {
    if (!behavior_ || !behavior_->runtime || now < behavior_->wake) return;
    const auto delta = std::chrono::duration<double>(now - behavior_->last).count();
    behavior_->last = now;
    behavior_->wake = now + behavior_->interval;
    try {
        behavior_->runtime->advance(delta);
    } catch (const std::exception&) {
        // Retain the last completed state, never publish script exception text.
        behavior_->failure = behaviorSnapshot();
        behavior_->failure["state"] = "failed";
    }
    drainBehaviorEffects(*behavior_->runtime);
    if (!behavior_->failure.is_null()) behavior_->runtime.reset();
}

void Host::drainBehaviorEffects(SceneBehavior& runtime) {
    for(const auto& publication:runtime.takePublications())if(runtime.isCurrent(publication))
        publish_program(publication.model,publication.type,publication.data);
    for (auto& effect : runtime.takeEffects()) {
        if (stopRequested() || runStopping_) break;
        if (behaviorActions_.size() == maxBehaviorQueue) break;
        if (allowsFrameAction(FrameActionSource::js, effect.model, effect.action) && boundedBehaviorData(effect.args)) {
            OccurrenceStamp origin;
            const auto row = occurrences_.find(effect.model);
            if (row != occurrences_.end()) origin = {&row->second, row->second.generation}; // Headless has no UI mutations.
            behaviorActions_.push_back({origin, std::move(effect.action), std::move(effect.args)});
        }
    }
}

void Host::advanceMixedBehavior(Time now) {
    auto& mixed = *mixedBehavior_;
    if (now < mixed.wake) return;
    const auto delta = std::chrono::duration<double>(now - mixed.last).count();
    mixed.last = now;
    mixed.wake = now + mixed.interval;
    bool changed;
    try {
        changed = mixed.coordinator.advance(delta);
    } catch (const std::exception&) {
        // A failed batch may have entered one callback without its peer. Keep
        // only the last pair published at a successful boundary, drop effects,
        // and never run either component again in this Run.
        behavior_->failure = behaviorSnapshot();
        behavior_->failure["state"] = "failed";
        nativeFrameFailure_ = nativeFrameSnapshot();
        nativeFrameFailure_["state"] = "failed";
        mixedBehavior_.reset();
        behavior_->runtime.reset();
        nativeFrame_.reset();
        return;
    }
    if (changed) mixed.commit(*nativeFrame_, *behavior_->runtime);
    mixed.updatePublishedTick();
    drainBehaviorEffects(*behavior_->runtime);
    drainNativeFrameEffects(*nativeFrame_);
}

void Host::stopBehavior() {
    mixedBehavior_.reset();
    behavior_.reset();
    nativeFrame_.reset();
    nativeEvents_.reset();
    nativeFrameFailure_ = nullptr;
}

void Host::advanceNativeFrame(Time now) {
    if (!nativeFrame_ || now < nativeFrameWake_) return;
    const auto delta = std::chrono::duration<double>(now - nativeFrameLast_).count();
    nativeFrameLast_ = now;
    nativeFrameWake_ = now + nativeFrameInterval_;
    try {
        nativeFrame_->advance(delta);
    } catch (const std::exception&) {
        nativeFrameFailure_ = nativeFrameSnapshot();
        nativeFrameFailure_["state"] = "failed";
        nativeFrame_.reset();
        return;
    }
    drainNativeFrameEffects(*nativeFrame_);
}

void Host::drainNativeFrameEffects(NativeMotion& runtime) {
    // The serving thread owns the headless runtime, queue, and static occurrences.
    for(const auto& publication:runtime.takePublications())if(runtime.isCurrent(publication))
        publish_native_frame(publication.model,publication.type,publication.data);
    for (auto& effect : runtime.takeEffects()) {
        if (stopRequested() || runStopping_ || behaviorActions_.size() == maxBehaviorQueue) break;
        if (!runtime.isCurrent(effect) || !runtime.allowsAction(effect.model, effect.action) ||
            !validFrameAction(effect.model, effect.action, effect.args)) continue;
        OccurrenceStamp origin;
        if (const auto row = occurrences_.find(effect.model); row != occurrences_.end())
            origin = {&row->second, row->second.generation};
        behaviorActions_.push_back({origin, std::move(effect.action), std::move(effect.args)});
    }
}

static Json motionSnapshot(const std::vector<BehaviorPosition>& rows, std::uint64_t ticks) {
    Json positions = Json::array();
    for (const auto& row : rows) {
        const auto& p = row.position;
        positions.push_back({{"id", row.id}, {"position", {p.x, p.y, p.z}}});
    }
    return {{"state", "running"}, {"ticks", ticks}, {"positions", std::move(positions)}};
}

Json Host::nativeFrameSnapshot() const {
    if (mixedBehavior_) return motionSnapshot(mixedBehavior_->nativePositions, mixedBehavior_->publishedTicks);
    if (!nativeFrame_) return nativeFrameFailure_;
    return motionSnapshot(nativeFrame_->positions(), nativeFrame_->ticks());
}

Json Host::behaviorSnapshot() const {
    if (mixedBehavior_) return motionSnapshot(mixedBehavior_->behaviorPositions, mixedBehavior_->publishedTicks);
    if (!behavior_->runtime) return behavior_->failure;
    return motionSnapshot(behavior_->runtime->positions(), behavior_->runtime->ticks());
}

void Host::request_stop() noexcept {
    if (!stopRequested_.exchange(true, std::memory_order_acq_rel)) stopSignal_.signal();
}

bool Host::stopRequested() const noexcept { return stopRequested_.load(std::memory_order_acquire); }

void Host::ready() {
    {
        const std::lock_guard<std::timed_mutex> lock(publicMutex_);
        start_ = Clock::now();
        localPublicationReady_ = true;
    }
    if (options_.kind == "desktop" && options_.onPresentation) {
        const std::lock_guard<std::timed_mutex> lock(diagnosticsMutex_);
        presentationDiagnosticsReady_ = true;
    }
    if (mixedBehavior_) {
        mixedBehavior_->last = start_;
        mixedBehavior_->wake = start_ + mixedBehavior_->interval;
    } else if (behavior_) {
        behavior_->last = start_;
        behavior_->wake = start_ + behavior_->interval;
    }
    if (nativeFrame_ && !mixedBehavior_) {
        nativeFrameLast_ = start_;
        nativeFrameWake_ = start_ + nativeFrameInterval_;
    }
    if (options_.kind == "desktop" && (!behaviorActionGrants_.empty() || !nativeFrameActionGrants_.empty())) {
        const std::lock_guard<std::mutex> lock(behaviorMutex_);
        behaviorActionsReady_ = true;
    }
    if (!stopRequested() && options_.onReady) options_.onReady();
}

void Host::closeLocalPublication() {
    const std::lock_guard<std::timed_mutex> lock(publicMutex_);
    localPublicationReady_ = false;
}

bool Host::allowsFrameAction(FrameActionSource source, std::string_view model, std::string_view action) const {
    const auto& grants = source == FrameActionSource::native ? nativeFrameActionGrants_ : behaviorActionGrants_;
    const auto grant = grants.find(model);
    return grant != grants.end() && std::find(grant->second.begin(), grant->second.end(), action) != grant->second.end();
}

bool Host::enqueue_behavior_action(std::string_view model, std::string_view action, const Json& args,
                                   std::optional<std::uint64_t> generation) {
    return enqueueFrameAction(FrameActionSource::js, model, action, args, generation);
}

bool Host::enqueue_native_frame_action(std::string_view model, std::string_view action, const Json& args,
                                       std::optional<std::uint64_t> generation) {
    return enqueueFrameAction(FrameActionSource::native, model, action, args, generation);
}

bool Host::validFrameAction(std::string_view model, std::string_view action, const Json& args) const {
    if (model.empty() || model.size() > 256 || action.empty() || action.size() > 128 || !boundedBehaviorData(args))
        return false;
    const auto* tool = findTool(action);
    return tool && matchesSchema(tool->schema, args);
}

bool Host::enqueueFrameAction(FrameActionSource source, std::string_view model, std::string_view action, const Json& args,
                              std::optional<std::uint64_t> generation) {
    if (options_.kind != "desktop" || stopRequested() || !validFrameAction(model, action, args)) return false;
    {
        const std::unique_lock<std::mutex> lock(behaviorMutex_, std::try_to_lock);
        if (!lock || !behaviorActionsReady_ || stopRequested() ||
            behaviorActions_.size() == maxBehaviorQueue || !allowsFrameAction(source, model, action)) return false;
        OccurrenceStamp origin;
        if (const auto row = occurrences_.find(model); row != occurrences_.end()) {
            if (!generation) return false;
            origin = {&row->second, *generation};
            if (!origin.current()) return false;
        } else if (generation) {
            return false;
        }
        behaviorActions_.push_back({origin, std::string(action), args});
    }
    presentationWake_.signal();
    return true;
}

void Host::drainBehaviorActions() {
    std::array<PendingBehaviorAction, behaviorBatch> batch;
    std::size_t count = 0;
    {
        const std::lock_guard<std::mutex> lock(behaviorMutex_);
        while (count < batch.size() && !behaviorActions_.empty()) {
            batch[count++] = std::move(behaviorActions_.front());
            behaviorActions_.pop_front();
        }
        behaviorBatchPending_ = !behaviorActions_.empty();
    }
    for (std::size_t i = 0; i < count && !stopRequested(); ++i)
        startAction(nullptr, batch[i].name, batch[i].args, &batch[i].origin);
}

void Host::closeBehaviorActions() {
    runStopping_ = true;
    behaviorBatchPending_ = false;
    const std::lock_guard<std::mutex> lock(behaviorMutex_);
    behaviorActionsReady_ = false;
    occurrencesClosed_ = true;
    executionOccurrences_.clear();
    behaviorActions_.clear();
}

bool Host::set_model_mounted(std::string_view id, bool mounted) {
    if (options_.kind != "desktop") return false;
    {
        const std::lock_guard<std::mutex> lock(behaviorMutex_);
        const auto row = occurrences_.find(id);
        if (row == occurrences_.end() || occurrencesClosed_ || stopRequested() || row->second.mounted == mounted)
            return false;
        if (mounted) {
            if (occurrenceGeneration_ == UINT64_MAX) return false;
            row->second.generation = ++occurrenceGeneration_;
        } else {
            behaviorActions_.erase(std::remove_if(behaviorActions_.begin(), behaviorActions_.end(),
                [&](const PendingBehaviorAction& item) { return item.origin.occurrence == &row->second; }),
                behaviorActions_.end());
            occurrencesChanged_ = true;
        }
        row->second.mounted = mounted;
    }
    presentationWake_.signal();
    return true;
}

std::optional<std::uint64_t> Host::model_generation(std::string_view id) const {
    const std::lock_guard<std::mutex> lock(behaviorMutex_);
    const auto row = occurrences_.find(id);
    if (row == occurrences_.end() || !row->second.mounted || occurrencesClosed_ || stopRequested())
        return std::nullopt;
    return row->second.generation;
}

bool Host::ExecutionOccurrences::current() const noexcept {
    return origin.current() && std::all_of(targets.begin(), targets.end(),
        [](const OccurrenceStamp& target) { return target.current(); });
}

bool Host::executionOccurrencesCurrent(actions::ExecutionId execution) const {
    if (stopRequested()) return false;
    if (occurrences_.empty()) return true;
    const std::lock_guard<std::mutex> lock(behaviorMutex_);
    const auto row = executionOccurrences_.find(execution);
    return !occurrencesClosed_ && row != executionOccurrences_.end() && row->second.current();
}

bool Host::presentation_current(std::string_view executionId) const {
    const auto execution = parseExecutionId(executionId);
    return execution && executionOccurrencesCurrent(*execution);
}

void Host::retireOccurrences() {
    if (occurrences_.empty()) return;
    std::array<actions::ExecutionId, maxExecutions> retired;
    std::size_t count = 0;
    {
        const std::lock_guard<std::mutex> lock(behaviorMutex_);
        if (!occurrencesChanged_) return;
        occurrencesChanged_ = false;
        for (const auto& [execution, occurrences] : executionOccurrences_) {
            if (!occurrences.current()) retired[count++] = execution;
        }
    }
    for (std::size_t i = 0; i < count; ++i) engine_.cancel(retired[i], actions::Cancellation::interrupted);
}

const Host::PublicEvent* Host::programPublication(bool native,std::string_view program,std::string_view type,const Json& payload) const {
    if (stopRequested()) return nullptr;
    for (const auto& declaration : publicEvents_) {
        if (declaration.type != type) continue;
        const auto* route = std::get_if<ProgramPublisher>(&declaration.publisher);
        if (!route || route->native != native || route->program != program || !matchesSchema(declaration.schema, payload))
            return nullptr;
        try {
            if (payload.dump().size() > maxEventPayload) return nullptr;
        } catch (const Json::type_error&) {
            return nullptr;
        }
        return &declaration;
    }
    return nullptr;
}

bool Host::can_publish_program(std::string_view program,std::string_view type,const Json& payload) const {
    return boundedBehaviorData(payload) && programPublication(false,program,type,payload);
}

std::optional<std::string> Host::publish_program(std::string_view program,std::string_view type,const Json& payload) {
    if (!boundedBehaviorData(payload)) return std::nullopt;
    const auto* route=programPublication(false,program,type,payload);
    return route?publishLocalEvent(route->type,payload):std::nullopt;
}

bool Host::can_publish_native_frame(std::string_view model,std::string_view type,const Json& payload) const {
    return boundedBehaviorData(payload) && programPublication(true,model,type,payload);
}

std::optional<std::string> Host::publish_native_frame(std::string_view model,std::string_view type,const Json& payload) {
    if (!boundedBehaviorData(payload)) return std::nullopt;
    const auto* route=programPublication(true,model,type,payload);
    return route?publishLocalEvent(route->type,payload):std::nullopt;
}

bool Host::publish_grab(std::string_view instance, std::string_view phase) {
    if (options_.kind != "desktop" || stopRequested() || instance.empty() || instance.size() > maxGripId ||
        !isGripPhase(phase)) return false;
    for (const auto& declaration : publicEvents_) {
        const auto* route = std::get_if<GripPublisher>(&declaration.publisher);
        if (route && route->instance == instance && route->phase == phase)
            return publishLocalEvent(declaration.type, route->payload).has_value();
    }
    return false;
}

std::optional<std::string> Host::publishLocalEvent(const std::string& type, const Json& payload) {
    std::unique_lock<std::timed_mutex> lock(publicMutex_, std::defer_lock);
    if (!lock.try_lock_for(Ms{5}) || !localPublicationReady_ || stopRequested() ||
        publicLog_.cursor == maxSafeInt) return std::nullopt;
    const auto tick = static_cast<actions::Tick>(std::chrono::duration_cast<Ms>(Clock::now() - start_).count());
    auto record = publishPublicLocked(type, tick, payload);
    lock.unlock();
    notifyPublicEvent(type, payload);
    return record;
}

bool Host::hasClipPresentation() const noexcept {
    return options_.kind == "desktop" && options_.onClipStart && options_.onClipCancel;
}

bool Host::presentation_ticket_current(std::uint64_t ticket) {
    const std::lock_guard<std::mutex> lock(presentationMutex_);
    const auto pending = presentationTickets_.find(ticket);
    if (stopRequested() || pending == presentationTickets_.end() || pending->second.submitted ||
        !executionOccurrencesCurrent(pending->second.execution)) return false;
    const auto tick = static_cast<actions::Tick>(std::chrono::duration_cast<Ms>(Clock::now() - start_).count());
    return !pending->second.deadline || tick < *pending->second.deadline;
}

bool Host::complete_clip_marker(std::uint64_t ticket, bool success) {
    return complete_playback(ticket, success ? PlaybackEnd::completed : PlaybackEnd::failed);
}

bool Host::complete_playback(std::uint64_t ticket, PlaybackEnd result) {
    {
        const std::lock_guard<std::mutex> lock(presentationMutex_);
        const auto pending = presentationTickets_.find(ticket);
        if (pending == presentationTickets_.end() || pending->second.submitted ||
            stopRequested() || presentationResults_.size() >= maxPresentationTickets) return false;
        if (!executionOccurrencesCurrent(pending->second.execution)) return false;
        const auto tick = static_cast<actions::Tick>(std::chrono::duration_cast<Ms>(Clock::now() - start_).count());
        if (pending->second.deadline && tick >= *pending->second.deadline) return false;
        presentationResults_.push_back({pending->second.token, tick, pending->second.execution, result});
        pending->second.submitted = true;
    }
    presentationWake_.signal();
    return true;
}

void Host::cancelClipMarker(std::uint64_t ticket) noexcept {
    try { options_.onClipCancel(ticket); } catch (...) {}
}

void Host::finishClipMarker(std::uint64_t ticket, bool success) noexcept {
    {
        const std::lock_guard<std::mutex> lock(presentationMutex_);
        const auto pending = presentationTickets_.find(ticket);
        if (pending == presentationTickets_.end()) return;
        presentationTickets_.erase(pending);
    }
    if (!success) cancelClipMarker(ticket);
}

void Host::closePresentationTickets() noexcept {
    decltype(presentationTickets_) closing;
    {
        const std::lock_guard<std::mutex> lock(presentationMutex_);
        closing.swap(presentationTickets_);
        presentationResults_.clear();
    }
    for (const auto& entry : closing) cancelClipMarker(entry.first);
}

void Host::advanceActions(actions::Tick tick) {
    // All UI submissions are timestamped while holding the queue lock. Apply at
    // the original tick, rather than moving an already-queued result past a deadline.
    {
        std::array<std::optional<PresentationResult>, maxPresentationTickets> ready;
        std::size_t count = 0;
        {
            const std::lock_guard<std::mutex> lock(presentationMutex_);
            const auto end = std::find_if(presentationResults_.begin(), presentationResults_.end(),
                [&](const PresentationResult& result) { return result.tick > tick; });
            for (auto it = presentationResults_.begin(); it != end; ++it) ready[count++] = *it;
            presentationResults_.erase(presentationResults_.begin(), end);
        }
        for (std::size_t i = 0; i < count; ++i) {
            const auto& result = *ready[i];
            if (result.tick > engine_.now()) engine_.advance_by(result.tick - engine_.now());
            if (result.end == PlaybackEnd::interrupted)
                engine_.cancel(result.execution, actions::Cancellation::interrupted);
            else
                engine_.complete(result.token, result.end == PlaybackEnd::completed
                    ? actions::PrimitiveCompletion{actions::PrimitiveSucceeded{}}
                    : actions::PrimitiveCompletion{actions::PrimitiveFailed{presentationFailed}});
        }
    }
    if (tick > engine_.now()) engine_.advance_by(tick - engine_.now());
}

void Host::pump(Time now) {
    if (runStopping_ || stopRequested()) return;
    retireOccurrences();
    const auto tick = static_cast<actions::Tick>(std::chrono::duration_cast<Ms>(now - start_).count());
    advanceActions(tick);
    drainEvents();
    if (mixedBehavior_) {
        if (!stopRequested()) advanceMixedBehavior(now);
    } else {
        advanceBehavior(now);
        if (!stopRequested()) advanceNativeFrame(now);
    }
    drainBehaviorActions();
}

std::optional<Time> Host::nextWake() const {
    if (runStopping_ || stopRequested()) return std::nullopt;
    std::optional<Time> wake;
    if (const auto tick = engine_.next_wake()) wake = start_ + Ms{static_cast<Ms::rep>(*tick)};
    if (mixedBehavior_) {
        if (!wake || mixedBehavior_->wake < *wake) wake = mixedBehavior_->wake;
    } else {
        if (behavior_ && behavior_->runtime && (!wake || behavior_->wake < *wake)) wake = behavior_->wake;
        if (nativeFrame_ && (!wake || nativeFrameWake_ < *wake)) wake = nativeFrameWake_;
    }
    if (behaviorBatchPending_) {
        const auto pending = start_ + Ms{static_cast<Ms::rep>(engine_.now() + 1)};
        if (!wake || pending < *wake) wake = pending;
    }
    return wake;
}

Json Host::snapshot(actions::ExecutionId execution, const Tool& tool) const {
    const auto status = engine_.status(execution).value();
    const auto elapsed = status.started_at ? status.finished_at.value_or(engine_.now()) - *status.started_at : 0;
    Json result{{"executionId", executionId(execution)}, {"name", tool.name}, {"state", stateName(status.state)},
                {"durationMs", tool.duration.count()}, {"elapsedMs", elapsed},
                {"lane", status.lane == actions::Lane::foreground ? "foreground" : "background"},
                {"acceptedAtMs", status.accepted_at}};
    result["runId"] = runId_;
    if (status.started_at) result["startedAtMs"] = *status.started_at;
    if (status.finished_at) result["finishedAtMs"] = *status.finished_at;
    if (status.cancellation) result["cancellation"] = cancellationName(*status.cancellation);
    if (status.failure) result["failure"] = actionFailure(*status.failure);
    return result;
}

bool Host::canFollowAction(const Connection& connection) const noexcept {
    return connection.actionFollows.size() < 16 && actionFollowCount_ < maxActive;
}

void Host::attachActionFollow(Connection& connection, actions::ExecutionId execution) {
    if (connection.actionFollows.try_emplace(execution).second) {
        ++followedExecutions_[execution];
        ++actionFollowCount_;
    }
}

void Host::unpinActionFollow(actions::ExecutionId execution) noexcept {
    const auto it = followedExecutions_.find(execution);
    if (!--it->second) followedExecutions_.erase(it);
    --actionFollowCount_;
}

void Host::clearActionFollows(Connection& connection) noexcept {
    for (const auto& [execution, follow] : connection.actionFollows) unpinActionFollow(execution);
    connection.actionFollows.clear();
}

Reply Host::followAction(const Json& id, const Json& params, Connection& connection) {
    const auto& value = field(params, "executionId");
    if (!exactKeys(params, {"executionId"}) || !isString(value, 1, 64))
        return error(id, "invalid_params", "actions.follow requires executionId");
    const auto execution = parseExecutionId(value.get_ref<const std::string&>());
    if (!execution || !executions_.count(*execution))
        return error(id, "unknown_execution", "execution is not retained");
    if (connection.actionFollows.count(*execution))
        return error(id, "already_followed", "execution is already followed on this connection");
    if (!canFollowAction(connection)) return error(id, "capacity_exceeded", "action follow capacity reached");
    attachActionFollow(connection, *execution);
    return success(id, {{"runId", runId_}, {"executionId", value}});
}

Reply Host::callAndFollowAction(const Json& id, Json& request, Connection& connection) {
    auto& params = request.at("params");
    if (!exactKeys(params, {"name", "arguments", "follow"}) || params.at("follow") != true)
        return error(id, "invalid_params", "followed actions.call requires name, arguments and follow:true");
    if (!canFollowAction(connection)) return error(id, "capacity_exceeded", "action follow capacity reached");
    params.erase("follow");
    auto reply = dispatch(id, request);
    if (reply.value.contains("result")) {
        const auto& eid = reply.value.at("result").at("executionId").get_ref<const std::string&>();
        attachActionFollow(connection, *parseExecutionId(eid));
    }
    return reply;
}

std::optional<Time> Host::actionWake(const Connection& connection) const {
    std::optional<Time> wake;
    for (const auto& [execution, follow] : connection.actionFollows) {
        const auto status = engine_.status(execution).value();
        if (!isActive(status.state) || (status.started_at && !follow.started)) return Time::min();
        if (follow.started && (!wake || follow.next < *wake)) wake = follow.next;
    }
    return wake;
}

std::optional<Json> Host::pushActions(Connection& connection, Time now) {
    Json events = Json::array();
    for (auto it = connection.actionFollows.begin(); it != connection.actionFollows.end();) {
        const auto execution = it->first;
        auto& follow = it->second;
        const auto status = engine_.status(execution).value();
        const auto& tool = *executions_.at(execution);
        if (!follow.started && status.started_at) {
            auto row = snapshot(execution, tool);
            row.erase("durationMs"); // A plan's static budget is not live playback progress.
            row.erase("finishedAtMs");
            row.erase("cancellation");
            row.erase("failure");
            row["state"] = "started";
            row["elapsedMs"] = 0;
            events.push_back(std::move(row));
            follow.started = true;
            follow.next = start_ + Ms{static_cast<Ms::rep>(*status.started_at)} + Ms{100};
        }
        if (!isActive(status.state)) {
            auto row = snapshot(execution, tool);
            row.erase("durationMs");
            row["state"] = status.state == actions::State::succeeded ? "completed" :
                status.state == actions::State::failed ? "failed" :
                status.cancellation == actions::Cancellation::interrupted ||
                status.cancellation == actions::Cancellation::preempted ? "interrupted" : "cancelled";
            events.push_back(std::move(row));
            unpinActionFollow(execution);
            it = connection.actionFollows.erase(it);
        } else {
            if (follow.started && now >= follow.next) {
                auto row = snapshot(execution, tool);
                row.erase("durationMs");
                row["state"] = "ongoing";
                events.push_back(std::move(row));
                // Do not backfill heartbeats lost to transport backpressure.
                follow.next += Ms{100} * ((now - follow.next) / Ms{100} + 1);
            }
            ++it;
        }
    }
    if (events.empty()) return std::nullopt;
    return Json{{"event", "actions.batch"}, {"data", {{"runId", runId_}, {"events", std::move(events)}}}};
}

std::string Host::executionId(actions::ExecutionId execution) const {
    return runId_ + ":" + std::to_string(static_cast<std::uint64_t>(execution));
}

std::optional<actions::ExecutionId> Host::parseExecutionId(std::string_view text) const {
    if (text.size() <= runId_.size() + 1 || text.size() > 64 || text.compare(0, runId_.size(), runId_) != 0 ||
        text[runId_.size()] != ':') return std::nullopt;
    const auto number = text.substr(runId_.size() + 1);
    if (number.front() == '0') return std::nullopt;
    std::uint64_t value = 0;
    const auto end = number.data() + number.size();
    const auto parsed = std::from_chars(number.data(), end, value);
    if (parsed.ec != std::errc{} || parsed.ptr != end) return std::nullopt;
    return static_cast<actions::ExecutionId>(value);
}

bool Host::reject_presentation(std::string_view id, PresentationRejection reason) {
    const auto execution = parseExecutionId(id);
    if (reason != PresentationRejection::pose_rejected || !execution ||
        !executionOccurrencesCurrent(*execution)) return false;
    std::unique_lock<std::timed_mutex> lock(diagnosticsMutex_, std::defer_lock);
    if (!lock.try_lock_for(Ms{5}) || !presentationDiagnosticsReady_ || stopRequested() ||
        diagnostics_.cursor == maxSafeInt || observedPresentations_.count(*execution) == 0) return false;
    const auto tick = std::chrono::duration_cast<Ms>(Clock::now() - start_).count();
    addEvent(diagnostics_, {{"type", "presentation.rejected"}, {"reason", "pose_rejected"},
                            {"executionId", executionId(*execution)}, {"tickMs", tick}});
    return true;
}

void Host::closePresentationDiagnostics() {
    const std::lock_guard<std::timed_mutex> lock(diagnosticsMutex_);
    presentationDiagnosticsReady_ = false;
    observedPresentations_.clear();
}

Json Host::runSnapshot(Time now) const {
    Json active = Json::array();
    for (const auto& [execution, tool] : executions_) {
        if (isActive(engine_.status(execution).value().state)) active.push_back(snapshot(execution, *tool));
    }
    Json result{{"runId", runId_}, {"projectId", projectId_}, {"kind", options_.kind}, {"state", "ready"},
                {"uptimeMs", std::chrono::duration_cast<Ms>(now - start_).count()}, {"capabilities", capabilities()},
                {"activeExecutions", std::move(active)}};
    if (revision_) result["loadedRevision"] = *revision_;
    if (behavior_) result["behavior"] = behaviorSnapshot();
    if (nativeFrame_ || !nativeFrameFailure_.is_null()) result["nativeFrame"] = nativeFrameSnapshot();
    if (options_.kind == "desktop") {
        if (const auto& renderer = options_.renderer) {
            Json device{{"backend", renderer->backend}, {"device", renderer->device}, {"software", renderer->software}};
            if (!renderer->fallbackReason.empty()) device["fallbackReason"] = renderer->fallbackReason;
            result["renderer"] = std::move(device);
        }
        Json surfaces = Json::array();
        Json detached = Json::array();
        for (std::size_t i = 0; i < options_.surfaces.size(); ++i) {
            const auto& declared = options_.surfaces[i];
            std::optional<SurfaceDescriptor> actual;
            if (options_.currentSurface) {
                actual = options_.currentSurface(i);
                if (!actual || actual->id != declared.id || actual->layer != declared.layer ||
                    actual->width < 1 || actual->width > 16384 || actual->height < 1 || actual->height > 16384) {
                    detached.push_back(declared.id);
                    continue;
                }
            }
            const auto& surface = actual ? *actual : declared;
            surfaces.push_back({{"id", surface.id}, {"layer", surface.layer},
                                {"width", surface.width}, {"height", surface.height}});
        }
        if (!detached.empty()) result["detachedSurfaces"] = std::move(detached);
        result["surfaces"] = std::move(surfaces);
    }
    return result;
}

void Host::addEvent(EventLog& log, Json event) {
    if (log.cursor == maxSafeInt) throw std::runtime_error("event cursor exhausted");
    event["seq"] = log.cursor + 1;
    event["runId"] = runId_;
    log.events.push_back(std::move(event));
    ++log.cursor;
    if (log.events.size() > eventRetention) log.events.pop_front();
    presentationWake_.signal();
}

void Host::addDiagnostic(Json event) {
    const std::lock_guard<std::timed_mutex> lock(diagnosticsMutex_);
    addEvent(diagnostics_, std::move(event));
}

std::string Host::publishPublicLocked(const std::string& type, actions::Tick tick, Json payload) {
    if (publicLog_.cursor == maxSafeInt) throw std::runtime_error("event cursor exhausted");
    auto record = runId_ + ":public:" + std::to_string(publicLog_.cursor + 1);
    addEvent(publicLog_, {{"type", type}, {"tickMs", tick}, {"eventId", record}, {"payload", std::move(payload)}});
    return record;
}

void Host::notifyPublicEvent(const std::string& type, const Json& payload) noexcept {
    if (stopRequested()) return;
    if(options_.kind=="headless"&&nativeFrame_&&nativeEvents_){
        try{
            const auto route=nativeEvents_->publicRoutes.find(type);
            if(route!=nativeEvents_->publicRoutes.end()&&boundedBehaviorData(payload))
                nativeEvents_->offerTo(*nativeFrame_,route->second,type,payload);
        }catch(...) {} // Committed public records are independent of app delivery.
    }
    // Delivery never runs JS; the runtime dispatches queued events on its next fixed step.
    if (options_.kind == "headless" && behavior_ && behavior_->runtime) {
        try {
            const auto route = behaviorEventTargets_.find(type);
            if (route != behaviorEventTargets_.end()) {
                for (const auto& model : route->second)
                    behavior_->runtime->enqueue(model, type, payload);
            }
        } catch (...) {} // Ring commit is independent of best-effort local delivery.
    }
    if (options_.onPublicEvent) {
        // The record is already committed even if a trusted observer fails.
        try { options_.onPublicEvent(type, payload); } catch (...) {}
    }
}

void Host::publishActionPhase(std::string_view phase, actions::ExecutionId execution) noexcept {
    try {
        const Json data{{"action", executions_.at(execution)->name}, {"executionId", executionId(execution)}};
        if (options_.onFrameworkEvent) options_.onFrameworkEvent(phase, data);
        else if (options_.kind == "headless") routeFrameworkBehaviorEvent(phase, data);
    } catch (...) {} // A local observer cannot change the scheduler outcome.
}

void Host::notifyActionStarted(actions::ExecutionId execution) {
    if (startedExecutions_.count(execution)) return;
    const auto status = engine_.status(execution);
    if (!status || !status->started_at) return;
    startedExecutions_.insert(execution);
    publishActionPhase("action.started", execution);
}

void Host::stopActions() {
    for (const auto& entry : executions_) engine_.cancel(entry.first, actions::Cancellation::shutdown);
    drainEvents();
}

void Host::drainEvents() {
    for (const auto& event : engine_.drain_events()) {
        if (const auto* mark = std::get_if<actions::MarkerEvent>(&event)) {
            notifyActionStarted(mark->execution);
            // A transition observed during a scheduler tick still suppresses stale
            // publication/dispatch. The UI also rechecks before applying queued work.
            if (!executionOccurrencesCurrent(mark->execution)) continue;
            const auto& tool = *executions_.at(mark->execution);
            const auto id = executionId(mark->execution);
            addDiagnostic({{"type", "execution.marker"}, {"tickMs", mark->tick},
                           {"executionId", id}, {"name", tool.name}, {"marker", mark->name}});
            // Never route diagnostic events or invocation arguments into this stream.
            for (const auto& declaration : publicEvents_) {
                const auto* publisher = std::get_if<MarkerPublisher>(&declaration.publisher);
                if (publisher && publisher->action == tool.name && publisher->marker == mark->name) {
                    {
                        const std::lock_guard<std::timed_mutex> lock(publicMutex_);
                        publishPublicLocked(declaration.type, mark->tick, publisher->payload);
                    }
                    notifyPublicEvent(declaration.type, publisher->payload);
                }
            }
            if (options_.onMarker) options_.onMarker(tool.name, mark->name);
            if (tool.playbackMarkers.count(mark->name)) {
                auto starts = pendingPlaybackStarts_.find(mark->execution);
                if (starts != pendingPlaybackStarts_.end() && starts->second.front().first == mark->name) {
                    const auto ticket = starts->second.front().second;
                    starts->second.pop_front();
                    if (starts->second.empty()) pendingPlaybackStarts_.erase(starts);
                    if (presentation_ticket_current(ticket) && !options_.onPlaybackStart(ticket, tool.name, mark->name))
                        complete_playback(ticket, PlaybackEnd::failed);
                }
            } else if (options_.onPresentation && !stopRequested()) {
                // The transport may still pump while flushing the stop response.
                const auto args = presentationArgs_.find(mark->execution);
                if (args != presentationArgs_.end()) {
                    if (options_.kind == "desktop") {
                        const std::lock_guard<std::timed_mutex> lock(diagnosticsMutex_);
                        observedPresentations_.insert(mark->execution);
                    }
                    options_.onPresentation(tool.name, mark->name, id, args->second);
                }
            }
        } else {
            const auto& terminal = std::get<actions::TerminalEvent>(event);
            notifyActionStarted(terminal.execution);
            pendingPlaybackStarts_.erase(terminal.execution);
            const bool interrupted = terminal.cancellation == actions::Cancellation::preempted ||
                                     terminal.cancellation == actions::Cancellation::interrupted;
            publishActionPhase(terminal.state == actions::State::succeeded ? "action.completed" :
                terminal.state == actions::State::failed ? "action.failed" :
                interrupted ? "action.interrupted" : "action.cancelled", terminal.execution);
            presentationArgs_.erase(terminal.execution);
            const auto& tool = *executions_.at(terminal.execution);
            Json entry{{"type", "execution.terminal"}, {"tickMs", terminal.tick},
                       {"executionId", executionId(terminal.execution)}, {"name", tool.name},
                       {"state", stateName(terminal.state)}};
            if (terminal.cancellation) entry["cancellation"] = cancellationName(*terminal.cancellation);
            if (terminal.failure) entry["failure"] = actionFailure(*terminal.failure);
            addDiagnostic(std::move(entry));
        }
    }
    for (const auto& entry : executions_) notifyActionStarted(entry.first);
}

Reply Host::watch(const Json& id, const Json& params, bool isPublic, Time now, const EventScope* grant) const {
    for (const auto& entry : params.items()) {
        if (entry.key() != "after" && !(isPublic && (entry.key() == "type" || entry.key() == "ticket")))
            return error(id, "invalid_params", "unsupported event subscription parameter");
    }
    const auto& filter = field(params, "type");
    if (params.contains("type")) {
        if (!isString(filter, 1, 128)) return error(id, "invalid_params", "type must be a bounded string");
        if (std::none_of(publicEvents_.begin(), publicEvents_.end(), [&](const PublicEvent& e) {
                return e.visibleTo(grant) && filter == e.type;
            })) return error(id, "unknown_event_type", "public event type is not declared");
    }
    std::unique_lock<std::timed_mutex> eventLock(isPublic ? publicMutex_ : diagnosticsMutex_);
    const auto& log = isPublic ? publicLog_ : diagnostics_;
    Json result{{"runId", runId_}, {"version", 1}, {"cursor", log.cursor}, {"events", Json::array()}};
    const auto& afterValue = field(params, "after");
    const bool resume = params.contains("after");
    if (resume && (!afterValue.is_number_integer() || afterValue < 0 || afterValue > maxSafeInt))
        return error(id, "invalid_params", "after must be a nonnegative safe integer");
    const auto after = resume ? afterValue.get<std::uint64_t>() : 0;
    const auto oldest = log.cursor + 1 - log.events.size();
    const bool gap = resume && (after > log.cursor || after + 1 < oldest);
    if (gap) result["gap"] = {{"after", after}, {"oldest", oldest}};
    if (!resume || gap) {
        eventLock.unlock();
        if (!isPublic) result["snapshot"] = runSnapshot(now);
        return success(id, std::move(result));
    }
    const auto end = std::min(log.cursor, after + eventBatch);
    result["cursor"] = end;
    auto& batch = result.at("events");
    for (auto seq = after + 1; seq <= end; ++seq) {
        const auto& event = log.events[static_cast<std::size_t>(seq - oldest)];
        const auto& type = event.at("type").get_ref<const std::string&>();
        if (!filter.is_null() && filter != type) continue;
        if (isPublic && filter.is_null()) {
            const auto declared = std::find_if(publicEvents_.begin(), publicEvents_.end(),
                [&](const PublicEvent& e) { return e.type == type; });
            if (declared == publicEvents_.end() || !declared->visibleTo(grant)) continue;
        }
        batch.push_back(event);
    }
    return success(id, std::move(result));
}

#include "duplex_session.inc"

Reply Host::dispatch(const Json& id, Json& request) {
    const auto& methodValue = field(request, "method");
    const auto& params = field(request, "params");
    if (!methodValue.is_string() || !params.is_object())
        return error(id, "invalid_request", "request requires method, runId and object params");
    const bool ticketBearing = params.contains("ticket");
    const auto denied = [&] { return error(id, "permission_denied", "Event access denied"); };
    if (ticketBearing && methodValue != "events.list") {
        if (methodValue == "runs.status" || methodValue == "runs.watch" || methodValue == "runs.stop" ||
            methodValue == "actions.list" || methodValue == "actions.call" || methodValue == "actions.status" ||
            methodValue == "actions.cancel" || methodValue == "actions.follow" || methodValue == "messages.send")
            return denied();
        return error(id, "unknown_method", "method is not supported");
    }
    const auto& requestedRun = field(request, "runId");
    if (!requestedRun.is_string())
        return ticketBearing ? denied() : error(id, "invalid_request", "request requires method, runId and object params");
    if (requestedRun != runId_)
        return ticketBearing ? denied() : error(id, "wrong_run", "runId does not match this host");
    std::optional<EventScope> grant;
    if (ticketBearing) {
        const auto& ticket = params.at("ticket");
        if (!ticket.is_string()) return denied();
        auto scope = event_grants::verify(runId_, ticket.get_ref<const std::string&>());
        if (!scope) return denied();
        grant = EventScope{std::move(scope->permission), std::move(scope->session)};
    }
    const auto& method = methodValue.get_ref<const std::string&>();
    const auto now = Clock::now();
    pump(now);
    if (method == "runs.status") {
        if (params.empty()) return success(id, runSnapshot(now));
        if (exactKeys(params, {"playback"})) {
            const auto& selector = params.at("playback");
            if (!exactKeys(selector, {"instance", "clip"}) || !selector.at("instance").is_string() ||
                !selector.at("clip").is_string())
                return error(id, "invalid_params", "playback requires exact instance and clip identifiers");
            const auto& instance = selector.at("instance").get_ref<const std::string&>();
            const auto& clip = selector.at("clip").get_ref<const std::string&>();
            if (!isPlaybackInstance(instance) || !isPlaybackClip(clip))
                return error(id, "invalid_params", "playback requires exact instance and clip identifiers");
            const auto unavailable = [&] { return error(id, "presentation_unavailable", "Playback status is unavailable"); };
            if (options_.kind != "desktop" || !options_.queryPlayback || stopRequested() || runStopping_)
                return unavailable();
            std::optional<PlaybackProgress> progress;
            try { progress = options_.queryPlayback(instance, clip); }
            catch (...) { return unavailable(); }
            if (progress && (!std::isfinite(progress->seconds) || !std::isfinite(progress->duration) ||
                !std::isfinite(progress->rate) || progress->seconds < 0 || progress->seconds > progress->duration ||
                progress->rate < 0.125 || progress->rate > 8)) return unavailable();
            auto result = runSnapshot(now);
            result["playback"] = progress ? Json{{"instance", instance}, {"clip", clip},
                {"seconds", progress->seconds}, {"duration", progress->duration}, {"rate", progress->rate},
                {"paused", progress->paused}, {"loop", progress->loop}} : Json(nullptr);
            return success(id, std::move(result));
        }
        if (!exactKeys(params, {"resources"}) || !params.at("resources").is_boolean())
            return error(id, "invalid_params", "runs.status accepts either boolean resources or an exact playback selector");
        if (params.at("resources") == false) return success(id, runSnapshot(now));
        const auto sample = sampleProcessResources();
        if (!sample || sample->cpuTimeMs > maxSafeInt || !sample->residentBytes || sample->residentBytes > maxSafeInt)
            return error(id, "resources_unavailable", "Process resource counters are unavailable");
        auto result = runSnapshot(now);
        result["resources"] = {{"scope", "process"}, {"cpuTimeMs", sample->cpuTimeMs}, {"residentBytes", sample->residentBytes}};
        return success(id, std::move(result));
    }
    if (method == "runs.stop") {
        stopActions();
        closePresentationTickets();
        closePresentationDiagnostics();
        closeBehaviorActions();
        presentationArgs_.clear();
        closeLocalPublication();
        stopBehavior();
        return success(id, {{"runId", runId_}, {"state", "stopping"}}, true);
    }
    if (method == "runs.watch") return watch(id, params, false, now);
    if (method == "events.list") {
        if (params.size() > (ticketBearing ? 1U : 0U))
            return error(id, "invalid_params", "events.list accepts only an optional ticket");
        Json catalog = Json::array();
        for (const auto& event : publicEvents_) {
            if (!event.visibleTo(grant ? &*grant : nullptr)) continue;
            catalog.push_back({{"type", event.type}, {"description", event.description}, {"payloadSchema", event.schema}});
        }
        return success(id, {{"runId", runId_}, {"version", 1}, {"events", std::move(catalog)}});
    }
    if (method == "actions.list") {
        Json tools = Json::array();
        for (const auto& tool : tools_)
            tools.push_back({{"name", tool.name}, {"description", tool.description}, {"inputSchema", tool.schema}});
        return success(id, {{"tools", std::move(tools)}});
    }
    if (method == "actions.call") {
        const auto& name = field(params, "name");
        if (!exactKeys(params, {"name", "arguments"}) || !isString(name, 1, 128))
            return error(id, "invalid_params", "actions.call requires name and arguments");
        return startAction(&id, name.get_ref<const std::string&>(), request.at("params").at("arguments"));
    }
    if (method == "actions.status" || method == "actions.cancel") {
        const auto& executionId = field(params, "executionId");
        if (!isString(executionId, 1, 64)) return error(id, "invalid_params", "executionId is required");
        const auto execution = parseExecutionId(executionId.get_ref<const std::string&>());
        const auto it = execution ? executions_.find(*execution) : executions_.end();
        if (it == executions_.end())
            return error(id, "unknown_execution", "execution is not retained");
        if (method == "actions.cancel") {
            engine_.cancel(*execution);
            drainEvents();
        }
        return success(id, snapshot(*execution, *it->second));
    }
    return error(id, "unknown_method", "method is not supported");
}

const Host::Tool* Host::findTool(std::string_view name) const {
    const auto tool = std::find_if(tools_.begin(), tools_.end(), [&](const Tool& t) { return name == t.name; });
    return tool == tools_.end() ? nullptr : &*tool;
}

Reply Host::startAction(const Json* requestId, std::string_view name, Json& args, const OccurrenceStamp* origin) {
    auto reject = [&](const char* code, const char* message) {
        return requestId ? error(*requestId, code, message) : Reply{};
    };
    const auto* tool = findTool(name);
    if (!tool) return reject("unknown_action", "action is not declared");
    if (!matchesSchema(tool->schema, args)) return reject("invalid_arguments", "arguments do not match inputSchema");
    if (tool->requiresClip && !hasClipPresentation())
        return reject("presentation_unavailable", "clip marker action requires an embedded desktop player");
    if (!tool->playbackMarkers.empty() && (!options_.onPlaybackStart || !options_.onClipCancel))
        return reject("presentation_unavailable", "playback action requires an embedded desktop player");
    retireOccurrences();
    ExecutionOccurrences dependencies;
    if (!occurrences_.empty()) {
        const std::lock_guard<std::mutex> lock(behaviorMutex_);
        if (origin) {
            dependencies.origin = *origin;
            if (!origin->current()) return {};
        }
        for (const auto& target : tool->occurrenceTargets) {
            const auto row = occurrences_.find(target);
            if (row == occurrences_.end()) continue; // Static occurrence retains legacy semantics.
            if (!row->second.mounted) return reject("presentation_unavailable", "model occurrence is not mounted");
            dependencies.targets.push_back({&row->second, row->second.generation});
        }
    }
    auto oldestTerminal = executions_.end();
    std::size_t active = 0;
    for (auto it = executions_.begin(); it != executions_.end(); ++it) {
        const auto status = engine_.status(it->first).value();
        if (isActive(status.state)) ++active;
        else if (oldestTerminal == executions_.end() && !followedExecutions_.count(it->first)) oldestTerminal = it;
    }
    std::set<actions::ExecutionId> displaced;
    for (const auto& channel : tool->plan.channels)
        if (const auto owner = engine_.channel_owner(channel)) displaced.insert(*owner);
    if (active - displaced.size() >= maxActive ||
        (executions_.size() == maxExecutions && oldestTerminal == executions_.end()))
        return reject("capacity_exceeded", "action capacity reached");
    const auto scheduled = engine_.start(tool->plan, actions::ChannelPolicy::latest);
    const auto execution = std::get_if<actions::ExecutionId>(&scheduled);
    if (!execution) return reject("capacity_exceeded", "could not schedule declared action plan");
    if (executions_.size() == maxExecutions) {
        if (!engine_.forget(oldestTerminal->first)) throw std::logic_error("terminal execution was not retained");
        if (options_.kind == "desktop" && options_.onPresentation) {
            const std::lock_guard<std::timed_mutex> lock(diagnosticsMutex_);
            observedPresentations_.erase(oldestTerminal->first);
        }
        if (!occurrences_.empty()) {
            const std::lock_guard<std::mutex> lock(behaviorMutex_);
            executionOccurrences_.erase(oldestTerminal->first);
        }
        startedExecutions_.erase(oldestTerminal->first);
        executions_.erase(oldestTerminal);
    }
    executions_.emplace(*execution, tool);
    if (!occurrences_.empty()) {
        const std::lock_guard<std::mutex> lock(behaviorMutex_);
        executionOccurrences_.emplace(*execution, std::move(dependencies));
    }
    if (options_.onPresentation && !tool->markers.empty()) presentationArgs_.emplace(*execution, std::move(args));
    drainEvents(); // Preempted terminal events precede replacement acceptance.
    addDiagnostic({{"type", "execution.accepted"}, {"tickMs", engine_.now()},
                   {"executionId", executionId(*execution)}, {"name", tool->name}});
    return requestId ? success(*requestId, snapshot(*execution, *tool)) : Reply{};
}

int serve(Host& host, const std::filesystem::path& endpoint) {
    if (host.servingStarted_) throw std::logic_error("Run host can only serve once");
    host.servingStarted_ = true;
    int result;
    try {
        if (!host.stopRequested()) host.startBehavior();
        result = host.stopRequested() ? 0 : serveTransport(host, endpoint);
    } catch (...) {
        host.stopActions();
        host.closePresentationTickets();
        host.closePresentationDiagnostics();
        host.closeBehaviorActions();
        host.presentationArgs_.clear();
        host.stopBehavior();
        host.closeLocalPublication();
        // Endpoint RAII has already run. Preserve the original failure.
        try { if (host.options_.onStopped) host.options_.onStopped(); } catch (...) {}
        throw;
    }
    host.stopActions();
    host.closePresentationTickets();
    host.closePresentationDiagnostics();
    host.closeBehaviorActions();
    host.presentationArgs_.clear();
    host.stopBehavior();
    host.closeLocalPublication();
    if (host.options_.onStopped) host.options_.onStopped();
    return result;
}

}
