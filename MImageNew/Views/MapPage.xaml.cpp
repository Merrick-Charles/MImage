// [主要功能]: 照片地图足迹展示页面实现
#include "pch.h"
#include "Core/Localization.h"
#include <winrt/Microsoft.UI.Xaml.Automation.h>
#include "MapPage.xaml.h"
#include "PreviewPage.xaml.h"
#include "Core/PhotoManager.h"
#include "Core/PathHelpers.h"
#include "Core/CacheManager.h"
#include "Core/DiagnosticLog.h"
#include "Data/SqliteHelpers.h"
#include "Image/ThumbnailGenerator.h"
#include "Image/MediaFormats.h"
#include "Task/TaskQueue.h"
#include "Data/TimelineReadSession.h"
#include "Data/ImageRepository.h"
#include "Data/PhotoSearch.h"
#include "Data/Database.h"
#include <winrt/Microsoft.UI.Xaml.Hosting.h>
#include <winrt/Windows.ApplicationModel.DataTransfer.h>
#include <winrt/Windows.UI.ViewManagement.h>
#include <shobjidl_core.h>
#include <shellapi.h>
#include <regex>

using namespace winrt::Microsoft::UI::Xaml;
using namespace winrt::Microsoft::UI::Xaml::Controls;
using namespace winrt::Microsoft::Web::WebView2::Core;
using namespace winrt::Windows::UI::Xaml::Interop;
using namespace winrt::Windows::Storage::Streams;

namespace winrt::MImageNew::implementation {
using mimage::i18n::Tr;
namespace {
    constexpr const wchar_t* kMapHost = L"mimage.local";
    constexpr const wchar_t* kThumbnailHost = L"mimage-thumbnails.local";
    constexpr const wchar_t* kTileHost = L"mimage-tiles.local";

    TypeName PageType(const wchar_t* name) {
        return { winrt::hstring(name), TypeKind::Metadata };
    }

    bool IsRelativeInsideFolder(const fs::path& relativePath) {
        return mimage::map::IsSafeRelativePath(relativePath);
    }

    std::string ToMapThumbnailUri(const std::string& filePath, const std::wstring& thumbnailDir) {
        if (!filePath.empty() && !thumbnailDir.empty()) {
            auto hPath = winrt::to_hstring(filePath);
            fs::path sourcePath(std::wstring(hPath.c_str()));
            fs::path thumbnailRoot = mimage::map::NormalizeFolderRoot(thumbnailDir);
            auto relativePath = sourcePath.lexically_normal().lexically_relative(thumbnailRoot);

            if (IsRelativeInsideFolder(relativePath)) {
                auto relative = relativePath.wstring();
                std::replace(relative.begin(), relative.end(), L'\\', L'/');
                auto encoded = mimage::core::PercentEncodeUriPath(relative);
                return "https://mimage-thumbnails.local/" + winrt::to_string(encoded);
            }
        }

        return {};
    }

    std::wstring ToLower(std::wstring value) {
        std::transform(value.begin(), value.end(), value.begin(), [](wchar_t ch) {
            return static_cast<wchar_t>(std::towlower(ch));
        });
        return value;
    }

    bool StartsWith(const std::wstring& value, const std::wstring& prefix) {
        return value.size() >= prefix.size() &&
            std::equal(prefix.begin(), prefix.end(), value.begin());
    }

    bool IsHttpOrHttps(const std::wstring& uri) {
        auto lower = ToLower(uri);
        return StartsWith(lower, L"http://") || StartsWith(lower, L"https://");
    }

    std::wstring HostFromUri(const std::wstring& uri) {
        std::wregex re(LR"(^[a-zA-Z][a-zA-Z0-9+\-.]*://([^/:?#]+))");
        std::wsmatch match;
        if (std::regex_search(uri, match, re) && match.size() > 1) {
            return ToLower(match[1].str());
        }
        return {};
    }

    bool IsAllowedLocalHost(const std::wstring& uri) {
        auto host = HostFromUri(uri);
        return host == kMapHost || host == kThumbnailHost || host == kTileHost;
    }

    std::wstring PathFromUri(const std::wstring& uri) {
        std::wregex re(LR"(^[a-zA-Z][a-zA-Z0-9+\-.]*://[^/]+([^?#]*))");
        std::wsmatch match;
        if (std::regex_search(uri, match, re) && match.size() > 1) {
            return match[1].str();
        }
        return {};
    }

    // MBTiles元数据格式归一化
    std::string NormalizeMbTilesFormat(std::string format) {
        std::transform(format.begin(), format.end(), format.begin(), [](unsigned char ch) {
            return static_cast<char>(std::tolower(ch));
        });

        if (format == "jpg") return "jpeg";
        if (format == "mvt") return "pbf";
        return format.empty() ? "pbf" : format;
    }

    winrt::hstring SafeToHString(std::string_view str) {
        if (str.empty()) return {};
        try {
            return winrt::to_hstring(str);
        } catch (...) {
            int len = MultiByteToWideChar(CP_UTF8, 0, str.data(), static_cast<int>(str.size()), nullptr, 0);
            if (len > 0) {
                std::wstring wstr(len, L'\0');
                MultiByteToWideChar(CP_UTF8, 0, str.data(), static_cast<int>(str.size()), wstr.data(), len);
                return winrt::hstring(wstr);
            }
            len = MultiByteToWideChar(CP_ACP, 0, str.data(), static_cast<int>(str.size()), nullptr, 0);
            if (len > 0) {
                std::wstring wstr(len, L'\0');
                MultiByteToWideChar(CP_ACP, 0, str.data(), static_cast<int>(str.size()), wstr.data(), len);
                return winrt::hstring(wstr);
            }
            return {};
        }
    }

    std::wstring BuildPreviewCachePath(const mimage::models::ImageItem& image) {
        if (image.filePath.empty()) {
            return {};
        }

        std::wstring sourcePath;
        try {
            sourcePath = std::wstring(SafeToHString(image.filePath));
        } catch (...) {
            return {};
        }
        if (sourcePath.empty()) return {};

        auto cacheKey =
            mimage::image::ThumbnailGenerator::BuildCacheKey(
                sourcePath,
                1600);
        cacheKey.variant = mimage::image::MediaVariant::Preview;
        return mimage::image::ThumbnailGenerator::GetCachePath(
            cacheKey,
            mimage::core::CacheManager::Instance().GetPreviewDir());
    }

    std::string GetMbTilesMetadata(sqlite3* db, const char* name) {
        sqlite3_stmt* stmt = nullptr;
        std::string value;
        if (sqlite3_prepare_v2(db, "SELECT value FROM metadata WHERE name = ? LIMIT 1", -1, &stmt, nullptr) == SQLITE_OK) {
            sqlite3_bind_text(stmt, 1, name, -1, SQLITE_TRANSIENT);
            if (sqlite3_step(stmt) == SQLITE_ROW) {
                value = mimage::data::SafeStr(stmt, 0);
            }
        }
        sqlite3_finalize(stmt);
        return value;
    }

    std::vector<double> ParseBounds(const std::string& boundsText) {
        std::vector<double> bounds;
        std::stringstream ss(boundsText);
        std::string token;
        while (std::getline(ss, token, ',')) {
            try {
                bounds.push_back(std::stod(token));
            } catch (...) {
                return {};
            }
        }
        return bounds.size() == 4 ? bounds : std::vector<double>{};
    }

    std::wstring FindFirstTileFile(const fs::path& folder, const wchar_t* preferredName, const wchar_t* extension) {
        auto preferred = folder / preferredName;
        if (fs::exists(preferred)) {
            return preferred.wstring();
        }

        std::error_code ec;
        if (!fs::exists(folder, ec)) {
            return {};
        }

        for (const auto& entry : fs::directory_iterator(folder, ec)) {
            if (entry.is_regular_file() && ToLower(entry.path().extension().wstring()) == extension) {
                return entry.path().wstring();
            }
        }

        return {};
    }

    std::optional<std::tuple<int, int, int>> ParseMbTilesPath(const std::wstring& path) {
        std::wregex re(LR"(^/mbtiles/([0-9]+)/([0-9]+)/([0-9]+)\.[a-z0-9]+$)");
        std::wsmatch match;
        if (!std::regex_match(path, match, re) || match.size() != 4) {
            return std::nullopt;
        }

        try {
            return std::make_tuple(
                std::stoi(match[1].str()),
                std::stoi(match[2].str()),
                std::stoi(match[3].str()));
        } catch (...) {
            return std::nullopt;
        }
    }

    void LogMapError(const std::string& message) {
        OutputDebugStringA(("MapPage error: " + message + "\n").c_str());
    }

    void LogMapError(const winrt::hresult_error& ex) {
        LogMapError(winrt::to_string(ex.message()));
    }

    void LogMapError(const std::exception& ex) {
        LogMapError(ex.what());
    }

    std::string TrimAsciiString(std::string_view value) {
        auto isSpace = [](char ch) {
            return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n' || ch == '\v' || ch == '\f';
        };
        while (!value.empty() && isSpace(value.front())) value.remove_prefix(1);
        while (!value.empty() && isSpace(value.back())) value.remove_suffix(1);
        return std::string(value);
    }

    bool HasNonAsciiByte(std::string_view value) {
        return std::any_of(value.begin(), value.end(), [](unsigned char ch) {
            return (ch & 0x80) != 0;
        });
    }

    std::vector<std::vector<std::string>> BuildCityQueryTokenCandidates(
        std::string_view query,
        std::unordered_map<std::string, std::vector<std::string>> const& extraAliases = {}) {
        std::vector<std::vector<std::string>> tokenGroups;
        for (const auto& term : mimage::data::search::Parse(query)) {
            if (term.value.empty()) {
                continue;
            }
            std::vector<std::string> candidates;
            auto addCandidate = [&candidates](std::string candidate) {
                candidate = mimage::data::search::Lower(std::move(candidate));
                if (!candidate.empty() &&
                    std::find(candidates.begin(), candidates.end(), candidate) == candidates.end()) {
                    candidates.push_back(std::move(candidate));
                }
            };
            for (const auto& expanded : mimage::data::search::ExpandLocationTerms(term.value)) {
                addCandidate(expanded);
            }
            if (auto it = extraAliases.find(term.value); it != extraAliases.end()) {
                for (const auto& alias : it->second) {
                    addCandidate(alias);
                }
            }
            if (!candidates.empty()) {
                tokenGroups.push_back(std::move(candidates));
            }
        }
        return tokenGroups;
    }

    bool MatchesCitySuggestion(
        mimage::data::CitySuggestionItem const& item,
        std::vector<std::vector<std::string>> const& tokenGroups) {
        const std::string lowerLabel = mimage::data::search::Lower(item.label);
        const std::string lowerFilter = mimage::data::search::Lower(item.filterValue);
        for (const auto& candidates : tokenGroups) {
            const bool matchedGroup = std::any_of(candidates.begin(), candidates.end(), [&](const std::string& cand) {
                return lowerLabel.find(cand) != std::string::npos ||
                    lowerFilter.find(cand) != std::string::npos;
            });
            if (!matchedGroup) {
                return false;
            }
        }
        return true;
    }

