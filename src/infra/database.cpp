// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#include "cfrc/infra/database.hpp"

#include "cfrc/infra/cache.hpp"

#include <sqlite3.h>

#include <nlohmann/json.hpp>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace cfrc {

namespace {

void check_sqlite(int code, sqlite3* db, const std::string& context) {
    if (code != SQLITE_OK) {
        const char* message = db != nullptr ? sqlite3_errmsg(db) : sqlite3_errstr(code);
        throw DatabaseError(context + ": " + (message != nullptr ? message : "sqlite error"));
    }
}

void exec_sql(sqlite3* db, const char* sql) {
    char* error = nullptr;
    const int code = sqlite3_exec(db, sql, nullptr, nullptr, &error);
    if (code != SQLITE_OK) {
        std::string message = error != nullptr ? error : "sqlite error";
        if (error != nullptr) {
            sqlite3_free(error);
        }
        throw DatabaseError(message);
    }
}

class Statement {
public:
    Statement(sqlite3* db, const char* sql) : db_(db) {
        check_sqlite(
            sqlite3_prepare_v2(db_, sql, -1, &stmt_, nullptr),
            db_,
            std::string("Failed to prepare SQL: ") + sql
        );
    }

    ~Statement() {
        if (stmt_ != nullptr) {
            sqlite3_finalize(stmt_);
        }
    }

    Statement(const Statement&) = delete;
    Statement& operator=(const Statement&) = delete;

    void bind(int index, int value) {
        check_sqlite(sqlite3_bind_int(stmt_, index, value), db_, "Failed to bind int");
    }

    void bind(int index, std::int64_t value) {
        check_sqlite(sqlite3_bind_int64(stmt_, index, value), db_, "Failed to bind int64");
    }

    void bind(int index, double value) {
        check_sqlite(sqlite3_bind_double(stmt_, index, value), db_, "Failed to bind double");
    }

    void bind(int index, const std::string& value) {
        check_sqlite(
            sqlite3_bind_text(stmt_, index, value.c_str(), -1, SQLITE_TRANSIENT),
            db_,
            "Failed to bind string"
        );
    }

    void bind_blob(int index, const std::string& value) {
        check_sqlite(
            sqlite3_bind_blob(
                stmt_,
                index,
                value.data(),
                static_cast<int>(value.size()),
                SQLITE_TRANSIENT
            ),
            db_,
            "Failed to bind blob"
        );
    }

    void bind_null(int index) {
        check_sqlite(sqlite3_bind_null(stmt_, index), db_, "Failed to bind null");
    }

    bool step() {
        const int code = sqlite3_step(stmt_);
        if (code == SQLITE_ROW) {
            return true;
        }
        if (code == SQLITE_DONE) {
            return false;
        }
        check_sqlite(code, db_, "SQLite step failed");
        return false;
    }

    void reset() {
        check_sqlite(sqlite3_reset(stmt_), db_, "Failed to reset statement");
        check_sqlite(sqlite3_clear_bindings(stmt_), db_, "Failed to clear bindings");
    }

    int column_int(int column) const {
        return sqlite3_column_int(stmt_, column);
    }

    std::int64_t column_int64(int column) const {
        return sqlite3_column_int64(stmt_, column);
    }

    double column_double(int column) const {
        return sqlite3_column_double(stmt_, column);
    }

    bool column_is_null(int column) const {
        return sqlite3_column_type(stmt_, column) == SQLITE_NULL;
    }

    std::string column_text(int column) const {
        const unsigned char* text = sqlite3_column_text(stmt_, column);
        return text != nullptr ? reinterpret_cast<const char*>(text) : "";
    }

    std::optional<std::string> column_blob(int column) const {
        if (column_is_null(column)) {
            return std::nullopt;
        }
        const void* data = sqlite3_column_blob(stmt_, column);
        const int bytes = sqlite3_column_bytes(stmt_, column);
        if (data == nullptr || bytes <= 0) {
            return std::string{};
        }
        return std::string(static_cast<const char*>(data), static_cast<std::size_t>(bytes));
    }

private:
    sqlite3* db_ = nullptr;
    sqlite3_stmt* stmt_ = nullptr;
};

class Transaction {
public:
    explicit Transaction(sqlite3* db) : db_(db) {
        exec_sql(db_, "BEGIN IMMEDIATE;");
    }

    ~Transaction() {
        if (!committed_) {
            try {
                exec_sql(db_, "ROLLBACK;");
            } catch (...) {
                // Ignore rollback errors while unwinding.
            }
        }
    }

