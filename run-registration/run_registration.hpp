// SPDX-License-Identifier: MIT
#pragma once

#include <filesystem>
#include <memory>
#include <string>

namespace domiro {

// Construct before the Host. Publish from HostOptions::onReady only, after its
// transport has bound this endpoint. Keep alive until the serving thread joins.
class RunRegistration final {
public:
    explicit RunRegistration(std::string projectId);
    ~RunRegistration();
    RunRegistration(const RunRegistration&) = delete;
    RunRegistration& operator=(const RunRegistration&) = delete;

    const std::string& runId() const noexcept;
    const std::filesystem::path& endpoint() const noexcept;
    void publish();
    void remove() noexcept;

private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace domiro
