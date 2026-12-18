#include <catch2/catch_test_macros.hpp>

#include "cfrc/app.hpp"
#include "cfrc/cache.hpp"
#include "cfrc/chart.hpp"
#include "cfrc/codeforces.hpp"
#include "cfrc/config.hpp"
#include "cfrc/data.hpp"
#include "cfrc/database.hpp"
#include "cfrc/rating.hpp"
#include "cfrc/rating_service.hpp"
#include "cfrc/sync_service.hpp"

#include <nlohmann/json.hpp>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#ifndef _WIN32
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#endif

namespace {

namespace fs = std::filesystem;

struct TempDir {
    fs::path path;

    TempDir() {
        const auto base = fs::temp_directory_path() / "cfrc-tests";
        fs::create_directories(base);
        static int counter = 0;
        path = base / ("case-" + std::to_string(++counter));
        fs::remove_all(path);
        fs::create_directories(path);
    }

    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

struct ScopedEnv {
    std::string name;
    std::optional<std::string> old_value;
    bool had_value = false;

    explicit ScopedEnv(std::string env_name, const char* value) : name(std::move(env_name)) {
        if (const char* old = std::getenv(name.c_str()); old != nullptr) {
            had_value = true;
            old_value = old;
        }
        if (value != nullptr) {
            setenv(name.c_str(), value, 1);
        } else {
            unsetenv(name.c_str());
        }
    }

