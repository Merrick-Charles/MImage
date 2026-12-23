// [主要功能]: 相册相关数据的 SQLite 存取实现
#include "pch.h"
#include "AlbumRepository.h"
#include "SqliteHelpers.h"

namespace mimage::data {

/**
 * @brief 执行一条包含左连接（LEFT JOIN）的 SQL 查询，获取所有相册列表，
 *        并聚合计算每个相册中的图片总数以及封面图的缩略图路径。
 * @return 包含所有相册及其统计信息的列表。
 */
std::vector<mimage::models::AlbumItem> AlbumRepository::GetAll()
{
    const char* sql =
        "SELECT a.id, a.name, a.cover_image_id, a.created_at, "
        "  COUNT(ai.image_id) AS image_count, "
        "  (SELECT i.thumbnail_path FROM images i WHERE i.id = a.cover_image_id) AS cover_thumb "
        "FROM albums a "
        "LEFT JOIN album_images ai ON a.id = ai.album_id "
        "GROUP BY a.id "
        "ORDER BY a.created_at DESC";

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, sql, -1, &stmt, nullptr) != SQLITE_OK)
        return {};

    std::vector<mimage::models::AlbumItem> results;
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        mimage::models::AlbumItem item;
        item.id                 = sqlite3_column_int64(stmt, 0);
        item.name               = SafeStr(stmt, 1);
        item.coverImageId       = sqlite3_column_int64(stmt, 2);
        item.createdAt          = SafeStr(stmt, 3);
        item.imageCount         = sqlite3_column_int(stmt, 4);
        item.coverThumbnailPath = SafeStr(stmt, 5);
        results.push_back(std::move(item));
    }

    sqlite3_finalize(stmt);
    return results;
}

/**
 * @brief 根据指定的 ID 查询相册的详细信息，包含相关图片数和封面缩略图路径。
 * @param id 相册的唯一标识符。
 * @return 存在时返回构造完成的 AlbumItem，否则返回 nullopt。
 */
std::optional<mimage::models::AlbumItem> AlbumRepository::GetById(int64_t id)
{
    const char* sql =
        "SELECT a.id, a.name, a.cover_image_id, a.created_at, "
        "  COUNT(ai.image_id) AS image_count, "
        "  (SELECT i.thumbnail_path FROM images i WHERE i.id = a.cover_image_id) AS cover_thumb "
        "FROM albums a "
        "LEFT JOIN album_images ai ON a.id = ai.album_id "
        "WHERE a.id = ? "
        "GROUP BY a.id";

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, sql, -1, &stmt, nullptr) != SQLITE_OK)
        return std::nullopt;

    sqlite3_bind_int64(stmt, 1, id);

    std::optional<mimage::models::AlbumItem> result;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        mimage::models::AlbumItem item;
        item.id                 = sqlite3_column_int64(stmt, 0);
        item.name               = SafeStr(stmt, 1);
        item.coverImageId       = sqlite3_column_int64(stmt, 2);
        item.createdAt          = SafeStr(stmt, 3);
        item.imageCount         = sqlite3_column_int(stmt, 4);
        item.coverThumbnailPath = SafeStr(stmt, 5);
        result = std::move(item);
    }

    sqlite3_finalize(stmt);
    return result;
}

/**
 * @brief 插入一条新的相册记录到 albums 表中，创建时间自动填充为当前数据库时间。
 * @param name 要创建的相册名称。
 * @return 成功返回新记录的自增 ID，失败返回 -1。
 */
int64_t AlbumRepository::Create(const std::string& name)
{
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db,
            "INSERT INTO albums (name, created_at) VALUES (?, datetime('now'))",
            -1, &stmt, nullptr) != SQLITE_OK)
        return -1;

    sqlite3_bind_text(stmt, 1, name.c_str(), -1, SQLITE_TRANSIENT);

    if (sqlite3_step(stmt) != SQLITE_DONE) {
        sqlite3_finalize(stmt);
        return -1;
    }

    sqlite3_finalize(stmt);
    return sqlite3_last_insert_rowid(m_db);
}

/**
 * @brief 开启数据库事务删除一个相册。为了保证数据一致性，先删除
 *        album_images 表中的所有关联关系，再删除 albums 表中对应的相册记录。
 * @param id 待删除相册的主键 ID。
 * @return 删除成功（事务提交）返回 true，发生错误（事务回滚）返回 false。
 */
