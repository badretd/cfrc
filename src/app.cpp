// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#include "cfrc/app.hpp"
#include "cfrc/ui/commands.hpp"
#include "cfrc/infra/config.hpp"
#include "cfrc/ui/tui.hpp"
#include <CLI/CLI.hpp>
#include <spdlog/sinks/stdout_color_sinks.h>
#include <spdlog/spdlog.h>

#ifndef CFRC_VERSION
#define CFRC_VERSION "0.2.0"
#endif

namespace cfrc {

namespace {

void configure_logging(bool verbose, bool quiet) {
    if (spdlog::get("cfrc") == nullptr) {
        spdlog::set_default_logger(spdlog::stderr_color_mt("cfrc"));
    }
    if (verbose) {
        spdlog::set_level(spdlog::level::debug);
    } else if (quiet) {
        spdlog::set_level(spdlog::level::warn);
    } else {
        spdlog::set_level(spdlog::level::info);
    }
}

} // namespace

int run_app(int argc, char** argv) {
    CLI::App app{"Codeforces recommendations CLI", "cfrc"};
    app.set_version_flag("-V,--version", CFRC_VERSION);
    app.require_subcommand(1);

    GlobalOptions global_opts;
    app.add_flag("-v,--verbose", global_opts.verbose, "Show debug logs");
    app.add_flag("-q,--quiet", global_opts.quiet, "Suppress non-error logs");
    app.add_flag("--json", global_opts.json, "Emit machine-readable JSON");
    app.add_flag("--no-color", global_opts.no_color, "Disable ANSI colors");
    app.add_flag("--hide-tags", global_opts.hide_tags, "Hide problem tags in output");
    app.add_flag("--show-tags", global_opts.show_tags, "Show problem tags even when hidden in config");
    app.add_option("-c,--config", global_opts.config_path, "Config file path")->type_name("FILE");

    app.parse_complete_callback([&global_opts]() {
        configure_logging(global_opts.verbose, global_opts.quiet);

        const auto& cfg = global_opts.get_config();
        spdlog::debug("Resolved config path: {}", global_opts.config_path);
        spdlog::debug(
            "Config loaded: api_url='{}', handle={}, timezone='{}'",
            cfg.api_url,
            cfg.handle.value_or("<unset>"),
            cfg.timezone
        );
    });

    setup_init_command(app, global_opts);
    setup_rating_command(app, global_opts);
    setup_sync_command(app, global_opts);
    setup_recommend_command(app, global_opts);
    setup_feedback_command(app, global_opts);
    setup_preferences_command(app, global_opts);
    setup_config_command(app, global_opts);
    setup_data_command(app, global_opts);
    setup_session_command(app, global_opts);
    setup_tui_command(app, global_opts);

    CLI11_PARSE(app, argc, argv);
    return 0;
}

} // namespace cfrc
