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

    warn_unknown_keys(root, {"api", "user", "timezone", "preferences"}, "");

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
