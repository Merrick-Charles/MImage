// [主要功能]: 本地文件夹遍历与照片元数据提取器实现
#include "pch.h"
#include "Core/Localization.h"
#include "Image/MediaFormats.h"
#include "ScanManager.h"
#include "Data/AlbumRepository.h"
#include "Data/ImageRepository.h"
#include "Data/LocationRepository.h"
#include "Core/AiPreferences.h"
#include "Core/OfflineGeocoder.h"
#include "Image/ExifReader.h"
#include "Image/ThumbnailGenerator.h"
#include "Core/CacheManager.h"
#include <bcrypt.h>
#include <unordered_set>

#pragma comment(lib, "bcrypt.lib")

namespace mimage::core {
using mimage::i18n::Tr;
static std::string NowIso8601();

namespace {
std::string ComputeFileContentHash(const std::wstring& filePath, int64_t fileSize)
{
    HANDLE hFile = CreateFileW(
        filePath.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_SEQUENTIAL_SCAN,
        nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        return {};
    }

    struct FileGuard {
        HANDLE h;
        ~FileGuard() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); }
    } fileGuard{ hFile };

    if (fileSize <= 0) {
        LARGE_INTEGER li{};
        if (!GetFileSizeEx(hFile, &li) || li.QuadPart <= 0) {
            return {};
        }
        fileSize = li.QuadPart;
    }

    BCRYPT_HASH_HANDLE hHash = nullptr;
    if (BCryptCreateHash(BCRYPT_SHA256_ALG_HANDLE, &hHash, nullptr, 0, nullptr, 0, 0) != 0 || !hHash) {
        return {};
    }
    struct HashGuard {
        BCRYPT_HASH_HANDLE h;
        ~HashGuard() { if (h) BCryptDestroyHash(h); }
    } hashGuard{ hHash };

    // Incorporate 64-bit fileSize into the digest header
    BCryptHashData(hHash, reinterpret_cast<PUCHAR>(&fileSize), sizeof(fileSize), 0);

    constexpr int64_t kFullHashThreshold = 4 * 1024 * 1024; // 4 MB
    constexpr DWORD kBufferSize = 64 * 1024;                // 64 KB
    std::vector<unsigned char> buffer(kBufferSize);

    auto hashRange = [&](int64_t offset, int64_t length) -> bool {
        LARGE_INTEGER pos{};
        pos.QuadPart = offset;
        if (!SetFilePointerEx(hFile, pos, nullptr, FILE_BEGIN)) {
            return false;
        }
        int64_t remaining = length;
        while (remaining > 0) {
            const DWORD toRead = static_cast<DWORD>(std::min<int64_t>(remaining, kBufferSize));
            DWORD bytesRead = 0;
            if (!ReadFile(hFile, buffer.data(), toRead, &bytesRead, nullptr) || bytesRead == 0) {
                break;
            }
            if (BCryptHashData(hHash, buffer.data(), bytesRead, 0) != 0) {
                return false;
            }
            remaining -= bytesRead;
        }
        return true;
    };

    if (fileSize <= kFullHashThreshold) {
        if (!hashRange(0, fileSize)) return {};
    } else {
        // For large RAW/Video files (> 4 MB), hash head (256 KB) + middle (256 KB) + tail (256 KB)
        constexpr int64_t kSampleChunk = 256 * 1024;
        if (!hashRange(0, kSampleChunk)) return {};
        if (!hashRange((fileSize - kSampleChunk) / 2, kSampleChunk)) return {};
        if (!hashRange(fileSize - kSampleChunk, kSampleChunk)) return {};
    }

    unsigned char digest[32]{};
    if (BCryptFinishHash(hHash, digest, sizeof(digest), 0) != 0) {
        return {};
    }

