// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#include "cfrc/ui/commands.hpp"

#include "cfrc/infra/config.hpp"

#include <nlohmann/json.hpp>

#include <iostream>
#include <string>

namespace cfrc {

void setup_config_command(CLI::App& app, const GlobalOptions& global_opts) {
    auto* sub = app.add_subcommand("config", "Inspect and validate configuration");
    sub->fallthrough();
    sub->require_subcommand(1);

    auto* path = sub->add_subcommand("path", "Print resolved config file path");
    path->fallthrough();
    path->callback([&global_opts]() {
        (void)global_opts.get_config();
        if (global_opts.json) {
            std::cout << nlohmann::json{{"path", global_opts.config_path}}.dump(2) << '\n';
        } else {
            std::cout << global_opts.config_path << '\n';
        }
    });

    auto* show = sub->add_subcommand("show", "Show current configuration");
    show->fallthrough();
    show->callback([&global_opts]() {
        const auto cfg = global_opts.get_config();
        if (global_opts.json) {
            nlohmann::json output;
            output["api"] = {
                {"url", cfg.api_url},
                {"timeout_seconds", cfg.api_timeout_seconds},
                {"retries", cfg.api_retries},
            };
            output["user"] = {
                {"handle", cfg.handle ? nlohmann::json(*cfg.handle) : nlohmann::json(nullptr)},
                {"timezone", cfg.timezone},
                {"rating", cfg.rating ? nlohmann::json(*cfg.rating) : nlohmann::json(nullptr)},
            };
            output["preferences"] = {
                {"default_limit", cfg.preferences.default_limit},
                {"target_solve_probability", cfg.preferences.target_solve_probability},
                {"revisit_cooldown_days", cfg.preferences.revisit_cooldown_days},
                {"allow_recently_attempted", cfg.preferences.allow_recently_attempted},
                {"hide_tags", cfg.preferences.hide_tags},
                {"min_rating", cfg.preferences.min_rating
                    ? nlohmann::json(*cfg.preferences.min_rating)
                    : nlohmann::json(nullptr)},
                {"max_rating", cfg.preferences.max_rating
                    ? nlohmann::json(*cfg.preferences.max_rating)
                    : nlohmann::json(nullptr)},
                {"include_tags", cfg.preferences.include_tags},
                {"exclude_tags", cfg.preferences.exclude_tags},
            };
            output["session"] = {
                {"poll_interval_ms", cfg.session.poll_interval_ms},
                {"change_debounce_ms", cfg.session.change_debounce_ms},
                {"snapshot_on_save", cfg.session.snapshot_on_save},
                {"snapshot_interval_minutes", cfg.session.snapshot_interval_minutes},
                {"max_snapshots", cfg.session.max_snapshots},
                {"max_file_bytes", cfg.session.max_file_bytes},
                {"max_snapshot_bytes", cfg.session.max_snapshot_bytes},
                {"idle_threshold_seconds", cfg.session.idle_threshold_seconds},
                {"idle_auto_stop_minutes", cfg.session.idle_auto_stop_minutes},
                {"watcher_timeout_seconds", cfg.session.watcher_timeout_seconds},
                {"sync_grace_seconds", cfg.session.sync_grace_seconds},
                {"auto_sync_on_stop", cfg.session.auto_sync_on_stop},
                {"auto_sync_interval_seconds", cfg.session.auto_sync_interval_seconds},
                {"store_patches", cfg.session.store_patches},
                {"default_retention", retention_mode_to_string(cfg.session.default_retention)},
                {"last_file", cfg.session.last_file},
                {"max_tracked_files", cfg.session.max_tracked_files},
                {"freestyle_recursive", cfg.session.freestyle_recursive},
                {"freestyle_extensions", cfg.session.freestyle_extensions},
                {"freestyle_auto_confirm", cfg.session.freestyle_auto_confirm},
            };
            std::cout << output.dump(2) << '\n';
        } else {
            std::cout << ConfigManager::to_toml(cfg);
        }
    });

    auto* validate = sub->add_subcommand("validate", "Validate configuration");
    validate->fallthrough();
    validate->callback([&global_opts]() {
        (void)global_opts.get_config();
        if (global_opts.json) {
            std::cout << nlohmann::json{
                {"valid", true},
                {"path", global_opts.config_path},
            }.dump(2) << '\n';
        } else {
            std::cout << "Configuration is valid: " << global_opts.config_path << '\n';
        }
    });
}

} // namespace cfrc
