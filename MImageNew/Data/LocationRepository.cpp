// [主要功能]: 拍摄地点与 GPS 数据的 SQLite 存取实现
#include "pch.h"
#include "LocationRepository.h"
#include "ImageRepository.h"
#include "SqliteHelpers.h"
#include "Core/DiagnosticLog.h"
#include "Core/OfflineGeocoder.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <format>
#include <unordered_map>

namespace mimage::data {

// ---------------------------------------------------------------------------
// Base32 alphabet used for geohash encoding (without a,i,l,o)
// ---------------------------------------------------------------------------
static const char kBase32Chars[] = "0123456789bcdefghjkmnpqrstuvwxyz";

/**
 * @brief 实现简易的 Geohash 编码算法。通过对经纬度范围反复二分进行交替编码，
 *        生成指定精度的 base32 字符串（4 个字符对应的误差范围约在 ±20 公里级别）。
 * @param lat 纬度坐标。
 * @param lon 经度坐标。
 * @param precision 生成的哈希字符串长度，默认传入通常为 4。
 * @return 计算完成的 Geohash 字符串。
 */
std::string LocationRepository::EncodeGeohash(double lat, double lon, int precision)
{
    std::string hash;
    hash.reserve(precision);

    double latMin = -90.0, latMax = 90.0;
    double lonMin = -180.0, lonMax = 180.0;
    int bit = 0;
    int ch = 0;

    while (static_cast<int>(hash.size()) < precision) {
        double latMid = (latMin + latMax) / 2.0;
        double lonMid = (lonMin + lonMax) / 2.0;

        if (bit % 2 == 0) {
            // longitude
            if (lon > lonMid) {
                ch = (ch << 1) | 1;
                lonMin = lonMid;
            } else {
                ch = (ch << 1);
                lonMax = lonMid;
            }
        } else {
            // latitude
            if (lat > latMid) {
                ch = (ch << 1) | 1;
                latMin = latMid;
            } else {
                ch = (ch << 1);
                latMax = latMid;
            }
        }

        ++bit;
        if (bit == 5) {
            hash += kBase32Chars[ch & 31];
            bit = 0;
            ch = 0;
        }
    }

    return hash;
}

/**
 * @brief 根据指定的经纬度，从 locations 缓存表中查找地理位置信息。
 *        使用 0.002 度（约 200 米）容差并按距离升序筛选，跳过空值、Unknown 与遗留坐标字符串。
 * @param lat 要匹配的纬度。
 * @param lon 要匹配的经度。
 * @return 如果找到有效缓存记录，则返回组装好的 LocationItem；否则返回 nullopt。
 */
std::optional<mimage::models::LocationItem> LocationRepository::Lookup(double lat, double lon)
{
    if (!m_db ||
        !std::isfinite(lat) || !std::isfinite(lon) ||
        lat < -90.0 || lat > 90.0 ||
        lon < -180.0 || lon > 180.0 ||
        (std::abs(lat) <= 1e-6 && std::abs(lon) <= 1e-6)) {
        return std::nullopt;
    }

    const char* sql =
        "SELECT id, latitude, longitude, city, country, geohash FROM locations "
        "WHERE latitude > (?1 - 0.002) AND latitude < (?1 + 0.002) AND longitude > (?2 - 0.002) AND longitude < (?2 + 0.002) AND (ABS(latitude) > 0.000001 OR ABS(longitude) > 0.000001) "
        "ORDER BY ((latitude - ?1)*(latitude - ?1) + (longitude - ?2)*(longitude - ?2)) ASC";

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, sql, -1, &stmt, nullptr) != SQLITE_OK)
        return std::nullopt;

    sqlite3_bind_double(stmt, 1, lat);
    sqlite3_bind_double(stmt, 2, lon);

    std::optional<mimage::models::LocationItem> result;
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        mimage::models::LocationItem item;
        item.id        = sqlite3_column_int64(stmt, 0);
        item.latitude  = sqlite3_column_double(stmt, 1);
        item.longitude = sqlite3_column_double(stmt, 2);
        item.city      = SafeStr(stmt, 3);
        item.country   = SafeStr(stmt, 4);
        item.geohash   = SafeStr(stmt, 5);

        const bool blankCity = std::all_of(item.city.begin(), item.city.end(), [](unsigned char c) {
            return c == ' ' || c == '\t' || c == '\r' || c == '\n';
        });
        if (blankCity ||
            item.city == "Unknown" ||
            mimage::core::OfflineGeocoder::IsCoordinateString(item.city) ||
            mimage::core::OfflineGeocoder::IsCoordinateString(item.displayName())) {
            continue;
        }

        result = std::move(item);
        break;
    }

    sqlite3_finalize(stmt);
    return result;
}

