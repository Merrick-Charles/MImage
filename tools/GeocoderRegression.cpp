#include "pch.h"
#include "Core/AiPreferences.h"
#include "Core/OfflineGeocoder.h"
#include "Data/Database.h"
#include "Data/ImageRepository.h"
#include "Data/LocationRepository.h"
#include "Data/PhotoSearch.h"
#include "Map/MapQuery.h"
#include <sqlite3.h>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <memory>
#include <shellapi.h>
#include <shlobj.h>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

using mimage::core::OfflineGeocoder;

size_t g_checks = 0;

void Require(bool condition, const std::string& message) {
    ++g_checks;
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void ExecSql(sqlite3* db, const char* sql) {
    char* err = nullptr;
    const int rc = sqlite3_exec(db, sql, nullptr, nullptr, &err);
    if (rc != SQLITE_OK) {
        std::string msg = err ? err : sqlite3_errmsg(db);
        if (err) sqlite3_free(err);
        throw std::runtime_error("SQL error: " + msg);
    }
}

std::vector<uint8_t> MakeSquarePolygonBlob(double minLon, double minLat, double maxLon, double maxLat) {
    // 1 polygon, 1 ring, 5 closed vertices
    std::vector<uint8_t> blob(4 + 4 + 4 + 5 * 2 * sizeof(double));
    size_t off = 0;
    const uint32_t polyCount = 1;
    const uint32_t ringCount = 1;
    const uint32_t ptCount = 5;
    std::memcpy(blob.data() + off, &polyCount, 4); off += 4;
    std::memcpy(blob.data() + off, &ringCount, 4); off += 4;
    std::memcpy(blob.data() + off, &ptCount, 4); off += 4;
    const double coords[10] = {
        minLon, minLat,
        maxLon, minLat,
        maxLon, maxLat,
        minLon, maxLat,
        minLon, minLat
    };
    std::memcpy(blob.data() + off, coords, sizeof(coords));
    return blob;
}

void InsertTestAdminRow(
    sqlite3* db,
    int64_t id,
    int level,
    const char* displayName,
    double minLon,
    double minLat,
    double maxLon,
    double maxLat,
    const std::vector<uint8_t>& blob) {
    sqlite3_stmt* stmt = nullptr;
    Require(sqlite3_prepare_v2(
        db,
        "INSERT INTO admin_regions "
        "(id, adcode, level, province, city, district, display_name, "
        "min_lon, max_lon, min_lat, max_lat, center_lon, center_lat, area_deg2, polygons) "
        "VALUES (?1, '000000', ?2, '', '', '', ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11);",
        -1,
        &stmt,
        nullptr) == SQLITE_OK, "prepare insert admin_regions");
    sqlite3_bind_int64(stmt, 1, id);
    sqlite3_bind_int(stmt, 2, level);
    sqlite3_bind_text(stmt, 3, displayName, -1, SQLITE_TRANSIENT);
    sqlite3_bind_double(stmt, 4, minLon);
    sqlite3_bind_double(stmt, 5, maxLon);
    sqlite3_bind_double(stmt, 6, minLat);
    sqlite3_bind_double(stmt, 7, maxLat);
    sqlite3_bind_double(stmt, 8, (minLon + maxLon) * 0.5);
    sqlite3_bind_double(stmt, 9, (minLat + maxLat) * 0.5);
    sqlite3_bind_double(stmt, 10, std::max((maxLon - minLon) * (maxLat - minLat), 1e-6));
    sqlite3_bind_blob(stmt, 11, blob.data(), static_cast<int>(blob.size()), SQLITE_TRANSIENT);
    Require(sqlite3_step(stmt) == SQLITE_DONE, "step insert admin_regions");
    sqlite3_finalize(stmt);

    sqlite3_stmt* rt = nullptr;
    Require(sqlite3_prepare_v2(
        db,
        "INSERT INTO admin_rtree (id, min_lon, max_lon, min_lat, max_lat) VALUES (?1, ?2, ?3, ?4, ?5);",
        -1,
        &rt,
        nullptr) == SQLITE_OK, "prepare insert admin_rtree");
    sqlite3_bind_int64(rt, 1, id);
    sqlite3_bind_double(rt, 2, minLon);
    sqlite3_bind_double(rt, 3, maxLon);
    sqlite3_bind_double(rt, 4, minLat);
    sqlite3_bind_double(rt, 5, maxLat);
    Require(sqlite3_step(rt) == SQLITE_DONE, "step insert admin_rtree");
    sqlite3_finalize(rt);
}

void TestIsCoordinateString() {
    Require(OfflineGeocoder::IsCoordinateString("22.6077,114.3227"), "coord no space");
    Require(OfflineGeocoder::IsCoordinateString("-33.8688, 151.2093"), "coord negative + space");
    Require(OfflineGeocoder::IsCoordinateString(" +39.9073 , +116.3913 "), "coord spaces and plus");
    Require(OfflineGeocoder::IsCoordinateString("39,116"), "integer coords");
    Require(OfflineGeocoder::IsCoordinateString("-90, 180"), "boundary integer coords");

    Require(!OfflineGeocoder::IsCoordinateString(""), "empty string is not coord");
    Require(!OfflineGeocoder::IsCoordinateString("   "), "whitespace is not coord");
    Require(!OfflineGeocoder::IsCoordinateString("Tokyo, Japan"), "city/country is not coord");
    Require(!OfflineGeocoder::IsCoordinateString("广东 深圳 龙岗区"), "chinese location is not coord");
    Require(!OfflineGeocoder::IsCoordinateString("2026-01-01"), "date is not coord");
    Require(!OfflineGeocoder::IsCoordinateString("123"), "single int is not coord");
    Require(!OfflineGeocoder::IsCoordinateString("22.6077"), "single float is not coord");
    Require(!OfflineGeocoder::IsCoordinateString("22., 114.3"), "trailing dot rejected");
    Require(!OfflineGeocoder::IsCoordinateString(".5, 114.3"), "leading dot rejected");
    Require(!OfflineGeocoder::IsCoordinateString("22.6, 114.3, 10"), "three numbers rejected");
    Require(!OfflineGeocoder::IsCoordinateString("1e5, 2.0"), "scientific notation rejected");
    Require(!OfflineGeocoder::IsCoordinateString("NaN, 0"), "NaN rejected");
    Require(!OfflineGeocoder::IsCoordinateString("1" + std::string(400, '0') + ".0, 0.0"), "overflowing number rejected");
}

void TestMissingAndCorruptDb() {
    auto& geocoder = OfflineGeocoder::Instance();

    // Missing DB returns false, keeps IsAvailable() == false, and ReverseGeocode stays std::nullopt
    // without silently re-opening the discovered DB until Close() is called.
    Require(!geocoder.Initialize(L"Z:\\nonexistent\\geocoder.db"), "missing db Initialize returns false");
    Require(!geocoder.IsAvailable(), "IsAvailable false after bad Initialize");
    Require(!geocoder.ReverseGeocode(22.6077, 114.3227).has_value(), "ReverseGeocode nullopt when bad Initialize");
    Require(geocoder.FindGlobalAliases("东京").empty(), "FindGlobalAliases empty when unavailable");

    // Create temp directory for corrupt/malformed DB tests.
    std::error_code ec;
    const auto tmpDir = std::filesystem::temp_directory_path(ec) /
        (L"mimage-geocoder-test-" + std::to_wstring(GetCurrentProcessId()));
    std::filesystem::create_directories(tmpDir, ec);

    // 1) Empty/wrong-schema SQLite file must fail Initialize cleanly.
    const auto wrongSchemaDb = tmpDir / L"wrong_schema.db";
    std::filesystem::remove(wrongSchemaDb, ec);
    {
        sqlite3* raw = nullptr;
        Require(sqlite3_open(wrongSchemaDb.string().c_str(), &raw) == SQLITE_OK, "create wrong_schema db");
        ExecSql(raw, "CREATE TABLE foo(id INTEGER PRIMARY KEY);");
        sqlite3_close(raw);
    }
    Require(!geocoder.Initialize(wrongSchemaDb), "wrong schema Initialize returns false");
    Require(!geocoder.IsAvailable(), "IsAvailable false after wrong schema Initialize");

    // 2) Truncated & corrupt BLOBs inside a valid geocoder schema must not crash or trigger UB.
    const auto malformedDb = tmpDir / L"malformed_blobs.db";
    std::filesystem::remove(malformedDb, ec);
    {
        sqlite3* raw = nullptr;
        Require(sqlite3_open(malformedDb.string().c_str(), &raw) == SQLITE_OK, "create malformed db");
        ExecSql(raw,
            "CREATE TABLE admin_regions ("
            "  id INTEGER PRIMARY KEY, adcode TEXT NOT NULL, level INTEGER NOT NULL,"
            "  province TEXT NOT NULL, city TEXT NOT NULL, district TEXT NOT NULL,"
            "  display_name TEXT NOT NULL, min_lon REAL NOT NULL, max_lon REAL NOT NULL,"
            "  min_lat REAL NOT NULL, max_lat REAL NOT NULL, center_lon REAL NOT NULL,"
            "  center_lat REAL NOT NULL, area_deg2 REAL NOT NULL, polygons BLOB NOT NULL);"
            "CREATE VIRTUAL TABLE admin_rtree USING rtree(id, min_lon, max_lon, min_lat, max_lat);"
            "CREATE TABLE global_places ("
            "  id INTEGER PRIMARY KEY, name TEXT NOT NULL, country TEXT NOT NULL,"
            "  display_name TEXT NOT NULL, aliases TEXT NOT NULL DEFAULT '',"
            "  lat REAL NOT NULL, lon REAL NOT NULL);"
            "CREATE VIRTUAL TABLE global_rtree USING rtree(id, min_lon, max_lon, min_lat, max_lat);");

        // Row 1: 3-byte truncated header
        InsertTestAdminRow(raw, 1, 3, "TruncatedHeader", 113.0, 22.0, 115.0, 23.0, {1, 0, 0});
        // Row 2: malicious huge ptCount (0xFFFFFFFF) with small buffer (overflow guard)
        std::vector<uint8_t> overflowBlob(12);
        const uint32_t one = 1;
        const uint32_t huge = 0xFFFFFFFFu;
        std::memcpy(overflowBlob.data() + 0, &one, 4);
        std::memcpy(overflowBlob.data() + 4, &one, 4);
        std::memcpy(overflowBlob.data() + 8, &huge, 4);
        InsertTestAdminRow(raw, 2, 3, "OverflowPtCount", 113.0, 22.0, 115.0, 23.0, overflowBlob);
        // Row 3: ringCount = 0
        std::vector<uint8_t> zeroRingBlob(8);
        const uint32_t zero = 0;
        std::memcpy(zeroRingBlob.data() + 0, &one, 4);
        std::memcpy(zeroRingBlob.data() + 4, &zero, 4);
        InsertTestAdminRow(raw, 3, 3, "ZeroRingCount", 113.0, 22.0, 115.0, 23.0, zeroRingBlob);
        // Row 4: valid fallback polygon with lower priority (level 2)
        InsertTestAdminRow(raw, 4, 2, "ValidFallbackRegion", 113.0, 22.0, 115.0, 23.0,
            MakeSquarePolygonBlob(113.0, 22.0, 115.0, 23.0));

        sqlite3_close(raw);
    }

    Require(geocoder.Initialize(malformedDb), "Initialize malformed_blobs db");
    const auto hit = geocoder.ReverseGeocode(22.5, 114.0);
    Require(hit.has_value() && hit->displayName == "ValidFallbackRegion",
        "corrupt BLOBs safely skipped and valid polygon matched");

    // Corrupt coastal row only (point outside valid polygon -> coastal check hits corrupt rows cleanly).
    const auto miss = geocoder.ReverseGeocode(22.5, 115.2);
    Require(miss.has_value() && miss->displayName == "ValidFallbackRegion",
        "coastal fallback ignores corrupt BLOBs and measures valid polygon");

    geocoder.Close();
    std::filesystem::remove_all(tmpDir, ec);
}

void TestRealGeocoderDb() {
    auto& geocoder = OfflineGeocoder::Instance();

    // Ensure Close() above re-enabled lazy discovery on next ReverseGeocode / IsAvailable.
    const auto discovered = OfflineGeocoder::DiscoverDatabasePath();
    Require(!discovered.empty() && std::filesystem::exists(discovered),
        "DiscoverDatabasePath locates Map/geocoder.db");
    Require(geocoder.IsAvailable(), "lazy auto-init succeeds after Close()");

    // Invalid / zero coordinates
    Require(!geocoder.ReverseGeocode(0.0, 0.0).has_value(), "(0,0) rejected");
    Require(!geocoder.ReverseGeocode(1e-7, -1e-7).has_value(), "near-zero coord rejected");
    Require(!geocoder.ReverseGeocode(91.0, 0.0).has_value(), "lat > 90 rejected");
    Require(!geocoder.ReverseGeocode(-91.0, 0.0).has_value(), "lat < -90 rejected");
    Require(!geocoder.ReverseGeocode(0.0, 181.0).has_value(), "lon > 180 rejected");
    Require(!geocoder.ReverseGeocode(0.0, -181.0).has_value(), "lon < -180 rejected");
    Require(!geocoder.ReverseGeocode(std::numeric_limits<double>::quiet_NaN(), 114.0).has_value(), "NaN lat rejected");
    Require(!geocoder.ReverseGeocode(22.5, std::numeric_limits<double>::infinity()).has_value(), "Inf lon rejected");

    // Exact PIP & boundary tests
    struct ExactCase {
        const char* label;
        double lat;
        double lon;
        const char* expectedDisplay;
    };
    const ExactCase exactCases[] = {
        {"Shenzhen Dapeng Xichong", 22.4820, 114.5520, "广东 深圳 龙岗区"},
        {"Shenzhen Dameisha",       22.6077, 114.3227, "广东 深圳 盐田区"},
        {"Huizhou Huidong",         22.7850, 114.7290, "广东 惠州 惠东县"},
        {"Weizhou Island",          21.0522, 109.1389, "广西 北海 海城区"},
        {"Beijing Tiananmen",       39.9073, 116.3913, "北京 东城区"},
        {"HK Central",              22.2819, 114.1580, "香港 中西区"},
        {"Macau St Paul",           22.1976, 113.5409, "澳门 花王堂区"},
        {"Hebei Sanhe enclave",     39.9830, 116.8090, "河北 廊坊 三河市"},
        {"Jilin City",              43.8380, 126.5500, "吉林 吉林市 船营区"},
        {"Hainan Lingshui",         18.5060, 110.0370, "海南 陵水黎族自治县"},
        {"Jiayuguan",               39.7730,  98.2890, "甘肃 嘉峪关"},
        {"Dongguan",                23.0207, 113.7518, "广东 东莞"},
        {"Taipei",                  25.0330, 121.5654, "台湾"},
        {"Xiangtan",                27.8890, 112.8610, "湖南 湘潭 雨湖区"},
        {"Chenzhou",                25.8090, 113.0320, "湖南 郴州 苏仙区"},
        {"Turpan",                  42.7860,  88.6429, "新疆 吐鲁番 托克逊县"},
        {"Zhangjiajie",             29.3672, 110.6150, "湖南 张家界 武陵源区"},
    };

    for (const auto& c : exactCases) {
        const auto res = geocoder.ReverseGeocode(c.lat, c.lon);
        Require(res.has_value(), std::string(c.label) + " returned nullopt");
        Require(res->displayName == c.expectedDisplay,
            std::string(c.label) + " got '" + res->displayName + "', expected '" + c.expectedDisplay + "'");
        Require(res->isChina, std::string(c.label) + " must have isChina=true");
        Require(res->country.empty(), std::string(c.label) + " China row must have empty country");
        Require(res->city == res->displayName, std::string(c.label) + " China city must equal displayName");
        Require(res->displayName.find("北京 北京") == std::string::npos, "no duplicate municipality");
    }

    // Coastal fallback (offshore coordinates inside China box outside simplified polygons)
    const auto coastalDapeng = geocoder.ReverseGeocode(22.40, 114.55);
    Require(coastalDapeng.has_value() && coastalDapeng->displayName == "广东 深圳 龙岗区" && coastalDapeng->isChina,
        "coastal offshore Dapeng falls back within 0.5 deg to 广东 深圳 龙岗区");
    const auto coastalWeizhou = geocoder.ReverseGeocode(20.95, 109.14);
    Require(coastalWeizhou.has_value() && coastalWeizhou->displayName == "广西 北海 海城区" && coastalWeizhou->isChina,
        "coastal offshore Weizhou falls back within 0.5 deg to 广西 北海 海城区");

    // Overseas global_places checks
    const auto tokyo = geocoder.ReverseGeocode(35.6762, 139.6503);
    Require(tokyo.has_value() && tokyo->displayName == "Tokyo, Japan" &&
        tokyo->city == "Tokyo" && tokyo->country == "Japan" && !tokyo->isChina,
        "Tokyo resolved cleanly");

    const auto london = geocoder.ReverseGeocode(51.5074, -0.1278);
    Require(london.has_value() && london->displayName == "London, United Kingdom" &&
        london->city == "London" && london->country == "United Kingdom" && !london->isChina,
        "London resolved cleanly");

    // Open ocean
    Require(!geocoder.ReverseGeocode(0.0, -160.0).has_value(), "open ocean returns nullopt");

    // FindGlobalAliases
    Require(geocoder.FindGlobalAliases("").empty(), "empty alias query returns empty");
    Require(geocoder.FindGlobalAliases("   ").empty(), "blank alias query returns empty");
    Require(geocoder.FindGlobalAliases("100%_!").empty(), "LIKE wildcard characters safely escaped");
    const auto tokyoAlias = geocoder.FindGlobalAliases("东京");
    Require(tokyoAlias.find("Tokyo") != std::string::npos,
        "FindGlobalAliases('东京') includes Tokyo, got: " + tokyoAlias);
    const auto londonAlias = geocoder.FindGlobalAliases("伦敦");
    Require(londonAlias.find("London") != std::string::npos,
        "FindGlobalAliases('伦敦') includes London, got: " + londonAlias);

    // Performance benchmark: 1,000 calls < 500 ms
    const std::pair<double, double> benchPoints[] = {
        {22.4820, 114.5520},
        {39.9073, 116.3913},
        {22.2819, 114.1580},
        {27.8890, 112.8610},
        {22.4000, 114.5500},
        {35.6762, 139.6503},
        {51.5074, -0.1278},
        {29.3672, 110.6150},
        {43.8380, 126.5500},
        {0.0, -160.0},
    };
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < 1000; ++i) {
        const auto& pt = benchPoints[i % 10];
        const auto res = geocoder.ReverseGeocode(pt.first, pt.second);
        if ((i % 10) != 9) {
            Require(res.has_value(), "benchmark hit must resolve");
        }
    }
    const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start).count();
    std::cout << "Benchmark 1,000 ReverseGeocode calls: " << elapsedMs << " ms\n";
    Require(elapsedMs < 500, "1,000 reverse geocode calls took " + std::to_string(elapsedMs) + " ms (>= 500 ms limit)");
}

