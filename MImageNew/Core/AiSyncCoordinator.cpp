#include "pch.h"
#include "Core/Localization.h"
#include "AiSyncCoordinator.h"
#include "AiPreferences.h"
#include "AiServiceClient.h"
#include "AiServiceController.h"
#include "DiagnosticLog.h"
#include "OfflineGeocoder.h"
#include "PhotoManager.h"
#include "Data/Database.h"
#include "Image/ImageDecoder.h"
#include "Image/MediaFormats.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <sqlite3.h>
#include <thread>

namespace mimage::core {
using mimage::i18n::Tr;
namespace {

void AppendJsonEscaped(std::string& out, std::string_view text) {
    out.push_back('"');
    for (unsigned char c : text) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) {
                char buf[7];
                std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(c));
                out += buf;
            } else {
                out.push_back(static_cast<char>(c));
            }
            break;
        }
    }
    out.push_back('"');
}

std::string SerializeUpsertPayload(const std::vector<mimage::data::AiSyncRow>& rows, int64_t& skippedNeedThumb) {
    std::string body = "{\"items\":[";
    bool first = true;
    for (const auto& row : rows) {
        if (row.item.id <= 0) continue;
        bool needsThumb = false;
        const auto resolved = AiSyncCoordinator::ResolveAiImagePath(row.item, needsThumb);
        if (needsThumb) {
            ++skippedNeedThumb;
            continue;
        }
        if (resolved.empty()) continue;
        if (!first) body.push_back(',');
        first = false;
        body += "{\"item_id\":";
        body += std::to_string(row.item.id);
        body += ",\"path\":";
        AppendJsonEscaped(body, resolved);
        body += ",\"revision\":";
        AppendJsonEscaped(body, AiSyncCoordinator::BuildAiRevision(row.item));
        body += ",\"meta_text\":";
        AppendJsonEscaped(body, AiSyncCoordinator::BuildAiMetaText(row));
        body.push_back('}');
    }
    body += "]}";
    return first ? std::string{} : body;
}

std::string SerializeDeletePayload(const std::vector<int64_t>& ids) {
    std::string body = "{\"item_ids\":[";
    bool first = true;
    for (int64_t id : ids) {
        if (id <= 0) continue;
        if (!first) body.push_back(',');
        first = false;
        body += std::to_string(id);
    }
    body += "]}";
    return first ? std::string{} : body;
}

int64_t CountAcceptedInResponse(const std::string& body) {
    int64_t count = 0;
    size_t pos = 0;
    while ((pos = body.find("\"accepted\"", pos)) != std::string::npos) {
        pos += 10;
        while (pos < body.size() && (body[pos] == ' ' || body[pos] == '\t' || body[pos] == '\r' || body[pos] == '\n')) {
            ++pos;
        }
        if (pos < body.size() && body[pos] == ':') {
            ++pos;
            while (pos < body.size() && (body[pos] == ' ' || body[pos] == '\t' || body[pos] == '\r' || body[pos] == '\n')) {
                ++pos;
            }
            if (pos + 4 <= body.size() && body.compare(pos, 4, "true") == 0) {
                ++count;
                pos += 4;
            }
        }
    }
    return count;
}

AiConnection RefreshAiConnectionAfter409() {
    auto& controller = AiServiceController::Instance();
    controller.ClearConnection();
    const auto opts = AiServiceController::Discover({}, AiPreferences::GetAiDeviceUtf8());
    return controller.EnsureStarted(opts);
}

AiHttpResponse PostWith409Retry(AiConnection& conn, std::wstring_view path, const std::string& payload, int timeoutMs) {
    AiServiceClient client(conn.port, conn.token, timeoutMs, conn.catalogFingerprint);
    auto resp = client.Post(path, payload);
    if (resp.status == 409) {
        conn = RefreshAiConnectionAfter409();
        if (conn.port != 0 && !conn.token.empty()) {
            AiServiceClient retryClient(conn.port, conn.token, timeoutMs, conn.catalogFingerprint);
            resp = retryClient.Post(path, payload);
        }
    }
    return resp;
}

