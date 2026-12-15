#include "action_engine.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <set>
#include <stdexcept>
#include <tuple>
#include <utility>

namespace domiro::actions {
namespace {
std::uint64_t allocate_engine_id() {
    static std::atomic<std::uint64_t> last{0};
    auto current = last.load(std::memory_order_relaxed);
    do {
        if (current == std::numeric_limits<std::uint64_t>::max()) {
            throw std::overflow_error("action engine identities exhausted");
        }
    } while (!last.compare_exchange_weak(current, current + 1, std::memory_order_relaxed));
    return current + 1;
}

struct CallbackScope {
    explicit CallbackScope(bool& flag) : flag_(flag) { flag_ = true; }
    ~CallbackScope() { flag_ = false; }
    bool& flag_;
};

void schedule(std::optional<Tick>& wake, Tick next) {
    if (!wake || next < *wake) wake = next;
}

bool valid_key(const PrimitiveKey& key) {
    return key.version != 0 && !key.name.empty() && key.name.size() <= 64 &&
           std::all_of(key.name.begin(), key.name.end(), [](char c) {
               return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                      (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '-';
           });
}
} // namespace

ActionEngine::ActionEngine() : engine_id_(allocate_engine_id()) {}

ActionEngine::~ActionEngine() {
    for (auto& entry : active_) abort_primitives(entry.second.plan.root, PrimitiveEnd::shutdown);
}

bool operator<(const PrimitiveKey& a, const PrimitiveKey& b) noexcept {
    return std::tie(a.name, a.version) < std::tie(b.name, b.version);
}

bool ActionEngine::register_primitive(PrimitiveKey operation, PrimitiveRegistration registration) {
    if (in_callback_ || !valid_key(operation) || !registration.create ||
        registration.arguments.size() > max_primitive_arguments ||
        registry_.size() >= max_primitive_registrations) {
        return false;
    }
    for (const auto type : registration.arguments) {
        if (type < PrimitiveType::boolean || type > PrimitiveType::text) return false;
    }
    return registry_.emplace(std::move(operation), std::move(registration)).second;
}

bool ActionEngine::complete(CompletionToken token, PrimitiveCompletion outcome) {
    if (in_callback_ || token.engine_ != engine_id_ || outcome.valueless_by_exception() ||
        tick_ == std::numeric_limits<Tick>::max()) return false;
    const auto found = primitives_.find(token.invocation_);
    if (found == primitives_.end()) return false;
    auto& invocation = found->second;
    if (!invocation.awaiting || invocation.completion ||
        (invocation.deadline && tick_ >= *invocation.deadline)) return false;
    invocation.completion = std::move(outcome);
    invocation.completion_at = tick_ + 1;
    schedule(active_.find(invocation.execution)->second.wake, invocation.completion_at);
    return true;
}

bool operator<(const Channel& left, const Channel& right) noexcept {
    return std::tie(left.target, left.name) < std::tie(right.target, right.name);
}

bool operator==(const Channel& left, const Channel& right) noexcept {
    return left.target == right.target && left.name == right.name;
}

Action Action::sequence(std::vector<Action> children) {
    Action action(Kind::sequence);
    action.children_ = std::move(children);
    return action;
}

Action Action::parallel(std::vector<Action> children) {
    Action action(Kind::parallel);
    action.children_ = std::move(children);
    return action;
}

Action Action::wait(Tick ticks) {
    Action action(Kind::wait);
    action.wait_ = ticks;
    return action;
}

Action Action::emit(std::string marker) {
    Action action(Kind::emit);
    action.marker_ = std::move(marker);
    return action;
}

Action Action::invoke(PrimitiveKey operation, PrimitiveArgs arguments, std::optional<Tick> timeout) {
    Action action(Kind::invoke);
    action.call_ = std::make_shared<PrimitiveCall>(PrimitiveCall{std::move(operation), std::move(arguments), timeout});
    return action;
}

std::optional<StartError> ActionEngine::validate(const Action& action, std::size_t depth,
                                                 std::size_t& primitives) const {
    if (depth > max_action_depth) {
        return StartError::depth_limit;
    }
    switch (action.kind_) {
    case Action::Kind::sequence:
    case Action::Kind::parallel:
        if (action.children_.empty()) {
            return StartError::empty_composite;
        }
        for (const auto& child : action.children_) {
            if (const auto error = validate(child, depth + 1, primitives)) {
                return error;
            }
        }
        break;
    case Action::Kind::emit:
        if (action.marker_.empty()) {
            return StartError::empty_marker;
        }
        break;
    case Action::Kind::wait:
        break;
    case Action::Kind::invoke: {
        if (++primitives > max_primitive_nodes) return StartError::primitive_limit;
        if (!action.call_) return StartError::invalid_primitive;
        const auto& call = *action.call_;
        if (!valid_key(call.operation) || (call.timeout && (!*call.timeout || *call.timeout > max_primitive_timeout))) {
            return StartError::invalid_primitive;
        }
        const auto reg = registry_.find(call.operation);
        if (reg == registry_.end()) return StartError::unknown_primitive;
        const auto& schema = reg->second.arguments;
        if (call.arguments.size() != schema.size()) return StartError::invalid_primitive;
        for (std::size_t i = 0; i < schema.size(); ++i) {
            const auto& arg = call.arguments[i];
            if (arg.index() != static_cast<std::size_t>(schema[i])) return StartError::invalid_primitive;
            if (const auto* text = std::get_if<std::string>(&arg); text && text->size() > max_primitive_text_bytes) {
                return StartError::invalid_primitive;
            }
            if (const auto* real = std::get_if<double>(&arg); real && !std::isfinite(*real)) {
                return StartError::invalid_primitive;
            }
        }
        break;
    }
    }
    return std::nullopt;
}

StartResult ActionEngine::start(Plan plan, ChannelPolicy policy) {
    if (in_callback_) return Rejection{StartError::reentrant, std::nullopt};
    if (plan.lane != Lane::foreground && plan.lane != Lane::background) {
        return Rejection{StartError::invalid_lane, std::nullopt};
    }
    std::size_t primitives = 0;
    if (const auto error = validate(plan.root, 1, primitives)) {
        return Rejection{*error, std::nullopt};
    }
    for (const auto& channel : plan.channels) {
        if (channel.target.empty() || channel.name.empty()) {
            return Rejection{StartError::invalid_channel, std::nullopt};
        }
    }
    std::sort(plan.channels.begin(), plan.channels.end());
    if (std::adjacent_find(plan.channels.begin(), plan.channels.end()) != plan.channels.end()) {
        return Rejection{StartError::duplicate_channel, std::nullopt};
    }
    if (last_id_ == std::numeric_limits<std::uint64_t>::max()) {
        return Rejection{StartError::id_exhausted, std::nullopt};
    }
    if (tick_ == std::numeric_limits<Tick>::max()) {
        return Rejection{StartError::tick_exhausted, std::nullopt};
    }

    // Do not evict anyone until the complete channel set is known to be available.
    std::set<ExecutionId> preempt;
    for (const auto& channel : plan.channels) {
        const auto owner = owners_.find(channel);
        if (owner == owners_.end()) {
            continue;
        }
        const auto incumbent = active_.find(owner->second);
        if (policy == ChannelPolicy::foreground_priority &&
            (plan.lane != Lane::foreground || incumbent->second.plan.lane != Lane::background)) {
            return Rejection{StartError::channel_busy, ChannelConflict{channel, owner->second}};
        }
        preempt.insert(owner->second);
    }

    for (const auto id : preempt) {
        finish(active_.find(id), State::cancelled, policy == ChannelPolicy::latest ?
            Cancellation::interrupted : Cancellation::preempted);
    }
    const auto id = static_cast<ExecutionId>(++last_id_);
    statuses_.emplace(id, ExecutionStatus{State::accepted, plan.lane, tick_,
                                          std::nullopt, std::nullopt, std::nullopt});
    const auto active = active_.emplace(id, ActivePlan{std::move(plan), tick_ + 1}).first;
    for (const auto& channel : active->second.plan.channels) {
        owners_.emplace(channel, id);
    }
    return id;
}

bool ActionEngine::cancel(ExecutionId id, Cancellation reason) {
    if (in_callback_) return false;
    const auto active = active_.find(id);
    if (active == active_.end()) {
        return false;
    }
    finish(active, State::cancelled, reason);
    return true;
}

void ActionEngine::advance() {
    advance_by(1);
}

std::optional<Tick> ActionEngine::next_wake() const noexcept {
    std::optional<Tick> next;
    for (const auto& [id, execution] : active_) {
        if (execution.wake && (!next || *execution.wake < *next)) {
            next = execution.wake;
        }
    }
    return next;
}

void ActionEngine::advance_by(Tick ticks) {
    if (in_callback_) throw std::logic_error("action engine cannot advance from a primitive callback");
    if (ticks > std::numeric_limits<Tick>::max() - tick_) {
        throw std::overflow_error("action engine tick exhausted");
    }
    const auto target = tick_ + ticks;
    while (tick_ < target) {
        const auto next = next_wake();
        if (!next || *next > target) {
            break;
        }
        tick_ = *next;
        for (auto active = active_.begin(); active != active_.end();) {
            auto& execution = active->second;
            if (execution.wake != next) {
                ++active;
                continue;
            }
            auto& status = statuses_.find(active->first)->second;
            if (status.state == State::accepted) {
                status.state = State::running;
                status.started_at = tick_;
            }
            execution.wake.reset();
            StepContext context{active->first, execution.plan.channels, execution.wake, std::nullopt};
            const bool done = step(execution.plan.root, context);
            if (context.failure) {
                active = finish(active, State::failed, std::nullopt, std::move(context.failure));
            } else if (done) {
                active = finish(active, State::succeeded, std::nullopt);
            } else {
                ++active;
            }
        }
    }
    tick_ = target;
}

bool ActionEngine::step(Action& action, StepContext& context) {
    if (action.complete_) {
        return true;
    }
    switch (action.kind_) {
    case Action::Kind::sequence:
        while (action.next_child_ < action.children_.size()) {
            if (!step(action.children_[action.next_child_], context)) {
                return false;
            }
            ++action.next_child_;
        }
        break;
    case Action::Kind::parallel: {
        bool all_complete = true;
        for (auto& child : action.children_) {
            if (!step(child, context)) {
                if (context.failure) return false;
                all_complete = false;
            }
        }
        if (!all_complete) {
            return false;
        }
        break;
    }
    case Action::Kind::wait:
        if (!action.entered_) {
            action.entered_ = true;
            action.wait_ = action.wait_ > std::numeric_limits<Tick>::max() - tick_
                               ? 0
                               : tick_ + action.wait_;
        }
        if (action.wait_ == 0) {
            return false; // The deadline cannot be represented on this clock.
        }
        if (action.wait_ > tick_) {
            schedule(context.wake, action.wait_);
            return false;
        }
        break;
    case Action::Kind::emit:
        events_.emplace_back(MarkerEvent{context.id, tick_, std::move(action.marker_)});
        break;
    case Action::Kind::invoke:
        if (!step_primitive(action, context)) return false;
        break;
    }
    action.complete_ = true;
    return true;
}

bool ActionEngine::step_primitive(Action& action, StepContext& context) {
    const auto& call = *action.call_;
    auto running = primitives_.find(action.invocation_);
    auto fail = [&](PrimitiveFailureReason reason, PrimitiveEnd end, std::uint32_t code = 0) {
        if (running != primitives_.end()) close_primitive(running, end);
        action.invocation_ = 0;
        context.failure = PrimitiveFailure{call.operation, reason, code};
        return false;
    };
    auto settle = [&] {
        close_primitive(running, PrimitiveEnd::succeeded);
        action.invocation_ = 0;
        return true;
    };

    const bool entering = action.invocation_ == 0;
    if (entering) {
        if (primitives_.size() >= max_live_primitives ||
            last_invocation_ == std::numeric_limits<std::uint64_t>::max()) {
            return fail(PrimitiveFailureReason::capacity, PrimitiveEnd::failed);
        }
        if (call.timeout && *call.timeout > std::numeric_limits<Tick>::max() - tick_) {
            return fail(PrimitiveFailureReason::clock, PrimitiveEnd::failed);
        }
        const auto id = ++last_invocation_;
        const auto deadline = call.timeout ? std::optional<Tick>{tick_ + *call.timeout} : std::nullopt;
        running = primitives_.emplace(id, RunningPrimitive{context.id, nullptr, deadline,
                                      std::nullopt, false, std::nullopt, 0}).first;
        action.invocation_ = id;
    }
    auto& invocation = running->second;
    if (invocation.completion && invocation.completion_at <= tick_) {
        if (const auto* error = std::get_if<PrimitiveFailed>(&*invocation.completion)) {
            return fail(PrimitiveFailureReason::reported, PrimitiveEnd::failed, error->code);
        }
        return settle();
    }
    if (invocation.deadline && tick_ >= *invocation.deadline) {
        return fail(PrimitiveFailureReason::timed_out, PrimitiveEnd::timed_out);
    }

    if (entering || (invocation.step_at && *invocation.step_at <= tick_)) {
        PrimitiveResult result;
        try {
            CallbackScope callback(in_callback_);
            const PrimitiveContext input{context.id, tick_, CompletionToken(engine_id_, running->first),
                                         context.channels};
            if (entering) {
                invocation.instance = registry_.find(call.operation)->second.create(call.arguments);
                if (invocation.instance) result = invocation.instance->start(input);
            } else {
                result = invocation.instance->step(input);
            }
        } catch (...) {
            return fail(PrimitiveFailureReason::callback_error, PrimitiveEnd::failed);
        }
        if (!invocation.instance) return fail(PrimitiveFailureReason::callback_error, PrimitiveEnd::failed);
        invocation.step_at.reset();
        if (std::holds_alternative<PrimitiveSucceeded>(result)) return settle();
        if (const auto* error = std::get_if<PrimitiveFailed>(&result)) {
            return fail(PrimitiveFailureReason::reported, PrimitiveEnd::failed, error->code);
        }
        if (const auto* delay = std::get_if<PrimitiveAfter>(&result)) {
            if (delay->ticks == 0) return fail(PrimitiveFailureReason::invalid_result, PrimitiveEnd::failed);
            if (!invocation.deadline || delay->ticks < *invocation.deadline - tick_) {
                if (delay->ticks > std::numeric_limits<Tick>::max() - tick_)
                    return fail(PrimitiveFailureReason::clock, PrimitiveEnd::failed);
                invocation.step_at = tick_ + delay->ticks;
            }
        } else if (std::holds_alternative<PrimitiveAwait>(result)) {
            invocation.awaiting = true;
        } else {
            return fail(PrimitiveFailureReason::invalid_result, PrimitiveEnd::failed);
        }
    }
    if (invocation.deadline) schedule(context.wake, *invocation.deadline);
    if (invocation.step_at) schedule(context.wake, *invocation.step_at);
    if (invocation.completion) schedule(context.wake, invocation.completion_at);
    return false;
}

void ActionEngine::close_primitive(Running::iterator invocation, PrimitiveEnd end) noexcept {
    auto instance = std::move(invocation->second.instance);
    primitives_.erase(invocation); // Revoke the token before callbacks or resource destruction.
    if (!instance) return;
    CallbackScope callback(in_callback_);
    if (end != PrimitiveEnd::succeeded && end != PrimitiveEnd::failed) instance->cancel(end, tick_);
    instance->terminal(end, tick_);
    instance.reset();
}

void ActionEngine::abort_primitives(Action& action, PrimitiveEnd end) noexcept {
    if (action.complete_) return;
    if (action.invocation_ != 0) {
        const auto invocation = primitives_.find(action.invocation_);
        if (invocation != primitives_.end()) close_primitive(invocation, end);
        action.invocation_ = 0;
    }
    if (action.kind_ == Action::Kind::sequence) {
        // Only the current child can have started; later children own nothing.
        if (action.next_child_ < action.children_.size()) abort_primitives(action.children_[action.next_child_], end);
    } else if (action.kind_ == Action::Kind::parallel) {
        for (auto& child : action.children_) abort_primitives(child, end);
    }
}

ActionEngine::Active::iterator ActionEngine::finish(Active::iterator active, State state,
                                                    std::optional<Cancellation> cancellation,
                                                    std::optional<PrimitiveFailure> failure) {
    const auto id = active->first;
    if (state == State::failed) abort_primitives(active->second.plan.root, PrimitiveEnd::sibling_failed);
    if (state == State::cancelled) {
        abort_primitives(active->second.plan.root, cancellation == Cancellation::preempted ? PrimitiveEnd::preempted :
                         cancellation == Cancellation::shutdown ? PrimitiveEnd::shutdown : PrimitiveEnd::cancelled);
    }
    events_.emplace_back(TerminalEvent{id, tick_, state, cancellation, failure});
    auto& status = statuses_.find(id)->second;
    status.state = state;
    status.finished_at = tick_;
    status.cancellation = cancellation;
    status.failure = std::move(failure);
    for (const auto& channel : active->second.plan.channels) {
        const auto owner = owners_.find(channel);
        if (owner != owners_.end() && owner->second == id) {
            owners_.erase(owner);
        }
    }
    return active_.erase(active);
}

std::optional<ExecutionStatus> ActionEngine::status(ExecutionId id) const {
    const auto found = statuses_.find(id);
    if (found == statuses_.end()) {
        return std::nullopt;
    }
    return found->second;
}

std::optional<ExecutionId> ActionEngine::channel_owner(const Channel& channel) const {
    const auto found = owners_.find(channel);
    if (found == owners_.end()) {
        return std::nullopt;
    }
    return found->second;
}

std::vector<ExecutionId> ActionEngine::active_foreground() const {
    std::vector<ExecutionId> ids;
    for (const auto& entry : active_) {
        if (entry.second.plan.lane == Lane::foreground) {
            ids.push_back(entry.first);
        }
    }
    return ids;
}

std::vector<Event> ActionEngine::drain_events() {
    if (in_callback_) return {};
    return std::exchange(events_, {});
}

bool ActionEngine::forget(ExecutionId id) {
    if (in_callback_) return false;
    return active_.find(id) == active_.end() && statuses_.erase(id) != 0;
}

} // namespace domiro::actions
