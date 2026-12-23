// [主要功能]: 照片管理核心单例实现
#include "pch.h"
#include "Core/Localization.h"
#include "Image/MediaFormats.h"
#include "PhotoManager.h"
#include "Data/Database.h"
#include "Data/ImageRepository.h"
#include "Data/AlbumRepository.h"
#include "Data/TagRepository.h"
#include "Data/LocationRepository.h"
#include "ScanManager.h"
#include "OfflineGeocoder.h"
#include "CacheManager.h"
#include "DiagnosticLog.h"
#include "Image/ThumbnailGenerator.h"
#include "Image/SourceIoGate.h"
#include "Task/TaskQueue.h"
#include "AiPreferences.h"
#include "AiSyncCoordinator.h"
#include "AiServiceController.h"

namespace mimage::core {
namespace {
const char* PriorityName(task::TaskPriority priority)
{
    switch (priority) {
    case task::TaskPriority::Critical: return "critical";
    case task::TaskPriority::High: return "high";
    case task::TaskPriority::Normal: return "normal";
    default: return "low";
    }
}

void UpdateAtomicMax(std::atomic<uint64_t>& target, uint64_t value)
{
    uint64_t current = target.load(std::memory_order_relaxed);
    while (current < value &&
        !target.compare_exchange_weak(
            current,
            value,
            std::memory_order_relaxed,
            std::memory_order_relaxed)) {
    }
}

int64_t SteadyTickMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

#ifdef _DEBUG
std::wstring DebugLogPath()
{
    wchar_t tempPath[MAX_PATH]{};
    if (GetTempPathW(static_cast<DWORD>(std::size(tempPath)), tempPath) == 0) {
        return L"photo_manager_debug.log";
    }
    return std::wstring(tempPath) + L"MImage_photo_manager_debug.log";
}
#endif

void WritePhotoManagerDebug(const std::string& message)
{
#ifdef _DEBUG
    std::ofstream log(fs::path(DebugLogPath()), std::ios::app);
    if (log) {
        log << message << "\n";
    }
#endif
    OutputDebugStringA((message + "\n").c_str());
}
}

// ===========================================================================
// Singleton
// ===========================================================================
// [核心方法]: 获取 PhotoManager 的全局单例实例
PhotoManager::PhotoManager()
{
    // Ensure dependent singletons initialize before PhotoManager so CRT static teardown
    // stops worker threads via ~PhotoManager before tearing down Database/OfflineGeocoder.
    (void)data::Database::Instance();
    (void)OfflineGeocoder::Instance();
    (void)AiSyncCoordinator::Instance();
}

PhotoManager& PhotoManager::Instance()
{
    static PhotoManager instance;
    return instance;
}

// ===========================================================================
// Initialize – create database + repositories + scan manager
// ===========================================================================
// 初始化应用目录和数据库
// [核心方法]: 初始化应用基础目录、SQLite 数据库连接、各实体数据仓库以及扫描器
bool PhotoManager::Initialize()
{
    // 获取本地应用数据目录 (LocalAppData)
    PWSTR localAppData = nullptr;
    HRESULT knownFolderHr = SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &localAppData);
    if (FAILED(knownFolderHr)) {
        WritePhotoManagerDebug("PhotoManager::Initialize failed: SHGetKnownFolderPath hr=" +
            std::to_string(static_cast<long>(knownFolderHr)));
        return false;
    }
    std::wstring basePath(localAppData);
    CoTaskMemFree(localAppData);

    // 创建应用的专属文件夹
    basePath += L"\\MImage";
    std::error_code createDirError;
    fs::create_directories(basePath, createDirError);
    if (createDirError) {
        WritePhotoManagerDebug("PhotoManager::Initialize failed: create_directories path=\"" +
            winrt::to_string(basePath) + "\" error=\"" + createDirError.message() + "\"");
        return false;
    }

    std::wstring dbPath = basePath + L"\\mimage.db";

    StopLibraryWatchers();

    if (!data::Database::Instance().Initialize(dbPath)) {
        WritePhotoManagerDebug("PhotoManager::Initialize failed: database error=\"" +
            data::Database::Instance().GetLastError() + "\"");
        return false;
    }

    try {
        auto& dbInst = data::Database::Instance();
        if (auto dbCatalog = dbInst.GetLibraryIdentity("catalog_id"); dbCatalog && !dbCatalog->empty()) {
            SyncCatalogIdentityFile(*dbCatalog);
        } else {
            const auto identity = ReadOrCreateCatalogIdentityFile();
            (void)dbInst.SetLibraryIdentity("catalog_id", identity);
        }
    } catch (const std::exception& ex) {
        DiagnosticLog::Write("AI", std::string("catalog identity reconciliation failed: ") + ex.what());
    } catch (...) {}

    // 实例化数据库访问仓库 (依赖注入)
    auto db = data::Database::Instance().GetHandle();
    m_imageRepo    = std::make_shared<data::ImageRepository>(db);
    m_albumRepo    = std::make_shared<data::AlbumRepository>(db);
    m_tagRepo      = std::make_shared<data::TagRepository>(db);
    m_locationRepo = std::make_shared<data::LocationRepository>(db);

    // 初始化扫描管理器
    m_scanManager = std::make_unique<ScanManager>(m_imageRepo, m_locationRepo, m_albumRepo);
    m_geocodeCoordinator.Reset();
    m_watcherBatchRunning.store(true, std::memory_order_release);
    m_watcherBatchThread = std::thread([this]() { WatcherBatchLoop(); });
    StartLibraryWatchers();
    StartGeocodeBackfillAsync();

    return true;
}

std::string PhotoManager::GetPerformanceSnapshot()
{
    auto queue = task::TaskQueue::Instance().Snapshot();
    size_t thumbnailRequests = 0;
    size_t thumbnailFlights = 0;
    {
        std::lock_guard<std::mutex> lock(m_thumbnailTaskMutex);
        thumbnailRequests = m_pendingThumbnailRequests.size();
    }
    {
        std::lock_guard<std::mutex> lock(m_thumbnailFlightMutex);
        thumbnailFlights = m_thumbnailFlights.size();
    }

    auto cacheBytes = CacheManager::Instance().GetTotalCacheSize();
    auto thumbExecuted = m_thumbnailExecutedCount.load(std::memory_order_relaxed);
    auto thumbFailed = m_thumbnailFailedCount.load(std::memory_order_relaxed);
    auto thumbAvgWait = thumbExecuted == 0
        ? 0
        : m_thumbnailQueueWaitTotalMs.load(std::memory_order_relaxed) / thumbExecuted;
    auto thumbAvgGenerate = thumbExecuted == 0
        ? 0
        : m_thumbnailGenerateTotalMs.load(std::memory_order_relaxed) / thumbExecuted;
    auto thumbMaxWait = m_thumbnailQueueWaitMaxMs.load(std::memory_order_relaxed);
    auto visibleFirstThumb = m_visibleFirstThumbMs.load(std::memory_order_relaxed);
    auto dngPreviewFirstPaint =
        m_dngPreviewFirstPaintMs.load(std::memory_order_relaxed);
    using i18n::Tr;
    std::ostringstream text;
    text << Tr("排队中 ", "Queue pending ") << queue.pending
         << " (C " << queue.criticalQueued
         << " / H " << queue.highQueued
         << " / N " << queue.normalQueued
         << " / L " << queue.lowQueued << Tr(")，运行中 ", "), active ")
         << queue.criticalActive << "/" << queue.highActive << "/"
         << queue.normalActive << "/"
         << queue.lowActive << Tr("，上限 ", ", limits ")
         << queue.criticalLimit << "/" << queue.highLimit << "/"
         << queue.normalLimit << "/" << queue.lowLimit
         << Tr("，已完成 ", ", completed ") << queue.completed
         << Tr("。缩略图请求 ", ". Thumbnail requests ") << thumbnailRequests
         << Tr("，合并请求 ", ", single-flight ") << thumbnailFlights
         << Tr("，已执行 ", ", executed ") << thumbExecuted
         << Tr("，失败 ", ", failed ") << thumbFailed
         << Tr("，平均等待 ", ", avg wait ") << thumbAvgWait << " ms"
         << Tr("，最长等待 ", ", max wait ") << thumbMaxWait << " ms"
         << Tr("，平均耗时 ", ", avg work ") << thumbAvgGenerate << " ms"
         << Tr("，首张可见缩略图 ", ", visible first thumb ") << visibleFirstThumb << " ms"
         << Tr("，DNG/RAW 首次显示 ", ", DNG/RAW first paint ") << dngPreviewFirstPaint << " ms"
         << Tr("，普通/RAW 磁盘读取平均等待 ", ", io gate avg normal/raw ")
         << image::SourceIoGate::AverageWaitMs(image::SourceIoClass::Normal)
         << "/"
         << image::SourceIoGate::AverageWaitMs(image::SourceIoClass::Raw)
         << " ms"
         << Tr("，磁盘缓存 ", ", total disk cache ") << (cacheBytes / (1024 * 1024)) << " MB.";
    return text.str();
}

