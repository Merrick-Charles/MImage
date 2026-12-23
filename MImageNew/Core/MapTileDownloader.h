// [主要功能]: 离线高清地图瓦片（PMTiles/MBTiles）分片下载、断点续传、SHA-256 校验与本地导入服务
#pragma once
#include <windows.h>
#include "Core/Localization.h"
#include <winhttp.h>
#include <bcrypt.h>
#include <shlobj.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include <winrt/base.h>

#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "bcrypt.lib")

namespace mimage::core {
using mimage::i18n::Tr;

struct TileReleaseConfig {
    std::string repo = "Merrick-Charles/MImage";
    std::string releaseTag = "map-tiles-v1";
    std::string releasePageUrl = "https://github.com/Merrick-Charles/MImage/releases/tag/map-tiles-v1";
    std::string manifestUrl = "https://github.com/Merrick-Charles/MImage/releases/download/map-tiles-v1/manifest.json";
    std::string displaySizeText = Tr("约 3.14 GB", "About 3.14 GB");
};

struct TileManifestPart {
    std::string name;
    std::string url;
    uint64_t size = 0;
    std::string sha256;
};

struct TileManifest {
    std::string version;
    std::string filename;
    uint64_t totalSize = 0;
    std::string sha256;
    std::vector<TileManifestPart> parts;
};

struct TileTransferProgress {
    uint64_t bytesDone = 0;
    uint64_t bytesTotal = 0;
    double bytesPerSecond = 0.0;
    std::wstring stageText;
};

struct TileTransferResult {
    bool success = false;
    bool cancelled = false;
    std::filesystem::path installedPath;
    std::string error;
};

class MapTileDownloader {
public:
    using ProgressCallback = std::function<void(const TileTransferProgress&)>;
    using CancelCallback = std::function<bool()>;

