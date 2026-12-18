// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "cfrc/domain/data.hpp"
#include "cfrc/domain/rating.hpp"
#include "cfrc/domain/recommendation.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace cfrc {

/// Builds a user profile from rating history, submissions and the problem catalog.
UserProfile build_user_profile(
    const std::string& handle,
    const std::vector<RatingChange>& rating_history,
    const std::vector<Submission>& submissions,
    const std::vector<Problem>& problems,
    const std::optional<int>& fallback_rating = std::nullopt
);

} // namespace cfrc
