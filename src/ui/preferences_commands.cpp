// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#include "cfrc/ui/commands.hpp"

#include "cfrc/domain/preferences.hpp"
#include "cfrc/infra/config.hpp"
#include "cfrc/services/preferences_service.hpp"

#include <nlohmann/json.hpp>

#include <iostream>
#include <string>
#include <vector>

namespace cfrc {

namespace {

std::string join_tags(const std::vector<std::string>& tags) {
    std::string result;
    for (std::size_t i = 0; i < tags.size(); ++i) {
        if (i > 0) {
            result += ", ";
        }
        result += tags[i];
    }
    return result;
}

void print_preferences(const UserPreferences& prefs, bool json) {
    if (json) {
        nlohmann::json output;
        output["default_limit"] = prefs.default_limit;
        output["target_solve_probability"] = prefs.target_solve_probability;
        output["revisit_cooldown_days"] = prefs.revisit_cooldown_days;
        output["allow_recently_attempted"] = prefs.allow_recently_attempted;
        output["hide_tags"] = prefs.hide_tags;
        output["min_rating"] = prefs.min_rating ? nlohmann::json(*prefs.min_rating) : nlohmann::json(nullptr);
        output["max_rating"] = prefs.max_rating ? nlohmann::json(*prefs.max_rating) : nlohmann::json(nullptr);
        output["include_tags"] = prefs.include_tags;
        output["exclude_tags"] = prefs.exclude_tags;
        std::cout << output.dump(2) << '\n';
        return;
    }

    std::cout << "default_limit = " << prefs.default_limit << '\n';
    std::cout << "target_solve_probability = " << prefs.target_solve_probability << '\n';
    std::cout << "revisit_cooldown_days = " << prefs.revisit_cooldown_days << '\n';
    std::cout << "allow_recently_attempted = "
              << (prefs.allow_recently_attempted ? "true" : "false") << '\n';
    std::cout << "hide_tags = " << (prefs.hide_tags ? "true" : "false") << '\n';
    std::cout << "min_rating = "
              << (prefs.min_rating ? std::to_string(*prefs.min_rating) : "unset") << '\n';
    std::cout << "max_rating = "
              << (prefs.max_rating ? std::to_string(*prefs.max_rating) : "unset") << '\n';
    std::cout << "include_tags = " << join_tags(prefs.include_tags) << '\n';
    std::cout << "exclude_tags = " << join_tags(prefs.exclude_tags) << '\n';
}

} // namespace

void setup_preferences_command(CLI::App& app, const GlobalOptions& global_opts) {
    struct SetOptions {
        std::string key;
        std::string value;
    };
    auto set_opts = std::make_shared<SetOptions>();

    auto* sub = app.add_subcommand("preferences", "Show or edit recommendation preferences");
    sub->fallthrough();
    sub->require_subcommand(1);

    auto* show = sub->add_subcommand("show", "Show current preferences");
    show->fallthrough();
    show->callback([&global_opts]() {
        const auto cfg = global_opts.get_config();
        print_preferences(cfg.preferences, global_opts.json);
    });

    auto* set = sub->add_subcommand("set", "Set a preference value");
    set->fallthrough();
    set->add_option("key", set_opts->key, "Preference key")->required();
    set->add_option("value", set_opts->value, "Preference value")->required();
    set->callback([set_opts, &global_opts]() {
        Config updated = global_opts.get_config();
        const std::string& key = set_opts->key;
        const std::string& value = set_opts->value;

        set_preference_value(updated.preferences, key, value);
        ConfigManager::save(updated, global_opts.config_path);
        global_opts.reset_config();
        if (global_opts.json) {
            std::cout << nlohmann::json{{"key", key}, {"value", value}}.dump(2) << '\n';
        } else {
            std::cout << "Updated " << key << ".\n";
        }
    });

    auto* reset = sub->add_subcommand("reset", "Reset preferences to defaults");
    reset->fallthrough();
    reset->callback([&global_opts]() {
        Config updated = global_opts.get_config();
        updated.preferences = UserPreferences{};
        ConfigManager::save(updated, global_opts.config_path);
        global_opts.reset_config();
        if (global_opts.json) {
            print_preferences(updated.preferences, true);
        } else {
            std::cout << "Preferences reset to defaults.\n";
        }
    });
}

} // namespace cfrc
