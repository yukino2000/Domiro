#pragma once

#include "vendor/json.hpp"
#include "../runtime-actions/action_engine.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace domiro {
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;
using Time = Clock::time_point;
using Ms = std::chrono::milliseconds;

constexpr std::size_t maxRequestBytes = 64 * 1024;
constexpr std::size_t maxResponseBytes = 512 * 1024;
constexpr Ms ioTimeout{2000};

class NativeMotion;
class SceneBehavior;

struct Reply {
    Json value;
    bool stop = false;
};

struct SurfaceDescriptor {
    std::string id;
    std::string layer;
    int width = 0;
    int height = 0;
};

// Copied from the successfully initialized renderer before the desktop Run is
// registered. Status never queries a device or synchronizes with rendering.
struct RendererDescriptor {
    std::string backend, device;
    bool software = false;
    std::string fallbackReason;
};

struct PlaybackProgress {
    double seconds, duration, rate;
    bool paused, loop;
};

enum class PresentationRejection { pose_rejected };

struct HostOptions {
    std::string kind = "headless";
    std::vector<SurfaceDescriptor> surfaces;
    std::optional<RendererDescriptor> renderer;
    // Native serving-thread snapshot. A detached surface is not a live descriptor.
    std::function<std::optional<SurfaceDescriptor>(std::size_t)> currentSurface;
    // Called on the serving thread. Do not block or call back into the host;
    // copy any borrowed strings before handing work to another thread.
    std::function<void(const std::string& tool, const std::string& marker)> onMarker;
    std::function<void()> onReady;
    std::function<void()> onStopped;
    // Both marker observers run if supplied. Execution ID and validated arguments
    // are borrowed for this call only; enqueue only the fields the UI needs.
    std::function<void(const std::string& tool, const std::string& marker, const std::string& executionId,
                       const Json& validatedArgs)> onPresentation;
    // After commit, outside the ring lock, on the publisher thread (UI or serve).
    // Borrowed, already projected data; enqueue only, do not reenter Host/VM.
    std::function<void(const std::string& type, const Json& payload)> onPublicEvent;
    std::function<bool(std::string_view type, const Json& payload)> onClientMessage;
    std::function<void(const Json& state)> onClientConnection;
    // Optional embedding snapshot. Borrowed only during construction; a changed
    // surface/tool/publication contract must not be served under an earlier scene.
    std::optional<std::string_view> expectedManifest;
    // Serving-thread callbacks enqueue native UI work; do not reenter the scheduler.
    std::function<bool(std::uint64_t ticket, const std::string& instance, const std::string& clip,
                       const std::string& marker)> onClipStart;
    std::function<void(std::uint64_t ticket)> onClipCancel;
    std::function<bool(std::uint64_t ticket, const std::string& action, const std::string& marker)> onPlaybackStart;
    std::function<void(std::string_view type, const Json& data)> onFrameworkEvent;
    // Thread-safe exact lookup, called only for an explicit playback status query.
    // Do not wait on the UI thread or retain the borrowed selector.
    std::function<std::optional<PlaybackProgress>(std::string_view instance, std::string_view clip)> queryPlayback;
};