    constexpr char kHexDigits[] = "0123456789abcdef";
    std::string hex;
    hex.reserve(sizeof(digest) * 2);
    for (unsigned char b : digest) {
        hex.push_back(kHexDigits[b >> 4]);
        hex.push_back(kHexDigits[b & 0x0F]);
    }
    return hex;
}
std::string BoolText(bool value)
{
    return value ? "true" : "false";
}

std::string ErrorText(const std::error_code& ec)
{
    return ec ? ec.message() : "none";
}

std::string FileTimeToIsoDate(FILETIME const& fileTime)
{
    FILETIME localFileTime{};
    SYSTEMTIME systemTime{};
    if (!FileTimeToLocalFileTime(&fileTime, &localFileTime) ||
        !FileTimeToSystemTime(&localFileTime, &systemTime)) {
        return {};
    }

    char buffer[32]{};
    std::snprintf(
        buffer,
        sizeof(buffer),
        "%04u-%02u-%02uT%02u:%02u:%02u",
        systemTime.wYear,
        systemTime.wMonth,
        systemTime.wDay,
        systemTime.wHour,
        systemTime.wMinute,
        systemTime.wSecond);
    return buffer;
}

std::string FileModifiedTime(const std::wstring& filePath)
{
    WIN32_FILE_ATTRIBUTE_DATA attributes{};
    if (!GetFileAttributesExW(filePath.c_str(), GetFileExInfoStandard, &attributes)) {
        return {};
    }
    return FileTimeToIsoDate(attributes.ftLastWriteTime);
}

#ifdef _DEBUG
std::wstring ImportDebugLogPath()
{
    PWSTR localAppData = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &localAppData))) {
        return {};
    }

    std::wstring basePath(localAppData);
    CoTaskMemFree(localAppData);
    basePath += L"\\MImage";
    fs::create_directories(basePath);
    return basePath + L"\\import_debug.log";
}
#endif

void WriteImportDebug(const std::string& message)
{
#ifdef _DEBUG
    auto path = ImportDebugLogPath();
    if (!path.empty()) {
        std::ofstream log(fs::path(path), std::ios::app);
        if (log) {
            log << NowIso8601() << " " << message << "\n";
        }
    }
#endif
    OutputDebugStringA((message + "\n").c_str());
}
} // namespace

// ---------------------------------------------------------------------------
// SupportedExtensions – static list of every image extension the scanner
// recognises.  The vector is constructed once and shared across all callers.
// ---------------------------------------------------------------------------
// [核心方法]: 声明并返回系统所支持解析的所有图像扩展名列表
const std::vector<std::wstring>& ScanManager::SupportedExtensions()
{
    return image::formats::AcceptedExtensions();
}

// ---------------------------------------------------------------------------
// Construction
// ---------------------------------------------------------------------------
ScanManager::ScanManager(
    std::shared_ptr<data::ImageRepository> imageRepo,
    std::shared_ptr<data::LocationRepository> locationRepo,
    std::shared_ptr<data::AlbumRepository> albumRepo)
    : m_imageRepo(std::move(imageRepo))
    , m_locationRepo(std::move(locationRepo))
    , m_albumRepo(std::move(albumRepo))
{
}

// ---------------------------------------------------------------------------
// IsImageFile – case-insensitive extension check against the supported list
// ---------------------------------------------------------------------------
// [内部方法]: 判断给定的扩展名是否合法（不区分大小写与受支持的扩展名匹配）
bool ScanManager::IsImageFile(const std::wstring& ext)
{
    return image::formats::IsAcceptedExtension(ext);
}

// ---------------------------------------------------------------------------
// Helper: current time as ISO-8601 local-time string
// ---------------------------------------------------------------------------
static std::string NowIso8601()
{
    auto now = std::chrono::system_clock::now();
    auto t = std::chrono::system_clock::to_time_t(now);
    struct tm localTm{};
    localtime_s(&localTm, &t);
    char buf[64];
    strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%S", &localTm);
    return buf;
}