    void AttachImplicitEntranceAnimation(UIElement const& element, float verticalOffset, int durationMs, bool recoil = false) {
        if (!element) return;
        try {
            if (!winrt::Windows::UI::ViewManagement::UISettings().AnimationsEnabled()) return;
            using winrt::Microsoft::UI::Xaml::Hosting::ElementCompositionPreview;
            ElementCompositionPreview::SetIsTranslationEnabled(element, true);
            auto visual = ElementCompositionPreview::GetElementVisual(element);
            auto compositor = visual.Compositor();
            auto easing = compositor.CreateCubicBezierEasingFunction({ 0.22f, 1.0f }, { 0.36f, 1.0f });

            auto offsetAnim = compositor.CreateVector3KeyFrameAnimation();
            offsetAnim.Target(L"Translation");
            offsetAnim.InsertKeyFrame(0.0f, { 0.0f, verticalOffset, 0.0f });
            if (recoil) offsetAnim.InsertKeyFrame(0.65f, { 0.0f, -2.0f, 0.0f }, easing);
            offsetAnim.InsertKeyFrame(1.0f, { 0.0f, 0.0f, 0.0f }, easing);
            offsetAnim.Duration(std::chrono::milliseconds(durationMs));

            auto fadeAnim = compositor.CreateScalarKeyFrameAnimation();
            fadeAnim.Target(L"Opacity");
            fadeAnim.InsertKeyFrame(0.0f, 0.0f);
            fadeAnim.InsertKeyFrame(1.0f, 1.0f, easing);
            fadeAnim.Duration(std::chrono::milliseconds(durationMs));

            auto group = compositor.CreateAnimationGroup();
            group.Add(offsetAnim);
            group.Add(fadeAnim);
            ElementCompositionPreview::SetImplicitShowAnimation(element, group);
        } catch (...) {
        }
    }
}

void MapPage::ApplyLanguage() {
    using winrt::Microsoft::UI::Xaml::Automation::AutomationProperties;
    Language(Tr(L"zh-CN", L"en-US"));
    ViewAllPhotosButton().Content(winrt::box_value(Tr(L"查看全部照片", L"View All Photos")));
    AutomationProperties::SetName(ClosePhotoPanelButton(), Tr(L"关闭照片面板", L"Close photo panel"));
    ToolTipService::SetToolTip(ClosePhotoPanelButton(), winrt::box_value(Tr(L"关闭", L"Close")));
    PhotoPanelEmpty().Text(Tr(L"当前地图区域暂无照片", L"No photos in this area"));
    CityFilterBox().PlaceholderText(Tr(L"搜索城市或省区", L"Search cities or regions"));
    AutomationProperties::SetName(CityFilterBox(), Tr(L"按城市筛选地图照片", L"Filter map photos by city"));
    ViewFilteredPhotosButton().Content(winrt::box_value(Tr(L"查看城市照片", L"View City Photos")));
    ClearCityFilterButton().Content(winrt::box_value(Tr(L"清除", L"Clear")));
    MapStatusText().Text(Tr(L"正在加载地图…", L"Loading map…"));
    HdOfflineMapAvailableLabel().Text(Tr(L"可下载高清离线地图瓦片", L"HD offline map available"));
    AutomationProperties::SetName(DismissMapDownloadTipButton(), Tr(L"暂时隐藏提示", L"Dismiss map download tip"));
    ToolTipService::SetToolTip(DismissMapDownloadTipButton(), winrt::box_value(Tr(L"暂时隐藏", L"Dismiss")));
    AutomationProperties::SetName(CopyFullDownloadLinkButton(), Tr(L"复制完整下载链接", L"Copy full download link"));
    ToolTipService::SetToolTip(CopyFullDownloadLinkButton(), winrt::box_value(Tr(L"复制链接", L"Copy link")));
    DownloadTilesButton().Content(winrt::box_value(Tr(L"一键下载高清瓦片", L"Download HD Tiles")));
    CancelTileDownloadButton().Content(winrt::box_value(Tr(L"暂停/取消", L"Pause/Cancel")));
    ImportTilesButton().Content(winrt::box_value(Tr(L"本地导入", L"Import Tiles")));
    AutomationProperties::SetName(BackToMapButton(), Tr(L"返回地图", L"Back to map"));
    ToolTipService::SetToolTip(BackToMapButton(), winrt::box_value(Tr(L"返回", L"Back")));
}

// 构造函数：初始化组件并为照片面板的视图绑定数据源，启动地图的异步初始化过程
MapPage::MapPage() {
    InitializeComponent();
    ApplyLanguage();
    AttachImplicitEntranceAnimation(PhotoPanel(), 16.0f, 200, false);
    AttachImplicitEntranceAnimation(FullscreenPhotoOverlay(), 20.0f, 220);
    ActualThemeChanged([weakThis = get_weak()](FrameworkElement const&, IInspectable const&) {
        if (auto self = weakThis.get()) {
            self->SyncWebMapTheme();
        }
    });

    m_panelImageSources = winrt::single_threaded_observable_vector<winrt::hstring>();
    PhotoPanelGrid().ItemsSource(m_panelImageSources);
    m_citySuggestionSources = winrt::single_threaded_observable_vector<winrt::hstring>();
    if (auto box = CityFilterBox()) {
        box.ItemsSource(m_citySuggestionSources);
    }
    auto requestPanelThumbnail = [this](ListViewBase const&, ContainerContentChangingEventArgs const& args) {
        try {
            if (!m_pageActive || !m_panelRequest || m_panelRequest->IsCancelled() || args.InRecycleQueue()) return;
            const auto index = args.ItemIndex();
            if (index < 0 || static_cast<size_t>(index) >= m_panelImages.size()) return;
            auto request = m_panelRequest;
            auto& manager = mimage::core::PhotoManager::Instance();
            manager.RequestThumbnail(m_panelImages[index].id,
                mimage::task::TaskPriority::High, m_thumbnailViewportGeneration,
                [request] { return request->IsCancelled(); });
        } catch (...) {}
    };
    PhotoPanelGrid().ContainerContentChanging(requestPanelThumbnail);
    FullscreenPhotoGrid().ContainerContentChanging(requestPanelThumbnail);

    SubscribeThumbnailNotifications();
    SubscribeLibraryNotifications();
    Loaded([this](IInspectable const&, RoutedEventArgs const&) {
        m_pageActive = true;
        if (m_tileRequest->IsCancelled()) m_tileRequest = std::make_shared<mimage::core::TimelineRequestContext>();
        SubscribeThumbnailNotifications();
        SubscribeLibraryNotifications();
        RefreshCitySuggestionsAsync();
        if (MapWebView() && MapWebView().CoreWebView2()) MapWebView().ExecuteScriptAsync(L"setMapActive(true);");
        RequestLocationRefresh(true);
    });
    Unloaded([this](IInspectable const&, RoutedEventArgs const&) {
        m_pageActive = false;
        CancelMapRequests();
        if (MapWebView() && MapWebView().CoreWebView2()) MapWebView().ExecuteScriptAsync(L"setMapActive(false);");
        UnsubscribeThumbnailNotifications();
        UnsubscribeLibraryNotifications();
    });

    InitializeMapAsync();
}

MapPage::~MapPage() {
    m_pageActive = false;
    if (m_tileTransferCancelled) {
        m_tileTransferCancelled->store(true, std::memory_order_release);
    }
    RevokeWebViewEvents();
    CancelMapRequests();
    UnsubscribeThumbnailNotifications();
    UnsubscribeLibraryNotifications();
    if (m_knownThumbnails) {
        m_knownThumbnails->Clear();
    }
}

void MapPage::SubscribeThumbnailNotifications() {
    if (m_thumbnailSubscriptionToken != 0) {
        return;
    }

    auto dispatcher = DispatcherQueue();
    if (!dispatcher) {
        dispatcher = winrt::Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread();
    }
    if (!dispatcher) {
        return;
    }

    auto& photoManager = mimage::core::PhotoManager::Instance();
    m_thumbnailSubscriptionToken = photoManager.AddThumbnailGeneratedCallback(
        [weakThis = get_weak(), dispatcher](int64_t imageId, const std::string& thumbnailPath) {
            dispatcher.TryEnqueue(
                [weakThis, imageId, thumbnailPath]() {
                    try {
                        auto strong = weakThis.get();
                        if (!strong || !strong->m_pageActive) {
                            return;
                        }
                        strong->OnThumbnailGenerated(imageId, thumbnailPath);
                    } catch (winrt::hresult_error const& ex) {
                        mimage::core::DiagnosticLog::Write("MAP", "ThumbnailGenerated UI error: " + winrt::to_string(ex.message()));
                    } catch (std::exception const& ex) {
                        mimage::core::DiagnosticLog::Write("MAP", "ThumbnailGenerated UI error: " + std::string(ex.what()));
                    } catch (...) {
                        mimage::core::DiagnosticLog::Write("MAP", "ThumbnailGenerated UI unknown error");
                    }
                });
        });
}

void MapPage::UnsubscribeThumbnailNotifications() {
    if (m_thumbnailSubscriptionToken == 0) {
        return;
    }

    mimage::core::PhotoManager::Instance().RemoveThumbnailGeneratedCallback(
        m_thumbnailSubscriptionToken);
    m_thumbnailSubscriptionToken = 0;
}

void MapPage::SubscribeLibraryNotifications() {
    if (m_libraryChangedToken != 0) {
        return;
    }

    auto dispatcher = DispatcherQueue();
    if (!dispatcher) {
        dispatcher = winrt::Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread();
    }
    if (!dispatcher) {
        return;
    }

    auto& photoManager = mimage::core::PhotoManager::Instance();
    m_libraryChangedToken = photoManager.AddLibraryChangedCallback(
        [weakThis = get_weak(), dispatcher]() {
            dispatcher.TryEnqueue([weakThis]() {
                try {
                    auto strong = weakThis.get();
                    if (!strong || !strong->m_pageActive) {
                        return;
                    }
                    strong->RefreshCitySuggestionsAsync();
                    if (strong->m_locationsInjected) {
                        strong->RequestLocationRefresh(true, false);
                    }
                } catch (winrt::hresult_error const& ex) {
                    mimage::core::DiagnosticLog::Write("MAP", "LibraryChanged UI error: " + winrt::to_string(ex.message()));
                } catch (std::exception const& ex) {
                    mimage::core::DiagnosticLog::Write("MAP", "LibraryChanged UI error: " + std::string(ex.what()));
                } catch (...) {
                    mimage::core::DiagnosticLog::Write("MAP", "LibraryChanged UI unknown error");
                }
            });
        });
}

void MapPage::UnsubscribeLibraryNotifications() {
    if (m_libraryChangedToken == 0) {
        return;
    }

    mimage::core::PhotoManager::Instance().RemoveLibraryChangedCallback(
        m_libraryChangedToken);
    m_libraryChangedToken = 0;
}

// 异步初始化地图组件，配置 WebView2 环境并加载本地地图页面和瓦片资源
winrt::fire_and_forget MapPage::InitializeMapAsync() {
    auto lifetime = get_strong();

    try {
        co_await MapWebView().EnsureCoreWebView2Async();

        auto mapFolder = ResolveMapFolderPath();
        auto mapPath = fs::path(mapFolder) / L"map.html";
        auto tileFolder = ResolveTileFolderPath();
        std::wstring pmTilesPath;
        std::optional<MbTilesInfo> mbTiles;
        mimage::core::TileReleaseConfig releaseConfig;
        bool mapExists = false;
        std::string readError;
        winrt::apartment_context ui;
        co_await winrt::resume_background();
        try {
            mapExists = fs::exists(mapPath);
            releaseConfig = mimage::core::MapTileDownloader::LoadReleaseConfig(fs::path(mapFolder));
            DiscoverTileSources(mapFolder, pmTilesPath, mbTiles);
        } catch (const std::exception& error) { readError = error.what(); }
          catch (const winrt::hresult_error& error) { readError = winrt::to_string(error.message()); }
        co_await ui;
        if (!readError.empty()) {
            MapStatusText().Text(Tr(L"无法读取地图资源：", L"Could not read map resources: ") + winrt::to_hstring(readError));
            co_return;
        }
        if (!mapExists) {
            MapStatusText().Text(Tr(L"无法找到地图页面文件：", L"Map page not found: ") + winrt::hstring(mapPath.wstring()));
            co_return;
        }

        m_tileFolder = std::move(tileFolder);
        m_pmTilesPath = std::move(pmTilesPath);
        m_mbTiles = std::move(mbTiles);
        m_tileReleaseConfig = std::move(releaseConfig);
        UpdateTileDownloadBanner();

        auto coreWebView = MapWebView().CoreWebView2();
        coreWebView.SetVirtualHostNameToFolderMapping(
            L"mimage.local",
            mapFolder,
            CoreWebView2HostResourceAccessKind::Allow);

        m_thumbnailFolder = mimage::core::CacheManager::Instance().GetThumbnailDir();
        if (!m_thumbnailFolder.empty()) {
            coreWebView.SetVirtualHostNameToFolderMapping(
                L"mimage-thumbnails.local",
                m_thumbnailFolder,
                CoreWebView2HostResourceAccessKind::Allow);
        }

        ConfigureWebResourcePrivacy(coreWebView, mapFolder);
        coreWebView.Navigate(Tr(L"https://mimage.local/map.html", L"https://mimage.local/map.html?lang=en"));
    } catch (winrt::hresult_error const& ex) {
        MapStatusText().Text(Tr(L"无法初始化地图组件 WebView2：", L"Could not initialize WebView2: ") + ex.message());
        OutputDebugStringA(("MapPage WebView2 init failed: " + winrt::to_string(ex.message()) + "\n").c_str());
    }
}

std::wstring MapPage::ResolveMapFolderPath() const {
    std::vector<wchar_t> buffer(MAX_PATH);
    DWORD length = 0;

    while (true) {
        length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (length == 0) {
            return L"Map";
        }

        if (length < buffer.size() - 1) {
            break;
        }

        buffer.resize(buffer.size() * 2);
    }

    fs::path exePath(std::wstring(buffer.data(), length));
    return (exePath.parent_path() / L"Map").wstring();
}

std::wstring MapPage::ResolveTileFolderPath() const {
    return (fs::path(ResolveMapFolderPath()) / L"Tiles").wstring();
}

void MapPage::DiscoverTileSources(
    const std::wstring& mapFolder,
    std::wstring& pmTilesOut,
    std::optional<MbTilesInfo>& mbTilesOut) const {
    pmTilesOut.clear();
    mbTilesOut.reset();

    // Priority 1: persistent user tile folder (%LOCALAPPDATA%\MImage\Map\Tiles),
    // which survives application upgrades and uninstalls.
    // Priority 2: bundled application Map\Tiles (built-in 4.7MB base MBTiles or dev PMTiles).
    std::vector<fs::path> candidates;
    auto userDir = mimage::core::MapTileDownloader::UserTileDirectory();
    if (!userDir.empty()) candidates.push_back(std::move(userDir));
    candidates.push_back(fs::path(mapFolder) / L"Tiles");

    for (const auto& dir : candidates) {
        if (pmTilesOut.empty()) {
            pmTilesOut = FindFirstTileFile(dir, L"default.pmtiles", L".pmtiles");
        }
        if (!mbTilesOut.has_value()) {
            auto mbPath = FindFirstTileFile(dir, L"default.mbtiles", L".mbtiles");
            if (!mbPath.empty()) {
                mbTilesOut = LoadMbTilesInfo(mbPath);
            }
        }
    }
}

void MapPage::UpdateTileDownloadBanner() {
    if (!TileDownloadBanner()) return;
    const bool hasHdTiles = !m_pmTilesPath.empty();
    if (hasHdTiles || m_tileBannerDismissed) {
        TileDownloadBanner().Visibility(Visibility::Collapsed);
        return;
    }
    if (TileBannerDescriptionText()) {
        auto sizeText = m_tileReleaseConfig.displaySizeText;
        if (mimage::i18n::IsEnglish() && sizeText.starts_with("约 ")) {
            sizeText.replace(0, sizeof("约 ") - 1, "about ");
        }
        std::string desc = m_mbTiles.has_value()
            ? (Tr("当前使用内置基础离线底图。下载高清离线瓦片包（", "Using the built-in base map. Download the HD offline map (") + sizeText +
               Tr("）可查看详细街道与地形，更新主程序无需重复下载：", ") for streets and terrain. The map is kept across app updates."))
            : (Tr("未检测到高清离线底图。下载高清离线瓦片包（", "No HD map found. Download the HD offline map (") + sizeText +
               Tr("）可查看离线街道与地形，更新主程序无需重复下载：", ") for offline streets and terrain. The map is kept across app updates."));
        TileBannerDescriptionText().Text(winrt::to_hstring(desc));
    }
    if (TileDownloadLinkText()) {
        TileDownloadLinkText().Text(winrt::to_hstring(m_tileReleaseConfig.releasePageUrl));
    }
    TileDownloadBanner().Visibility(Visibility::Visible);
}

winrt::fire_and_forget MapPage::ReloadMapTilesAsync() {
    auto lifetime = get_strong();
    auto mapFolder = ResolveMapFolderPath();
    std::wstring pmTilesPath;
    std::optional<MbTilesInfo> mbTiles;
    winrt::apartment_context ui;
    co_await winrt::resume_background();
    DiscoverTileSources(mapFolder, pmTilesPath, mbTiles);
    co_await ui;

    m_pmTilesPath = std::move(pmTilesPath);
    m_mbTiles = std::move(mbTiles);
    m_resourceCache = std::make_shared<mimage::map::ResourceCache>();
    UpdateTileDownloadBanner();
    if (m_mapNavigated) {
        InjectMapConfig();
        RequestLocationRefresh(true, false);
    }
}

void MapPage::OnDismissTileBannerClick(IInspectable const&, RoutedEventArgs const&) {
    m_tileBannerDismissed = true;
    if (TileDownloadBanner()) {
        TileDownloadBanner().Visibility(Visibility::Collapsed);
    }
}

void MapPage::OnOpenTileReleasePageClick(IInspectable const&, RoutedEventArgs const&) {
    if (m_tileReleaseConfig.releasePageUrl.empty()) return;
    auto urlW = winrt::to_hstring(m_tileReleaseConfig.releasePageUrl);
    ShellExecuteW(nullptr, L"open", urlW.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void MapPage::OnCopyTileLinkClick(IInspectable const&, RoutedEventArgs const&) {
    if (m_tileReleaseConfig.releasePageUrl.empty()) return;
    try {
        winrt::Windows::ApplicationModel::DataTransfer::DataPackage pkg;
        pkg.SetText(winrt::to_hstring(m_tileReleaseConfig.releasePageUrl));
        winrt::Windows::ApplicationModel::DataTransfer::Clipboard::SetContent(pkg);
        if (TileTransferProgressPanel() && TileTransferStatusText() && !m_tileTransferActive) {
            TileTransferProgressPanel().Visibility(Visibility::Visible);
            TileTransferProgressBar().Visibility(Visibility::Collapsed);
            TileTransferStatusText().Text(Tr(L"已复制完整下载链接到剪贴板，可直接用浏览器或下载工具打开", L"Download link copied. Open it in a browser or download manager."));
        }
    } catch (...) {}
}

void MapPage::OnCancelTileDownloadClick(IInspectable const&, RoutedEventArgs const&) {
    if (m_tileTransferCancelled) {
        m_tileTransferCancelled->store(true, std::memory_order_release);
    }
}

void MapPage::OnDownloadTilesClick(IInspectable const&, RoutedEventArgs const&) {
    if (m_tileTransferActive) return;
    auto destDir = mimage::core::MapTileDownloader::UserTileDirectory();
    if (destDir.empty()) return;

    m_tileTransferActive = true;
    m_tileTransferCancelled = std::make_shared<std::atomic<bool>>(false);
    auto cancelFlag = m_tileTransferCancelled;
    auto manifestUrl = m_tileReleaseConfig.manifestUrl;
    auto dispatcher = DispatcherQueue();
    auto weakThis = get_weak();

    DownloadTilesButton().IsEnabled(false);
    ImportTilesButton().IsEnabled(false);
    CancelTileDownloadButton().Visibility(Visibility::Visible);
    TileTransferProgressPanel().Visibility(Visibility::Visible);
    TileTransferProgressBar().Visibility(Visibility::Visible);
    TileTransferProgressBar().IsIndeterminate(true);
    TileTransferStatusText().Text(Tr(L"正在连接 GitHub Releases 获取瓦片清单…", L"Getting the tile manifest from GitHub Releases…"));

    std::thread([weakThis, dispatcher, manifestUrl = std::move(manifestUrl), destDir = std::move(destDir), cancelFlag]() {
        auto progressCb = [weakThis, dispatcher](const mimage::core::TileTransferProgress& p) {
            dispatcher.TryEnqueue([weakThis, p]() {
                auto self = weakThis.get();
                if (!self) return;
                if (p.bytesTotal > 0) {
                    const double pct = std::clamp(100.0 * static_cast<double>(p.bytesDone) / static_cast<double>(p.bytesTotal), 0.0, 100.0);
                    self->TileTransferProgressBar().IsIndeterminate(false);
                    self->TileTransferProgressBar().Value(pct);
                    const double doneGb = static_cast<double>(p.bytesDone) / (1024.0 * 1024.0 * 1024.0);
                    const double totalGb = static_cast<double>(p.bytesTotal) / (1024.0 * 1024.0 * 1024.0);
                    const double mbps = p.bytesPerSecond / (1024.0 * 1024.0);
                    std::wstring text = p.stageText + L" " +
                        winrt::to_hstring(std::format("{:.2f} / {:.2f} GB ({:.0f}%)", doneGb, totalGb, pct)).c_str();
                    if (mbps > 0.05) {
                        text += winrt::to_hstring(std::format(" · {:.1f} MB/s", mbps)).c_str();
                    }
                    self->TileTransferStatusText().Text(text);
                } else {
                    self->TileTransferProgressBar().IsIndeterminate(true);
                    self->TileTransferStatusText().Text(p.stageText);
                }
            });
        };
        auto cancelCb = [cancelFlag]() { return cancelFlag->load(std::memory_order_acquire); };
        auto result = mimage::core::MapTileDownloader::DownloadFromManifest(manifestUrl, destDir, progressCb, cancelCb);

        dispatcher.TryEnqueue([weakThis, result = std::move(result)]() {
            auto self = weakThis.get();
            if (!self) return;
            self->m_tileTransferActive = false;
            self->DownloadTilesButton().IsEnabled(true);
            self->ImportTilesButton().IsEnabled(true);
            self->CancelTileDownloadButton().Visibility(Visibility::Collapsed);
            self->TileTransferProgressBar().IsIndeterminate(false);
            if (result.success) {
                self->TileTransferProgressBar().Value(100.0);
                self->TileTransferStatusText().Text(Tr(L"高清离线地图已就绪，正在刷新底图…", L"HD map ready. Refreshing the map…"));
                self->ReloadMapTilesAsync();
            } else {
                self->DownloadTilesButton().Content(winrt::box_value(Tr(L"继续/重试下载", L"Resume/Retry")));
                self->TileTransferStatusText().Text(winrt::to_hstring(result.error));
            }
        });
    }).detach();
}

void MapPage::OnImportTilesClick(IInspectable const&, RoutedEventArgs const&) {
    if (m_tileTransferActive) return;
    IFileOpenDialog* rawDialog = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&rawDialog)))) {
        return;
    }
    winrt::com_ptr<IFileOpenDialog> dialog;
    dialog.attach(rawDialog);
    dialog->SetOptions(FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | FOS_ALLOWMULTISELECT);
    dialog->SetTitle(Tr(L"选择高清离线地图文件（.pmtiles 或全部分片 .part1/.part2）", L"Select the HD map (.pmtiles or all .part1/.part2 files)"));
    COMDLG_FILTERSPEC filters[] = {
        { Tr(L"离线地图瓦片 (*.pmtiles;*.mbtiles;*.part*)", L"Offline tiles (*.pmtiles;*.mbtiles;*.part*)"), L"*.pmtiles;*.mbtiles;*.part*" },
        { Tr(L"所有文件 (*.*)", L"All files (*.*)"), L"*.*" }
    };
    dialog->SetFileTypes(static_cast<UINT>(std::size(filters)), filters);
    if (FAILED(dialog->Show(GetForegroundWindow()))) {
        return;
    }

    winrt::com_ptr<IShellItemArray> items;
    if (FAILED(dialog->GetResults(items.put())) || !items) return;
    DWORD count = 0;
    if (FAILED(items->GetCount(&count)) || count == 0) return;

    std::vector<fs::path> selected;
    selected.reserve(count);
    for (DWORD i = 0; i < count; ++i) {
        winrt::com_ptr<IShellItem> item;
        if (SUCCEEDED(items->GetItemAt(i, item.put())) && item) {
            PWSTR rawPath = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &rawPath)) && rawPath) {
                selected.emplace_back(rawPath);
                CoTaskMemFree(rawPath);
            }
        }
    }
    if (selected.empty()) return;

    auto destDir = mimage::core::MapTileDownloader::UserTileDirectory();
    if (destDir.empty()) return;

    m_tileTransferActive = true;
    m_tileTransferCancelled = std::make_shared<std::atomic<bool>>(false);
    auto cancelFlag = m_tileTransferCancelled;
    auto dispatcher = DispatcherQueue();
    auto weakThis = get_weak();

    DownloadTilesButton().IsEnabled(false);
    ImportTilesButton().IsEnabled(false);
    CancelTileDownloadButton().Visibility(Visibility::Visible);
    TileTransferProgressPanel().Visibility(Visibility::Visible);
    TileTransferProgressBar().Visibility(Visibility::Visible);
    TileTransferProgressBar().IsIndeterminate(true);
    TileTransferStatusText().Text(Tr(L"正在导入并校验离线地图瓦片…", L"Importing and verifying offline tiles…"));

    std::thread([weakThis, dispatcher, selected = std::move(selected), destDir = std::move(destDir), cancelFlag]() mutable {
        auto progressCb = [weakThis, dispatcher](const mimage::core::TileTransferProgress& p) {
            dispatcher.TryEnqueue([weakThis, p]() {
                auto self = weakThis.get();
                if (!self) return;
                if (p.bytesTotal > 0) {
                    const double pct = std::clamp(100.0 * static_cast<double>(p.bytesDone) / static_cast<double>(p.bytesTotal), 0.0, 100.0);
                    self->TileTransferProgressBar().IsIndeterminate(false);
                    self->TileTransferProgressBar().Value(pct);
                    self->TileTransferStatusText().Text(p.stageText + L" " +
                        winrt::to_hstring(std::format("({:.0f}%)", pct)).c_str());
                }
            });
        };
        auto cancelCb = [cancelFlag]() { return cancelFlag->load(std::memory_order_acquire); };
        auto result = mimage::core::MapTileDownloader::ImportLocalTileFiles(std::move(selected), destDir, progressCb, cancelCb);

        dispatcher.TryEnqueue([weakThis, result = std::move(result)]() {
            auto self = weakThis.get();
            if (!self) return;
            self->m_tileTransferActive = false;
            self->DownloadTilesButton().IsEnabled(true);
            self->ImportTilesButton().IsEnabled(true);
            self->CancelTileDownloadButton().Visibility(Visibility::Collapsed);
            self->TileTransferProgressBar().IsIndeterminate(false);
            if (result.success) {
                self->TileTransferProgressBar().Value(100.0);
                self->TileTransferStatusText().Text(Tr(L"导入完成，正在切换高清离线底图…", L"Import complete. Switching to the HD map…"));
                self->ReloadMapTilesAsync();
            } else {
                self->TileTransferStatusText().Text(winrt::to_hstring(result.error));
            }
        });
    }).detach();
}

