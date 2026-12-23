#pragma once
#include "MapQuery.h"
#include <sqlite3.h>
#include <algorithm>
#include <cstdint>
#include <chrono>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

namespace mimage::map {

inline bool IsSafeRelativePath(const std::filesystem::path& relativePath) {
    if (relativePath.empty() || relativePath.is_absolute() ||
        relativePath.has_root_name() || relativePath.has_root_directory()) {
        return false;
    }
    for (const auto& part : relativePath) {
        const auto s = part.wstring();
        if (s.empty() || s == L"." || s == L".." || s == L"/" || s == L"\\") {
            return false;
        }
        if (s.find(L':') != std::wstring::npos ||
            s.find(L'\\') != std::wstring::npos ||
            s.find(L'\0') != std::wstring::npos) {
            return false;
        }
    }
    return true;
}

inline std::filesystem::path NormalizeFolderRoot(const std::filesystem::path& folderRoot) {
    std::wstring rootStr = folderRoot.lexically_normal().wstring();
    while (rootStr.size() > 3 && (rootStr.back() == L'\\' || rootStr.back() == L'/')) {
        rootStr.pop_back();
    }
    return std::filesystem::path(rootStr);
}

inline std::optional<std::filesystem::path> ResolveSafeThumbnailPath(
    const std::filesystem::path& thumbnailRoot,
    std::wstring_view unescapedUriPath,
    std::string* outFormat = nullptr) {
    if (thumbnailRoot.empty() || unescapedUriPath.empty()) return std::nullopt;
    for (wchar_t ch : unescapedUriPath) {
        if (ch == L'\\' || ch == L':' || ch == L'\0' || static_cast<unsigned>(ch) < 0x20u) {
            return std::nullopt;
        }
    }

    std::wstring relative(unescapedUriPath);
    while (!relative.empty() && relative.front() == L'/') {
        relative.erase(relative.begin());
    }
    if (relative.empty()) return std::nullopt;

    const std::filesystem::path relativePath(relative);
    if (!IsSafeRelativePath(relativePath)) return std::nullopt;

    auto ext = relativePath.extension().wstring();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](wchar_t ch) {
        return static_cast<wchar_t>(std::towlower(ch));
    });
    if (ext != L".jpg" && ext != L".jpeg" && ext != L".png" && ext != L".webp" && ext != L".avif") {
        return std::nullopt;
    }

    const auto baseNorm = NormalizeFolderRoot(thumbnailRoot);
    const auto candidate = (baseNorm / relativePath).lexically_normal();
    const auto relCheck = candidate.lexically_relative(baseNorm);
    if (!IsSafeRelativePath(relCheck)) return std::nullopt;

    if (outFormat) {
        outFormat->clear();
        for (wchar_t ch : ext.substr(1)) {
            outFormat->push_back(static_cast<char>(ch));
        }
    }
    return candidate;
}
enum class ResourceKind { PmTiles, MbTiles, Thumbnail };
struct ResourceWork {
    ResourceKind kind;
    std::filesystem::path path;
    std::string range, format;
    int zoom = 0, x = 0, y = 0;
};
struct ResourceBytes {
    std::vector<uint8_t> bytes;
    int status = 200;
    std::wstring reason = L"OK", headers;
};

// Immutable response bytes only. Fingerprints are checked on the I/O worker;
// no original image probing, SQLite handles, or UI objects enter this cache.
class ResourceCache {
public:
    explicit ResourceCache(size_t budget = 32 * 1024 * 1024) : limit(budget) {}
    std::optional<ResourceBytes> Get(const std::string& key) {
        std::lock_guard lock(mutex);
        auto found = entries.find(key);
        if (found == entries.end()) return {};
        order.splice(order.begin(), order, found->second.position);
        return found->second.value;
    }
    void Put(std::string key, ResourceBytes value) {
        if (value.status != 200 && value.status != 206) return;
        const size_t bytes = value.bytes.size();
        if (bytes > limit) return;
        std::lock_guard lock(mutex);
        auto found = entries.find(key);
        if (found != entries.end()) {
            used -= found->second.value.bytes.size();
            order.erase(found->second.position);
            entries.erase(found);
        }
        while (!order.empty() && used > limit - bytes) {
            const auto& oldest = order.back();
            used -= entries.at(oldest).value.bytes.size();
            entries.erase(oldest);
            order.pop_back();
        }
        order.push_front(key);
        entries.emplace(std::move(key), Entry{ std::move(value), order.begin() });
        used += bytes;
    }
private:
    struct Entry { ResourceBytes value; std::list<std::string>::iterator position; };
    std::mutex mutex;
    size_t limit, used = 0;
    std::list<std::string> order;
    std::unordered_map<std::string, Entry> entries;
};

