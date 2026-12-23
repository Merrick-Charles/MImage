#include "Core/ThumbnailWindow.h"
#include "Task/LatestRequestWorker.h"
#include "Data/TimelineReadSession.h"
#include <atomic>
#include <chrono>
#include <filesystem>
#include <future>
#include <iostream>
#include <limits>
#include <stdexcept>

using namespace std::chrono_literals;
using mimage::core::TimelineRequestContext;
using mimage::task::LatestRequestWorker;

static void Require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

template<class T> static void Await(std::future<T>& future) {
    Require(future.wait_for(5s) == std::future_status::ready, "worker did not finish within 5s");
    future.get();
}

static void TestLatestWins() {
    LatestRequestWorker worker;
    auto first = std::make_shared<TimelineRequestContext>();
    auto skipped = std::make_shared<TimelineRequestContext>();
    auto latest = std::make_shared<TimelineRequestContext>();
    std::promise<void> entered, release, completed;
    auto enteredFuture = entered.get_future();
    auto releaseFuture = release.get_future().share();
    auto completedFuture = completed.get_future();
    std::atomic<bool> ranSkipped{ false };
    worker.Submit(first, [&] { entered.set_value(); releaseFuture.wait(); }, {});
    Await(enteredFuture);
    worker.Submit(skipped, [&] { ranSkipped = true; }, {});
    worker.Submit(latest, [&] { completed.set_value(); }, {});
    Require(first->IsCancelled() && skipped->IsCancelled(), "superseded tokens stayed active");
    release.set_value();
    Await(completedFuture);
    Require(!ranSkipped && !latest->IsCancelled(), "pending request replacement failed");

    std::promise<void> failed;
    auto failedFuture = failed.get_future();
    worker.Submit(std::make_shared<TimelineRequestContext>(),
        [] { throw std::runtime_error("injected database failure"); },
        [&] { failed.set_value(); });
    Await(failedFuture);
    std::promise<void> recovered;
    auto recoveredFuture = recovered.get_future();
    worker.Submit(std::make_shared<TimelineRequestContext>(), [&] { recovered.set_value(); }, {});
    Await(recoveredFuture);
}

static void TestIndependentPagesAndShutdown() {
    auto request = std::make_shared<TimelineRequestContext>();
    request->generation = 1;
    std::promise<void> entered;
    auto enteredFuture = entered.get_future();
    {
        LatestRequestWorker first;
        first.Submit(request, [&] {
            entered.set_value();
            while (!request->IsCancelled()) std::this_thread::yield();
        }, {});
        Await(enteredFuture);
        LatestRequestWorker other;
        auto otherRequest = std::make_shared<TimelineRequestContext>();
        otherRequest->generation = 1;
        std::promise<void> finished;
        auto finishedFuture = finished.get_future();
        other.Submit(otherRequest, [&] { finished.set_value(); }, {});
        Await(finishedFuture);
        Require(!request->IsCancelled(), "another page cancelled the active request");
    }
    Require(request->IsCancelled(), "worker destruction failed to cancel active SQL");
}

