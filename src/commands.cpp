#include "cfrc/commands.hpp"
#include "cfrc/chart.hpp"
#include "cfrc/codeforces.hpp"
#include "cfrc/rating.hpp"
#include "cfrc/rating_service.hpp"
#include "cfrc/sync_service.hpp"

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include <algorithm>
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

std::string format_delta(int delta) {
  if (delta > 0) {
    return "+" + std::to_string(delta);
  }
  return std::to_string(delta);
}

std::string pad_right(std::string value, std::size_t width) {
  if (value.size() < width) {
    value.append(width - value.size(), ' ');
  }
  return value;
}

std::string pad_left(std::string value, std::size_t width) {
  if (value.size() < width) {
    value.insert(0, width - value.size(), ' ');
  }
  return value;
}

std::string truncate_text(std::string value, std::size_t width) {
  if (value.size() <= width) {
    return value;
  }
  if (width <= 3) {
    return value.substr(0, width);
  }
  return value.substr(0, width - 3) + "...";
}

std::string colorize(const std::string& text, const char* color, bool enabled) {
  if (!enabled) {
    return text;
  }
  return std::string(color) + text + kAnsiReset;
}

std::string colorize_delta(int delta, bool enabled) {
  if (!enabled || delta == 0) {
    return format_delta(delta);
  }
  return colorize(format_delta(delta), delta > 0 ? kAnsiGreen : kAnsiRed, true);
}

void print_rating_table(const std::vector<RatingChange>& contests, bool use_color) {
  if (contests.empty()) {
    return;
  }

  const int width = std::clamp(terminal_width(80), 60, 140);
  const int contest_width = std::clamp(width - 42, 20, 60);

  const std::string header =
      pad_right("Date", 10) + "  " +
      pad_right("Contest", static_cast<std::size_t>(contest_width)) + "  " +
      pad_left("Rank", 6) + "  " +
      pad_left("Delta", 7) + "  " +
      pad_left("Rating", 7);
  std::cout << colorize(header, kAnsiBold, use_color) << '\n';
  std::cout << std::string(10, '-') << "  "
            << std::string(static_cast<std::size_t>(contest_width), '-') << "  "
            << std::string(6, '-') << "  "
            << std::string(7, '-') << "  "
            << std::string(7, '-') << '\n';

  for (const auto& contest : contests) {
    const std::string date = format_contest_date(contest.update_time_seconds);
    const std::string name = truncate_text(contest.contest_name, static_cast<std::size_t>(contest_width));
    const std::string rank = std::to_string(contest.rank);
    const std::string rating = std::to_string(contest.new_rating);
    const std::string delta_plain = pad_left(format_delta(contest.delta()), 7);
    const std::string delta_colored = colorize(
        delta_plain,
        contest.delta() > 0 ? kAnsiGreen : kAnsiRed,
        use_color && contest.delta() != 0
    );

    std::cout << pad_right(date, 10) << "  "
              << pad_right(name, static_cast<std::size_t>(contest_width)) << "  "
              << pad_left(rank, 6) << "  "
              << delta_colored << "  "
              << pad_left(rating, 7) << '\n';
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
      std::cout << output.dump(2) << '\n';
      return;
    }

    std::cout << "Handle: " << handle << '\n';
    std::cout << "Problems: " << result.problem_count << " ("
              << source_text(result.problems_from_cache, result.problems_stale) << ")\n";
    std::cout << "Submissions: " << result.submission_count << " ("
              << source_text(result.submissions_from_cache, result.submissions_stale) << ")\n";
  });
}

} // namespace cfrc
