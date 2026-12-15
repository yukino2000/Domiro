// Included by protocol.cpp; all session calls run on the Host serving thread.
Reply Host::request(std::string_view frame) {
    Connection connection;
    auto reply = request(frame, connection);
    detach(connection);
    return reply;
}

Reply Host::request(std::string_view frame, Connection& connection) {
    if (frame.size() > maxRequestBytes) return error(nullptr, "request_too_large", "request exceeds size limit");
    Json request;
    try { request = parse(frame); }
    catch (const std::exception&) { return error(nullptr, "invalid_json", "request must be valid bounded JSON"); }
    const auto& id = field(request, "id");
    if (!request.is_object() || !isId(id)) return error(nullptr, "invalid_request", "request requires a valid id");
    const auto& method = field(request, "method");
    const auto& params = field(request, "params");
    const auto denied = [&] { return error(id, "permission_denied", "Event access denied"); };
    if (!method.is_string() || !params.is_object())
        return error(id, "invalid_request", "request requires method, runId and object params");
    if (connection.revoked) return denied();
    if (method == "runs.connect") {
        if (connection.open) return error(id, "already_connected", "connection is already open");
        connection.revoked = true; // Failed negotiation cannot downgrade to an owner RPC session.
        const bool ticketed = params.contains("ticket");
        if (field(request, "runId") != runId_)
            return ticketed ? denied() : error(id, "wrong_run", "runId does not match this host");
        for (const auto& row : params.items())
            if (row.key() != "after" && row.key() != "type" && row.key() != "ticket" &&
                row.key() != "readOnly" && row.key() != "attach")
                return error(id, "invalid_params", "unsupported connection parameter");
        if ((params.contains("readOnly") && !params.at("readOnly").is_boolean()) ||
            (params.contains("attach") && !params.at("attach").is_boolean()))
            return error(id, "invalid_params", "connection switches must be boolean");
        const bool readOnly = ticketed || params.value("readOnly", false);
        const bool attach = params.value("attach", false);
        if (readOnly && attach) return denied();
        std::optional<EventScope> grant;
        if (ticketed) {
            if (!params.at("ticket").is_string()) return denied();
            auto scope = event_grants::verify(runId_, params.at("ticket").get_ref<const std::string&>());
            if (!scope) return denied();
            grant = EventScope{std::move(scope->permission), std::move(scope->session)};
        }
        Json selector = Json::object();
        for (auto key : {"after", "type"}) if (params.contains(key)) selector[key] = params.at(key);
        const auto now = Clock::now();
        auto reply = watch(id, selector, true, now, grant ? &*grant : nullptr);
        if (!reply.value.contains("result")) return reply;
        auto& result = reply.value.at("result");
        result["mode"] = readOnly ? "readOnly" : "readWrite";
        result["attached"] = attach;
        if (!readOnly) result["actionPlaybackLifecycle"] = 1;
        connection.revoked = false;
        connection.open = true;
        connection.readOnly = readOnly;
        connection.cursor = result.at("cursor").get<std::uint64_t>();
        if (selector.contains("type")) connection.filter = selector.at("type").get<std::string>();
        if (ticketed) connection.ticket = params.at("ticket").get<std::string>();
        connection.recheck = now + std::chrono::seconds(1);
        connection.attachPending = attach;
        return reply;
    }
    if (connection.open) {
        if (field(request, "runId") != runId_) return connection.readOnly ? denied() :
            error(id, "wrong_run", "runId does not match this host");
        if (params.contains("ticket")) return denied();
        if (connection.readOnly && method != "events.list") return denied();
        if (!connection.ticket.empty()) request["params"]["ticket"] = connection.ticket;
        if (method == "actions.follow") return followAction(id, params, connection);
        if (method == "actions.call" && params.contains("follow")) return callAndFollowAction(id, request, connection);
        if (method == "messages.send") {
            const auto& type = field(params, "type");
            const auto& payload = field(params, "payload");
            if (!exactKeys(params, {"type", "payload"}) || !isString(type, 1, 120) || !payload.is_object())
                return error(id, "invalid_params", "messages.send requires type and object payload");
            const auto found = inboundMessages_.find(type.get_ref<const std::string&>());
            if (found == inboundMessages_.end()) return error(id, "unknown_message_type", "inbound message type is not declared");
            if (payload.size() > 16 || payload.dump().size() > maxEventPayload || !matchesSchema(found->second, payload))
                return error(id, "invalid_params", "inbound message failed payload validation");
            for (const auto& item : payload.items()) {
                const auto text = item.value().get_ptr<const std::string*>();
                if (item.key().empty() || item.key().size() > 128 || item.key().find('\0') != std::string::npos ||
                    item.value().is_structured() || (text && (text->size() > 512 || text->find('\0') != text->npos)))
                    return error(id, "invalid_params", "inbound message failed payload validation");
            }
            try {
                const bool accepted = !stopRequested() && (options_.onClientMessage
                    ? options_.onClientMessage(found->first, payload)
                    : routeFrameworkBehaviorEvent("message." + found->first, payload));
                if (accepted) return success(id, {{"accepted", true}});
            } catch (...) {} // Never include the submitted payload or callback details in a reply.
            return error(id, "message_not_accepted", "no listener accepted the inbound message");
        }
    }
    if (!connection.open && params.contains("ticket")) connection.revoked = true; // One-shot ticket RPC is never a writable session.
    return dispatch(id, request);
}

