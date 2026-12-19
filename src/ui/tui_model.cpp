// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#include "cfrc/ui/tui_model.hpp"

#include "cfrc/domain/preferences.hpp"

#include <algorithm>
#include <cstddef>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace cfrc::ui {

void clamp_list(TuiListState& state, std::size_t item_count, int visible_rows) {
    const int visible = std::max(1, visible_rows);
    if (item_count == 0) {
        state.selected = 0;
        state.scroll = 0;
        return;
    }

    const int count = static_cast<int>(item_count);
    state.selected = std::clamp(state.selected, 0, count - 1);
    if (state.selected < state.scroll) {
        state.scroll = state.selected;
    }
    if (state.selected >= state.scroll + visible) {
        state.scroll = state.selected - visible + 1;
    }
    const int max_scroll = std::max(0, count - visible);
    state.scroll = std::clamp(state.scroll, 0, max_scroll);
}

void move_list(TuiListState& state, std::size_t item_count, int visible_rows, int delta) {
    if (item_count == 0) {
        state.selected = 0;
        state.scroll = 0;
        return;
    }
    clamp_list(state, item_count, visible_rows);
    const int count = static_cast<int>(item_count);
    state.selected = std::clamp(state.selected + delta, 0, count - 1);
    clamp_list(state, item_count, visible_rows);
}

int next_tab(int current, int delta, int tab_count) {
    if (tab_count <= 0) {
        return 0;
    }
    int next = (current + delta) % tab_count;
    if (next < 0) {
        next += tab_count;
    }
    return next;
}

std::string problem_filter_name(ProblemFilter filter) {
    switch (filter) {
        case ProblemFilter::All:
            return "all";
        case ProblemFilter::Unsolved:
            return "unsolved";
        case ProblemFilter::Solved:
            return "solved";
        case ProblemFilter::Attempted:
            return "attempted";
    }
    return "all";
}

ProblemFilter next_problem_filter(ProblemFilter filter) {
    switch (filter) {
        case ProblemFilter::All:
            return ProblemFilter::Unsolved;
        case ProblemFilter::Unsolved:
            return ProblemFilter::Solved;
        case ProblemFilter::Solved:
            return ProblemFilter::Attempted;
        case ProblemFilter::Attempted:
            return ProblemFilter::All;
    }
    return ProblemFilter::All;
}

bool problem_matches(
    const Problem& problem,
    const std::unordered_set<std::string>& solved_keys,
    const std::unordered_map<std::string, int>& attempt_counts,
    ProblemFilter filter,
    const std::string& query
) {
    const std::string key = problem.key();
    const bool solved = solved_keys.contains(key);
    const auto attempt_it = attempt_counts.find(key);
    const bool attempted = attempt_it != attempt_counts.end() && attempt_it->second > 0;

    switch (filter) {
        case ProblemFilter::All:
            break;
        case ProblemFilter::Unsolved:
            if (solved) {
                return false;
            }
            break;
        case ProblemFilter::Solved:
            if (!solved) {
                return false;
            }
            break;
        case ProblemFilter::Attempted:
            if (!attempted) {
                return false;
            }
            break;
    }

    const std::string needle = normalize_tag(query);
    if (needle.empty()) {
        return true;
    }

    const std::string id = std::to_string(problem.contest_id) + problem.index;
    if (normalize_tag(id).find(needle) != std::string::npos) {
        return true;
    }
    if (normalize_tag(problem.name).find(needle) != std::string::npos) {
        return true;
    }
    for (const auto& tag : problem.tags) {
        if (normalize_tag(tag).find(needle) != std::string::npos) {
            return true;
        }
    }
    return false;
}

std::vector<std::size_t> filter_problems(
    const std::vector<Problem>& problems,
    const std::unordered_set<std::string>& solved_keys,
    const std::unordered_map<std::string, int>& attempt_counts,
    ProblemFilter filter,
    const std::string& query
) {
    std::vector<std::size_t> result;
    result.reserve(problems.size());
    for (std::size_t i = 0; i < problems.size(); ++i) {
        if (problem_matches(problems[i], solved_keys, attempt_counts, filter, query)) {
            result.push_back(i);
        }
    }
    return result;
}

