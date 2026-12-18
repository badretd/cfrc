// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "cfrc/domain/data.hpp"

#include <cstddef>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace cfrc::ui {

constexpr int kTuiTabDashboard = 0;
constexpr int kTuiTabRating = 1;
constexpr int kTuiTabRecommendations = 2;
constexpr int kTuiTabProblems = 3;
constexpr int kTuiTabSubmissions = 4;
constexpr int kTuiTabSettings = 5;
constexpr int kTuiTabCount = 6;

struct TuiListState {
    int selected = 0;
    int scroll = 0;

    bool operator==(const TuiListState&) const = default;
};

void clamp_list(TuiListState& state, std::size_t item_count, int visible_rows);
void move_list(TuiListState& state, std::size_t item_count, int visible_rows, int delta);
int next_tab(int current, int delta, int tab_count = kTuiTabCount);

enum class ProblemFilter {
    All,
    Unsolved,
    Solved,
    Attempted,
};

std::string problem_filter_name(ProblemFilter filter);
ProblemFilter next_problem_filter(ProblemFilter filter);

bool problem_matches(
    const Problem& problem,
    const std::unordered_set<std::string>& solved_keys,
    const std::unordered_map<std::string, int>& attempt_counts,
    ProblemFilter filter,
    const std::string& query
);

std::vector<std::size_t> filter_problems(
    const std::vector<Problem>& problems,
    const std::unordered_set<std::string>& solved_keys,
    const std::unordered_map<std::string, int>& attempt_counts,
    ProblemFilter filter,
    const std::string& query
);

enum class SubmissionFilter {
    All,
    Solved,
    Failed,
};

std::string submission_filter_name(SubmissionFilter filter);
SubmissionFilter next_submission_filter(SubmissionFilter filter);

bool submission_matches(const Submission& submission, SubmissionFilter filter);

/// Returns indices into `submissions`, newest first.
std::vector<std::size_t> filter_submissions(
    const std::vector<Submission>& submissions,
    SubmissionFilter filter
);

struct TopicStat {
    std::string tag;
    int attempts = 0;
    int solved = 0;

    bool operator==(const TopicStat&) const = default;
};

/// Computes per-tag distinct-problem attempt/solve stats, weakest first.
std::vector<TopicStat> compute_topic_stats(
    const std::vector<Submission>& submissions,
    const std::vector<Problem>& problems
);

} // namespace cfrc::ui
