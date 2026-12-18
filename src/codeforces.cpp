#include "cfrc/codeforces.hpp"

#include <cpr/cpr.h>
#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <chrono>
#include <string>

namespace cfrc {

namespace {

std::string user_info_url(const std::string& api_url) {
    std::string base = api_url;
    while (!base.empty() && base.back() == '/') {
        base.pop_back();
    }
    return base + "/api/user.info";
}

} // namespace

std::optional<int> fetch_user_rating(
    const std::string& api_url,
    const std::string& handle,
    int timeout_seconds,
    int retries
) {
    if (handle.empty()) {
        throw CodeforcesApiError("Cannot fetch Codeforces rating: handle is empty");
    }

    const auto url = user_info_url(api_url);
    const int attempts = std::max(1, retries + 1);
    std::string last_error;

    for (int attempt = 1; attempt <= attempts; ++attempt) {
        spdlog::debug(
            "Fetching Codeforces user info for '{}' from {} (attempt {}/{})",
            handle,
            url,
            attempt,
            attempts
        );

        const cpr::Response response = cpr::Get(
            cpr::Url{url},
            cpr::Parameters{{"handles", handle}},
            cpr::Timeout{std::chrono::seconds(timeout_seconds)}
        );

        if (response.error.code != cpr::ErrorCode::OK || response.status_code == 0) {
            last_error = "HTTP request failed: " + response.error.message;
            spdlog::debug("Codeforces API request failed: {}", last_error);
            continue;
        }

        if (response.status_code == 429 || response.status_code >= 500) {
            last_error = "Codeforces API returned HTTP " + std::to_string(response.status_code);
            spdlog::debug("{}; retrying if attempts remain", last_error);
            continue;
        }

        if (response.status_code != 200) {
            throw CodeforcesApiError(
                "Codeforces API returned HTTP " + std::to_string(response.status_code) +
                " for handle '" + handle + "'"
            );
        }

        nlohmann::json data;
        try {
            data = nlohmann::json::parse(response.text);
        } catch (const nlohmann::json::parse_error& err) {
            throw CodeforcesApiError(
                "Invalid JSON from Codeforces API while fetching '" + handle + "': " + err.what()
            );
        }

        if (data.value("status", "") != "OK") {
            const std::string comment = data.value("comment", "unknown error");
            throw CodeforcesApiError(
                "Codeforces API error for handle '" + handle + "': " + comment
            );
        }

        if (!data.contains("result") || !data["result"].is_array() || data["result"].empty()) {
            throw CodeforcesApiError(
                "Codeforces API returned no user data for handle '" + handle + "'"
            );
        }

        const auto& user = data["result"][0];
        if (!user.is_object()) {
            throw CodeforcesApiError(
                "Codeforces API returned an invalid user record for handle '" + handle + "'"
            );
        }

        if (!user.contains("rating") || user["rating"].is_null()) {
            spdlog::warn("Codeforces user '{}' is unrated; no rating to store", handle);
            return std::nullopt;
        }

        if (!user["rating"].is_number_integer()) {
            throw CodeforcesApiError(
                "Codeforces API returned a non-integer rating for handle '" + handle + "'"
            );
        }

        return user["rating"].get<int>();
    }

    throw CodeforcesApiError(
        "Failed to fetch Codeforces user info for '" + handle + "' after " +
        std::to_string(attempts) + " attempt(s): " + last_error
    );
}

} // namespace cfrc
