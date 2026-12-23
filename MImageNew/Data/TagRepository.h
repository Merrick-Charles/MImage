// [主要功能]: 图片标签数据的 SQLite 存取封装
#pragma once
#include <sqlite3.h>
#include <vector>
#include <string>

namespace mimage::data {

/**
 * @class TagRepository
 * @brief 标签数据存取仓库类，负责处理图片标签（tags）以及图片与标签之间多对多关系（image_tags）的存取操作。
 */
class TagRepository {
public:
    /**
     * @brief 构造函数，接受一个已连接的 SQLite 数据库句柄。
     * @param db 数据库操作句柄
     */
    explicit TagRepository(sqlite3* db) : m_db(db) {}

    /**
     * @brief 获取系统中存在的所有不重复的标签名称。
     * @return 返回标签字符串数组。
     */
    std::vector<std::string> GetAllTags();

    /**
     * @brief 获取指定图片绑定的所有标签名称。
     * @param imageId 目标图片 ID。
     * @return 返回该图片的标签字符串数组。
     */
    std::vector<std::string> GetTagsForImage(int64_t imageId);

    /**
     * @brief 根据标签名称获取对应的标签 ID。如果该标签不存在，则自动创建一个新标签并返回其 ID。
     * @param name 标签名称。
     * @return 标签在数据库中的唯一 ID。
     */
    int64_t GetOrCreateTag(const std::string& name);

    /**
     * @brief 为指定图片添加一个标签映射。
     * @param imageId 图片 ID。
     * @param tagId 标签 ID。
     * @return 映射添加成功返回 true，否则返回 false。
     */
    bool AddTagToImage(int64_t imageId, int64_t tagId);

    /**
     * @brief 从指定图片上移除一个标签映射。
     * @param imageId 图片 ID。
     * @param tagId 标签 ID。
     * @return 移除成功返回 true，否则返回 false。
     */
    bool RemoveTagFromImage(int64_t imageId, int64_t tagId);

    /**
     * @brief 批量重置指定图片的所有标签，将自动删除旧标签关联并建立新标签的映射。
     * @param imageId 图片 ID。
     * @param tags 新的标签名称数组。
     * @return 操作成功返回 true，否则返回 false。
     */
    bool SetImageTags(int64_t imageId, const std::vector<std::string>& tags);
private:
    sqlite3* m_db;
};

} // namespace mimage::data