    static std::filesystem::path UserTileDirectory() {
        PWSTR localAppData = nullptr;
        std::filesystem::path base;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &localAppData)) && localAppData) {
            base = localAppData;
        }
        CoTaskMemFree(localAppData);
        if (base.empty()) {
            return {};
        }
        return base / L"MImage" / L"Map" / L"Tiles";
    }

    static TileReleaseConfig LoadReleaseConfig(const std::filesystem::path& mapFolder) {
        TileReleaseConfig cfg;
        const auto cfgPath = mapFolder / L"tile-release.json";
        try {
            std::ifstream in(cfgPath, std::ios::binary);
            if (!in) {
                return cfg;
            }
            auto j = nlohmann::json::parse(in);
            if (j.contains("repo") && j["repo"].is_string() && !j["repo"].get<std::string>().empty()) {
                cfg.repo = j["repo"].get<std::string>();
            }
            if (j.contains("releaseTag") && j["releaseTag"].is_string() && !j["releaseTag"].get<std::string>().empty()) {
                cfg.releaseTag = j["releaseTag"].get<std::string>();
            }
            if (j.contains("releasePageUrl") && j["releasePageUrl"].is_string() && !j["releasePageUrl"].get<std::string>().empty()) {
                cfg.releasePageUrl = j["releasePageUrl"].get<std::string>();
            } else {
                cfg.releasePageUrl = "https://github.com/" + cfg.repo + "/releases/tag/" + cfg.releaseTag;
            }
            if (j.contains("manifestUrl") && j["manifestUrl"].is_string() && !j["manifestUrl"].get<std::string>().empty()) {
                cfg.manifestUrl = j["manifestUrl"].get<std::string>();
            } else {
                cfg.manifestUrl = "https://github.com/" + cfg.repo + "/releases/download/" + cfg.releaseTag + "/manifest.json";
            }
            if (j.contains("displaySizeText") && j["displaySizeText"].is_string() && !j["displaySizeText"].get<std::string>().empty()) {
                cfg.displaySizeText = j["displaySizeText"].get<std::string>();
            }
        } catch (...) {
        }
        return cfg;
    }

    static bool IsSafeBasename(std::string_view name) noexcept {
        if (name.empty() || name.size() > 160) return false;
        if (name == "." || name == "..") return false;
        if (name.find('/') != std::string_view::npos ||
            name.find('\\') != std::string_view::npos ||
            name.find(':') != std::string_view::npos ||
            name.find("..") != std::string_view::npos) {
            return false;
        }
        return true;
    }

    static std::string ToLowerAscii(std::string s) {
        for (char& ch : s) {
            if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
        }
        return s;
    }

    static std::optional<TileManifest> ParseManifestJson(const std::string& jsonText, std::string* errorOut = nullptr) {
        auto fail = [&](std::string msg) -> std::optional<TileManifest> {
            if (errorOut) *errorOut = std::move(msg);
            return std::nullopt;
        };
        try {
            auto root = nlohmann::json::parse(jsonText);
            if (!root.is_object()) return fail(Tr("瓦片清单格式无效（非 JSON 对象）", "Invalid tile manifest. Expected a JSON object."));
            TileManifest m;
            m.version = root.value("version", "1");
            m.filename = root.value("filename", "");
            m.totalSize = root.value("totalSize", uint64_t{ 0 });
            m.sha256 = ToLowerAscii(root.value("sha256", ""));
            if (!IsSafeBasename(m.filename)) {
                return fail(Tr("瓦片清单文件名不合法", "Invalid filename in tile manifest"));
            }
            const auto lowerName = ToLowerAscii(m.filename);
            if (!lowerName.ends_with(".pmtiles") && !lowerName.ends_with(".mbtiles")) {
                return fail(Tr("瓦片清单目标仅支持 .pmtiles 或 .mbtiles", "Only .pmtiles and .mbtiles files are supported"));
            }
            if (!root.contains("parts") || !root["parts"].is_array() || root["parts"].empty()) {
                return fail(Tr("瓦片清单缺少分片列表", "Missing list of tile parts"));
            }
            uint64_t sumParts = 0;
            for (const auto& item : root["parts"]) {
                if (!item.is_object()) return fail(Tr("瓦片分片条目格式无效", "Invalid tile part entry"));
                TileManifestPart part;
                part.name = item.value("name", "");
                part.url = item.value("url", "");
                part.size = item.value("size", uint64_t{ 0 });
                part.sha256 = ToLowerAscii(item.value("sha256", ""));
                if (!IsSafeBasename(part.name)) {
                    return fail(Tr("瓦片分片名称不合法", "Invalid tile part name"));
                }
                if (part.url.rfind("https://", 0) != 0) {
                    return fail(Tr("瓦片分片下载地址必须使用 HTTPS", "Tile parts must use HTTPS"));
                }
                if (part.size == 0) {
                    return fail(Tr("瓦片分片大小无效", "Invalid tile part size"));
                }
                sumParts += part.size;
                m.parts.push_back(std::move(part));
            }
            if (m.totalSize == 0) m.totalSize = sumParts;
            if (m.totalSize != sumParts) {
                return fail(Tr("瓦片清单总大小与分片大小之和不一致", "Manifest size does not match the sum of the parts"));
            }
            return m;
        } catch (const std::exception& ex) {
            return fail(std::string(Tr("解析瓦片清单失败：", "Could not parse tile manifest: ")) + ex.what());
        }
    }

    static bool ValidateTileMagicHeader(const std::filesystem::path& filePath, bool expectPmTiles) {
        std::ifstream in(filePath, std::ios::binary);
        if (!in) return false;
        char header[16]{};
        in.read(header, sizeof(header));
        const auto got = static_cast<size_t>(in.gcount());
        if (expectPmTiles) {
            return got >= 7 && std::memcmp(header, "PMTiles", 7) == 0;
        }
        return got >= 16 && std::memcmp(header, "SQLite format 3\0", 16) == 0;
    }

    static std::string ComputeFileSha256(
        const std::filesystem::path& filePath,
        const CancelCallback& cancel = {}) {
        BCRYPT_ALG_HANDLE alg = nullptr;
        BCRYPT_HASH_HANDLE hash = nullptr;
        struct Cleanup {
            BCRYPT_ALG_HANDLE& a;
            BCRYPT_HASH_HANDLE& h;
            ~Cleanup() {
                if (h) BCryptDestroyHash(h);
                if (a) BCryptCloseAlgorithmProvider(a, 0);
            }
        } cleanup{ alg, hash };

        if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) return {};
        if (BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) != 0) return {};

        std::ifstream in(filePath, std::ios::binary);
        if (!in) return {};
        std::vector<uint8_t> buf(1024 * 1024);
        while (in) {
            if (cancel && cancel()) return {};
            in.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
            const auto n = static_cast<ULONG>(in.gcount());
            if (n > 0) {
                if (BCryptHashData(hash, buf.data(), n, 0) != 0) return {};
            }
        }
        uint8_t digest[32]{};
        if (BCryptFinishHash(hash, digest, sizeof(digest), 0) != 0) return {};
        return HexLower(digest, sizeof(digest));
    }

    // Naturally orders split parts like default.pmtiles.part1, .part2, ..., .part10.
    static void SortPartPathsNaturally(std::vector<std::filesystem::path>& paths) {
        auto extractPartNumber = [](const std::filesystem::path& p) -> std::pair<int64_t, std::wstring> {
            const auto name = p.filename().wstring();
            std::wstring lower = name;
            for (auto& ch : lower) ch = static_cast<wchar_t>(std::towlower(static_cast<wint_t>(ch)));
            const auto pos = lower.rfind(L".part");
            if (pos != std::wstring::npos) {
                const auto digits = lower.substr(pos + 5);
                if (!digits.empty() && std::all_of(digits.begin(), digits.end(), iswdigit)) {
                    try { return { std::stoll(digits), lower }; } catch (...) {}
                }
            }
            return { -1, lower };
        };
        std::sort(paths.begin(), paths.end(), [&](const auto& a, const auto& b) {
            const auto ka = extractPartNumber(a);
            const auto kb = extractPartNumber(b);
            if (ka.first >= 0 && kb.first >= 0 && ka.first != kb.first) {
                return ka.first < kb.first;
            }
            return ka.second < kb.second;
        });
    }

    static TileTransferResult AssembleAndVerifyParts(
        const std::vector<std::filesystem::path>& partPaths,
        const std::filesystem::path& destDir,
        const std::string& targetFilename,
        const std::string& expectedSha256,
        const ProgressCallback& progress = {},
        const CancelCallback& cancel = {}) {
        TileTransferResult out;
        if (partPaths.empty()) {
            out.error = Tr("未提供瓦片分片文件", "No tile parts provided");
            return out;
        }
        if (!IsSafeBasename(targetFilename)) {
            out.error = Tr("目标瓦片文件名不合法", "Invalid output filename");
            return out;
        }
        const auto lowerTarget = ToLowerAscii(targetFilename);
        const bool isPmTiles = lowerTarget.ends_with(".pmtiles");
        const bool isMbTiles = lowerTarget.ends_with(".mbtiles");
        if (!isPmTiles && !isMbTiles) {
            out.error = Tr("仅支持导入 .pmtiles 或 .mbtiles 离线瓦片文件", "Only .pmtiles and .mbtiles files can be imported");
            return out;
        }

        std::error_code ec;
        std::filesystem::create_directories(destDir, ec);
        if (ec) {
            out.error = Tr("无法创建瓦片目录：", "Could not create the tile directory: ") + ec.message();
            return out;
        }

        uint64_t totalBytes = 0;
        for (const auto& p : partPaths) {
            const auto sz = std::filesystem::file_size(p, ec);
            if (ec || sz == 0) {
                out.error = Tr("无法读取分片文件：", "Could not read part: ") + winrt::to_string(p.filename().wstring());
                return out;
            }
            totalBytes += sz;
        }

        BCRYPT_ALG_HANDLE alg = nullptr;
        BCRYPT_HASH_HANDLE hash = nullptr;
        struct HashCleanup {
            BCRYPT_ALG_HANDLE& a;
            BCRYPT_HASH_HANDLE& h;
            ~HashCleanup() {
                if (h) BCryptDestroyHash(h);
                if (a) BCryptCloseAlgorithmProvider(a, 0);
            }
        } hashCleanup{ alg, hash };

        if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0 ||
            BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) != 0) {
            out.error = Tr("无法初始化 SHA-256 校验器", "Could not initialize SHA-256");
            return out;
        }

        const auto finalPath = destDir / winrt::to_hstring(targetFilename).c_str();
        auto tempPath = finalPath;
        tempPath += L"." + std::to_wstring(GetCurrentProcessId()) + L".assembling.tmp";

        struct TempCleanup {
            std::filesystem::path p;
            bool committed = false;
            ~TempCleanup() {
                if (!committed) {
                    std::error_code ignored;
                    std::filesystem::remove(p, ignored);
                }
            }
        } tempGuard{ tempPath, false };

        {
            std::ofstream dest(tempPath, std::ios::binary | std::ios::trunc);
            if (!dest) {
                out.error = Tr("无法写入临时瓦片文件，请检查磁盘空间和目录权限", "Cannot write temporary tiles. Check free space and folder permissions.");
                return out;
            }
            std::vector<uint8_t> buf(1024 * 1024);
            uint64_t written = 0;
            auto lastTick = std::chrono::steady_clock::now();
            uint64_t lastBytes = 0;

            for (const auto& part : partPaths) {
                std::ifstream src(part, std::ios::binary);
                if (!src) {
                    out.error = Tr("打开分片文件失败：", "Could not open part: ") + winrt::to_string(part.filename().wstring());
                    return out;
                }
                while (src) {
                    if (cancel && cancel()) {
                        out.cancelled = true;
                        out.error = Tr("已取消瓦片合并", "Merge canceled");
                        return out;
                    }
                    src.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
                    const auto n = static_cast<size_t>(src.gcount());
                    if (n == 0) break;
                    dest.write(reinterpret_cast<const char*>(buf.data()), static_cast<std::streamsize>(n));
                    if (!dest) {
                        out.error = Tr("写入瓦片文件失败（可能磁盘空间不足）", "Could not write tiles. Check free disk space.");
                        return out;
                    }
                    if (BCryptHashData(hash, buf.data(), static_cast<ULONG>(n), 0) != 0) {
                        out.error = Tr("SHA-256 计算失败", "SHA-256 calculation failed");
                        return out;
                    }
                    written += n;
                    if (progress) {
                        const auto now = std::chrono::steady_clock::now();
                        const auto dtMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - lastTick).count();
                        if (dtMs >= 120 || written == totalBytes) {
                            const double bps = dtMs > 0 ? (static_cast<double>(written - lastBytes) * 1000.0 / dtMs) : 0.0;
                            progress({ written, totalBytes, bps, Tr(L"正在合并并校验高清离线地图…", L"Merging and verifying HD tiles…") });
                            lastTick = now;
                            lastBytes = written;
                        }
                    }
                }
            }
            dest.flush();
            if (!dest) {
                out.error = Tr("刷新瓦片文件到磁盘失败", "Could not flush tiles to disk");
                return out;
            }
        }

        uint8_t digest[32]{};
        if (BCryptFinishHash(hash, digest, sizeof(digest), 0) != 0) {
            out.error = Tr("完成 SHA-256 校验失败", "Could not finish SHA-256 verification");
            return out;
        }
        const auto actualSha = HexLower(digest, sizeof(digest));
        if (!expectedSha256.empty() && actualSha != ToLowerAscii(expectedSha256)) {
            out.error = Tr("高清瓦片校验失败（SHA-256 不匹配，文件可能未下载完整）", "HD tile verification failed. SHA-256 mismatch. The download may be incomplete.");
            return out;
        }

        if (!ValidateTileMagicHeader(tempPath, isPmTiles)) {
            out.error = isPmTiles
                ? Tr("导入的文件不是有效的 PMTiles 离线地图文件", "Invalid PMTiles file")
                : Tr("导入的文件不是有效的 MBTiles 离线地图文件", "Invalid MBTiles file");
            return out;
        }

        if (!MoveFileExW(tempPath.c_str(), finalPath.c_str(),
                         MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            out.error = Tr("无法发布离线地图文件（错误码 ", "Could not save offline map (error ") + std::to_string(GetLastError()) + Tr("）", ")");
            return out;
        }
        tempGuard.committed = true;
        out.success = true;
        out.installedPath = finalPath;
        return out;
    }

    static TileTransferResult ImportLocalTileFiles(
        std::vector<std::filesystem::path> selectedPaths,
        const std::filesystem::path& destDir,
        const ProgressCallback& progress = {},
        const CancelCallback& cancel = {}) {
        TileTransferResult out;
        if (selectedPaths.empty()) {
            out.error = Tr("未选择任何瓦片文件", "No tile files selected");
            return out;
        }
        SortPartPathsNaturally(selectedPaths);
        const auto firstLower = ToLowerAscii(winrt::to_string(selectedPaths.front().filename().wstring()));
        std::string targetName;
        if (firstLower.find(".pmtiles") != std::string::npos) {
            targetName = "default.pmtiles";
        } else if (firstLower.find(".mbtiles") != std::string::npos) {
            targetName = "default.mbtiles";
        } else {
            out.error = Tr("请选择 .pmtiles、.mbtiles 或 default.pmtiles.part1/part2 分片文件", "Select .pmtiles, .mbtiles or default.pmtiles.part1/part2 files");
            return out;
        }
        return AssembleAndVerifyParts(selectedPaths, destDir, targetName, {}, progress, cancel);
    }

    static TileTransferResult DownloadFromManifest(
        const std::string& manifestUrl,
        const std::filesystem::path& destDir,
        const ProgressCallback& progress = {},
        const CancelCallback& cancel = {}) {
        TileTransferResult out;
        if (manifestUrl.rfind("https://", 0) != 0) {
            out.error = Tr("清单地址必须使用 HTTPS", "Manifest URL must use HTTPS");
            return out;
        }
        if (progress) {
            progress({ 0, 0, 0.0, Tr(L"正在获取高清离线地图清单…", L"Getting the HD offline map manifest…") });
        }

        std::string manifestText;
        std::string httpErr;
        if (!HttpGetText(manifestUrl, manifestText, cancel, &httpErr)) {
            out.cancelled = cancel && cancel();
            out.error = out.cancelled ? Tr("已取消下载", "Download canceled") : (Tr("无法获取高清地图清单：", "Could not get the HD map manifest: ") + httpErr);
            return out;
        }

        std::string parseErr;
        auto manifest = ParseManifestJson(manifestText, &parseErr);
        if (!manifest) {
            out.error = parseErr;
            return out;
        }

        const auto stagingDir = destDir / L"_download";
        std::error_code ec;
        std::filesystem::create_directories(stagingDir, ec);
        if (ec) {
            out.error = Tr("无法创建下载暂存目录：", "Could not create the download folder: ") + ec.message();
            return out;
        }

        std::vector<std::filesystem::path> partPaths;
        partPaths.reserve(manifest->parts.size());
        uint64_t completedPriorBytes = 0;

        for (size_t i = 0; i < manifest->parts.size(); ++i) {
            const auto& part = manifest->parts[i];
            const auto partFile = stagingDir / (std::wstring(winrt::to_hstring(part.name)) + L".downloading");
            partPaths.push_back(partFile);

            bool needDownload = true;
            if (std::filesystem::exists(partFile, ec) && !ec) {
                const auto existingSize = std::filesystem::file_size(partFile, ec);
                if (!ec && existingSize == part.size) {
                    if (part.sha256.empty() || ComputeFileSha256(partFile, cancel) == part.sha256) {
                        needDownload = false;
                    } else {
                        std::filesystem::remove(partFile, ec);
                    }
                } else if (!ec && existingSize > part.size) {
                    std::filesystem::remove(partFile, ec);
                }
            }

            if (needDownload) {
                std::wstring stage = Tr(L"正在下载高清离线地图（分片 ", L"Downloading HD offline map (part ") +
                    std::to_wstring(i + 1) + L"/" + std::to_wstring(manifest->parts.size()) + Tr(L"）…", L")…");
                std::string dlErr;
                if (!HttpDownloadFileResumable(
                        part.url,
                        partFile,
                        part.size,
                        completedPriorBytes,
                        manifest->totalSize,
                        stage,
                        progress,
                        cancel,
                        &dlErr)) {
                    out.cancelled = cancel && cancel();
                    out.error = out.cancelled ? Tr("已暂停/取消下载（进度已保留，可继续下载）", "Download stopped. Progress saved for later.") : dlErr;
                    return out;
                }
                if (!part.sha256.empty()) {
                    if (progress) {
                        progress({ completedPriorBytes + part.size, manifest->totalSize, 0.0,
                            Tr(L"正在校验分片 ", L"Verifying part ") + std::to_wstring(i + 1) + L"/" + std::to_wstring(manifest->parts.size()) + L"…" });
                    }
                    const auto partSha = ComputeFileSha256(partFile, cancel);
                    if (cancel && cancel()) {
                        out.cancelled = true;
                        out.error = Tr("已取消下载", "Download canceled");
                        return out;
                    }
                    if (partSha != part.sha256) {
                        std::filesystem::remove(partFile, ec);
                        out.error = Tr("分片 ", "Part ") + part.name + Tr(" 校验失败，请重试下载", " failed verification. Retry the download.");
                        return out;
                    }
                }
            }
            completedPriorBytes += part.size;
        }

        auto assembled = AssembleAndVerifyParts(
            partPaths,
            destDir,
            manifest->filename,
            manifest->sha256,
            progress,
            cancel);
        if (assembled.success) {
            std::filesystem::remove_all(stagingDir, ec);
        }
        return assembled;
    }