// Bounded thread-safe LRU cache of known thumbnail paths keyed by image ID.
class KnownThumbnailCache {
public:
    explicit KnownThumbnailCache(size_t maxEntries = 4096)
        : m_limit(std::max<size_t>(1, maxEntries)) {}

    void Put(int64_t imageId, std::string thumbnailPath) {
        if (imageId <= 0 || thumbnailPath.empty()) return;
        std::lock_guard lock(m_mutex);
        auto found = m_entries.find(imageId);
        if (found != m_entries.end()) {
            found->second.path = std::move(thumbnailPath);
            m_order.splice(m_order.begin(), m_order, found->second.position);
            return;
        }
        while (m_order.size() >= m_limit) {
            const int64_t oldest = m_order.back();
            m_order.pop_back();
            m_entries.erase(oldest);
        }
        m_order.push_front(imageId);
        m_entries.emplace(imageId, Entry{ std::move(thumbnailPath), m_order.begin() });
    }

    std::optional<std::string> Get(int64_t imageId) const {
        if (imageId <= 0) return std::nullopt;
        std::lock_guard lock(m_mutex);
        auto found = m_entries.find(imageId);
        if (found == m_entries.end()) return std::nullopt;
        m_order.splice(m_order.begin(), m_order, found->second.position);
        return found->second.path;
    }

    void Erase(int64_t imageId) {
        std::lock_guard lock(m_mutex);
        auto found = m_entries.find(imageId);
        if (found == m_entries.end()) return;
        m_order.erase(found->second.position);
        m_entries.erase(found);
    }

    void Clear() {
        std::lock_guard lock(m_mutex);
        m_entries.clear();
        m_order.clear();
    }

    size_t Size() const {
        std::lock_guard lock(m_mutex);
        return m_entries.size();
    }

private:
    struct Entry {
        std::string path;
        std::list<int64_t>::iterator position;
    };
    mutable std::mutex m_mutex;
    size_t m_limit;
    mutable std::list<int64_t> m_order;
    std::unordered_map<int64_t, Entry> m_entries;
};

inline ResourceBytes ResourceError(int status, const wchar_t* reason) {
    return { {}, status, reason,
        L"Access-Control-Allow-Origin: https://mimage.local\nCache-Control: no-store" };
}
inline std::optional<std::pair<uint64_t, uint64_t>> ByteRange(
    const std::string& range, uint64_t size) noexcept {
    if (size == 0 || range.rfind("bytes=", 0) != 0 || range.find(',') != std::string::npos) return {};
    const auto dash = range.find('-', 6);
    if (dash == std::string::npos) return {};
    const auto number = [](const std::string& text) -> std::optional<uint64_t> {
        if (text.empty() || text.find_first_not_of("0123456789") != std::string::npos) return {};
        try { return std::stoull(text); } catch (...) { return {}; }
    };
    const auto firstText = range.substr(6, dash - 6), lastText = range.substr(dash + 1);
    if (firstText.empty()) {
        const auto suffix = number(lastText);
        if (!suffix || *suffix == 0) return {};
        return std::pair{ size - std::min(*suffix, size), size - 1 };
    }
    const auto first = number(firstText);
    const auto last = lastText.empty() ? std::optional<uint64_t>{ size - 1 } : number(lastText);
    if (!first || !last || *first >= size || *last < *first) return {};
    return std::pair{ *first, std::min(*last, size - 1) };
}