/**
 * @brief 插入一条地理位置记录到缓存表中；如果存在主键冲突，将替换原有记录。
 *        如果传入对象的 geohash 字段为空，将在插入前自动进行编码计算（精度为 4）。
 * @param loc 将要插入的地理位置数据对象。
 * @return 插入执行成功返回 true。
 */
bool LocationRepository::Insert(const mimage::models::LocationItem& loc)
{
    if (!m_db) {
        return false;
    }

    std::string gh = loc.geohash.empty() ? EncodeGeohash(loc.latitude, loc.longitude, 4) : loc.geohash;

    const char* sql =
        "INSERT OR REPLACE INTO locations (latitude, longitude, city, country, geohash) "
        "VALUES (?, ?, ?, ?, ?)";

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, sql, -1, &stmt, nullptr) != SQLITE_OK)
        return false;

    const bool ok =
        sqlite3_bind_double(stmt, 1, loc.latitude) == SQLITE_OK &&
        sqlite3_bind_double(stmt, 2, loc.longitude) == SQLITE_OK &&
        sqlite3_bind_text(stmt,   3, loc.city.c_str(),    static_cast<int>(loc.city.size()),    SQLITE_TRANSIENT) == SQLITE_OK &&
        sqlite3_bind_text(stmt,   4, loc.country.c_str(), static_cast<int>(loc.country.size()), SQLITE_TRANSIENT) == SQLITE_OK &&
        sqlite3_bind_text(stmt,   5, gh.c_str(),          static_cast<int>(gh.size()),          SQLITE_TRANSIENT) == SQLITE_OK &&
        sqlite3_step(stmt) == SQLITE_DONE;
    sqlite3_finalize(stmt);
    return ok;
}

int LocationRepository::InsertBatch(const std::vector<mimage::models::LocationItem>& items)
{
    if (!m_db || items.empty()) {
        return 0;
    }

    if (sqlite3_exec(m_db, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) != SQLITE_OK) {
        return 0;
    }

    const char* sql =
        "INSERT OR REPLACE INTO locations (latitude, longitude, city, country, geohash) "
        "VALUES (?, ?, ?, ?, ?)";

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, sql, -1, &stmt, nullptr) != SQLITE_OK) {
        sqlite3_exec(m_db, "ROLLBACK", nullptr, nullptr, nullptr);
        return 0;
    }

    int inserted = 0;
    bool ok = true;
    for (const auto& loc : items) {
        const std::string gh = loc.geohash.empty()
            ? EncodeGeohash(loc.latitude, loc.longitude, 4)
            : loc.geohash;

        sqlite3_reset(stmt);
        sqlite3_clear_bindings(stmt);
        if (sqlite3_bind_double(stmt, 1, loc.latitude) != SQLITE_OK ||
            sqlite3_bind_double(stmt, 2, loc.longitude) != SQLITE_OK ||
            sqlite3_bind_text(stmt, 3, loc.city.c_str(), static_cast<int>(loc.city.size()), SQLITE_TRANSIENT) != SQLITE_OK ||
            sqlite3_bind_text(stmt, 4, loc.country.c_str(), static_cast<int>(loc.country.size()), SQLITE_TRANSIENT) != SQLITE_OK ||
            sqlite3_bind_text(stmt, 5, gh.c_str(), static_cast<int>(gh.size()), SQLITE_TRANSIENT) != SQLITE_OK ||
            sqlite3_step(stmt) != SQLITE_DONE) {
            ok = false;
            break;
        }
        inserted += sqlite3_changes(m_db);
    }

    sqlite3_finalize(stmt);
    if (!ok || sqlite3_exec(m_db, "COMMIT", nullptr, nullptr, nullptr) != SQLITE_OK) {
        sqlite3_exec(m_db, "ROLLBACK", nullptr, nullptr, nullptr);
        return 0;
    }
    return inserted;
}

/**
 * @brief 通过查询 images 数据库表，找出所有含有有效 GPS 坐标（排除 (0,0) 等无效数据）
 *        的图片，并依据坐标（保留四位小数）及其对应的地理位置名称进行分组，统计每组照片的数量。
 * @return 排序后的位置和数量统计集合。
 */
