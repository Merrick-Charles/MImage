#pragma once
#include "Core/TimelineRequest.h"
#include <sqlite3.h>
#include <chrono>
#include <stdexcept>
#include <thread>
#include <utility>

namespace mimage::data {

// Owns a dedicated read connection, so cancelling a page cannot interrupt the
// shared connection's imports, thumbnail updates, or queries from other pages.
class TimelineReadSession {
public:
    TimelineReadSession(sqlite3* connection, core::TimelineRequest request)
        : db(connection), context(std::move(request)) {
        if (!db) throw std::runtime_error("Cannot open timeline read connection");
        sqlite3_progress_handler(db, 1000, [](void* state) {
            return static_cast<TimelineReadSession*>(state)->context->IsCancelled() ? 1 : 0;
        }, this);
        sqlite3_busy_handler(db, [](void* state, int attempts) {
            auto self = static_cast<TimelineReadSession*>(state);
            if (self->context->IsCancelled() || attempts >= 100) return 0;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            return self->context->IsCancelled() ? 0 : 1;
        }, this);
        // Count, bucket statistics and the first page must share one snapshot
        // while a folder scan or watcher may be changing the library.
        if (sqlite3_exec(db, "BEGIN;", nullptr, nullptr, nullptr) != SQLITE_OK) {
            const std::string error = sqlite3_errmsg(db);
            sqlite3_close(db);
            throw std::runtime_error(error);
        }
    }
    ~TimelineReadSession() { sqlite3_close(db); }
    TimelineReadSession(const TimelineReadSession&) = delete;
    TimelineReadSession& operator=(const TimelineReadSession&) = delete;
    sqlite3* Handle() const { return db; }
    // Repositories historically return partial/empty data on SQLite errors.
    // Never publish those as a successful page or silently truncate pagination.
    void Check() const {
        const int rc = sqlite3_errcode(db);
        if (context->IsCancelled() || (rc != SQLITE_OK && rc != SQLITE_ROW && rc != SQLITE_DONE)) {
            throw std::runtime_error(sqlite3_errmsg(db));
        }
    }
private:
    sqlite3* db;
    core::TimelineRequest context;
};
} // namespace mimage::data