    void commit() {
        exec_sql(db_, "COMMIT;");
        committed_ = true;
    }

private:
    sqlite3* db_ = nullptr;
    bool committed_ = false;
};

void upsert_sync_state(
    sqlite3* db,
    const std::string& resource,
    const std::string& scope,
    const std::string& api_url,
    std::int64_t fetched_at,
    std::size_t item_count
) {
    Statement statement(
        db,
        "INSERT INTO sync_state(resource, scope, api_url, fetched_at, item_count) "
        "VALUES(?, ?, ?, ?, ?) "
        "ON CONFLICT(resource, scope) DO UPDATE SET "
        "api_url = excluded.api_url, fetched_at = excluded.fetched_at, item_count = excluded.item_count;"
    );
    statement.bind(1, resource);
    statement.bind(2, scope);
    statement.bind(3, api_url);
    statement.bind(4, fetched_at);
    statement.bind(5, static_cast<std::int64_t>(item_count));
    statement.step();
}

const char* kSchemaSql = R"SQL(
CREATE TABLE IF NOT EXISTS sync_state (
    resource TEXT NOT NULL,
    scope TEXT NOT NULL DEFAULT '',
    api_url TEXT NOT NULL,
    fetched_at INTEGER NOT NULL,
    item_count INTEGER NOT NULL,
    PRIMARY KEY (resource, scope)
);

CREATE TABLE IF NOT EXISTS problems (
    contest_id INTEGER NOT NULL,
    problem_index TEXT NOT NULL,
    name TEXT NOT NULL,
    rating INTEGER,
    solved_count INTEGER NOT NULL DEFAULT 0,
    PRIMARY KEY (contest_id, problem_index)
);

CREATE TABLE IF NOT EXISTS problem_tags (
    contest_id INTEGER NOT NULL,
    problem_index TEXT NOT NULL,
    tag TEXT NOT NULL,
    PRIMARY KEY (contest_id, problem_index, tag),
    FOREIGN KEY (contest_id, problem_index)
        REFERENCES problems(contest_id, problem_index) ON DELETE CASCADE
);

CREATE INDEX IF NOT EXISTS idx_problems_rating ON problems(rating);
CREATE INDEX IF NOT EXISTS idx_problem_tags_tag ON problem_tags(tag, contest_id, problem_index);

CREATE TABLE IF NOT EXISTS submissions (
    id INTEGER PRIMARY KEY,
    handle TEXT NOT NULL,
    contest_id INTEGER NOT NULL,
    problem_index TEXT NOT NULL,
    verdict TEXT NOT NULL,
    creation_time_seconds INTEGER NOT NULL
);

CREATE INDEX IF NOT EXISTS idx_submissions_handle_time
    ON submissions(handle, creation_time_seconds DESC);
CREATE INDEX IF NOT EXISTS idx_submissions_handle_problem
    ON submissions(handle, contest_id, problem_index);

CREATE TABLE IF NOT EXISTS recommendation_history (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    handle TEXT NOT NULL,
    contest_id INTEGER NOT NULL,
    problem_index TEXT NOT NULL,
    score REAL NOT NULL,
    recommended_at INTEGER NOT NULL
);

CREATE INDEX IF NOT EXISTS idx_recommendation_history_handle_time
    ON recommendation_history(handle, recommended_at DESC);

CREATE TABLE IF NOT EXISTS feedback (
    handle TEXT NOT NULL,
    contest_id INTEGER NOT NULL,
    problem_index TEXT NOT NULL,
    kind TEXT NOT NULL,
    created_at INTEGER NOT NULL,
    PRIMARY KEY (handle, contest_id, problem_index)
);

CREATE TABLE IF NOT EXISTS sessions (
    id             TEXT PRIMARY KEY,
    handle         TEXT NOT NULL,
    mode           TEXT NOT NULL DEFAULT 'problem',
    label          TEXT,
    started_at     INTEGER NOT NULL,
    ended_at       INTEGER,
    status         TEXT NOT NULL DEFAULT 'active',
    retention      TEXT NOT NULL DEFAULT 'all',
    note           TEXT,
    watcher_pid    INTEGER,
    heartbeat_at   INTEGER,
    active_seconds INTEGER DEFAULT 0,
    idle_seconds   INTEGER DEFAULT 0,
    watch_root     TEXT,
    watch_recursive INTEGER NOT NULL DEFAULT 0,
    watch_extensions TEXT
);

CREATE TABLE IF NOT EXISTS session_segments (
    id             INTEGER PRIMARY KEY AUTOINCREMENT,
    session_id     TEXT NOT NULL REFERENCES sessions(id) ON DELETE CASCADE,
    contest_id     INTEGER,
    problem_index  TEXT,
    problem_name   TEXT,
    problem_rating INTEGER,
    problem_tags   TEXT,
    label          TEXT,
    started_at     INTEGER NOT NULL,
    ended_at       INTEGER,
    source         TEXT NOT NULL DEFAULT 'explicit',
    confidence     TEXT NOT NULL DEFAULT 'high',
    confirmed      INTEGER NOT NULL DEFAULT 1,
    status         TEXT NOT NULL DEFAULT 'unknown'
);

CREATE INDEX IF NOT EXISTS idx_session_segments_session
    ON session_segments(session_id, started_at);

CREATE TABLE IF NOT EXISTS session_files (
    id             INTEGER PRIMARY KEY AUTOINCREMENT,
    session_id     TEXT NOT NULL REFERENCES sessions(id) ON DELETE CASCADE,
    segment_id     INTEGER REFERENCES session_segments(id) ON DELETE SET NULL,
    path           TEXT NOT NULL,
    language       TEXT,
    first_seen     INTEGER NOT NULL,
    last_seen      INTEGER NOT NULL,
    initial_hash   TEXT,
    final_hash     TEXT,
    start_bytes    INTEGER DEFAULT 0,
    end_bytes      INTEGER DEFAULT 0,
    end_lines      INTEGER DEFAULT 0,
    active         INTEGER NOT NULL DEFAULT 1,
    UNIQUE(session_id, path)
);

CREATE INDEX IF NOT EXISTS idx_session_files_segment
    ON session_files(segment_id);

CREATE TABLE IF NOT EXISTS session_segment_files (
    segment_id     INTEGER NOT NULL REFERENCES session_segments(id) ON DELETE CASCADE,
    file_id        INTEGER NOT NULL REFERENCES session_files(id) ON DELETE CASCADE,
    start_ts       INTEGER,
    end_ts         INTEGER,
    PRIMARY KEY (segment_id, file_id)
);

CREATE TABLE IF NOT EXISTS session_events (
    id             INTEGER PRIMARY KEY AUTOINCREMENT,
    session_id     TEXT NOT NULL REFERENCES sessions(id) ON DELETE CASCADE,
    segment_id     INTEGER REFERENCES session_segments(id) ON DELETE SET NULL,
    file_id        INTEGER REFERENCES session_files(id) ON DELETE SET NULL,
    file_path      TEXT,
    ts             INTEGER NOT NULL,
    kind           TEXT NOT NULL,
    added_lines    INTEGER DEFAULT 0,
    removed_lines  INTEGER DEFAULT 0,
    added_chars    INTEGER DEFAULT 0,
    removed_chars  INTEGER DEFAULT 0,
    bytes          INTEGER DEFAULT 0,
    lines          INTEGER DEFAULT 0,
    patch          TEXT,
    snapshot_id    INTEGER,
    submission_id  INTEGER,
    meta           TEXT
);

CREATE INDEX IF NOT EXISTS idx_session_events_session_ts
    ON session_events(session_id, ts);
CREATE INDEX IF NOT EXISTS idx_session_events_file_ts
    ON session_events(file_id, ts);

CREATE TABLE IF NOT EXISTS session_snapshots (
    id             INTEGER PRIMARY KEY AUTOINCREMENT,
    session_id     TEXT NOT NULL REFERENCES sessions(id) ON DELETE CASCADE,
    segment_id     INTEGER REFERENCES session_segments(id) ON DELETE SET NULL,
    file_id        INTEGER REFERENCES session_files(id) ON DELETE CASCADE,
    ts             INTEGER NOT NULL,
    trigger        TEXT NOT NULL,
    label          TEXT,
    hash           TEXT NOT NULL,
    size_bytes     INTEGER NOT NULL,
    lines          INTEGER NOT NULL,
    content        BLOB,
    submission_id  INTEGER
);

CREATE INDEX IF NOT EXISTS idx_session_snapshots_file_ts
    ON session_snapshots(file_id, ts);

CREATE TABLE IF NOT EXISTS session_submissions (
    session_id     TEXT NOT NULL REFERENCES sessions(id) ON DELETE CASCADE,
    submission_id  INTEGER NOT NULL,
    segment_id     INTEGER REFERENCES session_segments(id) ON DELETE SET NULL,
    verdict        TEXT NOT NULL,
    creation_time_seconds INTEGER NOT NULL,
    source         TEXT NOT NULL DEFAULT 'sync',
    PRIMARY KEY (session_id, submission_id)
);
)SQL";

bool table_has_column(sqlite3* db, const char* table, const char* column) {
    const std::string sql = std::string("PRAGMA table_info(") + table + ");";
    Statement statement(db, sql.c_str());
    while (statement.step()) {
        if (statement.column_text(1) == column) {
            return true;
        }
    }
    return false;
}

} // namespace

struct CacheDatabase::Impl {
    sqlite3* db = nullptr;
    std::filesystem::path path;
};

std::filesystem::path cache_database_path() {
    return resolve_cache_dir() / "cfrc.db";
}

