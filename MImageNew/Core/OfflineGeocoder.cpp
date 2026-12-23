// [主要功能]: 纯离线 WGS-84 反向地理编码引擎实现（SQLite R-Tree + Ray-Casting PIP + 沿海/全球回退）
#include "pch.h"
#include "OfflineGeocoder.h"
#include "DiagnosticLog.h"
#include <sqlite3.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <unordered_set>
#include <vector>

namespace mimage::core {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kDegToRad = kPi / 180.0;
constexpr double kChinaMinLat = 18.0;
constexpr double kChinaMaxLat = 54.0;
constexpr double kChinaMinLon = 73.0;
constexpr double kChinaMaxLon = 135.5;
constexpr double kCoastalMaxDistSq = 0.25; // 0.5 deg radius squared

struct StatementResetGuard {
    sqlite3_stmt* stmt = nullptr;
    ~StatementResetGuard() {
        if (stmt) {
            sqlite3_reset(stmt);
            sqlite3_clear_bindings(stmt);
        }
    }
};

std::string PathToUtf8(const std::filesystem::path& path) {
    const auto u8 = path.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

std::string ColumnText(sqlite3_stmt* stmt, int col) {
    const auto* txt = reinterpret_cast<const char*>(sqlite3_column_text(stmt, col));
    const int bytes = sqlite3_column_bytes(stmt, col);
    if (!txt || bytes <= 0) {
        return {};
    }
    return std::string(txt, static_cast<size_t>(bytes));
}

std::string EscapeLikePattern(std::string_view text) {
    std::string escaped;
    escaped.reserve(text.size() + 4);
    for (char ch : text) {
        if (ch == '!' || ch == '%' || ch == '_') {
            escaped.push_back('!');
        }
        escaped.push_back(ch);
    }
    return escaped;
}

template <typename T>
T ReadUnaligned(const uint8_t* ptr) noexcept {
    T value{};
    std::memcpy(&value, ptr, sizeof(T));
    return value;
}

bool ValidatePolygonBlob(const uint8_t* blob, size_t blobLen) noexcept {
    if (!blob || blobLen < sizeof(uint32_t)) {
        return false;
    }
    size_t offset = 0;
    const uint32_t polyCount = ReadUnaligned<uint32_t>(blob + offset);
    offset += sizeof(uint32_t);
    if (polyCount == 0) {
        return false;
    }
    constexpr size_t kBytesPerPoint = 2 * sizeof(double);
    for (uint32_t p = 0; p < polyCount; ++p) {
        if (offset + sizeof(uint32_t) > blobLen) {
            return false;
        }
        const uint32_t ringCount = ReadUnaligned<uint32_t>(blob + offset);
        offset += sizeof(uint32_t);
        if (ringCount == 0) {
            return false;
        }
        for (uint32_t r = 0; r < ringCount; ++r) {
            if (offset + sizeof(uint32_t) > blobLen) {
                return false;
            }
            const uint32_t ptCount = ReadUnaligned<uint32_t>(blob + offset);
            offset += sizeof(uint32_t);
            if (ptCount < 4 || static_cast<size_t>(ptCount) > (blobLen - offset) / kBytesPerPoint) {
                return false;
            }
            offset += static_cast<size_t>(ptCount) * kBytesPerPoint;
        }
    }
    return offset == blobLen;
}

bool PointInPolygonBlob(double lon, double lat, const uint8_t* blob, size_t blobLen) noexcept {
    if (!ValidatePolygonBlob(blob, blobLen)) {
        return false;
    }
    size_t offset = 0;
    const uint32_t polyCount = ReadUnaligned<uint32_t>(blob + offset);
    offset += sizeof(uint32_t);
    constexpr size_t kBytesPerPoint = 2 * sizeof(double);

    for (uint32_t p = 0; p < polyCount; ++p) {
        const uint32_t ringCount = ReadUnaligned<uint32_t>(blob + offset);
        offset += sizeof(uint32_t);
        bool insidePoly = false;
        for (uint32_t r = 0; r < ringCount; ++r) {
            const uint32_t ptCount = ReadUnaligned<uint32_t>(blob + offset);
            offset += sizeof(uint32_t);
            const uint8_t* ringData = blob + offset;
            double x1 = ReadUnaligned<double>(ringData);
            double y1 = ReadUnaligned<double>(ringData + sizeof(double));
            for (uint32_t i = 1; i < ptCount; ++i) {
                const uint8_t* ptPtr = ringData + static_cast<size_t>(i) * kBytesPerPoint;
                const double x2 = ReadUnaligned<double>(ptPtr);
                const double y2 = ReadUnaligned<double>(ptPtr + sizeof(double));
                if (((y1 > lat) != (y2 > lat)) &&
                    (lon < (x2 - x1) * (lat - y1) / (y2 - y1) + x1)) {
                    insidePoly = !insidePoly;
                }
                x1 = x2;
                y1 = y2;
            }
            offset += static_cast<size_t>(ptCount) * kBytesPerPoint;
        }
        if (insidePoly) {
            return true;
        }
    }
    return false;
}

double PointSegmentDistSq(double px, double py, double ax, double ay, double bx, double by) noexcept {
    const double dx = bx - ax;
    const double dy = by - ay;
    const double lenSq = dx * dx + dy * dy;
    if (lenSq == 0.0) {
        const double ex = px - ax;
        const double ey = py - ay;
        return ex * ex + ey * ey;
    }
    double t = ((px - ax) * dx + (py - ay) * dy) / lenSq;
    if (t < 0.0) {
        t = 0.0;
    } else if (t > 1.0) {
        t = 1.0;
    }
    const double cx = ax + t * dx;
    const double cy = ay + t * dy;
    const double ex = px - cx;
    const double ey = py - cy;
    return ex * ex + ey * ey;
}

bool MinDistSqToPolygonBlob(
    double lon,
    double lat,
    double cosLat,
    const uint8_t* blob,
    size_t blobLen,
    double& outDistSq) noexcept {
    if (!ValidatePolygonBlob(blob, blobLen)) {
        return false;
    }
    const double px = lon * cosLat;
    double best = std::numeric_limits<double>::infinity();
    size_t offset = 0;
    const uint32_t polyCount = ReadUnaligned<uint32_t>(blob + offset);
    offset += sizeof(uint32_t);
    constexpr size_t kBytesPerPoint = 2 * sizeof(double);

    for (uint32_t p = 0; p < polyCount; ++p) {
        const uint32_t ringCount = ReadUnaligned<uint32_t>(blob + offset);
        offset += sizeof(uint32_t);
        for (uint32_t r = 0; r < ringCount; ++r) {
            const uint32_t ptCount = ReadUnaligned<uint32_t>(blob + offset);
            offset += sizeof(uint32_t);
            const uint8_t* ringData = blob + offset;
            double ax = ReadUnaligned<double>(ringData) * cosLat;
            double ay = ReadUnaligned<double>(ringData + sizeof(double));
            for (uint32_t i = 1; i < ptCount; ++i) {
                const uint8_t* ptPtr = ringData + static_cast<size_t>(i) * kBytesPerPoint;
                const double bx = ReadUnaligned<double>(ptPtr) * cosLat;
                const double by = ReadUnaligned<double>(ptPtr + sizeof(double));
                const double d2 = PointSegmentDistSq(px, lat, ax, ay, bx, by);
                if (d2 < best) {
                    best = d2;
                }
                ax = bx;
                ay = by;
            }
            offset += static_cast<size_t>(ptCount) * kBytesPerPoint;
        }
    }
    if (!std::isfinite(best)) {
        return false;
    }
    outDistSq = best;
    return true;
}

std::filesystem::path GetExecutableDirectory() {
    std::wstring buffer(MAX_PATH, L'\0');
    for (;;) {
        const DWORD len = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (len == 0) {
            return {};
        }
        if (len < buffer.size()) {
            buffer.resize(len);
            return std::filesystem::path(buffer).parent_path();
        }
        if (buffer.size() >= 32768) {
            return {};
        }
        buffer.resize(buffer.size() * 2);
    }
}

bool IsRegularFileNoThrow(const std::filesystem::path& path) noexcept {
    std::error_code ec;
    return !path.empty() && std::filesystem::is_regular_file(path, ec);
}

} // namespace

OfflineGeocoder& OfflineGeocoder::Instance() {
    static OfflineGeocoder instance;
    return instance;
}

OfflineGeocoder::~OfflineGeocoder() {
    Close();
}

std::filesystem::path OfflineGeocoder::DiscoverDatabasePath() {
    const auto exeDir = GetExecutableDirectory();
    if (exeDir.empty()) {
        return {};
    }

    const auto direct = exeDir / L"Map" / L"geocoder.db";
    if (IsRegularFileNoThrow(direct)) {
        return direct;
    }

    const auto appx = exeDir / L"AppX" / L"Map" / L"geocoder.db";
    if (IsRegularFileNoThrow(appx)) {
        return appx;
    }

    auto dir = exeDir;
    for (int depth = 0; depth <= 5 && !dir.empty(); ++depth) {
        const auto repoNested = dir / L"MImageNew" / L"Map" / L"geocoder.db";
        if (IsRegularFileNoThrow(repoNested)) {
            return repoNested;
        }
        const auto siblingMap = dir / L"Map" / L"geocoder.db";
        if (IsRegularFileNoThrow(siblingMap)) {
            return siblingMap;
        }
        const auto parent = dir.parent_path();
        if (parent == dir) {
            break;
        }
        dir = parent;
    }
    return {};
}

bool OfflineGeocoder::Initialize(const std::filesystem::path& dbPath) {
    std::lock_guard<std::mutex> lock(m_mutex);
    CloseLocked();
    m_attemptedAutoInit = true;
    return InitializeLocked(dbPath, false);
}

void OfflineGeocoder::Close() {
    std::lock_guard<std::mutex> lock(m_mutex);
    CloseLocked();
    m_attemptedAutoInit = false;
    m_loggedMissingDb = false;
}

bool OfflineGeocoder::IsAvailable() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return EnsureInitializedLocked();
}