std::vector<mimage::models::LocationItem> LocationRepository::GetAllWithImageCount()
{
    const char* sql =
        "SELECT "
        "  MIN(id) AS id, "
        "  ROUND(gps_latitude, 4) AS latitude, "
        "  ROUND(gps_longitude, 4) AS longitude, "
        "  COALESCE(NULLIF(location_name, ''), "
        "           printf('%.4f,%.4f', ROUND(gps_latitude, 4), ROUND(gps_longitude, 4))) AS display_name, "
        "  '' AS country, "
        "  '' AS geohash, "
        "  COUNT(*) AS image_count "
        "FROM images "
        "WHERE gps_latitude IS NOT NULL "
        "  AND gps_longitude IS NOT NULL "
        "  AND (ABS(gps_latitude) > 0.000001 OR ABS(gps_longitude) > 0.000001) "
        "GROUP BY ROUND(gps_latitude, 4), ROUND(gps_longitude, 4), display_name "
        "ORDER BY image_count DESC, display_name";

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, sql, -1, &stmt, nullptr) != SQLITE_OK)
        return {};

    std::vector<mimage::models::LocationItem> results;
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        mimage::models::LocationItem item;
        item.id         = sqlite3_column_int64(stmt, 0);
        item.latitude   = sqlite3_column_double(stmt, 1);
        item.longitude  = sqlite3_column_double(stmt, 2);
        item.city       = SafeStr(stmt, 3);
        item.country    = SafeStr(stmt, 4);
        item.geohash    = SafeStr(stmt, 5);
        item.imageCount = sqlite3_column_int(stmt, 6);
        results.push_back(std::move(item));
    }

    sqlite3_finalize(stmt);
    return results;
}

namespace {

bool IsValidNonZeroCoordinate(double lat, double lon) noexcept
{
    return std::isfinite(lat) && std::isfinite(lon) &&
        lat >= -90.0 && lat <= 90.0 &&
        lon >= -180.0 && lon <= 180.0 &&
        (std::abs(lat) > 1e-6 || std::abs(lon) > 1e-6);
}

} // namespace

GeocodeBackfillCoordinator::~GeocodeBackfillCoordinator()
{
    Stop();
}

void GeocodeBackfillCoordinator::Reset()
{
    Stop();
    std::lock_guard<std::mutex> lock(m_mutex);
    m_stopped = false;
    m_stopping.store(false, std::memory_order_release);
}

void GeocodeBackfillCoordinator::Stop()
{
    m_stopping.store(true, std::memory_order_release);
    std::thread threadToJoin;
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        m_stopped = true;
        m_cv.wait(lock, [this]() { return !m_starting; });
        threadToJoin = std::move(m_thread);
    }
    if (threadToJoin.joinable()) {
        threadToJoin.join();
    }
}

std::optional<std::string> ResolveAndCacheCoordinateLocation(
    double lat,
    double lon,
    LocationRepository& locRepo,
    const core::OfflineGeocoder& geocoder,
    std::vector<models::LocationItem>* pendingCacheInserts)
{
    if (!IsValidNonZeroCoordinate(lat, lon)) {
        return std::nullopt;
    }

    if (const auto cached = locRepo.Lookup(lat, lon); cached.has_value()) {
        std::string cachedName = cached->displayName();
        if (!cachedName.empty() &&
            cachedName != "Unknown" &&
            !core::OfflineGeocoder::IsCoordinateString(cachedName)) {
            return cachedName;
        }
    }

    if (pendingCacheInserts) {
        for (auto it = pendingCacheInserts->rbegin(); it != pendingCacheInserts->rend(); ++it) {
            if (std::abs(it->latitude - lat) < 0.002 &&
                std::abs(it->longitude - lon) < 0.002) {
                std::string pendingName = it->displayName();
                if (!pendingName.empty() &&
                    pendingName != "Unknown" &&
                    !core::OfflineGeocoder::IsCoordinateString(pendingName)) {
                    return pendingName;
                }
            }
        }
    }

    const auto geo = geocoder.ReverseGeocode(lat, lon);
    if (!geo.has_value() || geo->displayName.empty()) {
        return std::nullopt;
    }

    models::LocationItem item{
        0,
        lat,
        lon,
        geo->isChina ? geo->displayName : geo->city,
        geo->isChina ? std::string{} : geo->country,
        "",
        0
    };
    if (pendingCacheInserts) {
        pendingCacheInserts->push_back(std::move(item));
    } else {
        (void)locRepo.Insert(item);
    }
    return geo->displayName;
}

std::string ResolveOrFormatLocation(
    double lat,
    double lon,
    LocationRepository* locRepo,
    const core::OfflineGeocoder& geocoder,
    bool enableOfflineGeocoding)
{
    if (!IsValidNonZeroCoordinate(lat, lon)) {
        return {};
    }

    if (enableOfflineGeocoding) {
        if (locRepo) {
            if (auto resolved = ResolveAndCacheCoordinateLocation(lat, lon, *locRepo, geocoder, nullptr)) {
                return *resolved;
            }
        } else if (auto geo = geocoder.ReverseGeocode(lat, lon);
                   geo.has_value() && !geo->displayName.empty()) {
            return geo->displayName;
        }
    }

    return std::format("{:.4f},{:.4f}", lat, lon);
}