CacheDatabase::CacheDatabase(const std::filesystem::path& path) {
    impl_ = new Impl{nullptr, path};

    if (path.has_parent_path() && !path.parent_path().empty()) {
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        if (ec) {
            delete impl_;
            impl_ = nullptr;
            throw DatabaseError(
                "Failed to create cache directory " + path.parent_path().string() + ": " + ec.message()
            );
        }
    }

    const int code = sqlite3_open_v2(
        path.string().c_str(),
        &impl_->db,
        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX,
        nullptr
    );
    if (code != SQLITE_OK) {
        std::string message = impl_->db != nullptr ? sqlite3_errmsg(impl_->db) : "sqlite open failed";
        if (impl_->db != nullptr) {
            sqlite3_close(impl_->db);
        }
        delete impl_;
        impl_ = nullptr;
        throw DatabaseError("Failed to open cache database " + path.string() + ": " + message);
    }

    try {
        sqlite3_busy_timeout(impl_->db, 5000);
        exec_sql(impl_->db, "PRAGMA foreign_keys = ON;");
        exec_sql(impl_->db, "PRAGMA journal_mode = WAL;");
        exec_sql(impl_->db, "PRAGMA synchronous = NORMAL;");
        exec_sql(impl_->db, kSchemaSql);
        if (!table_has_column(impl_->db, "problems", "solved_count")) {
            exec_sql(
                impl_->db,
                "ALTER TABLE problems ADD COLUMN solved_count INTEGER NOT NULL DEFAULT 0;"
            );
        }
        if (!table_has_column(impl_->db, "sessions", "watch_root")) {
            exec_sql(impl_->db, "ALTER TABLE sessions ADD COLUMN watch_root TEXT;");
        }
        if (!table_has_column(impl_->db, "sessions", "watch_recursive")) {
            exec_sql(
                impl_->db,
                "ALTER TABLE sessions ADD COLUMN watch_recursive INTEGER NOT NULL DEFAULT 0;"
            );
        }
        if (!table_has_column(impl_->db, "sessions", "watch_extensions")) {
            exec_sql(impl_->db, "ALTER TABLE sessions ADD COLUMN watch_extensions TEXT;");
        }
    } catch (...) {
        sqlite3_close(impl_->db);
        delete impl_;
        impl_ = nullptr;
        throw;
    }
}

CacheDatabase::~CacheDatabase() {
    if (impl_ != nullptr) {
        if (impl_->db != nullptr) {
            sqlite3_close(impl_->db);
        }
        delete impl_;
    }
}

void CacheDatabase::replace_problems(
    const std::vector<Problem>& problems,
    const std::string& api_url,
    std::int64_t fetched_at
) {
    Transaction transaction(impl_->db);

    exec_sql(impl_->db, "DELETE FROM problem_tags;");
    exec_sql(impl_->db, "DELETE FROM problems;");

    Statement insert_problem(
        impl_->db,
        "INSERT INTO problems(contest_id, problem_index, name, rating, solved_count) "
        "VALUES(?, ?, ?, ?, ?);"
    );
    Statement insert_tag(
        impl_->db,
        "INSERT OR IGNORE INTO problem_tags(contest_id, problem_index, tag) VALUES(?, ?, ?);"
    );

    for (const auto& problem : problems) {
        insert_problem.reset();
        insert_problem.bind(1, problem.contest_id);
        insert_problem.bind(2, problem.index);
        insert_problem.bind(3, problem.name);
        if (problem.rating) {
            insert_problem.bind(4, *problem.rating);
        } else {
            insert_problem.bind_null(4);
        }
        insert_problem.bind(5, problem.solved_count);
        insert_problem.step();

        for (const auto& tag : problem.tags) {
            insert_tag.reset();
            insert_tag.bind(1, problem.contest_id);
            insert_tag.bind(2, problem.index);
            insert_tag.bind(3, tag);
            insert_tag.step();
        }
    }

    upsert_sync_state(impl_->db, "problemset", "", api_url, fetched_at, problems.size());
    transaction.commit();
}

std::vector<Problem> CacheDatabase::load_problems() const {
    std::vector<Problem> problems;
    std::unordered_map<std::string, std::size_t> index_by_key;

    {
        Statement statement(
            impl_->db,
            "SELECT contest_id, problem_index, name, rating, solved_count "
            "FROM problems ORDER BY contest_id, problem_index;"
        );
        while (statement.step()) {
            Problem problem;
            problem.contest_id = statement.column_int(0);
            problem.index = statement.column_text(1);
            problem.name = statement.column_text(2);
            if (!statement.column_is_null(3)) {
                problem.rating = statement.column_int(3);
            }
            problem.solved_count = statement.column_int(4);
            index_by_key.emplace(problem.key(), problems.size());
            problems.push_back(std::move(problem));
        }
    }

    {
        Statement statement(
            impl_->db,
            "SELECT contest_id, problem_index, tag "
            "FROM problem_tags ORDER BY contest_id, problem_index, tag;"
        );
        while (statement.step()) {
            const std::string key = std::to_string(statement.column_int(0)) + "/" +
                statement.column_text(1);
            const auto it = index_by_key.find(key);
            if (it != index_by_key.end()) {
                problems[it->second].tags.push_back(statement.column_text(2));
            }
        }
    }

    return problems;
}

void CacheDatabase::replace_submissions(
    const std::string& handle,
    const std::vector<Submission>& submissions,
    const std::string& api_url,
    std::int64_t fetched_at
) {
    Transaction transaction(impl_->db);

    {
        Statement remove(impl_->db, "DELETE FROM submissions WHERE handle = ?;");
        remove.bind(1, handle);
        remove.step();
    }

    Statement insert(
        impl_->db,
        "INSERT OR REPLACE INTO submissions"
        "(id, handle, contest_id, problem_index, verdict, creation_time_seconds) "
        "VALUES(?, ?, ?, ?, ?, ?);"
    );
    for (const auto& submission : submissions) {
        insert.reset();
        insert.bind(1, submission.id);
        insert.bind(2, handle);
        insert.bind(3, submission.contest_id);
        insert.bind(4, submission.problem_index);
        insert.bind(5, submission.verdict);
        insert.bind(6, submission.creation_time_seconds);
        insert.step();
    }

    upsert_sync_state(impl_->db, "submissions", handle, api_url, fetched_at, submissions.size());
    transaction.commit();
}

std::vector<Submission> CacheDatabase::load_submissions(const std::string& handle) const {
    std::vector<Submission> submissions;
    Statement statement(
        impl_->db,
        "SELECT id, contest_id, problem_index, verdict, creation_time_seconds "
        "FROM submissions WHERE handle = ? ORDER BY creation_time_seconds, id;"
    );
    statement.bind(1, handle);
    while (statement.step()) {
        Submission submission;
        submission.id = statement.column_int(0);
        submission.contest_id = statement.column_int(1);
        submission.problem_index = statement.column_text(2);
        submission.verdict = statement.column_text(3);
        submission.creation_time_seconds = statement.column_int64(4);
        submissions.push_back(std::move(submission));
    }
    return submissions;
}

std::optional<SyncState> CacheDatabase::get_sync_state(
    const std::string& resource,
    const std::string& scope
) const {
    Statement statement(
        impl_->db,
        "SELECT api_url, fetched_at, item_count FROM sync_state "
        "WHERE resource = ? AND scope = ?;"
    );
    statement.bind(1, resource);
    statement.bind(2, scope);
    if (!statement.step()) {
        return std::nullopt;
    }
    SyncState state;
    state.api_url = statement.column_text(0);
    state.fetched_at = statement.column_int64(1);
    state.item_count = static_cast<std::size_t>(statement.column_int64(2));
    return state;
}

void CacheDatabase::record_recommendations(
    const std::string& handle,
    const std::vector<Recommendation>& recommendations,
    std::int64_t recommended_at
) {
    if (recommendations.empty()) {
        return;
    }
    Transaction transaction(impl_->db);
    Statement insert(
        impl_->db,
        "INSERT INTO recommendation_history"
        "(handle, contest_id, problem_index, score, recommended_at) "
        "VALUES(?, ?, ?, ?, ?);"
    );
    for (const auto& rec : recommendations) {
        insert.reset();
        insert.bind(1, handle);
        insert.bind(2, rec.problem.contest_id);
        insert.bind(3, rec.problem.index);
        insert.bind(4, rec.score);
        insert.bind(5, recommended_at);
        insert.step();
    }
    transaction.commit();
}