class Host {
public:
    Host(std::string runId, const std::filesystem::path& manifest, HostOptions options = {});
    ~Host();
    static void checkManifest(const std::filesystem::path& manifest);
    // Trusted script owner only; program is the authenticated binding ID.
    bool can_publish_program(std::string_view program, std::string_view type, const Json& payload) const;
    // A record ID means the explicitly supplied payload was committed.
    std::optional<std::string> publish_program(std::string_view program, std::string_view type, const Json& payload);
    bool can_publish_native_frame(std::string_view model,std::string_view type,const Json& payload) const;
    std::optional<std::string> publish_native_frame(std::string_view model,std::string_view type,const Json& payload);
    // Trusted desktop owner only, after a committed local pointer outcome.
    // The declaration supplies all payload data. True means the event was committed.
    bool publish_grab(std::string_view instance, std::string_view phase);
    // Native UI only. Managed occurrences require the generation captured by the
    // producing occurrence. True means queued, not accepted by the scheduler.
    bool enqueue_behavior_action(std::string_view model, std::string_view action, const Json& args,
                                 std::optional<std::uint64_t> generation = std::nullopt);
    // Same owner-thread queue and occurrence checks, but only a verified native
    // frame binding may authorize the emitting model and action.
    bool enqueue_native_frame_action(std::string_view model, std::string_view action, const Json& args,
                                     std::optional<std::uint64_t> generation = std::nullopt);
    // Exact manifest IDs only. A transition wakes the serving thread without
    // invoking the scheduler or a UI hook inline. Repeating the state is a no-op.
    bool set_model_mounted(std::string_view id, bool mounted);
    std::optional<std::uint64_t> model_generation(std::string_view id) const;
    // UI dispatch-time guard for work already queued by onPresentation.
    bool presentation_current(std::string_view executionId) const;
    // Validate an already-posted native start before mutating its UI target.
    bool presentation_ticket_current(std::uint64_t ticket);
    // Trusted desktop owner only; commits a separate diagnostic fact, not an action result.
    bool reject_presentation(std::string_view executionId, PresentationRejection reason);
    // Trusted native completion; true queues the first result for a live ticket.
    bool complete_clip_marker(std::uint64_t ticket, bool success);
    enum class PlaybackEnd { completed, interrupted, failed };
    bool complete_playback(std::uint64_t ticket, PlaybackEnd);
    void request_stop() noexcept;
    bool stopRequested() const noexcept;
    void ready();
    void pump(Time now);
    std::optional<Time> nextWake() const;
    Reply request(std::string_view frame);
    struct Connection {
        bool open = false, readOnly = false, attachPending = false, attached = false, revoked = false;
        std::uint64_t cursor = 0;
        std::string filter, ticket;
        Time recheck{};
        struct ActionFollow { bool started = false; Time next{}; };
        std::map<actions::ExecutionId, ActionFollow> actionFollows;
    };
    Reply request(std::string_view frame, Connection& connection);
    std::optional<Json> push(Connection&, Time now);
    void detach(Connection&) noexcept;
    Reply followAction(const Json& id, const Json& params, Connection&);
    Reply callAndFollowAction(const Json& id, Json& request, Connection&);
    std::optional<Json> pushActions(Connection&, Time now);
    std::optional<Time> actionWake(const Connection&) const;
    void clearActionFollows(Connection&) noexcept;

private:
    friend int serve(Host&, const std::filesystem::path&);
    friend int serveTransport(Host&, const std::filesystem::path&);
    friend class Session;

    struct StopSignal {
        explicit StopSignal(bool autoReset = false);
        ~StopSignal();
        StopSignal(const StopSignal&) = delete;
        StopSignal& operator=(const StopSignal&) = delete;
        void signal() noexcept;
        std::intptr_t native;
    };

    struct Tool {
        std::string name;
        std::string description;
        Json schema;
        actions::Plan plan;
        std::vector<std::string> markers;
        Ms duration;
        bool requiresClip = false;
        std::set<std::string> playbackMarkers;
        std::vector<std::string> occurrenceTargets;
    };
    struct MarkerPublisher {
        std::string action, marker;
        Json payload;
    };
    struct ProgramPublisher {
        std::string program;
        bool native = false;
    };
    struct GripPublisher {
        std::string instance, phase;
        Json payload;
    };
    struct EventScope {
        std::string permission, session;
    };
    struct PublicEvent {
        std::string type;
        std::string description;
        Json schema;
        std::variant<MarkerPublisher, ProgramPublisher, GripPublisher> publisher;
        std::optional<EventScope> scope; // Absent for legacy current-user streams.
        bool visibleTo(const EventScope* grant) const {
            return !scope || (grant && scope->permission == grant->permission && scope->session == grant->session);
        }
    };
    struct EventLog {
        std::uint64_t cursor = 0;
        std::deque<Json> events;
    };

