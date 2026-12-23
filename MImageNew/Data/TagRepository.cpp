// [主要功能]: 图片标签数据的 SQLite 存取实现
#include "pch.h"
#include "TagRepository.h"
#include "SqliteHelpers.h"

namespace mimage::data {

/**
 * @brief 执行 SQL 聚合查询，获取系统中所有非重复的标签名称，并按字母顺序进行排列。
 * @return 标签名称组成的字符串集合。
 */
std::vector<std::string> TagRepository::GetAllTags()
{
    if (!m_db) return {};
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db,
            "SELECT DISTINCT name FROM tags ORDER BY name",
            -1, &stmt, nullptr) != SQLITE_OK)
        return {};

    std::vector<std::string> tags;
    while (sqlite3_step(stmt) == SQLITE_ROW)
        tags.emplace_back(SafeStr(stmt, 0));

    sqlite3_finalize(stmt);
    return tags;
}

/**
 * @brief 通过关联表 image_tags 进行连接查询，获取特定图片的所有标签名称。
 * @param imageId 图片的主键 ID。
 * @return 属于该图片的所有标签组成的字符串列表。
 */
std::vector<std::string> TagRepository::GetTagsForImage(int64_t imageId)
{
    if (!m_db) return {};
    const char* sql =
        "SELECT t.name FROM tags t "
        "INNER JOIN image_tags it ON t.id = it.tag_id "
        "WHERE it.image_id = ? "
        "ORDER BY t.name";

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, sql, -1, &stmt, nullptr) != SQLITE_OK)
        return {};

    sqlite3_bind_int64(stmt, 1, imageId);

    std::vector<std::string> tags;
    while (sqlite3_step(stmt) == SQLITE_ROW)
        tags.emplace_back(SafeStr(stmt, 0));

    sqlite3_finalize(stmt);
    return tags;
}

/**
 * @brief 根据标签名称查询该标签是否存在。如果已存在，直接返回其主键 ID；
 *        如果不存在，则插入该新标签，并返回新生成的主键 ID。
 * @param name 要查询或创建的标签名称。
 * @return 成功返回标签对应的 ID，如果在插入过程中发生错误则返回 -1。
 */
int64_t TagRepository::GetOrCreateTag(const std::string& name)
{
    // Try to find an existing tag first
    {
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(m_db,
                "SELECT id FROM tags WHERE name = ?",
                -1, &stmt, nullptr) == SQLITE_OK)
        {
            sqlite3_bind_text(stmt, 1, name.c_str(), -1, SQLITE_TRANSIENT);
            if (sqlite3_step(stmt) == SQLITE_ROW) {
                int64_t id = sqlite3_column_int64(stmt, 0);
                sqlite3_finalize(stmt);
                return id;
            }
            sqlite3_finalize(stmt);
        }
    }

    // Not found – insert a new row
    {
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(m_db,
                "INSERT INTO tags (name) VALUES (?)",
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
}

/**
 * @brief 将图片与标签进行关联，向 image_tags 表插入一条新记录。
 *        使用了 INSERT OR IGNORE 以防重复插入相同关联时报错。
 * @param imageId 图片的 ID。
 * @param tagId 标签的 ID。
 * @return 插入成功（或已存在）返回 true，发生 SQL 错误返回 false。
 */
bool TagRepository::AddTagToImage(int64_t imageId, int64_t tagId)
{
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db,
            "INSERT OR IGNORE INTO image_tags (image_id, tag_id) VALUES (?, ?)",
            -1, &stmt, nullptr) != SQLITE_OK)
        return false;

    sqlite3_bind_int64(stmt, 1, imageId);
    sqlite3_bind_int64(stmt, 2, tagId);

    bool ok = (sqlite3_step(stmt) == SQLITE_DONE);
    sqlite3_finalize(stmt);
    return ok;
}

/**
 * @brief 移除图片与指定标签的关联，从 image_tags 表中删除该记录。
 * @param imageId 图片的 ID。
 * @param tagId 标签的 ID。
 * @return 执行成功返回 true。
 */
bool TagRepository::RemoveTagFromImage(int64_t imageId, int64_t tagId)
{
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db,
            "DELETE FROM image_tags WHERE image_id = ? AND tag_id = ?",
            -1, &stmt, nullptr) != SQLITE_OK)
        return false;

    sqlite3_bind_int64(stmt, 1, imageId);
    sqlite3_bind_int64(stmt, 2, tagId);

    bool ok = (sqlite3_step(stmt) == SQLITE_DONE);
    sqlite3_finalize(stmt);
    return ok;
}

/**
 * @brief 在一个数据库事务中批量重写某张图片的所有标签。
 *        操作步骤包括：先从 image_tags 移除该图片的所有旧关联记录，
 *        接着遍历传入的每个新标签名称，调用 GetOrCreateTag 获取标签 ID，
 *        并为有效 ID 插入新的关联关系。
 * @param imageId 目标图片 ID。
 * @param tags 要为图片设置的完整新标签列表。
 * @return 所有操作无误并成功提交事务返回 true，中途发生错误导致回滚则返回 false。
 */
bool TagRepository::SetImageTags(int64_t imageId, const std::vector<std::string>& tags)
{
    if (!m_db) return false;

    // 支持嵌套外层事务（使用 SAVEPOINT），避免误提交或破坏调用方事务边界
    const bool startedTx = (sqlite3_get_autocommit(m_db) != 0);
    const char* beginSql = startedTx ? "BEGIN IMMEDIATE" : "SAVEPOINT mimage_set_tags";
    if (sqlite3_exec(m_db, beginSql, nullptr, nullptr, nullptr) != SQLITE_OK) {
        return false;
    }

    auto rollback = [&]() {
        if (startedTx) {
            sqlite3_exec(m_db, "ROLLBACK", nullptr, nullptr, nullptr);
        } else {
            sqlite3_exec(m_db, "ROLLBACK TO SAVEPOINT mimage_set_tags", nullptr, nullptr, nullptr);
            sqlite3_exec(m_db, "RELEASE SAVEPOINT mimage_set_tags", nullptr, nullptr, nullptr);
        }
    };

    // Remove all existing tag associations for this image
    {
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(m_db,
                "DELETE FROM image_tags WHERE image_id = ?",
                -1, &stmt, nullptr) != SQLITE_OK) {
            rollback();
            return false;
        }
        sqlite3_bind_int64(stmt, 1, imageId);
        const int rc = sqlite3_step(stmt);
        sqlite3_finalize(stmt);
        if (rc != SQLITE_DONE) {
            rollback();
            return false;
        }
    }

    // Insert (or reuse) each tag and link it
    for (const auto& tagName : tags) {
        if (tagName.empty()) continue;

        int64_t tagId = GetOrCreateTag(tagName);
        if (tagId < 0) {
            rollback();
            return false;
        }

        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(m_db,
                "INSERT OR IGNORE INTO image_tags (image_id, tag_id) VALUES (?, ?)",
                -1, &stmt, nullptr) != SQLITE_OK) {
            rollback();
            return false;
        }
        sqlite3_bind_int64(stmt, 1, imageId);
        sqlite3_bind_int64(stmt, 2, tagId);
        const int rc = sqlite3_step(stmt);
        sqlite3_finalize(stmt);
        if (rc != SQLITE_DONE) {
            rollback();
            return false;
        }
    }

    const char* commitSql = startedTx ? "COMMIT" : "RELEASE SAVEPOINT mimage_set_tags";
    if (sqlite3_exec(m_db, commitSql, nullptr, nullptr, nullptr) != SQLITE_OK) {
        rollback();
        return false;
    }
    return true;
}

} // namespace mimage::data
