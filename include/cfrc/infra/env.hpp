// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <optional>
#include <string>

namespace cfrc {

/// Returns a non-empty environment variable value, or std::nullopt when unset/empty.
std::optional<std::string> get_env(const char* name);

} // namespace cfrc