bool OfflineGeocoder::EnsureInitializedLocked() const {
    if (m_db != nullptr) {
        return true;
    }
    if (m_attemptedAutoInit) {
        return false;
    }
    m_attemptedAutoInit = true;
    return const_cast<OfflineGeocoder*>(this)->InitializeLocked(DiscoverDatabasePath(), true);
}

void OfflineGeocoder::CloseLocked() {
    if (m_stmtAdminExact) {
        sqlite3_finalize(m_stmtAdminExact);
        m_stmtAdminExact = nullptr;
    }
    if (m_stmtAdminCoastal) {
        sqlite3_finalize(m_stmtAdminCoastal);
        m_stmtAdminCoastal = nullptr;
    }
    if (m_stmtGlobalWindow) {
        sqlite3_finalize(m_stmtGlobalWindow);
        m_stmtGlobalWindow = nullptr;
    }
    if (m_stmtGlobalAlias) {
        sqlite3_finalize(m_stmtGlobalAlias);
        m_stmtGlobalAlias = nullptr;
    }
    if (m_db) {
        sqlite3_close(m_db);
        m_db = nullptr;
    }
}

bool OfflineGeocoder::InitializeLocked(const std::filesystem::path& dbPath, bool isAutoInit) {
    if (dbPath.empty() || !IsRegularFileNoThrow(dbPath)) {
        if (!isAutoInit || !m_loggedMissingDb) {
            m_loggedMissingDb = true;
            DiagnosticLog::Write(
                "GEO",
                dbPath.empty()
                    ? "Offline geocoder disabled: Map/geocoder.db not found"
                    : "Offline geocoder database missing: " + PathToUtf8(dbPath));
        }
        return false;
    }

    const std::string utf8Path = PathToUtf8(dbPath);
    sqlite3* db = nullptr;
    const int openRc = sqlite3_open_v2(
        utf8Path.c_str(),
        &db,
        SQLITE_OPEN_READONLY | SQLITE_OPEN_FULLMUTEX,
        nullptr);
    if (openRc != SQLITE_OK || !db) {
        const std::string err = db ? sqlite3_errmsg(db) : sqlite3_errstr(openRc);
        if (db) {
            sqlite3_close(db);
        }
        if (!isAutoInit || !m_loggedMissingDb) {
            m_loggedMissingDb = true;
            DiagnosticLog::Write("GEO", "Failed opening geocoder DB (" + utf8Path + "): " + err);
        }
        return false;
    }

    sqlite3_busy_timeout(db, 2000);
    m_db = db;

    const auto prepareStmt = [&](const char* sql, sqlite3_stmt*& outStmt, const char* tag) -> bool {
        if (sqlite3_prepare_v2(m_db, sql, -1, &outStmt, nullptr) != SQLITE_OK || !outStmt) {
            DiagnosticLog::Write(
                "GEO",
                std::string("Failed preparing geocoder statement [") + tag + "]: " + sqlite3_errmsg(m_db));
            return false;
        }
        return true;
    };

    const bool ok =
        prepareStmt(
            "SELECT r.display_name, r.polygons "
            "FROM admin_rtree rt "
            "JOIN admin_regions r ON r.id = rt.id "
            "WHERE rt.min_lon <= ?1 AND rt.max_lon >= ?1 "
            "  AND rt.min_lat <= ?2 AND rt.max_lat >= ?2 "
            "ORDER BY r.level DESC, r.area_deg2 ASC;",
            m_stmtAdminExact,
            "admin_exact") &&
        prepareStmt(
            "SELECT r.display_name, r.level, r.area_deg2, r.polygons "
            "FROM admin_rtree rt "
            "JOIN admin_regions r ON r.id = rt.id "
            "WHERE rt.max_lon >= ?1 AND rt.min_lon <= ?2 "
            "  AND rt.max_lat >= ?3 AND rt.min_lat <= ?4;",
            m_stmtAdminCoastal,
            "admin_coastal") &&
        prepareStmt(
            "SELECT p.name, p.country, p.display_name, p.lat, p.lon "
            "FROM global_rtree rt "
            "JOIN global_places p ON p.id = rt.id "
            "WHERE rt.max_lon >= ?1 AND rt.min_lon <= ?2 "
            "  AND rt.max_lat >= ?3 AND rt.min_lat <= ?4;",
            m_stmtGlobalWindow,
            "global_window") &&
        prepareStmt(
            "SELECT name, MIN(CASE "
            "    WHEN name = ?2 COLLATE NOCASE THEN 0 "
            "    WHEN (' ' || aliases || ' ') LIKE ?3 ESCAPE '!' THEN 1 "
            "    ELSE 2 "
            "END) AS match_rank "
            "FROM global_places "
            "WHERE aliases LIKE ?1 ESCAPE '!' OR name LIKE ?1 ESCAPE '!' "
            "GROUP BY name "
            "ORDER BY match_rank ASC, length(name) ASC, name ASC "
            "LIMIT 16;",
            m_stmtGlobalAlias,
            "global_alias");

    if (!ok) {
        CloseLocked();
        return false;
    }

    return true;
}