    ~ScopedEnv() {
        if (had_value && old_value) {
            setenv(name.c_str(), old_value->c_str(), 1);
        } else {
            unsetenv(name.c_str());
        }
    }
};

void clear_override_env() {
    static ScopedEnv clear_config("CFRC_CONFIG", nullptr);
    static ScopedEnv clear_handle("CFRC_HANDLE", nullptr);
    static ScopedEnv clear_api("CFRC_API_URL", nullptr);
    static ScopedEnv clear_tz("CFRC_TIMEZONE", nullptr);
    static ScopedEnv clear_timeout("CFRC_API_TIMEOUT", nullptr);
    static ScopedEnv clear_retries("CFRC_API_RETRIES", nullptr);
    static ScopedEnv clear_cache_dir("CFRC_CACHE_DIR", nullptr);
    (void)clear_config;
    (void)clear_handle;
    (void)clear_api;
    (void)clear_tz;
    (void)clear_timeout;
    (void)clear_retries;
    (void)clear_cache_dir;
}

void write_file(const fs::path& path, const std::string& content) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    REQUIRE(out.good());
    out << content;
}

#ifndef _WIN32
class MockCodeforcesServer {
public:
    MockCodeforcesServer() {
        listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
        REQUIRE(listen_fd_ >= 0);

        int opt = 1;
        ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        REQUIRE(::bind(listen_fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
        REQUIRE(::listen(listen_fd_, 1) == 0);

        socklen_t len = sizeof(addr);
        REQUIRE(::getsockname(listen_fd_, reinterpret_cast<sockaddr*>(&addr), &len) == 0);
        port_ = ntohs(addr.sin_port);
    }

    ~MockCodeforcesServer() {
        if (thread_.joinable()) {
            thread_.join();
        }
        if (listen_fd_ >= 0) {
            ::close(listen_fd_);
        }
    }

    std::string url() const { return "http://127.0.0.1:" + std::to_string(port_); }

    void start(std::string body) {
        start_sequence({std::move(body)});
    }

    void start_sequence(std::vector<std::string> bodies) {
        if (thread_.joinable()) {
            thread_.join();
        }
        thread_ = std::thread([this, bodies = std::move(bodies)]() {
            for (const auto& body : bodies) {
                pollfd pfd{listen_fd_, POLLIN, 0};
                if (::poll(&pfd, 1, 5000) <= 0) {
                    return;
                }
                const int client = ::accept(listen_fd_, nullptr, nullptr);
                if (client < 0) {
                    return;
                }
                char buffer[4096];
                (void)::recv(client, buffer, sizeof(buffer), 0);
                const std::string response =
                    "HTTP/1.1 200 OK\r\n"
                    "Content-Type: application/json\r\n"
                    "Content-Length: " + std::to_string(body.size()) + "\r\n"
                    "Connection: close\r\n\r\n" + body;
                (void)::send(client, response.data(), response.size(), 0);
                ::close(client);
            }
        });
    }

private:
    int listen_fd_ = -1;
    int port_ = 0;
    std::thread thread_;
};
#endif

struct CoutCapture {
    std::ostringstream stream;
    std::streambuf* old = nullptr;

    CoutCapture() : old(std::cout.rdbuf(stream.rdbuf())) {}
    ~CoutCapture() { std::cout.rdbuf(old); }
};

} // namespace

TEST_CASE("Test version", "[cli]") {
    const char* argv[] = {"cfrc", "--version"};
    REQUIRE(cfrc::run_app(2, const_cast<char**>(argv)) == 0);
}

TEST_CASE("Defaults are loaded when config file does not exist", "[config]") {
    TempDir dir;
    clear_override_env();

    const auto cfg = cfrc::ConfigManager::load(dir.path / "missing.toml");
    const cfrc::Config defaults;
    REQUIRE(cfg == defaults);
    REQUIRE_FALSE(cfg.handle.has_value());
    REQUIRE_FALSE(cfg.rating.has_value());
    REQUIRE(cfg.api_url == "https://codeforces.com");
    REQUIRE(cfg.timezone == cfrc::detect_system_timezone());
    REQUIRE_FALSE(cfg.timezone.empty());
}

TEST_CASE("Config roundtrip saves and loads all fields", "[config]") {
    TempDir dir;
    clear_override_env();

    cfrc::Config original;
    original.api_url = "https://mirror.codeforces.com";
    original.api_timeout_seconds = 30;
    original.api_retries = 5;
    original.handle = "tourist";
    original.timezone = "Asia/Almaty";
    original.rating = 3408;

    const auto path = dir.path / "nested" / "cfrc" / "config.toml";
    cfrc::ConfigManager::save(original, path);

    REQUIRE(fs::exists(path));
    REQUIRE(fs::is_regular_file(path));
    REQUIRE_FALSE(fs::exists(path.string() + ".tmp"));

    const auto loaded = cfrc::ConfigManager::load(path);
    REQUIRE(loaded == original);

    const auto serialized = cfrc::ConfigManager::to_toml(original);
    REQUIRE(serialized.find("[api]") != std::string::npos);
    REQUIRE(serialized.find("[user]") != std::string::npos);
    REQUIRE(serialized.find("recommendations") == std::string::npos);
    REQUIRE(serialized.find("tags") == std::string::npos);
    REQUIRE(serialized.find("api_url") == std::string::npos);
    REQUIRE(serialized.find("tourist") != std::string::npos);
    REQUIRE(serialized.find("3408") != std::string::npos);
}

#ifndef _WIN32
TEST_CASE("init command fetches rating and fills timezone", "[cli]") {
    TempDir dir;
    clear_override_env();

    MockCodeforcesServer server;
    const auto path = dir.path / "config.toml";
    write_file(path, "[api]\nurl = \"" + server.url() + "\"\ntimeout_seconds = 5\nretries = 0\n");
    server.start(R"({"status":"OK","result":[{"handle":"codeforces_user","rating":2345}]})");

    std::vector<std::string> args = {"cfrc", "-c", path.string(), "init", "-u", "codeforces_user", "--force"};
    std::vector<char*> argv;
    argv.reserve(args.size());
    for (auto& arg : args) {
        argv.push_back(arg.data());
    }

    REQUIRE(cfrc::run_app(static_cast<int>(argv.size()), argv.data()) == 0);
    REQUIRE(fs::exists(path));

    const auto cfg = cfrc::ConfigManager::load(path);
    REQUIRE(cfg.handle.has_value());
    REQUIRE(*cfg.handle == "codeforces_user");
    REQUIRE(cfg.rating.has_value());
    REQUIRE(*cfg.rating == 2345);
    REQUIRE(cfg.timezone == cfrc::detect_system_timezone());
}
#endif

TEST_CASE("Config parses legacy timezone format and ignores unknown keys", "[config]") {
    TempDir dir;
    clear_override_env();

    const auto path = dir.path / "config.toml";
    write_file(path, R"(
[api]
url = "https://codeforces.com"

[timezone]
timezone = "Europe/Berlin"

[user]
handle = "  tourist  "
rating = 3408

[unknown_section]
value = 42
)");

    const auto cfg = cfrc::ConfigManager::load(path);
    REQUIRE(cfg.timezone == "Europe/Berlin");
    REQUIRE(cfg.handle.has_value());
    REQUIRE(*cfg.handle == "tourist");
    REQUIRE(cfg.rating.has_value());
    REQUIRE(*cfg.rating == 3408);
}

TEST_CASE("Environment variables override config file values", "[config]") {
    TempDir dir;
    clear_override_env();
    const auto path = dir.path / "config.toml";
    cfrc::Config cfg;
    cfg.api_url = "https://codeforces.com";
    cfg.handle = "old_handle";
    cfrc::ConfigManager::save(cfg, path);

    ScopedEnv override_api("CFRC_API_URL", "https://example.com");
    ScopedEnv override_handle("CFRC_HANDLE", "new_handle");
    ScopedEnv override_tz("CFRC_TIMEZONE", "UTC");
    ScopedEnv override_timeout("CFRC_API_TIMEOUT", "25");
    ScopedEnv override_retries("CFRC_API_RETRIES", "7");

    const auto loaded = cfrc::ConfigManager::load(path);
    REQUIRE(loaded.api_url == "https://example.com");
    REQUIRE(loaded.handle.has_value());
    REQUIRE(*loaded.handle == "new_handle");
    REQUIRE(loaded.timezone == "UTC");
    REQUIRE(loaded.api_timeout_seconds == 25);
    REQUIRE(loaded.api_retries == 7);
}

TEST_CASE("Invalid TOML and invalid values throw ConfigError", "[config]") {
    TempDir dir;
    clear_override_env();

    SECTION("syntax error") {
        const auto path = dir.path / "broken.toml";
        write_file(path, "[api\nurl = ");
        REQUIRE_THROWS_AS(cfrc::ConfigManager::load(path), cfrc::ConfigError);
    }

    SECTION("wrong type") {
        const auto path = dir.path / "wrong_type.toml";
        write_file(path, "[api]\nurl = 123\n");
        REQUIRE_THROWS_AS(cfrc::ConfigManager::load(path), cfrc::ConfigError);
    }

    SECTION("invalid rating") {
        cfrc::Config cfg;
        cfg.rating = 5000;
        REQUIRE_THROWS_AS(cfrc::ConfigManager::validate(cfg), cfrc::ConfigError);
        REQUIRE_THROWS_AS(cfrc::ConfigManager::save(cfg, dir.path / "out.toml"), cfrc::ConfigError);
    }

    SECTION("invalid env integer") {
        ScopedEnv bad("CFRC_API_TIMEOUT", "not-a-number");
        REQUIRE_THROWS_AS(cfrc::ConfigManager::load(dir.path / "missing.toml"), cfrc::ConfigError);
    }
}

TEST_CASE("Rating history stats, tail and dates", "[rating]") {
    const std::vector<cfrc::RatingChange> history = {
        {1, "Round 1", 100, 1600000000, 1500, 1600},
        {2, "Round 2", 50, 1601000000, 1600, 1540},
        {3, "Round 3", 20, 1602000000, 1540, 1700},
    };

    const auto stats = cfrc::compute_rating_stats(history);
    REQUIRE(stats.contest_count == 3);
    REQUIRE(stats.current_rating == 1700);
    REQUIRE(stats.min_rating == 1540);
    REQUIRE(stats.max_rating == 1700);
    REQUIRE(stats.best_delta == 160);
    REQUIRE(stats.worst_delta == -60);

    const auto last_two = cfrc::tail_history(history, 2);
    REQUIRE(last_two.size() == 2);
    REQUIRE(last_two.front().contest_id == 2);
    REQUIRE(last_two.back().contest_id == 3);
    REQUIRE(cfrc::tail_history(history, 0).size() == 3);

    REQUIRE(cfrc::format_contest_date(1600000000) == "2020-09-13");
    REQUIRE(cfrc::format_contest_date(0) == "-");
}

TEST_CASE("Rating graph renders Unicode, ASCII and empty history", "[rating]") {
    const std::vector<cfrc::RatingChange> history = {
        {1, "Round 1", 100, 1600000000, 1500, 1600},
        {2, "Round 2", 50, 1601000000, 1600, 1540},
        {3, "Round 3", 20, 1602000000, 1540, 1700},
    };

    cfrc::RatingGraphOptions options;
    options.width = 60;
    options.height = 8;

    const auto braille = cfrc::render_rating_graph(history, options);
    REQUIRE(braille.size() >= 9);
    std::string braille_joined;
    for (const auto& line : braille) {
        braille_joined += line;
        braille_joined += '\n';
    }
    REQUIRE(braille_joined.find("1750") != std::string::npos);
    REQUIRE(braille_joined.find("2020-09-13") != std::string::npos);

    options.ascii = true;
    const auto ascii = cfrc::render_rating_graph(history, options);
    std::string ascii_joined;
    for (const auto& line : ascii) {
        ascii_joined += line;
        ascii_joined += '\n';
    }
    REQUIRE(ascii_joined.find('*') != std::string::npos);

    const auto empty = cfrc::render_rating_graph({}, options);
    REQUIRE(empty.size() == 1);
    REQUIRE(empty.front().find("No rating history") != std::string::npos);
}

#ifndef _WIN32
TEST_CASE("Codeforces rating history is parsed, sorted and rendered as JSON", "[rating][cli]") {
    TempDir dir;
    clear_override_env();
    ScopedEnv cache_dir("CFRC_CACHE_DIR", (dir.path / "cache").string().c_str());
    MockCodeforcesServer server;
    const auto path = dir.path / "config.toml";
    write_file(path, "[api]\nurl = \"" + server.url() + "\"\ntimeout_seconds = 5\nretries = 0\n[user]\nhandle = \"tourist\"\n");
    server.start(R"({
        "status": "OK",
        "result": [
            {"contestId": 2, "contestName": "Second", "handle": "tourist", "rank": 5,
             "ratingUpdateTimeSeconds": 1601000000, "oldRating": 1600, "newRating": 1540},
            {"contestId": 1, "contestName": "First", "handle": "tourist", "rank": 1,
             "ratingUpdateTimeSeconds": 1600000000, "oldRating": 1500, "newRating": 1600},
            {"contestId": 3, "contestName": "Third", "handle": "tourist", "rank": 2,
             "ratingUpdateTimeSeconds": 1602000000, "oldRating": 1540, "newRating": 1700}
        ]
    })");