void MapPage::RevokeWebViewEvents() {
    if (!m_coreWebView) {
        m_navigationStartingToken = {};
        m_webResourceRequestedToken = {};
        return;
    }
    if (m_navigationStartingToken.value != 0) {
        try {
            m_coreWebView.NavigationStarting(m_navigationStartingToken);
        } catch (...) {}
        m_navigationStartingToken = {};
    }
    if (m_webResourceRequestedToken.value != 0) {
        try {
            m_coreWebView.WebResourceRequested(m_webResourceRequestedToken);
        } catch (...) {}
        m_webResourceRequestedToken = {};
    }
    m_coreWebView = nullptr;
}

void MapPage::ConfigureWebResourcePrivacy(const CoreWebView2& coreWebView, const std::wstring&) {
    RevokeWebViewEvents();
    m_coreWebView = coreWebView;

    auto settings = coreWebView.Settings();
    settings.AreHostObjectsAllowed(false);
    settings.IsPasswordAutosaveEnabled(false);
    settings.IsGeneralAutofillEnabled(false);
    settings.AreDevToolsEnabled(false);
    settings.AreDefaultContextMenusEnabled(false);
    settings.IsStatusBarEnabled(false);

    m_navigationStartingToken = coreWebView.NavigationStarting([](CoreWebView2 const&, CoreWebView2NavigationStartingEventArgs const& args) {
        const auto lower = ToLower(std::wstring(args.Uri().c_str()));
        if (!StartsWith(lower, L"https://mimage.local/") && lower != L"https://mimage.local") {
            args.Cancel(true);
        }
    });

    coreWebView.AddWebResourceRequestedFilter(L"*", CoreWebView2WebResourceContext::All);
    m_webResourceRequestedToken = coreWebView.WebResourceRequested(
        [weakThis = get_weak()](CoreWebView2 const& sender, CoreWebView2WebResourceRequestedEventArgs const& args) {
            if (auto self = weakThis.get()) {
                self->OnWebResourceRequested(sender, args);
            }
        });
}

