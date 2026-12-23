// [主要功能]: 图片相关数据的 SQLite 存取实现
#include "pch.h"
#include "ImageRepository.h"
#include "SqliteHelpers.h"
#include "PhotoSearch.h"
#include "Core/OfflineGeocoder.h"
#include <cctype>
#include <cstring>
#include <cmath>
#include <unordered_map>
#include <algorithm>

namespace mimage::data {

static const char* kSelectColumns =
    "SELECT id, file_path, filename, file_size, file_hash, "
    "width, height, date_taken, date_added, camera_model, lens, "
    "focal_length, exposure_time, iso, aperture, "
    "gps_latitude, gps_longitude, location_name, thumbnail_path, "
    "favorite, modified_at, orientation, dominant_color FROM images";

// OPT-18 / ARCH-01-A 两阶段水合轻量网格列（解耦 camera_model, lens, focal_length, exposure_time, iso, aperture, gps, location 等重型字段）
static const char* kGridSelectColumns =
    "SELECT id, file_path, filename, file_size, "
    "width, height, date_taken, date_added, thumbnail_path, "
    "favorite, modified_at, orientation, dominant_color FROM images";

namespace {
std::string NextMonthBucketKey(const std::string& bucketKey) {
    if (bucketKey.size() == 7 && bucketKey[4] == '-') {
        try {
            int year = std::stoi(bucketKey.substr(0, 4));
            int month = std::stoi(bucketKey.substr(5, 2));
            if (month >= 12) {
                year++;
                month = 1;
            } else {
                month++;
            }
            char buf[16];
            snprintf(buf, sizeof(buf), "%04d-%02d", year, month);
            return std::string(buf);
        } catch (...) {}
    }
    return bucketKey + "\xFF";
}
}

std::vector<std::string> ImageRepository::ResolveOverseasLocationAliases(std::string_view term) {
    term = core::detail::TrimAscii(term);
    if (search::CountUtf8CodePoints(term) < 2) {
        return {};
    }
    const bool hasNonAscii = std::any_of(term.begin(), term.end(), [](unsigned char ch) {
        return (ch & 0x80) != 0;
    });
    if (!hasNonAscii ||
        core::OfflineGeocoder::IsCoordinateString(term) ||
        !core::OfflineGeocoder::Instance().IsAvailable()) {
        return {};
    }

    std::vector<std::string> aliases;
    std::unordered_set<std::string> seen;
    for (const auto& candidate : search::ExpandLocationTerms(term)) {
        if (search::CountUtf8CodePoints(candidate) < 2) {
            continue;
        }
        const std::string joined = core::OfflineGeocoder::Instance().FindGlobalAliases(candidate);
        if (joined.empty()) {
            continue;
        }
        size_t pos = 0;
        while (pos <= joined.size()) {
            const size_t comma = joined.find(',', pos);
            const std::string_view part = comma == std::string::npos
                ? std::string_view(joined).substr(pos)
                : std::string_view(joined).substr(pos, comma - pos);
            const std::string_view trimmed = core::detail::TrimAscii(part);
            if (!trimmed.empty()) {
                std::string aliasStr(trimmed);
                if (seen.insert(aliasStr).second) {
                    aliases.push_back(std::move(aliasStr));
                }
            }
            if (comma == std::string::npos) {
                break;
            }
            pos = comma + 1;
        }
    }
    return aliases;
}

/**
 * @brief 辅助方法，将当前读取到的 SQLite 结果集中一行的 20 多列数据解析组装为 ImageItem 实体对象。
 * @param stmt 已成功执行步进（step）操作并指向有效数据行的预处理语句。
 * @return 组装完成的 ImageItem 图片记录对象。
 */
mimage::models::ImageItem ImageRepository::RowToItem(sqlite3_stmt* stmt)
{
    mimage::models::ImageItem item;
    item.id           = sqlite3_column_int64(stmt, 0);
    item.filePath     = SafeStr(stmt, 1);
    item.filename     = SafeStr(stmt, 2);
    item.fileSize     = sqlite3_column_int64(stmt, 3);
    item.fileHash     = SafeStr(stmt, 4);
    item.width        = sqlite3_column_int(stmt, 5);
    item.height       = sqlite3_column_int(stmt, 6);
    item.dateTaken    = SafeStr(stmt, 7);
    item.dateAdded    = SafeStr(stmt, 8);
    item.cameraModel  = SafeStr(stmt, 9);
    item.lens         = SafeStr(stmt, 10);
    item.focalLength  = SafeStr(stmt, 11);
    item.exposureTime = SafeStr(stmt, 12);
    item.iso          = sqlite3_column_int(stmt, 13);
    item.aperture     = SafeStr(stmt, 14);
    item.gpsLatitude  = sqlite3_column_double(stmt, 15);
    item.gpsLongitude = sqlite3_column_double(stmt, 16);
    item.locationName = SafeStr(stmt, 17);
    item.thumbnailPath= SafeStr(stmt, 18);
    item.favorite     = sqlite3_column_int(stmt, 19) != 0;
    item.modifiedAt   = SafeStr(stmt, 20);
    item.orientation  = sqlite3_column_int(stmt, 21);
    item.dominantColor = static_cast<uint32_t>(sqlite3_column_int64(stmt, 22));
    item.detailsHydrated = true;
    return item;
}

/**
 * @brief 辅助方法，将传入的 ImageItem 实体的数据分别绑定至 SQLite 预处理语句的 1 至 21 号占位符中（不含主键 id）。
 * @param stmt 已预编译但尚未执行的 INSERT 或 UPDATE 预处理语句。
 * @param item 准备插入或更新的图片实体。
 */
mimage::models::ImageItem ImageRepository::RowToGridItem(sqlite3_stmt* stmt)
{
    mimage::models::ImageItem item;
    item.id            = sqlite3_column_int64(stmt, 0);
    item.filePath      = SafeStr(stmt, 1);
    item.filename      = SafeStr(stmt, 2);
    item.fileSize      = sqlite3_column_int64(stmt, 3);
    item.width         = sqlite3_column_int(stmt, 4);
    item.height        = sqlite3_column_int(stmt, 5);
    item.dateTaken     = SafeStr(stmt, 6);
    item.dateAdded     = SafeStr(stmt, 7);
    item.thumbnailPath = SafeStr(stmt, 8);
    item.favorite      = sqlite3_column_int(stmt, 9) != 0;
    item.modifiedAt    = SafeStr(stmt, 10);
    item.orientation   = sqlite3_column_int(stmt, 11);
    item.dominantColor = static_cast<uint32_t>(sqlite3_column_int64(stmt, 12));
    item.detailsHydrated = false;
    return item;
}

void ImageRepository::BindItem(sqlite3_stmt* stmt, const mimage::models::ImageItem& item)
{
    sqlite3_bind_text(stmt,  1,  item.filePath.c_str(),      -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt,  2,  item.filename.c_str(),      -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt, 3,  item.fileSize);
    sqlite3_bind_text(stmt,  4,  item.fileHash.c_str(),      -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(stmt,   5,  item.width);
    sqlite3_bind_int(stmt,   6,  item.height);
    sqlite3_bind_text(stmt,  7,  item.dateTaken.c_str(),     -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt,  8,  item.dateAdded.c_str(),     -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt,  9,  item.cameraModel.c_str(),   -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt,  10, item.lens.c_str(),          -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt,  11, item.focalLength.c_str(),   -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt,  12, item.exposureTime.c_str(),  -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(stmt,   13, item.iso);
    sqlite3_bind_text(stmt,  14, item.aperture.c_str(),      -1, SQLITE_TRANSIENT);
    sqlite3_bind_double(stmt,15, item.gpsLatitude);
    sqlite3_bind_double(stmt,16, item.gpsLongitude);
    sqlite3_bind_text(stmt,  17, item.locationName.c_str(),  -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt,  18, item.thumbnailPath.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(stmt,   19, item.favorite ? 1 : 0);
    sqlite3_bind_text(stmt,  20, item.modifiedAt.c_str(),    -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(stmt,   21, item.orientation);
    sqlite3_bind_int64(stmt, 22, item.dominantColor);
}

/**
 * @brief 根据指定的图片主键 ID，从 images 数据表中精确查找对应的唯一图片记录。
 * @param id 目标图片主键 ID。
 * @return 如果找到记录则返回对应的可选实体对象，否则返回 nullopt。
 */
std::optional<mimage::models::ImageItem> ImageRepository::GetById(int64_t id)
{
    std::string sql = std::string(kSelectColumns) + " WHERE id = ?";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK)
        return std::nullopt;

    sqlite3_bind_int64(stmt, 1, id);

    std::optional<mimage::models::ImageItem> result;
    if (sqlite3_step(stmt) == SQLITE_ROW)
        result = RowToItem(stmt);

    sqlite3_finalize(stmt);
    return result;
}

/**
 * @brief 根据指定的绝对文件路径，从 images 数据表中精确查找对应的图片记录。
 * @param path 目标图片的文件绝对路径。
 * @return 如果找到记录则返回对应的可选实体对象，否则返回 nullopt。
 */
std::optional<mimage::models::ImageItem> ImageRepository::GetByPath(const std::string& path)
{
    std::string sql = std::string(kSelectColumns) + " WHERE file_path = ?";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK)
        return std::nullopt;

    sqlite3_bind_text(stmt, 1, path.c_str(), -1, SQLITE_TRANSIENT);

    std::optional<mimage::models::ImageItem> result;
    if (sqlite3_step(stmt) == SQLITE_ROW)
        result = RowToItem(stmt);

    sqlite3_finalize(stmt);
    return result;
}

std::optional<mimage::models::ImageItem> ImageRepository::GetByHash(const std::string& fileHash)
{
    if (!m_db || fileHash.empty()) {
        return std::nullopt;
    }

    std::string sql = std::string(kSelectColumns) + " WHERE file_hash = ? ORDER BY id ASC LIMIT 1";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) {
        return std::nullopt;
    }

    sqlite3_bind_text(stmt, 1, fileHash.c_str(), -1, SQLITE_TRANSIENT);

    std::optional<mimage::models::ImageItem> result;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        result = RowToItem(stmt);
    }

    sqlite3_finalize(stmt);
    return result;
}

bool ImageRepository::HasDuplicateHash(const std::string& fileHash)
{
    if (fileHash.empty()) return false;
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(
            m_db,
            "SELECT 1 FROM images WHERE file_hash = ? LIMIT 1",
            -1,
            &stmt,
            nullptr) != SQLITE_OK) {
        return false;
    }
    sqlite3_bind_text(stmt, 1, fileHash.c_str(), -1, SQLITE_TRANSIENT);
    const bool found = (sqlite3_step(stmt) == SQLITE_ROW);
    sqlite3_finalize(stmt);
    return found;
}

