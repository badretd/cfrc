// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "cfrc/domain/preferences.hpp"

#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string>

namespace cfrc {

class ConfigError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

/// Detects the IANA timezone name from the system clock/timezone database.
std::string detect_system_timezone();

struct Config {
    // [api]
    std::string api_url = "https://codeforces.com";
    int api_timeout_seconds = 15;
    int api_retries = 3;

    // [user]
    std::optional<std::string> handle;
    std::string timezone = detect_system_timezone();
    std::optional<int> rating;

    // [preferences]
    UserPreferences preferences;

    bool operator==(const Config&) const = default;
};

class ConfigManager {
public:
    /// Resolves the config file path.
    /// Precedence: explicit path, CFRC_CONFIG, XDG_CONFIG_HOME, HOME, platform fallback.
    static std::filesystem::path resolve_path(const std::string& custom_path = "");

    /// Loads config from `path`. Missing files produce defaults.
    /// Environment variables override file values, then the result is validated.
    static Config load(const std::filesystem::path& path);
    static Config load();

    /// Validates and atomically writes `cfg` to `path`.
    static void save(const Config& cfg, const std::filesystem::path& path);
    static void save(const Config& cfg);

    /// Serializes `cfg` to TOML.
    static std::string to_toml(const Config& cfg);

    /// Throws ConfigError if `cfg` contains invalid values.
    static void validate(const Config& cfg);
};

} // namespace cfrc
