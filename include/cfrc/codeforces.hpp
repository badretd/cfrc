#pragma once

#include <optional>
#include <stdexcept>
#include <string>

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

} // namespace cfrc