    const auto history = cfrc::fetch_rating_history(server.url(), "tourist", 5, 0);
    REQUIRE(history.size() == 3);
    REQUIRE(history[0].contest_id == 1);
    REQUIRE(history[1].contest_id == 2);
    REQUIRE(history[2].contest_id == 3);
    REQUIRE(history[2].delta() == 160);

    MockCodeforcesServer cli_server;
    write_file(path, "[api]\nurl = \"" + cli_server.url() + "\"\ntimeout_seconds = 5\nretries = 0\n[user]\nhandle = \"tourist\"\n");
    cli_server.start(R"({"status":"OK","result":[
        {"contestId":1,"contestName":"First","handle":"tourist","rank":1,
         "ratingUpdateTimeSeconds":1600000000,"oldRating":1500,"newRating":1600}
    ]})");

    std::string output;
    {
        CoutCapture capture;
        std::vector<std::string> args = {"cfrc", "-c", path.string(), "--json", "rating", "--table"};
        std::vector<char*> argv;
        argv.reserve(args.size());
        for (auto& arg : args) {
            argv.push_back(arg.data());
        }
        REQUIRE(cfrc::run_app(static_cast<int>(argv.size()), argv.data()) == 0);
        output = capture.stream.str();
    }

    const auto parsed = nlohmann::json::parse(output);
    REQUIRE(parsed["handle"] == "tourist");
    REQUIRE(parsed["current_rating"] == 1600);
    REQUIRE(parsed["from_cache"] == false);
    REQUIRE(parsed["contests"].size() == 1);
    REQUIRE(parsed["contests"][0]["delta"] == 100);
    REQUIRE(fs::exists(cfrc::rating_cache_path("tourist", dir.path / "cache")));

    // Second invocation should be served from the local cache without network.
    std::string cached_output;
    {
        CoutCapture capture;
        std::vector<std::string> args = {"cfrc", "-c", path.string(), "--json", "rating", "--table"};
        std::vector<char*> argv;
        argv.reserve(args.size());
        for (auto& arg : args) {
            argv.push_back(arg.data());
        }
        REQUIRE(cfrc::run_app(static_cast<int>(argv.size()), argv.data()) == 0);
        cached_output = capture.stream.str();
    }
    const auto cached = nlohmann::json::parse(cached_output);
    REQUIRE(cached["from_cache"] == true);
    REQUIRE(cached["contests"].size() == 1);
}

