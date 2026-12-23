// [主要功能]: 图片相关数据的 SQLite 存取封装
#pragma once
#include <sqlite3.h>
#include <vector>
#include <string>
#include <string_view>
#include <optional>
#include <unordered_set>
#include "Models/ImageItem.h"
#include "Map/MapQuery.h"
#include <array>
#include <cstdint>
#include <utility>

namespace mimage::data {

struct AiSyncRow {
    mimage::models::ImageItem item;
    std::string tags;
    std::string albums;
};

struct PendingGeocodeRow {
    int64_t id = 0;
    double latitude = 0.0;
    double longitude = 0.0;
    std::string existingLocationName;
};

struct CitySuggestionItem {
    std::string label;
    std::string filterValue;
    int count = 0;
};

/**
 * @class ImageRepository
 * @brief 图片数据存取仓库类，封装了对 SQLite 数据库中 images 及其关联表的各种查询、更新和删除操作。
 */
class ImageRepository {
public:
    /**
     * @brief 构造函数，接受一个已连接的 SQLite 数据库句柄。
     * @param db 数据库操作句柄
     */
    explicit ImageRepository(sqlite3* db) : m_db(db) {}

    /**
     * @brief 根据唯一 ID 获取指定的图片记录。
     * @param id 图片数据库主键 ID。
     * @return 存在时返回包含 ImageItem 的 optional 对象，否则返回 nullopt。
     */
    std::optional<mimage::models::ImageItem> GetById(int64_t id);

    /**
     * @brief 根据文件的绝对路径查找图片。
     * @param path 图片的绝对路径。
     * @return 存在时返回图片实体，否则返回 nullopt。
     */
    std::optional<mimage::models::ImageItem> GetByPath(const std::string& path);

    /**
     * @brief 根据文件内容哈希查找已入库的图片记录（用于相册导入重复内容文件时关联已有记录）。
     */
    std::optional<mimage::models::ImageItem> GetByHash(const std::string& fileHash);

    /**
     * @brief 检查数据库中是否已存在相同内容哈希的图片记录。
     */
    bool HasDuplicateHash(const std::string& fileHash);

    /**
     * @brief 查询具有相同文件大小但尚未计算 file_hash 的历史记录（用于懒回填哈希与去重）。
     */
    std::vector<std::pair<int64_t, std::string>> GetUnhashedPathsBySize(int64_t fileSize);

    /**
     * @brief 回填更新指定图片记录的 file_hash。
     */
    bool UpdateFileHash(int64_t id, const std::string& fileHash);

    /**
     * @brief 根据排序规则，获取指定路径图片在列表中的序号（索引位置）。
     * @param path 图片路径。
     * @param ascending 是否按升序排序查找，默认为降序（false）。
     * @return 返回该图片在排序结果中的下标，未找到则返回 -1。
     */
    int GetPositionByPath(const std::string& path, bool ascending = false);

    /**
     * @brief 分页获取所有图片列表，支持按时间或文件名排序。
     * @param limit 本次查询的最大条数，默认 500。
     * @param offset 分页偏移量，默认 0。
     * @param ascending 排序方式：true 为升序，false 为降序。
     * @return 返回图片实体的向量数组。
     */
    std::vector<mimage::models::ImageItem> GetAll(int limit = 500, int offset = 0, bool ascending = false);
    std::vector<mimage::models::TimelineBucket> GetTimelineBuckets(bool ascending = false);
    std::vector<mimage::models::ImageItem> GetImagesByTimelineBucket(
        const std::string& bucketKey,
        int limit = 500,
        int offsetInBucket = 0,
        bool ascending = false);
    std::vector<mimage::models::ImageItem> GetAfterCursor(
        int limit,
        const std::string& sortKey,
        int64_t id,
        bool ascending = false);

    /**
     * @brief 按主键游标获取后台维护批次，避免大图库使用高 OFFSET 或一次构造全部对象。
     */
    std::vector<mimage::models::ImageItem> GetMaintenanceBatch(
        int64_t afterId,
        int limit = 256);

    /**
     * @brief 分页获取指定相册内的所有图片。
     * @param albumId 所属相册 ID。
     * @param limit 限制数量。
     * @param offset 偏移量。
     * @param ascending 是否升序排列。
     * @return 相册内的图片列表。
     */
    std::vector<mimage::models::ImageItem> GetByAlbum(
        int64_t albumId,
        int limit = 500,
        int offset = 0,
        bool ascending = false);
    std::vector<mimage::models::ImageItem> GetByAlbumAfterCursor(
        int64_t albumId,
        int limit,
        const std::string& sortKey,
        int64_t id,
        bool ascending = false);

    /**
     * @brief 查询属于特定地理位置名称的所有图片。
     * @param location 位置名称（如国家/城市名）。
     * @return 匹配该位置的图片列表。
     */
    std::vector<mimage::models::ImageItem> GetByLocation(const std::string& location);

    /**
     * @brief 根据 GPS 坐标进行范围查询（在设定的误差范围内查找）。
     * @param latitude 目标纬度。
     * @param longitude 目标经度。
     * @param tolerance 允许的坐标差值范围，默认 0.0001。
     * @return 在此坐标附近的图片列表。
     */
    std::vector<mimage::models::ImageItem> GetByGpsCoordinate(double latitude, double longitude, double tolerance = 0.0001);

