// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#include "cfrc/infra/file_watcher.hpp"

#include "cfrc/domain/session.hpp"

#include <fstream>
#include <sstream>
#include <system_error>

namespace cfrc {

FileState read_file_state(const std::filesystem::path& path, std::int64_t max_file_bytes) {
    FileState state;
    std::error_code ec;
    const bool exists = std::filesystem::exists(path, ec);
    if (ec) {
        throw FileWatcherError("Cannot inspect file " + path.string() + ": " + ec.message());
    }
    if (!exists) {
        return state;
    }
    if (!std::filesystem::is_regular_file(path, ec)) {
        if (ec) {
            throw FileWatcherError("Cannot inspect file " + path.string() + ": " + ec.message());
        }
        throw FileWatcherError("Path is not a regular file: " + path.string());
    }
    const auto size = std::filesystem::file_size(path, ec);
    if (ec) {
        throw FileWatcherError("Cannot read size of " + path.string() + ": " + ec.message());
    }
    if (max_file_bytes >= 0 && size > static_cast<std::uintmax_t>(max_file_bytes)) {
        throw FileWatcherError(
            "File " + path.string() + " exceeds the maximum tracked size of " +
            std::to_string(max_file_bytes) + " bytes"
        );
    }

    std::ifstream input(path, std::ios::binary);
    if (!input) {
        throw FileWatcherError("Cannot open file: " + path.string());
    }
    std::ostringstream buffer;
    buffer << input.rdbuf();
    std::string content = buffer.str();
    if (content.find('\0') != std::string::npos) {
        throw FileWatcherError("File appears to be binary: " + path.string());
    }

    state.exists = true;
    state.bytes = static_cast<std::int64_t>(content.size());
    state.lines = count_lines(content);
    state.hash = content_hash(content);
    state.content = std::move(content);
    return state;
}

PollingFileWatcher::PollingFileWatcher(
    std::filesystem::path path,
    std::int64_t max_file_bytes
) : path_(std::move(path)), max_file_bytes_(max_file_bytes) {
    current_ = read_file_state(path_, max_file_bytes_);
}

std::optional<FileChange> PollingFileWatcher::poll() {
    FileState next = read_file_state(path_, max_file_bytes_);
    if (next.exists == current_.exists && next.hash == current_.hash) {
        return std::nullopt;
    }

    FileChange change;
    change.before = current_;
    change.after = next;
    if (!current_.exists && next.exists) {
        change.kind = FileChangeKind::Created;
    } else if (current_.exists && !next.exists) {
        change.kind = FileChangeKind::Deleted;
    } else {
        change.kind = FileChangeKind::Modified;
    }
    current_ = std::move(next);
    return change;
}

} // namespace cfrc