TEST_CASE("Rating cache roundtrip, corruption and stale fallback", "[rating][cache]") {
    TempDir dir;
    clear_override_env();
    const auto cache_dir = dir.path / "cache";

    const std::vector<cfrc::RatingChange> history = {
        {1, "Round 1", 100, 1600000000, 1500, 1600},
        {2, "Round 2", 50, 1601000000, 1600, 1540},
    };
    const std::string api_url = "http://127.0.0.1:1";
    const cfrc::RatingCacheEntry entry{"tourist", api_url, cfrc::unix_now(), history};
    cfrc::save_rating_cache(entry, cache_dir);

    const auto loaded = cfrc::load_rating_cache("tourist", cache_dir);
    REQUIRE(loaded.has_value());
    REQUIRE(loaded->handle == "tourist");
    REQUIRE(loaded->api_url == api_url);
    REQUIRE(loaded->contests == history);
    REQUIRE(loaded->fetched_at == entry.fetched_at);
    REQUIRE_FALSE(fs::exists(cfrc::rating_cache_path("tourist", cache_dir).string() + ".tmp"));

    ScopedEnv scoped_cache("CFRC_CACHE_DIR", cache_dir.string().c_str());
    cfrc::Config cfg;
    cfg.api_url = api_url;
    cfg.api_timeout_seconds = 1;
    cfg.api_retries = 0;

    // Fresh cache is used without hitting the network.
    const auto fresh = cfrc::load_rating_history(cfg, "tourist", false, 3600);
    REQUIRE(fresh.from_cache);
    REQUIRE_FALSE(fresh.stale);
    REQUIRE(fresh.contests == history);

    // Forced refresh fails against unreachable API and returns stale cache.
    const auto stale = cfrc::load_rating_history(cfg, "tourist", true, 3600);
    REQUIRE(stale.from_cache);
    REQUIRE(stale.stale);
    REQUIRE(stale.contests == history);

    // Corrupted cache is ignored and treated as missing.
    const auto path = cfrc::rating_cache_path("tourist", cache_dir);
    write_file(path, "{not valid json");
    REQUIRE_FALSE(cfrc::load_rating_cache("tourist", cache_dir).has_value());

    // Outdated cache format is ignored.
    write_file(path, R"({"version":1,"handle":"tourist","fetched_at":1797595869,
        "contests":[{"contest_id":1,"contest_name":"First","rank":1,"timestamp":1600000000,
        "old_rating":1500,"new_rating":1600}]})");
    REQUIRE_FALSE(cfrc::load_rating_cache("tourist", cache_dir).has_value());
}