void PhotoManager::RecordDngPreviewFirstPaintMs(uint64_t elapsedMs)
{
    m_dngPreviewFirstPaintMs.store(elapsedMs, std::memory_order_relaxed);
}

// ===========================================================================
// Image methods
// ===========================================================================
std::vector<models::ImageItem> PhotoManager::GetImages(int limit, int offset, bool ascending)
{
    if (!m_imageRepo) return {};
    return m_imageRepo->GetAll(limit, offset, ascending);
}

std::vector<models::TimelineBucket> PhotoManager::GetTimelineBuckets(bool ascending)
{
    if (!m_imageRepo) return {};
    return m_imageRepo->GetTimelineBuckets(ascending);
}

std::vector<models::ImageItem> PhotoManager::GetImagesByTimelineBucket(
    const std::string& bucketKey,
    int limit,
    int offsetInBucket,
    bool ascending)
{
    if (!m_imageRepo) return {};
    return m_imageRepo->GetImagesByTimelineBucket(
        bucketKey,
        limit,
        offsetInBucket,
        ascending);
}

std::vector<models::ImageItem> PhotoManager::GetImagesAfterCursor(
    int limit,
    const std::string& sortKey,
    int64_t id,
    bool ascending)
{
    if (!m_imageRepo) return {};
    return m_imageRepo->GetAfterCursor(limit, sortKey, id, ascending);
}

std::vector<models::ImageItem> PhotoManager::GetImagesByAlbum(
    int64_t albumId,
    int limit,
    int offset,
    bool ascending)
{
    if (!m_imageRepo) return {};
    return m_imageRepo->GetByAlbum(albumId, limit, offset, ascending);
}

std::vector<models::ImageItem> PhotoManager::GetImagesByAlbumAfterCursor(
    int64_t albumId,
    int limit,
    const std::string& sortKey,
    int64_t id,
    bool ascending)
{
    if (!m_imageRepo) return {};
    return m_imageRepo->GetByAlbumAfterCursor(
        albumId,
        limit,
        sortKey,
        id,
        ascending);
}

std::vector<models::ImageItem> PhotoManager::GetImagesByLocation(const std::string& location)
{
    if (!m_imageRepo) return {};
    return m_imageRepo->GetByLocation(location);
}

std::vector<models::ImageItem> PhotoManager::GetImagesByGpsCoordinate(double latitude, double longitude)
{
    if (!m_imageRepo) return {};
    return m_imageRepo->GetByGpsCoordinate(latitude, longitude);
}

std::vector<models::ImageItem> PhotoManager::GetImagesWithGps(int limit)
{
    if (!m_imageRepo) return {};
    return m_imageRepo->GetWithGps(limit);
}

std::vector<models::ImageItem> PhotoManager::GetImagesByGpsBounds(
    double minLatitude,
    double maxLatitude,
    double minLongitude,
    double maxLongitude,
    int limit)
{
    if (!m_imageRepo) return {};
    return m_imageRepo->GetByGpsBounds(minLatitude, maxLatitude, minLongitude, maxLongitude, limit);
}

std::vector<models::ImageItem> PhotoManager::GetFavorites()
{
    if (!m_imageRepo) return {};
    return m_imageRepo->GetFavorites();
}

std::vector<models::ImageItem> PhotoManager::Search(const std::string& query, int limit)
{
    if (!m_imageRepo) return {};
    return m_imageRepo->Search(query, limit);
}

int PhotoManager::GetImageCount()
{
    if (!m_imageRepo) return 0;
    return m_imageRepo->GetCount();
}

int PhotoManager::GetAlbumImageCount(int64_t albumId)
{
    if (!m_imageRepo) return 0;
    return m_imageRepo->GetCountByAlbum(albumId);
}

std::optional<models::ImageItem> PhotoManager::GetImageById(int64_t id)
{
    if (!m_imageRepo) return std::nullopt;
    return m_imageRepo->GetById(id);
}

std::optional<models::ImageItem> PhotoManager::GetImageByPath(const std::string& path)
{
    if (!m_imageRepo) return std::nullopt;
    return m_imageRepo->GetByPath(path);
}

int PhotoManager::GetImagePositionByPath(const std::string& path, bool ascending)
{
    if (!m_imageRepo) return -1;
    return m_imageRepo->GetPositionByPath(path, ascending);
}

bool PhotoManager::ToggleFavorite(int64_t id)
{
    if (!m_imageRepo) return false;
    return m_imageRepo->ToggleFavorite(id);
}

void PhotoManager::PublishRemoval(const std::vector<int64_t>& ids, bool albumOnly, bool undo)
{
    if (!albumOnly && !undo) {
        {
            std::lock_guard lock(m_failureMutex);
            for (auto id : ids) EraseThumbnailFailureLocked(id);
        }
        AiSyncCoordinator::Instance().MarkDeletedIds(ids);
    } else {
        AiSyncCoordinator::Instance().MarkDirtyIds(ids);
    }
    NotifyLibraryChanged();
}

bool PhotoManager::DeleteImage(int64_t id)
{
    if (!m_imageRepo) return false;
    bool deleted = m_imageRepo->Delete(id);
    if (deleted) PublishRemoval({id}, false, false);
    return deleted;
}

// ===========================================================================
// Album methods
// ===========================================================================
std::vector<models::AlbumItem> PhotoManager::GetAlbums()
{
    if (!m_albumRepo) return {};
    return m_albumRepo->GetAll();
}

int64_t PhotoManager::CreateAlbum(const std::string& name)
{
    if (!m_albumRepo) return -1;
    return m_albumRepo->Create(name);
}

bool PhotoManager::DeleteAlbum(int64_t id)
{
    if (!m_albumRepo) return false;
    auto affectedIds = m_albumRepo->GetImageIds(id);
    const bool ok = m_albumRepo->Delete(id);
    if (ok && !affectedIds.empty()) {
        AiSyncCoordinator::Instance().MarkDirtyIds(std::move(affectedIds));
    }
    return ok;
}

bool PhotoManager::RenameAlbum(int64_t id, const std::string& name)
{
    if (!m_albumRepo) return false;
    const bool ok = m_albumRepo->Rename(id, name);
    if (ok) {
        auto affectedIds = m_albumRepo->GetImageIds(id);
        if (!affectedIds.empty()) AiSyncCoordinator::Instance().MarkDirtyIds(std::move(affectedIds));
    }
    return ok;
}

bool PhotoManager::AddImageToAlbum(int64_t albumId, int64_t imageId)
{
    if (!m_albumRepo) return false;
    const bool ok = m_albumRepo->AddImage(albumId, imageId);
    if (ok && imageId > 0) AiSyncCoordinator::Instance().MarkDirtyIds({ imageId });
    return ok;
}

