// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <utility>
#include <vector>

#ifndef _WIN32
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>

namespace cfrc_test {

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

} // namespace cfrc_test
#endif