TEST_CASE("sync command caches problems and submissions in SQLite", "[cli][sync]") {
    TempDir dir;
    clear_override_env();
    ScopedEnv cache_dir("CFRC_CACHE_DIR", (dir.path / "cache").string().c_str());

    const std::string problems_json = R"({
        "status": "OK",
        "result": {
            "problems": [
                {"contestId": 1, "index": "A", "name": "Problem A", "rating": 800,
                 "tags": ["implementation", "math"]},
                {"contestId": 2, "index": "B", "name": "Problem B", "rating": 1500,
                 "tags": ["dp"]},
                {"contestId": 3, "index": "C", "name": "Unrated Problem",
                 "tags": []}
            ]
        }
    })";
    const std::string submissions_json = R"({
        "status": "OK",
        "result": [
            {"id": 10, "contestId": 1, "creationTimeSeconds": 100,
             "problem": {"contestId": 1, "index": "A", "name": "Problem A"},
             "verdict": "OK"},
            {"id": 11, "contestId": 2, "creationTimeSeconds": 200,
             "problem": {"contestId": 2, "index": "B", "name": "Problem B"},
             "verdict": "WRONG_ANSWER"}
        ]
    })";

    MockCodeforcesServer server;
    const auto path = dir.path / "config.toml";
    write_file(path, "[api]\nurl = \"" + server.url() + "\"\ntimeout_seconds = 5\nretries = 0\n[user]\nhandle = \"tourist\"\n");
    server.start_sequence({problems_json, submissions_json});

    std::string output;
    {
        CoutCapture capture;
        std::vector<std::string> args = {"cfrc", "-c", path.string(), "--json", "sync", "--force"};
        std::vector<char*> argv;
        argv.reserve(args.size());
        for (auto& arg : args) {
            argv.push_back(arg.data());
        }
        REQUIRE(cfrc::run_app(static_cast<int>(argv.size()), argv.data()) == 0);
        output = capture.stream.str();
    }

    const auto parsed = nlohmann::json::parse(output);
    REQUIRE(parsed["handle"] == "tourist");
    REQUIRE(parsed["problems"]["count"] == 3);
    REQUIRE(parsed["problems"]["from_cache"] == false);
    REQUIRE(parsed["submissions"]["count"] == 2);
    REQUIRE(parsed["submissions"]["from_cache"] == false);

    // Second sync should use the SQLite cache without network.
    std::string cached_output;
    {
        CoutCapture capture;
        std::vector<std::string> args = {"cfrc", "-c", path.string(), "--json", "sync"};
        std::vector<char*> argv;
        argv.reserve(args.size());
        for (auto& arg : args) {
            argv.push_back(arg.data());
        }
        REQUIRE(cfrc::run_app(static_cast<int>(argv.size()), argv.data()) == 0);
        cached_output = capture.stream.str();
    }
    const auto cached = nlohmann::json::parse(cached_output);
    REQUIRE(cached["problems"]["count"] == 3);
    REQUIRE(cached["problems"]["from_cache"] == true);
    REQUIRE(cached["submissions"]["count"] == 2);
    REQUIRE(cached["submissions"]["from_cache"] == true);

    cfrc::CacheDatabase database;
    const auto problems = database.load_problems();
    REQUIRE(problems.size() == 3);
    REQUIRE(problems[0].contest_id == 1);
    REQUIRE(problems[0].rating == 800);
    REQUIRE(problems[0].tags == std::vector<std::string>{"implementation", "math"});
    REQUIRE_FALSE(problems[2].rating.has_value());

    const auto submissions = database.load_submissions("tourist");
    REQUIRE(submissions.size() == 2);
    REQUIRE(submissions[0].id == 10);
    REQUIRE(submissions[0].solved());
    REQUIRE_FALSE(submissions[1].solved());
}

