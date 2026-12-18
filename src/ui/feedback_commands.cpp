// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#include "cfrc/ui/commands.hpp"

#include "cfrc/domain/feedback.hpp"
#include "cfrc/domain/preferences.hpp"
#include "cfrc/domain/rating.hpp"
#include "cfrc/infra/config.hpp"
#include "cfrc/infra/database.hpp"
#include "cfrc/services/feedback_service.hpp"

#include <nlohmann/json.hpp>

#include <charconv>
#include <cctype>
#include <iostream>
#include <string>
#include <unordered_map>
#include <vector>

namespace cfrc {

namespace {

struct ProblemRef {
    int contest_id = 0;
    std::string index;
};

ProblemRef parse_problem_ref(const std::string& raw) {
    const auto first = raw.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        throw ConfigError("Problem identifier must not be empty");
    }
    const auto last = raw.find_last_not_of(" \t\r\n");
    const std::string normalized = raw.substr(first, last - first + 1);

    std::size_t pos = 0;
    while (pos < normalized.size() && normalized[pos] >= '0' && normalized[pos] <= '9') {
        ++pos;
    }
    if (pos == 0) {
        throw ConfigError(
            "Invalid problem identifier '" + raw + "'. Expected format like 1873E or 1873/E"
        );
    }

    int contest_id = 0;
    const auto [ptr, ec] = std::from_chars(normalized.data(), normalized.data() + pos, contest_id);
    if (ec != std::errc{} || ptr != normalized.data() + pos || contest_id <= 0) {
        throw ConfigError("Invalid contest id in problem identifier '" + raw + "'");
    }

    std::string index = normalized.substr(pos);
    if (!index.empty() && index.front() == '/') {
        index.erase(index.begin());
    }
    if (index.empty()) {
        throw ConfigError("Missing problem index in identifier '" + raw + "'");
    }
    for (char& ch : index) {
        if (ch >= 'a' && ch <= 'z') {
            ch = static_cast<char>(ch - 'a' + 'A');
        }
    }

    return ProblemRef{contest_id, index};
}

const char* feedback_action_help() {
    return "Action: list, set <problem> <kind>, clear <problem>, clear --all";
}

} // namespace

void setup_feedback_command(CLI::App& app, const GlobalOptions& global_opts) {
    struct FeedbackCliOptions {
        std::string handle;
        std::string action = "list";
        std::string problem;
        std::string kind;
        bool all = false;
    };
    auto opts = std::make_shared<FeedbackCliOptions>();

    auto* sub = app.add_subcommand("feedback", "Manage feedback for recommended problems");
    sub->fallthrough();
    sub->add_option("-u,--handle", opts->handle, "Codeforces handle (defaults to config)");
    sub->add_option("action", opts->action, feedback_action_help())->default_val("list");
    sub->add_option("problem", opts->problem, "Problem identifier like 1873E or 1873/E");
    sub->add_option("kind", opts->kind, "Feedback: skip, too_easy, too_hard, interested");
    sub->add_flag("--all", opts->all, "Clear all feedback (with clear action)");

    sub->callback([opts, &global_opts]() {
        const Config& cfg = global_opts.get_config();
        const std::string handle = !opts->handle.empty()
            ? opts->handle
            : cfg.handle.value_or("");
        if (handle.empty()) {
            throw ConfigError(
                "No Codeforces handle configured. Run `cfrc init -u <handle>` or pass --handle."
            );
        }

        std::string action = normalize_tag(opts->action);
        std::string problem_arg = opts->problem;
        std::string kind_arg = opts->kind;

        // Allow shorthand: `cfrc feedback 1873E skip`
        if (action != "list" && action != "show" && action != "set" && action != "add" &&
            action != "clear" && action != "remove" && problem_arg.empty() &&
            !kind_arg.empty()) {
            problem_arg = opts->action;
            kind_arg = opts->problem;
            action = "set";
        }

        if (action == "list" || action == "show") {
            const auto entries = list_feedback(handle);
            if (global_opts.json) {
                nlohmann::json output;
                output["handle"] = handle;
                output["feedback"] = nlohmann::json::array();
                for (const auto& entry : entries) {
                    output["feedback"].push_back({
                        {"contest_id", entry.contest_id},
                        {"index", entry.problem_index},
                        {"problem", std::to_string(entry.contest_id) + entry.problem_index},
                        {"kind", feedback_to_string(entry.kind)},
                        {"created_at", entry.created_at},
                    });
                }
                std::cout << output.dump(2) << '\n';
                return;
            }

            if (entries.empty()) {
                std::cout << "No feedback recorded for '" << handle << "'.\n";
                return;
            }
            std::cout << "Feedback for " << handle << ":\n";
            for (const auto& entry : entries) {
                std::cout << "  " << entry.contest_id << entry.problem_index
                          << "  " << feedback_to_string(entry.kind)
                          << "  " << format_contest_date(entry.created_at) << '\n';
            }
            return;
        }

        if (action == "set" || action == "add") {
            if (problem_arg.empty() || kind_arg.empty()) {
                throw ConfigError("Usage: cfrc feedback set <problem> <kind>");
            }
            const auto ref = parse_problem_ref(problem_arg);
            const auto kind = parse_feedback_kind(kind_arg);
            if (!kind) {
                throw ConfigError(
                    "Unknown feedback kind '" + kind_arg +
                    "'. Valid kinds: skip, too_easy, too_hard, interested"
                );
            }
            submit_feedback(handle, ref.contest_id, ref.index, *kind);
            if (global_opts.json) {
                std::cout << nlohmann::json{
                    {"handle", handle},
                    {"contest_id", ref.contest_id},
                    {"index", ref.index},
                    {"kind", feedback_to_string(*kind)},
                }.dump(2) << '\n';
            } else {
                std::cout << "Recorded feedback '" << feedback_to_string(*kind)
                          << "' for " << ref.contest_id << ref.index << ".\n";
            }
            return;
        }

        if (action == "clear" || action == "remove") {
            if (opts->all) {
                clear_all_feedback(handle);
                if (global_opts.json) {
                    std::cout << nlohmann::json{
                        {"handle", handle},
                        {"cleared", "all"},
                    }.dump(2) << '\n';
                } else {
                    std::cout << "Cleared all feedback for '" << handle << "'.\n";
                }
                return;
            }
            if (problem_arg.empty()) {
                throw ConfigError("Usage: cfrc feedback clear <problem> or cfrc feedback clear --all");
            }
            const auto ref = parse_problem_ref(problem_arg);
            const bool removed = clear_feedback(handle, ref.contest_id, ref.index);
            if (global_opts.json) {
                std::cout << nlohmann::json{
                    {"handle", handle},
                    {"contest_id", ref.contest_id},
                    {"index", ref.index},
                    {"removed", removed},
                }.dump(2) << '\n';
            } else {
                std::cout << (removed ? "Cleared feedback for " : "No feedback found for ")
                          << ref.contest_id << ref.index << ".\n";
            }
            return;
        }

        throw ConfigError(
            "Unknown feedback action '" + opts->action + "'. " + feedback_action_help()
        );
    });
}

} // namespace cfrc