// ---------------------------------------------------------------------------
// ScanFile – build an ImageItem for a single file (EXIF + filesystem info)
// ---------------------------------------------------------------------------
// 解析单个图像文件的元数据 (如EXIF、GPS、大小等)
// [内部方法]: 深度提取单个文件的各类元数据并封装成模型数据对象
models::ImageItem ScanManager::ScanFile(const std::wstring& filePath)
{
    models::ImageItem item;

    std::string pathStr = winrt::to_string(filePath);
    item.filePath = pathStr;

    // Extract filename from path
    auto pos = filePath.find_last_of(L"\\/");
    item.filename = (pos != std::wstring::npos)
        ? winrt::to_string(filePath.substr(pos + 1))
        : pathStr;

    // File size
    try {
        item.fileSize = static_cast<int64_t>(fs::file_size(filePath));
    }
    catch (...) {
        item.fileSize = 0;
    }

    item.dateAdded = NowIso8601();
    item.modifiedAt = FileModifiedTime(filePath);

    // EXIF metadata
    auto exif = image::ExifReader::Read(filePath);
    item.width        = exif.width;
    item.height       = exif.height;
    item.orientation  = exif.orientation;
    item.dateTaken    = exif.dateTaken;
    item.cameraModel  = exif.cameraModel;
    item.lens         = exif.lens;
    item.focalLength  = exif.focalLength;
    item.exposureTime = exif.exposureTime;
    item.iso          = exif.iso;
    item.aperture     = exif.aperture;
    item.gpsLatitude  = exif.gpsLatitude;
    item.gpsLongitude = exif.gpsLongitude;

    if (exif.hasGps) {
        ResolveLocation(item);
    }

    if (item.fileHash.empty() && item.fileSize > 0) {
        item.fileHash = ComputeFileContentHash(filePath, item.fileSize);
    }

    return item;
}

bool ScanManager::IsDuplicateOrBackfillHash(
    const std::wstring& filePath,
    int64_t fileSize,
    std::string& outHash)
{
    outHash.clear();
    if (!m_imageRepo) return false;

    if (fileSize <= 0) {
        std::error_code ec;
        auto sz = fs::file_size(filePath, ec);
        if (!ec && sz > 0) {
            fileSize = static_cast<int64_t>(sz);
        }
    }
    if (fileSize <= 0) return false;

    outHash = ComputeFileContentHash(filePath, fileSize);
    if (outHash.empty()) return false;

    if (m_imageRepo->HasDuplicateHash(outHash)) {
        return true;
    }

    // Check legacy imported rows that share the exact same file_size but had empty file_hash
    auto candidates = m_imageRepo->GetUnhashedPathsBySize(fileSize);
    for (const auto& [candidateId, candidatePathUtf8] : candidates) {
        std::wstring candidatePathW(winrt::to_hstring(candidatePathUtf8).c_str());
        std::string candidateHash = ComputeFileContentHash(candidatePathW, fileSize);
        if (!candidateHash.empty()) {
            m_imageRepo->UpdateFileHash(candidateId, candidateHash);
            if (candidateHash == outHash) {
                return true;
            }
        }
    }

    return false;
}

// ---------------------------------------------------------------------------
// ResolveLocation – reverse-geocode via location repo; fall back to lat,lon
// ---------------------------------------------------------------------------
// [内部方法]: 利用地理库或经纬度拼接来为图片填充具体的位置展示名称
void ScanManager::ResolveLocation(models::ImageItem& item)
{
    item.locationName = data::ResolveOrFormatLocation(
        item.gpsLatitude,
        item.gpsLongitude,
        m_locationRepo.get(),
        OfflineGeocoder::Instance(),
        AiPreferences::GetOfflineGeocodingEnabled());
}

