#include "cfrc/ui/commands.hpp"

#include "cfrc/domain/preferences.hpp"
#include "cfrc/infra/config.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace cfrc {

namespace {

std::vector<std::string> split_tags(const std::string& raw) {
    std::vector<std::string> result;
    std::size_t start = 0;
    while (start <= raw.size()) {
        const auto comma = raw.find(',', start);
        const auto end = comma == std::string::npos ? raw.size() : comma;
        auto tag = normalize_tag(raw.substr(start, end - start));
        if (!tag.empty()) {
            result.push_back(std::move(tag));
        }
        if (comma == std::string::npos) {
            break;
        }
        start = comma + 1;
    }
    return result;
}

int parse_int(const std::string& raw, const std::string& key) {
    int value = 0;
    const char* begin = raw.data();
    const char* end = begin + raw.size();
    const auto [ptr, ec] = std::from_chars(begin, end, value);
    if (ec != std::errc{} || ptr != end) {
        throw ConfigError("Preference '" + key + "' must be an integer (got '" + raw + "')");
    }
    return value;
}

double parse_double(const std::string& raw, const std::string& key) {
    std::istringstream stream(raw);
    double value = 0.0;
    stream >> value;
    if (stream.fail() || !stream.eof()) {
        throw ConfigError("Preference '" + key + "' must be a number (got '" + raw + "')");
    }
    return value;
}

bool parse_bool(const std::string& raw, const std::string& key) {
    std::string value = normalize_tag(raw);
    if (value == "true" || value == "1" || value == "yes" || value == "on") {
        return true;
    }
    if (value == "false" || value == "0" || value == "no" || value == "off") {
        return false;
    }
    throw ConfigError("Preference '" + key + "' must be true or false (got '" + raw + "')");
}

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
    std::cout << "min_rating = "
              << (prefs.min_rating ? std::to_string(*prefs.min_rating) : "unset") << '\n';
    std::cout << "max_rating = "
              << (prefs.max_rating ? std::to_string(*prefs.max_rating) : "unset") << '\n';
    std::cout << "include_tags = " << join_tags(prefs.include_tags) << '\n';
    std::cout << "exclude_tags = " << join_tags(prefs.exclude_tags) << '\n';
}

std::optional<int> parse_optional_rating(const std::string& raw, const std::string& key) {
    const auto normalized = normalize_tag(raw);
    if (normalized.empty() || normalized == "none" || normalized == "unset" || normalized == "null") {
        return std::nullopt;
    }
    return parse_int(raw, key);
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

        if (key == "default_limit" || key == "limit") {
            updated.preferences.default_limit = parse_int(value, key);
        } else if (key == "target_solve_probability") {
            updated.preferences.target_solve_probability = parse_double(value, key);
        } else if (key == "revisit_cooldown_days") {
            updated.preferences.revisit_cooldown_days = parse_int(value, key);
        } else if (key == "allow_recently_attempted") {
            updated.preferences.allow_recently_attempted = parse_bool(value, key);
        } else if (key == "min_rating") {
            updated.preferences.min_rating = parse_optional_rating(value, key);
        } else if (key == "max_rating") {
            updated.preferences.max_rating = parse_optional_rating(value, key);
        } else if (key == "include_tags") {
            updated.preferences.include_tags = split_tags(value);
        } else if (key == "exclude_tags") {
            updated.preferences.exclude_tags = split_tags(value);
        } else {
            throw ConfigError(
                "Unknown preference '" + key +
                "'. Valid keys: default_limit, target_solve_probability, "
                "revisit_cooldown_days, allow_recently_attempted, min_rating, "
                "max_rating, include_tags, exclude_tags"
            );
        }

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
