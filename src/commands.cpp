#include "cfrc/commands.hpp"
#include "cfrc/codeforces.hpp"
#include <filesystem>
#include <spdlog/spdlog.h>

namespace cfrc {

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
} // namespace cfrc
