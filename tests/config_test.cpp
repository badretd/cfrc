// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include "cfrc/infra/config.hpp"
#include "helpers/test_env.hpp"

#include <filesystem>

using namespace cfrc_test;

TEST_CASE("Defaults are loaded when config file does not exist", "[config]") {
    TempDir dir;
    clear_override_env();

    const auto cfg = cfrc::ConfigManager::load(dir.path / "missing.toml");
    const cfrc::Config defaults;
    REQUIRE(cfg == defaults);
    REQUIRE_FALSE(cfg.handle.has_value());
    REQUIRE_FALSE(cfg.rating.has_value());
    REQUIRE(cfg.api_url == "https://codeforces.com");
    REQUIRE(cfg.timezone == cfrc::detect_system_timezone());
    REQUIRE_FALSE(cfg.timezone.empty());
}

TEST_CASE("Config roundtrip saves and loads all fields", "[config]") {
    TempDir dir;
    clear_override_env();

    cfrc::Config original;
    original.api_url = "https://mirror.codeforces.com";
    original.api_timeout_seconds = 30;
    original.api_retries = 5;
    original.handle = "tourist";
    original.timezone = "Asia/Almaty";
    original.rating = 3408;
    original.preferences.default_limit = 15;
    original.preferences.target_solve_probability = 0.5;
    original.preferences.revisit_cooldown_days = 3;
    original.preferences.allow_recently_attempted = true;
    original.preferences.hide_tags = true;
    original.preferences.min_rating = 1200;
    original.preferences.max_rating = 2200;
    original.preferences.include_tags = {"dp", "graphs"};
    original.preferences.exclude_tags = {"geometry"};
    original.session.poll_interval_ms = 250;
    original.session.change_debounce_ms = 100;
    original.session.snapshot_on_save = false;
    original.session.snapshot_interval_minutes = 10;
    original.session.max_snapshots = 42;
    original.session.max_file_bytes = 4096;
    original.session.max_snapshot_bytes = 2048;
    original.session.idle_threshold_seconds = 300;
    original.session.idle_auto_stop_minutes = 15;
    original.session.sync_grace_seconds = 90;
    original.session.auto_sync_on_stop = false;
    original.session.auto_sync_interval_seconds = 60;
    original.session.store_patches = false;
    original.session.default_retention = cfrc::RetentionMode::Submissions;
    original.session.last_file = "main.cpp";
    original.session.max_tracked_files = 12;
    original.session.freestyle_recursive = true;
    original.session.freestyle_extensions = {"cpp", "py"};
    original.session.freestyle_auto_confirm = "none";

    const auto path = dir.path / "nested" / "cfrc" / "config.toml";
    cfrc::ConfigManager::save(original, path);

    REQUIRE(fs::exists(path));
    REQUIRE(fs::is_regular_file(path));
    REQUIRE_FALSE(fs::exists(path.string() + ".tmp"));

    const auto loaded = cfrc::ConfigManager::load(path);
    REQUIRE(loaded == original);

    const auto serialized = cfrc::ConfigManager::to_toml(original);
    REQUIRE(serialized.find("[api]") != std::string::npos);
    REQUIRE(serialized.find("[user]") != std::string::npos);
    REQUIRE(serialized.find("[preferences]") != std::string::npos);
    REQUIRE(serialized.find("recommendations") == std::string::npos);
    REQUIRE(serialized.find("api_url") == std::string::npos);
    REQUIRE(serialized.find("default_limit") != std::string::npos);
    REQUIRE(serialized.find("include_tags") != std::string::npos);
    REQUIRE(serialized.find("hide_tags") != std::string::npos);
    REQUIRE(serialized.find("[session]") != std::string::npos);
    REQUIRE(serialized.find("default_retention") != std::string::npos);
    REQUIRE(serialized.find("tourist") != std::string::npos);
    REQUIRE(serialized.find("3408") != std::string::npos);
}

TEST_CASE("Config parses legacy timezone format and ignores unknown keys", "[config]") {
    TempDir dir;
    clear_override_env();

    const auto path = dir.path / "config.toml";
    write_file(path, R"(
[api]
url = "https://codeforces.com"

[timezone]
timezone = "Europe/Berlin"

[user]
handle = "  tourist  "
rating = 3408

[unknown_section]
value = 42
)");

    const auto cfg = cfrc::ConfigManager::load(path);
    REQUIRE(cfg.timezone == "Europe/Berlin");
    REQUIRE(cfg.handle.has_value());
    REQUIRE(*cfg.handle == "tourist");
    REQUIRE(cfg.rating.has_value());
    REQUIRE(*cfg.rating == 3408);
}