bool PhotoManager::RemoveImageFromAlbum(int64_t albumId, int64_t imageId)
{
    if (!m_albumRepo) return false;
    const bool ok = m_albumRepo->RemoveImage(albumId, imageId);
    if (ok && imageId > 0) AiSyncCoordinator::Instance().MarkDirtyIds({ imageId });
    return ok;
}

// ===========================================================================
// Tag methods
// ===========================================================================
std::vector<std::string> PhotoManager::GetAllTags()
{
    if (!m_tagRepo) return {};
    return m_tagRepo->GetAllTags();
}

std::vector<std::string> PhotoManager::GetTagsForImage(int64_t imageId)
{
    if (!m_tagRepo) return {};
    return m_tagRepo->GetTagsForImage(imageId);
}

bool PhotoManager::SetImageTags(int64_t imageId, const std::vector<std::string>& tags)
{
    if (!m_tagRepo) return false;
    const bool ok = m_tagRepo->SetImageTags(imageId, tags);
    if (ok && imageId > 0) AiSyncCoordinator::Instance().MarkDirtyIds({ imageId });
    return ok;
}

// ===========================================================================
// Location methods
// ===========================================================================
std::vector<std::string> PhotoManager::GetAllLocations()
{
    if (!m_imageRepo) return {};
    return m_imageRepo->GetAllLocations();
}

std::vector<models::LocationItem> PhotoManager::GetMapData()
{
    if (!m_locationRepo) return {};
    return m_locationRepo->GetAllWithImageCount();
}

// ===========================================================================
// Scanning
// ===========================================================================
int PhotoManager::ScanFolder(const std::wstring& folderPath)
{
    return ScanFolderDetailed(folderPath).imported;
}

ScanResult PhotoManager::ScanFolderDetailed(const std::wstring& folderPath, int64_t targetAlbumId)
{
    if (!m_scanManager) {
        return { 0, 0, 0, "Photo manager is not initialized", 0 };
    }
    auto result = m_scanManager->ScanFolderDetailed(folderPath, nullptr, targetAlbumId);
    std::error_code ec;
    if (fs::is_directory(folderPath, ec) && !ec) {
        RegisterLibraryRoot(folderPath);
    }
    if (result.imported > 0 || result.addedToAlbum > 0) {
        AiSyncCoordinator::Instance().EnqueueFullDeltaSyncAsync();
    }
    return result;
}

ScanResult PhotoManager::ImportImageFile(const std::wstring& filePath, int64_t targetAlbumId)
{
    if (!m_scanManager) {
        return { 0, 0, 0, "Photo manager is not initialized", 0 };
    }
    auto result = m_scanManager->ScanFilePath(filePath, targetAlbumId);
    if ((result.imported > 0 || result.addedToAlbum > 0) && m_imageRepo) {
        if (auto item = m_imageRepo->GetByPath(winrt::to_string(filePath))) {
            AiSyncCoordinator::Instance().MarkDirtyIds({ item->id });
        } else {
            AiSyncCoordinator::Instance().EnqueueFullDeltaSyncAsync();
        }
    }
    return result;
}

// ---------------------------------------------------------------------------
// Helper: check whether an extension is a known RAW format
// ---------------------------------------------------------------------------
void PhotoManager::RegisterLibraryRoot(const std::wstring& folderPath)
{
    auto db = data::Database::Instance().GetHandle();
    if (!db || folderPath.empty()) {
        return;
    }

    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(
            db,
            "INSERT OR IGNORE INTO library_roots(path) VALUES(?);",
            -1,
            &statement,
            nullptr) == SQLITE_OK) {
        auto path = winrt::to_string(folderPath);
        sqlite3_bind_text(
            statement,
            1,
            path.c_str(),
            -1,
            SQLITE_TRANSIENT);
        sqlite3_step(statement);
    }
    sqlite3_finalize(statement);
    StartLibraryWatcher(folderPath);
}

void PhotoManager::StartLibraryWatchers()
{
    auto db = data::Database::Instance().GetHandle();
    if (!db) {
        return;
    }

    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(
            db,
            "SELECT path FROM library_roots ORDER BY path;",
            -1,
            &statement,
            nullptr) != SQLITE_OK) {
        return;
    }

    std::vector<std::wstring> roots;
    while (sqlite3_step(statement) == SQLITE_ROW) {
        auto text = reinterpret_cast<const char*>(
            sqlite3_column_text(statement, 0));
        if (text) {
            roots.emplace_back(winrt::to_hstring(text).c_str());
        }
    }
    sqlite3_finalize(statement);

    for (auto const& root : roots) {
        StartLibraryWatcher(root);
    }
}

void PhotoManager::StartLibraryWatcher(const std::wstring& folderPath)
{
    std::error_code ec;
    if (!fs::is_directory(folderPath, ec) || ec) {
        DiagnosticLog::Write(
            "WATCH",
            "library root unavailable path=" +
                winrt::to_string(folderPath));
        return;
    }

    std::lock_guard<std::mutex> lock(m_watcherMutex);
    if (m_watchedLibraryRoots.contains(folderPath)) {
        return;
    }

    auto fileWatcher = std::make_unique<watcher::FileWatcher>();
    if (!fileWatcher->Watch(
            folderPath,
            [this](watcher::FileChangeEvent const& event) {
                HandleFileChange(event);
            })) {
        DiagnosticLog::Write(
            "WATCH",
            "unable to watch path=" + winrt::to_string(folderPath));
        return;
    }

    m_watchedLibraryRoots.insert(folderPath);
    m_libraryWatchers.push_back(std::move(fileWatcher));
    DiagnosticLog::Write(
        "WATCH",
        "watching path=" + winrt::to_string(folderPath));
}

PhotoManager::~PhotoManager()
{
    CancelThumbnailWorkForShutdown();
    StopLibraryWatchers();
    task::TaskQueue::ShutdownIfInitialized(true);
}

void PhotoManager::CancelThumbnailWorkForShutdown()
{
    CancelMissingThumbnailGeneration();
    m_thumbnailViewportGeneration.fetch_add(1, std::memory_order_acq_rel);
    {
        std::lock_guard<std::mutex> lock(m_thumbnailTaskMutex);
        m_pendingThumbnailRequests.clear();
    }
}

void PhotoManager::StopLibraryWatchers()
{
    m_geocodeCoordinator.Stop();

    if (m_watcherBatchRunning.exchange(false, std::memory_order_acq_rel)) {
        m_watcherCv.notify_all();
        if (m_watcherBatchThread.joinable()) {
            m_watcherBatchThread.join();
        }
    }

    std::lock_guard<std::mutex> lock(m_watcherMutex);
    for (auto& watcher : m_libraryWatchers) {
        if (watcher) watcher->Stop();
    }
    m_libraryWatchers.clear();
    m_watchedLibraryRoots.clear();
}

bool PhotoManager::IsOfflineGeocodingEnabled() const
{
    return AiPreferences::GetOfflineGeocodingEnabled();
}

void PhotoManager::SetOfflineGeocodingEnabled(bool enabled)
{
    AiPreferences::SetOfflineGeocodingEnabled(enabled);
    DiagnosticLog::Write(
        "GEO",
        std::string("offline geocoding switch set enabled=") + (enabled ? "true" : "false"));
    if (enabled) {
        m_geocodeCoordinator.Reset();
        StartGeocodeBackfillAsync();
    } else {
        m_geocodeCoordinator.Stop();
    }
}

void PhotoManager::StartGeocodeBackfillAsync()
{
    if (!AiPreferences::GetOfflineGeocodingEnabled()) {
        return;
    }
    m_geocodeCoordinator.Start(
        []() {
            return AiPreferences::GetOfflineGeocodingEnabled() &&
                OfflineGeocoder::Instance().IsAvailable();
        },
        [this](const std::atomic<bool>& stopping) { GeocodeBackfillWorker(stopping); });
}

