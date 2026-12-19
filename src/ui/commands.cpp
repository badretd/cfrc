// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#include "cfrc/ui/commands.hpp"
#include "cfrc/ui/chart.hpp"
#include "cfrc/infra/codeforces.hpp"
#include "cfrc/domain/rating.hpp"
#include "cfrc/domain/recommendation.hpp"
#include "cfrc/services/rating_service.hpp"
#include "cfrc/services/recommendation_service.hpp"
#include "cfrc/services/session_service.hpp"
#include "cfrc/services/sync_service.hpp"
#include "cfrc/ui/format.hpp"

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace cfrc {

namespace {

constexpr const char* kAnsiGreen = "\x1b[32m";
constexpr const char* kAnsiRed = "\x1b[31m";
constexpr const char* kAnsiBold = "\x1b[1m";
constexpr const char* kAnsiDim = "\x1b[2m";
constexpr const char* kAnsiReset = "\x1b[0m";

std::string colorize(const std::string& text, const char* color, bool enabled) {
  if (!enabled) {
    return text;
  }
  return std::string(color) + text + kAnsiReset;
}

std::string colorize_delta(int delta, bool enabled) {
  if (!enabled || delta == 0) {
    return ui::format_delta(delta);
  }
  return colorize(ui::format_delta(delta), delta > 0 ? kAnsiGreen : kAnsiRed, true);
}

void print_rating_table(const std::vector<RatingChange>& contests, bool use_color) {
  if (contests.empty()) {
    return;
  }

  const int width = std::clamp(terminal_width(80), 60, 140);
  const int contest_width = std::clamp(width - 42, 20, 60);

  const std::string header =
      ui::pad_right("Date", 10) + "  " +
      ui::pad_right("Contest", static_cast<std::size_t>(contest_width)) + "  " +
      ui::pad_left("Rank", 6) + "  " +
      ui::pad_left("Delta", 7) + "  " +
      ui::pad_left("Rating", 7);
  std::cout << colorize(header, kAnsiBold, use_color) << '\n';
  std::cout << std::string(10, '-') << "  "
            << std::string(static_cast<std::size_t>(contest_width), '-') << "  "
            << std::string(6, '-') << "  "
            << std::string(7, '-') << "  "
            << std::string(7, '-') << '\n';

  for (const auto& contest : contests) {
    const std::string date = format_contest_date(contest.update_time_seconds);
    const std::string name = ui::truncate_text(contest.contest_name, static_cast<std::size_t>(contest_width));
    const std::string rank = std::to_string(contest.rank);
    const std::string rating = std::to_string(contest.new_rating);
    const std::string delta_plain = ui::pad_left(ui::format_delta(contest.delta()), 7);
    const std::string delta_colored = colorize(
        delta_plain,
        contest.delta() > 0 ? kAnsiGreen : kAnsiRed,
        use_color && contest.delta() != 0
    );

    std::cout << ui::pad_right(date, 10) << "  "
              << ui::pad_right(name, static_cast<std::size_t>(contest_width)) << "  "
              << ui::pad_left(rank, 6) << "  "
              << delta_colored << "  "
              << ui::pad_left(rating, 7) << '\n';
  }
}

void print_rating_summary(const std::string& handle, const RatingStats& stats, bool use_color) {
  std::cout << colorize("Handle", kAnsiBold, use_color) << ": " << handle << '\n';
  std::cout << colorize("Rating", kAnsiBold, use_color) << ": " << stats.current_rating
            << "  (max " << stats.max_rating << ", min " << stats.min_rating << ")\n";
  std::cout << colorize("Contests", kAnsiBold, use_color) << ": " << stats.contest_count
            << "  |  Best: " << colorize_delta(stats.best_delta, use_color)
            << "  |  Worst: " << colorize_delta(stats.worst_delta, use_color) << '\n';
}

nlohmann::json rating_history_to_json(
    const std::string& handle,
    const RatingStats& stats,
    const RatingHistoryResult& result,
    const std::vector<RatingChange>& contests
) {
  nlohmann::json output;
  output["handle"] = handle;
  output["current_rating"] = stats.current_rating;
  output["max_rating"] = stats.max_rating;
  output["min_rating"] = stats.min_rating;
  output["contest_count"] = stats.contest_count;
  output["best_delta"] = stats.best_delta;
  output["worst_delta"] = stats.worst_delta;
  output["from_cache"] = result.from_cache;
  output["stale"] = result.stale;
  output["fetched_at"] = result.fetched_at;
  output["contests"] = nlohmann::json::array();
  for (const auto& contest : contests) {
    output["contests"].push_back({
      {"contest_id", contest.contest_id},
      {"contest_name", contest.contest_name},
      {"rank", contest.rank},
      {"date", format_contest_date(contest.update_time_seconds)},
      {"timestamp", contest.update_time_seconds},
      {"old_rating", contest.old_rating},
      {"new_rating", contest.new_rating},
      {"delta", contest.delta()},
    });
  }
  return output;
}

} // namespace

void setup_init_command(CLI::App& app, const GlobalOptions& global_opts) {
  struct InitOptions {
    std::string user_handle = "tourist";
    bool force = false;
  };
  auto opts = std::make_shared<InitOptions>();

  auto* sub = app.add_subcommand("init", "Init local recommendation engine");
  sub->fallthrough();
  sub->add_option("-u,--user-handle", opts->user_handle, "Codeforces user handle")->required();
  sub->add_flag("-f,--force", opts->force, "Rewrite existing files");

  sub->callback([opts, &global_opts]() {
    const Config& current = global_opts.get_config();
    const std::filesystem::path path(global_opts.config_path);

    std::error_code ec;
    const bool exists = std::filesystem::exists(path, ec);
    if (ec) {
      throw ConfigError("Cannot check config file " + path.string() + ": " + ec.message());
    }

    if (exists && !opts->force) {
      spdlog::warn("Config already exists at {}; use --force to overwrite", path.string());
      return;
    }

    Config updated = current;
    if (!opts->user_handle.empty()) {
      updated.handle = opts->user_handle;
    }
    if (updated.timezone.empty()) {
      updated.timezone = detect_system_timezone();
    }

    spdlog::info("Fetching Codeforces profile for '{}'", opts->user_handle);
    updated.rating = fetch_user_rating(
      updated.api_url,
      opts->user_handle,
      updated.api_timeout_seconds,
      updated.api_retries
    );

    ConfigManager::save(updated, path);
    if (updated.rating) {
      spdlog::info(
        "Engine initialized for '{}' (rating: {}, timezone: {}, config: {})",
        opts->user_handle,
        *updated.rating,
        updated.timezone,
        path.string()
      );
    } else {
      spdlog::info(
        "Engine initialized for '{}' (unrated, timezone: {}, config: {})",
        opts->user_handle,
        updated.timezone,
        path.string()
      );
    }
  });
}

void setup_rating_command(CLI::App& app, const GlobalOptions& global_opts) {
  struct RatingOptions {
    std::string handle;
    int last = 20;
    bool table_only = false;
    bool ascii = false;
    bool refresh = false;
  };
  auto opts = std::make_shared<RatingOptions>();

  auto* sub = app.add_subcommand("rating", "Show rating history graph and contest table");
  sub->fallthrough();
  sub->add_option("-u,--handle", opts->handle, "Codeforces handle (defaults to config)");
  sub->add_option("-n,--last", opts->last, "Show last N contests (0 = all)")->check(CLI::NonNegativeNumber);
  sub->add_flag("--table", opts->table_only, "Show table only (no graph)");
  sub->add_flag("--ascii", opts->ascii, "Use ASCII chart instead of Unicode Braille");
  sub->add_flag("--refresh", opts->refresh, "Ignore cache and refresh from Codeforces");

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

    spdlog::info("Loading rating history for '{}'", handle);
    const auto result = load_rating_history(cfg, handle, opts->refresh);
    const auto& history = result.contests;
    const auto stats = compute_rating_stats(history);
    const auto shown = tail_history(
      history,
      opts->last > 0 ? static_cast<std::size_t>(opts->last) : 0
    );

    if (global_opts.json) {
      std::cout << rating_history_to_json(handle, stats, result, shown).dump(2) << '\n';
      return;
    }

    if (history.empty()) {
      std::cout << "No rated contests found for '" << handle << "'.\n";
      return;
    }

    const bool use_color = !global_opts.no_color && stdout_is_tty();
    print_rating_summary(handle, stats, use_color);

    if (!opts->table_only) {
      std::cout << '\n';
      RatingGraphOptions graph_options;
      graph_options.width = terminal_width(80);
      graph_options.height = 12;
      graph_options.ascii = opts->ascii;
      graph_options.color = use_color;
      for (const auto& line : render_rating_graph(shown, graph_options)) {
        std::cout << line << '\n';
      }
    }

    if (!shown.empty()) {
      std::cout << '\n';
      print_rating_table(shown, use_color);
    }
  });
}

