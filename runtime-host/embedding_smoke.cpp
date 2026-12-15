#include "host.hpp"

#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <utility>
#include <mutex>
#include <condition_variable>
#include <limits>

int main(int argc, char** argv) {
    try {
        if (argc != 5) throw std::invalid_argument("usage: embedding-smoke <run> <endpoint> <manifest> <mode>");
        const std::string_view mode = argv[4];
        const auto cwd = std::filesystem::current_path();
        domiro::HostOptions options;
        std::mutex clipOutput;
        const bool occurrence = mode == "occurrence";
        const bool grip = mode == "grip" || mode == "headless-grip";
        std::mutex readyMutex;
        std::condition_variable readySignal;
        bool released = false;
        if (mode == "clip" || mode == "presentation" || occurrence) {
            options.onClipStart = [&](std::uint64_t ticket, const std::string& instance,
                                      const std::string& clip, const std::string& marker) {
                const std::lock_guard<std::mutex> lock(clipOutput);
                std::cout << "START " << ticket << ' ' << instance << ' ' << clip << ' ' << marker << '\n' << std::flush;
                return clip != "reject";
            };
            options.onClipCancel = [&](std::uint64_t ticket) {
                const std::lock_guard<std::mutex> lock(clipOutput);
                std::cout << "CANCEL " << ticket << '\n' << std::flush;
            };
            options.onPlaybackStart = [&](std::uint64_t ticket, const std::string& action, const std::string& marker) {
                const std::lock_guard<std::mutex> lock(clipOutput);
                std::cout << "PLAY " << ticket << ' ' << action << ' ' << marker << '\n' << std::flush;
                return true;
            };
        }
        if (mode != "headless-effects" && mode != "headless-grip" &&
            mode!="headless-listeners" && mode!="headless-native-events") {
            options.kind = "desktop";
            options.surfaces = {{"main", "window", 640, 480}};
        }
        options.onReady = [&] {
            if (std::filesystem::current_path() != cwd) throw std::runtime_error("embedding changed CWD");
            std::cout << "READY\n" << std::flush;
            if (occurrence) {
                std::unique_lock<std::mutex> lock(readyMutex);
                if (!readySignal.wait_for(lock, std::chrono::seconds(10), [&] { return released; }))
                    throw std::runtime_error("occurrence smoke did not release ready callback");
            }
        };
        bool activePlayback = false; // Fixture state, owned by the serving thread.
        std::size_t playbackQueries = 0;
        options.onMarker = [](const std::string& tool, const std::string& marker) {
            std::cout << "MARKER " << tool << ' ' << marker << '\n' << std::flush;
        };
        if (mode == "rpc") {
            options.onMarker = [&](const std::string& tool, const std::string& marker) {
                activePlayback = tool == "animate" && marker == "pose";
                std::cout << "MARKER " << tool << ' ' << marker << '\n' << std::flush;
            };
            options.queryPlayback = [&](std::string_view instance, std::string_view clip)
                -> std::optional<domiro::PlaybackProgress> {
                ++playbackQueries;
                if (!activePlayback || instance != "pet") return std::nullopt;
                if (clip == u8"wave \u52a8\u753b") return domiro::PlaybackProgress{0.75, 1.5, 0.125, true, true};
                if (clip == "endpoint") return domiro::PlaybackProgress{1, 1, 8, false, false};
                if (clip == "nonfinite") return domiro::PlaybackProgress{0, std::numeric_limits<double>::infinity(), 1, false, false};
                if (clip == "beyond") return domiro::PlaybackProgress{2, 1, 1, false, false};
                if (clip == "bad-rate") return domiro::PlaybackProgress{0, 1, 0, false, false};
                if (clip == "throw") throw std::runtime_error("internal playback detail");
                return std::nullopt;
            };
        }
        if (occurrence) options.onMarker = {};
        if (mode == "presentation" || mode == "headless-effects") {
            options.onPresentation = [](const std::string& tool, const std::string& marker,
                                        const std::string& id, const domiro::Json& args) {
                std::cout << domiro::Json::array({tool, marker, id, args.at("text")}).dump() << '\n' << std::flush;
            };
        }
        if (grip) options.onPublicEvent = [](const std::string& type, const domiro::Json& payload) {
            std::cout << domiro::Json{{"type", type}, {"payload", payload}}.dump() << '\n' << std::flush;
        };
        if (mode == "duplex") {
            options.onClientConnection = [](const domiro::Json& state) {
                std::cout << "ATTACHED " << state.at("connections") << '\n' << std::flush;
            };
            options.onClientMessage = [](std::string_view type, const domiro::Json& payload) {
                return type == "receive" && payload.at("label") == "accepted by native app";
            };
        }
        options.onStopped = [] { std::cout << "STOPPED\n" << std::flush; };
        if (mode == "rpc") options.onStopped = [&] {
            std::cout << "STOPPED " << playbackQueries << '\n' << std::flush;
        };
        if (mode == "invalid") options.surfaces[0].width = 0;
        if (mode == "stale-snapshot") options.expectedManifest = R"({"format":"domiro.app/1","projectId":"other","tools":[]})";
        domiro::Host host(argv[1], argv[3], std::move(options));
        const domiro::Json valid{{"message", "hello"}};
        if (mode == "program" && host.publish_program("author", "fixture.submitted.v1", valid))
            throw std::runtime_error("committed before ready");
        if (grip && host.publish_grab("pet", "pressed")) throw std::runtime_error("grip committed before ready");
        const auto poseRejected = domiro::PresentationRejection::pose_rejected;
        const std::string firstId = std::string(argv[1]) + ":1";
        if (mode == "presentation" && host.reject_presentation(firstId, poseRejected))
            throw std::runtime_error("reported before ready");
        int result = 1;
        std::thread serving([&] {
            try { result = domiro::serve(host, argv[2]); }
            catch (const std::exception& e) { std::cerr << e.what() << '\n'; }
        });
        if (mode == "external") {
            // Independent owner-thread stimulus, like a window close callback.
            std::string input;
            std::getline(std::cin, input);
            host.request_stop();
        }
        if (mode == "program") {
            std::string input;
            while (std::getline(std::cin, input) && input != "close") {
                auto payload = valid;
                if (input == "extra") payload["unexpected"] = "private";
                if (input == "missing") payload.erase("message");
                if (input == "invalid-schema") payload["message"] = "draft";
                if (input == "invalid-utf8") payload["message"] = "\xFF";
                if (input == "oversized") payload["message"] = std::string(2049, 'a');
                const auto id = host.publish_program(input == "wrong-program" ? "other" : "author",
                     input == "wrong-type" ? "entry.submit" : "fixture.submitted.v1", payload);
                std::cout << id.value_or("REJECTED") << '\n' << std::flush;
            }
            host.request_stop();
        }
        if (mode == "presentation") {
            std::string input;
            while (std::getline(std::cin, input) && input != "done") {
                const bool invalid = !input.empty() && input.front() == '!';
                const auto id = std::string_view(input).substr(invalid ? 1 : 0);
                const auto reason = invalid ? static_cast<domiro::PresentationRejection>(99) : poseRejected;
                std::cout << (host.reject_presentation(id, reason) ? "REPORTED" : "NOT-REPORTED") << '\n' << std::flush;
            }
        }
        if (mode == "clip") {
            std::string input;
            while (std::getline(std::cin, input) && input != "done") {
                const bool ok = input.at(0) == '+';
                const auto ticket = std::stoull(input.substr(1));
                const std::lock_guard<std::mutex> lock(clipOutput);
                const bool queued = host.complete_clip_marker(ticket, ok);
                std::cout << (queued ? "QUEUED" : "STALE") << '\n' << std::flush;
            }
        }
        if (occurrence) {
            std::string input;
            while (std::getline(std::cin, input) && input != "done") {
                const auto cmd = domiro::Json::parse(input);
                const auto op = cmd.value("op", "");
                const auto id = cmd.value("id", "");
                domiro::Json result;
                const std::lock_guard<std::mutex> lock(clipOutput);
                if (op == "release") {
                    const std::lock_guard<std::mutex> readyLock(readyMutex);
                    released = true;
                    readySignal.notify_one();
                    result = true;
                } else if (op == "generation") {
                    const auto generation = host.model_generation(id);
                    if (generation) result = *generation;
                } else if (op == "change") {
                    result = host.set_model_mounted(id, cmd.at("mounted").get<bool>());
                } else if (op == "effect" || op == "native-effect") {
                    std::optional<std::uint64_t> generation;
                    if (cmd.contains("generation")) generation = cmd.at("generation").get<std::uint64_t>();
                    const auto& name = cmd.at("name").get_ref<const std::string&>();
                    result = op == "native-effect"
                        ? host.enqueue_native_frame_action(id, name, cmd.at("args"), generation)
                        : host.enqueue_behavior_action(id, name, cmd.at("args"), generation);
                } else if (op == "guard") {
                    result = host.presentation_current(id);
                } else if (op == "ticket-current") {
                    result = host.presentation_ticket_current(cmd.at("ticket").get<std::uint64_t>());
                } else if (op == "complete") {
                    result = host.complete_clip_marker(cmd.at("ticket").get<std::uint64_t>(), true);
                }
                std::cout << "OWNER " << result.dump() << '\n' << std::flush;
            }
        }
        if (grip) {
            std::string input;
            while (std::getline(std::cin, input) && input != "done") {
                const auto selector = domiro::Json::parse(input);
                const bool committed = host.publish_grab(selector.at(0).get_ref<const std::string&>(),
                                                         selector.at(1).get_ref<const std::string&>());
                std::cout << (committed ? "COMMITTED" : "REJECTED") << '\n' << std::flush;
            }
        }
        serving.join();
        if (mode == "presentation" && host.reject_presentation(firstId, poseRejected))
            throw std::runtime_error("reported after stop");
        if (mode == "program" && host.publish_program("author", "fixture.submitted.v1", valid))
            throw std::runtime_error("committed after stop");
        if (grip && host.publish_grab("pet", "pressed")) throw std::runtime_error("grip committed after stop");
        return result;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
