// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#include "cfrc/infra/codeforces.hpp"

#include <cpr/cpr.h>
#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <chrono>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace cfrc {

namespace {

std::string api_method_url(const std::string& api_url, const std::string& method) {
    std::string base = api_url;
    while (!base.empty() && base.back() == '/') {
        base.pop_back();
    }
    return base + "/api/" + method;
}

nlohmann::json codeforces_get(
    const std::string& api_url,
    const std::string& method,
    const std::vector<std::pair<std::string, std::string>>& query,
    int timeout_seconds,
    int retries,
    const std::string& context
) {
    const auto url = api_method_url(api_url, method);
    const int attempts = std::max(1, retries + 1);
    std::string last_error;

    for (int attempt = 1; attempt <= attempts; ++attempt) {
        spdlog::debug(
            "Fetching {} from {} (attempt {}/{})",
            context,
            url,
            attempt,
            attempts
        );

        cpr::Parameters parameters;
        for (const auto& [key, value] : query) {
            parameters.Add(cpr::Parameter{key, value});
        }

        const cpr::Response response = cpr::Get(
            cpr::Url{url},
            parameters,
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
                " while fetching " + context
            );
        }

        nlohmann::json data;
        try {
            data = nlohmann::json::parse(response.text);
        } catch (const nlohmann::json::parse_error& err) {
            throw CodeforcesApiError(
                "Invalid JSON from Codeforces API while fetching " + context + ": " + err.what()
            );
        }

        if (!data.is_object() || data.value("status", "") != "OK") {
            const std::string comment = data.is_object()
                ? data.value("comment", "unknown error")
                : std::string("invalid response");
            throw CodeforcesApiError(
                "Codeforces API error while fetching " + context + ": " + comment
            );
        }

        if (!data.contains("result")) {
            throw CodeforcesApiError(
                "Codeforces API response missing result while fetching " + context
            );
        }

        return data;
    }

    throw CodeforcesApiError(
        "Failed to fetch " + context + " after " + std::to_string(attempts) +
        " attempt(s): " + last_error
    );
}

int required_int(const nlohmann::json& object, const char* key, const std::string& context) {
    if (!object.contains(key) || !object[key].is_number_integer()) {
        throw CodeforcesApiError(
            "Codeforces API returned an invalid '" + std::string(key) + "' in " + context
        );
    }
    return object[key].get<int>();
}

std::int64_t required_int64(const nlohmann::json& object, const char* key, const std::string& context) {
    if (!object.contains(key) || !object[key].is_number_integer()) {
        throw CodeforcesApiError(
            "Codeforces API returned an invalid '" + std::string(key) + "' in " + context
        );
    }
    return object[key].get<std::int64_t>();
}

