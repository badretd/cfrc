// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "cfrc/domain/rating.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace cfrc {

struct RatingCacheEntry {
    std::string handle;
    std::string api_url;
    std::int64_t fetched_at = 0;
    std::vector<RatingChange> contests;
};

/// Resolves the local cache directory.
/// Precedence: CFRC_CACHE_DIR, XDG_CACHE_HOME / LOCALAPPDATA, HOME, fallback.
std::filesystem::path resolve_cache_dir();

std::filesystem::path rating_cache_path(
    const std::string& handle,
    const std::filesystem::path& cache_dir = {}
);

std::optional<RatingCacheEntry> load_rating_cache(
    const std::string& handle,
    const std::filesystem::path& cache_dir = {}
);

void save_rating_cache(
    const RatingCacheEntry& entry,
    const std::filesystem::path& cache_dir = {}
);

std::int64_t unix_now();

} // namespace cfrc