std::vector<RecommendationHistoryEntry> CacheDatabase::load_recommendation_history(
    const std::string& handle,
    std::size_t limit
) const {
    std::vector<RecommendationHistoryEntry> entries;
    Statement statement(
        impl_->db,
        "SELECT handle, contest_id, problem_index, score, recommended_at "
        "FROM recommendation_history WHERE handle = ? "
        "ORDER BY recommended_at DESC, id ASC LIMIT ?;"
    );
    statement.bind(1, handle);
    statement.bind(2, static_cast<std::int64_t>(limit));
    while (statement.step()) {
        RecommendationHistoryEntry entry;
        entry.handle = statement.column_text(0);
        entry.contest_id = statement.column_int(1);
        entry.problem_index = statement.column_text(2);
        entry.score = statement.column_double(3);
        entry.recommended_at = statement.column_int64(4);
        entries.push_back(std::move(entry));
    }
    return entries;
}

void CacheDatabase::set_feedback(const FeedbackEntry& entry) {
    Statement statement(
        impl_->db,
        "INSERT INTO feedback(handle, contest_id, problem_index, kind, created_at) "
        "VALUES(?, ?, ?, ?, ?) "
        "ON CONFLICT(handle, contest_id, problem_index) DO UPDATE SET "
        "kind = excluded.kind, created_at = excluded.created_at;"
    );
    statement.bind(1, entry.handle);
    statement.bind(2, entry.contest_id);
    statement.bind(3, entry.problem_index);
    statement.bind(4, feedback_to_string(entry.kind));
    statement.bind(5, entry.created_at);
    statement.step();
}

std::optional<FeedbackEntry> CacheDatabase::get_feedback(
    const std::string& handle,
    int contest_id,
    const std::string& problem_index
) const {
    Statement statement(
        impl_->db,
        "SELECT handle, contest_id, problem_index, kind, created_at "
        "FROM feedback WHERE handle = ? AND contest_id = ? AND problem_index = ?;"
    );
    statement.bind(1, handle);
    statement.bind(2, contest_id);
    statement.bind(3, problem_index);
    if (!statement.step()) {
        return std::nullopt;
    }
    const auto kind = parse_feedback_kind(statement.column_text(3));
    if (!kind) {
        return std::nullopt;
    }
    FeedbackEntry entry;
    entry.handle = statement.column_text(0);
    entry.contest_id = statement.column_int(1);
    entry.problem_index = statement.column_text(2);
    entry.kind = *kind;
    entry.created_at = statement.column_int64(4);
    return entry;
}

std::vector<FeedbackEntry> CacheDatabase::load_feedback(const std::string& handle) const {
    std::vector<FeedbackEntry> entries;
    Statement statement(
        impl_->db,
        "SELECT handle, contest_id, problem_index, kind, created_at "
        "FROM feedback WHERE handle = ? ORDER BY created_at DESC, contest_id, problem_index;"
    );
    statement.bind(1, handle);
    while (statement.step()) {
        const auto kind = parse_feedback_kind(statement.column_text(3));
        if (!kind) {
            continue;
        }
        FeedbackEntry entry;
        entry.handle = statement.column_text(0);
        entry.contest_id = statement.column_int(1);
        entry.problem_index = statement.column_text(2);
        entry.kind = *kind;
        entry.created_at = statement.column_int64(4);
        entries.push_back(std::move(entry));
    }
    return entries;
}

bool CacheDatabase::remove_feedback(
    const std::string& handle,
    int contest_id,
    const std::string& problem_index
) {
    Statement statement(
        impl_->db,
        "DELETE FROM feedback WHERE handle = ? AND contest_id = ? AND problem_index = ?;"
    );
    statement.bind(1, handle);
    statement.bind(2, contest_id);
    statement.bind(3, problem_index);
    statement.step();
    return sqlite3_changes(impl_->db) > 0;
}

void CacheDatabase::clear_feedback(const std::string& handle) {
    Statement statement(impl_->db, "DELETE FROM feedback WHERE handle = ?;");
    statement.bind(1, handle);
    statement.step();
}

void CacheDatabase::clear_recommendation_history(const std::string& handle) {
    Statement statement(impl_->db, "DELETE FROM recommendation_history WHERE handle = ?;");
    statement.bind(1, handle);
    statement.step();
}

void CacheDatabase::delete_user_submissions(const std::string& handle) {
    Transaction transaction(impl_->db);
    {
        Statement statement(impl_->db, "DELETE FROM submissions WHERE handle = ?;");
        statement.bind(1, handle);
        statement.step();
    }
    {
        Statement statement(
            impl_->db,
            "DELETE FROM sync_state WHERE resource = 'submissions' AND scope = ?;"
        );
        statement.bind(1, handle);
        statement.step();
    }
    transaction.commit();
}

void CacheDatabase::delete_user_data(const std::string& handle) {
    Transaction transaction(impl_->db);
    {
        Statement statement(impl_->db, "DELETE FROM sessions WHERE handle = ?;");
        statement.bind(1, handle);
        statement.step();
    }
    {
        Statement statement(impl_->db, "DELETE FROM submissions WHERE handle = ?;");
        statement.bind(1, handle);
        statement.step();
    }
    {
        Statement statement(impl_->db, "DELETE FROM feedback WHERE handle = ?;");
        statement.bind(1, handle);
        statement.step();
    }
    {
        Statement statement(impl_->db, "DELETE FROM recommendation_history WHERE handle = ?;");
        statement.bind(1, handle);
        statement.step();
    }
    {
        Statement statement(
            impl_->db,
            "DELETE FROM sync_state WHERE resource = 'submissions' AND scope = ?;"
        );
        statement.bind(1, handle);
        statement.step();
    }
    transaction.commit();
}

void CacheDatabase::clear_all_cache() {
    Transaction transaction(impl_->db);
    exec_sql(impl_->db, "DELETE FROM sessions;");
    exec_sql(impl_->db, "DELETE FROM recommendation_history;");
    exec_sql(impl_->db, "DELETE FROM feedback;");
    exec_sql(impl_->db, "DELETE FROM submissions;");
    exec_sql(impl_->db, "DELETE FROM problem_tags;");
    exec_sql(impl_->db, "DELETE FROM problems;");
    exec_sql(impl_->db, "DELETE FROM sync_state;");
    transaction.commit();
}

