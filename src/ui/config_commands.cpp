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
                {"min_rating", cfg.preferences.min_rating
                    ? nlohmann::json(*cfg.preferences.min_rating)
                    : nlohmann::json(nullptr)},
                {"max_rating", cfg.preferences.max_rating
                    ? nlohmann::json(*cfg.preferences.max_rating)
                    : nlohmann::json(nullptr)},
                {"include_tags", cfg.preferences.include_tags},
                {"exclude_tags", cfg.preferences.exclude_tags},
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
