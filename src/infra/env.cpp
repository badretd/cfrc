// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#include "cfrc/infra/env.hpp"

#include <spdlog/spdlog.h>

#include <cstdlib>

namespace cfrc {

std::optional<std::string> get_env(const char* name) {
    if (const char* value = std::getenv(name); value != nullptr && value[0] != '\0') {
        spdlog::debug("env {} = '{}'", name, value);
        return std::string(value);
    }
    spdlog::debug("env {} is not set", name);
    return std::nullopt;
}

} // namespace cfrc
