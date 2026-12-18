#include "cfrc/commands.hpp"
#include <spdlog/spdlog.h>

namespace cfrc {

void setup_init_command(CLI::App& app, const GlobalOptions& global_opts) {
  struct InitOptions {
    std::string user_handle = "tourist";
    bool force = false;
  };
  auto opts = std::make_shared<InitOptions>();

  auto* sub = app.add_subcommand("init", "Init local recomedation engine");
  sub->add_option("-u,--user-handle", opts->user_handle, "Codeforces user handle")->required();
  sub->add_flag("-f,--force", opts->force, "Rewrite existing files");

  sub->callback([opts, &global_opts]() {
    spdlog::debug("Config: {}", global_opts.config_path);
    spdlog::info("Engine initialization '{}' (force={})", opts->user_handle, opts->force);
  });
}
}

