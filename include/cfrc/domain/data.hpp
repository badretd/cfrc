// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace cfrc {

struct Problem {
    int contest_id = 0;
    std::string index;
    std::string name;
    std::optional<int> rating;
    std::vector<std::string> tags;
    int solved_count = 0;

    std::string key() const {
        return std::to_string(contest_id) + "/" + index;
    }

    bool operator==(const Problem&) const = default;
};

struct Submission {
    int id = 0;
    int contest_id = 0;
    std::string problem_index;
    std::string verdict;
    std::int64_t creation_time_seconds = 0;

    bool solved() const noexcept { return verdict == "OK"; }
    bool operator==(const Submission&) const = default;
};

} // namespace cfrc
