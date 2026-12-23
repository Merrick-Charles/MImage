#include "Data/PhotoSearch.h"
#include <iostream>
#include <chrono>

namespace search = mimage::data::search;

static void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

static void Exec(sqlite3* db, const char* sql) {
    if (sqlite3_exec(db, sql, nullptr, nullptr, nullptr) != SQLITE_OK)
        throw std::runtime_error(sqlite3_errmsg(db));
}

static std::vector<int> Find(sqlite3* db, std::string_view query, int limit = 200) {
    auto stmt = search::PrepareResults(db, "SELECT images.id FROM images", query, limit);
    std::vector<int> result;
    int rc;
    while ((rc = sqlite3_step(stmt.get())) == SQLITE_ROW)
        result.push_back(sqlite3_column_int(stmt.get(), 0));
    if (rc != SQLITE_DONE) throw std::runtime_error(sqlite3_errmsg(db));
    return result;
}

int main() {
    try {
        sqlite3* raw = nullptr;
        Require(sqlite3_open(":memory:", &raw) == SQLITE_OK, "fixture open failed");
        std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(raw, sqlite3_close);
        Exec(raw, "CREATE TABLE images(id INTEGER PRIMARY KEY,filename TEXT,location_name TEXT,"
            "date_taken TEXT,date_added TEXT,camera_model TEXT);"
            "CREATE TABLE tags(id INTEGER PRIMARY KEY,name TEXT);"
            "CREATE TABLE image_tags(image_id INTEGER,tag_id INTEGER);"
            "INSERT INTO images VALUES"
            "(1,'IMG_100%.JPG','Paris','2025-06-01','2026-01-01','Canon'),"
            "(2,'portrait.jpeg','New York','2025-06-02','2026-01-01','Sony'),"
            "(3,'holiday-2024.png','北京',NULL,'2024-10-02','Nikon'),"
            "(4,'IMGX1000.JPG','Paris','2025-06-03','2026-01-01',NULL),"
            "(5,'family \"pic\".heic','Paris','','2023-05-01','Canon'),"
            "(6,'empty-date.png',NULL,NULL,'2026-10-20',NULL);"
            "INSERT INTO tags VALUES(1,'family'); INSERT INTO image_tags VALUES(3,1);");

        Require(Find(raw,"IMG_100%") == std::vector<int>{1}, "wildcards were not literal");
        Require(Find(raw,"holiday-2024.png") == std::vector<int>{3}, "punctuation filename failed");
        Require(Find(raw,"北京") == std::vector<int>{3}, "CJK substring failed");
        Require(Find(raw,"jpeg") == std::vector<int>({4,2,1}), "JPEG aliases failed");
        Require(Find(raw,"type:.JPG") == std::vector<int>({4,2,1}), "typed type failed");
        Require(Find(raw,"2025-06 Paris jpeg") == std::vector<int>({4,1}), "AND across fields failed");
        Require(Find(raw,"date:2024-10") == std::vector<int>{3}, "missing EXIF fallback failed");
        Require(Find(raw,"date:2023") == std::vector<int>{5}, "empty EXIF fallback failed");
        Require(Find(raw,"2026-10") == std::vector<int>{6}, "plain date failed");
        Require(Find(raw,"location:\"New York\"") == std::vector<int>{2}, "quoted location failed");
        Require(Find(raw,"camera:Canon type:jpeg") == std::vector<int>{1}, "camera narrowing failed");
        Require(Find(raw,"tag:family") == std::vector<int>{3}, "tag search failed");
        Require(Find(raw,"name:" + search::Quote("family \"pic\".heic")) == std::vector<int>{5}, "quoted name failed");
        Require(Find(raw,"does-not-exist").empty(), "no-match query returned rows");
        Require(Find(raw,"\" OR 1=1 --").empty(), "SQL-looking input changed query semantics");
        Require(Find(raw,"name:IMG",1).size() == 1 && Find(raw,"name:IMG",0).empty(), "limit failed");
        Require(Find(raw,"name:IMG",-1).empty(), "negative limit was unbounded");
        Require(Find(raw," \t").size() == 6, "whitespace query failed");
        Require(Find(raw,"name:\"portrait").size() == 1, "unfinished typing quote failed");
        Exec(raw,"SAVEPOINT media_filter_fixture; DELETE FROM images; INSERT INTO images VALUES"
            "(201,'forest.JPG',NULL,'2026-01-01',NULL,NULL),"
            "(202,'forest.DNG',NULL,'2026-01-02',NULL,NULL),"
            "(203,'forest.MP4',NULL,'2026-01-03',NULL,NULL),"
            "(204,'forest.mov',NULL,'2026-01-04',NULL,NULL);");
        Require(Find(raw,"type:photo")==std::vector<int>({202,201}),"photo category included videos");
        Require(Find(raw,"type:raw")==std::vector<int>{202},"RAW category disagrees with registry");
        Require(Find(raw,"type:video")==std::vector<int>({204,203}),"video category did not match case-insensitively");
        Require(Find(raw,"type:video date:2026-1-3")==std::vector<int>{203},"video and date filters did not intersect");
        Require(Find(raw,"type:raw type:video").empty(),"media categories escaped AND grouping");
        Require(Find(raw,search::WithTypeFilter("name:\"forest","video"))==std::vector<int>({204,203}),
            "unfinished quote swallowed the UI video filter");
        Require(Find(raw,search::WithTypeFilter("name:\"forest","photo"))==std::vector<int>({202,201}),
            "unfinished quote swallowed the UI photo filter");
        Require(Find(raw,search::WithTypeFilter("type:raw","video")).empty(),
            "UI filter broadened an explicit text category");
        Require(Find(raw,search::WithTypeFilter("name:","photo")).empty(),
            "UI category discarded an empty typed condition");
        Require(search::WithTypeFilter("name:\"forest","")=="name:\"forest",
            "all-media selection changed the existing query text");
        Exec(raw,"ROLLBACK TO media_filter_fixture; RELEASE media_filter_fixture;");
        for (const auto query : {"date:","type:","location:","name:","camera:","tag:","type:\"\"","location:Paris date:"}) {
            Require(Find(raw,query).empty(),"empty typed condition was silently discarded");
            Require(search::Suggestions(raw,query).empty(),"empty typed filter suggested unrelated metadata");
        }

        auto suggestions = search::Suggestions(raw,"Paris");
        Require(suggestions.size() == 1 && suggestions[0].label == "Location: Paris", "categorized suggestion failed");
        Require(Find(raw,suggestions[0].query) == std::vector<int>({4,1,5}), "suggestion query failed");
        Require(search::Suggestions(raw,"type:jpeg").size() == 1, "type suggestion failed");
        Require(search::Suggestions(raw,"type:avif").empty(), "nonexistent type suggested");
        Require(search::Suggestions(raw,"2025")[0].label == "Date: 2025-06", "date suggestion failed");
        Require(search::Suggestions(raw,"IMG_100%")[0].label == "Name: IMG_100%.JPG", "suggestion escaping failed");
        Require(search::Suggestions(raw,"Paris jpeg").empty(), "multi-term suggestion changed context");

        // A separate fixture makes calendar boundary and Boolean expectations
        // independent of the metadata/suggestion examples above.
        Exec(raw, "SAVEPOINT calendar_fixture; DELETE FROM images;"
            "INSERT INTO images VALUES"
            "(101,'leap.JPG','Paris','2024-02-29 23:59:59','2026-01-01',NULL),"
            "(102,'march.png','Paris','2024-03-01T00:00:00','2026-01-01',NULL),"
            "(103,'leap.jpeg','New York','2024-02-29T12:00:00','2026-01-01',NULL),"
            "(104,'imported.png','Paris','','2024-02-01 08:00:00',NULL),"
            "(105,'june.jpg','Paris','2025-06-30 23:59:59','2026-01-01',NULL),"
            "(106,'july.jpg','Paris','2025-07-01','2026-01-01',NULL),"
            "(107,'suffix.foo','Paris','2024-02-28','2026-01-01',NULL),"
            "(108,'year-end.jpg','Paris','9999-12-31T23:59:59','2026-01-01',NULL);");
        Require(Find(raw,"date:2024-2") == std::vector<int>({101,103,107,104}), "month normalization/bounds failed");
        Require(Find(raw,"date:2024-2-29 location:Paris type:jpeg") == std::vector<int>{101}, "three-way filter failed");
        Require(Find(raw,"type:JPG,.PNG location:Paris date:2024-2..2024-3") == std::vector<int>({102,101,104}), "OR type list escaped AND group");
        Require(Find(raw,"date:2024-02-29..2024-03-01") == std::vector<int>({102,101,103}), "inclusive final day failed");
        Require(Find(raw,"date:2025-6") == std::vector<int>{105}, "month end crossed into July");
        Require(Find(raw,"date:2024 date:2024-3") == std::vector<int>{102}, "repeated filters did not intersect");
        Require(Find(raw,"type:jpg type:png").empty(), "repeated type filters unexpectedly broadened");
        Require(Find(raw,"type:jpg,jpeg,jpg") == std::vector<int>({108,106,105,101,103}), "alias list failed");
        Require(Find(raw,"type:foo,png location:Paris date:2024") == std::vector<int>({102,107,104}), "unknown literal extension list failed");
        Require(Find(raw,"date:9999") == std::vector<int>{108}, "maximum year failed");
        Require(Find(raw,"date:9999-12-31") == std::vector<int>{108}, "maximum day failed");
        for (const auto query : {"date:2023-02-29", "date:1900-02-29", "date:2024-04-31",
            "date:2024-13", "date:0000", "date:2024-2-0", "date:2024-", "date:2024-2-",
            "date:2024-2-29-1", "date:2025..2024", "date:2024..", "date:..2024",
            "date:2024-2..2024-2..2024-3", "date:2024%", "type:jpg,", "type:,jpg", "type:jpg,,png"})
            Require(Find(raw,query).empty(), "invalid filter broadened query");
        Require(search::ParseDateWindow("2000-02-29").has_value(), "Gregorian century leap day failed");
        Require(search::BuildPredicate("type:jpg,jpeg,jpg").values.size() == 4, "duplicate aliases expanded SQL");
        Exec(raw,"ROLLBACK TO calendar_fixture; RELEASE calendar_fixture;");

        // Exercise the real SQL consumer of the shared admission registry.
        Exec(raw,"SAVEPOINT format_fixture; DELETE FROM images;");
        int formatId = 101;
        for (const auto& format : mimage::image::formats::Registry) {
            auto stmt = search::Prepare(raw,"INSERT INTO images(id,filename,date_added) VALUES(?,?,'2026-01-01')");
            Require(sqlite3_bind_int(stmt.get(),1,formatId++) == SQLITE_OK,"format ID bind failed");
            search::Bind(raw,stmt.get(),2,"fixture" + std::string(format.extension));
            Require(sqlite3_step(stmt.get()) == SQLITE_DONE,"format fixture insert failed");
        }
        Require(Find(raw,"type:jpeg") == std::vector<int>({112,111,102,101}),"JPEG admission/search family differs");
        Require(Find(raw,"type:tiff") == std::vector<int>({107,106}),"TIFF admission/search family differs");
        formatId = 101;
        for (const auto& format : mimage::image::formats::Registry) {
            const auto ext = format.extension;
            if (ext != ".jpg" && ext != ".jpeg" && ext != ".jpe" && ext != ".jfif" && ext != ".tif" && ext != ".tiff")
                Require(Find(raw,"type:" + std::string(ext)) == std::vector<int>{formatId},"accepted extension absent from SQL search");
            ++formatId;
        }
        Exec(raw,"ROLLBACK TO format_fixture; RELEASE format_fixture;");

        Exec(raw,"UPDATE images SET location_name='London' WHERE id=1;");
        Require(Find(raw,"location:London") == std::vector<int>{1}, "metadata update was not searchable");
        Exec(raw,"DELETE FROM images WHERE id=1;");
        Require(Find(raw,"location:London").empty(), "deleted image remained searchable");

        // Exercise cancellation in the real SQL path on a representative library.
        Exec(raw,"WITH RECURSIVE n(i) AS (VALUES(10) UNION ALL SELECT i+1 FROM n WHERE i<30009) "
            "INSERT INTO images SELECT i,'photo_'||i||'.jpg','Test City','2026-01-01','2026-01-01','Camera' FROM n;");
        const auto started = std::chrono::steady_clock::now();
        Require(Find(raw,"no_such_photo").empty(), "large-library no-match failed");
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - started).count();
        sqlite3_progress_handler(raw, 100, [](void*) { return 1; }, nullptr);
        bool cancelled = false;
        try { (void)Find(raw,"no_such_photo"); }
        catch (const std::runtime_error&) { cancelled = sqlite3_errcode(raw) == SQLITE_INTERRUPT; }
        sqlite3_progress_handler(raw, 0, nullptr, nullptr);
        Require(cancelled, "SQL cancellation was swallowed");
        Require(Find(raw,"type:jpeg",201).size() == 201, "cap sentinel failed");
        Require(Find(raw,"type:jpeg",201)[0] == 30009, "stable date/id order failed");

        // Phase 1 hybrid search primitives: structured/free-text split & RRF fusion.
        {
            const auto emptySplit = search::SplitQueryTerms("   ");
            Require(emptySplit.structuredQuery.empty() && emptySplit.freeText.empty(), "empty split failed");

            const auto pureFree = search::SplitQueryTerms("mountain 日落 \"New York\"");
            Require(pureFree.structuredQuery.empty(), "pure free-text got structured query");
            Require(pureFree.freeText == "mountain 日落 New York", "free-text join mismatch");

            const auto mixed = search::SplitQueryTerms("date:2026-1..2026-10 type:jpg,png \"snowy\" mountain 山");
            Require(mixed.structuredQuery == "date:\"2026-1..2026-10\" type:\"jpg,png\"", "structured serialization mismatch");
            Require(mixed.freeText == "snowy mountain 山", "mixed free-text mismatch");

            const auto allJpgPred = search::BuildPredicate("type:jpeg");
            auto allJpgStmt = search::Prepare(raw,
                "SELECT images.id FROM images WHERE " + allJpgPred.sql + " LIMIT ?");
            int jpgIdx = 1;
            for (const auto& v : allJpgPred.values) search::Bind(raw, allJpgStmt.get(), jpgIdx++, v);
            sqlite3_bind_int(allJpgStmt.get(), jpgIdx, 50000);
            int largeCount = 0;
            while (sqlite3_step(allJpgStmt.get()) == SQLITE_ROW) ++largeCount;
            Require(largeCount > 1000, "direct BuildPredicate ID scan remained clamped at 1000");

            const auto rrf = search::FuseRrfRanks({ {10, 20, 30, 0, -1}, {20, 40, 10} }, 3, 60.0);
            Require(rrf == std::vector<int64_t>({20, 10, 40}), "RRF rank fusion order mismatch");

            const auto weighted = search::FuseRrfRanks({ {10, 20}, {20, 10} }, 2, 60.0, {1.0, 0.85});
            Require(weighted == std::vector<int64_t>({10, 20}), "Weighted RRF order mismatch");

            // Edge cases: intra-list duplicates, partial weights, empty inputs, non-positive limits.
            const auto dupInList = search::FuseRrfRanks({ {10, 10, 20}, {20, 10} }, 2, 60.0);
            Require(dupInList == std::vector<int64_t>({10, 20}), "Intra-list duplicates affected fusion order");

            const auto partialWeights = search::FuseRrfRanks({ {10, 20}, {20, 10} }, 2, 60.0, {0.5});
            Require(partialWeights == std::vector<int64_t>({20, 10}), "Partial weights default mismatch");

            Require(search::FuseRrfRanks({}, 5).empty(), "empty rankedLists returned non-empty");
            Require(search::FuseRrfRanks({ {10, 20} }, 0).empty(), "limit <= 0 returned non-empty");
            Require(search::FuseRrfRanks({ {10, 20} }, -1).empty(), "negative limit returned non-empty");

            Require(search::EscapeLike("C:\\dir_name%100!\\") == "C:\\dir!_name!%100!!\\", "EscapeLike escaping failed");
        }

        // Normalized Chinese location matching & short-stem guard.
        {
            auto contains = [](const std::vector<std::string>& terms, std::string_view target) {
                return std::find(terms.begin(), terms.end(), target) != terms.end();
            };
            Require(search::ExpandLocationTerms("深圳市") == std::vector<std::string>({"深圳市", "深圳"}),
                "ExpandLocationTerms('深圳市') mismatch");
            Require(search::ExpandLocationTerms("广东省") == std::vector<std::string>({"广东省", "广东"}),
                "ExpandLocationTerms('广东省') mismatch");
            Require(search::ExpandLocationTerms("龙岗区") == std::vector<std::string>({"龙岗区", "龙岗"}),
                "ExpandLocationTerms('龙岗区') mismatch");
            Require(contains(search::ExpandLocationTerms("延边朝鲜族自治州"), "延边朝鲜族"),
                "ExpandLocationTerms('延边朝鲜族自治州') missing stem");
            Require(contains(search::ExpandLocationTerms("香港特别行政区"), "香港"),
                "ExpandLocationTerms('香港特别行政区') missing stem");
            Require(search::ExpandLocationTerms("沙市") == std::vector<std::string>({"沙市"}),
                "short stem guard failed for '沙市'");
            Require(search::ExpandLocationTerms("津市") == std::vector<std::string>({"津市"}),
                "short stem guard failed for '津市'");
            Require(search::ExpandLocationTerms("东区") == std::vector<std::string>({"东区"}),
                "short stem guard failed for '东区'");

            Exec(raw, "SAVEPOINT location_norm_fixture; DELETE FROM images; INSERT INTO images VALUES"
                "(501,'sz.jpg','广东 深圳 龙岗区','2026-02-01','2026-02-01','Canon'),"
                "(502,'cz.jpg','湖南 郴州 北湖区','2026-02-02','2026-02-02','Sony');");
            for (const auto* q : {"深圳", "深圳市", "广东省", "龙岗区", "location:深圳市", "location:深圳"}) {
                Require(Find(raw, q) == std::vector<int>{501}, "normalized location query failed");
            }
            const auto cityPred = search::BuildLocationFilterPredicate("湖南 郴州");
            auto cityStmt = search::Prepare(raw,
                "SELECT images.id FROM images WHERE " + cityPred.sql + " ORDER BY images.id");
            int cityIdx = 1;
            for (const auto& v : cityPred.values) search::Bind(raw, cityStmt.get(), cityIdx++, v);
            std::vector<int> cityIds;
            int cityRc = SQLITE_OK;
            while ((cityRc = sqlite3_step(cityStmt.get())) == SQLITE_ROW) {
                cityIds.push_back(sqlite3_column_int(cityStmt.get(), 0));
            }
            Require(cityRc == SQLITE_DONE, "city filter query step failed");
            Require(cityIds == std::vector<int>{502}, "BuildLocationFilterPredicate('湖南 郴州') mismatch");

            const auto locSuggestions = search::Suggestions(raw, "深圳市");
            Require(locSuggestions.size() == 1 && locSuggestions[0].label == "Location: 广东 深圳 龙岗区",
                "normalized location suggestion failed");

            // Empty field value "location:" should not broaden query in BuildLocationFilterPredicate
            const auto emptyLocPred = search::BuildLocationFilterPredicate("location:");
            Require(emptyLocPred.sql.find("AND 0") != std::string::npos,
                "BuildLocationFilterPredicate('location:') should reject all rows");

            // LocationAliasResolver hook expands non-ASCII overseas alias cleanly
            search::LocationAliasResolver mockResolver = [](std::string_view term) -> std::vector<std::string> {
                if (term == "东京") return { "Tokyo" };
                return {};
            };
            Exec(raw, "INSERT INTO images VALUES(503,'tk.jpg','Tokyo, Japan','2026-02-03','2026-02-03','Sony');");
            const auto aliasPred = search::BuildLocationFilterPredicate("东京", mockResolver);
            auto aliasStmt = search::Prepare(raw, "SELECT images.id FROM images WHERE " + aliasPred.sql);
            int aliasIdx = 1;
            for (const auto& v : aliasPred.values) search::Bind(raw, aliasStmt.get(), aliasIdx++, v);
            std::vector<int> aliasIds;
            int aliasRc = SQLITE_OK;
            while ((aliasRc = sqlite3_step(aliasStmt.get())) == SQLITE_ROW) {
                aliasIds.push_back(sqlite3_column_int(aliasStmt.get(), 0));
            }
            Require(aliasRc == SQLITE_DONE && aliasIds == std::vector<int>{503},
                "LocationAliasResolver should match overseas photo 'Tokyo, Japan'");

            const auto aliasSuggestions = search::Suggestions(raw, "东京", mockResolver);
            Require(aliasSuggestions.size() == 1 && aliasSuggestions[0].label == "Location: Tokyo, Japan",
                "Suggestions with LocationAliasResolver failed");

            Exec(raw, "ROLLBACK TO location_norm_fixture; RELEASE location_norm_fixture;");
        }

        Require(sqlite3_next_stmt(raw,nullptr) == nullptr, "prepared statements leaked");
        std::cout << "Photo search regression passed (metadata, calendar/ranges, Boolean type lists, suggestions, literals, limits, updates, cancellation).\n"
            << "30,000-photo no-match scan: " << elapsed << " ms (Debug, synthetic fixture).\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
