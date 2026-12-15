#include "action_engine.hpp"

#include <cstdlib>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <tuple>
#include <utility>

namespace {
using namespace domiro::actions;

#define CHECK(...)                                                              \
    do {                                                                        \
        if (!(__VA_ARGS__)) {                                                   \
            std::cerr << __FILE__ << ':' << __LINE__ << ": " << #__VA_ARGS__     \
                      << '\n';                                                  \
            std::exit(EXIT_FAILURE);                                            \
        }                                                                       \
    } while (false)

ExecutionId accepted(const StartResult& result) {
    const auto* id = std::get_if<ExecutionId>(&result);
    CHECK(id && *id != ExecutionId{});
    return *id;
}

ExecutionStatus status(const ActionEngine& engine, ExecutionId id, State state) {
    const auto result = engine.status(id);
    CHECK(result && result->state == state);
    return *result;
}

void marker(const Event& event, ExecutionId id, Tick tick, const char* name) {
    const auto* result = std::get_if<MarkerEvent>(&event);
    CHECK(result && result->execution == id && result->tick == tick && result->name == name);
}

void terminal(const Event& event, ExecutionId id, Tick tick, State state,
              std::optional<Cancellation> reason = std::nullopt) {
    const auto* result = std::get_if<TerminalEvent>(&event);
    CHECK(result && result->execution == id && result->tick == tick &&
          result->state == state && result->cancellation == reason);
}

void reject(const StartResult& result, StartError error) {
    const auto* rejection = std::get_if<Rejection>(&result);
    CHECK(rejection && rejection->reason == error && !rejection->conflict);
}

void conflict(const StartResult& result, const Channel& channel, ExecutionId owner) {
    const auto* rejection = std::get_if<Rejection>(&result);
    CHECK(rejection && rejection->reason == StartError::channel_busy && rejection->conflict);
    CHECK(rejection->conflict->channel == channel && rejection->conflict->owner == owner);
}

void mixed_executions() {
    ActionEngine engine;
    const Channel first_channel{"pet-A", "body"};
    const Channel second_channel{"pet-B", "body"};
    const auto first = accepted(engine.start({
        Action::sequence({
            Action::emit("begin"),
            Action::parallel({
                Action::sequence({Action::wait(2), Action::emit("release")}),
                Action::sequence({Action::emit("parallel"), Action::wait(1),
                                  Action::emit("early"), Action::wait(1), Action::emit("tie")}),
            }),
            Action::wait(0),
            Action::emit("end"),
        }),
        {first_channel},
    }));
    const auto second = accepted(engine.start({
        Action::sequence({Action::wait(2), Action::emit("release")}), {second_channel},
    }));
    CHECK(engine.active_foreground() == std::vector<ExecutionId>{first, second});
    CHECK(engine.channel_owner(first_channel) == first);
    CHECK(!status(engine, first, State::accepted).started_at && engine.drain_events().empty());
    CHECK(!engine.forget(first));
    conflict(engine.start({Action::wait(0), {first_channel}}), first_channel, first);

    engine.advance();
    auto events = engine.drain_events();
    CHECK(events.size() == 2);
    marker(events[0], first, 1, "begin");
    marker(events[1], first, 1, "parallel");
    CHECK(status(engine, second, State::running).started_at == 1);

    engine.advance();
    CHECK(engine.cancel(second));
    const auto cancelled = status(engine, second, State::cancelled);
    CHECK(cancelled.accepted_at == 0 && cancelled.started_at == 1 && cancelled.finished_at == 2);
    CHECK(cancelled.cancellation == Cancellation::requested);
    CHECK(!engine.channel_owner(second_channel) && engine.channel_owner(first_channel) == first);
    const auto replacement = accepted(engine.start({Action::emit("release"), {second_channel}}));
    CHECK(first < second && second < replacement);
    CHECK(!engine.cancel(second) && engine.channel_owner(second_channel) == replacement);
    events = engine.drain_events();
    CHECK(events.size() == 2);
    marker(events[0], first, 2, "early");
    terminal(events[1], second, 2, State::cancelled, Cancellation::requested);

    engine.advance();
    events = engine.drain_events();
    CHECK(events.size() == 6);
    marker(events[0], first, 3, "release");
    marker(events[1], first, 3, "tie");
    marker(events[2], first, 3, "end");
    terminal(events[3], first, 3, State::succeeded);
    marker(events[4], replacement, 3, "release");
    terminal(events[5], replacement, 3, State::succeeded);
    const auto complete = status(engine, first, State::succeeded);
    CHECK(complete.accepted_at == 0 && complete.started_at == 1 && complete.finished_at == 3);
    CHECK(!complete.cancellation && status(engine, replacement, State::succeeded).accepted_at == 2);
    CHECK(engine.active_foreground().empty() && !engine.channel_owner(first_channel));
    CHECK(!engine.channel_owner(second_channel) && !engine.cancel(first));
    CHECK(engine.forget(second) && !engine.status(second) && !engine.forget(second));
    const auto next = accepted(engine.start({Action::wait(0), {second_channel}}));
    CHECK(next > replacement);
    engine.advance();
    events = engine.drain_events();
    CHECK(events.size() == 1);
    terminal(events[0], next, 4, State::succeeded);
}

void background_arbitration() {
    ActionEngine engine;
    const Channel body{"a-pet", "body"};
    const Channel idle_camera{"view", "camera"};
    const Channel occupied{"z-pet", "body"};
    const auto idle = accepted(engine.start({
        Action::sequence({Action::emit("idle"), Action::wait(std::numeric_limits<Tick>::max()),
                          Action::emit("no longer idle")}),
        {body, idle_camera}, Lane::background,
    }));
    CHECK(engine.active_foreground().empty());
    CHECK(status(engine, idle, State::accepted).lane == Lane::background);
    conflict(engine.start({Action::wait(1), {body}, Lane::background}), body, idle);
    const auto held = accepted(engine.start({Action::wait(4), {occupied}}));

    engine.advance();
    CHECK(status(engine, idle, State::running).started_at == 1);
    CHECK(engine.active_foreground() == std::vector<ExecutionId>{held});
    conflict(engine.start({Action::wait(1), {occupied, body}}), occupied, held);
    CHECK(engine.channel_owner(body) == idle && engine.channel_owner(idle_camera) == idle);
    const auto take = accepted(engine.start({Action::wait(1), {body}}));
    CHECK(engine.active_foreground() == std::vector<ExecutionId>{held, take});
    CHECK(engine.channel_owner(body) == take && !engine.channel_owner(idle_camera));
    CHECK(status(engine, idle, State::cancelled).cancellation == Cancellation::preempted);
    CHECK(!engine.cancel(idle) && engine.channel_owner(body) == take);
    conflict(engine.start({Action::wait(1), {body}, Lane::background}), body, take);
    auto events = engine.drain_events();
    CHECK(events.size() == 2);
    marker(events[0], idle, 1, "idle");
    terminal(events[1], idle, 1, State::cancelled, Cancellation::preempted);

    engine.advance();
    CHECK(status(engine, take, State::running).started_at == 2);
    engine.advance();
    CHECK(status(engine, take, State::succeeded).finished_at == 3);
    CHECK(!engine.channel_owner(body) && engine.channel_owner(occupied) == held);
    events = engine.drain_events();
    CHECK(events.size() == 1);
    terminal(events[0], take, 3, State::succeeded);
}

void validation_and_cancel_before_start() {
    ActionEngine engine;
    const Channel channel{"pet", "body"};
    reject(engine.start({Action::sequence({}), {channel}}), StartError::empty_composite);
    reject(engine.start({Action::parallel({Action::emit("x"), Action::parallel({})}), {}}),
           StartError::empty_composite);
    reject(engine.start({Action::emit(""), {channel}}), StartError::empty_marker);
    reject(engine.start({Action::wait(0), {{"", "body"}}}), StartError::invalid_channel);
    reject(engine.start({Action::wait(0), {{"pet", ""}}}), StartError::invalid_channel);
    reject(engine.start({Action::wait(0), {channel, {"pet", "face"}, channel}}),
           StartError::duplicate_channel);
    reject(engine.start({Action::wait(0), {}, static_cast<Lane>(42)}), StartError::invalid_lane);

    auto deep = Action::wait(0);
    for (std::size_t depth = 1; depth <= ActionEngine::max_action_depth; ++depth) {
        std::vector<Action> child;
        child.push_back(std::move(deep));
        deep = Action::sequence(std::move(child));
    }
    reject(engine.start({std::move(deep), {channel}}), StartError::depth_limit);
    CHECK(!engine.channel_owner(channel) && engine.drain_events().empty());

    const auto id = accepted(engine.start({Action::emit("skipped"), {channel}}));
    CHECK(engine.cancel(id) && !engine.cancel(id));
    const auto cancelled = status(engine, id, State::cancelled);
    CHECK(!cancelled.started_at && cancelled.finished_at == 0);
    CHECK(!engine.channel_owner(channel) && engine.active_foreground().empty());
    CHECK(engine.forget(id) && !engine.status(id));
    engine.advance();
    const auto events = engine.drain_events();
    CHECK(events.size() == 1);
    terminal(events[0], id, 0, State::cancelled, Cancellation::requested);
    CHECK(!engine.status(ExecutionId{}));
}

void fast_forward() {
    ActionEngine engine;
    constexpr Tick start = 101;
    constexpr Tick wait = 3'600'000;
    engine.advance_by(start - 1);
    CHECK(!engine.next_wake());
    const auto first = accepted(engine.start({
        Action::sequence({
            Action::parallel({
                Action::sequence({Action::wait(3), Action::emit("early")}),
                Action::sequence({Action::wait(wait), Action::emit("release")}),
            }),
            Action::emit("joined"),
        }),
        {},
    }));
    const auto second = accepted(engine.start({
        Action::sequence({Action::wait(wait), Action::emit("release")}), {},
    }));
    engine.advance_by(0);
    CHECK(engine.next_wake() == start && !status(engine, first, State::accepted).started_at);
    engine.advance_by(1);
    CHECK(engine.next_wake() == start + 3 && status(engine, first, State::running).started_at == start);
    engine.advance_by(2);
    CHECK(engine.now() == start + 2 && engine.drain_events().empty());
    engine.advance_by(wait + 5);
    CHECK(engine.now() == start + wait + 7 && !engine.next_wake());
    const auto events = engine.drain_events();
    CHECK(events.size() == 6);
    marker(events[0], first, start + 3, "early");
    marker(events[1], first, start + wait, "release");
    marker(events[2], first, start + wait, "joined");
    terminal(events[3], first, start + wait, State::succeeded);
    marker(events[4], second, start + wait, "release");
    terminal(events[5], second, start + wait, State::succeeded);
    CHECK(status(engine, second, State::succeeded).finished_at == start + wait);
}

void clock_boundary() {
    ActionEngine engine;
    constexpr Tick last = std::numeric_limits<Tick>::max();
    engine.advance_by(last - 2);
    const auto end = accepted(engine.start({Action::wait(1), {}}));
    const auto beyond = accepted(engine.start({Action::wait(2), {}}));
    engine.advance();
    CHECK(engine.next_wake() == last);
    engine.advance();
    CHECK(engine.now() == last && !engine.next_wake());
    CHECK(status(engine, end, State::succeeded).finished_at == last);
    CHECK(status(engine, beyond, State::running).started_at == last - 1);
    reject(engine.start({Action::wait(0), {}}), StartError::tick_exhausted);
    bool overflow = false;
    try {
        engine.advance();
    } catch (const std::overflow_error&) {
        overflow = true;
    }
    CHECK(overflow && engine.now() == last && engine.cancel(beyond));
    const auto events = engine.drain_events();
    CHECK(events.size() == 2);
    terminal(events[0], end, last, State::succeeded);
    terminal(events[1], beyond, last, State::cancelled, Cancellation::requested);
}

const PrimitiveKey native_op{"fixture.native", 1};
enum class Mode { await, delayed, fails, throws, invalid_delay };
struct Trace {
    std::optional<CompletionToken> token;
    ExecutionId execution{};
    std::vector<Tick> start_ticks;
    std::vector<Tick> step_ticks;
    std::vector<std::pair<PrimitiveEnd, Tick>> cancel;
    std::vector<std::pair<PrimitiveEnd, Tick>> end;
    unsigned destroyed = 0;
    std::optional<Channel> held;
};

class FixtureInvocation final : public PrimitiveInvocation {
public:
    FixtureInvocation(Mode mode, Trace& trace) : mode_(mode), trace_(trace) {}
    ~FixtureInvocation() override { ++trace_.destroyed; }