void PhotoManager::GeocodeBackfillWorker(const std::atomic<bool>& stopping)
{
    try {
        std::unique_ptr<sqlite3, decltype(&sqlite3_close)> writeDb(
            data::Database::Instance().OpenWriteConnection(),
            &sqlite3_close);
        if (!writeDb || stopping.load(std::memory_order_acquire)) {
            return;
        }

        const auto summary = data::BackfillPendingLocations(
            writeDb.get(),
            OfflineGeocoder::Instance(),
            stopping,
            500);
        writeDb.reset();

        if (summary.updated > 0) {
            const bool stoppedEarly = stopping.load(std::memory_order_acquire);
            DiagnosticLog::Write(
                "GEO",
                "backfill updated=" + std::to_string(summary.updated) +
                    " scanned=" + std::to_string(summary.scanned) +
                    " failedUpdates=" + std::to_string(summary.failedUpdates) +
                    " cacheFailedBatches=" + std::to_string(summary.cacheFailedBatches) +
                    " stoppedEarly=" + std::string(stoppedEarly ? "true" : "false"));
            AiSyncCoordinator::Instance().MarkDirtyIds(summary.updatedIds);
            if (!stoppedEarly) {
                NotifyLibraryChanged();
            }
        }
    } catch (const std::exception& ex) {
        DiagnosticLog::Write("GEO", std::string("backfill worker failed: ") + ex.what());
    } catch (...) {
        DiagnosticLog::Write("GEO", "backfill worker failed: unknown exception");
    }
}

PhotoManager::LibrarySubscriptionToken PhotoManager::AddLibraryChangedCallback(LibraryChangedCallback callback)
{
    if (!callback) return 0;
    auto token = m_libraryChangedSerial.fetch_add(1, std::memory_order_relaxed) + 1;
    std::lock_guard<std::mutex> lock(m_libraryChangedMutex);
    m_libraryChangedCallbacks.emplace(token, std::move(callback));
    return token;
}

void PhotoManager::RemoveLibraryChangedCallback(LibrarySubscriptionToken token)
{
    if (token == 0) return;
    std::lock_guard<std::mutex> lock(m_libraryChangedMutex);
    m_libraryChangedCallbacks.erase(token);
}

void PhotoManager::NotifyLibraryChanged()
{
    std::vector<LibraryChangedCallback> callbacks;
    {
        std::lock_guard<std::mutex> lock(m_libraryChangedMutex);
        for (const auto& [token, cb] : m_libraryChangedCallbacks) {
            if (cb) callbacks.push_back(cb);
        }
    }
    for (const auto& cb : callbacks) {
        try {
            cb();
        } catch (...) {
            DiagnosticLog::Write("WATCH", "Exception in LibraryChangedCallback");
        }
    }
}

void PhotoManager::HandleFileChange(const watcher::FileChangeEvent& event)
{
    if (!m_watcherBatchRunning.load(std::memory_order_acquire)) {
        return;
    }

    {
        std::lock_guard<std::mutex> lock(m_pendingWatcherMutex);
        if (m_pendingWatcherEvents.empty()) {
            m_firstPendingWatcherEventTime = std::chrono::steady_clock::now();
        }
        m_pendingWatcherEvents.push_back(event);
    }
    m_watcherCv.notify_one();
}

void PhotoManager::WatcherBatchLoop()
{
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);

    while (m_watcherBatchRunning.load(std::memory_order_acquire)) {
        std::unique_lock<std::mutex> lock(m_pendingWatcherMutex);
        m_watcherCv.wait(lock, [this]() {
            return !m_watcherBatchRunning.load(std::memory_order_acquire) ||
                   !m_pendingWatcherEvents.empty();
        });

        if (!m_watcherBatchRunning.load(std::memory_order_acquire)) {
            break;
        }

        constexpr auto kDebounceQuiet = std::chrono::milliseconds(500);
        constexpr auto kMaxDebounce = std::chrono::milliseconds(2000);

        while (true) {
            const auto now = std::chrono::steady_clock::now();
            const auto totalElapsed = now - m_firstPendingWatcherEventTime;

            if (totalElapsed >= kMaxDebounce) {
                break;
            }

            auto remainingQuiet = kDebounceQuiet;
            auto remainingMax = std::chrono::duration_cast<std::chrono::milliseconds>(kMaxDebounce - totalElapsed);
            auto waitTime = std::min(remainingQuiet, remainingMax);

            if (m_watcherCv.wait_for(lock, waitTime) == std::cv_status::no_timeout) {
                if (!m_watcherBatchRunning.load(std::memory_order_acquire)) {
                    break;
                }
                // New event arrived, continue waiting for quiet period
            } else {
                // Quiet timeout of 500ms reached!
                break;
            }
        }

        if (!m_watcherBatchRunning.load(std::memory_order_acquire)) {
            break;
        }

        auto batch = std::move(m_pendingWatcherEvents);
        m_pendingWatcherEvents.clear();
        lock.unlock();

        if (!batch.empty()) {
            ProcessWatcherBatch(std::move(batch));
        }
    }
}

void PhotoManager::ProcessWatcherBatch(std::vector<watcher::FileChangeEvent> batch)
{
    if (!m_scanManager || !m_imageRepo) return;

    int changesCount = 0;

    for (const auto& event : batch) {
        ScanResult result;
        switch (event.type) {
        case watcher::FileChangeType::Renamed:
            result = m_scanManager->MoveFilePath(event.oldPath, event.filePath);
            break;
        case watcher::FileChangeType::Removed:
        {
            const auto pathStr = winrt::to_string(event.filePath);
            auto existingItem = m_imageRepo->GetByPath(pathStr);
            if (existingItem.has_value() && m_imageRepo->DeleteByPath(pathStr)) {
                {
                    std::lock_guard lock(m_failureMutex);
                    EraseThumbnailFailureLocked(existingItem->id);
                }
                AiSyncCoordinator::Instance().MarkDeletedIds({ existingItem->id });
                result.imported = 1;
                result.detail = "Removed image record: " + pathStr;
            } else {
                auto doomedIds = m_imageRepo->GetIdsByPrefix(pathStr);
                int count = m_imageRepo->DeleteByPrefix(pathStr);
                if (count > 0) {
                    if (!doomedIds.empty()) {
                        {
                            std::lock_guard lock(m_failureMutex);
                            for (int64_t doomedId : doomedIds) {
                                EraseThumbnailFailureLocked(doomedId);
                            }
                        }
                        AiSyncCoordinator::Instance().MarkDeletedIds(std::move(doomedIds));
                    }
                    result.imported = count;
                    result.detail = "Removed directory with " + std::to_string(count) + " records: " + pathStr;
                }
            }
            break;
        }
        case watcher::FileChangeType::Added:
        {
            std::error_code ec;
            if (fs::is_directory(event.filePath, ec) && !ec) {
                result = m_scanManager->ScanFolderDetailed(event.filePath);
            } else {
                result = m_scanManager->ScanFilePath(event.filePath);
            }
            break;
        }
        case watcher::FileChangeType::Modified:
            result = m_scanManager->RefreshFilePath(event.filePath);
            break;
        }

        if (result.imported > 0) {
            changesCount += result.imported;
            auto item = m_imageRepo->GetByPath(winrt::to_string(event.filePath));
            if (item.has_value() && !IsThumbnailCurrent(*item)) {
                RequestThumbnail(item->id, task::TaskPriority::Low, 0);
            }
            if (event.type != watcher::FileChangeType::Removed) {
                std::error_code ec;
                if (fs::is_directory(event.filePath, ec) && !ec) {
                    AiSyncCoordinator::Instance().EnqueueFullDeltaSyncAsync();
                } else if (item.has_value()) {
                    AiSyncCoordinator::Instance().MarkDirtyIds({ item->id });
                } else if (event.type == watcher::FileChangeType::Renamed && result.imported > 1) {
                    AiSyncCoordinator::Instance().EnqueueFullDeltaSyncAsync();
                }
            }
        }

        DiagnosticLog::Write(
            "WATCH",
            "batch event path=" + winrt::to_string(event.filePath) +
            " result=" + result.detail);
    }

    if (changesCount > 0) {
        DiagnosticLog::Write("WATCH", "batch completed with " + std::to_string(changesCount) + " changes, notifying UI");
        NotifyLibraryChanged();
    }
}

