// [主要功能]: 照片管理核心单例，负责调度数据与任务引擎
#pragma once
#include "Image/MediaLoad.h"
#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <memory>
#include <optional>
#include <list>
#include <unordered_map>
#include <unordered_set>
#include <condition_variable>
#include "Models/ImageItem.h"
#include "Models/AlbumItem.h"
#include "Models/LocationItem.h"
#include "Data/LocationRepository.h"
#include "ScanManager.h"
#include "Task/TaskQueue.h"
#include "Image/MediaRequest.h"
#include "Watcher/FileWatcher.h"

namespace mimage::data {
    class ImageRepository;
    class AlbumRepository;
    class TagRepository;
    class LocationRepository;
}
namespace mimage::core {

// [主要类]: 照片管理器，全局单例。作为核心业务类，负责图片、相册、标签、位置数据的存取、检索调度，以及缩略图任务的分配
class PhotoManager {
public:
    // [核心方法]: 获取 PhotoManager 的全局单例实例
    static PhotoManager& Instance();

    // [核心方法]: 初始化环境，包括创建应用目录、初始化数据库和各类数据仓库
    bool Initialize();
    std::string GetPerformanceSnapshot();
    void RecordDngPreviewFirstPaintMs(uint64_t elapsedMs);

    // Images
    // [核心方法]: 分页获取所有图片记录
    std::vector<models::ImageItem> GetImages(int limit = 500, int offset = 0, bool ascending = false);
    std::vector<models::TimelineBucket> GetTimelineBuckets(bool ascending = false);
    std::vector<models::ImageItem> GetImagesByTimelineBucket(
        const std::string& bucketKey,
        int limit = 500,
        int offsetInBucket = 0,
        bool ascending = false);
    std::vector<models::ImageItem> GetImagesAfterCursor(
        int limit,
        const std::string& sortKey,
        int64_t id,
        bool ascending = false);
    // [核心方法]: 分页获取指定相册内的所有图片
    std::vector<models::ImageItem> GetImagesByAlbum(
        int64_t albumId,
        int limit = 500,
        int offset = 0,
        bool ascending = false);
    std::vector<models::ImageItem> GetImagesByAlbumAfterCursor(
        int64_t albumId,
        int limit,
        const std::string& sortKey,
        int64_t id,
        bool ascending = false);
    // [核心方法]: 检索某个地理位置（字符串描述）关联的所有图片
    std::vector<models::ImageItem> GetImagesByLocation(const std::string& location);
    // [核心方法]: 按经纬度容差范围检索附近图片，默认误差约为 0.0001 度
    std::vector<models::ImageItem> GetImagesByGpsCoordinate(double latitude, double longitude);
    // [核心方法]: 检索包含 GPS 坐标的图片
    std::vector<models::ImageItem> GetImagesWithGps(int limit = 5000);
    // [核心方法]: 根据指定的地理经纬度边界框检索相关的图片
    std::vector<models::ImageItem> GetImagesByGpsBounds(
        double minLatitude,
        double maxLatitude,
        double minLongitude,
        double maxLongitude,
        int limit = 1000);
    std::vector<models::ImageItem> GetFavorites();
    // [核心方法]: 按文件名、地点和相机信息搜索图片，优先使用 FTS5
    std::vector<models::ImageItem> Search(const std::string& query, int limit = 200);
    // [核心方法]: 获取图库数据库中的图片记录总数
    int GetImageCount();
    // [核心方法]: 获取指定相册内关联的图片记录总数
    int GetAlbumImageCount(int64_t albumId);
    // [核心方法]: 按数据库主键获取单张图片
    std::optional<models::ImageItem> GetImageById(int64_t id);
    // [核心方法]: 按原始文件路径获取单张图片
    std::optional<models::ImageItem> GetImageByPath(const std::string& path);
    // [核心方法]: 获取图片在当前时间排序中的零基绝对位置
    int GetImagePositionByPath(const std::string& path, bool ascending = false);
    // [核心方法]: 切换指定图片的收藏状态
    bool ToggleFavorite(int64_t id);
    // [核心方法]: 删除指定 ID 的图片记录
    bool DeleteImage(int64_t id);
    void PublishRemoval(const std::vector<int64_t>& ids, bool albumOnly, bool undo);

    // Albums
    // [核心方法]: 获取所有相册列表
    std::vector<models::AlbumItem> GetAlbums();
    // [核心方法]: 创建新相册并返回其 ID
    int64_t CreateAlbum(const std::string& name);
    // [核心方法]: 删除相册及其图片关联，不删除图片记录或磁盘文件
    bool DeleteAlbum(int64_t id);
    // [核心方法]: 修改相册名称
    bool RenameAlbum(int64_t id, const std::string& name);
    // [核心方法]: 将图片关联到指定相册
    bool AddImageToAlbum(int64_t albumId, int64_t imageId);
    // [核心方法]: 仅移除图片与相册的关联
    bool RemoveImageFromAlbum(int64_t albumId, int64_t imageId);

