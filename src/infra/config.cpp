// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#include "cfrc/infra/config.hpp"
#include "cfrc/infra/env.hpp"

#include <spdlog/spdlog.h>
#include <toml++/toml.hpp>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <limits>
#include <optional>
#include <sstream>
#include <string_view>

namespace cfrc {

std::string detect_system_timezone() {
    try {
        if (const auto* zone = std::chrono::current_zone(); zone != nullptr) {
            const std::string name(zone->name());
            if (!name.empty()) {
                return name;
            }
        }
    } catch (const std::exception& err) {
        spdlog::debug("Could not detect timezone from system clock: {}", err.what());
    }

    if (auto tz = get_env("TZ")) {
        std::string value = *tz;
        if (value.starts_with(':')) {
            value.erase(0, 1);
        }
        if (!value.empty()) {
            return value;
        }
    }

    return "UTC";
}

namespace {

namespace fs = std::filesystem;

std::string trim(std::string_view input) {
    const auto first = input.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos) {
        return {};
    }
    const auto last = input.find_last_not_of(" \t\r\n");
    return std::string(input.substr(first, last - first + 1));
}

int to_int_domain(int64_t value, const std::string& source, const fs::path& path) {
    if (value < std::numeric_limits<int>::min() || value > std::numeric_limits<int>::max()) {
        throw ConfigError("Config " + path.string() + ": '" + source + "' is out of range");
    }
    return static_cast<int>(value);
}

int parse_int_env(const std::string& raw, const char* name) {
    int value = 0;
    const char* begin = raw.data();
    const char* end = begin + raw.size();
    const auto [ptr, ec] = std::from_chars(begin, end, value);
    if (ec != std::errc{} || ptr != end) {
        throw ConfigError(std::string("Environment variable ") + name + " must be an integer (got '" + raw + "')");
    }
    return value;
}

const toml::table* optional_table(const toml::table& parent, std::string_view key, const fs::path& path) {
    const toml::node* node = parent.get(key);
    if (node == nullptr) {
        return nullptr;
    }
    const auto* table = node->as_table();
    if (table == nullptr) {
        throw ConfigError("Config " + path.string() + ": '" + std::string(key) + "' must be a table");
    }
    return table;
}

std::optional<std::string> get_string(
    const toml::table& table,
    std::string_view key,
    const std::string& full_key,
    const fs::path& path
) {
    const toml::node* node = table.get(key);
    if (node == nullptr) {
        return std::nullopt;
    }
    const auto* value = node->as_string();
    if (value == nullptr) {
        throw ConfigError("Config " + path.string() + ": '" + full_key + "' must be a string");
    }
    return value->get();
}

std::optional<int64_t> get_integer(
    const toml::table& table,
    std::string_view key,
    const std::string& full_key,
    const fs::path& path
) {
    const toml::node* node = table.get(key);
    if (node == nullptr) {
        return std::nullopt;
    }
    const auto* value = node->as_integer();
    if (value == nullptr) {
        throw ConfigError("Config " + path.string() + ": '" + full_key + "' must be an integer");
    }
    return value->get();
}

std::optional<bool> get_boolean(
    const toml::table& table,
    std::string_view key,
    const std::string& full_key,
    const fs::path& path
) {
    const toml::node* node = table.get(key);
    if (node == nullptr) {
        return std::nullopt;
    }
    const auto* value = node->as_boolean();
    if (value == nullptr) {
        throw ConfigError("Config " + path.string() + ": '" + full_key + "' must be a boolean");
    }
    return value->get();
}

std::optional<double> get_double(
    const toml::table& table,
    std::string_view key,
    const std::string& full_key,
    const fs::path& path
) {
    const toml::node* node = table.get(key);
    if (node == nullptr) {
        return std::nullopt;
    }
    if (const auto* value = node->as_floating_point()) {
        return value->get();
    }
    if (const auto* value = node->as_integer()) {
        return static_cast<double>(value->get());
    }
    throw ConfigError("Config " + path.string() + ": '" + full_key + "' must be a number");
}

std::optional<std::vector<std::string>> get_string_array(
    const toml::table& table,
    std::string_view key,
    const std::string& full_key,
    const fs::path& path
) {
    const toml::node* node = table.get(key);
    if (node == nullptr) {
        return std::nullopt;
    }
    const auto* array = node->as_array();
    if (array == nullptr) {
        throw ConfigError(
            "Config " + path.string() + ": '" + full_key + "' must be an array of strings"
        );
    }
    std::vector<std::string> result;
    result.reserve(array->size());
    for (const auto& element : *array) {
        const auto* value = element.as_string();
        if (value == nullptr) {
            throw ConfigError(
                "Config " + path.string() + ": '" + full_key + "' must be an array of strings"
            );
        }
        result.push_back(value->get());
    }
    return result;
}

void warn_unknown_keys(
    const toml::table& table,
    std::initializer_list<std::string_view> known,
    std::string_view prefix
) {
    for (const auto& [key, value] : table) {
        (void)value;
        const std::string key_str(key.str());
        const bool is_known = std::any_of(known.begin(), known.end(), [&](std::string_view candidate) {
            return candidate == key_str;
        });
        if (!is_known) {
            spdlog::warn("Unknown config key '{}{}' ignored", prefix, key_str);
        }
    }
}

Config load_from_table(const toml::table& root, const fs::path& path) {
    Config cfg;

    warn_unknown_keys(root, {"api", "user", "timezone", "preferences", "session"}, "");

    if (const auto* api = optional_table(root, "api", path)) {
        warn_unknown_keys(*api, {"url", "timeout_seconds", "retries"}, "api.");
        if (auto url = get_string(*api, "url", "api.url", path)) {
            cfg.api_url = *url;
        }
        if (auto timeout = get_integer(*api, "timeout_seconds", "api.timeout_seconds", path)) {
            cfg.api_timeout_seconds = to_int_domain(*timeout, "api.timeout_seconds", path);
        }
        if (auto retries = get_integer(*api, "retries", "api.retries", path)) {
            cfg.api_retries = to_int_domain(*retries, "api.retries", path);
        }
    }

    std::optional<std::string> file_timezone;
    if (const auto* user = optional_table(root, "user", path)) {
        warn_unknown_keys(*user, {"handle", "timezone", "rating"}, "user.");
        if (auto handle = get_string(*user, "handle", "user.handle", path)) {
            auto normalized = trim(*handle);
            if (!normalized.empty()) {
                cfg.handle = std::move(normalized);
            }
        }
        if (auto rating = get_integer(*user, "rating", "user.rating", path)) {
            cfg.rating = to_int_domain(*rating, "user.rating", path);
        }
        file_timezone = get_string(*user, "timezone", "user.timezone", path);
    }

    // Backwards compatibility with the early `[timezone] timezone = "..."` layout
    // and a simple top-level `timezone = "..."`.
    if (!file_timezone) {
        const toml::node* legacy = root.get("timezone");
        if (legacy != nullptr) {
            if (const auto* value = legacy->as_string()) {
                file_timezone = value->get();
            } else if (const auto* legacy_table = legacy->as_table()) {
                if (auto value = get_string(*legacy_table, "timezone", "timezone.timezone", path)) {
                    file_timezone = *value;
                }
            } else {
                throw ConfigError(
                    "Config " + path.string() + ": 'timezone' must be a string or a table"
                );
            }
        }
    }
    if (file_timezone) {
        cfg.timezone = *file_timezone;
    }

    if (const auto* preferences = optional_table(root, "preferences", path)) {
        warn_unknown_keys(
            *preferences,
            {
                "default_limit",
                "target_solve_probability",
                "revisit_cooldown_days",
                "allow_recently_attempted",
                "hide_tags",
                "min_rating",
                "max_rating",
                "include_tags",
                "exclude_tags",
            },
            "preferences."
        );
        if (auto value = get_integer(*preferences, "default_limit", "preferences.default_limit", path)) {
            cfg.preferences.default_limit = to_int_domain(*value, "preferences.default_limit", path);
        }
        if (auto value = get_double(
                *preferences,
                "target_solve_probability",
                "preferences.target_solve_probability",
                path)) {
            cfg.preferences.target_solve_probability = *value;
        }
        if (auto value = get_integer(
                *preferences,
                "revisit_cooldown_days",
                "preferences.revisit_cooldown_days",
                path)) {
            cfg.preferences.revisit_cooldown_days =
                to_int_domain(*value, "preferences.revisit_cooldown_days", path);
        }
        if (auto value = get_boolean(
                *preferences,
                "allow_recently_attempted",
                "preferences.allow_recently_attempted",
                path)) {
            cfg.preferences.allow_recently_attempted = *value;
        }
        if (auto value = get_boolean(
                *preferences,
                "hide_tags",
                "preferences.hide_tags",
                path)) {
            cfg.preferences.hide_tags = *value;
        }
        if (auto value = get_integer(*preferences, "min_rating", "preferences.min_rating", path)) {
            cfg.preferences.min_rating = to_int_domain(*value, "preferences.min_rating", path);
        }
        if (auto value = get_integer(*preferences, "max_rating", "preferences.max_rating", path)) {
            cfg.preferences.max_rating = to_int_domain(*value, "preferences.max_rating", path);
        }
        if (auto values = get_string_array(
                *preferences,
                "include_tags",
                "preferences.include_tags",
                path)) {
            cfg.preferences.include_tags.clear();
            for (auto& tag : *values) {
                auto normalized = normalize_tag(std::move(tag));
                if (!normalized.empty()) {
                    cfg.preferences.include_tags.push_back(std::move(normalized));
                }
            }
        }
        if (auto values = get_string_array(
                *preferences,
                "exclude_tags",
                "preferences.exclude_tags",
                path)) {
            cfg.preferences.exclude_tags.clear();
            for (auto& tag : *values) {
                auto normalized = normalize_tag(std::move(tag));
                if (!normalized.empty()) {
                    cfg.preferences.exclude_tags.push_back(std::move(normalized));
                }
            }
        }
    }

    if (const auto* session = optional_table(root, "session", path)) {
        warn_unknown_keys(
            *session,
            {
                "poll_interval_ms",
                "change_debounce_ms",
                "snapshot_on_save",
                "snapshot_interval_minutes",
                "max_snapshots",
                "max_file_bytes",
                "max_snapshot_bytes",
                "idle_threshold_seconds",
                "idle_auto_stop_minutes",
                "watcher_timeout_seconds",
                "sync_grace_seconds",
                "auto_sync_on_stop",
                "auto_sync_interval_seconds",
                "store_patches",
                "default_retention",
                "last_file",
                "max_tracked_files",
                "freestyle_recursive",
                "freestyle_extensions",
                "freestyle_auto_confirm",
            },
            "session."
        );
        if (auto value = get_integer(*session, "poll_interval_ms", "session.poll_interval_ms", path)) {
            cfg.session.poll_interval_ms = to_int_domain(*value, "session.poll_interval_ms", path);
        }
        if (auto value = get_integer(*session, "change_debounce_ms", "session.change_debounce_ms", path)) {
            cfg.session.change_debounce_ms = to_int_domain(*value, "session.change_debounce_ms", path);
        }
        if (auto value = get_boolean(*session, "snapshot_on_save", "session.snapshot_on_save", path)) {
            cfg.session.snapshot_on_save = *value;
        }
        if (auto value = get_integer(*session, "snapshot_interval_minutes", "session.snapshot_interval_minutes", path)) {
            cfg.session.snapshot_interval_minutes = to_int_domain(*value, "session.snapshot_interval_minutes", path);
        }
        if (auto value = get_integer(*session, "max_snapshots", "session.max_snapshots", path)) {
            cfg.session.max_snapshots = to_int_domain(*value, "session.max_snapshots", path);
        }
        if (auto value = get_integer(*session, "max_file_bytes", "session.max_file_bytes", path)) {
            cfg.session.max_file_bytes = *value;
        }
        if (auto value = get_integer(*session, "max_snapshot_bytes", "session.max_snapshot_bytes", path)) {
            cfg.session.max_snapshot_bytes = *value;
        }
        if (auto value = get_integer(*session, "idle_threshold_seconds", "session.idle_threshold_seconds", path)) {
            cfg.session.idle_threshold_seconds = to_int_domain(*value, "session.idle_threshold_seconds", path);
        }
        if (auto value = get_integer(*session, "idle_auto_stop_minutes", "session.idle_auto_stop_minutes", path)) {
            cfg.session.idle_auto_stop_minutes = to_int_domain(*value, "session.idle_auto_stop_minutes", path);
        }
        if (auto value = get_integer(*session, "watcher_timeout_seconds", "session.watcher_timeout_seconds", path)) {
            cfg.session.watcher_timeout_seconds = to_int_domain(*value, "session.watcher_timeout_seconds", path);
        }
        if (auto value = get_integer(*session, "sync_grace_seconds", "session.sync_grace_seconds", path)) {
            cfg.session.sync_grace_seconds = to_int_domain(*value, "session.sync_grace_seconds", path);
        }
        if (auto value = get_boolean(*session, "auto_sync_on_stop", "session.auto_sync_on_stop", path)) {
            cfg.session.auto_sync_on_stop = *value;
        }
        if (auto value = get_integer(*session, "auto_sync_interval_seconds", "session.auto_sync_interval_seconds", path)) {
            cfg.session.auto_sync_interval_seconds = to_int_domain(*value, "session.auto_sync_interval_seconds", path);
        }
        if (auto value = get_boolean(*session, "store_patches", "session.store_patches", path)) {
            cfg.session.store_patches = *value;
        }
        if (auto value = get_string(*session, "default_retention", "session.default_retention", path)) {
            const auto parsed = parse_retention_mode(*value);
            if (!parsed) {
                throw ConfigError(
                    "Config " + path.string() + ": session.default_retention must be one of "
                    "all, submissions, activity, delete"
                );
            }
            cfg.session.default_retention = *parsed;
        }
        if (auto value = get_string(*session, "last_file", "session.last_file", path)) {
            cfg.session.last_file = *value;
        }
        if (auto value = get_integer(*session, "max_tracked_files", "session.max_tracked_files", path)) {
            cfg.session.max_tracked_files = to_int_domain(*value, "session.max_tracked_files", path);
        }
        if (auto value = get_boolean(*session, "freestyle_recursive", "session.freestyle_recursive", path)) {
            cfg.session.freestyle_recursive = *value;
        }
        if (auto values = get_string_array(*session, "freestyle_extensions", "session.freestyle_extensions", path)) {
            cfg.session.freestyle_extensions.clear();
            for (auto& ext : *values) {
                auto normalized = normalize_tag(std::move(ext));
                if (!normalized.empty()) {
                    cfg.session.freestyle_extensions.push_back(std::move(normalized));
                }
            }
        }
        if (auto value = get_string(*session, "freestyle_auto_confirm", "session.freestyle_auto_confirm", path)) {
            cfg.session.freestyle_auto_confirm = normalize_tag(*value);
        }
    }

    return cfg;
}

void apply_env_overrides(Config& cfg) {
    if (auto value = get_env("CFRC_API_URL")) {
        cfg.api_url = *value;
        spdlog::info("Overrode api.url from CFRC_API_URL");
    }
    if (auto value = get_env("CFRC_API_TIMEOUT")) {
        cfg.api_timeout_seconds = parse_int_env(*value, "CFRC_API_TIMEOUT");
        spdlog::info("Overrode api.timeout_seconds from CFRC_API_TIMEOUT");
    }
    if (auto value = get_env("CFRC_API_RETRIES")) {
        cfg.api_retries = parse_int_env(*value, "CFRC_API_RETRIES");
        spdlog::info("Overrode api.retries from CFRC_API_RETRIES");
    }
    if (auto value = get_env("CFRC_HANDLE")) {
        auto normalized = trim(*value);
        if (!normalized.empty()) {
            cfg.handle = std::move(normalized);
        }
        spdlog::info("Overrode user.handle from CFRC_HANDLE");
    }
    if (auto value = get_env("CFRC_TIMEZONE")) {
        cfg.timezone = *value;
        spdlog::info("Overrode user.timezone from CFRC_TIMEZONE");
    }
}

struct TempFileGuard {
    fs::path path;
    bool active = true;

