// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "cfrc/domain/preferences.hpp"
#include "cfrc/domain/session.hpp"

#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace cfrc {

class ConfigError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

/// Detects the IANA timezone name from the system clock/timezone database.
std::string detect_system_timezone();

struct SessionConfig {
    int poll_interval_ms = 500;
    int change_debounce_ms = 300;
    bool snapshot_on_save = true;
    int snapshot_interval_minutes = 5;
    int max_snapshots = 100;
    std::int64_t max_file_bytes = 2 * 1024 * 1024;
    std::int64_t max_snapshot_bytes = 1024 * 1024;
    int idle_threshold_seconds = 120;
    int idle_auto_stop_minutes = 0;
    int watcher_timeout_seconds = 30;
    int sync_grace_seconds = 120;
    bool auto_sync_on_stop = true;
    int auto_sync_interval_seconds = 0;
    bool store_patches = true;
    RetentionMode default_retention = RetentionMode::All;
    std::string last_file;
    int max_tracked_files = 200;
    bool freestyle_recursive = false;
    std::vector<std::string> freestyle_extensions = {
        "cpp", "cc", "cxx", "c", "h", "hpp", "py", "rs", "java", "go", "kt"
    };
    std::string freestyle_auto_confirm = "high";

    bool operator==(const SessionConfig&) const = default;
};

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

    // [session]
    SessionConfig session;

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