// ===========================================================================
// Thumbnails
// ===========================================================================
PhotoManager::ThumbnailSubscriptionToken PhotoManager::AddThumbnailGeneratedCallback(
    ThumbnailGeneratedCallback callback)
{
    if (!callback) {
        return 0;
    }

    auto token = m_thumbnailSubscriptionSerial.fetch_add(
        1,
        std::memory_order_relaxed) + 1;
    std::lock_guard<std::mutex> lock(m_callbackMutex);
    m_thumbnailGeneratedCallbacks.emplace(token, std::move(callback));
    return token;
}

void PhotoManager::RemoveThumbnailGeneratedCallback(ThumbnailSubscriptionToken token)
{
    if (token == 0) {
        return;
    }
    std::lock_guard<std::mutex> lock(m_callbackMutex);
    m_thumbnailGeneratedCallbacks.erase(token);
    m_thumbnailFailedCallbacks.erase(token);
}

PhotoManager::ThumbnailSubscriptionToken PhotoManager::AddThumbnailFailedCallback(ThumbnailFailedCallback callback) {
    if (!callback) return 0;
    auto token = ++m_thumbnailSubscriptionSerial;
    std::lock_guard lock(m_callbackMutex);
    m_thumbnailFailedCallbacks.emplace(token, std::move(callback));
    return token;
}

void PhotoManager::EraseThumbnailFailureLocked(int64_t imageId) {
    auto found = m_thumbnailFailures.find(imageId);
    if (found == m_thumbnailFailures.end()) return;
    m_thumbnailFailureOrder.erase(found->second.orderPos);
    m_thumbnailFailures.erase(found);
}

image::LoadFailure PhotoManager::GetThumbnailFailure(int64_t imageId) const {
    std::lock_guard lock(m_failureMutex);
    auto found = m_thumbnailFailures.find(imageId);
    return found == m_thumbnailFailures.end() ? image::LoadFailure{} : found->second.failure;
}

void PhotoManager::NotifyThumbnailFailed(int64_t imageId, const image::LoadFailure& failure) {
    if (!failure || failure.IsCancelled()) return;
    constexpr size_t kMaxThumbnailFailures = 4096;
    {
        std::lock_guard lock(m_failureMutex);
        auto found = m_thumbnailFailures.find(imageId);
        if (found != m_thumbnailFailures.end()) {
            found->second.failure = failure;
            m_thumbnailFailureOrder.splice(m_thumbnailFailureOrder.begin(), m_thumbnailFailureOrder, found->second.orderPos);
        } else {
            while (m_thumbnailFailureOrder.size() >= kMaxThumbnailFailures) {
                const int64_t oldestId = m_thumbnailFailureOrder.back();
                m_thumbnailFailureOrder.pop_back();
                m_thumbnailFailures.erase(oldestId);
            }
            m_thumbnailFailureOrder.push_front(imageId);
            m_thumbnailFailures.emplace(imageId, ThumbnailFailureEntry{ failure, m_thumbnailFailureOrder.begin() });
        }
    }
    std::vector<ThumbnailFailedCallback> callbacks;
    {
        std::lock_guard lock(m_callbackMutex);
        for (const auto& [token, callback] : m_thumbnailFailedCallbacks) {
            (void)token;
            callbacks.push_back(callback);
        }
    }
    for (const auto& callback : callbacks) {
        try { callback(imageId, failure); }
        catch (...) { DiagnosticLog::Write("LOAD", "thumbnail failure observer threw"); }
    }
}

void PhotoManager::NotifyThumbnailGenerated(
    int64_t imageId,
    const std::string& thumbnailPath)
{
    {
        std::lock_guard lock(m_failureMutex);
        EraseThumbnailFailureLocked(imageId);
    }
    std::vector<ThumbnailGeneratedCallback> callbacks;
    {
        std::lock_guard<std::mutex> lock(m_callbackMutex);
        callbacks.reserve(m_thumbnailGeneratedCallbacks.size());
        for (auto const& [token, callback] : m_thumbnailGeneratedCallbacks) {
            (void)token;
            callbacks.push_back(callback);
        }
    }

    for (auto const& callback : callbacks) {
        try { callback(imageId, thumbnailPath); }
        catch (...) { DiagnosticLog::Write("LOAD", "thumbnail success observer threw"); }
    }
}

// [核心方法]: 开始新的缩略图视口并返回代数编号，抛弃旧代数中低优先级的任务
uint64_t PhotoManager::BeginThumbnailViewport()
{
    auto generation = m_thumbnailViewportGeneration.fetch_add(1, std::memory_order_acq_rel) + 1;
    m_visibleFirstThumbGeneration.store(0, std::memory_order_release);
    m_visibleFirstThumbStartTick.store(SteadyTickMs(), std::memory_order_release);
    size_t removedStale = 0;
    {
        std::lock_guard<std::mutex> lock(m_thumbnailTaskMutex);
        for (auto it = m_pendingThumbnailRequests.begin();
             it != m_pendingThumbnailRequests.end();) {
            if (it->second.viewportGeneration != 0 &&
                it->second.viewportGeneration != generation) {
                it = m_pendingThumbnailRequests.erase(it);
                ++removedStale;
            }
            else {
                ++it;
            }
        }
    }

    // 主动清空 High 队列中等待的旧 viewport 缩略图任务。
    // 这些任务的 lambda 仍然持有旧的 generation，即使执行也会被 cancel 检查拦截；
    // 但弹出和执行 cancel 路径本身占用 worker 时间（含日志 I/O 和锁竞争）。
    // 直接清空队列可以立即释放 worker 槽位，使新 viewport 的 High 任务更快运行。
    size_t viewportCleared =
        task::TaskQueue::Instance().ClearViewportThumbnailQueue();

    DiagnosticLog::Write(
        "THUMB",
        "begin viewport generation=" + std::to_string(generation) +
        " removedStale=" + std::to_string(removedStale) +
        " viewportCleared=" + std::to_string(viewportCleared) +
        " queuePending=" + std::to_string(task::TaskQueue::Instance().PendingCount()));
    return generation;
}

// 统一校验数据库记录是否指向当前源文件指纹和管线版本对应的缩略图。
uint64_t PhotoManager::CurrentThumbnailViewportGeneration() const
{
    return m_thumbnailViewportGeneration.load(std::memory_order_acquire);
}

static bool IsEligibleSmallImageDirectBypass(const models::ImageItem& item, const std::wstring& sourcePath)
{
    if (image::formats::IsRawPath(sourcePath) || image::formats::IsVideoPath(sourcePath)) {
        return false;
    }
    auto dot = sourcePath.find_last_of(L'.');
    if (dot == std::wstring::npos) return false;
    std::wstring ext = sourcePath.substr(dot);
    for (auto& c : ext) c = static_cast<wchar_t>(std::towlower(c));
    if (ext != L".jpg" && ext != L".jpeg" && ext != L".png" && ext != L".webp" && ext != L".bmp") {
        return false;
    }
    if (item.fileSize <= 0 || item.fileSize > 2 * 1024 * 1024) {
        return false;
    }
    if (item.width <= 0 || item.width > 960 || item.height <= 0 || item.height > 960) {
        return false;
    }
    if (item.orientation > 1) {
        return false;
    }
    std::error_code ec;
    return fs::is_regular_file(sourcePath, ec) && !ec;
}