static void TestSqlCancellation(const std::filesystem::path& path) {
    sqlite3* writer = nullptr;
    Require(sqlite3_open(path.string().c_str(), &writer) == SQLITE_OK, "cannot create fixture");
    struct CloseDb { sqlite3* db; ~CloseDb() { sqlite3_close(db); } } cleanup{writer};
    Require(sqlite3_exec(writer, "PRAGMA journal_mode=WAL; CREATE TABLE photos(id INTEGER);"
        "INSERT INTO photos VALUES(1);", nullptr, nullptr, nullptr) == SQLITE_OK, "fixture setup failed");
    sqlite3* readDb = nullptr;
    Require(sqlite3_open_v2(path.string().c_str(), &readDb,
        SQLITE_OPEN_READONLY | SQLITE_OPEN_FULLMUTEX, nullptr) == SQLITE_OK, "readonly open failed");
    auto request = std::make_shared<TimelineRequestContext>();
    mimage::data::TimelineReadSession session(readDb, request);
    std::promise<void> running;
    auto runningFuture = running.get_future();
    struct StartState { std::promise<void>* signal; bool signalled = false; } start{ &running };
    sqlite3_create_function(readDb, "mark_running", 0, SQLITE_UTF8, &start,
        [](sqlite3_context* context, int, sqlite3_value**) {
            auto state = static_cast<StartState*>(sqlite3_user_data(context));
            if (!state->signalled) { state->signalled = true; state->signal->set_value(); }
            sqlite3_result_int(context, 1);
        }, nullptr, nullptr);
    auto query = std::async(std::launch::async, [&] {
        return sqlite3_exec(readDb, "WITH RECURSIVE seq(n) AS ("
            "VALUES(1) UNION ALL SELECT n+1 FROM seq WHERE n<1000000000)"
            "SELECT sum(n+mark_running()) FROM seq;", nullptr, nullptr, nullptr);
    });
    Await(runningFuture);
    request->Cancel();
    Require(query.wait_for(5s) == std::future_status::ready, "cancel did not stop the SQL VM");
    Require(query.get() == SQLITE_INTERRUPT, "SQL did not return SQLITE_INTERRUPT");
    bool rejected = false;
    try { session.Check(); } catch (std::runtime_error const&) { rejected = true; }
    Require(rejected, "cancelled results could be published");
    Require(sqlite3_exec(writer, "INSERT INTO photos VALUES(2);", nullptr, nullptr, nullptr) == SQLITE_OK,
        "read cancellation affected shared writer");
    Require(sqlite3_exec(readDb, "INSERT INTO photos VALUES(3);", nullptr, nullptr, nullptr) == SQLITE_READONLY,
        "timeline connection allowed writes");

    sqlite3* nextDb = nullptr;
    Require(sqlite3_open_v2(path.string().c_str(), &nextDb, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK,
        "subsequent connection failed");
    mimage::data::TimelineReadSession next(nextDb, std::make_shared<TimelineRequestContext>());
    Require(sqlite3_exec(nextDb, "SELECT * FROM photos;", nullptr, nullptr, nullptr) == SQLITE_OK,
        "next request inherited old cancellation");
    next.Check();
    Require(sqlite3_exec(nextDb, "SELECT * FROM missing_table;", nullptr, nullptr, nullptr) == SQLITE_ERROR,
        "fixture missing error");
    rejected = false;
    try { next.Check(); } catch (std::runtime_error const&) { rejected = true; }
    Require(rejected, "database errors were accepted as empty pages");
}

static void TestViewport() {
    using mimage::core::ClassifyThumbnail;
    using mimage::core::ThumbnailBand;
    Require(ClassifyThumbnail(0, 200, 800) == ThumbnailBand::Visible, "top row not visible");
    Require(ClassifyThumbnail(-199, 200, 800) == ThumbnailBand::Visible, "partial row not visible");
    Require(ClassifyThumbnail(-200, 200, 800) == ThumbnailBand::Near, "border treated as visible");
    Require(ClassifyThumbnail(800, 200, 800) == ThumbnailBand::Near, "next screen not prefetched");
    Require(ClassifyThumbnail(1400, 200, 800) == ThumbnailBand::Outside, "far work activated");
    Require(ClassifyThumbnail(1700, 200, 1600) == ThumbnailBand::Near, "resize did not expand prefetch");
    Require(ClassifyThumbnail(0, 200, 0) == ThumbnailBand::Outside, "unarranged viewport accepted");
    Require(ClassifyThumbnail(std::numeric_limits<double>::quiet_NaN(), 200, 800) == ThumbnailBand::Outside,
        "invalid transform activated work");
}

static void TestReadSnapshot(const std::filesystem::path& path) {
    sqlite3* writer = nullptr;
    Require(sqlite3_open(path.string().c_str(), &writer) == SQLITE_OK, "snapshot writer open failed");
    struct CloseDb { sqlite3* db; ~CloseDb() { sqlite3_close(db); } } cleanup{writer};
    sqlite3* readDb = nullptr;
    Require(sqlite3_open_v2(path.string().c_str(), &readDb, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK,
        "snapshot reader open failed");
    mimage::data::TimelineReadSession session(readDb, std::make_shared<TimelineRequestContext>());
    auto countRows = [](sqlite3* db) {
        sqlite3_stmt* statement = nullptr;
        Require(sqlite3_prepare_v2(db, "SELECT count(*) FROM photos", -1, &statement, nullptr) == SQLITE_OK,
            "count prepare failed");
        Require(sqlite3_step(statement) == SQLITE_ROW, "count step failed");
        const int count = sqlite3_column_int(statement, 0);
        sqlite3_finalize(statement);
        return count;
    };
    const int before = countRows(readDb);
    Require(sqlite3_exec(writer, "INSERT INTO photos VALUES(4);", nullptr, nullptr, nullptr) == SQLITE_OK,
        "WAL writer blocked by snapshot");
    Require(countRows(readDb) == before, "page queries did not share a snapshot");
    Require(countRows(writer) == before + 1, "writer did not commit its independent change");
    session.Check();
}

int main(int argc, char** argv) {
    try {
        Require(argc == 2, "Usage: SchedulerRegression <fresh-fixture-db-path>");
        Require(!std::filesystem::exists(argv[1]), "fixture must not overwrite an existing database");
        TestLatestWins();
        TestIndependentPagesAndShutdown();
        TestSqlCancellation(argv[1]);
        TestReadSnapshot(argv[1]);
        TestViewport();
        std::cout << "PASS: latest-wins, worker recovery, page isolation/shutdown, SQL cancellation, "
            "writer isolation, readonly enforcement, error rejection, read snapshot, viewport bounds\n";
        return 0;
    } catch (std::exception const& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