    // Tags
    // [核心方法]: 获取系统中存在的所有标签
    std::vector<std::string> GetAllTags();
    // [核心方法]: 获取指定图片的全部标签名称
    std::vector<std::string> GetTagsForImage(int64_t imageId);
    // [核心方法]: 在事务中用给定集合替换图片现有标签关联
    bool SetImageTags(int64_t imageId, const std::vector<std::string>& tags);

    // Locations
    // [核心方法]: 获取系统中的所有位置列表
    std::vector<std::string> GetAllLocations();
    // [核心方法]: 获取所有包含经纬度的聚合位置数据，常用于在地图上展示照片分布
    std::vector<models::LocationItem> GetMapData();

    // Scanning
    // [核心方法]: 扫描并导入指定文件夹中的图片，返回导入成功数量
    int ScanFolder(const std::wstring& folderPath);
    // [核心方法]: 扫描指定文件夹，返回包含发现数、导入数、跳过数等细节结果，可选直接关联到指定相册
    ScanResult ScanFolderDetailed(const std::wstring& folderPath, int64_t targetAlbumId = -1);
    // [核心方法]: 单独扫描并导入指定的单个图片文件，可选直接关联到指定相册
    ScanResult ImportImageFile(const std::wstring& filePath, int64_t targetAlbumId = -1);

    // Thumbnails
    // [核心方法]: 为指定图片同步生成缩略图
    bool GenerateThumbnail(int64_t imageId, uint64_t viewportGeneration = 0,
        std::function<bool()> shouldCancel = {}, image::LoadFailure* failure = nullptr);
    // [核心方法]: 校验数据库缩略图路径是否匹配当前源文件指纹和管线版本
    bool IsThumbnailCurrent(const models::ImageItem& item) const;
    // [核心方法]: 开启一个新的缩略图视口（自增代数），用于优化过期的缩略图请求
    uint64_t BeginThumbnailViewport();
    uint64_t CurrentThumbnailViewportGeneration() const;
    // [核心方法]: 异步请求生成缩略图（加入后台任务队列执行）
    void RequestThumbnail(
        int64_t imageId,
        task::TaskPriority priority = task::TaskPriority::Normal,
        uint64_t viewportGeneration = 0,
        std::function<bool()> shouldCancel = {});
    // [核心方法]: 扫描全库并为缺失缩略图的图片发起后台生成任务
    void GenerateMissingThumbnails();
    // [核心方法]: 取消当前后台缺图扫描；已开始的单张解码会完成，后续项目不再处理
    void CancelMissingThumbnailGeneration();
    // [核心方法]: 检查当前后台缺图巡检是否已排期或正在进行
    bool IsBackgroundThumbnailScanScheduled();

    using ThumbnailGeneratedCallback = std::function<void(int64_t imageId, const std::string& thumbnailPath)>;
    using ThumbnailSubscriptionToken = uint64_t;
    // [核心方法]: 添加缩略图生成完成订阅，返回用于解除订阅的 token
    ThumbnailSubscriptionToken AddThumbnailGeneratedCallback(ThumbnailGeneratedCallback callback);
    using ThumbnailFailedCallback = std::function<void(int64_t, const image::LoadFailure&)>;
    ThumbnailSubscriptionToken AddThumbnailFailedCallback(ThumbnailFailedCallback callback);
    image::LoadFailure GetThumbnailFailure(int64_t imageId) const;
    // [核心方法]: 解除指定缩略图完成订阅
    void RemoveThumbnailGeneratedCallback(ThumbnailSubscriptionToken token);

    ~PhotoManager();
    void CancelThumbnailWorkForShutdown();
    void StopLibraryWatchers();
    bool IsOfflineGeocodingEnabled() const;
    void SetOfflineGeocodingEnabled(bool enabled);

    using LibraryChangedCallback = std::function<void()>;
    using LibrarySubscriptionToken = uint64_t;
    LibrarySubscriptionToken AddLibraryChangedCallback(LibraryChangedCallback callback);
    void RemoveLibraryChangedCallback(LibrarySubscriptionToken token);

    // Repo access
    // 以下访问器供需要仓库特有操作的上层代码使用
    std::shared_ptr<data::ImageRepository> GetImageRepo() { return m_imageRepo; }
    std::shared_ptr<data::AlbumRepository> GetAlbumRepo() { return m_albumRepo; }
    std::shared_ptr<data::TagRepository> GetTagRepo() { return m_tagRepo; }
    std::shared_ptr<data::LocationRepository> GetLocationRepo() { return m_locationRepo; }

private:
    struct ThumbnailFlight {
        std::mutex mutex;
        std::condition_variable completedChanged;
        bool completed = false;
        bool result = false;
        bool cancelled = false;
        image::LoadFailure failure;
    };

    // 同一图片的待处理缩略图请求只保留最新流水号、视口代次和最高有效优先级
    struct PendingThumbnailRequest {
        uint64_t serial = 0;
        uint64_t viewportGeneration = 0;
        task::TaskPriority priority = task::TaskPriority::Low;
        std::function<bool()> shouldCancel;
    };

