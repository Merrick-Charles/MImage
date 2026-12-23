#pragma once
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>
#include "Data/ImageRepository.h"

namespace mimage::core {

class AiSyncCoordinator {
public:
    struct SyncSummary {
        bool ok = false;
        int64_t accepted = 0;
        int64_t skippedNeedThumb = 0;
        std::wstring error;
        std::string statusBody;
    };

    static AiSyncCoordinator& Instance();

    static std::string ResolveAiImagePath(const mimage::models::ImageItem& item, bool& needsThumbnail);
    static std::string BuildAiRevision(const mimage::models::ImageItem& item);
    static std::string BuildAiMetaText(const mimage::data::AiSyncRow& row);

    void MarkDirtyIds(std::vector<int64_t> ids);
    void MarkDeletedIds(std::vector<int64_t> ids);
    void EnqueueFullDeltaSyncAsync();
    SyncSummary SyncAllNow();
    void Stop();

    AiSyncCoordinator(const AiSyncCoordinator&) = delete;
    AiSyncCoordinator& operator=(const AiSyncCoordinator&) = delete;

private:
    AiSyncCoordinator();
    ~AiSyncCoordinator();
    void WorkerLoop();
    void FlushPending(
        bool runFullDelta,
        std::vector<int64_t> dirtyIds,
        std::vector<int64_t> deletedIds);

    std::mutex m_mutex;
    std::condition_variable m_cv;
    std::unordered_set<int64_t> m_dirtyIds;
    std::unordered_set<int64_t> m_deletedIds;
    std::chrono::steady_clock::time_point m_debounceDeadline{};
    bool m_hasPendingDebounce = false;
    bool m_fullDeltaRequested = false;
    std::atomic<bool> m_stopping{ false };
    std::recursive_mutex m_syncIoMutex;
    std::thread m_worker;
};

} // namespace mimage::core