std::vector<std::pair<int64_t, std::string>> ImageRepository::GetUnhashedPathsBySize(int64_t fileSize)
{
    if (fileSize <= 0) return {};
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(
            m_db,
            "SELECT id, file_path FROM images WHERE file_size = ? AND (file_hash IS NULL OR file_hash = '')",
            -1,
            &stmt,
            nullptr) != SQLITE_OK) {
        return {};
    }
    sqlite3_bind_int64(stmt, 1, fileSize);
    std::vector<std::pair<int64_t, std::string>> rows;
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        int64_t id = sqlite3_column_int64(stmt, 0);
        std::string path = SafeStr(stmt, 1);
        if (id > 0 && !path.empty()) {
            rows.emplace_back(id, std::move(path));
        }
    }
    sqlite3_finalize(stmt);
    return rows;
}

bool ImageRepository::UpdateFileHash(int64_t id, const std::string& fileHash)
{
    if (id <= 0 || fileHash.empty()) return false;
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(
            m_db,
            "UPDATE images SET file_hash = ? WHERE id = ?",
            -1,
            &stmt,
            nullptr) != SQLITE_OK) {
        return false;
    }
    sqlite3_bind_text(stmt, 1, fileHash.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt, 2, id);
    const bool ok = (sqlite3_step(stmt) == SQLITE_DONE);
    sqlite3_finalize(stmt);
    return ok;
}

/**
 * @brief 在给定的默认排序规则下，计算出指定文件路径所在的图片记录在全库图片列表中的精确位置（第几个）。
 *        常用于在浏览所有图片时，定位到某一张图在视图中的确切序号。
 * @param path 需要定位的文件路径。
 * @param ascending 当前列表是否为升序排序（默认为降序 false）。
 * @return 对应的零基索引，没找到则返回 -1。
 */
int ImageRepository::GetPositionByPath(const std::string& path, bool ascending)
{
    std::string comparator = ascending
        ? "(images.sort_time < target.sort_key OR (images.sort_time = target.sort_key AND images.id < target.id))"
        : "(images.sort_time > target.sort_key OR (images.sort_time = target.sort_key AND images.id > target.id))";

    std::string sql =
        "WITH target AS ("
        " SELECT id, sort_time AS sort_key FROM images WHERE file_path = ?"
        ")"
        " SELECT COUNT(*) FROM images, target WHERE " + comparator;

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) {
        return -1;
    }

    sqlite3_bind_text(stmt, 1, path.c_str(), -1, SQLITE_TRANSIENT);

    int position = -1;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        position = sqlite3_column_int(stmt, 0);
    }

    sqlite3_finalize(stmt);
    return position;
}

/**
 * @brief 获取所有图片的分页列表，按特定时间戳（优先顺序为：修改时间、拍摄时间、添加时间，最后为文件名）排序。
 * @param limit 请求加载的最大图片数量。
 * @param offset 查询的起始偏移位置。
 * @param ascending 排序方式标志（true 升序，false 降序）。
 * @return 返回查询所得到的图片对象数组集合。
 */
std::vector<mimage::models::ImageItem> ImageRepository::GetAll(int limit, int offset, bool ascending)
{
    std::string sql = std::string(kGridSelectColumns) +
        " ORDER BY sort_time " +
        (ascending ? "ASC" : "DESC") +
        ", id " +
        (ascending ? "ASC" : "DESC") +
        " LIMIT ? OFFSET ?";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK)
        return {};

    sqlite3_bind_int(stmt, 1, limit);
    sqlite3_bind_int(stmt, 2, offset);

    std::vector<mimage::models::ImageItem> results;
    while (sqlite3_step(stmt) == SQLITE_ROW)
        results.push_back(RowToGridItem(stmt));

    sqlite3_finalize(stmt);
    return results;
}