namespace {

template <typename T>
void bind_optional_int(Statement& stmt, int index, const std::optional<T>& value) {
    if (value) {
        stmt.bind(index, static_cast<std::int64_t>(*value));
    } else {
        stmt.bind_null(index);
    }
}

Session read_session_row(Statement& stmt) {
    Session session;
    session.id = stmt.column_text(0);
    session.handle = stmt.column_text(1);
    session.mode = parse_session_mode(stmt.column_text(2)).value_or(SessionMode::Problem);
    session.label = stmt.column_text(3);
    session.started_at = stmt.column_int64(4);
    if (!stmt.column_is_null(5)) {
        session.ended_at = stmt.column_int64(5);
    }
    session.status = parse_session_status(stmt.column_text(6)).value_or(SessionStatus::Active);
    session.retention = parse_retention_mode(stmt.column_text(7)).value_or(RetentionMode::All);
    session.note = stmt.column_text(8);
    session.watcher_pid = stmt.column_int64(9);
    session.heartbeat_at = stmt.column_int64(10);
    session.active_seconds = stmt.column_int64(11);
    session.idle_seconds = stmt.column_int64(12);
    session.watch_root = stmt.column_text(13);
    session.watch_recursive = stmt.column_int(14) != 0;
    const std::string extensions_json = stmt.column_text(15);
    if (!extensions_json.empty()) {
        try {
            session.watch_extensions =
                nlohmann::json::parse(extensions_json).get<std::vector<std::string>>();
        } catch (...) {
            session.watch_extensions.clear();
        }
    }
    return session;
}

const char* kSessionSelect =
    "SELECT id, handle, mode, label, started_at, ended_at, status, retention, note, "
    "watcher_pid, heartbeat_at, active_seconds, idle_seconds, watch_root, watch_recursive, "
    "watch_extensions FROM sessions ";

} // namespace

void CacheDatabase::insert_session(const Session& session) {
    Statement statement(
        impl_->db,
        "INSERT INTO sessions(id, handle, mode, label, started_at, ended_at, status, retention, "
        "note, watcher_pid, heartbeat_at, active_seconds, idle_seconds, watch_root, "
        "watch_recursive, watch_extensions) VALUES(?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?);"
    );
    statement.bind(1, session.id);
    statement.bind(2, session.handle);
    statement.bind(3, session_mode_to_string(session.mode));
    statement.bind(4, session.label);
    statement.bind(5, session.started_at);
    bind_optional_int(statement, 6, session.ended_at);
    statement.bind(7, session_status_to_string(session.status));
    statement.bind(8, retention_mode_to_string(session.retention));
    statement.bind(9, session.note);
    statement.bind(10, session.watcher_pid);
    statement.bind(11, session.heartbeat_at);
    statement.bind(12, session.active_seconds);
    statement.bind(13, session.idle_seconds);
    if (session.watch_root.empty()) {
        statement.bind_null(14);
    } else {
        statement.bind(14, session.watch_root);
    }
    statement.bind(15, session.watch_recursive ? 1 : 0);
    statement.bind(16, nlohmann::json(session.watch_extensions).dump());
    statement.step();
}

void CacheDatabase::update_session_status(const std::string& id, SessionStatus status) {
    Statement statement(impl_->db, "UPDATE sessions SET status = ? WHERE id = ?;");
    statement.bind(1, session_status_to_string(status));
    statement.bind(2, id);
    statement.step();
}

void CacheDatabase::update_session_watcher(
    const std::string& id,
    std::int64_t watcher_pid,
    std::int64_t heartbeat_at
) {
    Statement statement(
        impl_->db,
        "UPDATE sessions SET watcher_pid = ?, heartbeat_at = ? WHERE id = ?;"
    );
    statement.bind(1, watcher_pid);
    statement.bind(2, heartbeat_at);
    statement.bind(3, id);
    statement.step();
}

void CacheDatabase::update_session_retention(const std::string& id, RetentionMode retention) {
    Statement statement(impl_->db, "UPDATE sessions SET retention = ? WHERE id = ?;");
    statement.bind(1, retention_mode_to_string(retention));
    statement.bind(2, id);
    statement.step();
}

void CacheDatabase::update_session_mode(const std::string& id, SessionMode mode) {
    Statement statement(impl_->db, "UPDATE sessions SET mode = ? WHERE id = ?;");
    statement.bind(1, session_mode_to_string(mode));
    statement.bind(2, id);
    statement.step();
}

void CacheDatabase::update_session_note(const std::string& id, const std::string& note) {
    Statement statement(impl_->db, "UPDATE sessions SET note = ? WHERE id = ?;");
    statement.bind(1, note);
    statement.bind(2, id);
    statement.step();
}

void CacheDatabase::delete_session(const std::string& id) {
    Statement statement(impl_->db, "DELETE FROM sessions WHERE id = ?;");
    statement.bind(1, id);
    statement.step();
}

void CacheDatabase::finalize_session(
    const std::string& id,
    SessionStatus status,
    std::int64_t ended_at,
    std::int64_t active_seconds,
    std::int64_t idle_seconds
) {
    Statement statement(
        impl_->db,
        "UPDATE sessions SET status = ?, ended_at = ?, active_seconds = ?, idle_seconds = ? "
        "WHERE id = ?;"
    );
    statement.bind(1, session_status_to_string(status));
    statement.bind(2, ended_at);
    statement.bind(3, active_seconds);
    statement.bind(4, idle_seconds);
    statement.bind(5, id);
    statement.step();
}

std::optional<Session> CacheDatabase::load_session(const std::string& id) const {
    Statement statement(impl_->db, (std::string(kSessionSelect) + "WHERE id = ?;").c_str());
    statement.bind(1, id);
    if (!statement.step()) {
        return std::nullopt;
    }
    return read_session_row(statement);
}

std::optional<Session> CacheDatabase::find_active_session(const std::string& handle) const {
    Statement statement(
        impl_->db,
        (std::string(kSessionSelect) +
         "WHERE handle = ? AND status IN ('active', 'stopping') "
         "ORDER BY started_at DESC, id DESC LIMIT 1;").c_str()
    );
    statement.bind(1, handle);
    if (!statement.step()) {
        return std::nullopt;
    }
    return read_session_row(statement);
}

std::vector<Session> CacheDatabase::list_sessions(const std::string& handle, std::size_t limit) const {
    std::vector<Session> sessions;
    Statement statement(
        impl_->db,
        (std::string(kSessionSelect) +
         "WHERE handle = ? ORDER BY started_at DESC, id DESC LIMIT ?;").c_str()
    );
    statement.bind(1, handle);
    statement.bind(2, static_cast<std::int64_t>(limit));
    while (statement.step()) {
        sessions.push_back(read_session_row(statement));
    }
    return sessions;
}

void CacheDatabase::insert_session_segment(SessionSegment& segment) {
    Statement statement(
        impl_->db,
        "INSERT INTO session_segments(session_id, contest_id, problem_index, problem_name, "
        "problem_rating, problem_tags, label, started_at, ended_at, source, confidence, "
        "confirmed, status) VALUES(?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?);"
    );
    statement.bind(1, segment.session_id);
    bind_optional_int(statement, 2, segment.contest_id);
    if (!segment.problem_index.empty() || segment.contest_id) {
        statement.bind(3, segment.problem_index);
    } else {
        statement.bind_null(3);
    }
    statement.bind(4, segment.problem_name);
    bind_optional_int(statement, 5, segment.problem_rating);
    statement.bind(6, nlohmann::json(segment.problem_tags).dump());
    statement.bind(7, segment.label);
    statement.bind(8, segment.started_at);
    bind_optional_int(statement, 9, segment.ended_at);
    statement.bind(10, segment.source);
    statement.bind(11, segment.confidence);
    statement.bind(12, segment.confirmed ? 1 : 0);
    statement.bind(13, segment.status);
    statement.step();
    segment.id = static_cast<int>(sqlite3_last_insert_rowid(impl_->db));
}