private:
    struct WinHttpHandle {
        HINTERNET h = nullptr;
        explicit WinHttpHandle(HINTERNET handle = nullptr) : h(handle) {}
        ~WinHttpHandle() { if (h) WinHttpCloseHandle(h); }
        WinHttpHandle(const WinHttpHandle&) = delete;
        WinHttpHandle& operator=(const WinHttpHandle&) = delete;
        operator HINTERNET() const noexcept { return h; }
    };

    static std::string HexLower(const uint8_t* bytes, size_t count) {
        static constexpr char kHex[] = "0123456789abcdef";
        std::string out;
        out.reserve(count * 2);
        for (size_t i = 0; i < count; ++i) {
            out.push_back(kHex[bytes[i] >> 4]);
            out.push_back(kHex[bytes[i] & 0x0F]);
        }
        return out;
    }

    static bool CrackHttpsUrl(
        const std::string& urlUtf8,
        std::wstring& host,
        INTERNET_PORT& port,
        std::wstring& pathAndQuery) {
        std::wstring urlW(winrt::to_hstring(urlUtf8));
        URL_COMPONENTS comps{};
        comps.dwStructSize = sizeof(comps);
        comps.dwHostNameLength = static_cast<DWORD>(-1);
        comps.dwUrlPathLength = static_cast<DWORD>(-1);
        comps.dwExtraInfoLength = static_cast<DWORD>(-1);
        if (!WinHttpCrackUrl(urlW.c_str(), static_cast<DWORD>(urlW.size()), 0, &comps)) {
            return false;
        }
        if (comps.nScheme != INTERNET_SCHEME_HTTPS) {
            return false;
        }
        host.assign(comps.lpszHostName, comps.dwHostNameLength);
        port = comps.nPort;
        pathAndQuery.assign(comps.lpszUrlPath, comps.dwUrlPathLength);
        if (comps.dwExtraInfoLength > 0 && comps.lpszExtraInfo) {
            pathAndQuery.append(comps.lpszExtraInfo, comps.dwExtraInfoLength);
        }
        if (pathAndQuery.empty()) pathAndQuery = L"/";
        return !host.empty();
    }

    static bool HttpGetText(
        const std::string& url,
        std::string& bodyOut,
        const CancelCallback& cancel,
        std::string* errorOut) {
        std::wstring host, path;
        INTERNET_PORT port = INTERNET_DEFAULT_HTTPS_PORT;
        if (!CrackHttpsUrl(url, host, port, path)) {
            if (errorOut) *errorOut = Tr("URL 格式无效或非 HTTPS", "Invalid URL or HTTPS required");
            return false;
        }
        WinHttpHandle session(WinHttpOpen(
            L"MImage-MapTileDownloader/1.0",
            WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
            WINHTTP_NO_PROXY_NAME,
            WINHTTP_NO_PROXY_BYPASS,
            0));
        if (!session) {
            if (errorOut) *errorOut = Tr("WinHTTP 初始化失败", "Could not initialize WinHTTP");
            return false;
        }
        WinHttpSetTimeouts(session, 15000, 15000, 30000, 30000);
        WinHttpHandle connect(WinHttpConnect(session, host.c_str(), port, 0));
        if (!connect) {
            if (errorOut) *errorOut = Tr("无法连接到服务器", "Could not connect to server");
            return false;
        }
        WinHttpHandle request(WinHttpOpenRequest(
            connect, L"GET", path.c_str(), nullptr,
            WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE));
        if (!request) {
            if (errorOut) *errorOut = Tr("创建 HTTP 请求失败", "Could not create HTTP request");
            return false;
        }
        DWORD redirectPolicy = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
        WinHttpSetOption(request, WINHTTP_OPTION_REDIRECT_POLICY, &redirectPolicy, sizeof(redirectPolicy));

        if (!WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
            !WinHttpReceiveResponse(request, nullptr)) {
            if (errorOut) *errorOut = Tr("网络请求失败（错误码 ", "Network request failed (error ") + std::to_string(GetLastError()) + Tr("）", ")");
            return false;
        }
        DWORD status = 0, statusSize = sizeof(status);
        WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize, WINHTTP_NO_HEADER_INDEX);
        if (status != 200) {
            if (errorOut) *errorOut = Tr("服务器返回 HTTP ", "Server returned HTTP ") + std::to_string(status);
            return false;
        }

        bodyOut.clear();
        constexpr size_t kMaxManifestBytes = 1024 * 1024;
        for (;;) {
            if (cancel && cancel()) return false;
            DWORD available = 0;
            if (!WinHttpQueryDataAvailable(request, &available) || available == 0) break;
            if (bodyOut.size() + available > kMaxManifestBytes) {
                if (errorOut) *errorOut = Tr("清单文件异常过大", "Manifest too large");
                return false;
            }
            const size_t offset = bodyOut.size();
            bodyOut.resize(offset + available);
            DWORD read = 0;
            if (!WinHttpReadData(request, bodyOut.data() + offset, available, &read)) {
                if (errorOut) *errorOut = Tr("读取响应数据失败", "Could not read the response");
                return false;
            }
            bodyOut.resize(offset + read);
            if (read == 0) break;
        }
        return !bodyOut.empty();
    }

    static bool HttpDownloadFileResumable(
        const std::string& url,
        const std::filesystem::path& destFile,
        uint64_t expectedPartSize,
        uint64_t priorCompletedBytes,
        uint64_t grandTotalBytes,
        const std::wstring& stageText,
        const ProgressCallback& progress,
        const CancelCallback& cancel,
        std::string* errorOut) {
        std::wstring host, path;
        INTERNET_PORT port = INTERNET_DEFAULT_HTTPS_PORT;
        if (!CrackHttpsUrl(url, host, port, path)) {
            if (errorOut) *errorOut = Tr("分片地址无效", "Invalid URL for tile part");
            return false;
        }

        std::error_code ec;
        uint64_t existingBytes = 0;
        if (std::filesystem::exists(destFile, ec) && !ec) {
            existingBytes = std::filesystem::file_size(destFile, ec);
            if (ec || existingBytes >= expectedPartSize) existingBytes = 0;
        }

        WinHttpHandle session(WinHttpOpen(
            L"MImage-MapTileDownloader/1.0",
            WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
            WINHTTP_NO_PROXY_NAME,
            WINHTTP_NO_PROXY_BYPASS,
            0));
        if (!session) {
            if (errorOut) *errorOut = Tr("WinHTTP 初始化失败", "Could not initialize WinHTTP");
            return false;
        }
        WinHttpSetTimeouts(session, 15000, 15000, 60000, 60000);
        WinHttpHandle connect(WinHttpConnect(session, host.c_str(), port, 0));
        if (!connect) {
            if (errorOut) *errorOut = Tr("无法连接下载服务器", "Could not connect to the download server");
            return false;
        }
        WinHttpHandle request(WinHttpOpenRequest(
            connect, L"GET", path.c_str(), nullptr,
            WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE));
        if (!request) {
            if (errorOut) *errorOut = Tr("无法创建下载请求", "Could not create download request");
            return false;
        }
        DWORD redirectPolicy = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
        WinHttpSetOption(request, WINHTTP_OPTION_REDIRECT_POLICY, &redirectPolicy, sizeof(redirectPolicy));

        std::wstring extraHeaders;
        if (existingBytes > 0) {
            extraHeaders = L"Range: bytes=" + std::to_wstring(existingBytes) + L"-\r\n";
        }
        if (!WinHttpSendRequest(
                request,
                extraHeaders.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : extraHeaders.c_str(),
                static_cast<DWORD>(extraHeaders.size()),
                WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
            !WinHttpReceiveResponse(request, nullptr)) {
            if (errorOut) *errorOut = Tr("下载连接失败（错误码 ", "Connection failed (error ") + std::to_string(GetLastError()) + Tr("）", ")");
            return false;
        }

        DWORD status = 0, statusSize = sizeof(status);
        WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize, WINHTTP_NO_HEADER_INDEX);

        bool resuming = (existingBytes > 0 && status == 206);
        if (status != 200 && !resuming) {
            if (errorOut) *errorOut = Tr("下载失败：服务器返回 HTTP ", "Download failed. Server returned HTTP ") + std::to_string(status);
            return false;
        }
        if (!resuming) {
            existingBytes = 0;
        }

        std::ofstream outFile(
            destFile,
            std::ios::binary | (resuming ? (std::ios::app | std::ios::out) : (std::ios::trunc | std::ios::out)));
        if (!outFile) {
            if (errorOut) *errorOut = Tr("无法打开暂存文件写入", "Cannot write temporary file");
            return false;
        }

        std::vector<char> buf(256 * 1024);
        uint64_t partDone = existingBytes;
        auto lastTick = std::chrono::steady_clock::now();
        uint64_t lastBytes = partDone;

        if (progress) {
            progress({ priorCompletedBytes + partDone, grandTotalBytes, 0.0, stageText });
        }

        for (;;) {
            if (cancel && cancel()) return false;
            DWORD available = 0;
            if (!WinHttpQueryDataAvailable(request, &available)) {
                if (errorOut) *errorOut = Tr("读取下载流中断（可点击重试继续断点续传）", "Download interrupted. Select Retry to resume.");
                return false;
            }
            if (available == 0) break;
            DWORD toRead = static_cast<DWORD>(std::min<size_t>(available, buf.size()));
            DWORD read = 0;
            if (!WinHttpReadData(request, buf.data(), toRead, &read)) {
                if (errorOut) *errorOut = Tr("下载读取失败（错误码 ", "Could not read download (error ") + std::to_string(GetLastError()) + Tr("）", ")");
                return false;
            }
            if (read == 0) break;
            outFile.write(buf.data(), static_cast<std::streamsize>(read));
            if (!outFile) {
                if (errorOut) *errorOut = Tr("写入磁盘失败（请检查剩余空间是否大于 7 GB）", "Write failed. Check that more than 7 GB is available.");
                return false;
            }
            partDone += read;
            if (progress) {
                const auto now = std::chrono::steady_clock::now();
                const auto dtMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - lastTick).count();
                if (dtMs >= 180 || partDone >= expectedPartSize) {
                    const double bps = dtMs > 0 ? (static_cast<double>(partDone - lastBytes) * 1000.0 / dtMs) : 0.0;
                    progress({ priorCompletedBytes + partDone, grandTotalBytes, bps, stageText });
                    lastTick = now;
                    lastBytes = partDone;
                }
            }
        }
        outFile.flush();
        if (!outFile || partDone != expectedPartSize) {
            if (errorOut) *errorOut = Tr("分片下载不完整，请重试继续断点续传", "Incomplete download. Retry to resume.");
            return false;
        }
        return true;
    }
};

} // namespace mimage::core
