// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#include "cfrc/services/preferences_service.hpp"

#include "cfrc/infra/config.hpp"

#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <limits>
#include <sstream>
#include <string>
#include <vector>

namespace cfrc {

namespace {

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
    const std::string value = normalize_tag(raw);
    if (value == "true" || value == "1" || value == "yes" || value == "on") {
        return true;
    }
    if (value == "false" || value == "0" || value == "no" || value == "off") {
        return false;
    }
    throw ConfigError("Preference '" + key + "' must be true or false (got '" + raw + "')");
}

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

std::optional<int> parse_optional_rating(const std::string& raw, const std::string& key) {
    const auto normalized = normalize_tag(raw);
    if (normalized.empty() || normalized == "none" || normalized == "unset" ||
        normalized == "null") {
        return std::nullopt;
    }
    return parse_int(raw, key);
}

std::string format_double(double value) {
    std::ostringstream out;
    out << value;
    return out.str();
}

} // namespace

std::vector<std::string> preference_keys() {
    return {
        "default_limit",
        "target_solve_probability",
        "revisit_cooldown_days",
        "allow_recently_attempted",
        "hide_tags",
        "min_rating",
        "max_rating",
        "include_tags",
        "exclude_tags",
    };
}

std::string preference_value_string(const UserPreferences& prefs, const std::string& key) {
    if (key == "default_limit") {
        return std::to_string(prefs.default_limit);
    }
    if (key == "target_solve_probability") {
        return format_double(prefs.target_solve_probability);
    }
    if (key == "revisit_cooldown_days") {
        return std::to_string(prefs.revisit_cooldown_days);
    }
    if (key == "allow_recently_attempted") {
        return prefs.allow_recently_attempted ? "true" : "false";
    }
    if (key == "hide_tags") {
        return prefs.hide_tags ? "true" : "false";
    }
    if (key == "min_rating") {
        return prefs.min_rating ? std::to_string(*prefs.min_rating) : "unset";
    }
    if (key == "max_rating") {
        return prefs.max_rating ? std::to_string(*prefs.max_rating) : "unset";
    }
    if (key == "include_tags") {
        return join_tags(prefs.include_tags);
    }
    if (key == "exclude_tags") {
        return join_tags(prefs.exclude_tags);
    }
    throw ConfigError("Unknown preference '" + key + "'");
}

void set_preference_value(
    UserPreferences& prefs,
    const std::string& key,
    const std::string& value
) {
    if (key == "default_limit" || key == "limit") {
        prefs.default_limit = parse_int(value, key);
    } else if (key == "target_solve_probability") {
        prefs.target_solve_probability = parse_double(value, key);
    } else if (key == "revisit_cooldown_days") {
        prefs.revisit_cooldown_days = parse_int(value, key);
    } else if (key == "allow_recently_attempted") {
        prefs.allow_recently_attempted = parse_bool(value, key);
    } else if (key == "hide_tags") {
        prefs.hide_tags = parse_bool(value, key);
    } else if (key == "min_rating") {
        prefs.min_rating = parse_optional_rating(value, key);
    } else if (key == "max_rating") {
        prefs.max_rating = parse_optional_rating(value, key);
    } else if (key == "include_tags") {
        prefs.include_tags = split_tags(value);
    } else if (key == "exclude_tags") {
        prefs.exclude_tags = split_tags(value);
    } else {
        throw ConfigError(
            "Unknown preference '" + key +
            "'. Valid keys: default_limit, target_solve_probability, "
            "revisit_cooldown_days, allow_recently_attempted, hide_tags, min_rating, "
            "max_rating, include_tags, exclude_tags"
        );
    }
}

} // namespace cfrc