// 处理 WebView2 资源请求事件，支持本地请求转发及瓦片资源拦截
void MapPage::OnWebResourceRequested(
    CoreWebView2 const& sender,
    CoreWebView2WebResourceRequestedEventArgs const& args) {
    std::shared_ptr<ResourceRequest> accepted;
    try {
        const auto uri = std::wstring(args.Request().Uri().c_str());
        const auto host = HostFromUri(uri);
        std::wstring path;
        bool uriUnescaped = true;
        try {
            path = std::wstring(winrt::Windows::Foundation::Uri::UnescapeComponent(PathFromUri(uri)));
        } catch (winrt::hresult_error const&) {
            uriUnescaped = false;
        }
        auto work = std::make_shared<ResourceRequest>();
        bool localResource = false;
        if (uriUnescaped && host == kTileHost && StartsWith(path, L"/pmtiles/") && !m_pmTilesPath.empty()) {
            work->work.kind = mimage::map::ResourceKind::PmTiles;
            work->work.path = m_pmTilesPath;
            auto headers = args.Request().Headers();
            if (headers.Contains(L"Range")) work->work.range = winrt::to_string(headers.GetHeader(L"Range"));
            localResource = true;
        } else if (uriUnescaped && host == kTileHost && m_mbTiles) {
            if (auto zxy = ParseMbTilesPath(path)) {
                work->work.kind = mimage::map::ResourceKind::MbTiles;
                work->work.path = m_mbTiles->path;
                work->work.format = m_mbTiles->format;
                std::tie(work->work.zoom, work->work.x, work->work.y) = *zxy;
                localResource = true;
            }
        } else if (uriUnescaped && host == kThumbnailHost && !m_thumbnailFolder.empty()) {
            std::string format;
            if (auto safePath = mimage::map::ResolveSafeThumbnailPath(m_thumbnailFolder, path, &format)) {
                work->work.kind = mimage::map::ResourceKind::Thumbnail;
                work->work.path = std::move(*safePath);
                work->work.format = std::move(format);
                localResource = true;
            }
        }
        if (!localResource) {
            if (host == kTileHost || host == kThumbnailHost || (IsHttpOrHttps(uri) && !IsAllowedLocalHost(uri))) {
                auto env = sender.Environment();
                if (env && args) {
                    args.Response(env.CreateWebResourceResponse(nullptr, 403, L"Forbidden",
                        L"Access-Control-Allow-Origin: https://mimage.local"));
                }
            }
            return;
        }
        work->args = args;
        work->deferral = args.GetDeferral();
        accepted = work;
        work->request = m_tileRequest;
        if (!m_pageActive || work->request->IsCancelled()) {
            CompleteResourceRequest(work, mimage::map::ResourceError(499, L"Cancelled"));
            return;
        }
        // The UI only owns the queue and COM event args. No waits, filesystem
        // probes, SQLite operations, or response-byte copying occur here.
        if (m_resourceQueue.size() >= 64) {
            auto stale = m_resourceQueue.front();
            m_resourceQueue.pop_front();
            CompleteResourceRequest(stale, mimage::map::ResourceError(499, L"Superseded"));
        }
        m_resourceQueue.push_back(std::move(work));
        StartResourceRequests();
    } catch (const winrt::hresult_error& error) {
        LogMapError(error);
        if (accepted) CompleteResourceRequest(accepted,mimage::map::ResourceError(500,L"Request Failed"));
    } catch (const std::exception& error) {
        LogMapError(error);
        if (accepted) CompleteResourceRequest(accepted,mimage::map::ResourceError(500,L"Request Failed"));
    }
}

void MapPage::StartResourceRequests() {
    while (m_pageActive && m_activeResourceReads < 4 && !m_resourceQueue.empty()) {
        auto work = m_resourceQueue.front();
        m_resourceQueue.pop_front();
        if (work->request->IsCancelled()) {
            CompleteResourceRequest(work, mimage::map::ResourceError(499, L"Cancelled"));
            continue;
        }
        ++m_activeResourceReads;
        ServeResourceAsync(std::move(work));
    }
}

void MapPage::CompleteResourceRequest(std::shared_ptr<ResourceRequest> const& work,
    mimage::map::ResourceBytes const& response, InMemoryRandomAccessStream const& stream) {
    if (!work || work->completed) return;
    work->completed = true;
    try {
        auto webView = MapWebView();
        if (webView) {
            auto core = webView.CoreWebView2();
            if (core) {
                auto env = core.Environment();
                if (env && work->args) {
                    work->args.Response(env.CreateWebResourceResponse(
                        stream, response.status, winrt::hstring(response.reason), winrt::hstring(response.headers)));
                }
            }
        }
    } catch (winrt::hresult_error const& error) { LogMapError(error); }
    // Exactly one attempt even if the web request was already aborted/closed.
    try {
        if (work->deferral) {
            work->deferral.Complete();
        }
    }
    catch (winrt::hresult_error const& error) { LogMapError(error); }
}