std::vector<SessionSegment> CacheDatabase::load_session_segments(const std::string& session_id) const {
    std::vector<SessionSegment> segments;
    Statement statement(
        impl_->db,
        "SELECT id, session_id, contest_id, problem_index, problem_name, problem_rating, "
        "problem_tags, label, started_at, ended_at, source, confidence, confirmed, status "
        "FROM session_segments WHERE session_id = ? ORDER BY started_at, id;"
    );
    statement.bind(1, session_id);
    while (statement.step()) {
        SessionSegment segment;
        segment.id = statement.column_int(0);
        segment.session_id = statement.column_text(1);
        if (!statement.column_is_null(2)) {
            segment.contest_id = statement.column_int(2);
        }
        segment.problem_index = statement.column_text(3);
        segment.problem_name = statement.column_text(4);
        if (!statement.column_is_null(5)) {
            segment.problem_rating = statement.column_int(5);
        }
        const std::string tags_json = statement.column_text(6);
        if (!tags_json.empty()) {
            try {
                segment.problem_tags = nlohmann::json::parse(tags_json).get<std::vector<std::string>>();
            } catch (...) {
                segment.problem_tags.clear();
            }
        }
        segment.label = statement.column_text(7);
        segment.started_at = statement.column_int64(8);
        if (!statement.column_is_null(9)) {
            segment.ended_at = statement.column_int64(9);
        }
        segment.source = statement.column_text(10);
        segment.confidence = statement.column_text(11);
        segment.confirmed = statement.column_int(12) != 0;
        segment.status = statement.column_text(13);
        segments.push_back(std::move(segment));
    }
    return segments;
}

void CacheDatabase::update_session_segment(const SessionSegment& segment) {
    Statement statement(
        impl_->db,
        "UPDATE session_segments SET contest_id = ?, problem_index = ?, problem_name = ?, "
        "problem_rating = ?, problem_tags = ?, label = ?, started_at = ?, ended_at = ?, "
        "source = ?, confidence = ?, confirmed = ?, status = ? WHERE id = ?;"
    );
    bind_optional_int(statement, 1, segment.contest_id);
    if (!segment.problem_index.empty() || segment.contest_id) {
        statement.bind(2, segment.problem_index);
    } else {
        statement.bind_null(2);
    }
    statement.bind(3, segment.problem_name);
    bind_optional_int(statement, 4, segment.problem_rating);
    statement.bind(5, nlohmann::json(segment.problem_tags).dump());
    statement.bind(6, segment.label);
    statement.bind(7, segment.started_at);
    bind_optional_int(statement, 8, segment.ended_at);
    statement.bind(9, segment.source);
    statement.bind(10, segment.confidence);
    statement.bind(11, segment.confirmed ? 1 : 0);
    statement.bind(12, segment.status);
    statement.bind(13, segment.id);
    statement.step();
}

void CacheDatabase::delete_session_segment(int segment_id) {
    Statement statement(impl_->db, "DELETE FROM session_segments WHERE id = ?;");
    statement.bind(1, segment_id);
    statement.step();
}

void CacheDatabase::update_session_segment_references(
    const std::string& session_id,
    int from_segment_id,
    int to_segment_id
) {
    Transaction transaction(impl_->db);
    {
        Statement statement(
            impl_->db,
            "UPDATE session_events SET segment_id = ? WHERE session_id = ? AND segment_id = ?;"
        );
        statement.bind(1, to_segment_id);
        statement.bind(2, session_id);
        statement.bind(3, from_segment_id);
        statement.step();
    }
    {
        Statement statement(
            impl_->db,
            "UPDATE session_snapshots SET segment_id = ? WHERE session_id = ? AND segment_id = ?;"
        );
        statement.bind(1, to_segment_id);
        statement.bind(2, session_id);
        statement.bind(3, from_segment_id);
        statement.step();
    }
    {
        Statement statement(
            impl_->db,
            "UPDATE session_submissions SET segment_id = ? WHERE session_id = ? AND segment_id = ?;"
        );
        statement.bind(1, to_segment_id);
        statement.bind(2, session_id);
        statement.bind(3, from_segment_id);
        statement.step();
    }
    {
        Statement statement(
            impl_->db,
            "UPDATE session_files SET segment_id = ? WHERE session_id = ? AND segment_id = ?;"
        );
        statement.bind(1, to_segment_id);
        statement.bind(2, session_id);
        statement.bind(3, from_segment_id);
        statement.step();
    }
    transaction.commit();
}

void CacheDatabase::reassign_session_file_range(
    const std::string& session_id,
    int file_id,
    std::int64_t from_ts,
    std::int64_t to_ts,
    int target_segment_id
) {
    Transaction transaction(impl_->db);
    {
        Statement statement(
            impl_->db,
            "UPDATE session_events SET segment_id = ? WHERE session_id = ? AND file_id = ? "
            "AND ts >= ? AND ts <= ?;"
        );
        statement.bind(1, target_segment_id);
        statement.bind(2, session_id);
        statement.bind(3, file_id);
        statement.bind(4, from_ts);
        statement.bind(5, to_ts);
        statement.step();
    }
    {
        Statement statement(
            impl_->db,
            "UPDATE session_snapshots SET segment_id = ? WHERE session_id = ? AND file_id = ? "
            "AND ts >= ? AND ts <= ?;"
        );
        statement.bind(1, target_segment_id);
        statement.bind(2, session_id);
        statement.bind(3, file_id);
        statement.bind(4, from_ts);
        statement.bind(5, to_ts);
        statement.step();
    }
    transaction.commit();
}

void CacheDatabase::update_session_event_segment(int event_id, int segment_id) {
    Statement statement(impl_->db, "UPDATE session_events SET segment_id = ? WHERE id = ?;");
    statement.bind(1, segment_id);
    statement.bind(2, event_id);
    statement.step();
}

void CacheDatabase::update_session_snapshot_segment(int snapshot_id, int segment_id) {
    Statement statement(impl_->db, "UPDATE session_snapshots SET segment_id = ? WHERE id = ?;");
    statement.bind(1, segment_id);
    statement.bind(2, snapshot_id);
    statement.step();
}

void CacheDatabase::upsert_session_segment_file(
    int segment_id,
    int file_id,
    std::int64_t start_ts,
    std::optional<std::int64_t> end_ts
) {
    Statement statement(
        impl_->db,
        "INSERT INTO session_segment_files(segment_id, file_id, start_ts, end_ts) "
        "VALUES(?, ?, ?, ?) ON CONFLICT(segment_id, file_id) DO UPDATE SET "
        "start_ts = COALESCE(session_segment_files.start_ts, excluded.start_ts), "
        "end_ts = excluded.end_ts;"
    );
    statement.bind(1, segment_id);
    statement.bind(2, file_id);
    statement.bind(3, start_ts);
    bind_optional_int(statement, 4, end_ts);
    statement.step();
}

void CacheDatabase::insert_session_file(SessionFile& file) {
    Statement statement(
        impl_->db,
        "INSERT INTO session_files(session_id, segment_id, path, language, first_seen, "
        "last_seen, initial_hash, final_hash, start_bytes, end_bytes, end_lines, active) "
        "VALUES(?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?);"
    );
    statement.bind(1, file.session_id);
    bind_optional_int(statement, 2, file.segment_id);
    statement.bind(3, file.path);
    statement.bind(4, file.language);
    statement.bind(5, file.first_seen);
    statement.bind(6, file.last_seen);
    statement.bind(7, file.initial_hash);
    statement.bind(8, file.final_hash);
    statement.bind(9, file.start_bytes);
    statement.bind(10, file.end_bytes);
    statement.bind(11, file.end_lines);
    statement.bind(12, file.active ? 1 : 0);
    statement.step();
    file.id = static_cast<int>(sqlite3_last_insert_rowid(impl_->db));
}