// ---------------------------------------------------------------------------
// ---------------------------------------------------------------------------
// 递归扫描整个文件夹，提取所有合法图片的元数据并跳过已存在的图片
// [核心方法]: 委托执行详细扫描并仅返回导入的图片数量
// ---------------------------------------------------------------------------
int ScanManager::ScanFolder(const std::wstring& folderPath, ProgressCallback progress)
{
    return ScanFolderDetailed(folderPath, std::move(progress)).imported;
}

// 导入单一图片文件，包含存在性校验与格式验证
// [核心方法]: 对单个指定图片进行校验并尝试读取解析后导入到数据库
ScanResult ScanManager::ScanFilePath(const std::wstring& filePath, int64_t targetAlbumId)
{
    ScanResult result;
    const std::string pathStr = winrt::to_string(filePath);
    const auto ext = fs::path(filePath).extension().wstring();
    const std::string extStr = winrt::to_string(ext);

    auto attachToAlbum = [&](int64_t imageId) {
        if (targetAlbumId > 0 && m_albumRepo && imageId > 0) {
            if (m_albumRepo->AddImage(targetAlbumId, imageId)) {
                ++result.addedToAlbum;
            }
        }
    };

    std::error_code ec;
    const bool exists = fs::exists(filePath, ec);
    const auto existsError = ec;
    ec.clear();
    const bool regular = exists && fs::is_regular_file(filePath, ec);
    const auto regularError = ec;

    WriteImportDebug(
        "ScanFilePath path=\"" + pathStr +
        "\" ext=\"" + extStr +
        "\" exists=" + BoolText(exists) +
        " exists_error=\"" + ErrorText(existsError) +
        "\" regular=" + BoolText(regular) +
        " regular_error=\"" + ErrorText(regularError) + "\"");

    if (!exists) {
        result.detail = Tr("文件不存在或无法访问：", "Selected file does not exist or cannot be accessed: ") + pathStr +
            " (" + ErrorText(existsError) + ")";
        WriteImportDebug("ScanFilePath result=not_found detail=\"" + result.detail + "\"");
        return result;
    }

    if (!regular) {
        result.detail = Tr("所选路径不是普通文件：", "Selected path is not a regular file: ") + pathStr +
            " (" + ErrorText(regularError) + ")";
        WriteImportDebug("ScanFilePath result=not_regular detail=\"" + result.detail + "\"");
        return result;
    }

    if (!IsImageFile(ext)) {
        result.detail = Tr("不支持的文件扩展名：", "Unsupported file extension: ") + extStr;
        WriteImportDebug("ScanFilePath result=unsupported_extension detail=\"" + result.detail + "\"");
        return result;
    }

    result.found = 1;

    auto existing = m_imageRepo->GetByPath(pathStr);
    if (existing.has_value()) {
        attachToAlbum(existing->id);
        result.skipped = 1;
        result.detail = Tr("图片已在图库中：", "Image is already imported: ") + pathStr;
        WriteImportDebug("ScanFilePath result=already_imported detail=\"" + result.detail + "\"");
        return result;
    }

    int64_t fileSize = 0;
    {
        std::error_code sizeEc;
        auto sz = fs::file_size(filePath, sizeEc);
        if (!sizeEc) fileSize = static_cast<int64_t>(sz);
    }
    std::string contentHash;
    if (IsDuplicateOrBackfillHash(filePath, fileSize, contentHash)) {
        if (targetAlbumId > 0 && m_albumRepo && !contentHash.empty()) {
            if (auto existingByHash = m_imageRepo->GetByHash(contentHash)) {
                attachToAlbum(existingByHash->id);
            }
        }
        result.skipped = 1;
        result.detail = Tr("已跳过内容相同的图片：", "Skipped duplicate image (hash match): ") + pathStr;
        WriteImportDebug("ScanFilePath result=duplicate_hash detail=\"" + result.detail + "\"");
        return result;
    }

    std::vector<models::ImageItem> items;
    auto scannedItem = ScanFile(filePath);
    if (!contentHash.empty()) {
        scannedItem.fileHash = std::move(contentHash);
    }
    items.push_back(std::move(scannedItem));
    result.imported = m_imageRepo->InsertBatch(items);
    if (result.imported == 0) {
        result.skipped = 1;
        result.detail = Tr("未能将图片写入数据库：", "Database did not insert the selected image: ") + pathStr;
        WriteImportDebug("ScanFilePath result=insert_failed detail=\"" + result.detail + "\"");
    }
    else {
        if (targetAlbumId > 0 && m_albumRepo) {
            if (auto insertedItem = m_imageRepo->GetByPath(pathStr)) {
                attachToAlbum(insertedItem->id);
            }
        }
        result.detail = "Imported image: " + pathStr;
        WriteImportDebug("ScanFilePath result=imported detail=\"" + result.detail + "\"");
    }

    return result;
}

