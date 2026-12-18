// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "cfrc/domain/feedback.hpp"

#include <string>
#include <vector>

namespace cfrc {

void submit_feedback(
    const std::string& handle,
    int contest_id,
    const std::string& problem_index,
    FeedbackKind kind,
    std::int64_t created_at = 0
);

std::vector<FeedbackEntry> list_feedback(const std::string& handle);

bool clear_feedback(
    const std::string& handle,
    int contest_id,
    const std::string& problem_index
);

void clear_all_feedback(const std::string& handle);

} // namespace cfrc
