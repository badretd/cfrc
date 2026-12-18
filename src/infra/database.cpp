// SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
// SPDX-License-Identifier: Apache-2.0
#include "cfrc/infra/database.hpp"

#include "cfrc/infra/cache.hpp"

#include <sqlite3.h>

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
    exec_sql(impl_->db, "DELETE FROM recommendation_history;");
    exec_sql(impl_->db, "DELETE FROM feedback;");
    exec_sql(impl_->db, "DELETE FROM submissions;");
    exec_sql(impl_->db, "DELETE FROM problem_tags;");
    exec_sql(impl_->db, "DELETE FROM problems;");
    exec_sql(impl_->db, "DELETE FROM sync_state;");
    transaction.commit();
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