bool AlbumRepository::Delete(int64_t id)
{
    sqlite3_exec(m_db, "BEGIN TRANSACTION;", nullptr, nullptr, nullptr);

    // Remove associated image entries first, then the album itself
    {
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(m_db, "DELETE FROM album_images WHERE album_id = ?", -1, &stmt, nullptr) == SQLITE_OK) {
            sqlite3_bind_int64(stmt, 1, id);
            sqlite3_step(stmt);
            sqlite3_finalize(stmt);
        }
    }

    sqlite3_stmt* stmt = nullptr;
    bool ok = false;
    if (sqlite3_prepare_v2(m_db, "DELETE FROM albums WHERE id = ?", -1, &stmt, nullptr) == SQLITE_OK) {
        sqlite3_bind_int64(stmt, 1, id);
        ok = (sqlite3_step(stmt) == SQLITE_DONE);
        sqlite3_finalize(stmt);
    }

    if (ok) {
        sqlite3_exec(m_db, "COMMIT;", nullptr, nullptr, nullptr);
    } else {
        sqlite3_exec(m_db, "ROLLBACK;", nullptr, nullptr, nullptr);
    }
    return ok;
}

/**
 * @brief 仅修改已存在相册的显示名称。
 * @param id 目标相册 ID。
 * @param newName 新名称。
 * @return 更新执行成功返回 true。
 */
bool AlbumRepository::Rename(int64_t id, const std::string& newName)
{
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, "UPDATE albums SET name = ? WHERE id = ?", -1, &stmt, nullptr) != SQLITE_OK)
        return false;

    sqlite3_bind_text(stmt,  1, newName.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt, 2, id);

    bool ok = (sqlite3_step(stmt) == SQLITE_DONE);
    sqlite3_finalize(stmt);
    return ok;
}

/**
 * @brief 在关联表 album_images 中插入一条关系记录，建立相册与图片的映射。
 *        使用了 INSERT OR IGNORE 防止重复添加导致的唯一键冲突错误。
 * @param albumId 相册 ID。
 * @param imageId 图片 ID。
 * @return 成功执行该语句则返回 true。
 */
bool AlbumRepository::AddImage(int64_t albumId, int64_t imageId)
{
    if (!m_db || albumId <= 0 || imageId <= 0) {
        return false;
    }

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db,
            "INSERT OR IGNORE INTO album_images (album_id, image_id, added_at) VALUES (?, ?, datetime('now'))",
            -1, &stmt, nullptr) != SQLITE_OK)
        return false;

    sqlite3_bind_int64(stmt, 1, albumId);
    sqlite3_bind_int64(stmt, 2, imageId);

    bool ok = (sqlite3_step(stmt) == SQLITE_DONE);
    sqlite3_finalize(stmt);
    return ok;
}

/**
 * @brief 从 album_images 关联表中移除指定的相册与图片的对应记录。
 * @param albumId 相册 ID。
 * @param imageId 图片 ID。
 * @return 执行成功返回 true。
 */
bool AlbumRepository::RemoveImage(int64_t albumId, int64_t imageId)
{
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db,
            "DELETE FROM album_images WHERE album_id = ? AND image_id = ?",
            -1, &stmt, nullptr) != SQLITE_OK)
        return false;

    sqlite3_bind_int64(stmt, 1, albumId);
    sqlite3_bind_int64(stmt, 2, imageId);

    bool ok = (sqlite3_step(stmt) == SQLITE_DONE);
    sqlite3_finalize(stmt);
    return ok;
}

/**
 * @brief 更新相册表记录，将相册的封面图设置为给定的图片 ID。
 * @param albumId 相册的主键 ID。
 * @param imageId 设为封面的图片 ID。
 * @return 执行成功返回 true。
 */
bool AlbumRepository::SetCover(int64_t albumId, int64_t imageId)
{
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db,
            "UPDATE albums SET cover_image_id = ? WHERE id = ?",
            -1, &stmt, nullptr) != SQLITE_OK)
        return false;

    sqlite3_bind_int64(stmt, 1, imageId);
    sqlite3_bind_int64(stmt, 2, albumId);

    bool ok = (sqlite3_step(stmt) == SQLITE_DONE);
    sqlite3_finalize(stmt);
    return ok;
}

/**
 * @brief 查询 album_images 表，获取并组装属于该相册的所有图片的唯一 ID 集合。
 * @param albumId 相册的 ID。
 * @return 图片 ID 的数组列表。
 */
std::vector<int64_t> AlbumRepository::GetImageIds(int64_t albumId)
{
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db,
            "SELECT image_id FROM album_images WHERE album_id = ?",
            -1, &stmt, nullptr) != SQLITE_OK)
        return {};

    sqlite3_bind_int64(stmt, 1, albumId);

    std::vector<int64_t> ids;
    while (sqlite3_step(stmt) == SQLITE_ROW)
        ids.push_back(sqlite3_column_int64(stmt, 0));

    sqlite3_finalize(stmt);
    return ids;
}

} // namespace mimage::data