    Reply dispatch(const Json& id, Json& request);
    struct OccurrenceState { std::uint64_t generation; bool mounted = true; };
    struct OccurrenceStamp {
        const OccurrenceState* occurrence = nullptr; // Stable after manifest validation.
        std::uint64_t generation = 0;
        bool current() const noexcept {
            return !occurrence || (occurrence->mounted && occurrence->generation == generation);
        }
    };
    struct ExecutionOccurrences {
        OccurrenceStamp origin;
        std::vector<OccurrenceStamp> targets;
        bool current() const noexcept;
    };
    Reply startAction(const Json* requestId, std::string_view name, Json& args, const OccurrenceStamp* origin = nullptr);
    void retireOccurrences();
    bool executionOccurrencesCurrent(actions::ExecutionId execution) const;
    const Tool* findTool(std::string_view name) const;
    Json snapshot(actions::ExecutionId execution, const Tool& tool) const;
    Json runSnapshot(Time now) const;
    struct ProcessResources { std::uint64_t cpuTimeMs, residentBytes; };
    static std::optional<ProcessResources> sampleProcessResources() noexcept;
    std::string executionId(actions::ExecutionId execution) const;
    std::optional<actions::ExecutionId> parseExecutionId(std::string_view text) const;
    void drainEvents();
    void notifyActionStarted(actions::ExecutionId execution);
    void publishActionPhase(std::string_view phase, actions::ExecutionId execution) noexcept;
    void stopActions();
    bool canFollowAction(const Connection&) const noexcept;
    void attachActionFollow(Connection&, actions::ExecutionId);
    void unpinActionFollow(actions::ExecutionId) noexcept;
    void addDiagnostic(Json event);
    void closePresentationDiagnostics();
    void addEvent(EventLog& log, Json event);
    std::string publishPublicLocked(const std::string& type, actions::Tick tick, Json payload);
    std::optional<std::string> publishLocalEvent(const std::string& type, const Json& payload);
    void notifyPublicEvent(const std::string& type, const Json& payload) noexcept;
    const PublicEvent* programPublication(bool native,std::string_view program,std::string_view type,const Json& payload) const;
    void closeLocalPublication();
    struct BehaviorState;
    struct MixedBehaviorState;
    void startBehavior();
    void mountNativeFrameEvents(const Json& manifest);
    bool routeFrameworkBehaviorEvent(std::string_view type,const Json& data) noexcept;
    void drainBehaviorActions();
    void closeBehaviorActions();
    enum class FrameActionSource { js, native };
    bool allowsFrameAction(FrameActionSource source, std::string_view model, std::string_view action) const;
    bool validFrameAction(std::string_view model, std::string_view action, const Json& args) const;
    bool enqueueFrameAction(FrameActionSource source, std::string_view model, std::string_view action, const Json& args,
                            std::optional<std::uint64_t> generation);
    void advanceBehavior(Time now);
    void advanceMixedBehavior(Time now);
    void drainBehaviorEffects(SceneBehavior& runtime);
    void stopBehavior();
    void advanceNativeFrame(Time now);
    void drainNativeFrameEffects(NativeMotion& runtime);
    Json nativeFrameSnapshot() const;
    Json behaviorSnapshot() const;
    class ClipMarkerInvocation;
    class PlaybackInvocation;
    bool hasClipPresentation() const noexcept;
    void cancelClipMarker(std::uint64_t ticket) noexcept;
    void closePresentationTickets() noexcept;
    void finishClipMarker(std::uint64_t ticket, bool success) noexcept;
    void advanceActions(actions::Tick tick);
    Reply watch(const Json& id, const Json& params, bool isPublic, Time now, const EventScope* grant = nullptr) const;

