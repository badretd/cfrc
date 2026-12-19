// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#include "cfrc/ui/commands.hpp"

#include "cfrc/infra/config.hpp"
#include "cfrc/services/data_service.hpp"

#include <nlohmann/json.hpp>

#include <filesystem>
#include <iostream>
#include <string>

namespace cfrc {

void setup_data_command(CLI::App& app, const GlobalOptions& global_opts) {
    struct DataCliOptions {
        std::string handle;
        std::string action = "status";
        bool reset_preferences = false;
        bool delete_config = false;
    };
    auto opts = std::make_shared<DataCliOptions>();

    auto* sub = app.add_subcommand("data", "Manage and delete local user data");
    sub->fallthrough();
    sub->add_option("-u,--handle", opts->handle, "Codeforces handle (defaults to config)");
    sub->add_option(
        "action",
        opts->action,
        "Action: status, reset-recommendations, delete-feedback, delete-submissions, "
        "delete-user, clear-cache"
    )->default_val("status");
    sub->add_flag(
        "--preferences",
        opts->reset_preferences,
        "Also reset preferences (with reset-recommendations)"
    );
    sub->add_flag("--config", opts->delete_config, "Also delete config file (with delete-user)");

    sub->callback([opts, &global_opts]() {
        const Config& cfg = global_opts.get_config();
        const std::string handle = !opts->handle.empty()
            ? opts->handle
            : cfg.handle.value_or("");
        const std::string action = normalize_tag(opts->action);

        if (action == "clear-cache" || action == "clear-all") {
            clear_all_cache();
            if (global_opts.json) {
                std::cout << nlohmann::json{{"cache_cleared", true}}.dump(2) << '\n';
            } else {
                std::cout << "Cleared all cached data.\n";
            }
            return;
        }

        if (handle.empty()) {
            throw ConfigError(
                "No Codeforces handle configured. Run `cfrc init -u <handle>` or pass --handle."
            );
        }

        if (action == "status" || action == "show") {
            const auto status = get_data_status(cfg, handle, global_opts.config_path);
            if (global_opts.json) {
                std::cout << nlohmann::json{
                    {"handle", status.handle},
                    {"config_path", status.config_path},
                    {"cache_dir", status.cache_dir},
                    {"database_path", status.database_path},
                    {"problems", status.problems},
                    {"submissions", status.submissions},
                    {"feedback", status.feedback},
                    {"recommendation_history", status.recommendation_history},
                    {"sessions", status.sessions},
                    {"session_snapshots", status.session_snapshots},
                    {"session_storage_bytes", status.session_storage_bytes},
                    {"rating_cache_present", status.rating_cache_present},
                }.dump(2) << '\n';
                return;
            }
            std::cout << "Handle: " << status.handle << '\n';
            std::cout << "Config: " << status.config_path << '\n';
            std::cout << "Database: " << status.database_path << '\n';
            std::cout << "Problems cached: " << status.problems << '\n';
            std::cout << "Submissions cached: " << status.submissions << '\n';
            std::cout << "Feedback entries: " << status.feedback << '\n';
            std::cout << "Recommendation history: " << status.recommendation_history << '\n';
            std::cout << "Sessions: " << status.sessions
                      << "  (snapshots: " << status.session_snapshots
                      << ", stored: " << status.session_storage_bytes << " bytes)\n";
            std::cout << "Rating cache: " << (status.rating_cache_present ? "present" : "missing") << '\n';
            return;
        }

        if (action == "reset-recommendations" || action == "reset-recommendation" || action == "reset") {
            reset_user_recommendations(handle);
            bool preferences_reset = false;
            if (opts->reset_preferences) {
                Config updated = global_opts.get_config();
                updated.preferences = UserPreferences{};
                ConfigManager::save(updated, global_opts.config_path);
                global_opts.reset_config();
                preferences_reset = true;
            }
            if (global_opts.json) {
                std::cout << nlohmann::json{
                    {"handle", handle},
                    {"recommendations_reset", true},
                    {"preferences_reset", preferences_reset},
                }.dump(2) << '\n';
            } else {
                std::cout << "Reset recommendation feedback/history for '" << handle << "'.\n";
                if (preferences_reset) {
                    std::cout << "Preferences reset to defaults.\n";
                }
            }
            return;
        }

        if (action == "delete-feedback") {
            delete_user_feedback(handle);
            if (global_opts.json) {
                std::cout << nlohmann::json{{"handle", handle}, {"feedback_deleted", true}}.dump(2) << '\n';
            } else {
                std::cout << "Deleted feedback for '" << handle << "'.\n";
            }
            return;
        }

        if (action == "delete-submissions") {
            delete_user_submissions(handle);
            if (global_opts.json) {
                std::cout << nlohmann::json{{"handle", handle}, {"submissions_deleted", true}}.dump(2) << '\n';
            } else {
                std::cout << "Deleted cached submissions for '" << handle << "'.\n";
            }
            return;
        }

        if (action == "delete-user") {
            delete_user_data(handle);
            bool config_deleted = false;
            if (opts->delete_config) {
                std::error_code ec;
                config_deleted = std::filesystem::remove(global_opts.config_path, ec);
                if (ec) {
                    throw ConfigError(
                        "Failed to delete config file " + global_opts.config_path + ": " + ec.message()
                    );
                }
                global_opts.reset_config();
            }
            if (global_opts.json) {
                std::cout << nlohmann::json{
                    {"handle", handle},
                    {"user_data_deleted", true},
                    {"config_deleted", config_deleted},
                }.dump(2) << '\n';
            } else {
                std::cout << "Deleted cached data for '" << handle << "'.\n";
                if (config_deleted) {
                    std::cout << "Deleted config file: " << global_opts.config_path << '\n';
                }
            }
            return;
        }

        throw ConfigError(
            "Unknown data action '" + opts->action +
            "'. Valid actions: status, reset-recommendations, delete-feedback, "
            "delete-submissions, delete-user, clear-cache"
        );
    });
}

} // namespace cfrc
