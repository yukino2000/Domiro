#ifndef DOMIRO_RUNTIME_ACTIONS_ACTION_ENGINE_HPP
#define DOMIRO_RUNTIME_ACTIONS_ACTION_ENGINE_HPP

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace domiro::actions {

using Tick = std::uint64_t;
// Nonzero and never reused within one engine. Expose alongside the host Run ID.
enum class ExecutionId : std::uint64_t {};
enum class Lane { foreground, background };
enum class State { accepted, running, succeeded, cancelled, failed };
enum class Cancellation { requested, preempted, interrupted, shutdown };
enum class ChannelPolicy { foreground_priority, latest };

struct Channel {
    std::string target;  // Stable instance or viewport identity, not a display name.
    std::string name;

    friend bool operator<(const Channel& left, const Channel& right) noexcept;
    friend bool operator==(const Channel& left, const Channel& right) noexcept;
};

struct PrimitiveKey {
    std::string name;
    std::uint32_t version;
    friend bool operator<(const PrimitiveKey& a, const PrimitiveKey& b) noexcept;
};

using PrimitiveValue = std::variant<bool, std::int64_t, double, std::string>;
using PrimitiveArgs = std::vector<PrimitiveValue>;
enum class PrimitiveType { boolean, integer, real, text }; // PrimitiveValue in declaration order.

class CompletionToken {
    friend class ActionEngine;
    CompletionToken(std::uint64_t engine, std::uint64_t invocation)
        : engine_(engine), invocation_(invocation) {}
    std::uint64_t engine_;
    std::uint64_t invocation_;
};

struct PrimitiveContext {
    ExecutionId execution;
    Tick tick;
    CompletionToken token; // Copy this to identify asynchronous work; do not retain the context.
    const std::vector<Channel>& channels; // Borrowed; only these channels are held by this execution.
};

struct PrimitiveSucceeded {};
struct PrimitiveFailed { std::uint32_t code; };
struct PrimitiveAfter { Tick ticks; }; // Positive; call step after this delay.
struct PrimitiveAwait {};            // Await external completion or interruption/timeout.
using PrimitiveResult = std::variant<PrimitiveSucceeded, PrimitiveFailed, PrimitiveAfter, PrimitiveAwait>;
using PrimitiveCompletion = std::variant<PrimitiveSucceeded, PrimitiveFailed>;

enum class PrimitiveEnd { succeeded, failed, timed_out, cancelled, preempted, sibling_failed, shutdown };

// Engine owns one instance per entered invoke node. Providers must not reenter the engine
// from a callback and must keep native code/dependencies alive until engine shutdown.
// Interruptions call cancel, then terminal; other outcomes only call terminal. Both run
// before channel release and instance destruction. Factory failure has no instance to notify.
class PrimitiveInvocation {
public:
    virtual ~PrimitiveInvocation() = default;
    virtual PrimitiveResult start(const PrimitiveContext&) = 0;
    virtual PrimitiveResult step(const PrimitiveContext&) = 0;
    virtual void cancel(PrimitiveEnd reason, Tick tick) noexcept = 0;
    virtual void terminal(PrimitiveEnd outcome, Tick tick) noexcept = 0;
};

struct PrimitiveRegistration {
    std::vector<PrimitiveType> arguments; // Exact positional schema.
    // Own per-invocation state; args are borrowed only for the call. No engine reentry.
    std::function<std::unique_ptr<PrimitiveInvocation>(const PrimitiveArgs&)> create;
};

enum class PrimitiveFailureReason { reported, callback_error, invalid_result, timed_out, capacity, clock };
struct PrimitiveFailure {
    PrimitiveKey operation;
    PrimitiveFailureReason reason;
    std::uint32_t code; // Provider-supplied for reported; otherwise zero.
};

struct PrimitiveCall {
    PrimitiveKey operation;
    PrimitiveArgs arguments;
    std::optional<Tick> timeout; // If present, positive and measured from invocation start.
};

class Action {
public:
    static Action sequence(std::vector<Action> children);
    static Action parallel(std::vector<Action> children);
    static Action wait(Tick ticks);
    static Action emit(std::string marker);
    static Action invoke(PrimitiveKey operation, PrimitiveArgs arguments, std::optional<Tick> timeout);

private:
    friend class ActionEngine;
    enum class Kind { sequence, parallel, wait, emit, invoke };
    explicit Action(Kind kind) : kind_(kind) {}

    Kind kind_;
    std::vector<Action> children_;
    std::string marker_;
    std::shared_ptr<const PrimitiveCall> call_;
    std::uint64_t invocation_ = 0;
    Tick wait_ = 0; // Duration before entry; absolute deadline afterwards (0 if beyond the clock).
    std::size_t next_child_ = 0;
    bool entered_ = false;
    bool complete_ = false;
};

struct Plan {
    Action root;
    std::vector<Channel> channels;
    Lane lane = Lane::foreground;
};

struct ExecutionStatus {
    State state;
    Lane lane;
    Tick accepted_at;
    std::optional<Tick> started_at;
    std::optional<Tick> finished_at;
    std::optional<Cancellation> cancellation;
    std::optional<PrimitiveFailure> failure = std::nullopt;
};

struct MarkerEvent {
    ExecutionId execution;
    Tick tick;
    std::string name;
};

struct TerminalEvent {
    ExecutionId execution;
    Tick tick;
    State state; // succeeded, cancelled, or failed
    std::optional<Cancellation> cancellation;
    std::optional<PrimitiveFailure> failure = std::nullopt;
};

using Event = std::variant<MarkerEvent, TerminalEvent>;

enum class StartError {
    invalid_lane,
    empty_composite,
    empty_marker,
    depth_limit,
    invalid_channel,
    duplicate_channel,
    channel_busy,
    id_exhausted,
    tick_exhausted,
    unknown_primitive,
    invalid_primitive,
    primitive_limit,
    reentrant,
};

struct ChannelConflict {
    Channel channel;
    ExecutionId owner;
};

struct Rejection {
    StartError reason;
    std::optional<ChannelConflict> conflict; // Set only for channel_busy.
};

using StartResult = std::variant<ExecutionId, Rejection>;

// Single-threaded; the host owns the clock and decides when to drain events.
class ActionEngine {
public:
    static constexpr std::size_t max_action_depth = 128; // Root depth is 1.
    static constexpr std::size_t max_primitive_registrations = 64;
    static constexpr std::size_t max_primitive_arguments = 16;
    static constexpr std::size_t max_primitive_text_bytes = 256;
    static constexpr std::size_t max_primitive_nodes = 128;
    static constexpr std::size_t max_live_primitives = 1024;
    static constexpr Tick max_primitive_timeout = 3'600'000;

    ActionEngine();
    ~ActionEngine();
    ActionEngine(const ActionEngine&) = delete;
    ActionEngine& operator=(const ActionEngine&) = delete;

    // Trusted native owner only. Registration is immutable and keyed by name + version.
    // Returns false for duplicate/invalid/capacity; never replaces an existing version.
    bool register_primitive(PrimitiveKey operation, PrimitiveRegistration registration);
    // Marshal asynchronous results onto the owner thread. Accept once for an awaiting token
    // in this engine; applies at now()+1 before timeout at that tick, with no inline callback.
    bool complete(CompletionToken token, PrimitiveCompletion outcome);

    // Validate first, then reserve all requested channels and return an accepted ID.
    // Foreground may preempt background; other overlaps reject without side effects.
    // Preemption cancels the whole old execution; background is not restarted here.
    StartResult start(Plan plan, ChannelPolicy policy = ChannelPolicy::foreground_priority);
    bool cancel(ExecutionId id, Cancellation reason = Cancellation::requested);

    // Enter tick now()+1. Executions run in ID order, branches in declaration order.
    // A wait entered at tick T completes at T+n; wait(0) is immediate.
    void advance();
    // Equivalent to advancing repeatedly without host calls in between; skips quiescent ticks.
    void advance_by(Tick ticks);
    // Absolute tick of the next processing step, not necessarily a terminal event.
    std::optional<Tick> next_wake() const noexcept;
    Tick now() const noexcept { return tick_; }

    std::optional<ExecutionStatus> status(ExecutionId id) const;
    std::optional<ExecutionId> channel_owner(const Channel& channel) const;
    std::vector<ExecutionId> active_foreground() const; // Accepted and running foreground IDs.
    std::vector<Event> drain_events();
    bool forget(ExecutionId id); // Drop a terminal snapshot; does not retract events.

private:
    struct ActivePlan {
        Plan plan;
        std::optional<Tick> wake;
    };
    using Active = std::map<ExecutionId, ActivePlan>;

    struct RunningPrimitive {
        ExecutionId execution;
        std::unique_ptr<PrimitiveInvocation> instance;
        std::optional<Tick> deadline;
        std::optional<Tick> step_at;
        bool awaiting = false;
        std::optional<PrimitiveCompletion> completion;
        Tick completion_at = 0;
    };
    using Running = std::map<std::uint64_t, RunningPrimitive>;
    struct StepContext {
        ExecutionId id;
        const std::vector<Channel>& channels;
        std::optional<Tick>& wake;
        std::optional<PrimitiveFailure> failure;
    };

    std::optional<StartError> validate(const Action& action, std::size_t depth, std::size_t& primitives) const;
    bool step(Action& action, StepContext& context);
    bool step_primitive(Action& action, StepContext& context);
    void close_primitive(Running::iterator invocation, PrimitiveEnd end) noexcept;
    void abort_primitives(Action& action, PrimitiveEnd end) noexcept;
    Active::iterator finish(Active::iterator active, State state,
                            std::optional<Cancellation> cancellation,
                            std::optional<PrimitiveFailure> failure = std::nullopt);

    Tick tick_ = 0;
    std::uint64_t last_id_ = 0;
    const std::uint64_t engine_id_;
    std::uint64_t last_invocation_ = 0;
    bool in_callback_ = false;
    std::map<PrimitiveKey, PrimitiveRegistration> registry_;
    Running primitives_;
    Active active_;
    std::map<ExecutionId, ExecutionStatus> statuses_;
    std::map<Channel, ExecutionId> owners_;
    std::vector<Event> events_;
};

} // namespace domiro::actions

#endif
