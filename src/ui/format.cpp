// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#include "cfrc/ui/format.hpp"

#include "cfrc/domain/preferences.hpp"

#include <algorithm>
#include <cctype>

namespace cfrc::ui {

namespace {

std::string to_lower(std::string value) {
    for (char& ch : value) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return value;
}

std::string trim_text(std::string value) {
    const auto first = value.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        return {};
    }
    const auto last = value.find_last_not_of(" \t\r\n");
    return value.substr(first, last - first + 1);
}

} // namespace

std::string format_delta(int delta) {
    if (delta > 0) {
        return "+" + std::to_string(delta);
    }
    return std::to_string(delta);
}

std::string pad_right(std::string value, std::size_t width) {
    if (value.size() < width) {
        value.append(width - value.size(), ' ');
    }
    return value;
}

std::string pad_left(std::string value, std::size_t width) {
    if (value.size() < width) {
        value.insert(0, width - value.size(), ' ');
    }
    return value;
}

std::string truncate_text(std::string value, std::size_t width) {
    if (value.size() <= width) {
        return value;
    }
    if (width <= 3) {
        return value.substr(0, width);
    }
    return value.substr(0, width - 3) + "...";
}

std::vector<std::string> redact_tag_reasons(
    const std::vector<std::string>& reasons,
    const std::vector<std::string>& tags
) {
    std::vector<std::string> normalized_tags;
    normalized_tags.reserve(tags.size());
    for (const auto& tag : tags) {
        auto normalized = normalize_tag(tag);
        if (!normalized.empty()) {
            normalized_tags.push_back(std::move(normalized));
        }
    }
    std::sort(normalized_tags.begin(), normalized_tags.end(), [](const auto& lhs, const auto& rhs) {
        return lhs.size() > rhs.size();
    });

    std::vector<std::string> result;
    result.reserve(reasons.size());
    for (const auto& reason : reasons) {
        std::string sanitized = reason;
        const std::string variety_prefix = "adds variety in: ";
        if (sanitized.rfind(variety_prefix, 0) == 0) {
            sanitized.replace(0, variety_prefix.size(), "adds variety: ");
        }
        for (const auto& tag : normalized_tags) {
            while (true) {
                const std::string lowered = to_lower(sanitized);
                const auto pos = lowered.find(tag);
                if (pos == std::string::npos) {
                    break;
                }
                sanitized.erase(pos, tag.size());
            }
        }
        sanitized = trim_text(sanitized);
        while (sanitized.find("  ") != std::string::npos) {
            sanitized.replace(sanitized.find("  "), 2, " ");
        }
        if (sanitized.find(": (") != std::string::npos) {
            sanitized.replace(sanitized.find(": ("), 3, " (");
        }
        if (!sanitized.empty() && sanitized.back() == ':') {
            sanitized.pop_back();
            sanitized = trim_text(sanitized);
        }
        if (!sanitized.empty()) {
            result.push_back(std::move(sanitized));
        }
    }
    return result;
}

} // namespace cfrc::ui
