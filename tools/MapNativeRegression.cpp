#include "pch.h"
#include "Core/MapTileDownloader.h"
#include "Core/SettingsStore.h"
#include "Core/SidebarMotionCurve.h"
#include "Data/Database.h"
#include "Data/ImageRepository.h"
#include "Data/IndexRemoval.h"
#include "Data/TimelineReadSession.h"
#include "Map/MapResourceIO.h"
#include "Task/LatestRequestWorker.h"
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {
    size_t checks = 0;
    void Require(bool value, const char* message) {
        ++checks;
        if (!value) throw std::runtime_error(message);
    }
    void Exec(sqlite3* database, const char* sql) {
        if (sqlite3_exec(database, sql, nullptr, nullptr, nullptr) != SQLITE_OK)
            throw std::runtime_error(sqlite3_errmsg(database));
    }
    int Scalar(sqlite3* database, const char* sql) {
        sqlite3_stmt* statement = nullptr;
        Require(sqlite3_prepare_v2(database, sql, -1, &statement, nullptr) == SQLITE_OK, "prepare scalar");
        Require(sqlite3_step(statement) == SQLITE_ROW, "read scalar");
        const int value = sqlite3_column_int(statement, 0);
        sqlite3_finalize(statement);
        return value;
    }
}

int main() {
    auto& database = mimage::data::Database::Instance();
    try {
        wchar_t temporary[MAX_PATH];
        GetTempPathW(MAX_PATH, temporary);
        const fs::path folder = fs::path(temporary) / (L"MImageMapRegression-" + std::to_wstring(GetCurrentProcessId()));
        fs::create_directories(folder);
        const auto databasePath = folder / L"map.db";
        Require(database.Initialize(databasePath.wstring()), "create production database");
        auto* db = database.GetHandle();
        Require(Scalar(db, "PRAGMA user_version") >= 8, "new database migrates to current schema");
        Exec(db, "INSERT INTO images(id,file_path,filename,date_added,gps_latitude,gps_longitude) VALUES "
            "(1,'one','one.jpg','2020-01-01',48,2),"
            "(2,'two','two.jpg','2030-01-01',49,3),"
            "(3,'three','three.jpg','2030-01-01',1,179),"
            "(4,'four','four.jpg','2010-01-01',1,-179),"
            "(5,'five','five.jpg','2026-01-01',0,0),"
            "(6,'six','six.jpg','2026-01-01',91,0),"
            "(7,'seven','seven.jpg','2026-01-01',1,181)");
        // A synthetic version-four database follows the real migration path;
        // no production library is opened or edited by this regression.
        Exec(db, "DROP INDEX idx_images_map_gps; PRAGMA user_version=4;");
        database.Close();
        Require(database.Initialize(databasePath.wstring()), "migrate version-four database");
        db = database.GetHandle();
        Require(Scalar(db, "PRAGMA user_version") >= 8, "old database advances through map migration");
        Require(Scalar(db, "SELECT count(*) FROM sqlite_master WHERE name='idx_images_map_gps'") == 1,
            "GPS index created once");
        database.Close();
        Require(database.Initialize(databasePath.wstring()), "migration reopen idempotent");
        db = database.GetHandle();
        Require(Scalar(db, "SELECT count(*) FROM images") == 7, "migration preserves records");
        mimage::data::ImageRepository repository(db);
        auto local = mimage::map::NormalizeViewport(47, 50, 1, 4, 48, 2);
        Require(local.has_value(), "valid viewport");
        auto images = repository.GetMapImages(*local);
        Require(images.size() == 2 && images[0].id == 1 && images[1].id == 2,
            "focus area beats global newest order");
        auto crossing = mimage::map::NormalizeViewport(-2, 2, 170, 190, 1, 179);
        Require(crossing && crossing->west > crossing->east, "unwrapped antimeridian normalizes");
        images = repository.GetMapImages(*crossing);
        Require(images.size() == 2 && images[0].id == 3 && images[1].id == 4,
            "antimeridian selects both edges and center-first order");
        crossing = mimage::map::NormalizeViewport(-2, 2, 170, -170, 1, -179);
        images = repository.GetMapImages(*crossing);
        Require(images.size() == 2 && images[0].id == 4, "wrapped bounds retain orientation");
        const auto world = mimage::map::NormalizeViewport(-100, 100, -540, 540, 0, 0);
        Require(world && world->allLongitudes && world->south == -90 && world->north == 90, "world and polar limits");
        Require(repository.GetMapImages(*world).size() == 4, "invalid GPS and dead default excluded");
        Require(!mimage::map::NormalizeViewport(0, 1, 0, 1,
            std::numeric_limits<double>::quiet_NaN(), 0), "nonfinite viewport rejected");
        const auto overview = repository.GetMapOverview();
        Require(overview && (*overview)[4] == 4, "overview has real total without 5000 sampling");

        // Capture the actual production SQL, then EXPLAIN that exact statement.
        std::string productionSql;
        sqlite3_trace_v2(db, SQLITE_TRACE_STMT, [](unsigned, void* context, void* statement, void*) {
            auto* captured = static_cast<std::string*>(context);
            char* sql = sqlite3_expanded_sql(static_cast<sqlite3_stmt*>(statement));
            if (sql) { *captured = sql; sqlite3_free(sql); }
            return 0;
        }, &productionSql);
        repository.GetMapImages(*local);
        sqlite3_trace_v2(db, 0, nullptr, nullptr);
        sqlite3_stmt* plan = nullptr;
        const auto explain = "EXPLAIN QUERY PLAN " + productionSql;
        Require(sqlite3_prepare_v2(db, explain.c_str(), -1, &plan, nullptr) == SQLITE_OK, "explain real viewport SQL");
        bool indexed = false;
        while (sqlite3_step(plan) == SQLITE_ROW) {
            const auto* detail = reinterpret_cast<const char*>(sqlite3_column_text(plan, 3));
            if (detail) {
                std::cout << "PLAN " << detail << '\n';
                if (std::string(detail).find("SEARCH images USING INDEX idx_images_map_gps") != std::string::npos) indexed = true;
            }
        }
        sqlite3_finalize(plan);
        Require(indexed, "actual bounded query uses partial GPS index");
        Exec(db, "WITH RECURSIVE n(v) AS (VALUES(100) UNION ALL SELECT v+1 FROM n WHERE v<5199) "
            "INSERT INTO images(id,file_path,filename,date_added,gps_latitude,gps_longitude) "
            "SELECT v,'synthetic-'||v,'synthetic-'||v,'2026-01-01',48,2+v*0.000001 FROM n");
        Require(repository.GetMapImages(*local).size() == 5001, "cap-plus-one detects truncation");
        Require(repository.GetMapImages(*local, 12).size() == 12, "explicit panel/query cap");

        auto cancelled = std::make_shared<mimage::core::TimelineRequestContext>();
        cancelled->Cancel();
        bool interrupted = false;
        try {
            mimage::data::TimelineReadSession session(database.OpenReadConnection(), cancelled);
            mimage::data::ImageRepository reader(session.Handle());
            reader.GetMapImages(*world);
            session.Check();
        } catch (...) { interrupted = true; }
        Require(interrupted, "cancelled independent query does not publish partial rows");
        Require(Scalar(db, "SELECT count(*) FROM images") == 5107, "read cancellation preserves writer connection");

        // A is held until its token is cancelled; B is replaceable; C must
        // complete. No fixed sleeps drive correctness, only bounded deadlines.
        std::promise<void> started, finished, releaseFirst;
        auto startedFuture = started.get_future(), finishedFuture = finished.get_future();
        auto releaseFuture = releaseFirst.get_future().share();
        std::atomic<int> published = 0;
        {
            mimage::task::LatestRequestWorker worker;
            auto first = std::make_shared<mimage::core::TimelineRequestContext>();
            worker.Submit(first, [&started, releaseFuture] {
                started.set_value();
                releaseFuture.wait(); // Hold A until both B and C are pending/replaced.
            }, {});
            const bool firstStarted = startedFuture.wait_for(std::chrono::seconds(3)) == std::future_status::ready;
            if (!firstStarted) releaseFirst.set_value();
            Require(firstStarted, "first request alive");
            auto second = std::make_shared<mimage::core::TimelineRequestContext>();
            worker.Submit(second, [second, &published] { if (!second->IsCancelled()) published = 2; }, {});
            auto third = std::make_shared<mimage::core::TimelineRequestContext>();
            worker.Submit(third, [&published, &finished] { published = 3; finished.set_value(); }, {});
            releaseFirst.set_value();
            Require(finishedFuture.wait_for(std::chrono::seconds(3)) == std::future_status::ready, "final request liveness");
            Require(first->IsCancelled() && second->IsCancelled() && published == 3, "latest request wins");
        }

        using namespace mimage::map;
        Require(TmsRow(30, 0, 0) == ((1 << 30) - 1), "z30 TMS conversion");
        Require(!TmsRow(2, 4, 0) && !TmsRow(2, 0, 4) && !TmsRow(-1, 0, 0), "tile bounds reject wrap/outside rows");
        Require(ByteRange("bytes=5-10", 100) == std::pair<uint64_t, uint64_t>{5, 10}, "normal byte range");
        Require(ByteRange("bytes=-4", 100) == std::pair<uint64_t, uint64_t>{96, 99}, "suffix byte range");
        Require(!ByteRange("bytes=1x-5", 100) && !ByteRange("bytes=1-2,4-5", 100) && !ByteRange("bytes=100-", 100), "malformed ranges rejected");
        const auto archive = folder / L"synthetic.pmtiles";
        { std::ofstream file(archive, std::ios::binary); file << "0123456789abcdefghij"; }
        ResourceCache cache(1024);
        ResourceWork resource{ ResourceKind::PmTiles, archive, "bytes=2-6", "" };
        auto response = ReadResource(resource, [] { return false; }, cache);
        Require(response.status == 206 && std::string(response.bytes.begin(), response.bytes.end()) == "23456", "PM range content");
        auto cached = ReadResource(resource, [] { return false; }, cache);
        Require(cached.bytes == response.bytes && cached.headers == response.headers, "cached response identical");
        Require(ReadResource(resource, [] { return true; }, cache).status == 499, "cached responses respect cancellation");
        { std::ofstream file(archive, std::ios::binary); file << "ABCDEFGHIJKLMNOPQRSTUV"; }
        response = ReadResource(resource, [] { return false; }, cache);
        Require(std::string(response.bytes.begin(), response.bytes.end()) == "CDEFG", "changed archive bypasses stale cache");
        resource.range = "bytes=100-200";
        Require(ReadResource(resource, [] { return false; }, cache).status == 416, "invalid range completes as 416");
        resource.path = folder / L"missing.pmtiles";
        Require(ReadResource(resource, [] { return false; }, cache).status == 404, "missing archive completes");

        const auto tiles = folder / L"synthetic.mbtiles";
        sqlite3* tileDb = nullptr;
        sqlite3_open(tiles.string().c_str(), &tileDb);
        Exec(tileDb, "CREATE TABLE tiles(zoom_level,tile_column,tile_row,tile_data);"
            "INSERT INTO tiles VALUES(2,1,3,X'1F8B0102'),(2,2,0,X'1122')");
        sqlite3_close(tileDb);
        resource = { ResourceKind::MbTiles, tiles, "", "pbf", 2, 1, 0 };
        response = ReadResource(resource, [] { return false; }, cache);
        Require(response.status == 200 && response.bytes.size() == 4 && response.headers.find(L"Content-Encoding: gzip") != std::wstring::npos,
            "MBTiles TMS blob and gzip preserved");
        resource.x = 2;
        Require(ReadResource(resource, [] { return false; }, cache).status == 204,
            "missing TMS tile never falls back to wrong-hemisphere XYZ row");

        KnownThumbnailCache thumbCache(3);
        thumbCache.Put(0, "ignored-zero.jpg");
        thumbCache.Put(1, "");
        Require(thumbCache.Size() == 0, "invalid known-thumbnail entries must be ignored");
        thumbCache.Put(1, "one.jpg");
        thumbCache.Put(2, "two.jpg");
        thumbCache.Put(3, "three.jpg");
        Require(thumbCache.Size() == 3, "known-thumbnail cache holds up to capacity");
        Require(thumbCache.Get(1) == std::optional<std::string>{"one.jpg"}, "LRU touch promotes oldest entry");
        thumbCache.Put(4, "four.jpg");
        Require(thumbCache.Size() == 3 && !thumbCache.Get(2).has_value() &&
            thumbCache.Get(1) == std::optional<std::string>{"one.jpg"} &&
            thumbCache.Get(3) == std::optional<std::string>{"three.jpg"} &&
            thumbCache.Get(4) == std::optional<std::string>{"four.jpg"},
            "known-thumbnail LRU evicts least recently used entry");
        thumbCache.Put(3, "three-v2.jpg");
        Require(thumbCache.Size() == 3 && thumbCache.Get(3) == std::optional<std::string>{"three-v2.jpg"},
            "known-thumbnail overwrite updates value without exceeding capacity");
        thumbCache.Erase(1);
        Require(thumbCache.Size() == 2 && !thumbCache.Get(1).has_value(), "known-thumbnail Erase removes target");
        thumbCache.Clear();
        Require(thumbCache.Size() == 0 && !thumbCache.Get(3).has_value(), "known-thumbnail Clear empties cache");

        // Gentle sidebar/inspector motion curve invariants:
        // crisp settle, <= 0.8 DIP opening overshoot, strictly monotonic close, compact rail stays onscreen.
        {
            using namespace mimage::ui;
            Require(SidebarOpenDurationMs == 220.0 && SidebarCloseDurationMs == 180.0,
                "sidebar motion durations are tightened to 220ms open / 180ms close");
            const double travel = 240.0;
            Require(std::abs(SampleSidebarProgress(0.0, travel, true, 0.0) - 0.0) < 1e-9,
                "sidebar open starts at start progress");
            Require(std::abs(SampleSidebarProgress(0.0, travel, true, 1.0) - 1.0) < 1e-9,
                "sidebar open settles cleanly at 1.0");
            double maxOpenProgress = 0.0;
            for (int i = 0; i <= 200; ++i) {
                const double t = static_cast<double>(i) / 200.0;
                const double p = SampleSidebarProgress(0.0, travel, true, t);
                if (p > maxOpenProgress) maxOpenProgress = p;
                Require(p >= -1e-9, "sidebar open never goes negative");
            }
            Require((maxOpenProgress - 1.0) * travel <= 0.8 + 1e-6,
                "sidebar open overshoot stays within 0.8 DIP");

            double prevClose = SampleSidebarProgress(1.0, travel, false, 0.0);
            Require(std::abs(prevClose - 1.0) < 1e-9, "sidebar close starts at 1.0");
            for (int i = 1; i <= 200; ++i) {
                const double t = static_cast<double>(i) / 200.0;
                const double p = SampleSidebarProgress(1.0, travel, false, t);
                Require(p <= prevClose + 1e-9 && p >= -1e-9,
                    "sidebar close is strictly non-increasing with zero negative overshoot");
                prevClose = p;
            }
            Require(std::abs(prevClose - 0.0) < 1e-9, "sidebar close settles cleanly at 0.0");

            for (int i = 0; i <= 101; ++i) {
                const double p = static_cast<double>(i) / 100.0;
                const double railOffset = ComputeSidebarOffsetX(p, 192.0, 48.0);
                Require(railOffset >= -10.0 - 1e-6 && railOffset <= 0.8 + 1e-6,
                    "compact rail horizontal offset stays restrained within [-10.0, 0.8]");
            }
            Require(std::abs(ComputeSidebarOffsetX(0.0, 192.0, 48.0)) < 1e-9 &&
                    std::abs(ComputeSidebarOffsetX(1.0, 192.0, 48.0)) < 1e-9,
                "compact rail stays pinned at X=0 so icons never twitch on settle");
            Require(std::abs(ComputeSidebarOffsetX(0.25, 240.0, 0.0) - 180.0) < 1e-9,
                "non-rail panel offset tracks (1 - progress) * travel");

            // GPU Composition clip edge and proportional reversal duration invariants.
            Require(std::abs(ComputeSidebarClipEdge(0.0, 240.0, 48.0) - 48.0) < 1e-9 &&
                    std::abs(ComputeSidebarClipEdge(1.0, 240.0, 48.0) - 240.0) < 1e-9 &&
                    std::abs(ComputeSidebarClipEdge(1.05, 240.0, 48.0) - 240.0) < 1e-9,
                "rail sidebar clip edge maps progress [0,1] to Right [rail,width]");
            Require(std::abs(ComputeSidebarClipEdge(0.0, 240.0, 0.0) - 240.0) < 1e-9 &&
                    std::abs(ComputeSidebarClipEdge(1.0, 240.0, 0.0) - 0.0) < 1e-9,
                "inspector panel clip edge maps progress [0,1] to Left [width,0]");
            Require(std::abs(ComputeSidebarDurationMs(0.0, true) - 220.0) < 1e-9 &&
                    std::abs(ComputeSidebarDurationMs(1.0, false) - 180.0) < 1e-9 &&
                    std::abs(ComputeSidebarDurationMs(0.5, false) - 90.0) < 1e-9 &&
                    ComputeSidebarDurationMs(0.95, true) >= 80.0 - 1e-9,
                "reversal duration scales proportionally with an 80ms floor");
            const double peak = ComputeSidebarOpenPeakProgress(0.0, 240.0);
            Require(peak > 1.0 && (peak - 1.0) * 240.0 <= 0.8 + 1e-6,
                "open peak progress matches <= 0.8 DIP overshoot budget");
        }

        // Exercise the same index, foreign keys and FTS triggers as gallery and preview.
        {
            using mimage::data::IndexRemoval;
            Exec(db, "INSERT INTO images(id,file_path,filename,date_added,favorite) VALUES "
                     "(9901,'test-a','removalprobe.jpg','2020-01-01',1),(9902,'test-b','b.jpg','2020-02-01',0);"
                     "INSERT INTO albums(id,name,cover_image_id,created_at) VALUES (9901,'probe',9901,'2020-01-01');"
                     "INSERT INTO album_images VALUES (9901,9901,'2020-05-01'),(9901,9902,'2020-05-02');"
                     "INSERT INTO tags(id,name) VALUES (9901,'probe'); INSERT INTO image_tags VALUES (9901,9901);");
            IndexRemoval stale({9901,999999}, -1);
            Require(!stale.Apply(false) && Scalar(db,"SELECT COUNT(*) FROM images WHERE id=9901")==1,
                "missing selection rolls back entire transaction");
            IndexRemoval album({9901}, 9901);
            Require(album.Apply(false) && Scalar(db,"SELECT COUNT(*) FROM images WHERE id=9901")==1 &&
                Scalar(db,"SELECT COUNT(*) FROM album_images WHERE image_id=9901")==0,
                "remove from album keeps library row");
            Require(album.Apply(true) && !album.Apply(true) &&
                Scalar(db,"SELECT cover_image_id FROM albums WHERE id=9901")==9901, "undo album once");
            IndexRemoval both({9902,9901,9901}, 0);
            Require(both.Apply(false) && Scalar(db,"SELECT COUNT(*) FROM image_tags WHERE image_id=9901")==0 &&
                Scalar(db,"SELECT COUNT(*) FROM images WHERE id IN (9901,9902)")==0, "batch removal");
            Require(both.Apply(true) && Scalar(db,"SELECT COUNT(*) FROM image_tags WHERE image_id=9901")==1 &&
                Scalar(db,"SELECT COUNT(*) FROM album_images WHERE album_id=9901")==2 &&
                Scalar(db,"SELECT favorite FROM images WHERE id=9901")==1 &&
                Scalar(db,"SELECT cover_image_id FROM albums WHERE id=9901")==9901, "restore all metadata");
            IndexRemoval first({9901},0), second({9902},0);
            Require(first.Apply(false) && second.Apply(false) && first.Apply(true) && second.Apply(true),
                "independent undo windows");
            IndexRemoval conflict({9901,9902},0);
            Require(conflict.Apply(false), "conflict setup");
            Exec(db,"INSERT INTO images(file_path,filename,date_added) VALUES('test-b','new.jpg','2020-02-02')");
            Require(!conflict.Apply(true) && Scalar(db,"SELECT COUNT(*) FROM images WHERE id=9901")==0 &&
                Scalar(db,"SELECT COUNT(*) FROM images WHERE file_path='test-b' AND filename='new.jpg'")==1,
                "undo conflict preserves concurrent import and rolls back batch");
        }
        for (sqlite3_stmt* stmt = sqlite3_next_stmt(db, nullptr); stmt != nullptr; stmt = sqlite3_next_stmt(db, stmt)) {
            const char* rawSql = sqlite3_sql(stmt);
            const std::string sql = rawSql ? rawSql : "";
            const bool isInternalFts = sql.find("images_fts_") != std::string::npos ||
                sql.find("data_version") != std::string::npos;
            Require(isInternalFts, ("unexpected unfinalized statement: " + sql).c_str());
        }
        database.Close();
        // Test unpackaged SettingsStore persistence and MapTileDownloader assembly/SHA-256 verification.
        {
            using mimage::core::SettingsStore;
            using mimage::core::MapTileDownloader;
            const auto testSettingsPath = folder / L"test-settings.ini";
            SettingsStore::OverridePathForTesting(testSettingsPath);
            Require(SettingsStore::Get(L"ThemeMode", L"system") == L"system", "settings default fallback");
            SettingsStore::Set(L"ThemeMode", L"dark");
            SettingsStore::Set(L"CityNote", L"杭州\r\n西湖");
            // Force reload from disk to verify actual file persistence.
            SettingsStore::OverridePathForTesting(testSettingsPath);
            Require(SettingsStore::Get(L"ThemeMode", L"system") == L"dark", "settings persisted across reload");
            Require(SettingsStore::Get(L"CityNote", L"") == L"杭州西湖", "settings UTF-8 and newline sanitization");
            SettingsStore::OverridePathForTesting({});
            std::error_code rmEc;
            fs::remove(testSettingsPath, rmEc);

            std::string err;
            auto badPath = MapTileDownloader::ParseManifestJson(
                R"({"filename":"../evil.pmtiles","totalSize":10,"parts":[{"name":"a.part1","url":"https://example.com/a","size":10}]})", &err);
            Require(!badPath.has_value(), "manifest path traversal rejected");
            auto badScheme = MapTileDownloader::ParseManifestJson(
                R"({"filename":"default.pmtiles","totalSize":10,"parts":[{"name":"a.part1","url":"http://example.com/a","size":10}]})", &err);
            Require(!badScheme.has_value(), "manifest non-HTTPS URL rejected");
            auto goodManifest = MapTileDownloader::ParseManifestJson(
                R"({"version":"1","filename":"default.pmtiles","totalSize":15,"sha256":"abc","parts":[
                    {"name":"default.pmtiles.part1","url":"https://github.com/MImage/MImage/releases/download/map-tiles-v1/default.pmtiles.part1","size":7},
                    {"name":"default.pmtiles.part2","url":"https://github.com/MImage/MImage/releases/download/map-tiles-v1/default.pmtiles.part2","size":8}
                ]})", &err);
            Require(goodManifest.has_value() && goodManifest->parts.size() == 2 && goodManifest->totalSize == 15,
                "valid tile manifest parsed");

            std::vector<fs::path> unsorted = {
                folder / L"default.pmtiles.part10",
                folder / L"default.pmtiles.part2",
                folder / L"default.pmtiles.part1"
            };
            MapTileDownloader::SortPartPathsNaturally(unsorted);
            Require(unsorted[0].filename() == L"default.pmtiles.part1" &&
                    unsorted[1].filename() == L"default.pmtiles.part2" &&
                    unsorted[2].filename() == L"default.pmtiles.part10",
                "natural numeric part ordering");

            const auto tileTestDir = folder / L"tile-import-test";
            fs::create_directories(tileTestDir, rmEc);
            const auto p1 = tileTestDir / L"default.pmtiles.part1";
            const auto p2 = tileTestDir / L"default.pmtiles.part2";
            const auto whole = tileTestDir / L"expected.pmtiles";
            const std::string part1Data = "PMTiles\x03\x00\x01\x02";
            const std::string part2Data = "payload-bytes-1234567890";
            { std::ofstream f(p1, std::ios::binary); f.write(part1Data.data(), static_cast<std::streamsize>(part1Data.size())); }
            { std::ofstream f(p2, std::ios::binary); f.write(part2Data.data(), static_cast<std::streamsize>(part2Data.size())); }
            {
                std::ofstream f(whole, std::ios::binary);
                f.write(part1Data.data(), static_cast<std::streamsize>(part1Data.size()));
                f.write(part2Data.data(), static_cast<std::streamsize>(part2Data.size()));
            }
            const auto expectedSha = MapTileDownloader::ComputeFileSha256(whole);
            Require(expectedSha.size() == 64, "SHA-256 digest length");

            const auto destTileDir = tileTestDir / L"out";
            auto badSha = MapTileDownloader::AssembleAndVerifyParts(
                { p1, p2 }, destTileDir, "default.pmtiles", std::string(64, '0'));
            Require(!badSha.success && !fs::exists(destTileDir / L"default.pmtiles"),
                "SHA-256 mismatch rejected without publishing file");

            auto okAssemble = MapTileDownloader::AssembleAndVerifyParts(
                { p1, p2 }, destTileDir, "default.pmtiles", expectedSha);
            Require(okAssemble.success && fs::exists(okAssemble.installedPath) &&
                    MapTileDownloader::ComputeFileSha256(okAssemble.installedPath) == expectedSha,
                "multi-part PMTiles assembled and verified atomically");

            const auto badMagic = tileTestDir / L"fake.pmtiles";
            { std::ofstream f(badMagic, std::ios::binary); f << "<html>404 Not Found</html>"; }
            auto badImport = MapTileDownloader::ImportLocalTileFiles({ badMagic }, destTileDir);
            Require(!badImport.success, "corrupt non-PMTiles local import rejected");

            auto goodImport = MapTileDownloader::ImportLocalTileFiles({ p2, p1 }, tileTestDir / L"imported");
            Require(goodImport.success &&
                    MapTileDownloader::ComputeFileSha256(goodImport.installedPath) == expectedSha,
                "local multi-part import sorts naturally and produces identical PMTiles");

            fs::remove_all(tileTestDir, rmEc);
        }

        // Remove only individually named synthetic artifacts created above.
        for (const auto& path : { archive, tiles, databasePath, fs::path(databasePath.wstring()+L"-wal"), fs::path(databasePath.wstring()+L"-shm") }) {
            std::error_code error; fs::remove(path, error);
        }
        std::error_code error; fs::remove(folder, error);
        std::cout << "PASS MapNativeRegression checks=" << checks << " migration=4->5 focus/index/cancel/latest/range/cache/TMS\n";
    } catch (std::exception const& error) {
        database.Close();
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
}