struct TempDirGuard {
    std::filesystem::path dir;
    explicit TempDirGuard(const std::wstring& prefix) {
        std::error_code ec;
        dir = std::filesystem::temp_directory_path(ec) /
            (prefix + std::to_wstring(GetCurrentProcessId()));
        std::filesystem::remove_all(dir, ec);
        std::filesystem::create_directories(dir, ec);
    }
    ~TempDirGuard() {
        mimage::data::Database::Instance().Close();
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
};

int ScalarInt(sqlite3* db, const char* sql) {
    sqlite3_stmt* stmt = nullptr;
    Require(sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) == SQLITE_OK, "prepare scalar int");
    Require(sqlite3_step(stmt) == SQLITE_ROW, "step scalar int");
    const int val = sqlite3_column_int(stmt, 0);
    sqlite3_finalize(stmt);
    return val;
}

std::string ScalarText(sqlite3* db, const char* sql) {
    sqlite3_stmt* stmt = nullptr;
    Require(sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) == SQLITE_OK, "prepare scalar text");
    Require(sqlite3_step(stmt) == SQLITE_ROW, "step scalar text");
    const auto* txt = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0));
    std::string out = txt ? txt : "";
    sqlite3_finalize(stmt);
    return out;
}

void InsertTestImage(
    sqlite3* db,
    int64_t id,
    const std::string& path,
    std::optional<double> lat,
    std::optional<double> lon,
    std::optional<std::string> locationName) {
    sqlite3_stmt* stmt = nullptr;
    Require(sqlite3_prepare_v2(
        db,
        "INSERT INTO images(id, file_path, filename, date_taken, date_added, gps_latitude, gps_longitude, location_name) "
        "VALUES(?1, ?2, ?3, '2026-03-01', '2026-03-01', ?4, ?5, ?6);",
        -1,
        &stmt,
        nullptr) == SQLITE_OK, "prepare InsertTestImage");
    sqlite3_bind_int64(stmt, 1, id);
    sqlite3_bind_text(stmt, 2, path.data(), static_cast<int>(path.size()), SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 3, path.data(), static_cast<int>(path.size()), SQLITE_TRANSIENT);
    if (lat.has_value()) sqlite3_bind_double(stmt, 4, *lat);
    else sqlite3_bind_null(stmt, 4);
    if (lon.has_value()) sqlite3_bind_double(stmt, 5, *lon);
    else sqlite3_bind_null(stmt, 5);
    if (locationName.has_value()) {
        sqlite3_bind_text(stmt, 6, locationName->data(), static_cast<int>(locationName->size()), SQLITE_TRANSIENT);
    } else {
        sqlite3_bind_null(stmt, 6);
    }
    Require(sqlite3_step(stmt) == SQLITE_DONE, "step InsertTestImage");
    sqlite3_finalize(stmt);
}

