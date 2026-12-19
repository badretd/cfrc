// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "cfrc/domain/session.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cfrc {

struct ProblemDetection {
    ProblemRef problem;
    std::string source;      // "url", "filename", "submission", "inferred"
    std::string confidence;  // "high", "medium", "low"
    std::string reason;

    bool operator==(const ProblemDetection&) const = default;
};

/// Detects a Codeforces problem from a file header comment/URL in the first bytes.
std::optional<ProblemDetection> detect_problem_from_header(std::string_view content);

/// Detects a Codeforces problem from a file path/filename (e.g. 1873E.cpp,
/// 1873_E.py, 1873-E.cpp, 1873/E.cpp, cf_1873E.cpp).
std::optional<ProblemDetection> detect_problem_from_path(const std::string& path);

/// Returns the problem a scratchpad event belongs to, given chronological
/// submissions: the first submission at/after the event, or the last submission
/// when the event happens after all submissions.
std::optional<ProblemRef> problem_for_scratchpad_event(
    std::int64_t event_ts,
    const std::vector<std::pair<std::int64_t, ProblemRef>>& submissions
);

} // namespace cfrc