winrt::fire_and_forget MapPage::ServeResourceAsync(std::shared_ptr<ResourceRequest> work) {
    auto lifetime = get_strong();
    winrt::apartment_context ui;
    auto cache = m_resourceCache;
    co_await winrt::resume_background();
    mimage::map::ResourceBytes response;
    InMemoryRandomAccessStream stream{nullptr};
    try {
        response = mimage::map::ReadResource(work->work,
            [request = work->request] { return request->IsCancelled(); }, *cache);
        if (!response.bytes.empty() && !work->request->IsCancelled()) {
            stream = InMemoryRandomAccessStream();
            DataWriter writer(stream);
            writer.WriteBytes(response.bytes);
            co_await writer.StoreAsync();
            writer.DetachStream();
            stream.Seek(0);
        }
    } catch (const winrt::hresult_error& error) {
        LogMapError(error);
        response = mimage::map::ResourceError(500, L"Resource Read Failed");
    } catch (const std::exception& error) {
        LogMapError(error);
        response = mimage::map::ResourceError(500, L"Resource Read Failed");
    }
    co_await ui;
    if (!m_pageActive || work->request->IsCancelled()) {
        response = mimage::map::ResourceError(499, L"Cancelled");
        stream = nullptr;
    }
    CompleteResourceRequest(work, response, stream);
    --m_activeResourceReads;
    StartResourceRequests();
}

void MapPage::CancelMapRequests() {
    if (m_locationRequest) m_locationRequest->Cancel();
    if (m_panelRequest) m_panelRequest->Cancel();
    if (m_tileRequest) m_tileRequest->Cancel();
    if (m_suggestionRequest) m_suggestionRequest->Cancel();
    if (m_aliasRequest) m_aliasRequest->Cancel();
    m_locationLoadInProgress = false;
    while (!m_resourceQueue.empty()) {
        auto request = m_resourceQueue.front();
        m_resourceQueue.pop_front();
        CompleteResourceRequest(request, mimage::map::ResourceError(499, L"Cancelled"));
    }
}

// WebView2 页面导航完成后的回调，开始注入地图配置及照片经纬度数据
void MapPage::OnMapNavigationCompleted(
    WebView2 const&,
    winrt::Microsoft::Web::WebView2::Core::CoreWebView2NavigationCompletedEventArgs const& args) {
    if (!args.IsSuccess()) {
        m_mapNavigated = false;
        MapStatusText().Text(Tr(L"地图页面加载失败", L"Could not load the map"));
        MapStatusOverlay().Visibility(Visibility::Visible);
        OutputDebugStringA("MapPage navigation failed\n");
        return;
    }

    m_mapNavigated = true;
    if (m_cityFilter.empty()) {
        MapStatusOverlay().Visibility(Visibility::Collapsed);
    }
    InjectMapConfig();
    SyncWebMapTheme();
    RefreshCitySuggestionsAsync();
    RequestLocationRefresh(true, !m_cityFilter.empty());
}

// 将地图引擎相关配置序列化成 JSON 字符串，并通过执行 JavaScript 传递给前端地图页面
void MapPage::InjectMapConfig() {
    try {
        auto config = BuildMapConfigJson();
        bool isDark = ActualTheme() != ElementTheme::Light;
        if (ActualTheme() == ElementTheme::Default) {
            isDark = Application::Current().RequestedTheme() == ApplicationTheme::Dark;
        }
        config["theme"] = isDark ? "dark" : "light";
        std::string script = "setMapConfig(" + config.dump(-1, ' ', false, json::error_handler_t::replace) + ");";
        MapWebView().ExecuteScriptAsync(winrt::to_hstring(script));
    } catch (winrt::hresult_error const& ex) {
        OutputDebugStringA(("MapPage map config ExecuteScriptAsync failed: " + winrt::to_string(ex.message()) + "\n").c_str());
    } catch (std::exception const& ex) {
        LogMapError(ex);
    }
}

// 组装并返回地图配置对象，根据可用的离线瓦片（PMTiles 或 MBTiles）设置瓦片源
json MapPage::BuildMapConfigJson() const {
    json config;
    config["privacy"] = true;
    config["allowedHosts"] = { "mimage.local", "mimage-thumbnails.local", "mimage-tiles.local" };

    if (!m_pmTilesPath.empty()) {
        config["engine"] = "maplibre-gl-js";
        config["container"] = "webview2";
        config["source"] = "pmtiles";
        config["pmtilesUrl"] = "https://mimage-tiles.local/pmtiles/archive.pmtiles";
        return config;
    }

    if (m_mbTiles.has_value()) {
        const auto& info = *m_mbTiles;
        std::string extension = info.format == "jpeg" ? "jpg" : info.format;
        if (extension.empty() || extension == "mvt") {
            extension = "pbf";
        }

        config["engine"] = "maplibre-gl-js";
        config["container"] = "webview2";
        config["source"] = "mbtiles";
        config["sourceType"] = info.sourceType;
        config["format"] = info.format;
        config["minzoom"] = info.minZoom;
        config["maxzoom"] = info.maxZoom;
        config["mbtilesUrl"] = std::string("https://mimage-tiles.local/mbtiles/{z}/{x}/{y}.") + extension;
        if (info.bounds.size() == 4) {
            config["bounds"] = info.bounds;
        }
        if (!info.vectorLayers.empty()) {
            config["vectorLayers"] = info.vectorLayers;
        }
        return config;
    }

    config["source"] = "none";
    return config;
}

std::optional<MapPage::MbTilesInfo> MapPage::LoadMbTilesInfo(const fs::path& path) const {
    sqlite3* db = nullptr;
    auto pathUtf8 = winrt::to_string(path.wstring());
    int rc = sqlite3_open_v2(
        pathUtf8.c_str(),
        &db,
        SQLITE_OPEN_READONLY | SQLITE_OPEN_FULLMUTEX,
        nullptr);

    if (rc != SQLITE_OK) {
        if (db) sqlite3_close(db);
        OutputDebugStringA(("MapPage failed to open MBTiles: " + pathUtf8 + "\n").c_str());
        return std::nullopt;
    }

    MbTilesInfo info;
    info.path = path.wstring();
    info.format = NormalizeMbTilesFormat(GetMbTilesMetadata(db, "format"));
    info.sourceType = info.format == "pbf" ? "vector" : "raster";

    auto minZoom = GetMbTilesMetadata(db, "minzoom");
    auto maxZoom = GetMbTilesMetadata(db, "maxzoom");
    try {
        if (!minZoom.empty()) info.minZoom = std::stoi(minZoom);
        if (!maxZoom.empty()) info.maxZoom = std::stoi(maxZoom);
    } catch (...) {
        info.minZoom = 0;
        info.maxZoom = 14;
    }

    info.bounds = ParseBounds(GetMbTilesMetadata(db, "bounds"));

    auto metadataJson = GetMbTilesMetadata(db, "json");
    if (!metadataJson.empty()) {
        try {
            auto metadata = json::parse(metadataJson);
            if (metadata.contains("vector_layers") && metadata["vector_layers"].is_array()) {
                info.vectorLayers = metadata["vector_layers"];
            }
        } catch (const std::exception& ex) {
            OutputDebugStringA(("MapPage MBTiles metadata JSON parse failed: " + std::string(ex.what()) + "\n").c_str());
        }
    }

    sqlite3_close(db);
    return info;
}

void MapPage::RequestLocationRefresh(bool force, bool forceFitBounds) {
    if (!m_pageActive || !MapWebView() || !MapWebView().CoreWebView2()) {
        return;
    }
    if (m_locationLoadInProgress && !force) {
        return;
    }
    if (m_locationsInjected && !force) {
        return;
    }

    m_locationLoadInProgress = true;
    auto generation = ++m_locationLoadGeneration;
    LoadLocationsAsync(generation, forceFitBounds);
}

void MapPage::LoadLocationsAsync(uint64_t generation, bool forceFitBounds) {
    if (m_locationRequest) m_locationRequest->Cancel();
    auto request = std::make_shared<mimage::core::TimelineRequestContext>();
    request->generation = generation;
    m_locationRequest = request;
    auto weakThis = get_weak();
    auto dispatcher = DispatcherQueue();
    const std::string cityFilter = m_cityFilter;
    m_locationWorker.Submit(request, [request, weakThis, dispatcher, cityFilter, forceFitBounds]() {
        mimage::data::TimelineReadSession session(
            mimage::data::Database::Instance().OpenReadConnection(), request);
        mimage::data::ImageRepository repository(session.Handle());
        auto overview = repository.GetMapOverview(cityFilter);
        session.Check();
        const bool hasMatches = overview.has_value();
        const int64_t count = hasMatches ? static_cast<int64_t>(std::llround((*overview)[4])) : 0;
        const double centerLat = hasMatches ? ((*overview)[1] + (*overview)[3]) * 0.5 : 0.0;
        const double centerLon = hasMatches ? ((*overview)[0] + (*overview)[2]) * 0.5 : 0.0;
        const json boundsJson = hasMatches
            ? json::array({ (*overview)[0], (*overview)[1], (*overview)[2], (*overview)[3] })
            : json::array();
        std::string statusText;
        std::string script;
        if (cityFilter.empty()) {
            json payload;
            payload["bounds"] = boundsJson;
            payload["count"] = count;
            if (forceFitBounds) {
                payload["forceFit"] = true;
            }
            script = "setMapOverview(" +
                payload.dump(-1, ' ', false, json::error_handler_t::replace) + ");";
        } else if (hasMatches) {
            statusText = Tr("筛选：", "Filter: ") + cityFilter + Tr(" | 共 ", " | ") + std::to_string(count) + Tr(" 张照片", count == 1 ? " photo" : " photos");
            script = "fitCityBounds(" +
                boundsJson.dump(-1, ' ', false, json::error_handler_t::replace) +
                ",true,\"\"," + (forceFitBounds ? "true" : "false") + ");";
        } else {
            statusText = Tr("当前图库中暂无“", "No geotagged photos for “") + cityFilter + Tr("”相关定位照片", "” in this library");
            script = "fitCityBounds([],false," +
                json(statusText).dump(-1, ' ', false, json::error_handler_t::replace) + ");";
        }
        dispatcher.TryEnqueue([request, weakThis, cityFilter, hasMatches, count, centerLat, centerLon, statusText = std::move(statusText), script = std::move(script)]() {
            try {
                auto self = weakThis.get();
                if (!self || !self->m_pageActive || request->IsCancelled() ||
                    self->m_locationRequest != request || self->m_cityFilter != cityFilter) {
                    return;
                }
                self->m_locationLoadInProgress = false;
                self->m_locationsInjected = true;
                if (cityFilter.empty()) {
                    self->m_cityFilterHasMatches = false;
                    self->m_hasCityFilterCenter = false;
                    self->m_cityFilterCenterLat = 0.0;
                    self->m_cityFilterCenterLon = 0.0;
                    self->UpdateCityFilterUi();
                    if (self->m_mapNavigated) {
                        self->MapStatusOverlay().Visibility(Visibility::Collapsed);
                    }
                } else {
                    self->m_cityFilterHasMatches = hasMatches;
                    if (hasMatches && count > 0) {
                        self->m_cityFilterCenterLat = centerLat;
                        self->m_cityFilterCenterLon = centerLon;
                        self->m_hasCityFilterCenter = true;
                    } else {
                        self->m_cityFilterCenterLat = 0.0;
                        self->m_cityFilterCenterLon = 0.0;
                        self->m_hasCityFilterCenter = false;
                    }
                    self->UpdateCityFilterUi();
                    self->MapStatusText().Text(SafeToHString(statusText));
                    self->MapStatusOverlay().Visibility(Visibility::Visible);
                    if (!hasMatches) {
                        self->m_mapMarkerIds.clear();
                    }
                }
                if (self->MapWebView() && self->MapWebView().CoreWebView2()) {
                    try {
                        self->MapWebView().ExecuteScriptAsync(winrt::to_hstring(script));
                    } catch (...) {}
                }
            } catch (winrt::hresult_error const& ex) {
                mimage::core::DiagnosticLog::Write("MAP", "LoadLocationsAsync UI error: " + winrt::to_string(ex.message()));
            } catch (std::exception const& ex) {
                mimage::core::DiagnosticLog::Write("MAP", "LoadLocationsAsync UI error: " + std::string(ex.what()));
            } catch (...) {
                mimage::core::DiagnosticLog::Write("MAP", "LoadLocationsAsync UI unknown error");
            }
        });
    }, [request, weakThis, dispatcher]() {
        dispatcher.TryEnqueue([request, weakThis]() {
            try {
                if (auto self = weakThis.get(); self && self->m_pageActive && self->m_locationRequest == request && !request->IsCancelled()) {
                    self->m_locationLoadInProgress = false;
                    if (self->MapWebView() && self->MapWebView().CoreWebView2()) {
                        try {
                            self->MapWebView().ExecuteScriptAsync(L"mapRequestFailed(0);");
                        } catch (...) {}
                    }
                }
            } catch (...) {}
        });
    });
}