    std::string runId_;
    std::string projectId_;
    std::optional<std::string> revision_;
    std::vector<Tool> tools_;
    std::vector<PublicEvent> publicEvents_;
    std::map<std::string, Json, std::less<>> inboundMessages_;
    std::size_t attachments_ = 0;
    void notifyAttachment() noexcept;
    EventLog diagnostics_;
    mutable std::timed_mutex diagnosticsMutex_;
    // Only IDs actually handed to onPresentation, retained no longer than executions_.
    std::set<actions::ExecutionId> observedPresentations_;
    bool presentationDiagnosticsReady_ = false; // Protected by diagnosticsMutex_.
    EventLog publicLog_;
    mutable std::timed_mutex publicMutex_;
    bool localPublicationReady_ = false; // Protected with start_ by publicMutex_ for owner-side reads.
    std::map<actions::ExecutionId, const Tool*> executions_;
    std::set<actions::ExecutionId> startedExecutions_;
    std::map<actions::ExecutionId,std::size_t> followedExecutions_;
    std::size_t actionFollowCount_ = 0;
    std::map<actions::ExecutionId, std::deque<std::pair<std::string, std::uint64_t>>> pendingPlaybackStarts_;
    // Serving-thread only; never part of execution status or either event stream.
    std::map<actions::ExecutionId, Json> presentationArgs_;
    Time start_;
    HostOptions options_;
    StopSignal stopSignal_;
    std::atomic<bool> stopRequested_{false};
    bool servingStarted_ = false;
    std::filesystem::path behaviorManifestPath_;
    std::string behaviorManifestBytes_;
    std::unique_ptr<BehaviorState> behavior_;
    bool hasJsBehavior_ = false;
    bool hasNativeFrame_ = false;
    bool hasWebDeclaration_ = false;
    std::unique_ptr<NativeMotion> nativeFrame_;
    struct NativeEventState;
    std::unique_ptr<NativeEventState> nativeEvents_;
    Clock::duration nativeFrameInterval_{};
    Time nativeFrameLast_{};
    Time nativeFrameWake_{};
    Json nativeFrameFailure_;
    // Borrowed runtimes are destroyed after their shared coordinator.
    std::unique_ptr<MixedBehaviorState> mixedBehavior_;
    struct PendingBehaviorAction { OccurrenceStamp origin; std::string name; Json args; };
    mutable std::mutex behaviorMutex_; // Queue and occurrence state; never held across engine/UI callbacks.
    std::map<std::string, OccurrenceState, std::less<>> occurrences_;
    std::uint64_t occurrenceGeneration_ = 0;
    bool occurrencesChanged_ = false;
    bool occurrencesClosed_ = false;
    // Match the bounded execution cache, including just-completed UI work.
    std::map<actions::ExecutionId, ExecutionOccurrences> executionOccurrences_;
    std::deque<PendingBehaviorAction> behaviorActions_;
    bool behaviorActionsReady_ = false; // Protected by behaviorMutex_.
    std::map<std::string, std::vector<std::string>, std::less<>> behaviorActionGrants_;
    std::map<std::string, std::vector<std::string>, std::less<>> nativeFrameActionGrants_;
    std::map<std::string, std::vector<std::string>, std::less<>> behaviorEventTargets_;
    bool behaviorBatchPending_ = false; // Serving thread only.
    bool runStopping_ = false; // Serving thread only.
    struct PresentationResult {
        actions::CompletionToken token;
        actions::Tick tick;
        actions::ExecutionId execution;
        PlaybackEnd end;
    };
    struct PresentationTicket {
        actions::CompletionToken token;
        actions::ExecutionId execution;
        std::optional<actions::Tick> deadline;
        bool submitted = false;
    };
    std::mutex presentationMutex_;
    std::map<std::uint64_t, PresentationTicket> presentationTickets_;
    std::vector<PresentationResult> presentationResults_;
    StopSignal presentationWake_{true}; // Shared owner-work wake interrupts transport I/O.
    actions::ActionEngine engine_; // Invocations are destroyed before their Host dependencies.
};

// The transport borrows each buffer until the pending operation completes.
struct IoResult { std::size_t count = 0; bool closed = false; };
class Stream {
public:
    virtual ~Stream() = default;
    virtual IoResult read(char* bytes, std::size_t size) = 0;
    virtual IoResult write(const char* bytes, std::size_t size) = 0;
};

inline constexpr std::size_t maxClients = 16;
class Session {
public:
    enum class Step { pending, again, closed, stop };
    Session(Host& host, Time now) : host_(host), inputDeadline_(now + ioTimeout) {}
    ~Session() { host_.detach(connection_); }
    Step step(Stream&, Time);
    std::optional<Time> nextWake() const;
    bool writing() const { return !output_.empty(); }
    bool stopping() const { return stop_; }
    void beginShutdown() { shutdown_ = true; }
private:
    void send(Json value, Time now);
    Host& host_;
    Host::Connection connection_;
    std::array<char, 4096> readBuffer_{};
    std::string input_, output_;
    std::size_t outputOffset_ = 0;
    Time inputDeadline_, outputDeadline_{};
    bool stop_ = false, close_ = false, shutdown_ = false;
};
// Serve once on a single owner thread. For desktop, start only after the
// reported surfaces are live; keep the host alive until serve has returned.
int serve(Host& host, const std::filesystem::path& endpoint);
bool isUuid(std::string_view text);
Json capabilities();
}