    ~TempFileGuard() {
        if (active) {
            std::error_code ec;
            fs::remove(path, ec);
        }
    }

    void dismiss() noexcept { active = false; }
};

} // namespace

std::filesystem::path ConfigManager::resolve_path(const std::string& custom_path) {
    if (!custom_path.empty()) {
        spdlog::debug("Using custom config path: {}", custom_path);
        return fs::path(custom_path);
    }
    if (auto env_path = get_env("CFRC_CONFIG")) {
        spdlog::debug("Using config path from CFRC_CONFIG: {}", *env_path);
        return fs::path(*env_path);
    }
#ifdef _WIN32
    if (auto appdata = get_env("APPDATA")) {
        auto path = fs::path(*appdata) / "cfrc" / "config.toml";
        spdlog::debug("Resolved config path via APPDATA: {}", path.string());
        return path;
    }
#else
    if (auto xdg = get_env("XDG_CONFIG_HOME")) {
        auto path = fs::path(*xdg) / "cfrc" / "config.toml";
        spdlog::debug("Resolved config path via XDG_CONFIG_HOME: {}", path.string());
        return path;
    }
    if (auto home = get_env("HOME")) {
        auto path = fs::path(*home) / ".config" / "cfrc" / "config.toml";
        spdlog::debug("Resolved config path via HOME: {}", path.string());
        return path;
    }
#endif
    spdlog::warn("Could not resolve config directory from environment; falling back to ./cfrc.toml");
    return fs::path("cfrc.toml");
}

