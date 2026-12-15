#include "behavior_run.hpp"
#include "behavior_digest.hpp"
#include "json.hpp"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <iostream>
#include <unordered_set>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

namespace {
using nlohmann::json;
using namespace domiro::behavior;
using Clock = std::chrono::steady_clock;
constexpr std::size_t input_limit = 2 * 1024 * 1024;
constexpr int depth_limit = 16;
constexpr int step_limit = 120;
constexpr auto input_format = "domiro.behavior.input/1";
constexpr auto result_format = "domiro.behavior.result/1";

struct Request {
    Release release;
    double dt;
    int steps;
};

std::int64_t elapsed(Clock::time_point start) {
    return std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start).count();
}

std::string readInput() {
    std::string bytes;
    char buffer[4096];
    for (;;) {
        const auto n = std::fread(buffer, 1, sizeof buffer, stdin);
        if (n > input_limit - bytes.size()) throw std::invalid_argument("input exceeds 2 MiB");
        bytes.append(buffer, n);
        if (n != sizeof buffer) break;
    }
    if (std::ferror(stdin)) throw std::invalid_argument("could not read complete input");
    return bytes;
}

json parseInput(const std::string& bytes) {
    std::unordered_set<std::string> keys[depth_limit + 2];
    return json::parse(bytes, [&](int depth, json::parse_event_t event, json& value) {
        if (depth > depth_limit) throw std::invalid_argument("input nesting exceeds limit");
        if (event == json::parse_event_t::object_start) keys[depth + 1].clear();
        if (event == json::parse_event_t::key && !keys[depth].insert(value.get<std::string>()).second)
            throw std::invalid_argument("duplicate JSON key");
        return true;
    });
}

void objectKeys(const json& value, std::initializer_list<const char*> keys) {
    if (!value.is_object() || value.size() != keys.size())
        throw std::invalid_argument("unexpected object fields");
    for (const auto* key : keys)
        if (!value.contains(key)) throw std::invalid_argument(std::string("missing field: ") + key);
}
void objectKeys(const json& value, std::initializer_list<const char*> required,
                std::initializer_list<const char*> optional) {
    if (!value.is_object()) throw std::invalid_argument("unexpected object fields");
    auto count = required.size();
    for (const auto* key : required)
        if (!value.contains(key)) throw std::invalid_argument(std::string("missing field: ") + key);
    for (const auto* key : optional) count += value.contains(key);
    if(value.size()!=count) throw std::invalid_argument("unexpected object fields");
}

const json& array(const json& value, std::size_t max, const char* context) {
    if (!value.is_array() || value.size() > max) throw std::invalid_argument(context);
    return value;
}

double number(const json& value) {
    if (!value.is_number()) throw std::invalid_argument("expected a finite number");
    const double n = value.get<double>();
    if (!std::isfinite(n)) throw std::invalid_argument("expected a finite number");
    return n;
}

Request decode(const json& value) {
    objectKeys(value, {"format", "releaseId", "scene", "behaviors", "fixedStep"});
    if (value.at("format") != input_format) throw std::invalid_argument("unsupported behavior input format");
    Request request{};
    request.release.id = value.at("releaseId").get<std::string>();
    const auto& scene = value.at("scene");
    objectKeys(scene, {"models"});
    for (const auto& item : array(scene.at("models"), model_limit, "expected at most 64 models")) {
        objectKeys(item, {"id", "position"});
        const auto& p = array(item.at("position"), 3, "expected three coordinates");
        if (p.size() != 3) throw std::invalid_argument("expected three coordinates");
        request.release.models.push_back({item.at("id").get<std::string>(), {number(p[0]), number(p[1]), number(p[2])}});
    }
    for (const auto& item : array(value.at("behaviors"), model_limit, "expected at most 64 behaviors")) {
        objectKeys(item, {"model", "label", "source", "refs"}, {"capabilities", "controller"});
        Binding binding{item.at("model").get<std::string>(), item.at("label").get<std::string>(),
                        item.at("source").get<std::string>(), {}};
        if (item.contains("controller")) {
            if (item.at("controller") != true) throw std::invalid_argument("controller must be true");
            binding.controller = true;
        }
        for (const auto& ref : array(item.at("refs"), model_limit, "expected at most 64 references"))
            binding.refs.push_back(ref.get<std::string>());
        if (item.contains("capabilities")) {
            const auto& caps = item.at("capabilities");
            objectKeys(caps, {"events", "actions"}, {"positions", "localEvents", "uiText", "frameworkEvents", "projection"});
            if (caps.contains("positions")) {
                if (caps.at("positions") != "read") throw std::invalid_argument("positions must be 'read'");
                binding.positions_readonly = true;
            }
            for (const auto& id : array(caps.at("events"), DOMIRO_JS_CAP_LIMIT, "too many event capabilities"))
                binding.events.push_back(id.get<std::string>());
            for (const auto* key : {"localEvents","frameworkEvents"}) if(caps.contains(key))
                for (const auto& row : array(caps.at(key),DOMIRO_JS_CAP_LIMIT,"too many targeted event selectors")) {
                    auto type=row.at("type").get<std::string>();
                    if(std::find(binding.events.begin(),binding.events.end(),type)==binding.events.end())
                        binding.events.push_back(std::move(type));
                }
            for (const auto& id : array(caps.at("actions"), DOMIRO_JS_CAP_LIMIT, "too many action capabilities"))
                binding.actions.push_back(id.get<std::string>());
        }
        request.release.bindings.push_back(std::move(binding));
    }
    const auto& control = value.at("fixedStep");
    objectKeys(control, {"dt", "steps"});
    request.dt = number(control.at("dt"));
    const auto& steps = control.at("steps");
    if (request.dt <= 0 || !steps.is_number_integer() || number(steps) < 0 || number(steps) > step_limit)
        throw std::invalid_argument("expected positive dt and integer steps in [0, 120]");
    request.steps = steps.get<int>();
    return request;
}