std::vector<mimage::models::TimelineBucket> ImageRepository::GetTimelineBuckets(bool ascending)
{
    std::string sql =
        "SELECT substr(sort_time, 1, 7) AS bucket_key, COUNT(*) AS bucket_count "
        "FROM images "
        "WHERE sort_time IS NOT NULL AND sort_time <> '' "
        "GROUP BY bucket_key "
        "ORDER BY bucket_key " + std::string(ascending ? "ASC" : "DESC");

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) {
        return {};
    }

    std::vector<mimage::models::TimelineBucket> buckets;
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        mimage::models::TimelineBucket bucket;
        bucket.key = SafeStr(stmt, 0);
        if (bucket.key.empty()) {
            bucket.key = "unknown";
        }
        bucket.count = sqlite3_column_int(stmt, 1);
        if (bucket.count > 0) {
            buckets.push_back(std::move(bucket));
        }
    }

    sqlite3_finalize(stmt);
    return buckets;
}

std::vector<mimage::models::ImageItem> ImageRepository::GetImagesByTimelineBucket(
    const std::string& bucketKey,
    int limit,
    int offsetInBucket,
    bool ascending)
{
    if (bucketKey.empty()) {
        return {};
    }

    std::string sql;
    sqlite3_stmt* stmt = nullptr;
    if (bucketKey == "unknown") {
        sql = std::string(kGridSelectColumns) +
            " WHERE (sort_time IS NULL OR sort_time = '')"
            " ORDER BY id " + (ascending ? "ASC" : "DESC") +
            " LIMIT ? OFFSET ?";
        if (sqlite3_prepare_v2(m_db, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) {
            return {};
        }
        sqlite3_bind_int(stmt, 1, std::max(1, limit));
        sqlite3_bind_int(stmt, 2, std::max(0, offsetInBucket));
    } else {
        std::string nextKey = NextMonthBucketKey(bucketKey);
        sql = std::string(kGridSelectColumns) +
            " WHERE sort_time >= ? AND sort_time < ?"
            " ORDER BY sort_time " + (ascending ? "ASC" : "DESC") +
            ", id " + (ascending ? "ASC" : "DESC") +
            " LIMIT ? OFFSET ?";
        if (sqlite3_prepare_v2(m_db, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) {
            return {};
        }
        sqlite3_bind_text(stmt, 1, bucketKey.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 2, nextKey.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(stmt, 3, std::max(1, limit));
        sqlite3_bind_int(stmt, 4, std::max(0, offsetInBucket));
    }

    std::vector<mimage::models::ImageItem> results;
    results.reserve(static_cast<size_t>(std::max(1, limit)));
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        results.push_back(RowToGridItem(stmt));
    }

    sqlite3_finalize(stmt);
    return results;
}

std::vector<mimage::models::ImageItem> ImageRepository::GetAfterCursor(
    int limit,
    const std::string& sortKey,
    int64_t id,
    bool ascending)
{
    const char* comparator = ascending ? ">" : "<";
    std::string sql = std::string(kGridSelectColumns) +
        " WHERE (sort_time, id) " + comparator + " (?, ?)"
        " ORDER BY sort_time " + (ascending ? "ASC" : "DESC") +
        ", id " + (ascending ? "ASC" : "DESC") +
        " LIMIT ?";

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) {
        return {};
    }

    sqlite3_bind_text(stmt, 1, sortKey.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt, 2, id);
    sqlite3_bind_int(stmt, 3, std::max(1, limit));

    std::vector<mimage::models::ImageItem> results;
    results.reserve(static_cast<size_t>(std::max(1, limit)));
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        results.push_back(RowToGridItem(stmt));
    }
    sqlite3_finalize(stmt);
    return results;
}

std::vector<mimage::models::ImageItem> ImageRepository::GetMaintenanceBatch(
    int64_t afterId,
    int limit)
{
    std::string sql = std::string(kSelectColumns) +
        " WHERE images.id > ?"
        " ORDER BY images.id ASC"
        " LIMIT ?";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) {
        return {};
    }

    sqlite3_bind_int64(stmt, 1, afterId);
    sqlite3_bind_int(stmt, 2, std::max(1, limit));

    std::vector<mimage::models::ImageItem> results;
    results.reserve(static_cast<size_t>(std::max(1, limit)));
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        results.push_back(RowToItem(stmt));
    }

    sqlite3_finalize(stmt);
    return results;
}

/**
 * @brief 根据给定的相册 ID，分页查询属于该相册的所有图片。
 *        通过 INNER JOIN 连接 album_images 表进行关联查询。
 * @param albumId 目标相册 ID。
 * @param limit 限制的最大返回结果数。
 * @param offset 查询偏移位置。
 * @param ascending 是否采用升序排版。
 * @return 属于该相册的图片列表。
 */
std::vector<mimage::models::ImageItem> ImageRepository::GetByAlbum(
    int64_t albumId,
    int limit,
    int offset,
    bool ascending)
{
    std::string sql = std::string(kGridSelectColumns) +
        " INNER JOIN album_images ai ON images.id = ai.image_id"
        " WHERE ai.album_id = ?"
        " ORDER BY images.sort_time " +
        (ascending ? "ASC" : "DESC") +
        ", images.id " +
        (ascending ? "ASC" : "DESC") +
        " LIMIT ? OFFSET ?";

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK)
        return {};

    sqlite3_bind_int64(stmt, 1, albumId);
    sqlite3_bind_int(stmt, 2, limit);
    sqlite3_bind_int(stmt, 3, offset);

    std::vector<mimage::models::ImageItem> results;
    while (sqlite3_step(stmt) == SQLITE_ROW)
        results.push_back(RowToGridItem(stmt));

    sqlite3_finalize(stmt);
    return results;
}

std::vector<mimage::models::ImageItem> ImageRepository::GetByAlbumAfterCursor(
    int64_t albumId,
    int limit,
    const std::string& sortKey,
    int64_t id,
    bool ascending)
{
    const char* comparator = ascending ? ">" : "<";
    std::string sql = std::string(kGridSelectColumns) +
        " INNER JOIN album_images ai ON images.id = ai.image_id"
        " WHERE ai.album_id = ? AND (images.sort_time, images.id) " +
        comparator + " (?, ?)"
        " ORDER BY images.sort_time " + (ascending ? "ASC" : "DESC") +
        ", images.id " + (ascending ? "ASC" : "DESC") +
        " LIMIT ?";

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) {
        return {};
    }

    sqlite3_bind_int64(stmt, 1, albumId);
    sqlite3_bind_text(stmt, 2, sortKey.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt, 3, id);
    sqlite3_bind_int(stmt, 4, std::max(1, limit));

    std::vector<mimage::models::ImageItem> results;
    results.reserve(static_cast<size_t>(std::max(1, limit)));
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        results.push_back(RowToGridItem(stmt));
    }
    sqlite3_finalize(stmt);
    return results;
}

// ---------------------------------------------------------------------------
// GetByLocation
// ---------------------------------------------------------------------------
/**
 * @brief 查询匹配某一特定地理位置名称（如城市、国家名称）的所有图片集合，按拍摄时间降序排列。
 * @param location 需要匹配的地理位置字符串名。
 * @return 匹配到该位置字符串的图片数组。
 */
std::vector<mimage::models::ImageItem> ImageRepository::GetByLocation(const std::string& location)
{
    std::string sql = std::string(kSelectColumns) + " WHERE location_name = ? ORDER BY " + dates::CaptureOrderSql();
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK)
        return {};

    sqlite3_bind_text(stmt, 1, location.c_str(), -1, SQLITE_TRANSIENT);

    std::vector<mimage::models::ImageItem> results;
    while (sqlite3_step(stmt) == SQLITE_ROW)
        results.push_back(RowToItem(stmt));

    sqlite3_finalize(stmt);
    return results;
}