bool PhotoManager::IsThumbnailCurrent(const models::ImageItem& item) const
{
    if (item.filePath.empty() || item.thumbnailPath.empty()) {
        return false;
    }

    auto sourcePath = std::wstring(winrt::to_hstring(item.filePath));

    // FAST-01: 小图免生成直读快径 – 若 thumbnailPath 直接指向源图且源图存在，视为有效当前缩略图
    if (item.thumbnailPath == item.filePath) {
        std::error_code ec;
        return fs::is_regular_file(sourcePath, ec) && !ec;
    }
    auto cacheKey = image::ThumbnailGenerator::BuildCacheKey(sourcePath);
    auto expectedPath = image::ThumbnailGenerator::GetCachePath(
        cacheKey,
        CacheManager::Instance().GetThumbnailDir());
    auto storedPath = std::wstring(winrt::to_hstring(item.thumbnailPath));
    if (storedPath != expectedPath) {
        return false;
    }

    std::error_code ec;
    return fs::is_regular_file(expectedPath, ec) && !ec;
}

bool PhotoManager::GenerateThumbnail(int64_t imageId, uint64_t viewportGeneration,
    std::function<bool()> shouldCancel, image::LoadFailure* failure)
{
    if (imageId <= 0 || !m_imageRepo) return false;
    if (shouldCancel && shouldCancel()) return false;
    if (viewportGeneration != 0 && CurrentThumbnailViewportGeneration() != viewportGeneration) return false;

    auto opt = m_imageRepo->GetById(imageId);
    if (!opt.has_value()) {
        if (failure) *failure = { image::LoadError::Missing, "图片数据库记录不存在", 0, {} };
        return false;
    }
    auto item = *opt;
    auto sourcePath = std::wstring(winrt::to_hstring(item.filePath));
    auto cacheKey = image::ThumbnailGenerator::BuildCacheKey(sourcePath);

    std::shared_ptr<ThumbnailFlight> flight;
    bool isOwner = false;
    {
        std::lock_guard<std::mutex> lock(m_thumbnailFlightMutex);
        auto found = m_thumbnailFlights.find(cacheKey);
        if (found != m_thumbnailFlights.end()) {
            flight = found->second;
        }
        else {
            flight = std::make_shared<ThumbnailFlight>();
            m_thumbnailFlights.emplace(cacheKey, flight);
            isOwner = true;
        }
    }

    if (!isOwner) {
        DiagnosticLog::Write(
            "THUMB",
            "single-flight join image=" + std::to_string(imageId));
        std::unique_lock<std::mutex> lock(flight->mutex);
        image::LoadBudget waitBudget(shouldCancel);
        while (!flight->completed) {
            if (waitBudget.Stop()) {
                if (failure) *failure = waitBudget.Failure("等待缩略图生成");
                return false;
            }
            if ((shouldCancel && shouldCancel()) ||
                (viewportGeneration != 0 && CurrentThumbnailViewportGeneration() != viewportGeneration)) {
                return false;
            }
            flight->completedChanged.wait_for(lock, std::chrono::milliseconds(20));
        }
        const bool result = flight->result;
        const bool ownerCancelled = flight->cancelled;
        if (failure) *failure = flight->failure;
        lock.unlock();
        // A new live request must not inherit a cancelled owner's failure.
        if (!result && ownerCancelled && (!shouldCancel || !shouldCancel()) &&
            (viewportGeneration == 0 || CurrentThumbnailViewportGeneration() == viewportGeneration)) {
            return GenerateThumbnail(imageId, viewportGeneration, std::move(shouldCancel), failure);
        }
        return result;
    }

    bool result = false;
    image::LoadFailure outcome;
    try {
        result = GenerateThumbnailCore(item, cacheKey, viewportGeneration, shouldCancel, &outcome);
    }
    catch (const std::exception& e) {
        outcome = { image::LoadError::Unexpected, "缩略图任务", 0, e.what() };
        DiagnosticLog::Write(
            "THUMB",
            "single-flight owner exception image=" + std::to_string(imageId) +
            " message=" + e.what());
    }
    catch (...) {
        outcome = { image::LoadError::Unexpected, "缩略图任务", 0, {} };
        DiagnosticLog::Write(
            "THUMB",
            "single-flight owner unknown exception image=" + std::to_string(imageId));
    }

    {
        std::lock_guard<std::mutex> lock(m_thumbnailFlightMutex);
        auto found = m_thumbnailFlights.find(cacheKey);
        if (found != m_thumbnailFlights.end() && found->second == flight) {
            m_thumbnailFlights.erase(found);
        }
    }

    {
        std::lock_guard<std::mutex> lock(flight->mutex);
        flight->result = result;
        flight->failure = outcome;
        flight->cancelled = !result && ((shouldCancel && shouldCancel()) ||
            (viewportGeneration != 0 && CurrentThumbnailViewportGeneration() != viewportGeneration));
        flight->completed = true;
    }
    flight->completedChanged.notify_all();
    if (failure) *failure = outcome;
    return result;
}

// 实际执行缩略图生成操作并保存路径到数据库中
bool PhotoManager::GenerateThumbnailCore(
    const models::ImageItem& item,
    const image::MediaCacheKey& cacheKey,
    uint64_t viewportGeneration,
    std::function<bool()> requestCancelled, image::LoadFailure* failure)
{
    if (!m_imageRepo) return false;

    const auto imageId = item.id;
    auto thumbDir = CacheManager::Instance().GetThumbnailDir();
    auto shouldCancel = [this, viewportGeneration, requestCancelled]() {
        return (requestCancelled && requestCancelled()) || (viewportGeneration != 0 &&
            m_thumbnailViewportGeneration.load(std::memory_order_acquire) !=
                viewportGeneration);
    };
    if (shouldCancel()) {
        return false;
    }
    // 只有数据库路径与当前源文件指纹对应的缓存路径一致时才命中。
    if (IsThumbnailCurrent(item)) {
        if (shouldCancel()) return false;
        NotifyThumbnailGenerated(imageId, item.thumbnailPath);
        return true;
    }

    auto hPath = winrt::to_hstring(item.filePath);
    std::wstring sourcePath(hPath.c_str());

    // FAST-01: 小图免生成直读快径 (<=960px 无旋转标准小图直接复用原图路径)
    if (IsEligibleSmallImageDirectBypass(item, sourcePath)) {
        if (shouldCancel()) return false;
        std::string sourcePathStr = winrt::to_string(sourcePath);
        uint32_t dominantColor = item.dominantColor;
        if (dominantColor == 0) {
            dominantColor = image::ThumbnailGenerator::ExtractDominantColorFromPath(sourcePath);
        }
        // Only bypass full generation when WIC verified the file is genuinely decodable.
        if (dominantColor != 0) {
            bool updated = m_imageRepo->UpdateThumbnail(imageId, sourcePathStr, dominantColor);
            if (updated) {
                AiSyncCoordinator::Instance().MarkDirtyIds({ imageId });
                NotifyThumbnailGenerated(imageId, sourcePathStr);
                return true;
            }
        }
    }

    const bool isRaw = image::formats::IsRawPath(sourcePath);

    uint32_t dominantColor = item.dominantColor;
    std::wstring thumbPath;
    try {
        if (isRaw) {
            thumbPath = image::ThumbnailGenerator::GenerateFromRaw(
                cacheKey,
                thumbDir,
                shouldCancel, failure, &dominantColor);
        }
        else {
            thumbPath = image::ThumbnailGenerator::Generate(
                cacheKey,
                thumbDir,
                shouldCancel, failure, &dominantColor);
        }
    }
    catch (const std::exception& error) {
        if (failure) *failure = { image::LoadError::Unexpected, "生成缩略图", 0, error.what() };
        return false;
    }
    catch (...) {
        if (failure) *failure = { image::LoadError::Unexpected, "生成缩略图", 0, {} };
        return false;
    }

    if (thumbPath.empty() || shouldCancel()) return false;

    std::string thumbPathStr = winrt::to_string(thumbPath);
    bool updated = m_imageRepo->UpdateThumbnail(imageId, thumbPathStr, dominantColor);
    if (!updated && failure) *failure = { image::LoadError::Cache, "保存缩略图数据库记录", 0, {} };
    if (updated) {
        AiSyncCoordinator::Instance().MarkDirtyIds({ imageId });
        NotifyThumbnailGenerated(imageId, thumbPathStr);
    }
    return updated;
}

