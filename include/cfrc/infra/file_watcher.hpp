// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string>

namespace cfrc {

class FileWatcherError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

struct FileState {
    bool exists = false;
    std::string content;
    std::string hash;
    std::int64_t bytes = 0;
    std::int64_t lines = 0;

    bool operator==(const FileState&) const = default;
};

/// Reads a text file state. Missing files return exists=false.
/// Throws FileWatcherError for non-regular files, binary content, or files over max_file_bytes.
FileState read_file_state(
    const std::filesystem::path& path,
    std::int64_t max_file_bytes = 2 * 1024 * 1024
);

enum class FileChangeKind {
    Created,
    Modified,
    Deleted,
};

struct FileChange {
    FileChangeKind kind = FileChangeKind::Modified;
    FileState before;
    FileState after;

    bool operator==(const FileChange&) const = default;
};

/// Platform-independent polling watcher for a single file.
class PollingFileWatcher {
public:
    PollingFileWatcher(std::filesystem::path path, std::int64_t max_file_bytes = 2 * 1024 * 1024);

    /// Compares current file content with the last observed state.
    std::optional<FileChange> poll();

    const FileState& current_state() const noexcept { return current_; }
    const std::filesystem::path& path() const noexcept { return path_; }

private:
    std::filesystem::path path_;
    std::int64_t max_file_bytes_ = 2 * 1024 * 1024;
    FileState current_;
};

} // namespace cfrc