void AppendSpaceSeparated(std::string& dst, std::string_view part) {
    size_t start = 0;
    while (start < part.size() && (part[start] == ' ' || part[start] == '\t' || part[start] == '\r' || part[start] == '\n')) ++start;
    size_t end = part.size();
    while (end > start && (part[end - 1] == ' ' || part[end - 1] == '\t' || part[end - 1] == '\r' || part[end - 1] == '\n')) --end;
    if (start >= end) return;
    if (!dst.empty()) dst.push_back(' ');
    dst.append(part.substr(start, end - start));
}

std::string FilenameStem(std::string_view filename) {
    const auto slash = filename.find_last_of("\\/");
    const auto base = slash == std::string_view::npos ? filename : filename.substr(slash + 1);
    const auto dot = base.find_last_of('.');
    if (dot != std::string_view::npos && dot > 0) return std::string(base.substr(0, dot));
    return std::string(base);
}

} // namespace

AiSyncCoordinator& AiSyncCoordinator::Instance() {
    static auto* instance = new AiSyncCoordinator();
    return *instance;
}

AiSyncCoordinator::AiSyncCoordinator()
    : m_worker([this]() { WorkerLoop(); }) {}

AiSyncCoordinator::~AiSyncCoordinator() {
    Stop();
}

void AiSyncCoordinator::Stop() {
    {
        std::lock_guard lock(m_mutex);
        m_stopping = true;
    }
    m_cv.notify_all();
    if (m_worker.joinable()) {
        m_worker.join();
    }
}

std::string AiSyncCoordinator::ResolveAiImagePath(const mimage::models::ImageItem& item, bool& needsThumbnail) {
    needsThumbnail = false;
    if (item.filePath.empty() || mimage::image::formats::IsVideoPath(item.filePath)) {
        return {};
    }
    if (!item.thumbnailPath.empty() && item.thumbnailPath != item.filePath &&
        PhotoManager::Instance().IsThumbnailCurrent(item)) {
        return item.thumbnailPath;
    }
    const auto ext = mimage::image::formats::ExtensionOf(std::string_view(item.filePath));
    const bool requiresThumbnail = mimage::image::formats::IsRawPath(item.filePath) ||
        mimage::image::formats::EqualExtension(ext, ".heic") ||
        mimage::image::formats::EqualExtension(ext, ".heif") ||
        mimage::image::formats::EqualExtension(ext, ".avif") ||
        mimage::image::IsUltraHighResolution(item.width, item.height);
    if (requiresThumbnail) {
        needsThumbnail = true;
        return {};
    }
    return item.filePath;
}

std::string AiSyncCoordinator::BuildAiRevision(const mimage::models::ImageItem& item) {
    return (item.modifiedAt.empty() ? "0" : item.modifiedAt) + ":" +
        std::to_string(item.fileSize) + ":" + std::to_string(item.orientation);
}

std::string AiSyncCoordinator::BuildAiMetaText(const mimage::data::AiSyncRow& row) {
    std::string meta;
    AppendSpaceSeparated(meta, FilenameStem(row.item.filename));
    AppendSpaceSeparated(meta, row.tags);
    AppendSpaceSeparated(meta, row.albums);
    if (!OfflineGeocoder::IsCoordinateString(row.item.locationName)) {
        AppendSpaceSeparated(meta, row.item.locationName);
    }
    AppendSpaceSeparated(meta, row.item.cameraModel);
    return meta;
}

void AiSyncCoordinator::MarkDirtyIds(std::vector<int64_t> ids) {
    if (ids.empty()) return;
    {
        std::lock_guard lock(m_mutex);
        for (int64_t id : ids) {
            if (id <= 0) continue;
            m_deletedIds.erase(id);
            m_dirtyIds.insert(id);
        }
        m_debounceDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
        m_hasPendingDebounce = true;
    }
    m_cv.notify_one();
}

void AiSyncCoordinator::MarkDeletedIds(std::vector<int64_t> ids) {
    if (ids.empty()) return;
    {
        std::lock_guard lock(m_mutex);
        for (int64_t id : ids) {
            if (id <= 0) continue;
            m_dirtyIds.erase(id);
            m_deletedIds.insert(id);
        }
        m_debounceDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
        m_hasPendingDebounce = true;
    }
    m_cv.notify_one();
}