/**
 * @brief 基于指定的中心 GPS 经纬度及允许误差范围（容差）搜索附近的图片记录。
 * @param latitude 中心点纬度。
 * @param longitude 中心点经度。
 * @param tolerance 允许偏差的坐标范围值（默认为 0.0001）。
 * @return 位于附近坐标范围内的图片集合。
 */
std::vector<mimage::models::ImageItem> ImageRepository::GetByGpsCoordinate(
    double latitude,
    double longitude,
    double tolerance)
{
    std::string sql = std::string(kSelectColumns) +
        " WHERE ABS(gps_latitude - ?) <= ?"
        " AND ABS(gps_longitude - ?) <= ?"
        " ORDER BY " + dates::CaptureOrderSql();

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK)
        return {};

    sqlite3_bind_double(stmt, 1, latitude);
    sqlite3_bind_double(stmt, 2, tolerance);
    sqlite3_bind_double(stmt, 3, longitude);
    sqlite3_bind_double(stmt, 4, tolerance);

    std::vector<mimage::models::ImageItem> results;
    while (sqlite3_step(stmt) == SQLITE_ROW)
        results.push_back(RowToItem(stmt));

    sqlite3_finalize(stmt);
    return results;
}

/**
 * @brief 提取拥有有效 GPS 坐标记录（坐标值均不为空且大于默认死值）的所有图片列表。
 * @param limit 获取图片的数量上限。
 * @return 包含合法 GPS 位置信息的所有图片。
 */
std::vector<mimage::models::ImageItem> ImageRepository::GetWithGps(int limit)
{
    std::string sql = std::string(kSelectColumns) +
        " WHERE gps_latitude IS NOT NULL"
        " AND gps_longitude IS NOT NULL"
        " AND (ABS(gps_latitude) > 0.000001 OR ABS(gps_longitude) > 0.000001)"
        " ORDER BY " + dates::CaptureOrderSql() + " LIMIT ?";

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK)
        return {};

    sqlite3_bind_int(stmt, 1, limit);

    std::vector<mimage::models::ImageItem> results;
    while (sqlite3_step(stmt) == SQLITE_ROW)
        results.push_back(RowToItem(stmt));

    sqlite3_finalize(stmt);
    return results;
}

/**
 * @brief 查询并筛选出位置坐标位于所给经纬度边界框（Bounding Box）内的图片集合。
 * @param minLatitude 纬度范围下限。
 * @param maxLatitude 纬度范围上限。
 * @param minLongitude 经度范围下限。
 * @param maxLongitude 经度范围上限。
 * @param limit 最大返回条数。
 * @return 落入该边界框范围的图片列表。
 */
std::vector<mimage::models::ImageItem> ImageRepository::GetByGpsBounds(
    double minLatitude,
    double maxLatitude,
    double minLongitude,
    double maxLongitude,
    int limit)
{
    std::string sql = std::string(kSelectColumns) +
        " WHERE gps_latitude BETWEEN ? AND ?"
        " AND gps_longitude BETWEEN ? AND ?"
        " ORDER BY " + dates::CaptureOrderSql() + " LIMIT ?";

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK)
        return {};

    sqlite3_bind_double(stmt, 1, minLatitude);
    sqlite3_bind_double(stmt, 2, maxLatitude);
    sqlite3_bind_double(stmt, 3, minLongitude);
    sqlite3_bind_double(stmt, 4, maxLongitude);
    sqlite3_bind_int(stmt, 5, limit);

    std::vector<mimage::models::ImageItem> results;
    while (sqlite3_step(stmt) == SQLITE_ROW)
        results.push_back(RowToItem(stmt));

    sqlite3_finalize(stmt);
    return results;
}

std::optional<std::array<double, 5>> ImageRepository::GetMapOverview(const std::string& locationFilter) {
    if (!m_db) return {};
    const auto locationPred = mimage::data::search::BuildLocationFilterPredicate(
        locationFilter, ResolveOverseasLocationAliases);
    std::string sql =
        "SELECT min(gps_longitude),min(gps_latitude),max(gps_longitude),max(gps_latitude),count(*) "
        "FROM images WHERE gps_latitude BETWEEN -90 AND 90 AND gps_longitude BETWEEN -180 AND 180 "
        "AND (ABS(gps_latitude)>0.000001 OR ABS(gps_longitude)>0.000001)";
    if (locationPred.sql != "1") {
        sql += " AND (" + locationPred.sql + ") ";
    }
    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(m_db, sql.c_str(), -1, &statement, nullptr) != SQLITE_OK) return {};
    int parameter = 1;
    for (const auto& value : locationPred.values) {
        sqlite3_bind_text(statement, parameter++, value.data(), static_cast<int>(value.size()), SQLITE_TRANSIENT);
    }
    std::optional<std::array<double, 5>> result;
    if (sqlite3_step(statement) == SQLITE_ROW && sqlite3_column_int64(statement, 4) > 0) {
        std::array<double, 5> values{};
        for (int index = 0; index < 5; ++index) values[static_cast<size_t>(index)] = sqlite3_column_double(statement, index);
        result = values;
    }
    sqlite3_finalize(statement);
    return result;
}

std::vector<mimage::models::ImageItem> ImageRepository::GetMapImages(
    const mimage::map::Viewport& viewport, int limit, const std::string& locationFilter) {
    if (!m_db) return {};
    const auto locationPred = mimage::data::search::BuildLocationFilterPredicate(
        locationFilter, ResolveOverseasLocationAliases);
    std::string sql = std::string(kSelectColumns) +
        " WHERE gps_latitude BETWEEN -90 AND 90 AND gps_longitude BETWEEN -180 AND 180 "
        "AND gps_latitude BETWEEN ? AND ? "
        "AND (ABS(gps_latitude)>0.000001 OR ABS(gps_longitude)>0.000001) ";
    if (!viewport.allLongitudes) sql += viewport.west <= viewport.east
        ? "AND gps_longitude BETWEEN ? AND ? "
        : "AND (gps_longitude>=? OR gps_longitude<=?) ";
    if (locationPred.sql != "1") {
        sql += "AND (" + locationPred.sql + ") ";
    }
    sql += "ORDER BY (gps_latitude-?)*(gps_latitude-?) + "
        "min(abs(gps_longitude-?),360-abs(gps_longitude-?))*"
        "min(abs(gps_longitude-?),360-abs(gps_longitude-?))*? ASC, " +
        dates::CaptureOrderSql() + " LIMIT ?";
    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(m_db, sql.c_str(), -1, &statement, nullptr) != SQLITE_OK) return {};
    int parameter = 1;
    sqlite3_bind_double(statement, parameter++, viewport.south);
    sqlite3_bind_double(statement, parameter++, viewport.north);
    if (!viewport.allLongitudes) {
        sqlite3_bind_double(statement, parameter++, viewport.west);
        sqlite3_bind_double(statement, parameter++, viewport.east);
    }
    for (const auto& value : locationPred.values) {
        sqlite3_bind_text(statement, parameter++, value.data(), static_cast<int>(value.size()), SQLITE_TRANSIENT);
    }
    sqlite3_bind_double(statement, parameter++, viewport.centerLatitude);
    sqlite3_bind_double(statement, parameter++, viewport.centerLatitude);
    for (int repeat = 0; repeat < 4; ++repeat)
        sqlite3_bind_double(statement, parameter++, viewport.centerLongitude);
    const double cosine = std::cos(viewport.centerLatitude * 3.14159265358979323846 / 180.0);
    sqlite3_bind_double(statement, parameter++, cosine * cosine);
    sqlite3_bind_int(statement, parameter, std::clamp(limit, 1, 5001));
    std::vector<mimage::models::ImageItem> result;
    while (sqlite3_step(statement) == SQLITE_ROW) result.push_back(RowToItem(statement));
    sqlite3_finalize(statement);
    return result;
}