const char* scriptCode(DomiroJsStatus status) {
    switch (status) {
        case DOMIRO_JS_LIMIT: return "limit";
        case DOMIRO_JS_ASYNC: return "async";
        case DOMIRO_JS_INVALID: return "invalid";
        default: return "exception";
    }
}

json position(DomiroJsPosition pos) { return {pos.x, pos.y, pos.z}; }
bool changed(DomiroJsPosition a, DomiroJsPosition b) { return a.x != b.x || a.y != b.y || a.z != b.z; }

struct Report {
    std::string release_id;
    int steps_completed = 0;
    std::int64_t cold_us = 0;
    std::vector<std::int64_t> step_us;
    std::vector<Model> snapshot;
    json effects = json::array();
    json error;

    void fail(const char* code, const char* phase, const char* source, const char* message) {
        error = {{"code", code}, {"phase", phase}, {"source", source}, {"message", message}};
    }

    json result() {
        json models = json::array();
        for (const auto& m : snapshot) models.push_back({{"id", m.id}, {"position", position(m.position)}});
        json out = {{"format", result_format}, {"ok", error.is_null()}, {"releaseId", release_id},
                    {"stepsCompleted", steps_completed}, {"snapshot", std::move(models)}, {"effects", std::move(effects)},
                    {"timing", {{"coldUs", cold_us}, {"stepUs", step_us}}}};
        if (!error.is_null()) out["error"] = std::move(error);
        return out;
    }
};

void runRequest(const Request& request, Report& out) {
    out.release_id = request.release.id;
    out.step_us.reserve(request.steps);
    auto begin = Clock::now();
    auto run = [&] {
        try {
            return Run(request.release);
        } catch (...) {
            out.cold_us = elapsed(begin);
            throw;
        }
    }();
    out.cold_us = elapsed(begin);
    out.snapshot = run.snapshot();
    for (int tick = 1; tick <= request.steps; ++tick) {
        begin = Clock::now();
        try {
            run.step(request.dt);
        } catch (const ScriptError&) {
            out.step_us.push_back(elapsed(begin));
            throw;
        }
        out.step_us.push_back(elapsed(begin));
        auto after = run.snapshot();
        for (std::size_t i = 0; i < after.size(); ++i) {
            auto before = out.snapshot[i].position;
            if (changed(before, after[i].position))
                out.effects.push_back({{"step", tick}, {"model", after[i].id},
                                       {"before", position(before)}, {"after", position(after[i].position)}});
        }
        out.snapshot = std::move(after);
        out.steps_completed = tick;
    }
}

void emit(const json& value) {
    std::cout << value.dump(-1, ' ', false, json::error_handler_t::replace) << '\n';
}
} // namespace

int main(int argc, char** argv) {
#ifdef _WIN32
    if (_setmode(_fileno(stdin), _O_BINARY) < 0 || _setmode(_fileno(stdout), _O_BINARY) < 0) return 2;
#endif
    if (argc == 2 && std::string_view(argv[1]) == "--version") {
        emit({{"format", "domiro.behavior.driver/1"}, {"engine", "QuickJS-ng 0.18.0"},
              {"inputFormat", input_format}, {"resultFormat", result_format},
              {"buildFingerprint", buildFingerprint()}});
        return std::cout ? 0 : 2;
    }
    Report report;
    int code = 0;
    try {
        const std::string_view mode = argc == 2 ? argv[1] : "";
        if (mode != "--stdin-v1" && mode != "--compile-v1")
            throw std::invalid_argument("usage: domiro-behavior --stdin-v1 | --compile-v1 | --version");
        auto request = decode(parseInput(readInput()));
        if (mode == "--compile-v1") {
            report.release_id = request.release.id;
            json bindings = json::array();
            for (const auto& b : compileTrusted(request.release)) {
                bindings.push_back({{"model", b.model}, {"label", b.label}, {"sourceSha256", b.source_sha256},
                    {"bytecodeSha256", b.bytecode_sha256}, {"bytecodeHex", hexBytes(b.bytes.data(), b.bytes.size())}});
            }
            emit({{"format", "domiro.behavior.bytecode/1"}, {"releaseId", report.release_id},
                  {"buildFingerprint", buildFingerprint()}, {"bindings", std::move(bindings)}});
            return std::cout ? 0 : 2;
        }
        runRequest(request, report);
    } catch (const json::exception&) {
        code = 2;
        report.fail("invalid", "input", "", "invalid JSON or field type");
    } catch (const std::invalid_argument& e) {
        code = 2;
        report.fail("invalid", "input", "", e.what());
    } catch (const ScriptError& e) {
        code = 1;
        const auto& d = e.diagnostic();
        report.fail(scriptCode(e.status()), d.phase, d.source, d.message);
    } catch (const std::exception&) {
        code = 1;
        report.fail("host", "run", "", "host could not complete the run");
    }
    emit(report.result());
    return std::cout ? code : 2;
}