// [核心方法]: 执行详尽的递归扫描、批量元数据读取、去重比对，并分批插入数据库
ScanResult ScanManager::RefreshFilePath(const std::wstring& filePath)
{
    const auto path = winrt::to_string(filePath);
    auto existing = m_imageRepo->GetByPath(path);
    if (!existing.has_value()) {
        return ScanFilePath(filePath);
    }

    ScanResult result;
    result.found = 1;
    try {
        auto refreshed = ScanFile(filePath);
        refreshed.id = existing->id;
        refreshed.dateAdded = existing->dateAdded;
        refreshed.favorite = existing->favorite;
        refreshed.thumbnailPath.clear();
        if (m_imageRepo->Update(refreshed)) {
            result.imported = 1;
            result.detail = "Refreshed image: " + path;
        }
        else {
            result.skipped = 1;
            result.detail = "Unable to refresh image: " + path;
        }
    }
    catch (...) {
        result.skipped = 1;
        result.detail = "Unable to read modified image: " + path;
    }
    return result;
}

ScanResult ScanManager::MoveFilePath(
    const std::wstring& oldPath,
    const std::wstring& newPath)
{
    const auto oldPathStr = winrt::to_string(oldPath);
    const auto newPathStr = winrt::to_string(newPath);
    auto existing = m_imageRepo->GetByPath(oldPathStr);
    if (!existing.has_value()) {
        // Not a direct image match; check if oldPath was a directory
        std::error_code ec;
        if (fs::is_directory(newPath, ec) && !ec) {
            int renamedCount = m_imageRepo->RenameDirectory(oldPathStr, newPathStr);
            ScanResult dirResult;
            dirResult.found = renamedCount;
            dirResult.imported = renamedCount;
            dirResult.detail = "Renamed directory containing " + std::to_string(renamedCount) + " photos";
            return dirResult;
        }
        return ScanFilePath(newPath);
    }

    ScanResult result;
    result.found = 1;
    try {
        const auto newFilename = fs::path(newPath).filename().string();
        std::string newThumbnailPath = existing->thumbnailPath;

        // Smart rename pairing: migrate existing thumbnail without regeneration
        if (!existing->thumbnailPath.empty()) {
            if (existing->thumbnailPath == existing->filePath) {
                // Direct-read bypass: thumbnail is the source image itself
                newThumbnailPath = newPathStr;
            } else {
                // Generated thumbnail in cache dir: rename thumbnail file to match new sourcePath hash
                auto newCacheKey = image::ThumbnailGenerator::BuildCacheKey(newPath);
                auto expectedNewThumb = image::ThumbnailGenerator::GetCachePath(
                    newCacheKey,
                    CacheManager::Instance().GetThumbnailDir());

                std::error_code renameEc;
                fs::path oldThumbPath(existing->thumbnailPath);
                if (fs::exists(oldThumbPath, renameEc) && !renameEc) {
                    fs::rename(oldThumbPath, expectedNewThumb, renameEc);
                    if (!renameEc) {
                        newThumbnailPath = winrt::to_string(expectedNewThumb);
                    }
                }
            }
        }

        // Fast atomic path rename in database
        if (m_imageRepo->RenamePath(oldPathStr, newPathStr, newFilename, newThumbnailPath)) {
            result.imported = 1;
            result.detail = "Atomically renamed image: " + newPathStr;
        } else {
            result.skipped = 1;
            result.detail = "Unable to rename image in database: " + newPathStr;
        }
    }
    catch (const std::exception& e) {
        result.skipped = 1;
        result.detail = "Exception renaming image: " + std::string(e.what());
    }
    catch (...) {
        result.skipped = 1;
        result.detail = "Unable to read moved image";
    }
    return result;
}