/**
 * @brief 检索所有被用户标记为喜欢（favorite = 1）的图片。
 * @return 包含喜欢属性的所有图片的列表。
 */
std::vector<mimage::models::ImageItem> ImageRepository::GetFavorites()
{
    std::string sql = std::string(kSelectColumns) + " WHERE favorite = 1 ORDER BY " + dates::CaptureOrderSql();
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK)
        return {};

    std::vector<mimage::models::ImageItem> results;
    while (sqlite3_step(stmt) == SQLITE_ROW)
        results.push_back(RowToItem(stmt));

    sqlite3_finalize(stmt);
    return results;
}

/**
 * @brief 依据拍摄时间的范围字符串区间检索对应的图片列表。
 * @param from 区间的起始时间字符串（例如 YYYY-MM-DD）。
 * @param to 区间的结束时间字符串。
 * @return 属于该时间段内拍摄的图片数组。
 */
std::vector<mimage::models::ImageItem> ImageRepository::GetByDateRange(const std::string& from, const std::string& to)
{
    // This legacy API accepts explicit timestamp endpoints (inclusive), unlike
    // the calendar windows in PhotoSearch. Keep its capture-only selection.
    std::string sql = std::string(kSelectColumns) +
        " WHERE date_taken BETWEEN ? AND ? ORDER BY " + dates::CaptureOrderSql();
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK)
        return {};

    sqlite3_bind_text(stmt, 1, from.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, to.c_str(),   -1, SQLITE_TRANSIENT);

    std::vector<mimage::models::ImageItem> results;
    while (sqlite3_step(stmt) == SQLITE_ROW)
        results.push_back(RowToItem(stmt));

    sqlite3_finalize(stmt);
    return results;
}

/**
 * @brief 将单个图片数据实体插入到 images 表中。
 * @param item 准备保存的新图片对象。
 * @return 插入成功后返回 SQLite 自动生成的新主键 ID，如果执行失败则返回 -1。
 */
int64_t ImageRepository::Insert(const mimage::models::ImageItem& item)
{
    const char* sql =
        "INSERT INTO images (file_path, filename, file_size, file_hash, "
        "width, height, date_taken, date_added, camera_model, lens, "
        "focal_length, exposure_time, iso, aperture, "
        "gps_latitude, gps_longitude, location_name, thumbnail_path, "
        "favorite, modified_at, orientation, dominant_color) "
        "VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)";

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, sql, -1, &stmt, nullptr) != SQLITE_OK)
        return -1;

    BindItem(stmt, item);

    if (sqlite3_step(stmt) != SQLITE_DONE) {
        sqlite3_finalize(stmt);
        return -1;
    }

    sqlite3_finalize(stmt);
    return sqlite3_last_insert_rowid(m_db);
}

/**
 * @brief 依据对象的 ID 全量更新指定的图片记录字段。
 * @param item 携带新数据（必须具有有效 ID）的图片实体。
 * @return SQL UPDATE 执行成功且完成受影响行的更改时返回 true。
 */
bool ImageRepository::Update(const mimage::models::ImageItem& item)
{
    const char* sql =
        "UPDATE images SET file_path=?, filename=?, file_size=?, file_hash=?, "
        "width=?, height=?, date_taken=?, date_added=?, camera_model=?, lens=?, "
        "focal_length=?, exposure_time=?, iso=?, aperture=?, "
        "gps_latitude=?, gps_longitude=?, location_name=?, thumbnail_path=?, "
        "favorite=?, modified_at=?, orientation=?, dominant_color=? WHERE id=?";

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, sql, -1, &stmt, nullptr) != SQLITE_OK)
        return false;

    BindItem(stmt, item);
    sqlite3_bind_int64(stmt, 23, item.id);

    bool ok = (sqlite3_step(stmt) == SQLITE_DONE);
    sqlite3_finalize(stmt);
    return ok;
}

/**
 * @brief 根据图片的唯一 ID，从 images 表中删除该记录。
 *        由 SQLite 外键级联删除设置，会自动清理 album_images 与 image_tags 中相关的关联行。
 * @param id 待删除图片的主键。
 * @return 执行成功返回 true。
 */
bool ImageRepository::Delete(int64_t id)
{
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, "DELETE FROM images WHERE id = ?", -1, &stmt, nullptr) != SQLITE_OK)
        return false;

    sqlite3_bind_int64(stmt, 1, id);
    bool ok = (sqlite3_step(stmt) == SQLITE_DONE);
    sqlite3_finalize(stmt);
    return ok;
}

// ---------------------------------------------------------------------------
// DeleteByPath
// ---------------------------------------------------------------------------
bool ImageRepository::DeleteByPath(const std::string& path)
{
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, "DELETE FROM images WHERE file_path = ?", -1, &stmt, nullptr) != SQLITE_OK)
        return false;

    sqlite3_bind_text(stmt, 1, path.c_str(), -1, SQLITE_TRANSIENT);
    bool ok = (sqlite3_step(stmt) == SQLITE_DONE);
    sqlite3_finalize(stmt);
    return ok;
}

// ---------------------------------------------------------------------------
// RenamePath
// ---------------------------------------------------------------------------
bool ImageRepository::RenamePath(
    const std::string& oldPath,
    const std::string& newPath,
    const std::string& newFilename,
    const std::string& newThumbnailPath)
{
    const char* sql =
        "UPDATE images SET file_path = ?, filename = ?, "
        "thumbnail_path = CASE WHEN ? <> '' THEN ? ELSE thumbnail_path END "
        "WHERE file_path = ?";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, sql, -1, &stmt, nullptr) != SQLITE_OK)
        return false;

    sqlite3_bind_text(stmt, 1, newPath.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, newFilename.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 3, newThumbnailPath.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 4, newThumbnailPath.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 5, oldPath.c_str(), -1, SQLITE_TRANSIENT);

    bool ok = (sqlite3_step(stmt) == SQLITE_DONE);
    sqlite3_finalize(stmt);
    return ok;
}