std::optional<Json> Host::push(Connection& connection, Time now) {
    if (!connection.open || connection.revoked) return std::nullopt;
    if (!connection.readOnly) if (auto action = pushActions(connection, now)) return action;
    const auto changed = [&] {
        const std::lock_guard<std::timed_mutex> lock(publicMutex_);
        return connection.cursor != publicLog_.cursor;
    }();
    if (!changed && (connection.ticket.empty() || now < connection.recheck)) return std::nullopt;
    std::optional<EventScope> grant;
    if (!connection.ticket.empty()) {
        auto scope = event_grants::verify(runId_, connection.ticket);
        if (!scope) {
            connection.revoked = true;
            return Json{{"event", "connection.error"}, {"data", {{"code", "permission_denied"}}}};
        }
        grant = EventScope{std::move(scope->permission), std::move(scope->session)};
        connection.recheck = now + std::chrono::seconds(1);
    }
    if (!changed) return std::nullopt;
    Json selector{{"after", connection.cursor}};
    if (!connection.filter.empty()) selector["type"] = connection.filter;
    auto reply = watch(nullptr, selector, true, now, grant ? &*grant : nullptr);
    auto& batch = reply.value.at("result");
    connection.cursor = batch.at("cursor").get<std::uint64_t>();
    return Json{{"event", "events.batch"}, {"data", std::move(batch)}};
}

void Host::notifyAttachment() noexcept {
    try {
        const Json state{{"attached", attachments_ != 0}, {"connections", attachments_}};
        if (options_.onClientConnection) options_.onClientConnection(state);
        else routeFrameworkBehaviorEvent("connection.changed", state);
    } catch (...) {}
}

void Host::detach(Connection& connection) noexcept {
    clearActionFollows(connection);
    if (!connection.attached) return;
    connection.attached = false;
    --attachments_;
    notifyAttachment();
}

void Session::send(Json value, Time now) {
    output_ = value.dump();
    if (output_.size() >= maxResponseBytes)
        output_ = error(field(value, "id"), "response_too_large", "response exceeds size limit").value.dump();
    output_.push_back('\n');
    outputOffset_ = 0;
    outputDeadline_ = now + ioTimeout;
}

std::optional<Time> Session::nextWake() const {
    if (writing()) return outputDeadline_;
    if (close_ || stop_) return inputDeadline_;
    auto due = host_.actionWake(connection_);
    const auto sooner = [&](Time time) { if (!due || time < *due) due = time; };
    if (!connection_.open || !input_.empty()) sooner(inputDeadline_);
    if (!connection_.ticket.empty()) sooner(connection_.recheck);
    return due;
}

Session::Step Session::step(Stream& stream, Time now) {
    // One turn is bounded; transports round-robin across connected peers.
    for (int budget = 0; budget != 8; ++budget) {
        if (writing()) {
            if (now >= outputDeadline_) return stop_ && !shutdown_ ? Step::stop : Step::closed;
            const auto result = stream.write(output_.data() + outputOffset_, output_.size() - outputOffset_);
            if (result.closed) return stop_ && !shutdown_ ? Step::stop : Step::closed;
            if (!result.count) return Step::pending;
            outputOffset_ += result.count;
            if (outputOffset_ != output_.size()) continue;
            output_.clear();
            if (connection_.attachPending) {
                connection_.attachPending = false;
                if (!shutdown_) {
                    connection_.attached = true;
                    ++host_.attachments_;
                    host_.notifyAttachment();
                }
            }
            if (close_) inputDeadline_ = now + Ms{500};
        }
        if (stop_ && !shutdown_) return Step::again;
        if (shutdown_ && !close_) {
            if (connection_.open && !connection_.readOnly) {
                if (auto action = host_.pushActions(connection_, now)) {
                    send(std::move(*action), now);
                    continue;
                }
            }
            close_ = true;
            inputDeadline_ = now + Ms{500};
            if (connection_.open) {
                send(Json{{"event", "connection.closed"}, {"data", {{"runId", host_.runId_}, {"reason", "run_stopping"}}}}, now);
                continue;
            }
        }
        if (close_) {
            // Windows DisconnectNamedPipe may discard unread buffered data.
            // Allow the peer to consume its last response and close, bounded.
            if (now >= inputDeadline_) return Step::closed;
            const auto tail = stream.read(readBuffer_.data(), readBuffer_.size());
            if (tail.closed) return Step::closed;
            if (!tail.count) return Step::pending;
            continue;
        }
        if (!input_.empty() || !connection_.open) {
            const auto lf = input_.find('\n');
            if ((lf == input_.npos ? input_.size() : lf) > maxRequestBytes) {
                send(error(nullptr, "request_too_large", "request exceeds size limit").value, now);
                close_ = true;
                continue;
            }
            if (lf != input_.npos) {
                auto reply = host_.request(std::string_view(input_).substr(0, lf), connection_);
                input_.erase(0, lf + 1);
                inputDeadline_ = now + ioTimeout;
                stop_ = reply.stop;
                close_ = connection_.revoked;
                send(std::move(reply.value), now);
                continue;
            }
            if (now >= inputDeadline_) return Step::closed;
        }
        const auto result = stream.read(readBuffer_.data(), readBuffer_.size());
        if (result.closed) return Step::closed;
        if (result.count) {
            if (input_.empty()) inputDeadline_ = now + ioTimeout;
            input_.append(readBuffer_.data(), result.count);
            continue;
        }
        if (auto event = host_.push(connection_, now)) {
            close_ = connection_.revoked;
            send(std::move(*event), now);
            continue;
        }
        return Step::pending;
    }
    // Retained input/output may still be ready without another OS notification.
    return Step::again;
}