void MapPage::LoadViewportLocations(json msg) {
    const uint64_t id = msg.value("requestId", uint64_t{0});
    if (!m_pageActive || id < m_viewportRequestId) return;
    const auto& bounds = msg.value("bounds", json::object());
    auto viewport = mimage::map::NormalizeViewport(
        bounds.value("minLatitude", 0.0), bounds.value("maxLatitude", 0.0),
        bounds.value("minLongitude", 0.0), bounds.value("maxLongitude", 0.0),
        msg.value("latitude", 0.0), msg.value("longitude", 0.0));
    const double zoom = msg.value("zoom", 0.0);
    if (!viewport || !std::isfinite(zoom) || zoom < 0 || zoom > 24) return;
    m_viewportRequestId = id;
    if (m_locationRequest) m_locationRequest->Cancel();
    auto request = std::make_shared<mimage::core::TimelineRequestContext>();
    request->generation = ++m_locationLoadGeneration;
    m_locationRequest = request;
    m_locationLoadInProgress = true;
    auto dispatcher = DispatcherQueue();
    auto weakThis = get_weak();
    const auto thumbnailDirectory = m_thumbnailFolder;
    const auto knownThumbnails = m_knownThumbnails;
    const std::string cityFilter = m_cityFilter;
    m_locationWorker.Submit(request, [request, id, viewport = *viewport, thumbnailDirectory, knownThumbnails, cityFilter, dispatcher, weakThis]() {
        try {
            mimage::data::TimelineReadSession session(
                mimage::data::Database::Instance().OpenReadConnection(), request);
            mimage::data::ImageRepository repository(session.Handle());
            auto images = repository.GetMapImages(viewport, 5001, cityFilter);
            session.Check();
            const bool truncated = images.size() > 5000;
            if (truncated) images.resize(5000);
            json locations = json::array();
            std::vector<int64_t> thumbnailCandidates;
            std::unordered_set<int64_t> markerIds;
            for (auto const& image : images) {
                if (request->IsCancelled()) return;
                markerIds.insert(image.id);
                std::string thumbPath = image.thumbnailPath;
                if (thumbPath.empty() && knownThumbnails) {
                    if (auto cached = knownThumbnails->Get(image.id)) {
                        thumbPath = std::move(*cached);
                    }
                }
                locations.push_back({ {"id",image.id}, {"latitude",image.gpsLatitude},
                    {"longitude",image.gpsLongitude}, {"filename",image.filename},
                    {"displayName",image.locationName.empty() ? image.filename : image.locationName},
                    {"thumbnailUri",ToMapThumbnailUri(thumbPath, thumbnailDirectory)} });
                if (thumbPath.empty() && thumbnailCandidates.size() < 24) thumbnailCandidates.push_back(image.id);
            }
            json response{ {"requestId",id}, {"locations",std::move(locations)}, {"truncated",truncated} };
            auto script = "setViewportLocations(" + response.dump(-1, ' ', false, json::error_handler_t::replace) + ");";
            dispatcher.TryEnqueue([request, id, cityFilter, weakThis, script = std::move(script), thumbnailCandidates = std::move(thumbnailCandidates), markerIds = std::move(markerIds)]() mutable {
                try {
                    auto self = weakThis.get();
                    if (!self || !self->m_pageActive || request->IsCancelled() || self->m_locationRequest != request ||
                        self->m_viewportRequestId != id || self->m_cityFilter != cityFilter) return;
                    self->m_locationLoadInProgress = false;
                    self->m_locationsInjected = true;
                    self->m_mapMarkerIds = std::move(markerIds);
                    self->MapWebView().ExecuteScriptAsync(winrt::to_hstring(script));
                    if (!thumbnailCandidates.empty()) {
                        auto& manager = mimage::core::PhotoManager::Instance();
                        self->m_thumbnailViewportGeneration = manager.BeginThumbnailViewport();
                        // High queue is LIFO: reverse submission preserves center-first.
                        for (auto image = thumbnailCandidates.rbegin(); image != thumbnailCandidates.rend(); ++image)
                            manager.RequestThumbnail(*image, mimage::task::TaskPriority::High,
                                self->m_thumbnailViewportGeneration, [request] { return request->IsCancelled(); });
                    }
                } catch (...) {}
            });
        } catch (...) {
            throw;
        }
    }, [request, id, dispatcher, weakThis]() {
        dispatcher.TryEnqueue([request, id, weakThis]() {
            try {
                auto self = weakThis.get();
                if (!self || !self->m_pageActive || request->IsCancelled() || self->m_locationRequest != request) return;
                self->m_locationLoadInProgress = false;
                self->MapWebView().ExecuteScriptAsync(winrt::to_hstring("mapRequestFailed(" + std::to_string(id) + ");"));
            } catch (...) {}
        });
    });
    if (PhotoPanel().Visibility() == Visibility::Visible) {
        msg["name"] = m_cityFilter.empty() ? Tr("当前地图区域", "Current map area") : m_cityFilter;
        LoadImagesForBoundsAsync(std::move(msg));
    }
}

void MapPage::OnWebMessageReceived(
    WebView2 const&,
    CoreWebView2WebMessageReceivedEventArgs const& args) {
    try {
        if (!m_pageActive) return;
        const auto msg = json::parse(winrt::to_string(args.TryGetWebMessageAsString()));
        const auto type = msg.value("type", "");
        if (type == "mapReady") RequestLocationRefresh();
        else if (type == "viewportMoving") {
            const uint64_t id = msg.value("requestId", uint64_t{0});
            if (id < m_viewportRequestId) return;
            m_viewportRequestId = id;
            if (m_locationRequest) m_locationRequest->Cancel();
            if (m_panelRequest) m_panelRequest->Cancel();
            m_locationLoadInProgress = false;
        } else if (type == "viewportChanged") LoadViewportLocations(msg);
        else if (type == "locationClick") LoadImagesForBoundsAsync(msg);
        else if (type == "requestClusterThumbnails") {
            if (msg.contains("photoIds") && msg["photoIds"].is_array()) {
                auto& manager = mimage::core::PhotoManager::Instance();
                auto generation = manager.BeginThumbnailViewport();
                m_thumbnailViewportGeneration = generation;
                auto request = m_locationRequest;
                for (const auto& idJson : msg["photoIds"]) {
                    if (idJson.is_number_integer()) {
                        int64_t photoId = idJson.get<int64_t>();
                        manager.RequestThumbnail(photoId, mimage::task::TaskPriority::High,
                            generation, [request] { return request && request->IsCancelled(); });
                    }
                }
            }
        }
    } catch (const std::exception& error) { LogMapError(error); }
      catch (const winrt::hresult_error& error) { LogMapError(error); }
}

void MapPage::LoadImagesForBoundsAsync(json msg) {
    if (!m_pageActive) return;
    try {
        const double latitude = msg.value("latitude", 0.0), longitude = msg.value("longitude", 0.0);
        auto bounds = msg.value("bounds", json{ {"minLatitude",latitude - .0001}, {"maxLatitude",latitude + .0001},
            {"minLongitude",longitude - .0001}, {"maxLongitude",longitude + .0001} });
        const auto viewport = mimage::map::NormalizeViewport(
            bounds.value("minLatitude", latitude - .0001), bounds.value("maxLatitude", latitude + .0001),
            bounds.value("minLongitude", longitude - .0001), bounds.value("maxLongitude", longitude + .0001), latitude, longitude);
        if (!viewport) return;
        if (m_panelRequest) m_panelRequest->Cancel();
        auto request = std::make_shared<mimage::core::TimelineRequestContext>();
        request->generation = ++m_panelLoadGeneration;
        m_panelRequest = request;
        auto weakThis = get_weak();
        auto dispatcher = DispatcherQueue();
        auto title = msg.value("name", Tr("地图区域", "Map area"));
        const std::string cityFilter = m_cityFilter;
        m_panelWorker.Submit(request, [request, viewport = *viewport, title = std::move(title), cityFilter, weakThis, dispatcher]() {
            try {
                mimage::data::TimelineReadSession session(
                    mimage::data::Database::Instance().OpenReadConnection(), request);
                mimage::data::ImageRepository repository(session.Handle());
                auto images = repository.GetMapImages(viewport, 1001, cityFilter);
                session.Check();
                const bool truncated = images.size() > 1000;
                if (truncated) images.resize(1000);
                dispatcher.TryEnqueue([request, weakThis, title = std::move(title), cityFilter, truncated, images = std::move(images)]() {
                    try {
                        auto self = weakThis.get();
                        if (!self || !self->m_pageActive || request->IsCancelled() ||
                            self->m_panelRequest != request || self->m_cityFilter != cityFilter) return;
                        self->PopulatePhotoPanel(images, title + (truncated ? Tr("（仅显示最近 1,000 张）", " (latest 1,000 only)") : ""));
                    } catch (const std::exception& ex) {
                        mimage::core::DiagnosticLog::Write("MAP", "PopulatePhotoPanel exception: " + std::string(ex.what()));
                    } catch (const winrt::hresult_error& ex) {
                        mimage::core::DiagnosticLog::Write("MAP", "PopulatePhotoPanel hresult error: " + winrt::to_string(ex.message()));
                    } catch (...) {
                        mimage::core::DiagnosticLog::Write("MAP", "PopulatePhotoPanel unknown error");
                    }
                });
            } catch (...) {
                throw;
            }
        }, [request, weakThis, dispatcher]() {
            dispatcher.TryEnqueue([request, weakThis]() {
                try {
                    if (auto self = weakThis.get(); self && self->m_pageActive && self->m_panelRequest == request && !request->IsCancelled()) {
                        self->PhotoPanelEmpty().Text(Tr(L"无法加载该地图区域的照片，请稍后重试", L"Could not load photos in this area. Try again later."));
                        self->PhotoPanelEmpty().Visibility(Visibility::Visible);
                    }
                } catch (...) {}
            });
        });
    } catch (const std::exception& e) {
        LogMapError(e);
    } catch (const winrt::hresult_error& e) {
        LogMapError(e);
    }
}