std::string required_string(const nlohmann::json& object, const char* key, const std::string& context) {
    if (!object.contains(key) || !object[key].is_string()) {
        throw CodeforcesApiError(
            "Codeforces API returned an invalid '" + std::string(key) + "' in " + context
        );
    }
    return object[key].get<std::string>();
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

    const auto data = codeforces_get(
        api_url,
        "user.info",
        {{"handles", handle}},
        timeout_seconds,
        retries,
        "user info for '" + handle + "'"
    );

    if (!data["result"].is_array() || data["result"].empty()) {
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

std::vector<RatingChange> fetch_rating_history(
    const std::string& api_url,
    const std::string& handle,
    int timeout_seconds,
    int retries
) {
    if (handle.empty()) {
        throw CodeforcesApiError("Cannot fetch Codeforces rating history: handle is empty");
    }

    const std::string context = "rating history for '" + handle + "'";
    const auto data = codeforces_get(
        api_url,
        "user.rating",
        {{"handle", handle}},
        timeout_seconds,
        retries,
        context
    );

    if (!data["result"].is_array()) {
        throw CodeforcesApiError(
            "Codeforces API returned an invalid rating history for handle '" + handle + "'"
        );
    }

    std::vector<RatingChange> history;
    history.reserve(data["result"].size());
    for (const auto& item : data["result"]) {
        if (!item.is_object()) {
            throw CodeforcesApiError(
                "Codeforces API returned an invalid rating record for handle '" + handle + "'"
            );
        }
        RatingChange change;
        change.contest_id = required_int(item, "contestId", context);
        change.contest_name = required_string(item, "contestName", context);
        change.rank = required_int(item, "rank", context);
        change.update_time_seconds = required_int64(item, "ratingUpdateTimeSeconds", context);
        change.old_rating = required_int(item, "oldRating", context);
        change.new_rating = required_int(item, "newRating", context);
        history.push_back(std::move(change));
    }

    std::sort(history.begin(), history.end(), [](const RatingChange& lhs, const RatingChange& rhs) {
        if (lhs.update_time_seconds != rhs.update_time_seconds) {
            return lhs.update_time_seconds < rhs.update_time_seconds;
        }
        return lhs.contest_id < rhs.contest_id;
    });

    return history;
}

std::vector<Problem> fetch_problemset(
    const std::string& api_url,
    int timeout_seconds,
    int retries
) {
    const std::string context = "problem catalog";
    const auto data = codeforces_get(
        api_url,
        "problemset.problems",
        {},
        timeout_seconds,
        retries,
        context
    );

    if (!data["result"].is_object()) {
        throw CodeforcesApiError("Codeforces API returned an invalid problem catalog");
    }
    const auto& result = data["result"];
    if (!result.contains("problems") || !result["problems"].is_array()) {
        throw CodeforcesApiError("Codeforces API problem catalog is missing 'problems'");
    }

    std::vector<Problem> problems;
    problems.reserve(result["problems"].size());

    std::unordered_map<std::string, int> solved_counts;
    if (result.contains("problemStatistics") && result["problemStatistics"].is_array()) {
        for (const auto& item : result["problemStatistics"]) {
            if (!item.is_object()) {
                continue;
            }
            if (!item.contains("contestId") || !item["contestId"].is_number_integer() ||
                !item.contains("index") || !item["index"].is_string() ||
                !item.contains("solvedCount") || !item["solvedCount"].is_number_integer()) {
                continue;
            }
            const std::string key = std::to_string(item["contestId"].get<int>()) + "/" +
                item["index"].get<std::string>();
            solved_counts[key] = item["solvedCount"].get<int>();
        }
    }

    for (const auto& item : result["problems"]) {
        if (!item.is_object()) {
            throw CodeforcesApiError("Codeforces API returned an invalid problem record");
        }
        Problem problem;
        problem.contest_id = required_int(item, "contestId", context);
        problem.index = required_string(item, "index", context);
        problem.name = required_string(item, "name", context);

        if (item.contains("rating") && !item["rating"].is_null()) {
            if (!item["rating"].is_number_integer()) {
                throw CodeforcesApiError("Codeforces API returned a non-integer problem rating");
            }
            problem.rating = item["rating"].get<int>();
        }

        if (item.contains("tags")) {
            if (!item["tags"].is_array()) {
                throw CodeforcesApiError("Codeforces API returned invalid problem tags");
            }
            for (const auto& tag : item["tags"]) {
                if (!tag.is_string()) {
                    throw CodeforcesApiError("Codeforces API returned a non-string problem tag");
                }
                problem.tags.push_back(tag.get<std::string>());
            }
        }

        const auto stat_it = solved_counts.find(problem.key());
        if (stat_it != solved_counts.end()) {
            problem.solved_count = stat_it->second;
        }

        problems.push_back(std::move(problem));
    }

    return problems;
}

std::vector<Submission> fetch_user_submissions(
    const std::string& api_url,
    const std::string& handle,
    int timeout_seconds,
    int retries
) {
    if (handle.empty()) {
        throw CodeforcesApiError("Cannot fetch Codeforces submissions: handle is empty");
    }

    constexpr int kPageSize = 10000;
    constexpr int kMaxPages = 20;
    const std::string context = "submissions for '" + handle + "'";

    std::vector<Submission> submissions;
    for (int page = 0; page < kMaxPages; ++page) {
        const int from = page * kPageSize + 1;
        const auto data = codeforces_get(
            api_url,
            "user.status",
            {
                {"handle", handle},
                {"from", std::to_string(from)},
                {"count", std::to_string(kPageSize)},
            },
            timeout_seconds,
            retries,
            context
        );

        if (!data["result"].is_array()) {
            throw CodeforcesApiError(
                "Codeforces API returned an invalid submission list for handle '" + handle + "'"
            );
        }

        const auto& page_items = data["result"];
        for (const auto& item : page_items) {
            if (!item.is_object()) {
                throw CodeforcesApiError(
                    "Codeforces API returned an invalid submission for handle '" + handle + "'"
                );
            }
            if (!item.contains("problem") || !item["problem"].is_object()) {
                throw CodeforcesApiError(
                    "Codeforces API submission is missing problem data for handle '" + handle + "'"
                );
            }
            const auto& problem = item["problem"];

            Submission submission;
            submission.id = required_int(item, "id", context);
            submission.creation_time_seconds = required_int64(item, "creationTimeSeconds", context);

            if (problem.contains("contestId") && problem["contestId"].is_number_integer()) {
                submission.contest_id = problem["contestId"].get<int>();
            } else if (item.contains("contestId") && item["contestId"].is_number_integer()) {
                submission.contest_id = item["contestId"].get<int>();
            } else {
                throw CodeforcesApiError("Codeforces API submission is missing contestId");
            }

            submission.problem_index = required_string(problem, "index", context);
            if (item.contains("verdict") && item["verdict"].is_string()) {
                submission.verdict = item["verdict"].get<std::string>();
            } else {
                submission.verdict = "UNKNOWN";
            }
            submissions.push_back(std::move(submission));
        }

        if (page_items.size() < static_cast<std::size_t>(kPageSize)) {
            break;
        }
    }

    std::sort(submissions.begin(), submissions.end(),
        [](const Submission& lhs, const Submission& rhs) {
            if (lhs.creation_time_seconds != rhs.creation_time_seconds) {
                return lhs.creation_time_seconds < rhs.creation_time_seconds;
            }
            return lhs.id < rhs.id;
        });

    return submissions;
}

} // namespace cfrc