    PhotoManager();
    bool GenerateThumbnailCore(
        const models::ImageItem& item,
        const image::MediaCacheKey& cacheKey,
        uint64_t viewportGeneration = 0,
        std::function<bool()> requestCancelled = {}, image::LoadFailure* failure = nullptr);
    void NotifyThumbnailGenerated(int64_t imageId, const std::string& thumbnailPath);
    void NotifyThumbnailFailed(int64_t imageId, const image::LoadFailure& failure);
    void EraseThumbnailFailureLocked(int64_t imageId);
    void ScheduleMissingThumbnailBatch(uint64_t generation, int64_t afterId);
    void PruneObsoleteThumbnailCache();
    void RegisterLibraryRoot(const std::wstring& folderPath);
    void StartLibraryWatchers();
    void StartLibraryWatcher(const std::wstring& folderPath);
    void HandleFileChange(const watcher::FileChangeEvent& event);
    // 保护缩略图完成回调的读写；回调本身在锁外执行
    std::mutex m_callbackMutex;
    // 同一媒体缓存键的底层生成只允许一个 owner，其余调用共享结果
    std::mutex m_thumbnailFlightMutex;
    std::unordered_map<
        image::MediaCacheKey,
        std::shared_ptr<ThumbnailFlight>,
        image::MediaCacheKeyHash> m_thumbnailFlights;
    // 保护请求去重表和后台补全任务状态
    std::mutex m_thumbnailTaskMutex;
    std::unordered_map<int64_t, PendingThumbnailRequest> m_pendingThumbnailRequests;
    std::atomic<uint64_t> m_thumbnailViewportGeneration{ 0 };
    std::atomic<uint64_t> m_thumbnailRequestSerial{ 0 };
    std::atomic<uint64_t> m_thumbnailSubscriptionSerial{ 0 };
    std::atomic<uint64_t> m_backgroundThumbnailScanGeneration{ 0 };
    std::atomic<uint64_t> m_thumbnailExecutedCount{ 0 };
    std::atomic<uint64_t> m_thumbnailFailedCount{ 0 };
    std::atomic<uint64_t> m_thumbnailQueueWaitTotalMs{ 0 };
    std::atomic<uint64_t> m_thumbnailGenerateTotalMs{ 0 };
    std::atomic<uint64_t> m_thumbnailQueueWaitMaxMs{ 0 };
    std::atomic<uint64_t> m_visibleFirstThumbMs{ 0 };
    std::atomic<uint64_t> m_visibleFirstThumbGeneration{ 0 };
    std::atomic<int64_t> m_visibleFirstThumbStartTick{ 0 };
    std::atomic<uint64_t> m_dngPreviewFirstPaintMs{ 0 };
    // 取消路径节流计数器：每 64 次取消只写一行日志，避免 file I/O 串行化 worker。
    std::atomic<uint64_t> m_thumbnailCancelCount{ 0 };
    bool m_backgroundThumbnailScanScheduled = false;
    std::unordered_map<ThumbnailSubscriptionToken, ThumbnailGeneratedCallback>
        m_thumbnailGeneratedCallbacks;
    std::unordered_map<ThumbnailSubscriptionToken, ThumbnailFailedCallback> m_thumbnailFailedCallbacks;
    struct ThumbnailFailureEntry {
        image::LoadFailure failure;
        std::list<int64_t>::iterator orderPos;
    };
    mutable std::mutex m_failureMutex;
    std::list<int64_t> m_thumbnailFailureOrder;
    std::unordered_map<int64_t, ThumbnailFailureEntry> m_thumbnailFailures;
    std::shared_ptr<data::ImageRepository> m_imageRepo;
    std::shared_ptr<data::AlbumRepository> m_albumRepo;
    std::shared_ptr<data::TagRepository> m_tagRepo;
    std::shared_ptr<data::LocationRepository> m_locationRepo;
    std::unique_ptr<ScanManager> m_scanManager;
    std::mutex m_watcherMutex;
    std::vector<std::unique_ptr<watcher::FileWatcher>> m_libraryWatchers;
    std::unordered_set<std::wstring> m_watchedLibraryRoots;

    void NotifyLibraryChanged();
    void WatcherBatchLoop();
    void ProcessWatcherBatch(std::vector<watcher::FileChangeEvent> batch);
    void StartGeocodeBackfillAsync();
    void GeocodeBackfillWorker(const std::atomic<bool>& stopping);

    std::thread m_watcherBatchThread;
    std::atomic<bool> m_watcherBatchRunning{ false };
    std::mutex m_pendingWatcherMutex;
    std::condition_variable m_watcherCv;
    std::vector<watcher::FileChangeEvent> m_pendingWatcherEvents;
    std::chrono::steady_clock::time_point m_firstPendingWatcherEventTime;

    std::mutex m_libraryChangedMutex;
    std::atomic<LibrarySubscriptionToken> m_libraryChangedSerial{ 0 };
    std::unordered_map<LibrarySubscriptionToken, LibraryChangedCallback> m_libraryChangedCallbacks;
    data::GeocodeBackfillCoordinator m_geocodeCoordinator;
};

} // namespace mimage::core
