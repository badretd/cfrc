// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#include "cfrc/domain/feedback.hpp"

#include "cfrc/domain/preferences.hpp"

namespace cfrc {

std::string feedback_to_string(FeedbackKind kind) {
    switch (kind) {
        case FeedbackKind::Skip:
            return "skip";
        case FeedbackKind::TooEasy:
            return "too_easy";
        case FeedbackKind::TooHard:
            return "too_hard";
        case FeedbackKind::Interested:
            return "interested";
    }
    return "skip";
}

std::optional<FeedbackKind> parse_feedback_kind(std::string_view value) {
    const std::string normalized = normalize_tag(std::string(value));
    if (normalized == "skip" || normalized == "dismiss") {
        return FeedbackKind::Skip;
    }
    if (normalized == "too_easy" || normalized == "too-easy" || normalized == "easy") {
        return FeedbackKind::TooEasy;
    }
    if (normalized == "too_hard" || normalized == "too-hard" || normalized == "hard") {
        return FeedbackKind::TooHard;
    }
    if (normalized == "interested" || normalized == "interest") {
        return FeedbackKind::Interested;
    }
    return std::nullopt;
}

} // namespace cfrc