    PrimitiveResult start(const PrimitiveContext& context) override {
        trace_.start_ticks.push_back(context.tick);
        trace_.execution = context.execution;
        trace_.token = context.token;
        if (!context.channels.empty()) trace_.held = context.channels.front();
        if (mode_ == Mode::throws) throw std::runtime_error("native callback error");
        if (mode_ == Mode::fails) return PrimitiveFailed{17};
        if (mode_ == Mode::invalid_delay) return PrimitiveAfter{0};
        if (mode_ == Mode::delayed) return PrimitiveAfter{3};
        return PrimitiveAwait{};
    }
    PrimitiveResult step(const PrimitiveContext& context) override {
        trace_.step_ticks.push_back(context.tick);
        return PrimitiveSucceeded{};
    }
    void cancel(PrimitiveEnd reason, Tick tick) noexcept override { trace_.cancel.emplace_back(reason, tick); }
    void terminal(PrimitiveEnd end, Tick tick) noexcept override { trace_.end.emplace_back(end, tick); }

private:
    Mode mode_;
    Trace& trace_;
};

PrimitiveRegistration registry(std::vector<Trace>& trace, Mode default_mode = Mode::await) {
    return {{PrimitiveType::integer}, [&trace, default_mode](const PrimitiveArgs& args) {
        const auto index = static_cast<std::size_t>(std::get<std::int64_t>(args[0]));
        const auto mode = default_mode == Mode::await && index == 1 ? Mode::delayed : default_mode;
        return std::make_unique<FixtureInvocation>(mode, trace.at(index));
    }};
}

Action call(std::int64_t fixture, Tick timeout = 15) {
    return Action::invoke(native_op, {fixture}, timeout);
}

void primitive_completion_and_join() {
    std::vector<Trace> trace(3);
    std::vector<Trace> foreign_trace(1);
    ActionEngine engine, foreign;
    CHECK(engine.register_primitive(native_op, registry(trace)));
    CHECK(!engine.register_primitive(native_op, registry(trace)));
    CHECK(foreign.register_primitive(native_op, registry(foreign_trace)));
    CHECK(!engine.register_primitive({"", 1}, registry(trace)));
    CHECK(!engine.register_primitive({"bad.version", 0}, registry(trace)));
    reject(engine.start({Action::invoke({native_op.name, 2}, {std::int64_t{0}}, 3), {}}), StartError::unknown_primitive);
    reject(engine.start({Action::invoke(native_op, {true}, 3), {}}), StartError::invalid_primitive);
    reject(engine.start({call(0, 0), {}}), StartError::invalid_primitive);
    reject(engine.start({Action::parallel(std::vector<Action>(ActionEngine::max_primitive_nodes + 1, call(0))), {}}),
           StartError::primitive_limit);

    const Channel camera{"main", "camera"};
    const auto idle = accepted(engine.start({Action::wait(100), {{"pet", "body"}}, Lane::background}));
    const auto execution = accepted(engine.start({Action::sequence({
        Action::parallel({call(0), call(1), Action::sequence({Action::wait(2), Action::emit("branch")})}),
        Action::emit("joined"),
    }), {camera}}));
    accepted(foreign.start({call(0), {}}));
    foreign.advance();
    engine.advance_by(5);
    CHECK(engine.active_foreground() == std::vector<ExecutionId>{execution});
    CHECK(status(engine, idle, State::running).lane == Lane::background);
    CHECK(status(engine, execution, State::running).started_at == 1);
    auto events = engine.drain_events();
    CHECK(events.size() == 1);
    marker(events[0], execution, 3, "branch");
    CHECK(trace[0].start_ticks == std::vector<Tick>{1} && trace[0].step_ticks.empty());
    CHECK(trace[0].held == camera && trace[0].execution == execution);
    CHECK(trace[1].step_ticks == std::vector<Tick>{4} && trace[1].destroyed == 1);
    CHECK(trace[1].end == std::vector<std::pair<PrimitiveEnd, Tick>>{{PrimitiveEnd::succeeded, 4}});
    CHECK(!engine.complete(*trace[1].token, PrimitiveSucceeded{}));
    CHECK(!foreign.complete(*trace[0].token, PrimitiveSucceeded{}));
    CHECK(!engine.complete(*foreign_trace[0].token, PrimitiveSucceeded{}));
    CHECK(engine.complete(*trace[0].token, PrimitiveSucceeded{}));
    CHECK(!engine.complete(*trace[0].token, PrimitiveSucceeded{}) && engine.next_wake() == 6);
    CHECK(engine.drain_events().empty());
    engine.advance_by(30);
    CHECK(status(engine, execution, State::succeeded).finished_at == 6);
    CHECK(!engine.channel_owner(camera) && !engine.complete(*trace[0].token, PrimitiveSucceeded{}));
    CHECK(trace[0].cancel.empty() && trace[0].destroyed == 1);
    CHECK(trace[0].end == std::vector<std::pair<PrimitiveEnd, Tick>>{{PrimitiveEnd::succeeded, 6}});
    events = engine.drain_events();
    CHECK(events.size() == 2);
    marker(events[0], execution, 6, "joined");
    terminal(events[1], execution, 6, State::succeeded);
}

void primitive_timeout_and_cleanup() {
    std::vector<Trace> trace(7);
    const Channel channel{"main", "camera"};
    std::optional<CompletionToken> shutdown_token;
    {
        ActionEngine engine;
        CHECK(engine.register_primitive(native_op, registry(trace)));
        const auto timeouts = accepted(engine.start({Action::parallel({call(0, 4), call(2, 9)}), {channel}}));
        engine.advance_by(4);
        CHECK(engine.next_wake() == 5);
        engine.advance_by(5);
        const auto failed = status(engine, timeouts, State::failed);
        CHECK(failed.finished_at == 5 && failed.failure && failed.failure->operation.name == native_op.name);
        CHECK(failed.failure->reason == PrimitiveFailureReason::timed_out);
        CHECK(trace[0].cancel == std::vector<std::pair<PrimitiveEnd, Tick>>{{PrimitiveEnd::timed_out, 5}});
        CHECK(trace[0].end == trace[0].cancel && trace[0].destroyed == 1);
        CHECK(trace[2].cancel == std::vector<std::pair<PrimitiveEnd, Tick>>{{PrimitiveEnd::sibling_failed, 5}});
        CHECK(trace[2].end == trace[2].cancel && trace[2].destroyed == 1);
        CHECK(!engine.channel_owner(channel) && !engine.complete(*trace[0].token, PrimitiveSucceeded{}));
        const auto events = engine.drain_events();
        CHECK(events.size() == 1);
        terminal(events[0], timeouts, 5, State::failed);
        CHECK(std::get<TerminalEvent>(events[0]).failure->reason == PrimitiveFailureReason::timed_out);

        const auto preempted = accepted(engine.start({call(3), {channel}, Lane::background}));
        engine.advance();
        CHECK(engine.complete(*trace[3].token, PrimitiveSucceeded{}));
        const auto replacement = accepted(engine.start({call(4), {channel}}));
        CHECK(status(engine, preempted, State::cancelled).cancellation == Cancellation::preempted);
        CHECK(trace[3].cancel == std::vector<std::pair<PrimitiveEnd, Tick>>{{PrimitiveEnd::preempted, 10}});
        CHECK(trace[3].end == trace[3].cancel && !engine.complete(*trace[3].token, PrimitiveSucceeded{}));
        engine.advance();
        CHECK(engine.cancel(replacement) && !engine.cancel(replacement));
        CHECK(trace[4].cancel == std::vector<std::pair<PrimitiveEnd, Tick>>{{PrimitiveEnd::cancelled, 11}});
        CHECK(trace[4].end == trace[4].cancel && !engine.complete(*trace[4].token, PrimitiveSucceeded{}));
        const auto deadline = accepted(engine.start({call(5, 1), {channel}}));
        engine.advance();
        CHECK(engine.complete(*trace[5].token, PrimitiveFailed{88}));
        engine.advance();
        const auto outcome = status(engine, deadline, State::failed); // Queued completion wins at deadline.
        CHECK(outcome.failure && outcome.failure->reason == PrimitiveFailureReason::reported && outcome.failure->code == 88);
        CHECK(trace[5].cancel.empty() && trace[5].end.front().first == PrimitiveEnd::failed);
        accepted(engine.start({call(6), {channel}}));
        engine.advance();
        shutdown_token = trace[6].token;
    }
    CHECK(trace[6].cancel == std::vector<std::pair<PrimitiveEnd, Tick>>{{PrimitiveEnd::shutdown, 14}});
    CHECK(trace[6].end == trace[6].cancel && trace[6].destroyed == 1);
    ActionEngine replacement;
    CHECK(!replacement.complete(*shutdown_token, PrimitiveSucceeded{}));
}

void primitive_failure_modes() {
    for (const auto& [mode, expected, code] : {std::tuple{Mode::fails, PrimitiveFailureReason::reported, 17U},
             std::tuple{Mode::throws, PrimitiveFailureReason::callback_error, 0U},
             std::tuple{Mode::invalid_delay, PrimitiveFailureReason::invalid_result, 0U}}) {
        std::vector<Trace> trace(1);
        ActionEngine engine;
        CHECK(engine.register_primitive(native_op, registry(trace, mode)));
        const auto execution = accepted(engine.start({Action::sequence({call(0), Action::emit("skip")}), {}}));
        engine.advance_by(5);
        const auto failed = status(engine, execution, State::failed);
        CHECK(failed.failure && failed.failure->reason == expected && failed.failure->code == code);
        const auto events = engine.drain_events();
        CHECK(events.size() == 1);
        terminal(events.front(), execution, 1, State::failed);
        CHECK(trace[0].destroyed == 1 && trace[0].end.front().first == PrimitiveEnd::failed);
    }
}
} // namespace

int main() {
    mixed_executions();
    background_arbitration();
    validation_and_cancel_before_start();
    fast_forward();
    clock_boundary();
    primitive_completion_and_join();
    primitive_timeout_and_cleanup();
    primitive_failure_modes();
    std::cout << "action engine: 8 scenarios passed\n";
}