Config ConfigManager::load(const std::filesystem::path& path) {
    Config cfg;

    std::error_code ec;
    const bool exists = fs::exists(path, ec);
    if (ec) {
        throw ConfigError("Cannot access config file " + path.string() + ": " + ec.message());
    }

    if (exists) {
        if (!fs::is_regular_file(path, ec)) {
            if (ec) {
                throw ConfigError("Cannot inspect config file " + path.string() + ": " + ec.message());
            }
            throw ConfigError("Config path is not a regular file: " + path.string());
        }
        spdlog::info("Loading config from {}", path.string());
        try {
            toml::table table = toml::parse_file(path.string());
            cfg = load_from_table(table, path);
        } catch (const toml::parse_error& err) {
            std::ostringstream message;
            message << "Failed to parse config " << path.string() << ": " << err.description()
                    << " (line " << err.source().begin.line << ", column " << err.source().begin.column
                    << ")";
            throw ConfigError(message.str());
        }
    } else {
        spdlog::info("Config file {} not found; using defaults", path.string());
    }

    apply_env_overrides(cfg);
    validate(cfg);
    return cfg;
}

Config ConfigManager::load() {
    return load(resolve_path());
}

void ConfigManager::validate(const Config& cfg) {
    auto require = [](bool condition, std::string_view message) {
        if (!condition) {
            throw ConfigError("Invalid configuration: " + std::string(message));
        }
    };

    require(!cfg.api_url.empty(), "api.url must not be empty");
    require(
        cfg.api_url.starts_with("http://") || cfg.api_url.starts_with("https://"),
        "api.url must start with http:// or https://"
    );
    require(
        cfg.api_timeout_seconds >= 1 && cfg.api_timeout_seconds <= 600,
        "api.timeout_seconds must be between 1 and 600"
    );
    require(
        cfg.api_retries >= 0 && cfg.api_retries <= 20,
        "api.retries must be between 0 and 20"
    );
    require(!cfg.timezone.empty(), "user.timezone must not be empty");
    if (cfg.handle) {
        require(!trim(*cfg.handle).empty(), "user.handle must not be empty when set");
    }
    if (cfg.rating) {
        require(
            *cfg.rating >= 0 && *cfg.rating <= 4000,
            "user.rating must be between 0 and 4000"
        );
    }
    require(
        cfg.preferences.default_limit >= 1 && cfg.preferences.default_limit <= 100,
        "preferences.default_limit must be between 1 and 100"
    );
    require(
        cfg.preferences.target_solve_probability >= 0.10 &&
            cfg.preferences.target_solve_probability <= 0.90,
        "preferences.target_solve_probability must be between 0.10 and 0.90"
    );
    require(
        cfg.preferences.revisit_cooldown_days >= 0 &&
            cfg.preferences.revisit_cooldown_days <= 365,
        "preferences.revisit_cooldown_days must be between 0 and 365"
    );
    if (cfg.preferences.min_rating) {
        require(
            *cfg.preferences.min_rating >= 1 && *cfg.preferences.min_rating <= 4000,
            "preferences.min_rating must be between 1 and 4000"
        );
    }
    if (cfg.preferences.max_rating) {
        require(
            *cfg.preferences.max_rating >= 1 && *cfg.preferences.max_rating <= 4000,
            "preferences.max_rating must be between 1 and 4000"
        );
    }
    if (cfg.preferences.min_rating && cfg.preferences.max_rating) {
        require(
            *cfg.preferences.min_rating <= *cfg.preferences.max_rating,
            "preferences.min_rating must be <= preferences.max_rating"
        );
    }
    for (const auto& tag : cfg.preferences.include_tags) {
        require(!tag.empty(), "preferences.include_tags must not contain empty tags");
    }
    for (const auto& tag : cfg.preferences.exclude_tags) {
        require(!tag.empty(), "preferences.exclude_tags must not contain empty tags");
    }
    require(
        cfg.session.poll_interval_ms >= 10 && cfg.session.poll_interval_ms <= 60000,
        "session.poll_interval_ms must be between 10 and 60000"
    );
    require(
        cfg.session.change_debounce_ms >= 0 && cfg.session.change_debounce_ms <= 5000,
        "session.change_debounce_ms must be between 0 and 5000"
    );
    require(
        cfg.session.snapshot_interval_minutes >= 0 &&
            cfg.session.snapshot_interval_minutes <= 1440,
        "session.snapshot_interval_minutes must be between 0 and 1440"
    );
    require(
        cfg.session.max_snapshots >= 1 && cfg.session.max_snapshots <= 10000,
        "session.max_snapshots must be between 1 and 10000"
    );
    require(
        cfg.session.max_file_bytes >= 1024 &&
            cfg.session.max_file_bytes <= 100LL * 1024 * 1024,
        "session.max_file_bytes must be between 1024 and 104857600"
    );
    require(
        cfg.session.max_snapshot_bytes >= 1024 &&
            cfg.session.max_snapshot_bytes <= 100LL * 1024 * 1024,
        "session.max_snapshot_bytes must be between 1024 and 104857600"
    );
    require(
        cfg.session.idle_threshold_seconds >= 1 &&
            cfg.session.idle_threshold_seconds <= 86400,
        "session.idle_threshold_seconds must be between 1 and 86400"
    );
    require(
        cfg.session.idle_auto_stop_minutes >= 0 && cfg.session.idle_auto_stop_minutes <= 1440,
        "session.idle_auto_stop_minutes must be between 0 and 1440"
    );
    require(
        cfg.session.watcher_timeout_seconds >= 1 && cfg.session.watcher_timeout_seconds <= 3600,
        "session.watcher_timeout_seconds must be between 1 and 3600"
    );
    require(
        cfg.session.sync_grace_seconds >= 0 && cfg.session.sync_grace_seconds <= 86400,
        "session.sync_grace_seconds must be between 0 and 86400"
    );
    require(
        cfg.session.auto_sync_interval_seconds >= 0 &&
            cfg.session.auto_sync_interval_seconds <= 86400,
        "session.auto_sync_interval_seconds must be between 0 and 86400"
    );
    require(
        cfg.session.max_tracked_files >= 1 && cfg.session.max_tracked_files <= 10000,
        "session.max_tracked_files must be between 1 and 10000"
    );
    require(
        cfg.session.freestyle_auto_confirm == "high" ||
            cfg.session.freestyle_auto_confirm == "none",
        "session.freestyle_auto_confirm must be 'high' or 'none'"
    );
}