// ---------------------------------------------------------------------------
// RenameDirectory
// ---------------------------------------------------------------------------
int ImageRepository::RenameDirectory(const std::string& oldDirPrefix, const std::string& newDirPrefix)
{
    if (oldDirPrefix.empty() || newDirPrefix.empty()) return 0;

    std::string oldPrefix = oldDirPrefix;
    std::string newPrefix = newDirPrefix;
    if (!oldPrefix.empty() && oldPrefix.back() != '\\' && oldPrefix.back() != '/') oldPrefix += '\\';
    if (!newPrefix.empty() && newPrefix.back() != '\\' && newPrefix.back() != '/') newPrefix += '\\';

    // SQLite substr() 以 UTF-8 字符（而非字节）计数，多字节中文路径必须按码点计长
    int oldPrefixCharLen = 0;
    for (unsigned char ch : oldPrefix) {
        if ((ch & 0xC0) != 0x80) {
            ++oldPrefixCharLen;
        }
    }

    const auto escapedOldPrefix = search::EscapeLike(oldPrefix);
    const char* sql =
        "UPDATE images SET "
        "file_path = ? || substr(file_path, ? + 1), "
        "thumbnail_path = CASE "
        "WHEN thumbnail_path = file_path OR thumbnail_path LIKE ? || '%' ESCAPE '!' "
        "THEN ? || substr(thumbnail_path, ? + 1) "
        "ELSE thumbnail_path END "
        "WHERE file_path LIKE ? || '%' ESCAPE '!';";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, sql, -1, &stmt, nullptr) != SQLITE_OK)
        return 0;

    sqlite3_bind_text(stmt, 1, newPrefix.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(stmt, 2, oldPrefixCharLen);
    sqlite3_bind_text(stmt, 3, escapedOldPrefix.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 4, newPrefix.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(stmt, 5, oldPrefixCharLen);
    sqlite3_bind_text(stmt, 6, escapedOldPrefix.c_str(), -1, SQLITE_TRANSIENT);

    int changes = 0;
    if (sqlite3_step(stmt) == SQLITE_DONE) {
        changes = sqlite3_changes(m_db);
    }
    sqlite3_finalize(stmt);
    return changes;
}

// ---------------------------------------------------------------------------
// DeleteByPrefix
// ---------------------------------------------------------------------------
int ImageRepository::DeleteByPrefix(const std::string& dirPrefix)
{
    std::string prefix = dirPrefix;
    if (!prefix.empty() && prefix.back() != '\\' && prefix.back() != '/') prefix += '\\';

    const auto escapedPrefix = search::EscapeLike(prefix);
    const char* sql = "DELETE FROM images WHERE file_path LIKE ? || '%' ESCAPE '!';";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, sql, -1, &stmt, nullptr) != SQLITE_OK)
        return 0;

    sqlite3_bind_text(stmt, 1, escapedPrefix.c_str(), -1, SQLITE_TRANSIENT);

    int changes = 0;
    if (sqlite3_step(stmt) == SQLITE_DONE) {
        changes = sqlite3_changes(m_db);
    }
    sqlite3_finalize(stmt);
    return changes;
}

// ---------------------------------------------------------------------------
// GetCount
// ---------------------------------------------------------------------------
int ImageRepository::GetCount()
{
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, "SELECT COUNT(*) FROM images", -1, &stmt, nullptr) != SQLITE_OK)
        return 0;

    int count = 0;
    if (sqlite3_step(stmt) == SQLITE_ROW)
        count = sqlite3_column_int(stmt, 0);

    sqlite3_finalize(stmt);
    return count;
}

int ImageRepository::GetCountByAlbum(int64_t albumId)
{
    if (!m_db || albumId <= 0) {
        return 0;
    }

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(
            m_db,
            "SELECT COUNT(*) FROM images INNER JOIN album_images ai ON images.id = ai.image_id WHERE ai.album_id = ?",
            -1,
            &stmt,
            nullptr) != SQLITE_OK) {
        return 0;
    }

    sqlite3_bind_int64(stmt, 1, albumId);

    int count = 0;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        count = sqlite3_column_int(stmt, 0);
    }

    sqlite3_finalize(stmt);
    return count;
}

// ---------------------------------------------------------------------------
// GetAllLocations
// ---------------------------------------------------------------------------
std::vector<std::string> ImageRepository::GetAllLocations()
{
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db,
            "SELECT DISTINCT location_name FROM images "
            "WHERE location_name IS NOT NULL AND location_name != '' "
            "ORDER BY location_name",
            -1, &stmt, nullptr) != SQLITE_OK)
        return {};

    std::vector<std::string> locations;
    while (sqlite3_step(stmt) == SQLITE_ROW)
        locations.emplace_back(reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0)));

    sqlite3_finalize(stmt);
    return locations;
}

/**
 * @brief 全文模糊搜索核心逻辑。首先尝试利用 fts5 虚拟表的高性能 MATCH 搜索，
 *        如果 FTS 索引未启用或该虚拟表不存在，则平滑降级到传统的 LIKE 模糊匹配（搜索文件名、地点名和相机型号）。
 * @param query 用户输入的搜索关键字字符串。
 * @param limit 返回相关结果的最大数量。
 * @return 按相关度或时间排序的图片匹配列表。
 */
std::vector<mimage::models::ImageItem> ImageRepository::Search(const std::string& query, int limit)
{
    // OPT-15 / OPT-18: 搜索结果采用轻量网格字段与 RowToGridItem，重型 EXIF 详情在单选时按需水合
    auto stmt = search::PrepareResults(m_db, kGridSelectColumns, query, limit, ResolveOverseasLocationAliases);
    std::vector<mimage::models::ImageItem> results;
    int rc;
    while ((rc = sqlite3_step(stmt.get())) == SQLITE_ROW)
        results.push_back(RowToGridItem(stmt.get()));
    if (rc != SQLITE_DONE) throw std::runtime_error(sqlite3_errmsg(m_db));
    return results;
}

std::vector<int64_t> ImageRepository::GetIdsByPrefix(const std::string& dirPrefix)
{
    std::string prefix = dirPrefix;
    if (!prefix.empty() && prefix.back() != '\\' && prefix.back() != '/') prefix += '\\';
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, "SELECT id FROM images WHERE file_path LIKE ? || '%' ESCAPE '!' ORDER BY id;", -1, &stmt, nullptr) != SQLITE_OK)
        return {};
    const auto escaped = search::EscapeLike(prefix);
    sqlite3_bind_text(stmt, 1, escaped.c_str(), -1, SQLITE_TRANSIENT);
    std::vector<int64_t> ids;
    while (sqlite3_step(stmt) == SQLITE_ROW) ids.push_back(sqlite3_column_int64(stmt, 0));
    sqlite3_finalize(stmt);
    return ids;
}

std::vector<mimage::models::ImageItem> ImageRepository::GetByIds(const std::vector<int64_t>& ids)
{
    if (ids.empty()) return {};
    std::unordered_map<int64_t, mimage::models::ImageItem> fetched;
    fetched.reserve(ids.size());
    constexpr size_t kChunk = 500;
    for (size_t offset = 0; offset < ids.size(); offset += kChunk) {
        const size_t count = (std::min)(kChunk, ids.size() - offset);
        std::string sql = std::string(kGridSelectColumns) + " WHERE id IN (";
        for (size_t i = 0; i < count; ++i) {
            if (i) sql += ',';
            sql += '?';
        }
        sql += ")";
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(m_db, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) continue;
        for (size_t i = 0; i < count; ++i) sqlite3_bind_int64(stmt, static_cast<int>(i + 1), ids[offset + i]);
        while (sqlite3_step(stmt) == SQLITE_ROW) {
            auto item = RowToGridItem(stmt);
            fetched.emplace(item.id, std::move(item));
        }
        sqlite3_finalize(stmt);
    }
    std::vector<mimage::models::ImageItem> ordered;
    ordered.reserve(ids.size());
    for (int64_t id : ids) {
        if (auto it = fetched.find(id); it != fetched.end()) ordered.push_back(std::move(it->second));
    }
    return ordered;
}

std::vector<int64_t> ImageRepository::GetMatchingIdsForSearch(const std::string& query, int maxCandidates)
{
    const auto predicate = search::BuildPredicate(query, ResolveOverseasLocationAliases);
    auto stmt = search::Prepare(m_db, "SELECT images.id FROM images WHERE " + predicate.sql +
        " ORDER BY " + dates::CaptureOrderSql("images") + " LIMIT ?");
    int index = 1;
    for (const auto& value : predicate.values) search::Bind(m_db, stmt.get(), index++, value);
    sqlite3_bind_int(stmt.get(), index, (std::max)(0, maxCandidates));
    std::vector<int64_t> ids;
    int rc;
    while ((rc = sqlite3_step(stmt.get())) == SQLITE_ROW) ids.push_back(sqlite3_column_int64(stmt.get(), 0));
    if (rc != SQLITE_DONE) throw std::runtime_error(sqlite3_errmsg(m_db));
    return ids;
}