winrt::hstring MapPage::PanelSourceForImage(const mimage::models::ImageItem& image) const {
    if (!image.thumbnailPath.empty()) {
        try {
            return mimage::core::ToFileUri(image.thumbnailPath);
        } catch (...) {}
    }
    return winrt::hstring(L"ms-appx:///Assets/Blank.png?id=" + winrt::to_hstring(std::to_string(image.id)));
}

void MapPage::OnThumbnailGenerated(
    int64_t imageId,
    const std::string& thumbnailPath) {
    if (!m_pageActive || thumbnailPath.empty()) {
        return;
    }

    try {
        if (m_knownThumbnails) {
            m_knownThumbnails->Put(imageId, thumbnailPath);
        }

        if (m_mapMarkerIds.contains(imageId)) {
            const auto uri = ToMapThumbnailUri(thumbnailPath, m_thumbnailFolder);
            if (!uri.empty() && MapWebView() && MapWebView().CoreWebView2()) {
                MapWebView().ExecuteScriptAsync(winrt::to_hstring(
                    "setMapThumbnail(" + std::to_string(imageId) + "," +
                    json(uri).dump(-1, ' ', false, json::error_handler_t::replace) + ");"));
            }
        }
        if (!m_panelImageSources) return;
        for (uint32_t i = 0; i < m_panelImageSources.Size(); ++i) {
            if (static_cast<size_t>(i) >= m_panelImageIds.size() ||
                m_panelImageIds[i] != imageId) {
                continue;
            }

            if (static_cast<size_t>(i) < m_panelImages.size()) {
                m_panelImages[i].thumbnailPath = thumbnailPath;
            }
            if (!m_panelPreviewReady.contains(imageId)) {
                m_panelImageSources.SetAt(i, mimage::core::ToFileUri(thumbnailPath));
            }
        }
    } catch (...) {}
}

void MapPage::PopulatePhotoPanel(
    const std::vector<mimage::models::ImageItem>& images,
    const std::string& title) {

    try {
        PhotoPanel().Visibility(Visibility::Visible);
        std::wstring titleText = SafeToHString(title).c_str();
        if (titleText.empty()) titleText = Tr(L"地图区域", L"Map area");
        titleText += L" (" + std::to_wstring(images.size()) + Tr(L" 张照片)", images.size() == 1 ? L" photo)" : L" photos)");
        PhotoPanelTitle().Text(winrt::hstring(titleText));
    } catch (...) {}

    if (images.empty()) {
        m_panelImageSources = winrt::single_threaded_observable_vector<winrt::hstring>();
        PhotoPanelGrid().ItemsSource(m_panelImageSources);
        m_panelFilePaths.clear();
        m_panelImageIds.clear();
        m_panelImages.clear();
        m_panelPreviewReady.clear();
        PhotoPanelEmpty().Visibility(Visibility::Visible);
        PhotoPanelGrid().Visibility(Visibility::Collapsed);
        return;
    }

    PhotoPanelEmpty().Text(Tr(L"当前地图区域暂无照片", L"No photos in this area"));
    PhotoPanelEmpty().Visibility(Visibility::Collapsed);
    PhotoPanelGrid().Visibility(Visibility::Visible);

    auto& photoManager = mimage::core::PhotoManager::Instance();
    m_thumbnailViewportGeneration = photoManager.BeginThumbnailViewport();

    std::vector<winrt::hstring> sources;
    sources.reserve(images.size());
    m_panelFilePaths.clear();
    m_panelFilePaths.reserve(images.size());
    m_panelImageIds.clear();
    m_panelImageIds.reserve(images.size());
    m_panelImages = images;
    m_panelPreviewReady.clear();

    for (const auto& image : images) {
        sources.push_back(PanelSourceForImage(image));
        m_panelFilePaths.push_back(image.filePath);
        m_panelImageIds.push_back(image.id);
    }

    m_panelImageSources = winrt::single_threaded_observable_vector<winrt::hstring>(std::move(sources));
    PhotoPanelGrid().ItemsSource(m_panelImageSources);

    // Grid virtualization requests thumbnails only for realized containers.
    // Preserve the existing first-12 high-resolution preview warm-up, but move
    // all cache/original probing to cancellable background work.
    const auto request = m_panelRequest;
    const auto generation = m_thumbnailViewportGeneration;
    auto dispatcher = DispatcherQueue();
    auto weakThis = get_weak();
    for (size_t index = 0; index < std::min<size_t>(12, images.size()); ++index) {
        auto image = images[index];
        mimage::task::TaskQueue::Instance().Enqueue([image, request, generation, dispatcher, weakThis]() {
            try {
                if (!request || request->IsCancelled()) return;
                auto cancelled = [request, generation] {
                    return request->IsCancelled() || mimage::core::PhotoManager::Instance().CurrentThumbnailViewportGeneration() != generation;
                };
                auto preview = BuildPreviewCachePath(image);
                std::error_code error;
                if (preview.empty() || !fs::is_regular_file(preview, error) || error) {
                    auto sourcePath = SafeToHString(image.filePath);
                    if (sourcePath.empty()) return;
                    preview = mimage::image::ThumbnailGenerator::GeneratePreview(
                        std::wstring(sourcePath),
                        mimage::core::CacheManager::Instance().GetPreviewDir(), 1600, cancelled);
                }
                if (preview.empty() || cancelled()) return;
                dispatcher.TryEnqueue([request, generation, imageId = image.id, preview, weakThis]() {
                    try {
                        auto self = weakThis.get();
                        if (!self || !self->m_pageActive || request->IsCancelled() || self->m_panelRequest != request ||
                            self->m_thumbnailViewportGeneration != generation || !self->m_panelImageSources) return;
                        self->m_panelPreviewReady.insert(imageId);
                        for (uint32_t index = 0; index < self->m_panelImageSources.Size(); ++index)
                            if (index < self->m_panelImageIds.size() && self->m_panelImageIds[index] == imageId)
                                self->m_panelImageSources.SetAt(index, mimage::core::ToFileUri(winrt::to_string(preview)));
                    } catch (...) {}
                });
            } catch (const std::exception& e) {
                mimage::core::DiagnosticLog::Write("MAP", "preview generation error image=" + std::to_string(image.id) + " msg=" + e.what());
            } catch (...) {
                mimage::core::DiagnosticLog::Write("MAP", "preview generation unknown error image=" + std::to_string(image.id));
            }
        }, mimage::task::TaskPriority::Low);
    }
    mimage::core::DiagnosticLog::Write("MAP", "photo panel visible-container thumbnails images=" +
        std::to_string(images.size()) + " generation=" + std::to_string(m_thumbnailViewportGeneration));
}

// 底部面板中的照片项点击事件：在预览页面中打开被点击的照片
void MapPage::OnMapPhotoClick(IInspectable const&, ItemClickEventArgs const& args) {
    try {
        auto clickedItem = args.ClickedItem();
        if (!clickedItem || !m_panelImageSources) return;

        auto clickedSource = winrt::unbox_value<winrt::hstring>(clickedItem);
        for (uint32_t i = 0; i < m_panelImageSources.Size(); ++i) {
            if (m_panelImageSources.GetAt(i) == clickedSource &&
                static_cast<size_t>(i) < m_panelFilePaths.size()) {
                if (mimage::image::formats::IsVideoPath(m_panelFilePaths[i])) {
                    const auto path = SafeToHString(m_panelFilePaths[i]);
                    if (!mimage::core::SafeOpenLocalFile(path.c_str()))
                        mimage::core::DiagnosticLog::Write("VIDEO", "System video player could not open " + m_panelFilePaths[i]);
                    return;
                }
                if (static_cast<size_t>(i) < m_panelImages.size()) {
                    auto photoContext = m_panelImages;
                    std::erase_if(photoContext, [](const auto& item) {
                        return mimage::image::formats::IsVideoPath(item.filePath);
                    });
                    PreviewPage::SetNavigationContext(
                        photoContext,
                        m_panelFilePaths[i]);
                }
                auto frame = Frame();
                if (frame) {
                    frame.Navigate(PageType(L"MImageNew.PreviewPage"),
                        winrt::box_value(SafeToHString(m_panelFilePaths[i])));
                }
                return;
            }
        }
    } catch (...) {}
}

// 点击关闭按钮，隐藏包含查询照片结果的底部展示面板
void MapPage::OnClosePhotoPanelClick(IInspectable const&, RoutedEventArgs const&) {
    if (m_panelRequest) m_panelRequest->Cancel();
    PhotoPanel().Visibility(Visibility::Collapsed);
}

// 点击“查看所有照片”按钮：弹出覆盖全屏幕的网格视图以展示当前坐标范围内的所有相关照片
void MapPage::OnViewAllPhotosClick(IInspectable const&, RoutedEventArgs const&) {
    try {
        FullscreenOverlayTitle().Text(PhotoPanelTitle().Text());
        FullscreenPhotoGrid().ItemsSource(m_panelImageSources);
        FullscreenPhotoOverlay().Visibility(Visibility::Visible);
    } catch (...) {}
}

// 隐藏“查看所有照片”弹出的全屏幕浮层面板
void MapPage::OnCloseFullscreenOverlayClick(IInspectable const&, RoutedEventArgs const&) {
    FullscreenPhotoOverlay().Visibility(Visibility::Collapsed);
}

// 全屏幕浮层中的照片点击事件：跳转到预览页面浏览该照片的详情
void MapPage::OnFullscreenPhotoClick(IInspectable const&, ItemClickEventArgs const& args) {
    OnMapPhotoClick(nullptr, args);
}

void MapPage::RefreshCitySuggestionsAsync() {
    if (!m_pageActive) {
        return;
    }
    if (m_suggestionRequest) {
        m_suggestionRequest->Cancel();
    }
    auto request = std::make_shared<mimage::core::TimelineRequestContext>();
    request->generation = ++m_suggestionLoadGeneration;
    m_suggestionRequest = request;
    auto weakThis = get_weak();
    auto dispatcher = DispatcherQueue();
    m_suggestionWorker.Submit(request, [request, weakThis, dispatcher]() {
        mimage::data::TimelineReadSession session(
            mimage::data::Database::Instance().OpenReadConnection(), request);
        mimage::data::ImageRepository repository(session.Handle());
        auto suggestions = repository.GetLocationFilterSuggestions();
        session.Check();
        dispatcher.TryEnqueue([request, weakThis, suggestions = std::move(suggestions)]() mutable {
            try {
                auto self = weakThis.get();
                if (!self || !self->m_pageActive || request->IsCancelled() || self->m_suggestionRequest != request) {
                    return;
                }
                self->m_citySuggestions = std::move(suggestions);
                self->m_hasOverseasSuggestions = std::any_of(
                    self->m_citySuggestions.begin(),
                    self->m_citySuggestions.end(),
                    [](mimage::data::CitySuggestionItem const& item) {
                        return item.label.find(", ") != std::string::npos ||
                            item.filterValue.find(", ") != std::string::npos;
                    });
                if (auto box = self->CityFilterBox()) {
                    const std::string currentText = TrimAsciiString(winrt::to_string(box.Text()));
                    self->UpdateCitySuggestItems(currentText);
                    self->ScheduleCityAliasLookup(currentText);
                }
            } catch (winrt::hresult_error const& ex) {
                mimage::core::DiagnosticLog::Write("MAP", "RefreshCitySuggestions UI error: " + winrt::to_string(ex.message()));
            } catch (std::exception const& ex) {
                mimage::core::DiagnosticLog::Write("MAP", "RefreshCitySuggestions UI error: " + std::string(ex.what()));
            } catch (...) {
                mimage::core::DiagnosticLog::Write("MAP", "RefreshCitySuggestions UI unknown error");
            }
        });
    }, [request]() {
        if (!request->IsCancelled()) {
            mimage::core::DiagnosticLog::Write("MAP", "Unable to load city filter suggestions");
        }
    });
}