void TestOpenWriteAndLocationRepositoryCache() {
    auto& dbMgr = mimage::data::Database::Instance();
    dbMgr.Close();
    Require(dbMgr.OpenWriteConnection() == nullptr, "OpenWriteConnection returns nullptr when closed");

    Require(dbMgr.Initialize(L":memory:"), "init in-memory db");
    Require(dbMgr.OpenWriteConnection() == nullptr, "OpenWriteConnection returns nullptr on :memory:");
    dbMgr.Close();

    TempDirGuard tmp(L"mimage-loccache-");
    const auto dbPath = tmp.dir / L"cache.db";
    Require(dbMgr.Initialize(dbPath.wstring()), "init file db for OpenWriteConnection");

    {
        std::unique_ptr<sqlite3, decltype(&sqlite3_close)> writer(
            dbMgr.OpenWriteConnection(), &sqlite3_close);
        Require(writer != nullptr, "OpenWriteConnection returns valid handle on file db");
        Require(ScalarText(writer.get(), "PRAGMA journal_mode;") == "wal",
            "OpenWriteConnection configures WAL journal_mode");
        Require(ScalarInt(writer.get(), "PRAGMA synchronous;") == 1,
            "OpenWriteConnection configures synchronous=NORMAL");

        mimage::data::LocationRepository locRepo(writer.get());
        Require(locRepo.Insert({0, 22.6077, 114.3227, "22.6077,114.3227", "", "", 0}),
            "insert legacy coordinate cache row");
        Require(locRepo.Insert({0, 22.6077, 114.3227, "Unknown", "", "", 0}),
            "insert Unknown cache row");
        Require(locRepo.Insert({0, 22.6077, 114.3227, "", "", "", 0}),
            "insert empty city cache row");
        Require(locRepo.Insert({0, 0.0, 0.0, "ZeroOriginCity", "", "", 0}),
            "insert (0,0) poison cache row");

        Require(!locRepo.Lookup(0.0, 0.0).has_value(), "Lookup rejects (0,0)");
        Require(!locRepo.Lookup(1e-7, -1e-7).has_value(), "Lookup rejects near-zero");
        Require(!locRepo.Lookup(std::numeric_limits<double>::quiet_NaN(), 114.0).has_value(),
            "Lookup rejects NaN");
        Require(!locRepo.Lookup(91.0, 0.0).has_value(), "Lookup rejects out-of-range lat");
        Require(!locRepo.Lookup(22.6077, 114.3227).has_value(),
            "Lookup rejects legacy coordinate/Unknown/empty rows even at exact coords");

        // Valid row within 0.002 deg (closer) vs another valid row within 0.002 deg (farther)
        Require(locRepo.Insert({0, 22.6094, 114.3244, "广东 深圳 龙岗区", "", "", 0}),
            "insert farther valid cache row");
        Require(locRepo.Insert({0, 22.6085, 114.3235, "广东 深圳 盐田区", "", "", 0}),
            "insert closer valid cache row");

        const auto hit = locRepo.Lookup(22.6077, 114.3227);
        Require(hit.has_value() && hit->city == "广东 深圳 盐田区",
            "Lookup skips legacy coordinate row and picks closest valid hit < 0.002 deg");

        // > 0.0025 deg away from both valid rows (~280m+ miss)
        Require(!locRepo.Lookup(22.6120, 114.3235).has_value(),
            "Lookup misses > 0.0025 deg away");

        Require(locRepo.Insert({0, 35.6762, 139.6503, "Tokyo", "Japan", "", 0}),
            "insert Tokyo overseas cache row");
        const auto overseas = locRepo.Lookup(35.6765, 139.6505);
        Require(overseas.has_value() && overseas->displayName() == "Tokyo, Japan",
            "Lookup hits overseas cached row within 0.002 deg");
    }

    dbMgr.Close();
}

void TestImageRepositoryBackfillAndFts() {
    auto& dbMgr = mimage::data::Database::Instance();
    dbMgr.Close();

    TempDirGuard tmp(L"mimage-backfill-");
    const auto dbPath = tmp.dir / L"backfill.db";
    Require(dbMgr.Initialize(dbPath.wstring()), "init backfill db");

    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> writer(
        dbMgr.OpenWriteConnection(), &sqlite3_close);
    Require(writer != nullptr, "open write handle for backfill");

    InsertTestImage(writer.get(), 1, "p1.jpg", 22.6077, 114.3227, std::nullopt);
    InsertTestImage(writer.get(), 2, "p2.jpg", 22.6078, 114.3228, std::string(""));
    InsertTestImage(writer.get(), 3, "p3.jpg", 22.6079, 114.3229, std::string("22.6079,114.3229"));
    InsertTestImage(writer.get(), 4, "p4.jpg", -33.8688, 151.2093, std::string("-33.8688, 151.2093"));
    InsertTestImage(writer.get(), 5, "p5.jpg", 0.0, 0.0, std::string(""));
    InsertTestImage(writer.get(), 6, "p6.jpg", 1e-7, -1e-7, std::nullopt);
    InsertTestImage(writer.get(), 7, "p7.jpg", 91.0, 114.0, std::string(""));
    InsertTestImage(writer.get(), 8, "p8.jpg", 22.0, 181.0, std::string(""));
    InsertTestImage(writer.get(), 9, "p9.jpg", 35.6762, 139.6503, std::string("Tokyo, Japan"));
    InsertTestImage(writer.get(), 10, "p10.jpg", 22.4820, 114.5520, std::string("广东 深圳 龙岗区"));
    InsertTestImage(writer.get(), 11, "p11.jpg", 22.4820, 114.5520, std::string("2026"));
    // Passes SQL GLOB '*[^0-9., +-]*' check, rejected by strict C++ IsCoordinateString:
    InsertTestImage(writer.get(), 12, "p12.jpg", 22.5, 114.5, std::string("1.2.3, 4.5"));
    InsertTestImage(writer.get(), 13, "p13.jpg", 22.5, 114.5, std::string("1.2.3, 4.5, 6.7"));
    InsertTestImage(writer.get(), 14, "p14.jpg", 22.5, 114.5, std::string("12., 34."));
    InsertTestImage(writer.get(), 15, "p15.jpg", 22.5, 114.5, std::string("22.5000,114.5000"));
    // Null GPS coords
    InsertTestImage(writer.get(), 16, "p16.jpg", std::nullopt, std::nullopt, std::nullopt);

    for (int64_t id = 101; id <= 155; ++id) {
        InsertTestImage(writer.get(), id, "batch_" + std::to_string(id) + ".jpg",
            22.4820, 114.5520, std::string("22.4820,114.5520"));
    }

    mimage::data::ImageRepository repo(writer.get());
    const auto p0 = repo.GetPendingGeocodeRows(0, 0);
    Require(p0.size() == 1 && p0[0].id == 1, "limit clamps >= 1 and returns id 1");

    const auto page1 = repo.GetPendingGeocodeRows(0, 2);
    Require(page1.size() == 2 && page1[0].id == 1 && page1[1].id == 2 &&
        page1[0].existingLocationName.empty() && page1[1].existingLocationName.empty(),
        "page 1 returns ids 1, 2");

    const auto page2 = repo.GetPendingGeocodeRows(page1.back().id, 2);
    Require(page2.size() == 2 && page2[0].id == 3 && page2[1].id == 4 &&
        page2[0].existingLocationName == "22.6079,114.3229" &&
        page2[1].existingLocationName == "-33.8688, 151.2093",
        "page 2 returns coordinate rows 3, 4");

    const auto page3 = repo.GetPendingGeocodeRows(page2.back().id, 2);
    Require(page3.size() == 2 && page3[0].id == 15 && page3[1].id == 101,
        "page 3 skips (0,0), invalid coords, resolved names, '2026', and C++-filtered rows without stalling");

    const auto batchRows = repo.GetPendingGeocodeRows(100, 500);
    Require(batchRows.size() == 55 && batchRows.front().id == 101 && batchRows.back().id == 155,
        "keyset returns 55 batch rows");

    std::vector<std::pair<int64_t, std::string>> updates;
    updates.reserve(batchRows.size());
    for (const auto& r : batchRows) {
        updates.emplace_back(r.id, "广东 深圳 龙岗区");
    }
    Require(repo.UpdateLocationsBatch({}) == 0, "empty UpdateLocationsBatch returns 0");
    const int updatedCount = repo.UpdateLocationsBatch(updates);
    Require(updatedCount == 55, "UpdateLocationsBatch updates all 55 rows atomically");

    const int ftsCount = ScalarInt(writer.get(),
        "SELECT COUNT(*) FROM images_fts WHERE images_fts MATCH '\"龙岗区\"'");
    Require(ftsCount == 56, "FTS5 images_au trigger indexed all updated locations");

    Require(repo.GetPendingGeocodeRows(100, 500).empty(),
        "updated rows are no longer pending");

    // Simulate trigger abort mid-batch to verify atomic rollback leaves all rows unchanged
    ExecSql(writer.get(),
        "CREATE TEMP TRIGGER fail_loc_id_102 BEFORE UPDATE ON images WHEN NEW.id = 102 "
        "BEGIN SELECT RAISE(ABORT, 'simulated trigger failure'); END;");
    Require(repo.UpdateLocationsBatch({{101, "ShouldRollback101"}, {102, "ShouldRollback102"}}) == 0,
        "mid-batch trigger abort rolls back UpdateLocationsBatch");
    ExecSql(writer.get(), "DROP TRIGGER temp.fail_loc_id_102;");
    const auto row101AfterRollback = repo.GetById(101);
    Require(row101AfterRollback.has_value() && row101AfterRollback->locationName == "广东 深圳 龙岗区",
        "rollback preserved id 101 prior location_name");

    // Read-only connection UpdateLocationsBatch fails cleanly and returns 0
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> reader(
        dbMgr.OpenReadConnection(), &sqlite3_close);
    Require(reader != nullptr, "OpenReadConnection valid");
    mimage::data::ImageRepository roRepo(reader.get());
    Require(roRepo.UpdateLocationsBatch({{1, "ShouldFail"}}) == 0,
        "UpdateLocationsBatch on read-only connection rolls back and returns 0");
    const auto row1 = repo.GetById(1);
    Require(row1.has_value() && row1->locationName.empty(),
        "failed UpdateLocationsBatch left row 1 untouched");

    reader.reset();
    writer.reset();
    dbMgr.Close();
}