inline ResourceBytes ReadResource(const ResourceWork& work,
    const std::function<bool()>& cancelled, ResourceCache& cache) {
    if (cancelled()) return ResourceError(499, L"Cancelled");
    std::error_code error;
    const auto fileSize = std::filesystem::file_size(work.path, error);
    if (error || fileSize == 0) return ResourceError(404, L"Not Found");
    const auto modified = std::filesystem::last_write_time(work.path, error);
    if (error) return ResourceError(404, L"Not Found");
    const auto encodedPath = work.path.u8string();
    const std::string key = std::string(encodedPath.begin(), encodedPath.end()) + ':' +
        std::to_string(fileSize) + ':' + std::to_string(modified.time_since_epoch().count()) + ':' +
        std::to_string(static_cast<int>(work.kind)) + ':' + work.range + ':' +
        std::to_string(work.zoom) + '/' + std::to_string(work.x) + '/' + std::to_string(work.y);
    if (auto hit = cache.Get(key)) return cancelled() ? ResourceError(499, L"Cancelled") : std::move(*hit);
    constexpr uint64_t MaxResponse = 64ull * 1024 * 1024;
    ResourceBytes result;
    result.headers = L"Access-Control-Allow-Origin: https://mimage.local\nCache-Control: no-store";
    if (work.kind == ResourceKind::MbTiles) {
        const auto row = TmsRow(work.zoom, work.x, work.y);
        if (!row) return ResourceError(400, L"Invalid Tile Coordinate");
        sqlite3* raw = nullptr;
        const std::string path(encodedPath.begin(), encodedPath.end());
        const int opened = sqlite3_open_v2(path.c_str(), &raw, SQLITE_OPEN_READONLY | SQLITE_OPEN_NOMUTEX, nullptr);
        std::unique_ptr<sqlite3, decltype(&sqlite3_close)> database(raw, sqlite3_close);
        if (opened != SQLITE_OK) return ResourceError(500, L"Unable To Open Tiles");
        sqlite3_progress_handler(raw, 1000, [](void* state) {
            return (*static_cast<const std::function<bool()>*>(state))() ? 1 : 0;
        }, const_cast<std::function<bool()>*>(&cancelled));
        struct Wait { const std::function<bool()>* cancel; } wait{ &cancelled };
        sqlite3_busy_handler(raw, [](void* state, int attempts) {
            const auto& context = *static_cast<Wait*>(state);
            if ((*context.cancel)() || attempts >= 100) return 0;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            return (*context.cancel)() ? 0 : 1;
        }, &wait);
        sqlite3_stmt* query = nullptr;
        int rc = sqlite3_prepare_v2(raw,
            "SELECT tile_data FROM tiles WHERE zoom_level=? AND tile_column=? AND tile_row=? LIMIT 1",
            -1, &query, nullptr);
        std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> statement(query, sqlite3_finalize);
        if (rc != SQLITE_OK) return ResourceError(cancelled() ? 499 : 500, L"Tile Query Failed");
        sqlite3_bind_int(query, 1, work.zoom);
        sqlite3_bind_int(query, 2, work.x);
        sqlite3_bind_int(query, 3, *row);
        rc = sqlite3_step(query);
        if (rc == SQLITE_DONE) return ResourceError(204, L"No Content");
        if (rc != SQLITE_ROW) return ResourceError(cancelled() ? 499 : 500, L"Tile Query Failed");
        const int bytes = sqlite3_column_bytes(query, 0);
        const auto* data = static_cast<const uint8_t*>(sqlite3_column_blob(query, 0));
        if (bytes <= 0 || !data) return ResourceError(204, L"No Content");
        if (static_cast<uint64_t>(bytes) > MaxResponse) return ResourceError(413, L"Tile Too Large");
        result.bytes.assign(data, data + bytes);
        if (work.format == "pbf" && bytes >= 2 && data[0] == 0x1f && data[1] == 0x8b)
            result.headers += L"\nContent-Encoding: gzip";
    } else {
        uint64_t first = 0, last = fileSize - 1;
        if (work.kind == ResourceKind::PmTiles) {
            if (work.range.empty()) return ResourceError(400, L"Range Required");
            const auto range = ByteRange(work.range, fileSize);
            if (!range) {
                auto invalid = ResourceError(416, L"Range Not Satisfiable");
                invalid.headers += L"\nContent-Range: bytes */" + std::to_wstring(fileSize);
                return invalid;
            }
            first = range->first;
            last = range->second;
            result.status = 206;
            result.reason = L"Partial Content";
            result.headers += L"\nAccept-Ranges: bytes\nContent-Range: bytes " +
                std::to_wstring(first) + L"-" + std::to_wstring(last) + L"/" + std::to_wstring(fileSize);
        }
        const uint64_t count = last - first + 1;
        if (count > MaxResponse) return ResourceError(413, L"Resource Too Large");
        std::ifstream file(work.path, std::ios::binary);
        if (!file) return ResourceError(404, L"Not Found");
        file.seekg(static_cast<std::streamoff>(first));
        result.bytes.resize(static_cast<size_t>(count));
        size_t offset = 0;
        while (offset < result.bytes.size()) {
            if (cancelled()) return ResourceError(499, L"Cancelled");
            const size_t chunk = std::min<size_t>(64 * 1024, result.bytes.size() - offset);
            if (!file.read(reinterpret_cast<char*>(result.bytes.data() + offset), static_cast<std::streamsize>(chunk)))
                return ResourceError(500, L"Short Resource Read");
            offset += chunk;
        }
    }
    if (cancelled()) return ResourceError(499, L"Cancelled");
    const std::string mime = work.kind == ResourceKind::PmTiles ? "application/octet-stream" :
        work.format == "jpeg" || work.format == "jpg" ? "image/jpeg" :
        work.format == "png" ? "image/png" : work.format == "webp" ? "image/webp" :
        work.format == "avif" ? "image/avif" : "application/x-protobuf";
    result.headers += L"\nContent-Type: " + std::wstring(mime.begin(), mime.end()) +
        L"\nContent-Length: " + std::to_wstring(result.bytes.size());
    cache.Put(key, result);
    return result;
}
} // namespace mimage::map
