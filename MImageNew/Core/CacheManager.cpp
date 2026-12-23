// [主要功能]: 缓存管理器实现，处理缓存文件的读写与清理
#include "pch.h"
#include "CacheManager.h"

namespace mimage::core {

// ===========================================================================
// ===========================================================================
// [核心方法]: 获取 CacheManager 的全局单例实例
// ===========================================================================
CacheManager& CacheManager::Instance()
{
    static CacheManager instance;
    return instance;
}

// ===========================================================================
// ===========================================================================
// [核心方法]: 获取基础缓存目录 (%LocalAppData%\MImage)，如果不存在则首次调用时创建
// ===========================================================================
std::wstring CacheManager::GetBaseDir()
{
    PWSTR localAppData = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &localAppData))) {
        return L"";
    }
    std::wstring basePath(localAppData);
    CoTaskMemFree(localAppData);

    basePath += L"\\MImage";
    fs::create_directories(basePath);
    return basePath;
}

// ===========================================================================
// Thumbnail cache
// ===========================================================================
std::wstring CacheManager::GetThumbnailDir()
{
    auto dir = GetBaseDir() + L"\\thumbnails";
    fs::create_directories(dir);
    return dir;
}

std::wstring CacheManager::GetPreviewDir()
{
    auto dir = GetBaseDir() + L"\\previews";
    fs::create_directories(dir);
    return dir;
}

uint64_t CacheManager::GetPreviewCacheSize()
{
    return GetDirSize(GetBaseDir() + L"\\previews");
}

uint64_t CacheManager::PrunePreviewCache(
    uint64_t maxBytes,
    const std::wstring& protectedPath)
{
    std::unordered_set<std::wstring> protectedPaths;
    if (!protectedPath.empty()) protectedPaths.emplace(protectedPath);
    return detail::PruneMediaCacheDirectory(GetPreviewDir(), protectedPaths, maxBytes);
}

bool CacheManager::ClearThumbnails()
{
    return ClearDir(GetBaseDir() + L"\\thumbnails");
}

bool CacheManager::ClearPreviews()
{
    return ClearDir(GetBaseDir() + L"\\previews");
}

uint64_t CacheManager::GetThumbnailCacheSize()
{
    return GetDirSize(GetBaseDir() + L"\\thumbnails");
}

uint64_t CacheManager::PruneThumbnailCache(
    const std::unordered_set<std::wstring>& protectedPaths)
{
    return detail::PruneMediaCacheDirectory(GetThumbnailDir(), protectedPaths);
}

