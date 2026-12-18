#include <catch2/catch_test_macros.hpp>

#include "cfrc/app.hpp"
#include "cfrc/codeforces.hpp"
#include "cfrc/config.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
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
    (void)clear_config;
    (void)clear_handle;
    (void)clear_api;
    (void)clear_tz;
    (void)clear_timeout;
    (void)clear_retries;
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
        thread_ = std::thread([this, body = std::move(body)]() {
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
        });
    }

private:
    int listen_fd_ = -1;
    int port_ = 0;
    std::thread thread_;
};
#endif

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