std::string ConfigManager::to_toml(const Config& cfg) {
    validate(cfg);

    toml::table root;

    toml::table api_table;
    api_table.insert("url", cfg.api_url);
    api_table.insert("timeout_seconds", static_cast<int64_t>(cfg.api_timeout_seconds));
    api_table.insert("retries", static_cast<int64_t>(cfg.api_retries));
    root.insert("api", std::move(api_table));

    toml::table user_table;
    user_table.insert("timezone", cfg.timezone);
    if (cfg.handle) {
        user_table.insert("handle", *cfg.handle);
    }
    if (cfg.rating) {
        user_table.insert("rating", static_cast<int64_t>(*cfg.rating));
    }
    root.insert("user", std::move(user_table));

    toml::table preferences_table;
    preferences_table.insert(
        "default_limit",
        static_cast<int64_t>(cfg.preferences.default_limit)
    );
    preferences_table.insert(
        "target_solve_probability",
        cfg.preferences.target_solve_probability
    );
    preferences_table.insert(
        "revisit_cooldown_days",
        static_cast<int64_t>(cfg.preferences.revisit_cooldown_days)
    );
    preferences_table.insert(
        "allow_recently_attempted",
        cfg.preferences.allow_recently_attempted
    );
    preferences_table.insert(
        "hide_tags",
        cfg.preferences.hide_tags
    );
    if (cfg.preferences.min_rating) {
        preferences_table.insert(
            "min_rating",
            static_cast<int64_t>(*cfg.preferences.min_rating)
        );
    }
    if (cfg.preferences.max_rating) {
        preferences_table.insert(
            "max_rating",
            static_cast<int64_t>(*cfg.preferences.max_rating)
        );
    }
    {
        toml::array include;
        for (const auto& tag : cfg.preferences.include_tags) {
            include.push_back(tag);
        }
        preferences_table.insert("include_tags", std::move(include));
    }
    {
        toml::array exclude;
        for (const auto& tag : cfg.preferences.exclude_tags) {
            exclude.push_back(tag);
        }
        preferences_table.insert("exclude_tags", std::move(exclude));
    }
    root.insert("preferences", std::move(preferences_table));

    toml::table session_table;
    session_table.insert("poll_interval_ms", static_cast<int64_t>(cfg.session.poll_interval_ms));
    session_table.insert("change_debounce_ms", static_cast<int64_t>(cfg.session.change_debounce_ms));
    session_table.insert("snapshot_on_save", cfg.session.snapshot_on_save);
    session_table.insert(
        "snapshot_interval_minutes",
        static_cast<int64_t>(cfg.session.snapshot_interval_minutes)
    );
    session_table.insert("max_snapshots", static_cast<int64_t>(cfg.session.max_snapshots));
    session_table.insert("max_file_bytes", cfg.session.max_file_bytes);
    session_table.insert("max_snapshot_bytes", cfg.session.max_snapshot_bytes);
    session_table.insert(
        "idle_threshold_seconds",
        static_cast<int64_t>(cfg.session.idle_threshold_seconds)
    );
    session_table.insert(
        "idle_auto_stop_minutes",
        static_cast<int64_t>(cfg.session.idle_auto_stop_minutes)
    );
    session_table.insert(
        "watcher_timeout_seconds",
        static_cast<int64_t>(cfg.session.watcher_timeout_seconds)
    );
    session_table.insert(
        "sync_grace_seconds",
        static_cast<int64_t>(cfg.session.sync_grace_seconds)
    );
    session_table.insert("auto_sync_on_stop", cfg.session.auto_sync_on_stop);
    session_table.insert(
        "auto_sync_interval_seconds",
        static_cast<int64_t>(cfg.session.auto_sync_interval_seconds)
    );
    session_table.insert("store_patches", cfg.session.store_patches);
    session_table.insert("default_retention", retention_mode_to_string(cfg.session.default_retention));
    session_table.insert("last_file", cfg.session.last_file);
    session_table.insert(
        "max_tracked_files",
        static_cast<int64_t>(cfg.session.max_tracked_files)
    );
    session_table.insert("freestyle_recursive", cfg.session.freestyle_recursive);
    {
        toml::array extensions;
        for (const auto& ext : cfg.session.freestyle_extensions) {
            extensions.push_back(ext);
        }
        session_table.insert("freestyle_extensions", std::move(extensions));
    }
    session_table.insert("freestyle_auto_confirm", cfg.session.freestyle_auto_confirm);
    root.insert("session", std::move(session_table));

    std::ostringstream out;
    out << "# cfrc configuration file\n\n" << root;
    std::string result = out.str();
    if (result.empty() || result.back() != '\n') {
        result.push_back('\n');
    }
    return result;
}