namespace {
AiSyncRow ReadAiSyncRow(sqlite3_stmt* stmt)
{
    AiSyncRow row;
    row.item.id            = sqlite3_column_int64(stmt, 0);
    row.item.filePath      = SafeStr(stmt, 1);
    row.item.filename      = SafeStr(stmt, 2);
    row.item.fileSize      = sqlite3_column_int64(stmt, 3);
    row.item.modifiedAt    = SafeStr(stmt, 4);
    row.item.orientation   = sqlite3_column_int(stmt, 5);
    row.item.cameraModel   = SafeStr(stmt, 6);
    row.item.locationName  = SafeStr(stmt, 7);
    row.item.thumbnailPath = SafeStr(stmt, 8);
    row.tags               = SafeStr(stmt, 9);
    row.albums             = SafeStr(stmt, 10);
    return row;
}

constexpr const char* kAiSyncSelectPrefix =
    "SELECT i.id, i.file_path, i.filename, i.file_size, i.modified_at, i.orientation, "
    "i.camera_model, i.location_name, i.thumbnail_path, "
    "COALESCE((SELECT GROUP_CONCAT(t.name, ' ') FROM image_tags it JOIN tags t ON t.id = it.tag_id WHERE it.image_id = i.id), ''), "
    "COALESCE((SELECT GROUP_CONCAT(a.name, ' ') FROM album_images ai JOIN albums a ON a.id = ai.album_id WHERE ai.image_id = i.id), '') "
    "FROM images i ";
}

std::vector<AiSyncRow> ImageRepository::GetAiSyncBatch(int64_t afterId, int limit)
{
    const std::string sql = std::string(kAiSyncSelectPrefix) + "WHERE i.id > ? ORDER BY i.id ASC LIMIT ?";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) return {};
    sqlite3_bind_int64(stmt, 1, afterId);
    sqlite3_bind_int(stmt, 2, (std::max)(1, limit));
    std::vector<AiSyncRow> rows;
    while (sqlite3_step(stmt) == SQLITE_ROW) rows.push_back(ReadAiSyncRow(stmt));
    sqlite3_finalize(stmt);
    return rows;
}

std::vector<AiSyncRow> ImageRepository::GetAiSyncRowsByIds(const std::vector<int64_t>& ids)
{
    if (ids.empty()) return {};
    std::vector<AiSyncRow> rows;
    constexpr size_t kChunk = 500;
    for (size_t offset = 0; offset < ids.size(); offset += kChunk) {
        const size_t count = (std::min)(kChunk, ids.size() - offset);
        std::string sql = std::string(kAiSyncSelectPrefix) + "WHERE i.id IN (";
        for (size_t i = 0; i < count; ++i) {
            if (i) sql += ',';
            sql += '?';
        }
        sql += ") ORDER BY i.id ASC";
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(m_db, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) continue;
        for (size_t i = 0; i < count; ++i) sqlite3_bind_int64(stmt, static_cast<int>(i + 1), ids[offset + i]);
        while (sqlite3_step(stmt) == SQLITE_ROW) rows.push_back(ReadAiSyncRow(stmt));
        sqlite3_finalize(stmt);
    }
    return rows;
}

/**
 * @brief 以事务（BEGIN TRANSACTION / COMMIT）的方式批量执行 INSERT 操作，
 *        极大提升同时插入数千甚至更多图片的性能。
 * @param items 需要批量保存到数据库的图片列表。
 * @return 统计最终实际成功插入的行数。
 */
int ImageRepository::InsertBatch(const std::vector<mimage::models::ImageItem>& items)
{
    if (items.empty()) return 0;

    sqlite3_exec(m_db, "BEGIN TRANSACTION", nullptr, nullptr, nullptr);

    const char* sql =
        "INSERT OR IGNORE INTO images (file_path, filename, file_size, file_hash, "
        "width, height, date_taken, date_added, camera_model, lens, "
        "focal_length, exposure_time, iso, aperture, "
        "gps_latitude, gps_longitude, location_name, thumbnail_path, "
        "favorite, modified_at, orientation, dominant_color) "
        "VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)";

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, sql, -1, &stmt, nullptr) != SQLITE_OK) {
        sqlite3_exec(m_db, "ROLLBACK", nullptr, nullptr, nullptr);
        return 0;
    }

    int inserted = 0;
    for (const auto& item : items) {
        sqlite3_reset(stmt);
        sqlite3_clear_bindings(stmt);
        BindItem(stmt, item);

        if (sqlite3_step(stmt) == SQLITE_DONE && sqlite3_changes(m_db) > 0)
            ++inserted;
    }

    sqlite3_finalize(stmt);
    sqlite3_exec(m_db, inserted > 0 ? "COMMIT" : "ROLLBACK", nullptr, nullptr, nullptr);
    return inserted;
}

/**
 * @brief 单独修改指定图片的缩略图缓存路径（用于 UI 懒加载缩略图生成后的存根）。
 * @param id 目标图片 ID。
 * @param path 缩略图所在路径。
 * @return 更新成功返回 true。
 */
bool ImageRepository::UpdateThumbnail(int64_t id, const std::string& path, uint32_t dominantColor)
{
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, "UPDATE images SET thumbnail_path = ?, dominant_color = ? WHERE id = ?", -1, &stmt, nullptr) != SQLITE_OK)
        return false;

    sqlite3_bind_text(stmt,  1, path.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt, 2, dominantColor);
    sqlite3_bind_int64(stmt, 3, id);

    bool ok = (sqlite3_step(stmt) == SQLITE_DONE);
    sqlite3_finalize(stmt);
    return ok;
}

bool ImageRepository::UpdateThumbnailPath(int64_t id, const std::string& path)
{
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, "UPDATE images SET thumbnail_path = ? WHERE id = ?", -1, &stmt, nullptr) != SQLITE_OK)
        return false;

    sqlite3_bind_text(stmt,  1, path.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt, 2, id);

    bool ok = (sqlite3_step(stmt) == SQLITE_DONE);
    sqlite3_finalize(stmt);
    return ok;
}

std::unordered_set<std::wstring> ImageRepository::GetReferencedThumbnailPaths()
{
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(
            m_db,
            "SELECT DISTINCT thumbnail_path FROM images "
            "WHERE thumbnail_path IS NOT NULL AND thumbnail_path <> ''",
            -1,
            &stmt,
            nullptr) != SQLITE_OK) {
        return {};
    }

    std::unordered_set<std::wstring> paths;
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        const auto* text = sqlite3_column_text(stmt, 0);
        if (text) {
            paths.emplace(winrt::to_hstring(
                reinterpret_cast<const char*>(text)).c_str());
        }
    }
    sqlite3_finalize(stmt);
    return paths;
}

/**
 * @brief 利用 SQL CASE 表达式直接翻转图片的“喜欢（Favorite）”状态标志。
 * @param id 目标图片 ID。
 * @return 更新执行成功返回 true。
 */
bool ImageRepository::ToggleFavorite(int64_t id)
{
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db,
            "UPDATE images SET favorite = CASE WHEN favorite = 0 THEN 1 ELSE 0 END WHERE id = ?",
            -1, &stmt, nullptr) != SQLITE_OK)
        return false;

    sqlite3_bind_int64(stmt, 1, id);
    bool ok = (sqlite3_step(stmt) == SQLITE_DONE);
    sqlite3_finalize(stmt);
    return ok;
}