namespace detail {
namespace {
std::wstring NormalizeCachePath(const fs::path& path)
{
    auto value = path.lexically_normal().wstring();
    std::transform(value.begin(), value.end(), value.begin(),
        [](wchar_t ch) { return static_cast<wchar_t>(std::towlower(ch)); });
    return value;
}

bool IsOwnedJpegName(const std::wstring& name)
{
    if (name.size() != 26 || name.compare(0, 6, L"thumb_") != 0 ||
        name.compare(22, 4, L".jpg") != 0) return false;
    return std::all_of(name.begin() + 6, name.begin() + 22,
        [](wchar_t ch) { return (ch >= L'0' && ch <= L'9') || (ch >= L'a' && ch <= L'f'); });
}

bool IsOwnedTempName(const std::wstring& name)
{
    // Atomic publication: thumb_<hash>.jpg.<pid>.<counter>.tmp.
    // RAW extraction: _raw_thumb_<pid>_<time>_<counter>_<hash>.tmp.
    if (name.size() == 56 && IsOwnedJpegName(name.substr(0, 26)) &&
        name[26] == L'.' && name[35] == L'.' && name.substr(52) == L".tmp") {
        for (size_t i = 27; i < 52; ++i) {
            if (i == 35) continue;
            if (!((name[i] >= L'0' && name[i] <= L'9') ||
                  (name[i] >= L'a' && name[i] <= L'f'))) return false;
        }
        return true;
    }
    if (name.size() != 74 || name.compare(0, 11, L"_raw_thumb_") != 0 ||
        name.substr(70) != L".tmp") return false;
    for (size_t i = 11; i < 70; ++i) {
        if (i == 19 || i == 36 || i == 53) { if (name[i] != L'_') return false; }
        else if (!((name[i] >= L'0' && name[i] <= L'9') ||
                   (name[i] >= L'a' && name[i] <= L'f'))) return false;
    }
    return true;
}
}

uint64_t PruneMediaCacheDirectory(
    const std::wstring& directory,
    const std::unordered_set<std::wstring>& protectedPaths,
    std::optional<uint64_t> maxBytes)
{
    // Serialize pruning passes; decoders keep running and never hold this lock.
    static std::mutex pruneMutex;
    std::unique_lock<std::mutex> pruneLock(pruneMutex, std::try_to_lock);
    if (!pruneLock.owns_lock() || directory.empty()) return 0;
    const auto directoryAttributes = GetFileAttributesW(directory.c_str());
    if (directoryAttributes == INVALID_FILE_ATTRIBUTES ||
        (directoryAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 ||
        (directoryAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) return 0;

    struct Entry {
        fs::path path;
        fs::file_time_type modified;
        uint64_t bytes;
        bool temporary;
    };
    std::unordered_set<std::wstring> protectedNormalized;
    for (auto const& path : protectedPaths) protectedNormalized.emplace(NormalizeCachePath(path));
    const auto now = fs::file_time_type::clock::now();
    const auto jpegCutoff = now - std::chrono::minutes(10);
    const auto tempCutoff = now - std::chrono::hours(1);
    std::vector<Entry> candidates;
    uint64_t totalBytes = 0;
    std::error_code ec;
    for (fs::directory_iterator it(directory, ec), end; !ec && it != end; it.increment(ec)) {
        const auto path = it->path();
        auto name = NormalizeCachePath(path.filename());
        const bool temporary = IsOwnedTempName(name);
        if (!temporary && !IsOwnedJpegName(name)) continue;
        const auto attributes = GetFileAttributesW(path.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES ||
            (attributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) != 0) continue;
        const auto bytes = fs::file_size(path, ec);
        if (ec) return 0; // Never delete from an incomplete inventory.
        const auto modified = fs::last_write_time(path, ec);
        if (ec) return 0;
        if (!temporary) totalBytes += static_cast<uint64_t>(bytes);
        if (protectedNormalized.contains(NormalizeCachePath(path)) ||
            modified >= (temporary ? tempCutoff : jpegCutoff)) continue;
        candidates.push_back({ path, modified, static_cast<uint64_t>(bytes), temporary });
    }
    if (ec) return 0;
    std::sort(candidates.begin(), candidates.end(), [](auto const& left, auto const& right) {
        if (left.temporary != right.temporary) return left.temporary;
        return left.modified < right.modified;
    });
    uint64_t removedBytes = 0;
    size_t removedFiles = 0;
    for (auto const& entry : candidates) {
        if (!entry.temporary && maxBytes && totalBytes <= *maxBytes) break;
        // Another request may have touched or replaced this cache since enumeration.
        const auto attributes = GetFileAttributesW(entry.path.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES ||
            (attributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) != 0) continue;
        const auto modified = fs::last_write_time(entry.path, ec);
        if (ec || modified != entry.modified) { ec.clear(); continue; }
        const auto bytes = fs::file_size(entry.path, ec);
        if (ec || bytes != entry.bytes) { ec.clear(); continue; }
        if (fs::remove(entry.path, ec) && !ec) {
            removedBytes += entry.bytes;
            if (!entry.temporary) totalBytes -= entry.bytes;
            if (++removedFiles >= 256) break;
        }
        ec.clear();
    }
    return removedBytes;
}
} // namespace detail

// ===========================================================================
// Tile cache
// ===========================================================================
std::wstring CacheManager::GetTileCacheDir()
{
    auto dir = GetBaseDir() + L"\\map_tiles";
    fs::create_directories(dir);
    return dir;
}

uint64_t CacheManager::GetTileCacheSize()
{
    return GetDirSize(GetBaseDir() + L"\\map_tiles");
}

bool CacheManager::ClearTileCache()
{
    return ClearDir(GetBaseDir() + L"\\map_tiles");
}

// ===========================================================================
// ===========================================================================
// [核心方法]: 汇总计算所有缓存类型占用的总大小
// ===========================================================================
uint64_t CacheManager::GetTotalCacheSize()
{
    return GetThumbnailCacheSize() +
        GetPreviewCacheSize() +
        GetTileCacheSize();
}

bool CacheManager::ClearAllCaches()
{
    bool ok = ClearThumbnails();
    ok = ClearPreviews() && ok;
    ok = ClearTileCache() && ok;
    return ok;
}

// ===========================================================================
// ===========================================================================
// [核心方法]: 计算指定目录占用的大小（仅统计常规文件，忽略目录或访问错误）
// ===========================================================================
uint64_t CacheManager::GetDirSize(const std::wstring& dir)
{
    uint64_t total = 0;
    try {
        if (!fs::exists(dir)) return 0;
        for (const auto& entry : fs::recursive_directory_iterator(dir)) {
            if (entry.is_regular_file()) {
                total += static_cast<uint64_t>(entry.file_size());
            }
        }
    }
    catch (...) {
        // directory may not exist – that is fine
    }
    return total;
}

// ===========================================================================
// ===========================================================================
// [核心方法]: 清理指定目录下的所有条目（文件和子文件夹），保留根目录自身
// ===========================================================================
bool CacheManager::ClearDir(const std::wstring& dir)
{
    try {
        if (!fs::exists(dir)) return true;
        for (const auto& entry : fs::directory_iterator(dir)) {
            fs::remove_all(entry.path());
        }
        return true;
    }
    catch (...) {
        return false;
    }
}

} // namespace mimage::core
