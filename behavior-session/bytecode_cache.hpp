// SPDX-License-Identifier: MIT
#pragma once
#include "../js-host/behavior_component.h"
#include "../package-verification/package_verification.hpp"
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace domiro {
enum class BytecodeCacheMode { readOnly, populate };

// Package integrity failures propagate. Cache failures return the verified
// source with empty paired(). The caller constructs exactly one SceneBehavior.
class AuthorizedBehavior final {
public:
    static std::optional<AuthorizedBehavior> read(const std::filesystem::path& manifest,
        std::string_view exactManifestBytes, BytecodeCacheMode = BytecodeCacheMode::readOnly,
        const std::filesystem::path& compiler = {});
    ~AuthorizedBehavior();
    AuthorizedBehavior(AuthorizedBehavior&&) noexcept;
    AuthorizedBehavior& operator=(AuthorizedBehavior&&) noexcept;
    AuthorizedBehavior(const AuthorizedBehavior&) = delete;
    AuthorizedBehavior& operator=(const AuthorizedBehavior&) = delete;

    const std::string& source() const noexcept;
    const package_verification::BehaviorComponent& component() const noexcept;
    // Borrowed from this result, for the duration of the single mount call.
    const std::vector<DomiroBehaviorTrustedBytecode>& paired() const noexcept;
    bool cacheHit() const noexcept;

private:
    struct State;
    explicit AuthorizedBehavior(std::unique_ptr<State>);
    std::unique_ptr<State> state_;
};
} // namespace domiro