/**
 * @brief 直接修改图片所绑定的地理位置名称。
 * @param id 目标图片 ID。
 * @param locationName 新的地点名字符串。
 * @return 更新成功返回 true。
 */
bool ImageRepository::SetLocation(int64_t id, const std::string& locationName)
{
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db,
            "UPDATE images SET location_name = ? WHERE id = ?",
            -1, &stmt, nullptr) != SQLITE_OK)
        return false;

    sqlite3_bind_text(stmt,  1, locationName.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt, 2, id);

    bool ok = (sqlite3_step(stmt) == SQLITE_DONE);
    sqlite3_finalize(stmt);
    return ok;
}

std::vector<PendingGeocodeRow> ImageRepository::GetPendingGeocodeRows(int64_t afterId, int limit)
{
    std::vector<PendingGeocodeRow> results;
    const int targetLimit = std::clamp(limit, 1, 2000);
    if (!m_db) return results;
    results.reserve(static_cast<size_t>(targetLimit));

    const char* sql =
        "SELECT id, gps_latitude, gps_longitude, COALESCE(location_name, '') "
        "FROM images "
        "WHERE id > ?1 "
        "  AND gps_latitude IS NOT NULL "
        "  AND gps_longitude IS NOT NULL "
        "  AND gps_latitude BETWEEN -90 AND 90 "
        "  AND gps_longitude BETWEEN -180 AND 180 "
        "  AND (ABS(gps_latitude) > 0.000001 OR ABS(gps_longitude) > 0.000001) "
        "  AND (location_name IS NULL OR TRIM(location_name, char(32, 9, 10, 13)) = '' "
        "       OR (location_name LIKE '%,%' AND location_name NOT GLOB '*[^0-9., +-]*')) "
        "ORDER BY id ASC LIMIT ?2";

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, sql, -1, &stmt, nullptr) != SQLITE_OK) {
        return results;
    }

    int64_t cursor = afterId;
    while (static_cast<int>(results.size()) < targetLimit) {
        const int remaining = targetLimit - static_cast<int>(results.size());
        sqlite3_reset(stmt);
        sqlite3_clear_bindings(stmt);
        sqlite3_bind_int64(stmt, 1, cursor);
        sqlite3_bind_int(stmt, 2, remaining);

        int sqlRowCount = 0;
        int stepRc = SQLITE_OK;
        while ((stepRc = sqlite3_step(stmt)) == SQLITE_ROW) {
            ++sqlRowCount;
            const int64_t rowId = sqlite3_column_int64(stmt, 0);
            cursor = rowId;

            const double lat = sqlite3_column_double(stmt, 1);
            const double lon = sqlite3_column_double(stmt, 2);
            if (!std::isfinite(lat) || !std::isfinite(lon) ||
                (std::abs(lat) <= 1e-6 && std::abs(lon) <= 1e-6)) {
                continue;
            }

            const std::string existing = SafeStr(stmt, 3);
            const std::string_view trimmedExisting = core::detail::TrimAscii(existing);
            if (trimmedExisting.empty() || core::OfflineGeocoder::IsCoordinateString(trimmedExisting)) {
                results.push_back(PendingGeocodeRow{ rowId, lat, lon, std::string(trimmedExisting) });
            }
        }
        if (stepRc != SQLITE_DONE || sqlRowCount < remaining) {
            break;
        }
    }

    sqlite3_finalize(stmt);
    return results;
}

int ImageRepository::UpdateLocationsBatch(const std::vector<std::pair<int64_t, std::string>>& updates)
{
    if (!m_db || updates.empty()) return 0;

    if (sqlite3_exec(m_db, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) != SQLITE_OK) {
        return 0;
    }

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(
            m_db,
            "UPDATE images SET location_name = ? WHERE id = ?",
            -1,
            &stmt,
            nullptr) != SQLITE_OK) {
        sqlite3_exec(m_db, "ROLLBACK", nullptr, nullptr, nullptr);
        return 0;
    }

    int updated = 0;
    bool ok = true;
    for (const auto& [id, locationName] : updates) {
        sqlite3_reset(stmt);
        sqlite3_clear_bindings(stmt);
        if (sqlite3_bind_text(stmt, 1, locationName.data(), static_cast<int>(locationName.size()), SQLITE_TRANSIENT) != SQLITE_OK ||
            sqlite3_bind_int64(stmt, 2, id) != SQLITE_OK ||
            sqlite3_step(stmt) != SQLITE_DONE) {
            ok = false;
            break;
        }
        updated += sqlite3_changes(m_db);
    }

    sqlite3_finalize(stmt);
    if (!ok || sqlite3_exec(m_db, "COMMIT", nullptr, nullptr, nullptr) != SQLITE_OK) {
        sqlite3_exec(m_db, "ROLLBACK", nullptr, nullptr, nullptr);
        return 0;
    }
    return updated;
}

std::vector<CitySuggestionItem> ImageRepository::GetLocationFilterSuggestions()
{
    std::vector<CitySuggestionItem> items;
    if (!m_db) return items;

    const char* sql =
        "SELECT location_name, COUNT(*) "
        "FROM images "
        "WHERE gps_latitude IS NOT NULL "
        "  AND gps_longitude IS NOT NULL "
        "  AND gps_latitude BETWEEN -90 AND 90 "
        "  AND gps_longitude BETWEEN -180 AND 180 "
        "  AND (ABS(gps_latitude) > 0.000001 OR ABS(gps_longitude) > 0.000001) "
        "  AND location_name IS NOT NULL "
        "  AND location_name <> '' "
        "GROUP BY location_name";

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, sql, -1, &stmt, nullptr) != SQLITE_OK) {
        return items;
    }

    std::unordered_map<std::string, int> counts;
    auto isAsciiSpace = [](char ch) {
        return std::isspace(static_cast<unsigned char>(ch)) != 0;
    };
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        const std::string rawLoc = SafeStr(stmt, 0);
        const std::string_view loc = core::detail::TrimAscii(rawLoc);
        const int rowCount = sqlite3_column_int(stmt, 1);
        if (rowCount <= 0 || loc.empty() || loc == "Unknown" ||
            core::OfflineGeocoder::IsCoordinateString(loc)) {
            continue;
        }

        if (loc.find(", ") != std::string_view::npos) {
            counts[std::string(loc)] += rowCount;
            continue;
        }

        std::string prefix;
        size_t pos = 0;
        while (pos < loc.size()) {
            while (pos < loc.size() && isAsciiSpace(loc[pos])) ++pos;
            if (pos >= loc.size()) break;
            size_t end = pos;
            while (end < loc.size() && !isAsciiSpace(loc[end])) ++end;
            const std::string_view token = loc.substr(pos, end - pos);
            if (!prefix.empty()) prefix.push_back(' ');
            prefix.append(token);
            counts[prefix] += rowCount;
            pos = end;
        }
    }
    sqlite3_finalize(stmt);

    items.reserve(counts.size());
    for (const auto& [key, count] : counts) {
        if (!key.empty() && count > 0) {
            items.push_back(CitySuggestionItem{ key, key, count });
        }
    }

    std::sort(items.begin(), items.end(), [](const CitySuggestionItem& a, const CitySuggestionItem& b) {
        if (a.count != b.count) return a.count > b.count;
        return a.filterValue < b.filterValue;
    });
    return items;
}

} // namespace mimage::data