void ConfigManager::save(const Config& cfg, const std::filesystem::path& path) {
    const std::string content = to_toml(cfg);
    spdlog::info("Saving config to {}", path.string());

    if (path.has_parent_path() && !path.parent_path().empty()) {
        std::error_code ec;
        fs::create_directories(path.parent_path(), ec);
        if (ec) {
            throw ConfigError(
                "Failed to create config directory " + path.parent_path().string() + ": " + ec.message()
            );
        }
    }

    fs::path tmp_path = path;
    tmp_path += ".tmp";
    TempFileGuard cleanup{tmp_path};
    spdlog::debug("Writing temporary config file {}", tmp_path.string());

    {
        std::ofstream out(tmp_path, std::ios::binary | std::ios::trunc);
        if (!out) {
            throw ConfigError("Failed to open temporary config file: " + tmp_path.string());
        }
        out.write(content.data(), static_cast<std::streamsize>(content.size()));
        out.flush();
        if (!out) {
            throw ConfigError("Failed to write temporary config file: " + tmp_path.string());
        }
    }

#ifndef _WIN32
    std::error_code perm_ec;
    fs::permissions(
        tmp_path,
        fs::perms::owner_read | fs::perms::owner_write,
        fs::perm_options::replace,
        perm_ec
    );
    if (perm_ec) {
        throw ConfigError(
            "Failed to set permissions on " + tmp_path.string() + ": " + perm_ec.message()
        );
    }
#endif

#ifdef _WIN32
    {
        std::error_code remove_ec;
        fs::remove(path, remove_ec);
    }
#endif

    std::error_code rename_ec;
    fs::rename(tmp_path, path, rename_ec);
    if (rename_ec) {
        throw ConfigError(
            "Failed to move " + tmp_path.string() + " to " + path.string() + ": " + rename_ec.message()
        );
    }
    cleanup.dismiss();

    spdlog::info("Config saved successfully to {}", path.string());
}

void ConfigManager::save(const Config& cfg) {
    save(cfg, resolve_path());
}

} // namespace cfrc