void setup_sync_command(CLI::App& app, const GlobalOptions& global_opts) {
  struct SyncCliOptions {
    std::string handle;
    bool force = false;
  };
  auto opts = std::make_shared<SyncCliOptions>();

  auto* sub = app.add_subcommand("sync", "Sync problemset and submissions from Codeforces");
  sub->fallthrough();
  sub->add_option("-u,--handle", opts->handle, "Codeforces handle (defaults to config)");
  sub->add_flag("-f,--force", opts->force, "Ignore cache and refresh from Codeforces");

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

    SyncOptions sync_options;
    sync_options.force = opts->force;
    const auto result = sync_codeforces_data(cfg, handle, sync_options);
    const auto session_sync = sync_all_sessions_from_cached_submissions(cfg, handle);

    auto source_text = [](bool from_cache, bool stale) {
      if (!from_cache) {
        return std::string("live");
      }
      return stale ? std::string("stale cache") : std::string("cache");
    };

    if (global_opts.json) {
      nlohmann::json output;
      output["handle"] = handle;
      output["problems"] = {
        {"count", result.problem_count},
        {"from_cache", result.problems_from_cache},
        {"stale", result.problems_stale},
        {"fetched_at", result.problems_fetched_at},
      };
      output["submissions"] = {
        {"count", result.submission_count},
        {"from_cache", result.submissions_from_cache},
        {"stale", result.submissions_stale},
        {"fetched_at", result.submissions_fetched_at},
      };
      output["sessions"] = {
        {"updated", session_sync.sessions_updated},
        {"submissions", session_sync.session_submissions},
      };
      std::cout << output.dump(2) << '\n';
      return;
    }

    std::cout << "Handle: " << handle << '\n';
    std::cout << "Problems: " << result.problem_count << " ("
              << source_text(result.problems_from_cache, result.problems_stale) << ")\n";
    std::cout << "Submissions: " << result.submission_count << " ("
              << source_text(result.submissions_from_cache, result.submissions_stale) << ")\n";
    std::cout << "Session submissions: " << session_sync.session_submissions
              << " linked across " << session_sync.sessions_updated << " updated session(s)\n";
  });
}

