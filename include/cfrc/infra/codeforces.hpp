// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "cfrc/domain/data.hpp"
#include "cfrc/domain/rating.hpp"

#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace cfrc {

class CodeforcesApiError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

/// Fetches the current rating for `handle` from the Codeforces API.
/// Returns std::nullopt when the user exists but is unrated.
std::optional<int> fetch_user_rating(
    const std::string& api_url,
    const std::string& handle,
    int timeout_seconds,
    int retries
);

/// Fetches the full rated contest history for `handle`, sorted chronologically.
std::vector<RatingChange> fetch_rating_history(
    const std::string& api_url,
    const std::string& handle,
    int timeout_seconds,
    int retries
);

/// Fetches the full Codeforces problem catalog.
std::vector<Problem> fetch_problemset(
    const std::string& api_url,
    int timeout_seconds,
    int retries
);

/// Fetches all submissions for `handle`, sorted oldest-first.
std::vector<Submission> fetch_user_submissions(
    const std::string& api_url,
    const std::string& handle,
    int timeout_seconds,
    int retries
);

} // namespace cfrc
