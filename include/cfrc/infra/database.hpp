#pragma once

#include "cfrc/domain/data.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace cfrc {

class DatabaseError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

struct SyncState {
    std::string api_url;
    std::int64_t fetched_at = 0;
    std::size_t item_count = 0;
};

/// Resolves the SQLite cache database path inside the cache directory.
std::filesystem::path cache_database_path();

class CacheDatabase {
public:
    explicit CacheDatabase(const std::filesystem::path& path = cache_database_path());
    ~CacheDatabase();

    CacheDatabase(const CacheDatabase&) = delete;
    CacheDatabase& operator=(const CacheDatabase&) = delete;
    CacheDatabase(CacheDatabase&&) = delete;
    CacheDatabase& operator=(CacheDatabase&&) = delete;

    /// Replaces the full problem catalog atomically and updates sync metadata.
    void replace_problems(
        const std::vector<Problem>& problems,
        const std::string& api_url,
        std::int64_t fetched_at
    );

    std::vector<Problem> load_problems() const;

    /// Replaces all submissions for `handle` atomically and updates sync metadata.
    void replace_submissions(
        const std::string& handle,
        const std::vector<Submission>& submissions,
        const std::string& api_url,
        std::int64_t fetched_at
    );

    std::vector<Submission> load_submissions(const std::string& handle) const;

    std::optional<SyncState> get_sync_state(
        const std::string& resource,
        const std::string& scope = ""
    ) const;

private:
    struct Impl;
    Impl* impl_ = nullptr;
};

} // namespace cfrc
