// [主要功能]: 拍摄地点与 GPS 数据的 SQLite 存取封装
#pragma once
#include <sqlite3.h>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#include "Models/LocationItem.h"

namespace mimage::core {
class OfflineGeocoder;
}

namespace mimage::data {

struct GeocodeBackfillSummary {
    int scanned = 0;
    int updated = 0;
    int failedUpdates = 0;
    int cacheFailedBatches = 0;
    std::vector<int64_t> updatedIds;
};

class GeocodeBackfillCoordinator {
public:
    GeocodeBackfillCoordinator() = default;
    ~GeocodeBackfillCoordinator();
    GeocodeBackfillCoordinator(const GeocodeBackfillCoordinator&) = delete;
    GeocodeBackfillCoordinator& operator=(const GeocodeBackfillCoordinator&) = delete;

    void Reset();
    void Stop();

    template <typename AvailabilityFn, typename WorkerFn>
    void Start(AvailabilityFn&& isAvailable, WorkerFn&& work)
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        if (m_stopped || m_starting) {
            return;
        }
        m_starting = true;
        std::thread previousThread;
        if (m_thread.joinable()) {
            m_stopping.store(true, std::memory_order_release);
            previousThread = std::move(m_thread);
        }
        lock.unlock();

        struct StartingGuard {
            GeocodeBackfillCoordinator* self;
            bool active = true;
            ~StartingGuard()
            {
                if (active) {
                    std::lock_guard<std::mutex> guard(self->m_mutex);
                    self->m_starting = false;
                    self->m_cv.notify_all();
                }
            }
        } startingGuard{ this };

        if (previousThread.joinable()) {
            previousThread.join();
        }

        const bool available = isAvailable();

        lock.lock();
        m_starting = false;
        startingGuard.active = false;
        if (!available || m_stopped || m_thread.joinable()) {
            m_cv.notify_all();
            return;
        }
        m_stopping.store(false, std::memory_order_release);
        m_thread = std::thread(
            [this, workerFn = std::forward<WorkerFn>(work)]() mutable {
                workerFn(m_stopping);
            });
        m_cv.notify_all();
    }

    const std::atomic<bool>& StoppingFlag() const noexcept { return m_stopping; }

private:
    std::atomic<bool> m_stopping{ false };
    std::mutex m_mutex;
    std::condition_variable m_cv;
    bool m_stopped = false;
    bool m_starting = false;
    std::thread m_thread;
};

/**
 * @class LocationRepository
 * @brief 地理位置数据存取仓库类，负责处理拍摄地点与 GPS 坐标的缓存与查找操作。
 */
class LocationRepository {
public:
    /**
     * @brief 构造函数，接受一个已连接的 SQLite 数据库句柄。
     * @param db 数据库操作句柄
     */
    explicit LocationRepository(sqlite3* db) : m_db(db) {}

    /**
     * @brief 根据给定的经纬度查找缓存的地理位置信息。
     *        查询时采用 Geohash 或坐标近似匹配。
     * @param lat 纬度
     * @param lon 经度
     * @return 查找到时返回 LocationItem 的 optional 对象，否则返回 nullopt。
     */
    std::optional<mimage::models::LocationItem> Lookup(double lat, double lon);

    /**
     * @brief 插入一条新的地理位置记录到缓存表中。
     * @param loc 包含完整经纬度与地名解析结果的位置对象。
     * @return 插入成功返回 true，否则返回 false。
     */
    bool Insert(const mimage::models::LocationItem& loc);

    int InsertBatch(const std::vector<mimage::models::LocationItem>& items);

    /**
     * @brief 获取所有已知的地理位置名称列表，并统计对应位置下的图片总数。
     * @return 返回位置信息的数组，每个对象中附带了图片统计数量。
     */
    std::vector<mimage::models::LocationItem> GetAllWithImageCount();
private:
    sqlite3* m_db;
    static std::string EncodeGeohash(double lat, double lon, int precision = 4);
};

std::optional<std::string> ResolveAndCacheCoordinateLocation(
    double lat,
    double lon,
    LocationRepository& locRepo,
    const core::OfflineGeocoder& geocoder,
    std::vector<models::LocationItem>* pendingCacheInserts = nullptr);

std::string ResolveOrFormatLocation(
    double lat,
    double lon,
    LocationRepository* locRepo,
    const core::OfflineGeocoder& geocoder,
    bool enableOfflineGeocoding = true);

GeocodeBackfillSummary BackfillPendingLocations(
    sqlite3* writeDb,
    const core::OfflineGeocoder& geocoder,
    const std::atomic<bool>& stopping,
    int batchSize = 500);

} // namespace mimage::data