void TestLocationSuggestionsAndMapFilters() {
    auto& dbMgr = mimage::data::Database::Instance();
    dbMgr.Close();

    TempDirGuard tmp(L"mimage-mapfilter-");
    const auto dbPath = tmp.dir / L"mapfilter.db";
    Require(dbMgr.Initialize(dbPath.wstring()), "init mapfilter db");

    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> writer(
        dbMgr.OpenWriteConnection(), &sqlite3_close);
    Require(writer != nullptr, "open write handle for mapfilter");

    // Shenzhen Longgang (2)
    InsertTestImage(writer.get(), 1, "lg1.jpg", 22.4820, 114.5520, std::string("广东 深圳 龙岗区"));
    InsertTestImage(writer.get(), 2, "lg2.jpg", 22.6077, 114.3227, std::string("广东 深圳 龙岗区"));
    // Shenzhen Nanshan (3)
    InsertTestImage(writer.get(), 3, "ns1.jpg", 22.5333, 113.9304, std::string("广东 深圳 南山区"));
    InsertTestImage(writer.get(), 4, "ns2.jpg", 22.5400, 113.9400, std::string("广东 深圳 南山区"));
    InsertTestImage(writer.get(), 5, "ns3.jpg", 22.5500, 113.9500, std::string("广东 深圳 南山区"));
    // Hunan Chenzhou (1)
    InsertTestImage(writer.get(), 6, "cz1.jpg", 25.7706, 113.0149, std::string("湖南 郴州 北湖区"));
    // Tokyo (4)
    InsertTestImage(writer.get(), 7, "tk1.jpg", 35.6762, 139.6503, std::string("Tokyo, Japan"));
    InsertTestImage(writer.get(), 8, "tk2.jpg", 35.6800, 139.6600, std::string("Tokyo, Japan"));
    InsertTestImage(writer.get(), 9, "tk3.jpg", 35.6900, 139.6700, std::string("Tokyo, Japan"));
    InsertTestImage(writer.get(), 10, "tk4.jpg", 35.7000, 139.6800, std::string("Tokyo, Japan"));
    // Legacy coordinate row (valid GPS, excluded from suggestions, included in unfiltered map)
    InsertTestImage(writer.get(), 11, "coord.jpg", 23.1291, 113.2644, std::string("23.1291,113.2644"));
    // Empty & Unknown valid GPS rows (excluded from suggestions, included in unfiltered map)
    InsertTestImage(writer.get(), 12, "empty.jpg", 23.1300, 113.2700, std::string(""));
    InsertTestImage(writer.get(), 13, "unk.jpg", 23.1310, 113.2710, std::string("Unknown"));
    // Zero GPS & invalid GPS rows (excluded from BOTH suggestions and map)
    InsertTestImage(writer.get(), 14, "zero.jpg", 0.0, 0.0, std::string("广东 深圳 龙岗区"));
    InsertTestImage(writer.get(), 15, "badlat.jpg", 95.0, 114.0, std::string("广东 深圳 龙岗区"));

    mimage::data::ImageRepository repo(writer.get());

    const auto suggestions = repo.GetLocationFilterSuggestions();
    Require(suggestions.size() == 8, "GetLocationFilterSuggestions excludes legacy coords, Unknown, empty, and (0,0)");
    auto findSuggestion = [&](const std::string& key) -> std::optional<mimage::data::CitySuggestionItem> {
        for (const auto& s : suggestions) {
            if (s.filterValue == key) return s;
        }
        return std::nullopt;
    };
    const auto gd = findSuggestion("广东");
    const auto sz = findSuggestion("广东 深圳");
    const auto tk = findSuggestion("Tokyo, Japan");
    const auto ns = findSuggestion("广东 深圳 南山区");
    const auto lg = findSuggestion("广东 深圳 龙岗区");
    const auto hn = findSuggestion("湖南 郴州 北湖区");
    Require(gd && gd->count == 5 && gd->label == "广东", "广东 suggestion count == 5");
    Require(sz && sz->count == 5 && sz->label == "广东 深圳", "广东 深圳 suggestion count == 5");
    Require(tk && tk->count == 4 && tk->label == "Tokyo, Japan", "Tokyo, Japan suggestion count == 4");
    Require(ns && ns->count == 3, "广东 深圳 南山区 suggestion count == 3");
    Require(lg && lg->count == 2, "广东 深圳 龙岗区 suggestion count == 2");
    Require(hn && hn->count == 1, "湖南 郴州 北湖区 suggestion count == 1");
    Require(!findSuggestion("23.1291,113.2644").has_value(), "legacy coordinate excluded from suggestions");
    Require(!findSuggestion("Unknown").has_value(), "Unknown excluded from suggestions");

    // Verify sort order: count DESC, filterValue ASC
    Require(suggestions[0].filterValue == "广东" && suggestions[1].filterValue == "广东 深圳" &&
        suggestions[2].filterValue == "Tokyo, Japan" &&
        suggestions[3].filterValue == "广东 深圳 南山区" &&
        suggestions[4].filterValue == "广东 深圳 龙岗区" &&
        suggestions[5].filterValue == "湖南" &&
        suggestions[6].filterValue == "湖南 郴州" &&
        suggestions[7].filterValue == "湖南 郴州 北湖区",
        "GetLocationFilterSuggestions sorted by count DESC, filterValue ASC");

    const auto world = mimage::map::NormalizeViewport(-90.0, 90.0, -180.0, 180.0, 0.0, 0.0);
    Require(world.has_value(), "world viewport valid");

    const auto allOv = repo.GetMapOverview();
    Require(allOv.has_value() && static_cast<int>((*allOv)[4]) == 13,
        "unfiltered GetMapOverview counts all 13 valid non-zero GPS rows");
    Require(repo.GetMapImages(*world, 100).size() == 13,
        "unfiltered GetMapImages returns all 13 valid non-zero GPS rows");

    const auto szOv = repo.GetMapOverview("深圳市");
    Require(szOv.has_value() && static_cast<int>((*szOv)[4]) == 5,
        "GetMapOverview('深圳市') matches 5 Shenzhen rows");
    const auto szImgs = repo.GetMapImages(*world, 100, "深圳");
    Require(szImgs.size() == 5, "GetMapImages(world, 100, '深圳') returns 5 rows");

    const auto gdszOv = repo.GetMapOverview("广东 深圳");
    Require(gdszOv.has_value() && static_cast<int>((*gdszOv)[4]) == 5,
        "GetMapOverview('广东 深圳') matches 5 rows");
    Require(repo.GetMapImages(*world, 100, "广东 深圳").size() == 5,
        "GetMapImages(world, 100, '广东 深圳') returns 5 rows");

    const auto hnOv = repo.GetMapOverview("湖南省");
    Require(hnOv.has_value() && static_cast<int>((*hnOv)[4]) == 1,
        "GetMapOverview('湖南省') matches 1 Hunan row");
    const auto hnImgs = repo.GetMapImages(*world, 100, "湖南省");
    Require(hnImgs.size() == 1 && hnImgs[0].locationName == "湖南 郴州 北湖区",
        "GetMapImages(world, 100, '湖南省') returns Chenzhou row");

    // Bounded viewport + locationFilter check
    const auto szBox = mimage::map::NormalizeViewport(22.4, 22.7, 113.8, 114.7, 22.55, 114.2);
    Require(szBox.has_value(), "Shenzhen viewport valid");
    Require(repo.GetMapImages(*szBox, 100, "深圳市").size() == 5,
        "bounded viewport GetMapImages('深圳市') returns 5 rows");
    Require(repo.GetMapImages(*szBox, 100, "湖南省").empty(),
        "bounded Shenzhen viewport GetMapImages('湖南省') is empty");

    // "东京" / "Tokyo" & "伦敦" / "London" overseas Chinese alias expansion
    const auto tkOv = repo.GetMapOverview("Tokyo");
    Require(tkOv.has_value() && static_cast<int>((*tkOv)[4]) == 4,
        "GetMapOverview('Tokyo') matches 4 Tokyo rows");
    Require(repo.GetMapImages(*world, 100, "Tokyo").size() == 4,
        "GetMapImages(world, 100, 'Tokyo') returns 4 Tokyo rows");
    const auto tkZhOv = repo.GetMapOverview("东京");
    Require(tkZhOv.has_value() && static_cast<int>((*tkZhOv)[4]) == 4,
        "GetMapOverview('东京') matches 4 Tokyo rows via alias");
    Require(repo.GetMapImages(*world, 100, "东京").size() == 4,
        "GetMapImages(world, 100, '东京') returns 4 Tokyo rows via alias");
    Require(repo.Search("东京", 100).size() == 4,
        "ImageRepository::Search('东京') returns 4 Tokyo rows via alias");
    Require(repo.GetMatchingIdsForSearch("东京", 100).size() == 4,
        "ImageRepository::GetMatchingIdsForSearch('东京') returns 4 Tokyo rows via alias");

    // Exact-token alias prioritization: "伦敦" should match "London, United Kingdom", not "Allentown"
    InsertTestImage(writer.get(), 16, "ldn.jpg", 51.5074, -0.1278, std::string("London, United Kingdom"));
    InsertTestImage(writer.get(), 17, "aln.jpg", 40.6084, -75.4902, std::string("Allentown, United States"));
    const auto ldnImgs = repo.GetMapImages(*world, 100, "伦敦");
    Require(ldnImgs.size() == 1 && ldnImgs[0].locationName == "London, United Kingdom",
        "GetMapImages('伦敦') resolves exact-token alias to London only");
    const auto antimeridian = mimage::map::NormalizeViewport(50.0, 52.0, 170.0, -0.05, 51.5, -179.0);
    Require(antimeridian.has_value() && antimeridian->west > antimeridian->east,
        "antimeridian viewport wraps west > east");
    Require(repo.GetMapImages(*antimeridian, 100, "伦敦").size() == 1,
        "antimeridian viewport + locationFilter('伦敦') matches London");

    // Whitespace filter keeps unfiltered totals (15 total valid rows now), "location:" returns 0
    const auto wsOv = repo.GetMapOverview("   ");
    Require(wsOv.has_value() && static_cast<int>((*wsOv)[4]) == 15,
        "whitespace locationFilter stays unfiltered");
    Require(!repo.GetMapOverview("location:").has_value(),
        "GetMapOverview('location:') returns nullopt");
    Require(repo.GetMapImages(*world, 100, "location:").empty(),
        "GetMapImages('location:') returns empty");

    // Zero matches
    Require(!repo.GetMapOverview("不存在的城市").has_value(),
        "GetMapOverview zero matches returns nullopt");
    Require(repo.GetMapImages(*world, 100, "不存在的城市").empty(),
        "GetMapImages zero matches returns empty");

    writer.reset();
    dbMgr.Close();
}

