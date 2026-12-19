// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "cfrc/infra/config.hpp"
#include <CLI/CLI.hpp>
#include <string>

namespace cfrc {

struct GlobalOptions {
  bool verbose = false;
  bool quiet = false;
  bool json = false;
  bool no_color = false;
  bool hide_tags = false;
  bool show_tags = false;
  mutable std::string config_path;

  /// Lazily resolves and loads the config, caching the result.
  const Config& get_config() const {
    if (!config_loaded_) {
      const auto resolved = ConfigManager::resolve_path(config_path);
      config_path = resolved.string();
      config_ = ConfigManager::load(resolved);
      config_loaded_ = true;
    }
    return config_;
  }

  /// Resolves the effective tag visibility from CLI flags and config.
  bool hide_problem_tags(const Config& cfg) const {
    if (show_tags) {
      return false;
    }
    return hide_tags || cfg.preferences.hide_tags;
  }

  /// Forces a reload on the next get_config() call.
  void reset_config() const { config_loaded_ = false; }

private:
  mutable Config config_{};
  mutable bool config_loaded_ = false;
};

void setup_init_command(CLI::App& app, const GlobalOptions& global_opts);
void setup_rating_command(CLI::App& app, const GlobalOptions& global_opts);
void setup_sync_command(CLI::App& app, const GlobalOptions& global_opts);
void setup_recommend_command(CLI::App& app, const GlobalOptions& global_opts);
void setup_feedback_command(CLI::App& app, const GlobalOptions& global_opts);
void setup_preferences_command(CLI::App& app, const GlobalOptions& global_opts);
void setup_config_command(CLI::App& app, const GlobalOptions& global_opts);
void setup_data_command(CLI::App& app, const GlobalOptions& global_opts);
void setup_session_command(CLI::App& app, const GlobalOptions& global_opts);
} // namespace cfrc
