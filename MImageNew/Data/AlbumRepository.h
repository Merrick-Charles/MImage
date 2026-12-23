// [主要功能]: 相册相关数据的 SQLite 存取封装
#pragma once
#include <sqlite3.h>
#include <vector>
#include <string>
#include <optional>
#include "Models/AlbumItem.h"

namespace mimage::data {

/**
 * @class AlbumRepository
 * @brief 相册数据存取仓库类，负责处理 SQLite 中相册表及其与图片关联表的增删改查操作。
 */
class AlbumRepository {
public:
    /**
     * @brief 构造函数，接受一个已连接的 SQLite 数据库句柄。
     * @param db 数据库操作句柄
     */
    explicit AlbumRepository(sqlite3* db) : m_db(db) {}

    /**
     * @brief 获取所有的相册列表。
     * @return 返回所有相册实体的数组。
     */
    std::vector<mimage::models::AlbumItem> GetAll();

    /**
     * @brief 根据唯一 ID 获取指定的相册。
     * @param id 相册的主键 ID。
     * @return 存在时返回包含 AlbumItem 的 optional 对象，否则返回 nullopt。
     */
    std::optional<mimage::models::AlbumItem> GetById(int64_t id);

    /**
     * @brief 创建一个新相册。
     * @param name 相册名称。
     * @return 成功则返回新相册的 ID，失败返回 -1。
     */
    int64_t Create(const std::string& name);

    /**
     * @brief 删除指定 ID 的相册，同时会自动级联删除该相册包含图片的关联记录。
     * @param id 相册 ID。
     * @return 删除成功返回 true，否则返回 false。
     */
    bool Delete(int64_t id);

    /**
     * @brief 重命名指定的相册。
     * @param id 相册 ID。
     * @param newName 新的相册名称。
     * @return 重命名成功返回 true，否则返回 false。
     */
    bool Rename(int64_t id, const std::string& newName);

    /**
     * @brief 将指定的图片加入到相册中。
     * @param albumId 目标相册 ID。
     * @param imageId 要加入的图片 ID。
     * @return 加入成功返回 true，否则返回 false。
     */
    bool AddImage(int64_t albumId, int64_t imageId);

    /**
     * @brief 将指定的图片从相册中移除。
     * @param albumId 目标相册 ID。
     * @param imageId 要移除的图片 ID。
     * @return 移除成功返回 true，否则返回 false。
     */
    bool RemoveImage(int64_t albumId, int64_t imageId);

    /**
     * @brief 设置某张图片为该相册的封面图。
     * @param albumId 相册 ID。
     * @param imageId 图片 ID。
     * @return 设置成功返回 true，否则返回 false。
     */
    bool SetCover(int64_t albumId, int64_t imageId);

    /**
     * @brief 获取指定相册内所有包含的图片的 ID 列表。
     * @param albumId 目标相册 ID。
     * @return 包含图片 ID 的长整型数组。
     */
    std::vector<int64_t> GetImageIds(int64_t albumId);
private:
    sqlite3* m_db;
};

} // namespace mimage::data
