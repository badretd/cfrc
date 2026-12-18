// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <catch2/catch_test_macros.hpp>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>

namespace cfrc_test {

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

    ScopedEnv(std::string env_name, const char* value) : name(std::move(env_name)) {
        if (const char* old = std::getenv(name.c_str()); old != nullptr) {
            had_value = true;
            old_value = old;
        }
        set_value(value);
    }

    ~ScopedEnv() {
        if (had_value && old_value) {
            set_value(old_value->c_str());
        } else {
            set_value(nullptr);
        }
    }

private:
    void set_value(const char* value) {
#ifdef _WIN32
        _putenv_s(name.c_str(), value != nullptr ? value : "");
#else
        if (value != nullptr) {
            setenv(name.c_str(), value, 1);
        } else {
            unsetenv(name.c_str());
        }
#endif
    }
};

inline void clear_override_env() {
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

inline void write_file(const fs::path& path, const std::string& content) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    REQUIRE(out.good());
    out << content;
}

struct CoutCapture {
    std::ostringstream stream;
    std::streambuf* old = nullptr;

    CoutCapture() : old(std::cout.rdbuf(stream.rdbuf())) {}
    ~CoutCapture() { std::cout.rdbuf(old); }
};

} // namespace cfrc_test