GeocodeBackfillSummary BackfillPendingLocations(
    sqlite3* writeDb,
    const core::OfflineGeocoder& geocoder,
    const std::atomic<bool>& stopping,
    int batchSize)
{
    GeocodeBackfillSummary summary;
    if (!writeDb || !geocoder.IsAvailable() || stopping.load(std::memory_order_acquire)) {
        return summary;
    }

    const int targetBatchSize = std::clamp(batchSize, 1, 2000);
    ImageRepository imageRepo(writeDb);
    LocationRepository locRepo(writeDb);

    struct QuantizedCoord {
        int64_t latE4 = 0;
        int64_t lonE4 = 0;
        bool operator==(const QuantizedCoord&) const = default;
    };
    struct QuantizedCoordHash {
        size_t operator()(const QuantizedCoord& c) const noexcept {
            const size_t h1 = std::hash<int64_t>{}(c.latE4);
            const size_t h2 = std::hash<int64_t>{}(c.lonE4);
            return h1 ^ (h2 + 0x9e3779b97f4a7c15ULL + (h1 << 6) + (h1 >> 2));
        }
    };
    std::unordered_map<QuantizedCoord, std::optional<std::string>, QuantizedCoordHash> localCache;

    int64_t afterId = 0;
    while (!stopping.load(std::memory_order_acquire)) {
        const auto rows = imageRepo.GetPendingGeocodeRows(afterId, targetBatchSize);
        if (rows.empty()) {
            break;
        }
        afterId = rows.back().id;

        std::vector<models::LocationItem> pendingCacheInserts;
        std::vector<std::pair<int64_t, std::string>> updates;
        updates.reserve(rows.size());
        int batchScanned = 0;

        for (const auto& row : rows) {
            if (stopping.load(std::memory_order_acquire)) {
                break;
            }
            ++batchScanned;

            if (!IsValidNonZeroCoordinate(row.latitude, row.longitude)) {
                continue;
            }

            const QuantizedCoord key{
                static_cast<int64_t>(std::llround(row.latitude * 10000.0)),
                static_cast<int64_t>(std::llround(row.longitude * 10000.0))
            };
            std::optional<std::string> resolved;
            if (const auto it = localCache.find(key); it != localCache.end()) {
                resolved = it->second;
            } else {
                resolved = ResolveAndCacheCoordinateLocation(
                    row.latitude,
                    row.longitude,
                    locRepo,
                    geocoder,
                    &pendingCacheInserts);
                localCache.emplace(key, resolved);
            }

            if (resolved.has_value() && !resolved->empty()) {
                updates.emplace_back(row.id, *resolved);
            }
        }

        if (stopping.load(std::memory_order_acquire)) {
            break;
        }

        summary.scanned += batchScanned;
        if (!pendingCacheInserts.empty()) {
            if (locRepo.InsertBatch(pendingCacheInserts) <= 0) {
                ++summary.cacheFailedBatches;
                core::DiagnosticLog::Write(
                    "GEO",
                    "backfill cache batch insert failed count=" + std::to_string(pendingCacheInserts.size()));
            }
        }
        if (!updates.empty()) {
            const int batchUpdated = imageRepo.UpdateLocationsBatch(updates);
            if (batchUpdated <= 0) {
                summary.failedUpdates += static_cast<int>(updates.size());
                core::DiagnosticLog::Write(
                    "GEO",
                    "backfill image batch update failed count=" + std::to_string(updates.size()));
            } else if (batchUpdated == static_cast<int>(updates.size())) {
                summary.updated += batchUpdated;
                summary.updatedIds.reserve(summary.updatedIds.size() + updates.size());
                for (const auto& update : updates) {
                    summary.updatedIds.push_back(update.first);
                }
            } else {
                summary.updated += batchUpdated;
                summary.failedUpdates += static_cast<int>(updates.size()) - batchUpdated;
                sqlite3_stmt* existsStmt = nullptr;
                if (sqlite3_prepare_v2(writeDb, "SELECT 1 FROM images WHERE id = ?", -1, &existsStmt, nullptr) == SQLITE_OK) {
                    summary.updatedIds.reserve(summary.updatedIds.size() + static_cast<size_t>(batchUpdated));
                    for (const auto& update : updates) {
                        sqlite3_reset(existsStmt);
                        sqlite3_clear_bindings(existsStmt);
                        if (sqlite3_bind_int64(existsStmt, 1, update.first) == SQLITE_OK &&
                            sqlite3_step(existsStmt) == SQLITE_ROW) {
                            summary.updatedIds.push_back(update.first);
                        }
                    }
                    sqlite3_finalize(existsStmt);
                } else {
                    for (const auto& update : updates) {
                        summary.updatedIds.push_back(update.first);
                    }
                }
            }
        }
    }

    return summary;
}

} // namespace mimage::data