std::optional<GeocodeResult> OfflineGeocoder::ReverseGeocode(double lat, double lon) const {
    if (!std::isfinite(lat) || !std::isfinite(lon)) {
        return std::nullopt;
    }
    if (lat < -90.0 || lat > 90.0 || lon < -180.0 || lon > 180.0) {
        return std::nullopt;
    }
    if (std::abs(lat) <= 1e-6 && std::abs(lon) <= 1e-6) {
        return std::nullopt;
    }

    std::lock_guard<std::mutex> lock(m_mutex);
    if (!EnsureInitializedLocked()) {
        return std::nullopt;
    }

    // 1. Exact R-Tree + Ray-Casting Point-in-Polygon over China admin_regions.
    {
        StatementResetGuard guard{m_stmtAdminExact};
        sqlite3_bind_double(m_stmtAdminExact, 1, lon);
        sqlite3_bind_double(m_stmtAdminExact, 2, lat);
        while (sqlite3_step(m_stmtAdminExact) == SQLITE_ROW) {
            const auto* blob = static_cast<const uint8_t*>(sqlite3_column_blob(m_stmtAdminExact, 1));
            const int blobBytes = sqlite3_column_bytes(m_stmtAdminExact, 1);
            if (!blob || blobBytes <= 0) {
                continue;
            }
            if (PointInPolygonBlob(lon, lat, blob, static_cast<size_t>(blobBytes))) {
                std::string displayName = ColumnText(m_stmtAdminExact, 0);
                if (!displayName.empty()) {
                    return GeocodeResult{displayName, displayName, "", true};
                }
            }
        }
    }

    const double cosLat = std::max(std::cos(lat * kDegToRad), 0.1);

    // 2. Coastal / offshore island fallback inside China bounding box (<= 0.5 deg).
    if (lat >= kChinaMinLat && lat <= kChinaMaxLat && lon >= kChinaMinLon && lon <= kChinaMaxLon) {
        constexpr double kWinLat = 0.5;
        const double winLon = kWinLat / cosLat;
        StatementResetGuard guard{m_stmtAdminCoastal};
        sqlite3_bind_double(m_stmtAdminCoastal, 1, lon - winLon);
        sqlite3_bind_double(m_stmtAdminCoastal, 2, lon + winLon);
        sqlite3_bind_double(m_stmtAdminCoastal, 3, lat - kWinLat);
        sqlite3_bind_double(m_stmtAdminCoastal, 4, lat + kWinLat);

        bool hasBest = false;
        double bestD2 = std::numeric_limits<double>::infinity();
        int bestLevel = std::numeric_limits<int>::min();
        double bestArea = std::numeric_limits<double>::infinity();
        std::string bestDisplay;

        while (sqlite3_step(m_stmtAdminCoastal) == SQLITE_ROW) {
            const auto* blob = static_cast<const uint8_t*>(sqlite3_column_blob(m_stmtAdminCoastal, 3));
            const int blobBytes = sqlite3_column_bytes(m_stmtAdminCoastal, 3);
            if (!blob || blobBytes <= 0) {
                continue;
            }
            double d2 = 0.0;
            if (!MinDistSqToPolygonBlob(lon, lat, cosLat, blob, static_cast<size_t>(blobBytes), d2)) {
                continue;
            }
            if (d2 > kCoastalMaxDistSq) {
                continue;
            }
            const int level = sqlite3_column_int(m_stmtAdminCoastal, 1);
            const double areaDeg2 = sqlite3_column_double(m_stmtAdminCoastal, 2);
            const bool isBetter = !hasBest ||
                (d2 < bestD2) ||
                (d2 == bestD2 && (level > bestLevel || (level == bestLevel && areaDeg2 < bestArea)));
            if (isBetter) {
                std::string candidate = ColumnText(m_stmtAdminCoastal, 0);
                if (!candidate.empty()) {
                    hasBest = true;
                    bestD2 = d2;
                    bestLevel = level;
                    bestArea = areaDeg2;
                    bestDisplay = std::move(candidate);
                }
            }
        }
        if (hasBest) {
            return GeocodeResult{bestDisplay, bestDisplay, "", true};
        }
    }

    // 3. Global populated places fallback with progressive search windows.
    struct SearchWindow {
        double winLat;
        double maxDistSq;
    };
    constexpr SearchWindow kWindows[] = {
        {0.5, 0.25},
        {2.5, 4.0},
        {10.0, 4.0},
    };
    for (const auto& w : kWindows) {
        const double winLon = w.winLat / cosLat;
        StatementResetGuard guard{m_stmtGlobalWindow};
        sqlite3_bind_double(m_stmtGlobalWindow, 1, lon - winLon);
        sqlite3_bind_double(m_stmtGlobalWindow, 2, lon + winLon);
        sqlite3_bind_double(m_stmtGlobalWindow, 3, lat - w.winLat);
        sqlite3_bind_double(m_stmtGlobalWindow, 4, lat + w.winLat);

        bool hasBest = false;
        double bestD2 = std::numeric_limits<double>::infinity();
        GeocodeResult bestResult;

        while (sqlite3_step(m_stmtGlobalWindow) == SQLITE_ROW) {
            const double plat = sqlite3_column_double(m_stmtGlobalWindow, 3);
            const double plon = sqlite3_column_double(m_stmtGlobalWindow, 4);
            const double dlon = (plon - lon) * cosLat;
            const double dlat = plat - lat;
            const double d2 = dlon * dlon + dlat * dlat;
            if (d2 <= w.maxDistSq && (!hasBest || d2 < bestD2)) {
                std::string displayName = ColumnText(m_stmtGlobalWindow, 2);
                if (!displayName.empty()) {
                    hasBest = true;
                    bestD2 = d2;
                    bestResult.displayName = std::move(displayName);
                    bestResult.city = ColumnText(m_stmtGlobalWindow, 0);
                    bestResult.country = ColumnText(m_stmtGlobalWindow, 1);
                    bestResult.isChina = false;
                }
            }
        }
        if (hasBest) {
            return bestResult;
        }
    }

    return std::nullopt;
}

