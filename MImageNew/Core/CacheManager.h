// [主要功能]: 缓存管理器（如缩略图缓存）头文件
#pragma once
#include <string>
#include <cstdint>
#include <unordered_set>
#include <optional>

namespace mimage::core {

namespace detail {
// The same non-recursive policy is exercised on isolated regression directories.
// nullopt removes unreferenced thumbnails; a byte limit evicts oldest previews.
// At most 256 files are removed per pass. Byte limits are soft while files are protected.
uint64_t PruneMediaCacheDirectory(
    const std::wstring& directory,
    const std::unordered_set<std::wstring>& protectedPaths,
    std::optional<uint64_t> maxBytes = std::nullopt);
}

// [主要类]: 缓存管理器，负责管理和清理应用产生的各种缓存数据，如缩略图和地图瓦片
class CacheManager {
public:
    // [核心方法]: 获取 CacheManager 的全局单例实例
    static CacheManager& Instance();

    // [核心方法]: 获取缩略图缓存目录路径
    std::wstring GetThumbnailDir();
    std::wstring GetPreviewDir();
    uint64_t GetPreviewCacheSize();
    uint64_t PrunePreviewCache(
        uint64_t maxBytes,
        const std::wstring& protectedPath = {});
    // [核心方法]: 清空缩略图缓存目录中的所有文件
    bool ClearThumbnails();
    bool ClearPreviews();
    // [核心方法]: 计算并返回当前缩略图缓存占用的大小（字节）
    uint64_t GetThumbnailCacheSize();
    // 删除数据库和活动请求均不再引用的缩略图及过期临时文件
    uint64_t PruneThumbnailCache(
        const std::unordered_set<std::wstring>& protectedPaths);

    // [核心方法]: 获取地图瓦片缓存目录路径
    std::wstring GetTileCacheDir();
    // [核心方法]: 计算并返回当前地图瓦片缓存占用的大小（字节）
    uint64_t GetTileCacheSize();
    // [核心方法]: 清空地图瓦片缓存目录中的所有文件
    bool ClearTileCache();

    // [核心方法]: 计算并返回所有缓存（缩略图和地图瓦片）占用的总大小（字节）
    uint64_t GetTotalCacheSize();
    // [核心方法]: 清空所有缓存数据
    bool ClearAllCaches();

private:
    CacheManager() = default;
    std::wstring GetBaseDir();
    uint64_t GetDirSize(const std::wstring& dir);
    bool ClearDir(const std::wstring& dir);
};

} // namespace mimage::core