void CacheDatabase::update_session_file(const SessionFile& file) {
    Statement statement(
        impl_->db,
        "UPDATE session_files SET segment_id = ?, last_seen = ?, final_hash = ?, end_bytes = ?, "
        "end_lines = ?, active = ? WHERE id = ?;"
    );
    bind_optional_int(statement, 1, file.segment_id);
    statement.bind(2, file.last_seen);
    statement.bind(3, file.final_hash);
    statement.bind(4, file.end_bytes);
    statement.bind(5, file.end_lines);
    statement.bind(6, file.active ? 1 : 0);
    statement.bind(7, file.id);
    statement.step();
}

std::vector<SessionFile> CacheDatabase::load_session_files(const std::string& session_id) const {
    std::vector<SessionFile> files;
    Statement statement(
        impl_->db,
        "SELECT id, session_id, segment_id, path, language, first_seen, last_seen, "
        "initial_hash, final_hash, start_bytes, end_bytes, end_lines, active "
        "FROM session_files WHERE session_id = ? ORDER BY id;"
    );
    statement.bind(1, session_id);
    while (statement.step()) {
        SessionFile file;
        file.id = statement.column_int(0);
        file.session_id = statement.column_text(1);
        if (!statement.column_is_null(2)) {
            file.segment_id = statement.column_int(2);
        }
        file.path = statement.column_text(3);
        file.language = statement.column_text(4);
        file.first_seen = statement.column_int64(5);
        file.last_seen = statement.column_int64(6);
        file.initial_hash = statement.column_text(7);
        file.final_hash = statement.column_text(8);
        file.start_bytes = statement.column_int64(9);
        file.end_bytes = statement.column_int64(10);
        file.end_lines = statement.column_int64(11);
        file.active = statement.column_int(12) != 0;
        files.push_back(std::move(file));
    }
    return files;
}

void CacheDatabase::insert_session_event(SessionEvent& event) {
    Statement statement(
        impl_->db,
        "INSERT INTO session_events(session_id, segment_id, file_id, file_path, ts, kind, "
        "added_lines, removed_lines, added_chars, removed_chars, bytes, lines, patch, "
        "snapshot_id, submission_id, meta) "
        "VALUES(?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?);"
    );
    statement.bind(1, event.session_id);
    bind_optional_int(statement, 2, event.segment_id);
    bind_optional_int(statement, 3, event.file_id);
    statement.bind(4, event.file_path);
    statement.bind(5, event.ts);
    statement.bind(6, session_event_kind_to_string(event.kind));
    statement.bind(7, event.added_lines);
    statement.bind(8, event.removed_lines);
    statement.bind(9, event.added_chars);
    statement.bind(10, event.removed_chars);
    statement.bind(11, event.bytes);
    statement.bind(12, event.lines);
    statement.bind(13, event.patch);
    bind_optional_int(statement, 14, event.snapshot_id);
    bind_optional_int(statement, 15, event.submission_id);
    statement.bind(16, event.meta);
    statement.step();
    event.id = static_cast<int>(sqlite3_last_insert_rowid(impl_->db));
}

std::vector<SessionEvent> CacheDatabase::load_session_events(const std::string& session_id) const {
    std::vector<SessionEvent> events;
    Statement statement(
        impl_->db,
        "SELECT id, session_id, segment_id, file_id, file_path, ts, kind, added_lines, "
        "removed_lines, added_chars, removed_chars, bytes, lines, patch, snapshot_id, "
        "submission_id, meta FROM session_events WHERE session_id = ? ORDER BY ts, id;"
    );
    statement.bind(1, session_id);
    while (statement.step()) {
        SessionEvent event;
        event.id = statement.column_int(0);
        event.session_id = statement.column_text(1);
        if (!statement.column_is_null(2)) {
            event.segment_id = statement.column_int(2);
        }
        if (!statement.column_is_null(3)) {
            event.file_id = statement.column_int(3);
        }
        event.file_path = statement.column_text(4);
        event.ts = statement.column_int64(5);
        event.kind = parse_session_event_kind(statement.column_text(6)).value_or(SessionEventKind::Change);
        event.added_lines = statement.column_int(7);
        event.removed_lines = statement.column_int(8);
        event.added_chars = statement.column_int(9);
        event.removed_chars = statement.column_int(10);
        event.bytes = statement.column_int64(11);
        event.lines = statement.column_int64(12);
        event.patch = statement.column_text(13);
        if (!statement.column_is_null(14)) {
            event.snapshot_id = statement.column_int(14);
        }
        if (!statement.column_is_null(15)) {
            event.submission_id = statement.column_int(15);
        }
        event.meta = statement.column_text(16);
        events.push_back(std::move(event));
    }
    return events;
}

void CacheDatabase::insert_session_snapshot(SessionSnapshot& snapshot) {
    Statement statement(
        impl_->db,
        "INSERT INTO session_snapshots(session_id, segment_id, file_id, ts, trigger, label, "
        "hash, size_bytes, lines, content, submission_id) VALUES(?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?);"
    );
    statement.bind(1, snapshot.session_id);
    bind_optional_int(statement, 2, snapshot.segment_id);
    bind_optional_int(statement, 3, snapshot.file_id);
    statement.bind(4, snapshot.ts);
    statement.bind(5, snapshot_trigger_to_string(snapshot.trigger));
    statement.bind(6, snapshot.label);
    statement.bind(7, snapshot.hash);
    statement.bind(8, snapshot.size_bytes);
    statement.bind(9, snapshot.lines);
    if (snapshot.content) {
        statement.bind_blob(10, *snapshot.content);
    } else {
        statement.bind_null(10);
    }
    bind_optional_int(statement, 11, snapshot.submission_id);
    statement.step();
    snapshot.id = static_cast<int>(sqlite3_last_insert_rowid(impl_->db));
}

namespace {

SessionSnapshot read_snapshot_row(Statement& statement, bool content_selected) {
    SessionSnapshot snapshot;
    snapshot.id = statement.column_int(0);
    snapshot.session_id = statement.column_text(1);
    if (!statement.column_is_null(2)) {
        snapshot.segment_id = statement.column_int(2);
    }
    if (!statement.column_is_null(3)) {
        snapshot.file_id = statement.column_int(3);
    }
    snapshot.ts = statement.column_int64(4);
    snapshot.trigger = parse_snapshot_trigger(statement.column_text(5)).value_or(SnapshotTrigger::Start);
    snapshot.label = statement.column_text(6);
    snapshot.hash = statement.column_text(7);
    snapshot.size_bytes = statement.column_int64(8);
    snapshot.lines = statement.column_int64(9);
    if (content_selected) {
        snapshot.content = statement.column_blob(10);
    }
    if (!statement.column_is_null(11)) {
        snapshot.submission_id = statement.column_int(11);
    }
    snapshot.has_content = statement.column_int(12) != 0;
    return snapshot;
}

} // namespace