std::string OfflineGeocoder::FindGlobalAliases(std::string_view query) const {
    const auto trimmed = detail::TrimAscii(query);
    if (trimmed.empty()) {
        return {};
    }

    std::lock_guard<std::mutex> lock(m_mutex);
    if (!EnsureInitializedLocked()) {
        return {};
    }

    const std::string escaped = EscapeLikePattern(trimmed);
    const std::string containsPattern = "%" + escaped + "%";
    const std::string tokenPattern = "% " + escaped + " %";
    const std::string exactQuery(trimmed);

    StatementResetGuard guard{m_stmtGlobalAlias};
    sqlite3_bind_text(m_stmtGlobalAlias, 1, containsPattern.c_str(), static_cast<int>(containsPattern.size()), SQLITE_TRANSIENT);
    sqlite3_bind_text(m_stmtGlobalAlias, 2, exactQuery.c_str(), static_cast<int>(exactQuery.size()), SQLITE_TRANSIENT);
    sqlite3_bind_text(m_stmtGlobalAlias, 3, tokenPattern.c_str(), static_cast<int>(tokenPattern.size()), SQLITE_TRANSIENT);

    std::vector<std::pair<std::string, int>> matches;
    bool hasExactToken = false;
    while (sqlite3_step(m_stmtGlobalAlias) == SQLITE_ROW) {
        std::string name = ColumnText(m_stmtGlobalAlias, 0);
        const int matchRank = sqlite3_column_int(m_stmtGlobalAlias, 1);
        if (name.empty()) {
            continue;
        }
        if (matchRank <= 1) {
            hasExactToken = true;
        } else if (hasExactToken) {
            break;
        }
        matches.emplace_back(std::move(name), matchRank);
    }

    std::unordered_set<std::string> seen;
    std::string joined;
    for (const auto& [name, matchRank] : matches) {
        if (hasExactToken && matchRank > 1) {
            continue;
        }
        if (!seen.insert(name).second) {
            continue;
        }
        if (!joined.empty()) {
            joined += ", ";
        }
        joined += name;
    }
    return joined;
}

} // namespace mimage::core