TEST_CASE("Environment variables override config file values", "[config]") {
    TempDir dir;
    clear_override_env();
    const auto path = dir.path / "config.toml";
    cfrc::Config cfg;
    cfg.api_url = "https://codeforces.com";
    cfg.handle = "old_handle";
    cfrc::ConfigManager::save(cfg, path);

    ScopedEnv override_api("CFRC_API_URL", "https://example.com");
    ScopedEnv override_handle("CFRC_HANDLE", "new_handle");
    ScopedEnv override_tz("CFRC_TIMEZONE", "UTC");
    ScopedEnv override_timeout("CFRC_API_TIMEOUT", "25");
    ScopedEnv override_retries("CFRC_API_RETRIES", "7");

    const auto loaded = cfrc::ConfigManager::load(path);
    REQUIRE(loaded.api_url == "https://example.com");
    REQUIRE(loaded.handle.has_value());
    REQUIRE(*loaded.handle == "new_handle");
    REQUIRE(loaded.timezone == "UTC");
    REQUIRE(loaded.api_timeout_seconds == 25);
    REQUIRE(loaded.api_retries == 7);
}

TEST_CASE("Invalid TOML and invalid values throw ConfigError", "[config]") {
    TempDir dir;
    clear_override_env();

    SECTION("syntax error") {
        const auto path = dir.path / "broken.toml";
        write_file(path, "[api\nurl = ");
        REQUIRE_THROWS_AS(cfrc::ConfigManager::load(path), cfrc::ConfigError);
    }

    SECTION("wrong type") {
        const auto path = dir.path / "wrong_type.toml";
        write_file(path, "[api]\nurl = 123\n");
        REQUIRE_THROWS_AS(cfrc::ConfigManager::load(path), cfrc::ConfigError);
    }

    SECTION("invalid rating") {
        cfrc::Config cfg;
        cfg.rating = 5000;
        REQUIRE_THROWS_AS(cfrc::ConfigManager::validate(cfg), cfrc::ConfigError);
        REQUIRE_THROWS_AS(cfrc::ConfigManager::save(cfg, dir.path / "out.toml"), cfrc::ConfigError);
    }

    SECTION("invalid env integer") {
        ScopedEnv bad("CFRC_API_TIMEOUT", "not-a-number");
        REQUIRE_THROWS_AS(cfrc::ConfigManager::load(dir.path / "missing.toml"), cfrc::ConfigError);
    }

    SECTION("invalid preference values") {
        cfrc::Config cfg;
        cfg.preferences.default_limit = 0;
        REQUIRE_THROWS_AS(cfrc::ConfigManager::validate(cfg), cfrc::ConfigError);

        cfg = cfrc::Config{};
        cfg.preferences.target_solve_probability = 1.5;
        REQUIRE_THROWS_AS(cfrc::ConfigManager::validate(cfg), cfrc::ConfigError);

        cfg = cfrc::Config{};
        cfg.preferences.min_rating = 2000;
        cfg.preferences.max_rating = 1000;
        REQUIRE_THROWS_AS(cfrc::ConfigManager::validate(cfg), cfrc::ConfigError);

        cfg = cfrc::Config{};
        cfg.session.poll_interval_ms = 0;
        REQUIRE_THROWS_AS(cfrc::ConfigManager::validate(cfg), cfrc::ConfigError);

        cfg = cfrc::Config{};
        cfg.session.max_snapshots = 0;
        REQUIRE_THROWS_AS(cfrc::ConfigManager::validate(cfg), cfrc::ConfigError);

        cfg = cfrc::Config{};
        cfg.session.freestyle_auto_confirm = "always";
        REQUIRE_THROWS_AS(cfrc::ConfigManager::validate(cfg), cfrc::ConfigError);
    }
}

TEST_CASE("Config path resolution honors custom path and environment", "[config]") {
    clear_override_env();
    ScopedEnv custom("CFRC_CONFIG", "/tmp/from-env.toml");
    REQUIRE(cfrc::ConfigManager::resolve_path("/tmp/explicit.toml") == fs::path("/tmp/explicit.toml"));
    REQUIRE(cfrc::ConfigManager::resolve_path() == fs::path("/tmp/from-env.toml"));

#ifdef _WIN32
    ScopedEnv clear_config("CFRC_CONFIG", nullptr);
    ScopedEnv appdata("APPDATA", "C:\\cfrc-test\\AppData\\Roaming");
    REQUIRE(
        cfrc::ConfigManager::resolve_path() ==
        fs::path("C:\\cfrc-test\\AppData\\Roaming") / "cfrc" / "config.toml"
    );
#else
    ScopedEnv xdg("XDG_CONFIG_HOME", "/tmp/xdg-test");
    REQUIRE(cfrc::ConfigManager::resolve_path() == fs::path("/tmp/from-env.toml"));

    ScopedEnv clear_config("CFRC_CONFIG", nullptr);
    REQUIRE(cfrc::ConfigManager::resolve_path() == fs::path("/tmp/xdg-test/cfrc/config.toml"));
#endif
}