TEST_CASE("sync falls back to stale SQLite cache on API failure", "[sync]") {
    TempDir dir;
    clear_override_env();
    ScopedEnv cache_dir("CFRC_CACHE_DIR", (dir.path / "cache").string().c_str());

    MockCodeforcesServer server;
    server.start_sequence({
        R"({"status":"OK","result":{"problems":[
            {"contestId":1,"index":"A","name":"Problem A","rating":800,"tags":["math"]}
        ]}})",
        R"({"status":"OK","result":[
            {"id":1,"contestId":1,"creationTimeSeconds":10,
             "problem":{"contestId":1,"index":"A","name":"Problem A"},"verdict":"OK"}
        ]})",
    });

    cfrc::Config cfg;
    cfg.api_url = server.url();
    cfg.api_timeout_seconds = 5;
    cfg.api_retries = 0;

    cfrc::SyncOptions force;
    force.force = true;
    const auto first = cfrc::sync_codeforces_data(cfg, "tourist", force);
    REQUIRE(first.problem_count == 1);
    REQUIRE(first.submission_count == 1);
    REQUIRE_FALSE(first.problems_stale);
    REQUIRE_FALSE(first.submissions_stale);

    const std::string failure = R"({"status":"FAILED","comment":"service unavailable"})";
    server.start_sequence({failure, failure});
    const auto failed = cfrc::sync_codeforces_data(cfg, "tourist", force);
    REQUIRE(failed.problems_from_cache);
    REQUIRE(failed.problems_stale);
    REQUIRE(failed.problem_count == 1);
    REQUIRE(failed.submissions_from_cache);
    REQUIRE(failed.submissions_stale);
    REQUIRE(failed.submission_count == 1);
}
#endif