void AiSyncCoordinator::EnqueueFullDeltaSyncAsync() {
    {
        std::lock_guard lock(m_mutex);
        m_fullDeltaRequested = true;
    }
    m_cv.notify_one();
}

void AiSyncCoordinator::WorkerLoop() {
    for (;;) {
        bool runFullDelta = false;
        std::vector<int64_t> dirtyIds;
        std::vector<int64_t> deletedIds;
        {
            std::unique_lock lock(m_mutex);
            m_cv.wait(lock, [this]() {
                return m_stopping.load() || m_fullDeltaRequested || m_hasPendingDebounce;
            });
            if (m_stopping.load()) break;
            if (!m_fullDeltaRequested && m_hasPendingDebounce) {
                m_cv.wait_until(lock, m_debounceDeadline, [this]() {
                    return m_stopping.load() || m_fullDeltaRequested;
                });
                if (m_stopping.load()) break;
            }
            const auto now = std::chrono::steady_clock::now();
            if (!m_fullDeltaRequested && m_hasPendingDebounce && now < m_debounceDeadline) {
                continue;
            }
            runFullDelta = m_fullDeltaRequested;
            m_fullDeltaRequested = false;
            m_hasPendingDebounce = false;
            dirtyIds.assign(m_dirtyIds.begin(), m_dirtyIds.end());
            m_dirtyIds.clear();
            deletedIds.assign(m_deletedIds.begin(), m_deletedIds.end());
            m_deletedIds.clear();
            if (runFullDelta) {
                dirtyIds.clear();
            }
        }
        FlushPending(runFullDelta, std::move(dirtyIds), std::move(deletedIds));
    }
}

void AiSyncCoordinator::FlushPending(
    bool runFullDelta,
    std::vector<int64_t> dirtyIds,
    std::vector<int64_t> deletedIds) {
    auto conn = AiServiceController::Instance().Current();
    if (!conn.port || conn.token.empty()) return;

    std::lock_guard ioLock(m_syncIoMutex);
    try {
        if (!deletedIds.empty()) {
            constexpr size_t kDeleteChunk = 500;
            for (size_t offset = 0; offset < deletedIds.size(); offset += kDeleteChunk) {
                if (m_stopping.load()) return;
                const size_t count = (std::min)(kDeleteChunk, deletedIds.size() - offset);
                std::vector<int64_t> chunk(deletedIds.begin() + offset, deletedIds.begin() + offset + count);
                const auto payload = SerializeDeletePayload(chunk);
                if (!payload.empty()) PostWith409Retry(conn, L"/items/batch-delete", payload, 10000);
            }
        }

        if (runFullDelta) {
            const auto summary = SyncAllNow();
            if (!summary.ok && !m_stopping.load() && !summary.error.empty()) {
                DiagnosticLog::Write("AI", "full delta sync stopped: " + winrt::to_string(summary.error));
            }
            return;
        }

        if (!dirtyIds.empty()) {
            std::unique_ptr<sqlite3, decltype(&sqlite3_close)> readDb(
                mimage::data::Database::Instance().OpenReadConnection(), &sqlite3_close);
            if (!readDb.get()) return;
            mimage::data::ImageRepository readRepo(readDb.get());
            std::sort(dirtyIds.begin(), dirtyIds.end());
            const auto rows = readRepo.GetAiSyncRowsByIds(dirtyIds);
            int64_t skippedThumb = 0;
            constexpr size_t kBatchSize = 200;
            for (size_t offset = 0; offset < rows.size(); offset += kBatchSize) {
                if (m_stopping.load()) return;
                const size_t count = (std::min)(kBatchSize, rows.size() - offset);
                std::vector<mimage::data::AiSyncRow> slice(rows.begin() + offset, rows.begin() + offset + count);
                const auto payload = SerializeUpsertPayload(slice, skippedThumb);
                if (!payload.empty()) PostWith409Retry(conn, L"/items/batch-upsert", payload, 15000);
            }
        }
    } catch (const std::exception& ex) {
        DiagnosticLog::Write("AI", std::string("incremental sync failed: ") + ex.what());
    } catch (...) {
        DiagnosticLog::Write("AI", "incremental sync failed");
    }
}

