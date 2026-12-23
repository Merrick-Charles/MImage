#include "pch.h"
#include "Data/Database.h"
#include "Data/ImageRepository.h"
#include "Data/PhotoSearch.h"
#include "Core/TimelineNavigation.h"
#include <iostream>
#include <numeric>
#include <stdexcept>

namespace dates = mimage::data::dates;
using mimage::models::ImageItem;

static void Require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

static void Exec(sqlite3* db, const char* sql) {
    if (sqlite3_exec(db, sql, nullptr, nullptr, nullptr) != SQLITE_OK)
        throw std::runtime_error(sqlite3_errmsg(db));
}

static std::vector<int64_t> Ids(const std::vector<ImageItem>& images) {
    std::vector<int64_t> result;
    for (const auto& image : images) result.push_back(image.id);
    return result;
}

int main() {
    auto& database = mimage::data::Database::Instance();
    try {
        // Exercise a real v6 -> v7 migration with existing rows using the same
        // SQLite runtime as the executable, including builds without FTS5.
        wchar_t tempDir[MAX_PATH]{};
        wchar_t tempFile[MAX_PATH]{};
        Require(GetTempPathW(MAX_PATH, tempDir) != 0 &&
            GetTempFileNameW(tempDir, L"mim", 0, tempFile) != 0, "temp database creation failed");
        Require(database.Initialize(tempFile), "migration fixture initialization failed");
        auto* fixture = database.GetHandle();
        Exec(fixture, "INSERT INTO images(id,file_path,filename,file_size,file_hash,width,height,date_taken,date_added,"
            "location_name,thumbnail_path,modified_at,orientation,dominant_color) "
            "VALUES(1,'fixture','fixture.jpg',123,'hash',640,480,'2026-01-01','2026-01-01',"
            "'Paris','thumb.jpg','2026-01-02',6,123456);"
            "INSERT INTO albums(id,name,created_at) VALUES(1,'fixture album','2026-01-01');"
            "INSERT INTO album_images(album_id,image_id,added_at) VALUES(1,1,'2026-01-01'); PRAGMA user_version=6;");
        database.Close();
        Require(database.Initialize(tempFile), "v6 database migration failed");
        fixture = database.GetHandle();
        {
            mimage::data::ImageRepository migrated(fixture);
            Require(migrated.GetCount() == 1, "migration lost existing photos");
            Require(migrated.Search("location:Paris").size() == 1, "search unavailable after migration");
            auto checkGrid = [](const std::vector<ImageItem>& items) {
                Require(items.size() == 1, "grid query lost fixture");
                const auto& item = items.front();
                Require(item.fileSize == 123 && item.width == 640 && item.height == 480 &&
                    item.thumbnailPath == "thumb.jpg" && item.orientation == 6 &&
                    item.dominantColor == 123456 && item.modifiedAt == "2026-01-02",
                    "grid query column mapping is incorrect");
            };
            checkGrid(migrated.GetAll(10));
            checkGrid(migrated.GetImagesByTimelineBucket("2026-01", 10, 0));
            checkGrid(migrated.GetAfterCursor(10, "9999", 2));
            checkGrid(migrated.GetByAlbum(1, 10, 0));
            checkGrid(migrated.GetByAlbumAfterCursor(1, 10, "9999", 2));
            const auto maintenance = migrated.GetMaintenanceBatch(0, 10);
            Require(maintenance.size() == 1 && maintenance.front().fileHash == "hash" &&
                maintenance.front().locationName == "Paris" && maintenance.front().width == 640,
                "maintenance query did not hydrate full columns");
            Exec(fixture, "UPDATE images SET favorite=1 WHERE file_path='fixture';");
            Require(migrated.GetFavorites().size() == 1, "writes unavailable after migration");
        }
        database.Close();
        DeleteFileW(tempFile);

        // Exercise production schema migrations and repository code. The only
        // database is in memory; no source image or user library is opened.
        Require(database.Initialize(L":memory:"), "production schema initialization failed");
        auto* db = database.GetHandle();
        mimage::data::ImageRepository repo(db);
        Exec(db, "INSERT INTO images(id,file_path,filename,date_taken,date_added,modified_at,"
            "gps_latitude,gps_longitude,location_name,favorite) VALUES"
            "(1,'one','one.jpg','2025-06-01T09:00:00','2026-01-01','2030-01-01',48,2,'Paris',1),"
            "(2,'two','two.jpg','2025-06-01 23:00:00','2026-01-01','',48,2,'Paris',1),"
            "(3,'three','three.jpg','','2025-06-01T22:00:00','2010-01-01',48,2,'Paris',1),"
            "(4,'four','four.jpg','2025-06-01T23:00:00','2026-01-01','2030-01-01',48,2,'Paris',1),"
            "(5,'five','five.jpg',NULL,'2025-06-01 20:00:00',NULL,48,2,'Paris',1),"
            "(6,'six','undated.jpg','','','',48,2,'Paris',1);");
        const std::vector<int64_t> captureOrder{4,2,3,5,1,6};
        Require(Ids(repo.Search("location:Paris")) == captureOrder, "capture search order changed");
        Require(Ids(repo.GetByLocation("Paris")) == captureOrder, "location order differs from search");
        Require(Ids(repo.GetByGpsCoordinate(48,2)) == captureOrder, "GPS coordinate order differs");
        Require(Ids(repo.GetWithGps()) == captureOrder, "GPS collection order differs");
        Require(Ids(repo.GetByGpsBounds(47,49,1,3)) == captureOrder, "GPS bounds order differs");
        Require(Ids(repo.GetFavorites()) == captureOrder, "favorite order differs");
        Require(Ids(repo.Search("date:2025-06-01")) == std::vector<int64_t>({4,2,3,5,1}),
            "calendar filter changed capture/import fallback");
        auto suggestions = mimage::data::search::Suggestions(db,"date:2025");
        Require(suggestions.size() == 1 && suggestions.front().query == "date:\"2025-06\"",
            "date suggestion does not use capture/import policy");

        // Explicit timestamp range remains capture-only and inclusive; a
        // calendar search has a distinct, explicitly documented contract.
        Require(Ids(repo.GetByDateRange("2025-06-01 00:00:00","2025-06-01T23:00:00")) ==
            std::vector<int64_t>({4,2,1}), "timestamp API fallback/endpoint contract changed");

        // The UI helper must reproduce the existing generated sort_time exactly,
        // including filename fallback and unnormalized timestamp bytes.
        const auto all = repo.GetAll(100);
        auto expression = mimage::data::search::Prepare(db, "SELECT id,sort_time FROM images");
        int rc;
        while ((rc = sqlite3_step(expression.get())) == SQLITE_ROW) {
            const auto id = sqlite3_column_int64(expression.get(),0);
            const auto image = repo.GetById(id);
            const auto* key = reinterpret_cast<const char*>(sqlite3_column_text(expression.get(),1));
            Require(image && key && dates::LibrarySortKey(*image) == key,
                "UI sort key differs from generated column");
        }
        Require(rc == SQLITE_DONE, "generated column test failed");
        expression.reset();
        Require(Ids(all) == std::vector<int64_t>({6,4,1,2,5,3}), "modified-first library order changed");
        Require(Ids(all) != captureOrder, "distinct date policies were accidentally merged");
        for (const bool ascending : {false,true}) {
            const auto expected = repo.GetAll(100,0,ascending);
            std::vector<int64_t> actual;
            auto page = repo.GetAll(2,0,ascending);
            while (!page.empty()) {
                auto ids = Ids(page);
                actual.insert(actual.end(),ids.begin(),ids.end());
                Require(actual.size() <= expected.size(), "cursor duplicated records");
                const auto last = page.back();
                page = repo.GetAfterCursor(2,dates::LibrarySortKey(last),last.id,ascending);
            }
            Require(actual == Ids(expected), "library keyset cursor skipped/duplicated records");
            for (size_t i=0; i<expected.size(); ++i)
                Require(repo.GetPositionByPath(expected[i].filePath,ascending) == static_cast<int>(i),
                    "library position differs from cursor ordering");
            for (const auto& bucket : repo.GetTimelineBuckets(ascending)) {
                const auto members = repo.GetImagesByTimelineBucket(bucket.key,100,0,ascending);
                Require(static_cast<int>(members.size()) == bucket.count, "timeline bucket count differs");
                for (const auto& member : members)
                    Require(dates::LibrarySortKey(member).substr(0,7) == bucket.key,
                        "timeline bucket differs from UI date policy");
            }
        }
        auto plan = mimage::data::search::Prepare(db,
            "EXPLAIN QUERY PLAN SELECT id FROM images WHERE (sort_time,id) < (?,?) "
            "ORDER BY sort_time DESC,id DESC LIMIT 2");
        bool indexed = false;
        while ((rc=sqlite3_step(plan.get())) == SQLITE_ROW) {
            const auto* detail = reinterpret_cast<const char*>(sqlite3_column_text(plan.get(),3));
            if (detail && std::string(detail).find("idx_images_sort_time_id") != std::string::npos) indexed=true;
        }
        Require(rc == SQLITE_DONE && indexed, "library cursor no longer uses its index");
        plan.reset();
        // Independent sparse-year fixture: reproduce the user's 6939-item
        // library shape without opening or modifying the actual library.
        Exec(db, "DELETE FROM images;"
            "WITH RECURSIVE n(x) AS (VALUES(1) UNION ALL SELECT x+1 FROM n WHERE x<6933) "
            "INSERT INTO images(file_path,filename,date_added,modified_at) "
            "SELECT 'recent-'||x,'recent-'||x||'.jpg','','2025-01-01' FROM n;"
            "INSERT INTO images(file_path,filename,date_added,modified_at) VALUES"
            "('june-a','june-a.jpg','','2013-06-12'),('june-b','june-b.jpg','','2013-06-13'),"
            "('may-a','may-a.jpg','','2013-05-01'),('may-b','may-b.jpg','','2013-05-02'),"
            "('april','april.jpg','','2013-04-01'),('march','march.jpg','','2013-03-01');");
        Require(repo.GetCount()==6939, "sparse-year fixture count");
        for (const bool ascending : {false,true}) {
            int start=0;
            for (const auto& bucket : repo.GetTimelineBuckets(ascending)) {
                if (bucket.key.substr(0,4)=="2013") {
                    const auto members=repo.GetImagesByTimelineBucket(bucket.key,96,0,ascending);
                    const auto global=repo.GetAll(bucket.count,start,ascending);
                    Require(Ids(members)==Ids(global), "sparse bucket must match absolute target indices");
                    Require(static_cast<int>(members.size())==bucket.count && bucket.count<=2,
                        "sparse bucket is smaller than page size");
                    for (size_t i=0;i<members.size();++i)
                        Require(repo.GetPositionByPath(members[i].filePath,ascending)==start+static_cast<int>(i),
                            "sparse 2013 target position mismatch");
                    const auto& last=members.back();
                    const auto following=repo.GetAfterCursor(96,dates::LibrarySortKey(last),last.id,ascending);
                    Require(Ids(following)==Ids(repo.GetAll(96,start+bucket.count,ascending)),
                        "sparse month continuation skips or repeats next month");
                }
                start+=bucket.count;
            }
            Require(start==6939,"sparse bucket cumulative indices");
            const auto allImages=repo.GetAll(7000,0,ascending);
            int windowStart=6938;
            int prefixReads=0;
            while (windowStart>0) {
                const auto range=mimage::core::timeline::PreviousWindow(windowStart,6939);
                const auto previous=repo.GetAll(range.count,range.first,ascending);
                Require(range.first<windowStart && range.count<=192, "backward pagination must advance and remain bounded");
                Require(static_cast<int>(previous.size())==range.count, "prefix query count differs from window plan");
                Require(previous[windowStart-range.first].id==allImages[windowStart].id,
                    "prefix query discarded the old leading photo needed for viewport anchoring");
                for (size_t i=0;i<previous.size();++i)
                    Require(previous[i].id==allImages[range.first+i].id,
                        "backward navigation skipped/reordered a photo across month boundaries");
                windowStart=range.first;
                Require(++prefixReads<100,"backward paging failed to reach collection start");
            }
        }
        for (sqlite3_stmt* stmt = sqlite3_next_stmt(db, nullptr); stmt != nullptr; stmt = sqlite3_next_stmt(db, stmt)) { const char* rawSql = sqlite3_sql(stmt); const std::string sql = rawSql ? rawSql : ""; Require(sql.find("images_fts_") != std::string::npos || sql.find("data_version") != std::string::npos, ("date tests leaked SQL statements: " + sql).c_str()); }
        database.Close();
        std::cout << "Date policy regression passed (production migrations, capture collections, "
            "calendar vs timestamp contracts, UI keys, bidirectional cursors, positions, "
            "timeline buckets, index plan).\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        database.Close();
        return 1;
    }
}