std::vector<SessionSnapshot> CacheDatabase::load_session_snapshots(
    const std::string& session_id,
    bool include_content
) const {
    std::vector<SessionSnapshot> snapshots;
    const std::string columns = include_content
        ? "id, session_id, segment_id, file_id, ts, trigger, label, hash, size_bytes, lines, content, submission_id, content IS NOT NULL"
        : "id, session_id, segment_id, file_id, ts, trigger, label, hash, size_bytes, lines, NULL, submission_id, content IS NOT NULL";
    const std::string sql =
        "SELECT " + columns + " FROM session_snapshots " +
        "WHERE session_id = ? ORDER BY ts, id;";
    Statement statement(impl_->db, sql.c_str());
    statement.bind(1, session_id);
    while (statement.step()) {
        snapshots.push_back(read_snapshot_row(statement, include_content));
    }
    return snapshots;
}

std::optional<SessionSnapshot> CacheDatabase::load_latest_session_snapshot(int file_id) const {
    Statement statement(
        impl_->db,
        "SELECT id, session_id, segment_id, file_id, ts, trigger, label, hash, size_bytes, lines, "
        "NULL, submission_id, content IS NOT NULL FROM session_snapshots WHERE file_id = ? "
        "ORDER BY ts DESC, id DESC LIMIT 1;"
    );
    statement.bind(1, file_id);
    if (!statement.step()) {
        return std::nullopt;
    }
    return read_snapshot_row(statement, false);
}

std::optional<SessionSnapshot> CacheDatabase::load_session_snapshot(int id, bool include_content) const {
    const std::string sql = include_content
        ? "SELECT id, session_id, segment_id, file_id, ts, trigger, label, hash, size_bytes, lines, "
          "content, submission_id, content IS NOT NULL FROM session_snapshots WHERE id = ?;"
        : "SELECT id, session_id, segment_id, file_id, ts, trigger, label, hash, size_bytes, lines, "
          "NULL, submission_id, content IS NOT NULL FROM session_snapshots WHERE id = ?;";
    Statement statement(impl_->db, sql.c_str());
    statement.bind(1, id);
    if (!statement.step()) {
        return std::nullopt;
    }
    return read_snapshot_row(statement, include_content);
}

void CacheDatabase::update_session_snapshot_content(
    int id,
    const std::optional<std::string>& content
) {
    Statement statement(impl_->db, "UPDATE session_snapshots SET content = ? WHERE id = ?;");
    if (content) {
        statement.bind_blob(1, *content);
    } else {
        statement.bind_null(1);
    }
    statement.bind(2, id);
    statement.step();
}

void CacheDatabase::update_session_snapshot_metadata(const SessionSnapshot& snapshot) {
    Statement statement(
        impl_->db,
        "UPDATE session_snapshots SET label = ?, submission_id = ? WHERE id = ?;"
    );
    statement.bind(1, snapshot.label);
    bind_optional_int(statement, 2, snapshot.submission_id);
    statement.bind(3, snapshot.id);
    statement.step();
}

void CacheDatabase::upsert_session_submission(const SessionSubmission& submission) {
    Statement statement(
        impl_->db,
        "INSERT INTO session_submissions(session_id, submission_id, segment_id, verdict, "
        "creation_time_seconds, source) VALUES(?, ?, ?, ?, ?, ?) "
        "ON CONFLICT(session_id, submission_id) DO UPDATE SET "
        "segment_id = excluded.segment_id, verdict = excluded.verdict, "
        "creation_time_seconds = excluded.creation_time_seconds, source = excluded.source;"
    );
    statement.bind(1, submission.session_id);
    statement.bind(2, submission.submission_id);
    bind_optional_int(statement, 3, submission.segment_id);
    statement.bind(4, submission.verdict);
    statement.bind(5, submission.creation_time_seconds);
    statement.bind(6, submission.source);
    statement.step();
}

std::vector<SessionSubmission> CacheDatabase::load_session_submissions(
    const std::string& session_id
) const {
    std::vector<SessionSubmission> submissions;
    Statement statement(
        impl_->db,
        "SELECT session_id, submission_id, segment_id, verdict, creation_time_seconds, source "
        "FROM session_submissions WHERE session_id = ? "
        "ORDER BY creation_time_seconds, submission_id;"
    );
    statement.bind(1, session_id);
    while (statement.step()) {
        SessionSubmission submission;
        submission.session_id = statement.column_text(0);
        submission.submission_id = statement.column_int(1);
        if (!statement.column_is_null(2)) {
            submission.segment_id = statement.column_int(2);
        }
        submission.verdict = statement.column_text(3);
        submission.creation_time_seconds = statement.column_int64(4);
        submission.source = statement.column_text(5);
        submissions.push_back(std::move(submission));
    }
    return submissions;
}

std::size_t CacheDatabase::count_session_snapshots(const std::string& session_id) const {
    Statement statement(
        impl_->db,
        "SELECT COUNT(*) FROM session_snapshots WHERE session_id = ?;"
    );
    statement.bind(1, session_id);
    if (!statement.step()) {
        return 0;
    }
    return static_cast<std::size_t>(statement.column_int64(0));
}

std::size_t CacheDatabase::count_sessions(const std::string& handle) const {
    Statement statement(impl_->db, "SELECT COUNT(*) FROM sessions WHERE handle = ?;");
    statement.bind(1, handle);
    if (!statement.step()) {
        return 0;
    }
    return static_cast<std::size_t>(statement.column_int64(0));
}

std::size_t CacheDatabase::count_session_snapshots_for_handle(const std::string& handle) const {
    Statement statement(
        impl_->db,
        "SELECT COUNT(*) FROM session_snapshots s JOIN sessions ss ON ss.id = s.session_id "
        "WHERE ss.handle = ?;"
    );
    statement.bind(1, handle);
    if (!statement.step()) {
        return 0;
    }
    return static_cast<std::size_t>(statement.column_int64(0));
}

std::int64_t CacheDatabase::session_stored_bytes(const std::string& handle) const {
    Statement statement(
        impl_->db,
        "SELECT COALESCE(SUM(s.size_bytes), 0) FROM session_snapshots s "
        "JOIN sessions ss ON ss.id = s.session_id "
        "WHERE ss.handle = ? AND s.content IS NOT NULL;"
    );
    statement.bind(1, handle);
    if (!statement.step()) {
        return 0;
    }
    return statement.column_int64(0);
}

namespace {

std::int64_t count_rows(sqlite3* db, const char* sql, const std::string* handle = nullptr) {
    Statement statement(db, sql);
    if (handle != nullptr) {
        statement.bind(1, *handle);
    }
    if (!statement.step()) {
        return 0;
    }
    return statement.column_int64(0);
}

} // namespace

std::size_t CacheDatabase::count_problems() const {
    return static_cast<std::size_t>(count_rows(impl_->db, "SELECT COUNT(*) FROM problems;"));
}

std::size_t CacheDatabase::count_submissions(const std::string& handle) const {
    return static_cast<std::size_t>(
        count_rows(impl_->db, "SELECT COUNT(*) FROM submissions WHERE handle = ?;", &handle)
    );
}

std::size_t CacheDatabase::count_feedback(const std::string& handle) const {
    return static_cast<std::size_t>(
        count_rows(impl_->db, "SELECT COUNT(*) FROM feedback WHERE handle = ?;", &handle)
    );
}

std::size_t CacheDatabase::count_recommendation_history(const std::string& handle) const {
    return static_cast<std::size_t>(
        count_rows(
            impl_->db,
            "SELECT COUNT(*) FROM recommendation_history WHERE handle = ?;",
            &handle
        )
    );
}

} // namespace cfrc