void TestTask5BackfillAndScanResolve() {
    auto& geocoder = OfflineGeocoder::Instance();
    geocoder.Close();
    Require(geocoder.IsAvailable(), "geocoder available for Task 5 tests");

    // 1. Exposed ImageRepository::ResolveOverseasLocationAliases + search::Suggestions
    const auto tokyoAliases = mimage::data::ImageRepository::ResolveOverseasLocationAliases("东京");
    Require(!tokyoAliases.empty() &&
        std::find(tokyoAliases.begin(), tokyoAliases.end(), "Tokyo") != tokyoAliases.end(),
        "ResolveOverseasLocationAliases('东京') includes Tokyo");
    Require(mimage::data::ImageRepository::ResolveOverseasLocationAliases("东").empty(),
        "ResolveOverseasLocationAliases enforces >= 2 code points");
    Require(mimage::data::ImageRepository::ResolveOverseasLocationAliases("Tokyo").empty(),
        "ResolveOverseasLocationAliases skips ASCII queries");

    auto& dbMgr = mimage::data::Database::Instance();
    dbMgr.Close();

    // 2. Suggestions integration + LocationRepository::InsertBatch + ResolveAndCacheCoordinateLocation
    {
        TempDirGuard tmp(L"mimage-task5-resolve-");
        const auto dbPath = tmp.dir / L"task5_resolve.db";
        Require(dbMgr.Initialize(dbPath.wstring()), "init task5 resolve db");

        std::unique_ptr<sqlite3, decltype(&sqlite3_close)> writer(
            dbMgr.OpenWriteConnection(), &sqlite3_close);
        Require(writer != nullptr, "open write handle for task5 resolve");

        InsertTestImage(writer.get(), 1, "tk.jpg", 35.6762, 139.6503, std::string("Tokyo, Japan"));
        InsertTestImage(writer.get(), 2, "sz.jpg", 22.4820, 114.5520, std::string("广东 深圳 龙岗区"));

        const auto suggestionsNoAlias = mimage::data::search::Suggestions(writer.get(), "东京");
        Require(suggestionsNoAlias.empty(), "Suggestions without alias resolver does not match Tokyo, Japan");

        const auto suggestionsWithAlias = mimage::data::search::Suggestions(
            writer.get(),
            "东京",
            mimage::data::ImageRepository::ResolveOverseasLocationAliases);
        Require(suggestionsWithAlias.size() == 1 &&
            suggestionsWithAlias[0].label == "Location: Tokyo, Japan" &&
            suggestionsWithAlias[0].query == "location:\"Tokyo, Japan\"",
            "Suggestions with ResolveOverseasLocationAliases suggests Location: Tokyo, Japan");

        mimage::data::LocationRepository locRepo(writer.get());
        Require(locRepo.InsertBatch({}) == 0, "InsertBatch empty returns 0");

        const std::vector<mimage::models::LocationItem> batchItems = {
            {0, 22.7850, 114.7290, "广东 惠州 惠东县", "", "", 0},
            {0, 51.5074, -0.1278, "London", "United Kingdom", "", 0},
        };
        Require(locRepo.InsertBatch(batchItems) == 2, "InsertBatch inserts 2 items atomically");
        Require(ScalarInt(writer.get(), "SELECT COUNT(*) FROM locations") == 2,
            "locations table contains 2 inserted rows");
        Require(!ScalarText(writer.get(), "SELECT geohash FROM locations WHERE city='London'").empty(),
            "InsertBatch computes geohash when empty");

        std::unique_ptr<sqlite3, decltype(&sqlite3_close)> reader(
            dbMgr.OpenReadConnection(), &sqlite3_close);
        Require(reader != nullptr, "open read handle for InsertBatch failure test");
        mimage::data::LocationRepository roLocRepo(reader.get());
        Require(roLocRepo.InsertBatch(batchItems) == 0,
            "InsertBatch on read-only connection rolls back and returns 0");
        reader.reset();

        // Poison coordinate entry at Dameisha; must be ignored by ResolveAndCacheCoordinateLocation
        Require(locRepo.Insert({0, 22.6077, 114.3227, "22.6077,114.3227", "", "", 0}),
            "insert poison coordinate cache row");

        // Guard checks
        std::vector<mimage::models::LocationItem> pending;
        Require(!mimage::data::ResolveAndCacheCoordinateLocation(0.0, 0.0, locRepo, geocoder, &pending).has_value(),
            "ResolveAndCache rejects (0,0)");
        Require(!mimage::data::ResolveAndCacheCoordinateLocation(1e-7, -1e-7, locRepo, geocoder, &pending).has_value(),
            "ResolveAndCache rejects near-zero");
        Require(!mimage::data::ResolveAndCacheCoordinateLocation(91.0, 0.0, locRepo, geocoder, &pending).has_value(),
            "ResolveAndCache rejects out-of-range lat");
        Require(!mimage::data::ResolveAndCacheCoordinateLocation(22.5, 181.0, locRepo, geocoder, &pending).has_value(),
            "ResolveAndCache rejects out-of-range lon");
        Require(!mimage::data::ResolveAndCacheCoordinateLocation(
            std::numeric_limits<double>::quiet_NaN(), 114.0, locRepo, geocoder, &pending).has_value(),
            "ResolveAndCache rejects NaN");
        Require(!mimage::data::ResolveAndCacheCoordinateLocation(
            22.5, std::numeric_limits<double>::infinity(), locRepo, geocoder, &pending).has_value(),
            "ResolveAndCache rejects Inf");
        Require(!mimage::data::ResolveAndCacheCoordinateLocation(0.0, -160.0, locRepo, geocoder, &pending).has_value(),
            "ResolveAndCache returns nullopt for open ocean");
        Require(pending.empty(), "rejected/open-ocean coordinates append nothing to pendingCacheInserts");

        // Direct cache insert mode (pendingCacheInserts == nullptr, ScanManager mode)
        const auto dameisha = mimage::data::ResolveAndCacheCoordinateLocation(
            22.6077, 114.3227, locRepo, geocoder, nullptr);
        Require(dameisha.has_value() && *dameisha == "广东 深圳 盐田区",
            "ResolveAndCache resolves Dameisha despite poison row");
        const auto cachedDameisha = locRepo.Lookup(22.6077, 114.3227);
        Require(cachedDameisha.has_value() && cachedDameisha->displayName() == "广东 深圳 盐田区",
            "ResolveAndCache cached Dameisha into locations");

        // Deferred batch insert mode (pendingCacheInserts != nullptr, Backfill mode)
        const auto tokyo = mimage::data::ResolveAndCacheCoordinateLocation(
            35.6762, 139.6503, locRepo, geocoder, &pending);
        Require(tokyo.has_value() && *tokyo == "Tokyo, Japan",
            "ResolveAndCache resolves Tokyo in deferred mode");
        Require(pending.size() == 1 &&
            pending[0].city == "Tokyo" &&
            pending[0].country == "Japan" &&
            pending[0].geohash.empty(),
            "deferred ResolveAndCache pushes Tokyo LocationItem to pendingCacheInserts");
        Require(!locRepo.Lookup(35.6762, 139.6503).has_value(),
            "deferred mode does not insert Tokyo into DB before InsertBatch");

        // Cache hit mode: London was inserted earlier via InsertBatch; must not queue duplicate insert
        const auto london = mimage::data::ResolveAndCacheCoordinateLocation(
            51.5074, -0.1278, locRepo, geocoder, &pending);
        Require(london.has_value() && *london == "London, United Kingdom",
            "ResolveAndCache returns cached London");
        Require(pending.size() == 1, "cache hit does not append duplicate item to pendingCacheInserts");

        writer.reset();
        dbMgr.Close();
    }

    // 3. Synthetic DB BackfillPendingLocations fixture (legacy coords, empty/whitespace, (0,0), out-of-range,
    //    already-resolved, cluster dedup, open-ocean cursor advancement)
    {
        TempDirGuard tmp(L"mimage-task5-backfill-");
        const auto dbPath = tmp.dir / L"task5_backfill.db";
        Require(dbMgr.Initialize(dbPath.wstring()), "init task5 backfill db");

        std::unique_ptr<sqlite3, decltype(&sqlite3_close)> writer(
            dbMgr.OpenWriteConnection(), &sqlite3_close);
        Require(writer != nullptr, "open write handle for task5 backfill");

        InsertTestImage(writer.get(), 1, "b1.jpg", 22.6077, 114.3227, std::string("22.6077,114.3227"));
        InsertTestImage(writer.get(), 2, "b2.jpg", 35.6762, 139.6503, std::string("35.6762, 139.6503"));
        InsertTestImage(writer.get(), 3, "b3.jpg", 22.4820, 114.5520, std::string(""));
        InsertTestImage(writer.get(), 4, "b4.jpg", 39.9073, 116.3913, std::string(" \t\r\n "));
        InsertTestImage(writer.get(), 5, "b5.jpg", 0.0, -160.0, std::string(""));
        InsertTestImage(writer.get(), 6, "b6.jpg", 22.48201, 114.55201, std::nullopt);
        InsertTestImage(writer.get(), 7, "b7.jpg", 22.48202, 114.55202, std::string("22.4820,114.5520"));
        InsertTestImage(writer.get(), 8, "b8.jpg", 0.0, 0.0, std::string("22.6077,114.3227"));
        InsertTestImage(writer.get(), 9, "b9.jpg", 1e-7, -1e-7, std::string("22.6077,114.3227"));
        InsertTestImage(writer.get(), 10, "b10.jpg", 91.0, 114.0, std::string("22.6077,114.3227"));
        InsertTestImage(writer.get(), 11, "b11.jpg", 22.6077, 181.0, std::string("22.6077,114.3227"));
        InsertTestImage(writer.get(), 12, "b12.jpg", 22.6077, 114.3227, std::string("Tokyo, Japan"));
        InsertTestImage(writer.get(), 13, "b13.jpg", 35.6762, 139.6503, std::string("广东 深圳 龙岗区"));
        InsertTestImage(writer.get(), 14, "b14.jpg", 0.0, -160.0, std::nullopt);

        std::atomic<bool> stopping{false};
        const auto summary = mimage::data::BackfillPendingLocations(writer.get(), geocoder, stopping, 2);
        Require(summary.scanned == 8, "Backfill scanned all 8 pending valid-GPS rows");
        Require(summary.updated == 6, "Backfill updated 6 resolvable rows");
        Require((summary.updatedIds == std::vector<int64_t>{1, 2, 3, 4, 6, 7}),
            "Backfill updatedIds matches exact resolved IDs");

        mimage::data::ImageRepository repo(writer.get());
        auto locOf = [&](int64_t id) {
            const auto item = repo.GetById(id);
            Require(item.has_value(), "row exists: " + std::to_string(id));
            return item->locationName;
        };
        Require(locOf(1) == "广东 深圳 盐田区", "id 1 backfilled to Dameisha");
        Require(locOf(2) == "Tokyo, Japan", "id 2 backfilled to Tokyo, Japan");
        Require(locOf(3) == "广东 深圳 龙岗区", "id 3 backfilled to Longgang");
        Require(locOf(4) == "北京 东城区", "id 4 whitespace backfilled to Beijing Dongcheng");
        Require(locOf(5).empty(), "id 5 open ocean stayed empty and cursor advanced");
        Require(locOf(6) == "广东 深圳 龙岗区", "id 6 cluster row backfilled");
        Require(locOf(7) == "广东 深圳 龙岗区", "id 7 cluster row backfilled");
        Require(locOf(8) == "22.6077,114.3227", "id 8 (0,0) untouched");
        Require(locOf(9) == "22.6077,114.3227", "id 9 near-zero untouched");
        Require(locOf(10) == "22.6077,114.3227", "id 10 lat > 90 untouched");
        Require(locOf(11) == "22.6077,114.3227", "id 11 lon > 180 untouched");
        Require(locOf(12) == "Tokyo, Japan", "id 12 already-resolved Tokyo untouched");
        Require(locOf(13) == "广东 深圳 龙岗区", "id 13 already-resolved Longgang untouched");
        Require(locOf(14).empty(), "id 14 trailing open ocean stayed empty");

        // Cluster dedup: ids 3, 6, 7 share 1e-4 bucket so only 1 Longgang location cache entry should be inserted
        Require(ScalarInt(writer.get(), "SELECT COUNT(*) FROM locations WHERE city='广东 深圳 龙岗区'") == 1,
            "1e-4 quantized cluster inserts only 1 cache row for 3 clustered photos");
        mimage::data::LocationRepository locRepo(writer.get());
        const auto tkCache = locRepo.Lookup(35.6762, 139.6503);
        Require(tkCache.has_value() && tkCache->displayName() == "Tokyo, Japan",
            "backfill populated locations cache for Tokyo");

        // Verify FTS5 trigger updated for newly backfilled rows
        Require(ScalarInt(writer.get(), "SELECT COUNT(*) FROM images_fts WHERE images_fts MATCH '\"东城区\"'") == 1,
            "FTS5 indexed backfilled Beijing row");

        // Second pass over open-ocean-only pending rows must advance cursor and exit cleanly with 0 updates
        const auto secondPass = mimage::data::BackfillPendingLocations(writer.get(), geocoder, stopping, 2);
        Require(secondPass.scanned == 2 && secondPass.updated == 0 && secondPass.updatedIds.empty(),
            "second backfill pass scans open ocean rows cleanly with 0 updates");

        // Null DB / unavailable geocoder guards
        Require(mimage::data::BackfillPendingLocations(nullptr, geocoder, stopping, 2).updated == 0,
            "null writeDb returns empty summary");
        geocoder.Close();
        Require(!geocoder.Initialize(L"Z:\\nonexistent\\geocoder.db"), "force geocoder unavailable");
        Require(mimage::data::BackfillPendingLocations(writer.get(), geocoder, stopping, 2).scanned == 0,
            "unavailable geocoder returns empty summary");
        geocoder.Close();
        Require(geocoder.IsAvailable(), "re-enable geocoder after unavailable check");

        writer.reset();
        dbMgr.Close();
    }

    // 4. Stopping before run and mid-run between batches
    {
        TempDirGuard tmp(L"mimage-task5-stop-");
        const auto dbPath = tmp.dir / L"task5_stop.db";
        Require(dbMgr.Initialize(dbPath.wstring()), "init task5 stop db");

        std::unique_ptr<sqlite3, decltype(&sqlite3_close)> writer(
            dbMgr.OpenWriteConnection(), &sqlite3_close);
        Require(writer != nullptr, "open write handle for task5 stop");

        for (int64_t id = 1; id <= 5; ++id) {
            InsertTestImage(writer.get(), id, "s" + std::to_string(id) + ".jpg",
                22.6077, 114.3227, std::string("22.6077,114.3227"));
        }

        std::atomic<bool> stopping{true};
        const auto stoppedBefore = mimage::data::BackfillPendingLocations(writer.get(), geocoder, stopping, 2);
        Require(stoppedBefore.scanned == 0 && stoppedBefore.updated == 0 && stoppedBefore.updatedIds.empty(),
            "stopping == true stops before first batch without touching rows");

        mimage::data::ImageRepository repo(writer.get());
        Require(repo.GetById(1)->locationName == "22.6077,114.3227",
            "row 1 untouched when stopping == true initially");

        // Flip stopping to true via SQLite update hook on images during batch 1 commit/update
        // so batch 1 (ids 1, 2) finishes and loop stops cleanly before batch 2 (ids 3..5).
        stopping.store(false);
        sqlite3_update_hook(
            writer.get(),
            [](void* ctx, int /*op*/, char const* /*db*/, char const* table, sqlite3_int64 /*rowid*/) {
                if (table && std::strcmp(table, "images") == 0) {
                    static_cast<std::atomic<bool>*>(ctx)->store(true, std::memory_order_release);
                }
            },
            &stopping);

        const auto stoppedMid = mimage::data::BackfillPendingLocations(writer.get(), geocoder, stopping, 2);
        sqlite3_update_hook(writer.get(), nullptr, nullptr);

        Require(stoppedMid.scanned == 2 && stoppedMid.updated == 2 &&
            (stoppedMid.updatedIds == std::vector<int64_t>{1, 2}),
            "mid-run stopping completes batch 1 and stops before batch 2");
        Require(repo.GetById(1)->locationName == "广东 深圳 盐田区" &&
            repo.GetById(2)->locationName == "广东 深圳 盐田区",
            "batch 1 rows updated");
        Require(repo.GetById(3)->locationName == "22.6077,114.3227" &&
            repo.GetById(4)->locationName == "22.6077,114.3227" &&
            repo.GetById(5)->locationName == "22.6077,114.3227",
            "remaining batch rows untouched after mid-run stop");

        writer.reset();
        dbMgr.Close();
    }

    // 5. Task 5 review hardening: trim before alias length check, ResolveOrFormatLocation,
    //    negative-coord intra-batch <0.002 deg cache dedup, batch failure accounting,
    //    busy_timeout=5000 concurrent writes, and GeocodeBackfillCoordinator stop races.
    {
        Require(mimage::data::ImageRepository::ResolveOverseasLocationAliases(" 东 ").empty(),
            "padded single CJK code point rejected after trimming");

        mimage::data::LocationRepository nullRepo(nullptr);
        Require(!nullRepo.Insert({0, 22.6077, 114.3227, "深圳", "", "", 0}),
            "LocationRepository::Insert(nullptr) returns false safely");

        Require(mimage::data::ResolveOrFormatLocation(0.0, 0.0, nullptr, geocoder).empty(),
            "ResolveOrFormatLocation rejects (0,0)");
        Require(mimage::data::ResolveOrFormatLocation(1e-7, -1e-7, nullptr, geocoder).empty(),
            "ResolveOrFormatLocation rejects near-zero");
        Require(mimage::data::ResolveOrFormatLocation(
            std::numeric_limits<double>::quiet_NaN(), 114.0, nullptr, geocoder).empty(),
            "ResolveOrFormatLocation rejects NaN");
        Require(mimage::data::ResolveOrFormatLocation(35.6762, 139.6503, nullptr, geocoder) == "Tokyo, Japan",
            "ResolveOrFormatLocation resolves without repo");
        Require(mimage::data::ResolveOrFormatLocation(-15.1234, -140.5678, nullptr, geocoder) == "-15.1234,-140.5678",
            "ResolveOrFormatLocation falls back to %.4f,%.4f on open ocean");

        TempDirGuard tmp(L"mimage-task5-hardening-");
        const auto dbPath = tmp.dir / L"task5_hardening.db";
        Require(dbMgr.Initialize(dbPath.wstring()), "init task5 hardening db");
        Require(ScalarInt(dbMgr.GetHandle(), "PRAGMA busy_timeout;") == 5000,
            "Database::Initialize configures 5000ms busy_timeout on primary m_db");

        std::unique_ptr<sqlite3, decltype(&sqlite3_close)> writer(
            dbMgr.OpenWriteConnection(), &sqlite3_close);
        Require(writer != nullptr, "open write handle for task5 hardening");

        // Negative-coord cluster: -33.8688 and -33.86884 share 1e-4 cell; -33.8692 is adjacent <0.002 deg
        InsertTestImage(writer.get(), 1, "syd1.jpg", -33.8688, 151.2093, std::string("-33.8688,151.2093"));
        InsertTestImage(writer.get(), 2, "syd2.jpg", -33.86884, 151.20934, std::string("-33.8688,151.2093"));
        InsertTestImage(writer.get(), 3, "syd3.jpg", -33.8692, 151.2097, std::string("-33.8692,151.2097"));

        std::atomic<bool> stopping{false};
        const auto negSummary = mimage::data::BackfillPendingLocations(writer.get(), geocoder, stopping, 10);
        Require(negSummary.scanned == 3 && negSummary.updated == 3 &&
            negSummary.failedUpdates == 0 && negSummary.cacheFailedBatches == 0 &&
            (negSummary.updatedIds == std::vector<int64_t>{1, 2, 3}),
            "negative-coord cluster backfills all 3 rows cleanly");
        Require(ScalarInt(writer.get(), "SELECT COUNT(*) FROM locations WHERE city='Sydney' AND country='Australia'") == 1,
            "intra-batch <0.002 deg dedup inserts only 1 cache row for adjacent 1e-4 negative buckets");

        mimage::data::LocationRepository writerLocRepo(writer.get());
        Require(mimage::data::ResolveOrFormatLocation(35.6762, 139.6503, &writerLocRepo, geocoder) == "Tokyo, Japan",
            "ResolveOrFormatLocation resolves and caches via LocationRepository");
        geocoder.Close();
        Require(!geocoder.Initialize(L"Z:\\nonexistent\\geocoder.db"), "force geocoder unavailable for fallback check");
        Require(mimage::data::ResolveOrFormatLocation(22.6077, 114.3227, &writerLocRepo, geocoder) == "22.6077,114.3227",
            "ResolveOrFormatLocation falls back to %.4f,%.4f when geocoder unavailable and cache misses");
        geocoder.Close();
        Require(geocoder.IsAvailable(), "restore real geocoder db");

        // Trigger-induced UpdateLocationsBatch failure inside BackfillPendingLocations records failedUpdates
        InsertTestImage(writer.get(), 4, "fail1.jpg", 22.6077, 114.3227, std::string("22.6077,114.3227"));
        ExecSql(writer.get(),
            "CREATE TEMP TRIGGER fail_backfill_4 BEFORE UPDATE ON images WHEN NEW.id = 4 "
            "BEGIN SELECT RAISE(ABORT, 'simulated backfill failure'); END;");
        const auto failSummary = mimage::data::BackfillPendingLocations(writer.get(), geocoder, stopping, 10);
        ExecSql(writer.get(), "DROP TRIGGER temp.fail_backfill_4;");
        Require(failSummary.scanned == 1 && failSummary.updated == 0 &&
            failSummary.failedUpdates == 1 && failSummary.updatedIds.empty(),
            "BackfillPendingLocations records failedUpdates on batch abort");
        mimage::data::ImageRepository repo(writer.get());
        Require(repo.GetById(4)->locationName == "22.6077,114.3227",
            "failed backfill batch leaves row untouched");

        // Concurrent write stress between primary m_db handle (Locations) and writer connection (Images)
        std::atomic<bool> writerOk{false};
        std::atomic<bool> primaryOk{false};
        std::thread primaryWriter([&]() {
            mimage::data::LocationRepository primaryLocRepo(dbMgr.GetHandle());
            bool allOk = true;
            for (int i = 0; i < 20; ++i) {
                if (!primaryLocRepo.Insert({0, 10.0 + i * 0.01, 20.0 + i * 0.01, "并发城市", "", "", 0})) {
                    allOk = false;
                    break;
                }
            }
            primaryOk.store(allOk, std::memory_order_release);
        });
        std::thread secondWriter([&]() {
            bool allOk = true;
            for (int i = 0; i < 20; ++i) {
                if (repo.UpdateLocationsBatch({{4, "广东 深圳 盐田区"}}) != 1) {
                    allOk = false;
                    break;
                }
            }
            writerOk.store(allOk, std::memory_order_release);
        });
        primaryWriter.join();
        secondWriter.join();
        Require(primaryOk.load(std::memory_order_acquire) && writerOk.load(std::memory_order_acquire),
            "concurrent writes across primary m_db and OpenWriteConnection succeed under busy_timeout=5000");

        writer.reset();
        dbMgr.Close();
    }

    // 6. GeocodeBackfillCoordinator Start/Stop/Reset race tests
    {
        mimage::data::GeocodeBackfillCoordinator coordinator;
        coordinator.Stop();
        std::atomic<bool> workerRanAfterStop{false};
        coordinator.Start(
            []() { return true; },
            [&](const std::atomic<bool>&) { workerRanAfterStop.store(true); });
        Require(!workerRanAfterStop.load(), "Start after Stop is a no-op until Reset");

        coordinator.Reset();
        std::atomic<bool> enteredAvailability{false};
        std::atomic<bool> releaseAvailability{false};
        std::atomic<bool> spawnedDuringStop{false};

        std::thread starter([&]() {
            coordinator.Start(
                [&]() {
                    enteredAvailability.store(true, std::memory_order_release);
                    while (!releaseAvailability.load(std::memory_order_acquire)) {
                        std::this_thread::yield();
                    }
                    return true;
                },
                [&](const std::atomic<bool>&) {
                    spawnedDuringStop.store(true, std::memory_order_release);
                });
        });

        while (!enteredAvailability.load(std::memory_order_acquire)) {
            std::this_thread::yield();
        }
        std::atomic<bool> stopFinished{false};
        std::thread stopper([&]() {
            coordinator.Stop();
            stopFinished.store(true, std::memory_order_release);
        });

        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        Require(!stopFinished.load(std::memory_order_acquire),
            "Stop waits while Start is evaluating availability");
        releaseAvailability.store(true, std::memory_order_release);
        starter.join();
        stopper.join();
        Require(stopFinished.load(std::memory_order_acquire) && !spawnedDuringStop.load(),
            "Stop prevents worker spawn even when availability finished just before Stop completed");

        // Reset -> Start -> Stop joins running worker cleanly
        coordinator.Reset();
        std::atomic<bool> workerStarted{false};
        std::atomic<bool> workerObservedStop{false};
        coordinator.Start(
            []() { return true; },
            [&](const std::atomic<bool>& stopFlag) {
                workerStarted.store(true, std::memory_order_release);
                while (!stopFlag.load(std::memory_order_acquire)) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                workerObservedStop.store(true, std::memory_order_release);
            });
        while (!workerStarted.load(std::memory_order_acquire)) {
            std::this_thread::yield();
        }
        coordinator.Stop();
        Require(workerObservedStop.load(std::memory_order_acquire),
            "Stop signals worker stopping flag and joins active thread");
    }

    // 7. Mid-PR review polish & Feature Switch tests:
    //    - Suffixed overseas Chinese queries ("东京市", "伦敦市") via ResolveOverseasLocationAliases
    //    - cacheFailedBatches accounting when locations insert aborts while images update succeeds
    //    - partial UpdateLocationsBatch (0 < batchUpdated < updates.size()) reconciliation
    //    - AiPreferences::GetOfflineGeocodingEnabled / SetOfflineGeocodingEnabled switch behavior
    {
        const auto suffixedTokyoAliases = mimage::data::ImageRepository::ResolveOverseasLocationAliases("东京市");
        Require(!suffixedTokyoAliases.empty() &&
            std::find(suffixedTokyoAliases.begin(), suffixedTokyoAliases.end(), "Tokyo") != suffixedTokyoAliases.end(),
            "ResolveOverseasLocationAliases('东京市') strips suffix and resolves to 'Tokyo'");
        const auto suffixedLondonAliases = mimage::data::ImageRepository::ResolveOverseasLocationAliases("伦敦市");
        Require(!suffixedLondonAliases.empty() &&
            std::find(suffixedLondonAliases.begin(), suffixedLondonAliases.end(), "London") != suffixedLondonAliases.end(),
            "ResolveOverseasLocationAliases('伦敦市') strips suffix and resolves to 'London'");

        TempDirGuard tmp(L"mimage-midpr-switch-");
        const auto dbPath = tmp.dir / L"midpr_switch.db";
        Require(dbMgr.Initialize(dbPath.wstring()), "init midpr switch db");
        std::unique_ptr<sqlite3, decltype(&sqlite3_close)> writer(
            dbMgr.OpenWriteConnection(), &sqlite3_close);
        Require(writer != nullptr, "open write handle for midpr switch");

        // 7a. cacheFailedBatches == 1 when locations insert aborts, while images still update
        InsertTestImage(writer.get(), 1, "cf1.jpg", 22.6077, 114.3227, std::string("22.6077,114.3227"));
        ExecSql(writer.get(),
            "CREATE TEMP TRIGGER fail_loc_cache BEFORE INSERT ON locations "
            "BEGIN SELECT RAISE(ABORT, 'simulated locations cache abort'); END;");
        std::atomic<bool> stopping{false};
        const auto cacheFailSummary = mimage::data::BackfillPendingLocations(writer.get(), geocoder, stopping, 10);
        ExecSql(writer.get(), "DROP TRIGGER temp.fail_loc_cache;");
        Require(cacheFailSummary.scanned == 1 && cacheFailSummary.updated == 1 &&
            cacheFailSummary.cacheFailedBatches == 1 && cacheFailSummary.failedUpdates == 0 &&
            (cacheFailSummary.updatedIds == std::vector<int64_t>{1}),
            "BackfillPendingLocations counts cacheFailedBatches=1 and still commits image location update");

        // 7b. Partial UpdateLocationsBatch (0 < batchUpdated < updates.size()) when row 2 is deleted
        //     after locations cache insert but before images update
        InsertTestImage(writer.get(), 2, "part2.jpg", 35.6762, 139.6503, std::string("35.6762,139.6503"));
        InsertTestImage(writer.get(), 3, "part3.jpg", 51.5074, -0.1278, std::string("51.5074,-0.1278"));
        ExecSql(writer.get(),
            "CREATE TEMP TRIGGER delete_row2_before_img_update AFTER INSERT ON locations "
            "BEGIN DELETE FROM images WHERE id = 2; END;");
        const auto partialSummary = mimage::data::BackfillPendingLocations(writer.get(), geocoder, stopping, 10);
        ExecSql(writer.get(), "DROP TRIGGER temp.delete_row2_before_img_update;");
        Require(partialSummary.scanned == 2 && partialSummary.updated == 1 &&
            partialSummary.failedUpdates == 1 &&
            (partialSummary.updatedIds == std::vector<int64_t>{3}),
            "Partial batch update reconciles updatedIds to surviving row 3 only");

        // 7c. Feature Switch (AiPreferences::GetOfflineGeocodingEnabled / SetOfflineGeocodingEnabled)
        Require(mimage::core::AiPreferences::GetOfflineGeocodingEnabled(),
            "OfflineGeocodingEnabled defaults to true");
        mimage::data::LocationRepository writerLocRepo(writer.get());
        ExecSql(writer.get(), "DELETE FROM locations;");

        mimage::core::AiPreferences::SetOfflineGeocodingEnabled(false);
        Require(!mimage::core::AiPreferences::GetOfflineGeocodingEnabled(),
            "SetOfflineGeocodingEnabled(false) updates runtime switch state");
        Require(mimage::data::ResolveOrFormatLocation(
            0.0, 0.0, &writerLocRepo, geocoder,
            mimage::core::AiPreferences::GetOfflineGeocodingEnabled()).empty(),
            "(0,0) rejected even when offline geocoding switch is OFF");
        Require(mimage::data::ResolveOrFormatLocation(
            35.6762, 139.6503, &writerLocRepo, geocoder,
            mimage::core::AiPreferences::GetOfflineGeocodingEnabled()) == "35.6762,139.6503",
            "ResolveOrFormatLocation formats %.4f,%.4f without geocoding when switch is OFF");
        Require(ScalarInt(writer.get(), "SELECT COUNT(*) FROM locations;") == 0,
            "ResolveOrFormatLocation does not write to locations cache when switch is OFF");

        // Read-only alias expansion and search on already-resolved photos still work when switch is OFF
        InsertTestImage(writer.get(), 10, "tk_resolved.jpg", 35.6762, 139.6503, std::string("Tokyo, Japan"));
        mimage::data::ImageRepository repo(writer.get());
        const auto foundTokyoOff = repo.Search("东京市", 20);
        Require(foundTokyoOff.size() == 1 && foundTokyoOff[0].id == 10,
            "Searching '东京市' on already-resolved photos still works when auto-geocoding switch is OFF");

        // Re-enable switch -> full resolution resumes
        mimage::core::AiPreferences::SetOfflineGeocodingEnabled(true);
        Require(mimage::core::AiPreferences::GetOfflineGeocodingEnabled(),
            "SetOfflineGeocodingEnabled(true) restores enabled state");
        Require(mimage::data::ResolveOrFormatLocation(
            35.6762, 139.6503, &writerLocRepo, geocoder,
            mimage::core::AiPreferences::GetOfflineGeocodingEnabled()) == "Tokyo, Japan",
            "ResolveOrFormatLocation resolves and caches when switch is re-enabled");
        Require(ScalarInt(writer.get(), "SELECT COUNT(*) FROM locations;") == 1,
            "ResolveOrFormatLocation populates locations cache when switch is ON");

        writer.reset();
        dbMgr.Close();
    }
}

