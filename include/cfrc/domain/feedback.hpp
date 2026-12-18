// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace cfrc {

enum class FeedbackKind {
    Skip,
    TooEasy,
    TooHard,
    Interested,
};

std::string feedback_to_string(FeedbackKind kind);
std::optional<FeedbackKind> parse_feedback_kind(std::string_view value);

struct FeedbackEntry {
    std::string handle;
    int contest_id = 0;
    std::string problem_index;
    FeedbackKind kind = FeedbackKind::Skip;
    std::int64_t created_at = 0;

    std::string problem_key() const {
        return std::to_string(contest_id) + "/" + problem_index;
    }

    bool operator==(const FeedbackEntry&) const = default;
};

} // namespace cfrc