// 请求生成缩略图 (放入后台任务队列)
void PhotoManager::RequestThumbnail(
    int64_t imageId,
    task::TaskPriority priority,
    uint64_t viewportGeneration,
    std::function<bool()> shouldCancel)
{
    if (imageId <= 0) return;
    if (shouldCancel && shouldCancel()) return;

    if (viewportGeneration != 0 &&
        m_thumbnailViewportGeneration.load(std::memory_order_acquire) !=
            viewportGeneration) {
        auto cancelOrdinal = m_thumbnailCancelCount.fetch_add(
            1,
            std::memory_order_relaxed);
        if (cancelOrdinal % 64 == 0) {
            DiagnosticLog::Write(
                "THUMB",
                "reject stale request image=" + std::to_string(imageId) +
                " generation=" + std::to_string(viewportGeneration) +
                " currentGeneration=" +
                    std::to_string(m_thumbnailViewportGeneration.load(
                        std::memory_order_acquire)));
        }
        return;
    }

    // 获取唯一的自增流水号 (无锁原子操作)
    uint64_t serial = m_thumbnailRequestSerial.fetch_add(1, std::memory_order_relaxed) + 1;
    bool replaced = false;
    {
        // 加互斥锁，防止并发冲突
        std::lock_guard<std::mutex> lock(m_thumbnailTaskMutex);
        auto found = m_pendingThumbnailRequests.find(imageId);
        if (found != m_pendingThumbnailRequests.end()) {
            const bool sameViewport = found->second.viewportGeneration == viewportGeneration;
            const bool existingAtLeastAsUrgent =
                static_cast<int>(found->second.priority) <= static_cast<int>(priority);
            const bool existingCancelled = found->second.shouldCancel && found->second.shouldCancel();
            if (sameViewport && existingAtLeastAsUrgent && !existingCancelled) {
                DiagnosticLog::Write(
                    "THUMB",
                    "dedupe image=" + std::to_string(imageId) +
                    " generation=" + std::to_string(viewportGeneration) +
                    " requestedPriority=" + PriorityName(priority) +
                    " existingPriority=" + PriorityName(found->second.priority));
                return;
            }
            replaced = true;
        }
        m_pendingThumbnailRequests[imageId] = PendingThumbnailRequest{
            serial,
            viewportGeneration,
            priority,
            shouldCancel
        };
    }
    const bool logSchedule =
        replaced ||
        priority == task::TaskPriority::Critical ||
        priority == task::TaskPriority::High ||
        (serial % (priority == task::TaskPriority::Normal ? 16 : 32)) == 0;
    if (logSchedule) {
        DiagnosticLog::Write(
            "THUMB",
            std::string(replaced ? "replace" : "schedule") +
            " image=" + std::to_string(imageId) +
            " serial=" + std::to_string(serial) +
            " generation=" + std::to_string(viewportGeneration) +
            " priority=" + PriorityName(priority));
    }

    auto enqueuedAt = std::chrono::steady_clock::now();
    task::TaskQueue::Instance().Enqueue([this, imageId, serial, viewportGeneration, priority, enqueuedAt, shouldCancel]() {
        auto dequeuedAt = std::chrono::steady_clock::now();
        auto queueWaitMs = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                dequeuedAt - enqueuedAt).count());

        if ((shouldCancel && shouldCancel()) || (viewportGeneration != 0 &&
            m_thumbnailViewportGeneration.load(std::memory_order_acquire) != viewportGeneration)) {
            // 旧 viewport 任务被取消。日志节流：每 64 次只记录一次，
            // 避免数百个 stale cancel 的 file I/O 串行化 worker 线程。
            auto cancelOrdinal = m_thumbnailCancelCount.fetch_add(1, std::memory_order_relaxed);
            if (cancelOrdinal % 64 == 0) {
                DiagnosticLog::Write(
                    "THUMB",
                    "cancel stale (throttled) image=" + std::to_string(imageId) +
                    " serial=" + std::to_string(serial) +
                    " queueWaitMs=" + std::to_string(queueWaitMs) +
                    " generation=" + std::to_string(viewportGeneration) +
                    " currentGeneration=" +
                        std::to_string(m_thumbnailViewportGeneration.load(std::memory_order_acquire)));
            }
            std::lock_guard<std::mutex> lock(m_thumbnailTaskMutex);
            auto found = m_pendingThumbnailRequests.find(imageId);
            if (found != m_pendingThumbnailRequests.end() && found->second.serial == serial) {
                m_pendingThumbnailRequests.erase(found);
            }
            return;
        }

        {
            std::lock_guard<std::mutex> lock(m_thumbnailTaskMutex);
            auto found = m_pendingThumbnailRequests.find(imageId);
            if (found == m_pendingThumbnailRequests.end() || found->second.serial != serial) {
                auto cancelOrdinal = m_thumbnailCancelCount.fetch_add(1, std::memory_order_relaxed);
                if (cancelOrdinal % 64 == 0) {
                    DiagnosticLog::Write(
                        "THUMB",
                        "cancel superseded (throttled) image=" + std::to_string(imageId) +
                        " serial=" + std::to_string(serial) +
                        " queueWaitMs=" + std::to_string(queueWaitMs));
                }
                return;
            }
        }

        auto started = dequeuedAt;
        DiagnosticLog::Write(
            "THUMB",
            "start image=" + std::to_string(imageId) +
            " serial=" + std::to_string(serial) +
            " generation=" + std::to_string(viewportGeneration) +
            " queueWaitMs=" + std::to_string(queueWaitMs) +
            " priority=" + PriorityName(priority));
        image::LoadFailure failure;
        bool generated = false;
        try { generated = GenerateThumbnail(imageId, viewportGeneration, shouldCancel, &failure); }
        catch (const std::exception& error) { failure = { image::LoadError::Unexpected, "缩略图请求", 0, error.what() }; }
        catch (...) { failure = { image::LoadError::Unexpected, "缩略图请求", 0, {} }; }
        const bool cancelled = failure.IsCancelled() || (shouldCancel && shouldCancel()) ||
            (viewportGeneration != 0 && CurrentThumbnailViewportGeneration() != viewportGeneration);
        if (!generated && failure && (!shouldCancel || !shouldCancel()) &&
            (viewportGeneration == 0 || CurrentThumbnailViewportGeneration() == viewportGeneration)) {
            NotifyThumbnailFailed(imageId, failure);
        }
        auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - started).count();
        auto elapsedMs = static_cast<uint64_t>(std::max<int64_t>(0, elapsed));
        m_thumbnailExecutedCount.fetch_add(1, std::memory_order_relaxed);
        if (!generated && !cancelled) {
            m_thumbnailFailedCount.fetch_add(1, std::memory_order_relaxed);
        }
        m_thumbnailQueueWaitTotalMs.fetch_add(queueWaitMs, std::memory_order_relaxed);
        m_thumbnailGenerateTotalMs.fetch_add(elapsedMs, std::memory_order_relaxed);
        UpdateAtomicMax(m_thumbnailQueueWaitMaxMs, queueWaitMs);
        if (generated &&
            viewportGeneration != 0 &&
            viewportGeneration ==
                m_thumbnailViewportGeneration.load(std::memory_order_acquire)) {
            uint64_t expected = 0;
            if (m_visibleFirstThumbGeneration.compare_exchange_strong(
                    expected,
                    viewportGeneration,
                    std::memory_order_acq_rel)) {
                auto startTick =
                    m_visibleFirstThumbStartTick.load(std::memory_order_acquire);
                auto elapsedFirst = std::max<int64_t>(0, SteadyTickMs() - startTick);
                m_visibleFirstThumbMs.store(
                    static_cast<uint64_t>(elapsedFirst),
                    std::memory_order_relaxed);
                DiagnosticLog::Write(
                    "METRIC",
                    "visibleFirstThumbMs=" + std::to_string(elapsedFirst) +
                    " generation=" + std::to_string(viewportGeneration));
            }
        }
        DiagnosticLog::Write(
            "THUMB",
            "finish image=" + std::to_string(imageId) +
            " serial=" + std::to_string(serial) +
            " result=" + (generated ? "ok" : cancelled ? "cancelled" : "failed") +
            " reason=" + failure.Message() +
            " queueWaitMs=" + std::to_string(queueWaitMs) +
            " elapsedMs=" + std::to_string(elapsedMs));

        std::lock_guard<std::mutex> lock(m_thumbnailTaskMutex);
        auto found = m_pendingThumbnailRequests.find(imageId);
        if (found != m_pendingThumbnailRequests.end() && found->second.serial == serial) {
            m_pendingThumbnailRequests.erase(found);
        }
    },
    priority,
    viewportGeneration != 0
        ? task::TaskCategory::ViewportThumbnail
        : task::TaskCategory::General);
}

