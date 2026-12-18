#include "cfrc/cache.hpp"

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <stdexcept>
#include <string>

namespace cfrc {

namespace {

namespace fs = std::filesystem;

std::optional<std::string> get_env(const char* name) {
    if (const char* val = std::getenv(name); val != nullptr && val[0] != '\0') {
        return std::string(val);
    }
    return std::nullopt;
}

std::string sanitize_handle(const std::string& handle) {
    std::string result;
    result.reserve(handle.size());
    for (const char ch : handle) {
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
            (ch >= '0' && ch <= '9') || ch == '_' || ch == '-' || ch == '.') {
            result.push_back(ch);
        } else {
            result.push_back('_');
        }
    }
    return result.empty() ? "default" : result;
}

struct TempFileGuard {
    fs::path path;
    bool active = true;

    ~TempFileGuard() {
        if (active) {
            std::error_code ec;
            fs::remove(path, ec);
        }
    }

    void dismiss() noexcept { active = false; }
};

std::int64_t required_int64(const nlohmann::json& object, const char* key) {
    if (!object.contains(key) || !object[key].is_number_integer()) {
        throw std::runtime_error(std::string("Invalid cache field: ") + key);
    }
    return object[key].get<std::int64_t>();
}

int required_int(const nlohmann::json& object, const char* key) {
    return static_cast<int>(required_int64(object, key));
}

std::string required_string(const nlohmann::json& object, const char* key) {
    if (!object.contains(key) || !object[key].is_string()) {
        throw std::runtime_error(std::string("Invalid cache field: ") + key);
    }
    return object[key].get<std::string>();
}

} // namespace

std::int64_t unix_now() {
    return std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()
    ).count();
}

std::filesystem::path resolve_cache_dir() {
    if (auto env_dir = get_env("CFRC_CACHE_DIR")) {
        return fs::path(*env_dir);
    }
#ifdef _WIN32
    if (auto local_appdata = get_env("LOCALAPPDATA")) {
        return fs::path(*local_appdata) / "cfrc" / "cache";
    }
#else
    if (auto xdg = get_env("XDG_CACHE_HOME")) {
        return fs::path(*xdg) / "cfrc";
    }
    if (auto home = get_env("HOME")) {
        return fs::path(*home) / ".cache" / "cfrc";
    }
#endif
    return fs::path(".cfrc-cache");
}

std::filesystem::path rating_cache_path(
    const std::string& handle,
    const std::filesystem::path& cache_dir
) {
    const auto dir = cache_dir.empty() ? resolve_cache_dir() : cache_dir;
    return dir / ("rating_" + sanitize_handle(handle) + ".json");
}

std::optional<RatingCacheEntry> load_rating_cache(
    const std::string& handle,
    const std::filesystem::path& cache_dir
) {
    const auto path = rating_cache_path(handle, cache_dir);
    std::error_code ec;
    if (!fs::exists(path, ec)) {
        return std::nullopt;
    }

    try {
        std::ifstream in(path, std::ios::binary);
        if (!in) {
            spdlog::warn("Could not open cache file {}", path.string());
            return std::nullopt;
        }
        nlohmann::json data;
        in >> data;
        if (!data.is_object()) {
            throw std::runtime_error("cache root is not an object");
        }

        if (!data.contains("version") || !data["version"].is_number_integer() ||
            data["version"].get<int>() < 2) {
            spdlog::debug("Ignoring outdated cache file {}", path.string());
            return std::nullopt;
        }

        RatingCacheEntry entry;
        entry.handle = required_string(data, "handle");
        entry.api_url = required_string(data, "api_url");
        entry.fetched_at = required_int64(data, "fetched_at");

        if (!data.contains("contests") || !data["contests"].is_array()) {
            throw std::runtime_error("cache field 'contests' is not an array");
        }
        entry.contests.reserve(data["contests"].size());
        for (const auto& item : data["contests"]) {
            if (!item.is_object()) {
                throw std::runtime_error("cache contest entry is not an object");
            }
            RatingChange change;
            change.contest_id = required_int(item, "contest_id");
            change.contest_name = required_string(item, "contest_name");
            change.rank = required_int(item, "rank");
            change.update_time_seconds = required_int64(item, "timestamp");
            change.old_rating = required_int(item, "old_rating");
            change.new_rating = required_int(item, "new_rating");
            entry.contests.push_back(std::move(change));
        }
        return entry;
    } catch (const std::exception& err) {
        spdlog::warn("Ignoring invalid cache file {}: {}", path.string(), err.what());
        return std::nullopt;
    }
}

void save_rating_cache(
    const RatingCacheEntry& entry,
    const std::filesystem::path& cache_dir
) {
    const auto dir = cache_dir.empty() ? resolve_cache_dir() : cache_dir;
    const auto path = rating_cache_path(entry.handle, dir);

    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec) {
        throw std::runtime_error(
            "Failed to create cache directory " + dir.string() + ": " + ec.message()
        );
    }

    nlohmann::json data;
    data["version"] = 2;
    data["handle"] = entry.handle;
    data["api_url"] = entry.api_url;
    data["fetched_at"] = entry.fetched_at;
    data["contests"] = nlohmann::json::array();
    for (const auto& contest : entry.contests) {
        data["contests"].push_back({
            {"contest_id", contest.contest_id},
            {"contest_name", contest.contest_name},
            {"rank", contest.rank},
            {"timestamp", contest.update_time_seconds},
            {"old_rating", contest.old_rating},
            {"new_rating", contest.new_rating},
            {"delta", contest.delta()},
        });
    }

    fs::path tmp_path = path;
    tmp_path += ".tmp";
    TempFileGuard cleanup{tmp_path};

    {
        std::ofstream out(tmp_path, std::ios::binary | std::ios::trunc);
        if (!out) {
            throw std::runtime_error("Failed to open temporary cache file: " + tmp_path.string());
        }
        out << data.dump(2) << '\n';
        out.flush();
        if (!out) {
            throw std::runtime_error("Failed to write temporary cache file: " + tmp_path.string());
        }
    }

#ifdef _WIN32
    {
        std::error_code remove_ec;
        fs::remove(path, remove_ec);
    }
#endif

    fs::rename(tmp_path, path, ec);
    if (ec) {
        throw std::runtime_error(
            "Failed to move cache file " + tmp_path.string() + " to " + path.string() + ": " +
            ec.message()
        );
    }
    cleanup.dismiss();
    spdlog::debug("Saved rating cache to {}", path.string());
}

} // namespace cfrc
