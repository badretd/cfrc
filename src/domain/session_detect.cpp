// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#include "cfrc/domain/session_detect.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <string>

namespace cfrc {

namespace {

bool is_digit(char ch) {
    return ch >= '0' && ch <= '9';
}

bool is_alpha(char ch) {
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z');
}

std::string upper_ascii(std::string value) {
    for (char& ch : value) {
        ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    }
    return value;
}

std::string lower_ascii(std::string value) {
    for (char& ch : value) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return value;
}

std::optional<ProblemRef> parse_contest_index(const std::string& contest_text, const std::string& index_text) {
    if (contest_text.empty() || index_text.empty() || contest_text.size() > 6) {
        return std::nullopt;
    }
    int contest_id = 0;
    for (char ch : contest_text) {
        if (!is_digit(ch)) {
            return std::nullopt;
        }
        contest_id = contest_id * 10 + (ch - '0');
    }
    if (contest_id <= 0) {
        return std::nullopt;
    }
    std::string index = upper_ascii(index_text);
    if (index.empty() || index.size() > 2 || !is_alpha(index[0])) {
        return std::nullopt;
    }
    if (index.size() == 2 && !is_digit(index[1])) {
        return std::nullopt;
    }
    return ProblemRef{contest_id, index};
}

std::optional<ProblemRef> parse_stem_pattern(const std::string& stem) {
    // Normalize optional cf_ prefix.
    std::string candidate = lower_ascii(stem);
    if (candidate.size() > 3 && candidate[0] == 'c' && candidate[1] == 'f' &&
        (candidate[2] == '_' || candidate[2] == '-')) {
        candidate = candidate.substr(3);
    }
    std::size_t pos = 0;
    while (pos < candidate.size() && is_digit(candidate[pos])) {
        ++pos;
    }
    if (pos == 0 || pos >= candidate.size()) {
        return std::nullopt;
    }
    std::string contest = candidate.substr(0, pos);
    std::string rest = candidate.substr(pos);
    if (!rest.empty() && (rest[0] == '_' || rest[0] == '-')) {
        rest.erase(rest.begin());
    }
    return parse_contest_index(contest, rest);
}

std::optional<ProblemRef> parse_url_in_text(const std::string& text) {
    // Match codeforces.com/(contest|problemset/problem|gym)/<id>.../<index>
    const std::string lowered = lower_ascii(text);
    std::size_t search_from = 0;
    while (true) {
        const auto host = lowered.find("codeforces.com", search_from);
        if (host == std::string::npos) {
            return std::nullopt;
        }
        std::size_t pos = host + std::string("codeforces.com").size();
        if (pos < lowered.size() && lowered[pos] == '/') {
            ++pos;
        }
        if (lowered.compare(pos, 10, "problemset") == 0) {
            pos += 10;
            if (pos < lowered.size() && lowered[pos] == '/') {
                ++pos;
            }
            if (lowered.compare(pos, 7, "problem") == 0) {
                pos += 7;
            }
            if (pos < lowered.size() && lowered[pos] == '/') {
                ++pos;
            }
        } else if (lowered.compare(pos, 7, "contest") == 0) {
            pos += 7;
            if (pos < lowered.size() && lowered[pos] == '/') {
                ++pos;
            }
        } else if (lowered.compare(pos, 3, "gym") == 0) {
            pos += 3;
            if (pos < lowered.size() && lowered[pos] == '/') {
                ++pos;
            }
        } else {
            search_from = host + 1;
            continue;
        }
        const std::size_t contest_start = pos;
        while (pos < lowered.size() && is_digit(lowered[pos])) {
            ++pos;
        }
        if (pos == contest_start) {
            search_from = host + 1;
            continue;
        }
        const std::string contest = lowered.substr(contest_start, pos - contest_start);
        if (pos < lowered.size() && lowered[pos] == '/') {
            ++pos;
        }
        if (lowered.compare(pos, 7, "problem") == 0) {
            pos += 7;
            if (pos < lowered.size() && lowered[pos] == '/') {
                ++pos;
            }
        }
        if (pos >= lowered.size() || !is_alpha(lowered[pos])) {
            search_from = host + 1;
            continue;
        }
        const std::size_t index_start = pos;
        ++pos;
        if (pos < lowered.size() && is_digit(lowered[pos])) {
            ++pos;
        }
        std::string index = lowered.substr(index_start, pos - index_start);
        // Stop at URL separator characters.
        const std::size_t end_index = index.find_first_of("?#&/) \t\r\n\"'<>");
        if (end_index != std::string::npos) {
            index = index.substr(0, end_index);
        }
        if (auto ref = parse_contest_index(contest, index)) {
            return ref;
        }
        search_from = host + 1;
    }
}

} // namespace

std::optional<ProblemDetection> detect_problem_from_header(std::string_view content) {
    const std::size_t limit = std::min<std::size_t>(content.size(), 4096);
    const std::string header(content.substr(0, limit));
    if (auto ref = parse_url_in_text(header)) {
        ProblemDetection detection;
        detection.problem = *ref;
        detection.source = "url";
        detection.confidence = "high";
        detection.reason = "Codeforces URL/header reference";
        return detection;
    }

    // Comment forms: // CF 1873E, # CF_1873E, // codeforces 1873 E? Keep CF token.
    const std::string lowered = lower_ascii(header);
    std::size_t search_from = 0;
    while (true) {
        const auto cf = lowered.find("cf", search_from);
        if (cf == std::string::npos) {
            break;
        }
        if (cf > 0 && (is_alpha(lowered[cf - 1]) || is_digit(lowered[cf - 1]))) {
            search_from = cf + 2;
            continue;
        }
        std::size_t pos = cf + 2;
        if (pos < lowered.size() && (lowered[pos] == ' ' || lowered[pos] == '_' ||
                                     lowered[pos] == '-' || lowered[pos] == ':')) {
            ++pos;
        }
        const std::size_t digits_start = pos;
        while (pos < lowered.size() && is_digit(lowered[pos])) {
            ++pos;
        }
        if (pos == digits_start) {
            search_from = cf + 2;
            continue;
        }
        std::string contest = lowered.substr(digits_start, pos - digits_start);
        if (pos < lowered.size() && (lowered[pos] == ' ' || lowered[pos] == '_' ||
                                     lowered[pos] == '-' || lowered[pos] == '/')) {
            ++pos;
        }
        if (pos >= lowered.size() || !is_alpha(lowered[pos])) {
            search_from = cf + 2;
            continue;
        }
        const std::size_t index_start = pos;
        ++pos;
        if (pos < lowered.size() && is_digit(lowered[pos])) {
            ++pos;
        }
        std::string index = lowered.substr(index_start, pos - index_start);
        if (pos < lowered.size() && (is_alpha(lowered[pos]) || is_digit(lowered[pos]))) {
            search_from = cf + 2;
            continue;
        }
        if (auto ref = parse_contest_index(contest, index)) {
            ProblemDetection detection;
            detection.problem = *ref;
            detection.source = "url";
            detection.confidence = "high";
            detection.reason = "CF header reference";
            return detection;
        }
        search_from = cf + 2;
    }
    return std::nullopt;
}

std::optional<ProblemDetection> detect_problem_from_path(const std::string& path) {
    const std::filesystem::path fs_path(path);
    const std::string stem = fs_path.stem().string();
    if (auto ref = parse_stem_pattern(stem)) {
        ProblemDetection detection;
        detection.problem = *ref;
        detection.source = "filename";
        detection.confidence = "medium";
        detection.reason = "Filename pattern";
        return detection;
    }
    // Directory-style layout: <dir>/<contest>/<index>.<ext>
    const std::filesystem::path parent = fs_path.parent_path();
    const std::string parent_name = parent.filename().string();
    if (!parent_name.empty() && !stem.empty()) {
        if (auto ref = parse_contest_index(parent_name, upper_ascii(stem))) {
            ProblemDetection detection;
            detection.problem = *ref;
            detection.source = "filename";
            detection.confidence = "medium";
            detection.reason = "Path pattern";
            return detection;
        }
    }
    return std::nullopt;
}

std::optional<ProblemRef> problem_for_scratchpad_event(
    std::int64_t event_ts,
    const std::vector<std::pair<std::int64_t, ProblemRef>>& submissions
) {
    if (submissions.empty()) {
        return std::nullopt;
    }
    auto sorted = submissions;
    std::stable_sort(sorted.begin(), sorted.end(), [](const auto& lhs, const auto& rhs) {
        return lhs.first < rhs.first;
    });
    for (const auto& [ts, problem] : sorted) {
        if (ts >= event_ts) {
            return problem;
        }
    }
    return sorted.back().second;
}

} // namespace cfrc