void PhotoManager::GenerateMissingThumbnails()
{
    if (!m_imageRepo) return;

    uint64_t generation = 0;
    {
        std::lock_guard<std::mutex> lock(m_thumbnailTaskMutex);
        if (m_backgroundThumbnailScanScheduled) {
            return;
        }
        m_backgroundThumbnailScanScheduled = true;
        generation = m_backgroundThumbnailScanGeneration.fetch_add(
            1,
            std::memory_order_acq_rel) + 1;
    }

    DiagnosticLog::Write(
        "THUMB",
        "maintenance scan begin generation=" + std::to_string(generation));
    ScheduleMissingThumbnailBatch(generation, 0);
}

void PhotoManager::CancelMissingThumbnailGeneration()
{
    auto generation = m_backgroundThumbnailScanGeneration.fetch_add(
        1,
        std::memory_order_acq_rel) + 1;
    {
        std::lock_guard<std::mutex> lock(m_thumbnailTaskMutex);
        m_backgroundThumbnailScanScheduled = false;
    }
    DiagnosticLog::Write(
        "THUMB",
        "maintenance scan cancel nextGeneration=" + std::to_string(generation));
}

bool PhotoManager::IsBackgroundThumbnailScanScheduled()
{
    std::lock_guard<std::mutex> lock(m_thumbnailTaskMutex);
    return m_backgroundThumbnailScanScheduled;
}

void PhotoManager::ScheduleMissingThumbnailBatch(
    uint64_t generation,
    int64_t afterId)
{
    // SCHED-03: 16-item micro-batching + 25ms cooperative time-slicing so Low
    // maintenance never blocks interactive work or starves the worker pool.
    constexpr int MaintenanceBatchSize = 16;
    constexpr auto MaxSliceDuration = std::chrono::milliseconds(25);
    task::TaskQueue::Instance().Enqueue([this, generation, afterId]() {
        auto finishIfCurrent = [this, generation]() {
            std::lock_guard<std::mutex> lock(m_thumbnailTaskMutex);
            if (m_backgroundThumbnailScanGeneration.load(std::memory_order_acquire) ==
                generation) {
                m_backgroundThumbnailScanScheduled = false;
            }
        };

        if (m_backgroundThumbnailScanGeneration.load(std::memory_order_acquire) !=
            generation || !m_imageRepo) {
            finishIfCurrent();
            return;
        }

        auto batch = m_imageRepo->GetMaintenanceBatch(afterId, MaintenanceBatchSize);
        if (batch.empty()) {
            finishIfCurrent();
            DiagnosticLog::Write(
                "THUMB",
                "maintenance scan complete generation=" + std::to_string(generation));
            PruneObsoleteThumbnailCache();
            return;
        }

        const auto sliceStart = std::chrono::steady_clock::now();
        int64_t lastProcessedId = afterId;
        size_t decodedInSlice = 0;
        bool yieldedEarly = false;

        for (auto const& item : batch) {
            if (m_backgroundThumbnailScanGeneration.load(std::memory_order_acquire) !=
                generation) {
                finishIfCurrent();
                return;
            }
            // Cooperative yield: if higher-priority interactive tasks arrived or
            // we exceeded the 25ms slice budget after decoding at least 1 item,
            // yield the worker thread and re-queue from the last processed ID.
            if (decodedInSlice > 0 &&
                (task::TaskQueue::Instance().HasHigherPriorityPending(task::TaskPriority::Low) ||
                 (std::chrono::steady_clock::now() - sliceStart) >= MaxSliceDuration)) {
                yieldedEarly = true;
                break;
            }

            lastProcessedId = std::max(lastProcessedId, item.id);
            if (IsThumbnailCurrent(item)) {
                continue;
            }

            bool alreadyPending = false;
            auto serial = m_thumbnailRequestSerial.fetch_add(
                1,
                std::memory_order_relaxed) + 1;
            {
                std::lock_guard<std::mutex> lock(m_thumbnailTaskMutex);
                alreadyPending = m_pendingThumbnailRequests.contains(item.id);
                if (!alreadyPending) {
                    m_pendingThumbnailRequests[item.id] = PendingThumbnailRequest{
                        serial,
                        0,
                        task::TaskPriority::Low
                    };
                }
            }
            if (alreadyPending) {
                continue;
            }

            auto cancelled = [this, generation] {
                return m_backgroundThumbnailScanGeneration.load(std::memory_order_acquire) != generation;
            };
            image::LoadFailure failure;
            bool generated = false;
            try { generated = GenerateThumbnail(item.id, 0, cancelled, &failure); }
            catch (const std::exception& error) { failure = { image::LoadError::Unexpected, "后台缩略图", 0, error.what() }; }
            catch (...) { failure = { image::LoadError::Unexpected, "后台缩略图", 0, {} }; }
            if (!generated && failure && !cancelled()) NotifyThumbnailFailed(item.id, failure);
            ++decodedInSlice;

            {
                std::lock_guard<std::mutex> lock(m_thumbnailTaskMutex);
                auto found = m_pendingThumbnailRequests.find(item.id);
                if (found != m_pendingThumbnailRequests.end() &&
                    found->second.serial == serial) {
                    m_pendingThumbnailRequests.erase(found);
                }
            }
        }

        DiagnosticLog::Write(
            "THUMB",
            "maintenance batch generation=" + std::to_string(generation) +
            " afterId=" + std::to_string(afterId) +
            " decoded=" + std::to_string(decodedInSlice) +
            " yielded=" + std::to_string(yieldedEarly ? 1 : 0));

        if (!yieldedEarly && batch.size() < MaintenanceBatchSize) {
            finishIfCurrent();
            DiagnosticLog::Write(
                "THUMB",
                "maintenance scan complete generation=" + std::to_string(generation));
            PruneObsoleteThumbnailCache();
            return;
        }
        ScheduleMissingThumbnailBatch(generation, lastProcessedId);
    }, task::TaskPriority::Low);
}

void PhotoManager::PruneObsoleteThumbnailCache()
{
    if (!m_imageRepo) {
        return;
    }

    auto protectedPaths = m_imageRepo->GetReferencedThumbnailPaths();
    {
        std::lock_guard<std::mutex> lock(m_thumbnailFlightMutex);
        auto thumbnailDir = CacheManager::Instance().GetThumbnailDir();
        for (auto const& [key, flight] : m_thumbnailFlights) {
            (void)flight;
            protectedPaths.emplace(
                image::ThumbnailGenerator::GetCachePath(key, thumbnailDir));
        }
    }

    auto removedBytes =
        CacheManager::Instance().PruneThumbnailCache(protectedPaths);
    DiagnosticLog::Write(
        "THUMB",
        "cache prune protected=" + std::to_string(protectedPaths.size()) +
        " removedBytes=" + std::to_string(removedBytes));
}

} // namespace mimage::core