    /**
     * @brief 获取所有含有有效 GPS 坐标信息的图片。
     * @param limit 获取数量限制。
     * @return 包含 GPS 的图片集合。
     */
    std::vector<mimage::models::ImageItem> GetWithGps(int limit = 5000);
    // Map-only API: wrapped bounds, focus-first ordering and an explicit cap.
    std::vector<mimage::models::ImageItem> GetMapImages(
        const mimage::map::Viewport& viewport,
        int limit = 5001,
        const std::string& locationFilter = {});
    // west, south, east, north, count; coordinates only, no full image scan rows.
    std::optional<std::array<double, 5>> GetMapOverview(
        const std::string& locationFilter = {});

    /**
     * @brief 查询指定经纬度矩形边界框内的图片集合。
     */
    std::vector<mimage::models::ImageItem> GetByGpsBounds(
        double minLatitude,
        double maxLatitude,
        double minLongitude,
        double maxLongitude,
        int limit = 1000);

    /**
     * @brief 获取标记为“喜欢/收藏”的所有图片。
     */
    std::vector<mimage::models::ImageItem> GetFavorites();

    /**
     * @brief 按拍摄时间戳闭区间查询，不使用导入时间回退；日/月/年条件使用 Search 的 date: 语法。
     * @param from 起始时间戳（原值比较，包含端点）。
     * @param to 结束时间戳（原值比较，包含端点；日期字符串不自动扩展到当日结束）。
     */
    std::vector<mimage::models::ImageItem> GetByDateRange(const std::string& from, const std::string& to);

    /**
     * @brief 插入一条新的图片记录。
     * @param item 需要插入的图片数据对象。
     * @return 成功则返回新插入行的 ID，失败返回 -1。
     */
    int64_t Insert(const mimage::models::ImageItem& item);

    /**
     * @brief 批量插入图片记录（使用事务提高性能）。
     * @param items 待插入的图片列表。
     * @return 成功插入的记录数量。
     */
    int InsertBatch(const std::vector<mimage::models::ImageItem>& items);

    /**
     * @brief 更新数据库中已有的图片记录。
     * @param item 更新后的图片对象（必须带有有效 ID）。
     * @return 成功与否。
     */
    bool Update(const mimage::models::ImageItem& item);

    /**
     * @brief 根据主键 ID 删除图片。
     */
    bool Delete(int64_t id);

    /**
     * @brief 根据文件路径删除图片。
     */
    bool DeleteByPath(const std::string& path);

    /**
     * @brief 原子重命名单个图片记录的文件路径与文件名，可同步更新缩略图路径。
     */
    bool RenamePath(
        const std::string& oldPath,
        const std::string& newPath,
        const std::string& newFilename,
        const std::string& newThumbnailPath = "");

    /**
     * @brief 批量重命名某个目录前缀下的所有图片路径（用于外部目录整体重命名）。
     */
    int RenameDirectory(const std::string& oldDirPrefix, const std::string& newDirPrefix);

    /**
     * @brief 批量删除指定目录前缀下的所有图片记录。
     */
    int DeleteByPrefix(const std::string& dirPrefix);

    /**
     * @brief 获取库中总图片数量。
     */
    int GetCount();

    /**
     * @brief 获取指定相册内关联的有效图片数量。
     */
    int GetCountByAlbum(int64_t albumId);

    /**
     * @brief 获取去重后的所有图片地理位置名称。
     */
    std::vector<std::string> GetAllLocations();

    /**
     * @brief 搜索文件名、位置、拍摄日期（缺失时为导入日期）、类型、相机和标签；多词取交集。
     * @param query 搜索关键字。
     * @param limit 返回结果数量限制。
     */
    std::vector<mimage::models::ImageItem> Search(const std::string& query, int limit = 200);
    std::vector<int64_t> GetIdsByPrefix(const std::string& dirPrefix);
    std::vector<mimage::models::ImageItem> GetByIds(const std::vector<int64_t>& ids);
    std::vector<int64_t> GetMatchingIdsForSearch(const std::string& query, int maxCandidates = 50000);
    std::vector<AiSyncRow> GetAiSyncBatch(int64_t afterId, int limit = 200);
    std::vector<AiSyncRow> GetAiSyncRowsByIds(const std::vector<int64_t>& ids);
    std::vector<PendingGeocodeRow> GetPendingGeocodeRows(int64_t afterId, int limit = 500);
    int UpdateLocationsBatch(const std::vector<std::pair<int64_t, std::string>>& updates);
    std::vector<CitySuggestionItem> GetLocationFilterSuggestions();
    static std::vector<std::string> ResolveOverseasLocationAliases(std::string_view term);

    /**
     * @brief 单独更新图片的缩略图路径。
     */
    bool UpdateThumbnailPath(int64_t id, const std::string& path);

    /**
     * @brief 更新图片的缩略图路径与主色调。
     */
    bool UpdateThumbnail(int64_t id, const std::string& path, uint32_t dominantColor);

    /**
     * @brief 获取数据库当前引用的所有非空缩略图路径，用于安全清理孤儿缓存。
     */
    std::unordered_set<std::wstring> GetReferencedThumbnailPaths();

    /**
     * @brief 切换图片的“喜欢/收藏”状态。
     */
    bool ToggleFavorite(int64_t id);

    /**
     * @brief 为指定图片设置地理位置名称。
     */
    bool SetLocation(int64_t id, const std::string& locationName);

private:
    sqlite3* m_db;
    mimage::models::ImageItem RowToItem(sqlite3_stmt* stmt);
    mimage::models::ImageItem RowToGridItem(sqlite3_stmt* stmt);
    void BindItem(sqlite3_stmt* stmt, const mimage::models::ImageItem& item);
};

} // namespace mimage::data
