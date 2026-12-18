// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#include "cfrc/services/feedback_service.hpp"

#include "cfrc/infra/cache.hpp"
#include "cfrc/infra/config.hpp"
#include "cfrc/infra/database.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace cfrc {

void submit_feedback(
    const std::string& handle,
    int contest_id,
    const std::string& problem_index,
    FeedbackKind kind,
    std::int64_t created_at
) {
    if (handle.empty()) {
        throw ConfigError("Cannot submit feedback: handle is empty");
    }
    if (contest_id <= 0 || problem_index.empty()) {
        throw ConfigError("Cannot submit feedback: invalid problem identifier");
    }

    CacheDatabase database;
    FeedbackEntry entry;
    entry.handle = handle;
    entry.contest_id = contest_id;
    entry.problem_index = problem_index;
    entry.kind = kind;
    entry.created_at = created_at > 0 ? created_at : unix_now();
    database.set_feedback(entry);
}

std::vector<FeedbackEntry> list_feedback(const std::string& handle) {
    CacheDatabase database;
    return database.load_feedback(handle);
}

bool clear_feedback(
    const std::string& handle,
    int contest_id,
    const std::string& problem_index
) {
    CacheDatabase database;
    return database.remove_feedback(handle, contest_id, problem_index);
}

void clear_all_feedback(const std::string& handle) {
    CacheDatabase database;
    database.clear_feedback(handle);
}

} // namespace cfrc