TEST_CASE("SQLite cache stores problems, submissions and sync metadata", "[database]") {
    TempDir dir;
    const auto db_path = dir.path / "cache" / "cfrc.db";

    cfrc::CacheDatabase database(db_path);
    const std::vector<cfrc::Problem> problems = {
        {1, "A", "Alpha", 800, {"implementation", "math"}},
        {2, "B", "Beta", std::nullopt, {"dp"}},
    };
    database.replace_problems(problems, "https://example.test", 1000);

    const auto loaded_problems = database.load_problems();
    REQUIRE(loaded_problems == problems);
    const auto problem_state = database.get_sync_state("problemset");
    REQUIRE(problem_state.has_value());
    REQUIRE(problem_state->api_url == "https://example.test");
    REQUIRE(problem_state->fetched_at == 1000);
    REQUIRE(problem_state->item_count == 2);

    const std::vector<cfrc::Submission> submissions = {
        {10, 1, "A", "OK", 100},
        {11, 2, "B", "WRONG_ANSWER", 200},
    };
    database.replace_submissions("tourist", submissions, "https://example.test", 2000);

    const auto loaded_submissions = database.load_submissions("tourist");
    REQUIRE(loaded_submissions == submissions);
    const auto submission_state = database.get_sync_state("submissions", "tourist");
    REQUIRE(submission_state.has_value());
    REQUIRE(submission_state->item_count == 2);
    REQUIRE(submission_state->fetched_at == 2000);

    // Replacing a handle's submissions removes old rows.
    database.replace_submissions(
        "tourist",
        {{12, 1, "A", "OK", 300}},
        "https://example.test",
        3000
    );
    const auto replaced = database.load_submissions("tourist");
    REQUIRE(replaced.size() == 1);
    REQUIRE(replaced[0].id == 12);
    REQUIRE(database.get_sync_state("submissions", "tourist")->item_count == 1);
    REQUIRE(database.load_submissions("other").empty());
}

TEST_CASE("Config path resolution honors custom path and environment", "[config]") {
    clear_override_env();
    ScopedEnv custom("CFRC_CONFIG", "/tmp/from-env.toml");
    REQUIRE(cfrc::ConfigManager::resolve_path("/tmp/explicit.toml") == fs::path("/tmp/explicit.toml"));
    REQUIRE(cfrc::ConfigManager::resolve_path() == fs::path("/tmp/from-env.toml"));

    ScopedEnv xdg("XDG_CONFIG_HOME", "/tmp/xdg-test");
    REQUIRE(cfrc::ConfigManager::resolve_path() == fs::path("/tmp/from-env.toml"));

    ScopedEnv clear_config("CFRC_CONFIG", nullptr);
    REQUIRE(cfrc::ConfigManager::resolve_path() == fs::path("/tmp/xdg-test/cfrc/config.toml"));
}