void RunRealDbProbe(const std::filesystem::path& probePath) {
    std::error_code ec;
    Require(std::filesystem::exists(probePath, ec) && !ec,
        "probe DB does not exist: " + probePath.string());

    // Refuse to mutate the live user library directly.
    PWSTR localAppData = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &localAppData)) && localAppData) {
        const auto liveDb = std::filesystem::path(localAppData) / L"MImage" / L"mimage.db";
        CoTaskMemFree(localAppData);
        const auto canonProbe = std::filesystem::weakly_canonical(probePath, ec);
        const auto canonLive = std::filesystem::weakly_canonical(liveDb, ec);
        Require(canonProbe != canonLive,
            "refusing to run --probe-db directly on live %LOCALAPPDATA%\\MImage\\mimage.db; pass a temporary copy");
    }

    auto& geocoder = OfflineGeocoder::Instance();
    geocoder.Close();
    Require(geocoder.IsAvailable(), "geocoder.db must be available for --probe-db");

    auto& dbMgr = mimage::data::Database::Instance();
    dbMgr.Close();
    Require(dbMgr.Initialize(probePath.wstring()),
        "failed to initialize probe DB: " + dbMgr.GetLastError());

    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> writer(
        dbMgr.OpenWriteConnection(), &sqlite3_close);
    Require(writer != nullptr, "failed to open write connection on probe DB");

    const int totalRows = ScalarInt(writer.get(), "SELECT COUNT(*) FROM images;");
    const int validGpsRows = ScalarInt(writer.get(),
        "SELECT COUNT(*) FROM images WHERE gps_latitude IS NOT NULL AND gps_longitude IS NOT NULL "
        "AND gps_latitude BETWEEN -90 AND 90 AND gps_longitude BETWEEN -180 AND 180 "
        "AND (ABS(gps_latitude) > 0.000001 OR ABS(gps_longitude) > 0.000001);");
    const int zeroGpsRows = ScalarInt(writer.get(),
        "SELECT COUNT(*) FROM images WHERE gps_latitude IS NOT NULL AND gps_longitude IS NOT NULL "
        "AND ABS(gps_latitude) <= 0.000001 AND ABS(gps_longitude) <= 0.000001;");
    const int zeroNonEmptyBefore = ScalarInt(writer.get(),
        "SELECT COUNT(*) FROM images WHERE gps_latitude IS NOT NULL AND gps_longitude IS NOT NULL "
        "AND ABS(gps_latitude) <= 0.000001 AND ABS(gps_longitude) <= 0.000001 "
        "AND location_name IS NOT NULL AND location_name <> '';");
    const int locationsBefore = ScalarInt(writer.get(), "SELECT COUNT(*) FROM locations;");

    std::atomic<bool> stopping{false};
    const auto t0 = std::chrono::steady_clock::now();
    const auto summary = mimage::data::BackfillPendingLocations(writer.get(), geocoder, stopping, 500);
    const auto backfillMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0).count();

    const int zeroNonEmptyAfter = ScalarInt(writer.get(),
        "SELECT COUNT(*) FROM images WHERE gps_latitude IS NOT NULL AND gps_longitude IS NOT NULL "
        "AND ABS(gps_latitude) <= 0.000001 AND ABS(gps_longitude) <= 0.000001 "
        "AND location_name IS NOT NULL AND location_name <> '';");
    const int locationsAfter = ScalarInt(writer.get(), "SELECT COUNT(*) FROM locations;");
    const int resolvedGpsAfter = ScalarInt(writer.get(),
        "SELECT COUNT(*) FROM images WHERE gps_latitude IS NOT NULL AND gps_longitude IS NOT NULL "
        "AND gps_latitude BETWEEN -90 AND 90 AND gps_longitude BETWEEN -180 AND 180 "
        "AND (ABS(gps_latitude) > 0.000001 OR ABS(gps_longitude) > 0.000001) "
        "AND location_name IS NOT NULL AND location_name <> '';");

    Require(zeroNonEmptyAfter == zeroNonEmptyBefore,
        "(0,0) rows must remain completely untouched by backfill");
    Require(summary.failedUpdates == 0 && summary.cacheFailedBatches == 0,
        "probe backfill must complete with zero batch failures");

    mimage::data::ImageRepository repo(writer.get());
    const auto remainingPending = repo.GetPendingGeocodeRows(0, 100);

    std::cout << "PROBE_DB total=" << totalRows
              << " validGps=" << validGpsRows
              << " zeroGps=" << zeroGpsRows
              << " locationsBefore=" << locationsBefore
              << " locationsAfter=" << locationsAfter
              << " scanned=" << summary.scanned
              << " updated=" << summary.updated
              << " resolvedGpsAfter=" << resolvedGpsAfter
              << " remainingPendingSample=" << remainingPending.size()
              << " backfillMs=" << backfillMs << "\n";

    const auto suggestions = repo.GetLocationFilterSuggestions();
    std::cout << "Top suggestions (total=" << suggestions.size() << "):\n";
    for (size_t i = 0; i < suggestions.size() && i < 20; ++i) {
        std::cout << "  " << (i + 1) << ". " << suggestions[i].label
                  << " [" << suggestions[i].filterValue << "] (" << suggestions[i].count << ")\n";
    }

    const std::vector<std::string> queries = {"深圳", "深圳市", "广东", "湖南", "郴州"};
    std::optional<int> shenzhenOverview;
    std::optional<int> shenzhenSearch;
    for (const auto& q : queries) {
        const auto ov = repo.GetMapOverview(q);
        const int ovCount = ov ? static_cast<int>(std::llround((*ov)[4])) : 0;
        const auto found = repo.Search(q, 20000);
        std::cout << "Query '" << q << "': mapOverviewCount=" << ovCount
                  << " searchCount=" << found.size() << "\n";
        if (q == "深圳") {
            shenzhenOverview = ovCount;
            shenzhenSearch = static_cast<int>(found.size());
        } else if (q == "深圳市") {
            Require(shenzhenOverview.has_value() && ovCount == *shenzhenOverview,
                "'深圳市' and '深圳' must return identical GetMapOverview counts");
            Require(shenzhenSearch.has_value() && static_cast<int>(found.size()) == *shenzhenSearch,
                "'深圳市' and '深圳' must return identical Search counts");
        }
    }

    // Verify GetMapImages agrees with GetMapOverview on Shenzhen when querying world bounds
    const auto world = mimage::map::NormalizeViewport(-90.0, 90.0, -180.0, 180.0, 22.5, 114.0);
    Require(world.has_value(), "world viewport valid");
    const auto szMapImages = repo.GetMapImages(*world, 5000, "深圳市");
    if (shenzhenOverview.has_value() && *shenzhenOverview <= 5000) {
        Require(static_cast<int>(szMapImages.size()) == *shenzhenOverview,
            "GetMapImages(world, '深圳市') count must match GetMapOverview('深圳市')");
    }

    writer.reset();
    dbMgr.Close();
    std::cout << "PASS ProbeDb (" << g_checks << " checks)\n";
}

} // namespace

int main() {
    SetConsoleOutputCP(CP_UTF8);
    try {
        int argc = 0;
        LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
        std::optional<std::filesystem::path> probeDbPath;
        if (argv) {
            for (int i = 1; i + 1 < argc; ++i) {
                if (std::wstring_view(argv[i]) == L"--probe-db") {
                    probeDbPath = std::filesystem::path(argv[i + 1]);
                    break;
                }
            }
            LocalFree(argv);
        }

        if (probeDbPath.has_value()) {
            RunRealDbProbe(*probeDbPath);
            return 0;
        }

        TestIsCoordinateString();
        TestMissingAndCorruptDb();
        TestRealGeocoderDb();
        TestOpenWriteAndLocationRepositoryCache();
        TestImageRepositoryBackfillAndFts();
        TestLocationSuggestionsAndMapFilters();
        TestTask5BackfillAndScanResolve();
        std::cout << "PASS GeocoderRegression (" << g_checks << " checks)\n";
        return 0;
    } catch (const std::exception& ex) {
        mimage::data::Database::Instance().Close();
        std::cerr << "FAIL GeocoderRegression: " << ex.what() << "\n";
        return 1;
    }
}