void MapPage::ScheduleCityAliasLookup(std::string const& trimmedQuery) {
    if (m_aliasRequest) {
        m_aliasRequest->Cancel();
    }
    if (!m_pageActive || !m_hasOverseasSuggestions || trimmedQuery.empty()) {
        return;
    }

    std::vector<std::string> termsToResolve;
    for (const auto& term : mimage::data::search::Parse(trimmedQuery)) {
        if (HasNonAsciiByte(term.value) &&
            mimage::data::search::CountUtf8CodePoints(term.value) >= 2 &&
            std::find(termsToResolve.begin(), termsToResolve.end(), term.value) == termsToResolve.end()) {
            termsToResolve.push_back(term.value);
        }
    }
    if (termsToResolve.empty()) {
        return;
    }

    auto request = std::make_shared<mimage::core::TimelineRequestContext>();
    request->generation = ++m_aliasLoadGeneration;
    m_aliasRequest = request;
    auto weakThis = get_weak();
    auto dispatcher = DispatcherQueue();
    std::string queryCopy = trimmedQuery;
    m_aliasWorker.Submit(request, [request, weakThis, dispatcher, queryCopy = std::move(queryCopy), termsToResolve = std::move(termsToResolve)]() mutable {
        CityAliasMap aliasesByTerm;
        bool hasAnyAlias = false;
        for (const auto& term : termsToResolve) {
            if (request->IsCancelled()) {
                return;
            }
            auto resolved = mimage::data::ImageRepository::ResolveOverseasLocationAliases(term);
            if (!resolved.empty()) {
                hasAnyAlias = true;
                aliasesByTerm.emplace(term, std::move(resolved));
            }
        }
        if (request->IsCancelled() || !hasAnyAlias) {
            return;
        }
        dispatcher.TryEnqueue([request, weakThis, queryCopy = std::move(queryCopy), aliasesByTerm = std::move(aliasesByTerm)]() {
            try {
                auto self = weakThis.get();
                if (!self || !self->m_pageActive || request->IsCancelled() || self->m_aliasRequest != request) {
                    return;
                }
                if (auto box = self->CityFilterBox()) {
                    if (TrimAsciiString(winrt::to_string(box.Text())) == queryCopy) {
                        self->UpdateCitySuggestItems(queryCopy, aliasesByTerm);
                    }
                }
            } catch (winrt::hresult_error const& ex) {
                mimage::core::DiagnosticLog::Write("MAP", "ScheduleCityAliasLookup UI error: " + winrt::to_string(ex.message()));
            } catch (std::exception const& ex) {
                mimage::core::DiagnosticLog::Write("MAP", "ScheduleCityAliasLookup UI error: " + std::string(ex.what()));
            } catch (...) {
                mimage::core::DiagnosticLog::Write("MAP", "ScheduleCityAliasLookup UI unknown error");
            }
        });
    }, nullptr);
}

void MapPage::UpdateCitySuggestItems(std::string const& query, CityAliasMap const& extraAliases) {
    auto box = CityFilterBox();
    if (!box) {
        return;
    }

    const std::string trimmed = TrimAsciiString(query);
    m_visibleCitySuggestionDisplays.clear();
    m_visibleCitySuggestionLabels.clear();

    std::vector<winrt::hstring> displayItems;
    constexpr size_t kEmptyQueryLimit = 12;
    constexpr size_t kFilteredQueryLimit = 15;

    if (trimmed.empty()) {
        const size_t limit = std::min(kEmptyQueryLimit, m_citySuggestions.size());
        displayItems.reserve(limit);
        m_visibleCitySuggestionDisplays.reserve(limit);
        m_visibleCitySuggestionLabels.reserve(limit);
        for (size_t i = 0; i < limit; ++i) {
            const auto& item = m_citySuggestions[i];
            const std::string& filterLabel = item.filterValue.empty() ? item.label : item.filterValue;
            std::string display = item.label + " (" + std::to_string(item.count) + ")";
            m_visibleCitySuggestionDisplays.push_back(display);
            m_visibleCitySuggestionLabels.push_back(filterLabel);
            displayItems.push_back(SafeToHString(display));
        }
    } else {
        const auto tokenGroups = BuildCityQueryTokenCandidates(trimmed, extraAliases);
        if (!tokenGroups.empty()) {
            for (const auto& item : m_citySuggestions) {
                if (MatchesCitySuggestion(item, tokenGroups)) {
                    const std::string& filterLabel = item.filterValue.empty() ? item.label : item.filterValue;
                    std::string display = item.label + " (" + std::to_string(item.count) + ")";
                    m_visibleCitySuggestionDisplays.push_back(display);
                    m_visibleCitySuggestionLabels.push_back(filterLabel);
                    displayItems.push_back(SafeToHString(display));
                    if (displayItems.size() >= kFilteredQueryLimit) {
                        break;
                    }
                }
            }
        }
    }

    if (!m_citySuggestionSources) {
        m_citySuggestionSources = winrt::single_threaded_observable_vector<winrt::hstring>();
        box.ItemsSource(m_citySuggestionSources);
    }
    m_citySuggestionSources.ReplaceAll(displayItems);
}

std::string MapPage::ResolveCitySuggestionLabel(IInspectable const& item) const {
    if (!item) {
        return {};
    }
    const std::string displayed = winrt::to_string(winrt::unbox_value_or<winrt::hstring>(item, L""));
    for (size_t i = 0; i < m_visibleCitySuggestionDisplays.size() && i < m_visibleCitySuggestionLabels.size(); ++i) {
        if (m_visibleCitySuggestionDisplays[i] == displayed) {
            return m_visibleCitySuggestionLabels[i];
        }
    }
    return TrimAsciiString(displayed);
}

void MapPage::UpdateCityFilterUi() {
    const bool hasFilter = !m_cityFilter.empty();
    if (auto clearButton = ClearCityFilterButton()) {
        clearButton.Visibility(hasFilter ? Visibility::Visible : Visibility::Collapsed);
    }
    if (auto viewButton = ViewFilteredPhotosButton()) {
        viewButton.Visibility((hasFilter && m_cityFilterHasMatches) ? Visibility::Visible : Visibility::Collapsed);
    }
}

void MapPage::ApplyCityFilter(std::string query) {
    std::string trimmed = TrimAsciiString(query);
    if (trimmed.empty() && m_cityFilter.empty()) {
        UpdateCityFilterUi();
        return;
    }

    const bool changed = (trimmed != m_cityFilter);
    if (changed) {
        if (m_panelRequest) {
            m_panelRequest->Cancel();
        }
        if (auto panel = PhotoPanel()) {
            panel.Visibility(Visibility::Collapsed);
        }
        if (auto overlay = FullscreenPhotoOverlay()) {
            overlay.Visibility(Visibility::Collapsed);
        }
        m_cityFilter = std::move(trimmed);
        m_cityFilterHasMatches = false;
        m_hasCityFilterCenter = false;
        m_cityFilterCenterLat = 0.0;
        m_cityFilterCenterLon = 0.0;
        UpdateCityFilterUi();
        if (m_cityFilter.empty() && m_mapNavigated) {
            MapStatusOverlay().Visibility(Visibility::Collapsed);
        }
    }

    if (MapWebView() && MapWebView().CoreWebView2()) {
        RequestLocationRefresh(true, true);
    }
}

void MapPage::OnCityFilterTextChanged(
    AutoSuggestBox const& sender,
    AutoSuggestBoxTextChangedEventArgs const& args) {
    if (!sender || !args) {
        return;
    }
    if (args.Reason() == AutoSuggestionBoxTextChangeReason::UserInput) {
        const std::string trimmed = TrimAsciiString(winrt::to_string(sender.Text()));
        UpdateCitySuggestItems(trimmed);
        ScheduleCityAliasLookup(trimmed);
        if (trimmed.empty() && !m_cityFilter.empty()) {
            ApplyCityFilter("");
        }
    }
}

void MapPage::OnCityFilterSuggestionChosen(
    AutoSuggestBox const& sender,
    AutoSuggestBoxSuggestionChosenEventArgs const& args) {
    if (!sender || !args) {
        return;
    }
    if (m_aliasRequest) {
        m_aliasRequest->Cancel();
    }
    const std::string label = ResolveCitySuggestionLabel(args.SelectedItem());
    sender.Text(SafeToHString(label));
}

void MapPage::OnCityFilterQuerySubmitted(
    AutoSuggestBox const& sender,
    AutoSuggestBoxQuerySubmittedEventArgs const& args) {
    if (!sender || !args) {
        return;
    }
    if (m_aliasRequest) {
        m_aliasRequest->Cancel();
    }
    std::string query;
    if (auto chosen = args.ChosenSuggestion()) {
        query = ResolveCitySuggestionLabel(chosen);
        sender.Text(SafeToHString(query));
    } else {
        query = TrimAsciiString(winrt::to_string(args.QueryText()));
    }
    sender.IsSuggestionListOpen(false);
    ApplyCityFilter(std::move(query));
}

void MapPage::OnClearCityFilterClick(IInspectable const&, RoutedEventArgs const&) {
    if (m_aliasRequest) {
        m_aliasRequest->Cancel();
    }
    if (auto box = CityFilterBox()) {
        box.Text(L"");
        box.IsSuggestionListOpen(false);
        UpdateCitySuggestItems("");
    }
    ApplyCityFilter("");
}

void MapPage::OnViewFilteredPhotosClick(IInspectable const&, RoutedEventArgs const&) {
    if (m_cityFilter.empty()) {
        return;
    }
    const double centerLat = m_hasCityFilterCenter ? m_cityFilterCenterLat : 0.0;
    const double centerLon = m_hasCityFilterCenter ? m_cityFilterCenterLon : 0.0;
    json msg{
        { "name", m_cityFilter },
        { "latitude", centerLat },
        { "longitude", centerLon },
        { "bounds", {
            { "minLatitude", -90.0 },
            { "maxLatitude", 90.0 },
            { "minLongitude", -180.0 },
            { "maxLongitude", 180.0 }
        } }
    };
    LoadImagesForBoundsAsync(std::move(msg));
}

void MapPage::SyncWebMapTheme() {
    if (!m_mapNavigated || !MapWebView() || !MapWebView().CoreWebView2()) {
        return;
    }
    try {
        bool isDark = ActualTheme() != ElementTheme::Light;
        if (ActualTheme() == ElementTheme::Default) {
            isDark = Application::Current().RequestedTheme() == ApplicationTheme::Dark;
        }
        MapWebView().ExecuteScriptAsync(isDark
            ? L"if (window.setMapTheme) window.setMapTheme('dark');"
            : L"if (window.setMapTheme) window.setMapTheme('light');");
    } catch (...) {}
}

// 处理本页面导航激活事件：一旦导航回到此页面，重新向地图注入最新的照片位置数据
void MapPage::OnNavigatedTo(winrt::Microsoft::UI::Xaml::Navigation::NavigationEventArgs const& /*e*/) {
    m_pageActive = true;
    RefreshCitySuggestionsAsync();
    if (MapWebView() && MapWebView().CoreWebView2()) {
        SyncWebMapTheme();
        RequestLocationRefresh(true);
    }
}

} // namespace winrt::MImageNew::implementation