void setup_recommend_command(CLI::App& app, const GlobalOptions& global_opts) {
  struct RecommendCliOptions {
    std::string handle;
    int limit = 10;
    int min_rating = 0;
    int max_rating = 0;
    std::string tags;
    std::string exclude_tags;
    int cooldown_days = 7;
    double target_probability = 0.42;
    bool allow_recently_attempted = false;
    bool explain = false;
    bool refresh = false;
  };
  auto opts = std::make_shared<RecommendCliOptions>();

  auto* sub = app.add_subcommand("recommend", "Recommend Codeforces problems for practice");
  sub->fallthrough();
  sub->add_option("-u,--handle", opts->handle, "Codeforces handle (defaults to config)");
  auto* limit_option =
    sub->add_option("-n,--limit", opts->limit, "Number of recommendations")->check(CLI::PositiveNumber);
  auto* min_rating_option =
    sub->add_option("--min-rating", opts->min_rating, "Minimum problem rating")->check(CLI::NonNegativeNumber);
  auto* max_rating_option =
    sub->add_option("--max-rating", opts->max_rating, "Maximum problem rating")->check(CLI::NonNegativeNumber);
  auto* tags_option =
    sub->add_option("--tags", opts->tags, "Only include problems matching any of these comma-separated tags");
  auto* exclude_tags_option =
    sub->add_option("--exclude-tags", opts->exclude_tags, "Exclude problems with any of these comma-separated tags");
  auto* cooldown_option =
    sub->add_option("--cooldown-days", opts->cooldown_days, "Revisit cooldown for attempted problems in days")
      ->check(CLI::NonNegativeNumber);
  auto* target_option =
    sub->add_option("--target-probability", opts->target_probability, "Target solve probability (0.10-0.90)")
      ->check(CLI::Range(0.10, 0.90));
  auto* allow_option =
    sub->add_flag("--allow-recently-attempted", opts->allow_recently_attempted,
                  "Allow recently attempted problems");
  sub->add_flag("--explain", opts->explain, "Show recommendation reasons");
  sub->add_flag("--refresh", opts->refresh, "Refresh data from Codeforces before recommending");

  sub->callback([
    opts,
    &global_opts,
    limit_option,
    min_rating_option,
    max_rating_option,
    tags_option,
    exclude_tags_option,
    cooldown_option,
    target_option,
    allow_option
  ]() {
    const Config& cfg = global_opts.get_config();
    const std::string handle = !opts->handle.empty()
      ? opts->handle
      : cfg.handle.value_or("");

    if (handle.empty()) {
      throw ConfigError(
        "No Codeforces handle configured. Run `cfrc init -u <handle>` or pass --handle."
      );
    }
    if (opts->min_rating > 0 && opts->max_rating > 0 && opts->min_rating > opts->max_rating) {
      throw ConfigError("--min-rating must be <= --max-rating");
    }

    auto parse_tags = [](const std::string& raw) {
      std::vector<std::string> result;
      std::size_t start = 0;
      while (start <= raw.size()) {
        const auto comma = raw.find(',', start);
        const auto end = comma == std::string::npos ? raw.size() : comma;
        std::string item = raw.substr(start, end - start);
        const auto first = item.find_first_not_of(" \t\r\n");
        const auto last = item.find_last_not_of(" \t\r\n");
        if (first != std::string::npos) {
          item = item.substr(first, last - first + 1);
          std::transform(item.begin(), item.end(), item.begin(), [](unsigned char ch) {
            return static_cast<char>(std::tolower(ch));
          });
          if (!item.empty()) {
            result.push_back(std::move(item));
          }
        }
        if (comma == std::string::npos) {
          break;
        }
        start = comma + 1;
      }
      return result;
    };

    RecommendationRequest request;
    request.refresh = opts->refresh;
    if (limit_option->count() > 0) {
      request.limit = static_cast<std::size_t>(opts->limit);
    }
    if (min_rating_option->count() > 0 && opts->min_rating > 0) {
      request.min_rating = opts->min_rating;
    }
    if (max_rating_option->count() > 0 && opts->max_rating > 0) {
      request.max_rating = opts->max_rating;
    }
    if (tags_option->count() > 0) {
      request.include_tags = parse_tags(opts->tags);
    }
    if (exclude_tags_option->count() > 0) {
      request.exclude_tags = parse_tags(opts->exclude_tags);
    }
    if (cooldown_option->count() > 0) {
      request.revisit_cooldown_days = opts->cooldown_days;
    }
    if (target_option->count() > 0) {
      request.target_solve_probability = opts->target_probability;
    }
    if (allow_option->count() > 0) {
      request.allow_recently_attempted = opts->allow_recently_attempted;
    }
    request.explain = opts->explain;

    const auto result = generate_recommendations(cfg, handle, request);
    const bool hide_tags = global_opts.hide_problem_tags(cfg);

    if (global_opts.json) {
      nlohmann::json output;
      output["handle"] = handle;
      output["profile"] = {
        {"rating", result.profile.rating},
        {"rated_contests", result.profile.rated_contests},
        {"submissions", result.profile.submission_count},
        {"solved", result.profile.solved_count},
      };
      output["recommendations"] = nlohmann::json::array();
      for (std::size_t i = 0; i < result.recommendations.size(); ++i) {
        const auto& rec = result.recommendations[i];
        nlohmann::json item;
        item["rank"] = i + 1;
        item["contest_id"] = rec.problem.contest_id;
        item["index"] = rec.problem.index;
        item["name"] = rec.problem.name;
        item["rating"] = rec.problem.rating ? nlohmann::json(*rec.problem.rating) : nlohmann::json(nullptr);
        if (!hide_tags) {
          item["tags"] = rec.problem.tags;
        }
        item["solved_count"] = rec.problem.solved_count;
        item["url"] = "https://codeforces.com/problemset/problem/" +
          std::to_string(rec.problem.contest_id) + "/" + rec.problem.index;
        item["score"] = rec.score;
        item["predicted_solve_probability"] = rec.predicted_solve_probability;
        item["breakdown"] = {
          {"difficulty_fit", rec.breakdown.difficulty_fit},
          {"weakness", rec.breakdown.weakness},
          {"exploration", rec.breakdown.exploration},
          {"revisit", rec.breakdown.revisit},
          {"quality", rec.breakdown.quality},
          {"feedback_boost", rec.breakdown.feedback_boost},
          {"fatigue_penalty", rec.breakdown.fatigue_penalty},
          {"diversity_penalty", rec.breakdown.diversity_penalty},
        };
        item["reasons"] = hide_tags
          ? ui::redact_tag_reasons(rec.reasons, rec.problem.tags)
          : rec.reasons;
        output["recommendations"].push_back(std::move(item));
      }
      std::cout << output.dump(2) << '\n';
      return;
    }

    std::cout << handle << "  \xC2\xB7  " << result.profile.rating
              << "  \xC2\xB7  " << result.profile.solved_count << " solved\n";
    if (result.recommendations.empty()) {
      std::cout << "No matching problems found. Try wider filters or run `cfrc sync --force`.\n";
      return;
    }
    std::cout << '\n';

    const bool use_color = !global_opts.no_color && stdout_is_tty();
    for (std::size_t i = 0; i < result.recommendations.size(); ++i) {
      const auto& rec = result.recommendations[i];
      const std::string rank = ui::pad_left(std::to_string(i + 1), 2);
      const std::string problem_id = std::to_string(rec.problem.contest_id) + rec.problem.index;
      const std::string rating = rec.problem.rating ? std::to_string(*rec.problem.rating) : "-";
      std::cout << colorize(rank, kAnsiGreen, use_color) << "  "
                << colorize(problem_id, kAnsiBold, use_color) << "  "
                << rec.problem.name << "  "
                << colorize("[" + rating + "]", kAnsiDim, use_color) << '\n';
      if (hide_tags) {
        if (!rec.problem.tags.empty()) {
          std::cout << "    tags hidden";
        }
      } else {
        std::cout << "    " << rec.problem.tags.size() << " tags";
        if (!rec.problem.tags.empty()) {
          std::cout << ": ";
          for (std::size_t t = 0; t < rec.problem.tags.size(); ++t) {
            if (t > 0) {
              std::cout << ", ";
            }
            std::cout << rec.problem.tags[t];
          }
        }
      }
      std::cout << "  \xC2\xB7  solve "
                << static_cast<int>(std::lround(rec.predicted_solve_probability * 100.0))
                << "%  \xC2\xB7  score " << std::fixed << std::setprecision(2) << rec.score << '\n';
      std::cout << "    https://codeforces.com/problemset/problem/"
                << rec.problem.contest_id << "/" << rec.problem.index << '\n';
      if (opts->explain) {
        const auto reasons = hide_tags
          ? ui::redact_tag_reasons(rec.reasons, rec.problem.tags)
          : rec.reasons;
        for (const auto& reason : reasons) {
          std::cout << "    - " << reason << '\n';
        }
      }
      std::cout << '\n';
    }
  });
}

} // namespace cfrc