std::string submission_filter_name(SubmissionFilter filter) {
    switch (filter) {
        case SubmissionFilter::All:
            return "all";
        case SubmissionFilter::Solved:
            return "solved";
        case SubmissionFilter::Failed:
            return "failed";
    }
    return "all";
}

SubmissionFilter next_submission_filter(SubmissionFilter filter) {
    switch (filter) {
        case SubmissionFilter::All:
            return SubmissionFilter::Solved;
        case SubmissionFilter::Solved:
            return SubmissionFilter::Failed;
        case SubmissionFilter::Failed:
            return SubmissionFilter::All;
    }
    return SubmissionFilter::All;
}

bool submission_matches(const Submission& submission, SubmissionFilter filter) {
    switch (filter) {
        case SubmissionFilter::All:
            return true;
        case SubmissionFilter::Solved:
            return submission.solved();
        case SubmissionFilter::Failed:
            return !submission.solved();
    }
    return true;
}

std::vector<std::size_t> filter_submissions(
    const std::vector<Submission>& submissions,
    SubmissionFilter filter
) {
    std::vector<std::size_t> result;
    result.reserve(submissions.size());
    for (auto it = submissions.rbegin(); it != submissions.rend(); ++it) {
        if (submission_matches(*it, filter)) {
            result.push_back(
                static_cast<std::size_t>(std::distance(submissions.begin(), it.base()) - 1)
            );
        }
    }
    return result;
}

std::vector<TopicStat> compute_topic_stats(
    const std::vector<Submission>& submissions,
    const std::vector<Problem>& problems
) {
    std::unordered_map<std::string, const Problem*> problem_by_key;
    problem_by_key.reserve(problems.size());
    for (const auto& problem : problems) {
        problem_by_key.emplace(problem.key(), &problem);
    }

    struct ProblemOutcome {
        bool solved = false;
    };
    std::unordered_map<std::string, ProblemOutcome> outcomes;
    for (const auto& submission : submissions) {
        const std::string key =
            std::to_string(submission.contest_id) + "/" + submission.problem_index;
        auto& outcome = outcomes[key];
        if (submission.solved()) {
            outcome.solved = true;
        }
    }

    std::unordered_map<std::string, TopicStat> stats_by_tag;
    for (const auto& [key, outcome] : outcomes) {
        const auto problem_it = problem_by_key.find(key);
        if (problem_it == problem_by_key.end()) {
            continue;
        }
        for (const auto& tag : problem_it->second->tags) {
            auto& stat = stats_by_tag[tag];
            stat.tag = tag;
            stat.attempts += 1;
            if (outcome.solved) {
                stat.solved += 1;
            }
        }
    }

    std::vector<TopicStat> result;
    result.reserve(stats_by_tag.size());
    for (auto& [tag, stat] : stats_by_tag) {
        (void)tag;
        result.push_back(std::move(stat));
    }

    std::sort(result.begin(), result.end(), [](const TopicStat& lhs, const TopicStat& rhs) {
        const double lhs_ratio = lhs.attempts > 0
            ? static_cast<double>(lhs.solved) / static_cast<double>(lhs.attempts)
            : 1.0;
        const double rhs_ratio = rhs.attempts > 0
            ? static_cast<double>(rhs.solved) / static_cast<double>(rhs.attempts)
            : 1.0;
        if (lhs_ratio != rhs_ratio) {
            return lhs_ratio < rhs_ratio;
        }
        if (lhs.attempts != rhs.attempts) {
            return lhs.attempts > rhs.attempts;
        }
        return lhs.tag < rhs.tag;
    });

    return result;
}

int previous_snapshot_for_file(
    const std::vector<SessionSnapshot>& snapshots,
    int index
) {
    if (index <= 0 || index >= static_cast<int>(snapshots.size())) {
        return -1;
    }
    const auto& target = snapshots[static_cast<std::size_t>(index)];
    for (int i = index - 1; i >= 0; --i) {
        if (snapshots[static_cast<std::size_t>(i)].file_id == target.file_id) {
            return i;
        }
    }
    return -1;
}

} // namespace cfrc::ui