ScanResult ScanManager::ScanFolderDetailed(
    const std::wstring& folderPath,
    ProgressCallback progress,
    int64_t targetAlbumId)
{
    constexpr size_t BatchSize = 128;
    std::vector<models::ImageItem> pendingItems;
    pendingItems.reserve(BatchSize);
    std::unordered_set<std::string> seenHashesInScan;
    std::unordered_set<int64_t> linkedAlbumImageIds;
    std::unordered_set<std::string> pendingDuplicateHashesForAlbum;
    int duplicateCount = 0;
    ScanResult result;

    auto linkImageIdToAlbum = [&](int64_t imageId) {
        if (targetAlbumId <= 0 || !m_albumRepo || imageId <= 0) {
            return;
        }
        if (linkedAlbumImageIds.insert(imageId).second) {
            if (m_albumRepo->AddImage(targetAlbumId, imageId)) {
                ++result.addedToAlbum;
            }
        }
    };

    auto flushPending = [&]() {
        if (pendingItems.empty()) {
            return;
        }

        const int attempted = static_cast<int>(pendingItems.size());
        const int inserted = m_imageRepo->InsertBatch(pendingItems);
        result.imported += inserted;
        result.skipped += attempted - inserted;
        if (targetAlbumId > 0 && m_albumRepo) {
            for (const auto& pendingItem : pendingItems) {
                if (auto storedItem = m_imageRepo->GetByPath(pendingItem.filePath)) {
                    linkImageIdToAlbum(storedItem->id);
                } else if (!pendingItem.fileHash.empty()) {
                    if (auto byHash = m_imageRepo->GetByHash(pendingItem.fileHash)) {
                        linkImageIdToAlbum(byHash->id);
                    }
                }
            }
        }
        pendingItems.clear();
    };

    std::error_code ec;
    if (!fs::exists(folderPath, ec) || !fs::is_directory(folderPath, ec)) {
        result.detail = Tr("文件夹不存在或无法访问：", "Selected folder does not exist or cannot be accessed: ") +
            winrt::to_string(folderPath) + " (" + ErrorText(ec) + ")";
        WriteImportDebug("ScanFolderDetailed result=invalid_folder detail=\"" + result.detail + "\"");
        return result;
    }

    WriteImportDebug("ScanFolderDetailed path=\"" + winrt::to_string(folderPath) + "\"");

    fs::recursive_directory_iterator it(
        folderPath,
        fs::directory_options::skip_permission_denied,
        ec);
    fs::recursive_directory_iterator end;

    int current = 0;
    while (!ec && it != end) {
        const auto entryPath = it->path();
        std::error_code entryEc;
        if (it->is_regular_file(entryEc)) {
            auto ext = entryPath.extension().wstring();
            if (IsImageFile(ext)) {
                const auto filePath = entryPath.wstring();
                const std::string pathStr = winrt::to_string(filePath);
                ++result.found;
                ++current;

                auto existing = m_imageRepo->GetByPath(pathStr);
                if (!existing.has_value()) {
                    try {
                        int64_t fileSize = 0;
                        std::error_code sizeEc;
                        auto sz = fs::file_size(filePath, sizeEc);
                        if (!sizeEc) fileSize = static_cast<int64_t>(sz);

                        std::string contentHash;
                        bool isDuplicate = IsDuplicateOrBackfillHash(filePath, fileSize, contentHash);
                        if (!isDuplicate && !contentHash.empty() && seenHashesInScan.contains(contentHash)) {
                            isDuplicate = true;
                        }

                        if (isDuplicate) {
                            ++result.skipped;
                            ++duplicateCount;
                            if (targetAlbumId > 0 && m_albumRepo && !contentHash.empty()) {
                                pendingDuplicateHashesForAlbum.insert(contentHash);
                            }
                            WriteImportDebug(
                                "ScanFolderDetailed skip_duplicate path=\"" + pathStr +
                                "\" hash=\"" + contentHash + "\"");
                        } else {
                            if (!contentHash.empty()) {
                                seenHashesInScan.insert(contentHash);
                            }
                            auto scannedItem = ScanFile(filePath);
                            if (!contentHash.empty()) {
                                scannedItem.fileHash = std::move(contentHash);
                            }
                            pendingItems.push_back(std::move(scannedItem));
                        }
                    }
                    catch (const std::exception& ex) {
                        ++result.skipped;
                        WriteImportDebug(
                            "ScanFolderDetailed skip path=\"" + pathStr +
                            "\" exception=\"" + ex.what() + "\"");
                    }
                    catch (...) {
                        ++result.skipped;
                        WriteImportDebug(
                            "ScanFolderDetailed skip path=\"" + pathStr +
                            "\" exception=\"unknown\"");
                    }
                }
                else {
                    ++result.skipped;
                    ++duplicateCount;
                    linkImageIdToAlbum(existing->id);
                }

                if (pendingItems.size() >= BatchSize) {
                    flushPending();
                }

                if (progress) {
                    progress(current, 0, filePath);
                }

                if (current % 500 == 0) {
                    WriteImportDebug(
                        "ScanFolderDetailed progress found=" + std::to_string(result.found) +
                        " imported=" + std::to_string(result.imported) +
                        " skipped=" + std::to_string(result.skipped));
                }
            }
        }

        it.increment(ec);
        if (ec) {
            WriteImportDebug("ScanFolderDetailed iterator_error=\"" + ErrorText(ec) + "\"");
            ec.clear();
            it.increment(ec);
        }
    }

    flushPending();

    if (targetAlbumId > 0 && m_albumRepo && !pendingDuplicateHashesForAlbum.empty()) {
        for (const auto& dupHash : pendingDuplicateHashesForAlbum) {
            if (auto byHash = m_imageRepo->GetByHash(dupHash)) {
                linkImageIdToAlbum(byHash->id);
            }
        }
    }

    if (result.found == 0) {
        result.detail = Tr("文件夹中没有支持的图片：", "No supported images found in folder: ") + winrt::to_string(folderPath);
        WriteImportDebug("ScanFolderDetailed result=no_images detail=\"" + result.detail + "\"");
    }
    else if (result.imported == 0 && duplicateCount > 0) {
        result.detail = Tr("共找到 ", "Found ") + std::to_string(result.found) +
            Tr(" 张图片，按内容或路径跳过 ", " images; skipped ") + std::to_string(duplicateCount) + Tr(" 个重复文件。", " duplicate file(s) via hash/path check.");
        WriteImportDebug("ScanFolderDetailed result=all_duplicates detail=\"" + result.detail + "\"");
    }
    else {
        result.detail =
            Tr("文件夹扫描结果，发现 ", "Folder scan found=") + std::to_string(result.found) +
            Tr("，导入 ", " imported=") + std::to_string(result.imported) +
            Tr("，跳过 ", " skipped=") + std::to_string(result.skipped) +
            Tr("，重复 ", " duplicates=") + std::to_string(duplicateCount);
        WriteImportDebug("ScanFolderDetailed result=done detail=\"" + result.detail + "\"");
    }

    return result;
}

} // namespace mimage::core
