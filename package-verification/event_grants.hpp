// SPDX-License-Identifier: MIT
#pragma once
#include <optional>
#include <string>
#include <string_view>

namespace domiro::event_grants {
struct Scope { std::string permission, session; };
// Re-read on every authorized operation; do not cache the resulting scope.
std::optional<Scope> verify(std::string_view runId, std::string_view token) noexcept;
}