AiSyncCoordinator::SyncSummary AiSyncCoordinator::SyncAllNow() {
    SyncSummary summary;
    auto conn = AiServiceController::Instance().Current();
    if (!conn.port || conn.token.empty()) {
        summary.error = Tr(L"尚未连接本地 AI 服务。", L"No local AI service connected.");
        return summary;
    }

    std::lock_guard ioLock(m_syncIoMutex);
    try {
        std::unique_ptr<sqlite3, decltype(&sqlite3_close)> readDb(
            mimage::data::Database::Instance().OpenReadConnection(), &sqlite3_close);
        if (!readDb.get()) {
            summary.error = Tr(L"无法打开图库数据库只读连接。", L"Could not open the library database for reading.");
            return summary;
        }

        mimage::data::ImageRepository readRepo(readDb.get());
        int64_t afterId = 0;
        constexpr int kBatchSize = 400;
        for (;;) {
            if (m_stopping.load()) {
                summary.error = Tr(L"同步已取消。", L"Sync canceled.");
                return summary;
            }
            const auto rows = readRepo.GetAiSyncBatch(afterId, kBatchSize);
            if (rows.empty()) break;
            for (const auto& row : rows) afterId = (std::max)(afterId, row.item.id);
            const auto payload = SerializeUpsertPayload(rows, summary.skippedNeedThumb);
            if (!payload.empty()) {
                AiHttpResponse resp;
                for (int attempt = 0; attempt < 2; ++attempt) {
                    try {
                        resp = PostWith409Retry(conn, L"/items/batch-upsert", payload, 30000);
                        if (resp.status == 200 || resp.status == 409 || resp.status < 500 || m_stopping.load()) {
                            break;
                        }
                    } catch (const std::exception& ex) {
                        if (attempt == 1 || m_stopping.load()) throw;
                        DiagnosticLog::Write("AI", std::string("SyncAllNow batch retry after transient error (afterId=") +
                            std::to_string(afterId) + "): " + ex.what());
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(250));
                }
                if (resp.status == 409) {
                    summary.error = Tr(L"服务的图库身份已改变，请重新连接后再同步。", L"The library changed. Reconnect before syncing.");
                    return summary;
                }
                if (resp.status != 200) {
                    summary.error = Tr(L"同步图库索引失败，HTTP ", L"Library sync failed (HTTP ") + std::to_wstring(resp.status) + Tr(L"。", L").");
                    return summary;
                }
                summary.accepted += CountAcceptedInResponse(resp.body);
            }
            if (static_cast<int>(rows.size()) < kBatchSize) break;
        }

        if (summary.skippedNeedThumb > 0) {
            PhotoManager::Instance().GenerateMissingThumbnails();
        }

        AiServiceClient statusClient(conn.port, conn.token, 10000, conn.catalogFingerprint);
        auto statusResp = statusClient.Get(L"/status");
        if (statusResp.status != 200) {
            summary.error = Tr(L"同步后获取索引状态失败，HTTP ", L"Could not retrieve index status after sync (HTTP ") + std::to_wstring(statusResp.status) + Tr(L"。", L").");
            return summary;
        }
        summary.statusBody = std::move(statusResp.body);
        summary.ok = true;
        DiagnosticLog::Write("AI", "SyncAllNow completed accepted=" + std::to_string(summary.accepted) +
            " skippedNeedThumb=" + std::to_string(summary.skippedNeedThumb) +
            " lastId=" + std::to_string(afterId));
        return summary;
    } catch (const std::exception& ex) {
        DiagnosticLog::Write("AI", std::string("SyncAllNow exception: ") + ex.what());
        if (summary.error.empty()) summary.error = Tr(L"同步图库索引时无法连接本地 AI 服务。", L"Could not connect to the local AI service during sync.");
        return summary;
    } catch (...) {
        DiagnosticLog::Write("AI", "SyncAllNow unknown exception");
        if (summary.error.empty()) summary.error = Tr(L"同步图库索引时无法连接本地 AI 服务。", L"Could not connect to the local AI service during sync.");
        return summary;
    }
}

} // namespace mimage::core
