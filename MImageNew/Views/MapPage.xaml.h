// [主要功能]: 基于 GPS 的照片地图足迹展示页面
#pragma once
#include <nlohmann/json.hpp>
#include "MapPage.g.h"
#include "Models/ImageItem.h"
#include "Core/MapTileDownloader.h"
#include "Core/PhotoManager.h"
#include "Core/TimelineRequest.h"
#include "Data/ImageRepository.h"
#include "Task/LatestRequestWorker.h"
#include "Map/MapResourceIO.h"
#include <deque>
#include <unordered_map>
#include <unordered_set>

using json = nlohmann::json;

namespace winrt::MImageNew::implementation {

    // 地图视图页面类，负责展示含有 GPS 坐标的图像及其在地图上的分布
    struct MapPage : MapPageT<MapPage> {
    // 构造函数：初始化组件并执行地图相关事件的注册
    MapPage();
    ~MapPage();
    // 当页面被导航到时触发，用于获取传递来的导航参数
    void OnNavigatedTo(winrt::Microsoft::UI::Xaml::Navigation::NavigationEventArgs const& e);
    // WebView2 导航完成后触发，注入地图配置以及所有的照片坐标位置数据
    void OnMapNavigationCompleted(
        winrt::Microsoft::UI::Xaml::Controls::WebView2 const& sender,
        winrt::Microsoft::Web::WebView2::Core::CoreWebView2NavigationCompletedEventArgs const& args);
    // 接收 WebView2 中网页发送的消息（如点击聚类图标获取范围内的照片）
    void OnWebMessageReceived(
        winrt::Microsoft::UI::Xaml::Controls::WebView2 const& sender,
        winrt::Microsoft::Web::WebView2::Core::CoreWebView2WebMessageReceivedEventArgs const& args);
    // 将当前应用明暗主题同步到 WebView2 地图浮层与样式
    void SyncWebMapTheme();
    // 点击底部面板的照片时触发，展示全屏预览
    void OnMapPhotoClick(IInspectable const& sender, winrt::Microsoft::UI::Xaml::Controls::ItemClickEventArgs const& args);
    // 点击关闭照片面板按钮时触发，隐藏底部的照片列表面板
    void OnClosePhotoPanelClick(IInspectable const& sender, winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
    // 点击“查看所有照片”按钮时，在当前页面打开全屏照片网格浮层
    void OnViewAllPhotosClick(IInspectable const& sender, winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
    // 点击全屏视图的关闭按钮时触发，退出全屏预览状态
    void OnCloseFullscreenOverlayClick(IInspectable const& sender, winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
    // 在照片面板中双击或点击特定照片以进行全屏预览
    void OnFullscreenPhotoClick(IInspectable const& sender, winrt::Microsoft::UI::Xaml::Controls::ItemClickEventArgs const& args);
    // 城市筛选输入框文本变化时更新联想建议；清空输入时自动清除筛选
    void OnCityFilterTextChanged(
        winrt::Microsoft::UI::Xaml::Controls::AutoSuggestBox const& sender,
        winrt::Microsoft::UI::Xaml::Controls::AutoSuggestBoxTextChangedEventArgs const& args);
    // 从城市联想下拉框选中候选项时填充输入框文本
    void OnCityFilterSuggestionChosen(
        winrt::Microsoft::UI::Xaml::Controls::AutoSuggestBox const& sender,
        winrt::Microsoft::UI::Xaml::Controls::AutoSuggestBoxSuggestionChosenEventArgs const& args);
    // 提交城市筛选查询（回车或点击放大镜）
    void OnCityFilterQuerySubmitted(
        winrt::Microsoft::UI::Xaml::Controls::AutoSuggestBox const& sender,
        winrt::Microsoft::UI::Xaml::Controls::AutoSuggestBoxQuerySubmittedEventArgs const& args);
    // 清除当前城市筛选，恢复全图库视图
    void OnClearCityFilterClick(IInspectable const& sender, winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
    // 打开底部照片面板查看当前筛选城市的全部定位照片
    void OnViewFilteredPhotosClick(IInspectable const& sender, winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
    // 高清离线地图瓦片下载/导入/复制链接交互
    void OnDownloadTilesClick(IInspectable const& sender, winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
    void OnCancelTileDownloadClick(IInspectable const& sender, winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
    void OnImportTilesClick(IInspectable const& sender, winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
    void OnOpenTileReleasePageClick(IInspectable const& sender, winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
    void OnCopyTileLinkClick(IInspectable const& sender, winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
    void OnDismissTileBannerClick(IInspectable const& sender, winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
private:
    void ApplyLanguage();
    // MBTiles 元数据及矢量图层信息，用于生成前端地图源配置
    struct MbTilesInfo {
        std::wstring path;
        std::string sourceType;
        std::string format;
        int minZoom = 0;
        int maxZoom = 14;
        std::vector<double> bounds;
        json vectorLayers = json::array();
    };

    // 异步初始化 WebView2 控件及其环境设置
    winrt::fire_and_forget InitializeMapAsync();
    // 解析随应用部署的地图网页资源目录
    std::wstring ResolveMapFolderPath() const;
    // 解析离线瓦片目录，并兼容开发输出目录和安装目录
    std::wstring ResolveTileFolderPath() const;
    void DiscoverTileSources(const std::wstring& mapFolder, std::wstring& pmTilesOut, std::optional<MbTilesInfo>& mbTilesOut) const;
    void UpdateTileDownloadBanner();
    winrt::fire_and_forget ReloadMapTilesAsync();
    // 限制 WebView2 资源访问范围并注册本地地图资源拦截
    void ConfigureWebResourcePrivacy(
        winrt::Microsoft::Web::WebView2::Core::CoreWebView2 const& coreWebView,
        const std::wstring& mapFolder);
    void RevokeWebViewEvents();
    // 拦截地图页面请求，并分发到离线瓦片或缩略图响应器
    void OnWebResourceRequested(
        winrt::Microsoft::Web::WebView2::Core::CoreWebView2 const& sender,
        winrt::Microsoft::Web::WebView2::Core::CoreWebView2WebResourceRequestedEventArgs const& args);
    // 将瓦片源、边界和缩放范围配置注入地图前端
    void InjectMapConfig();
    // 在后台读取照片坐标并构造 JSON，只在最终注入时返回 UI 线程
    void RequestLocationRefresh(bool force = false, bool forceFitBounds = false);
    void LoadLocationsAsync(uint64_t generation, bool forceFitBounds = false);
    void LoadViewportLocations(json msg);
    void CancelMapRequests();
    using CityAliasMap = std::unordered_map<std::string, std::vector<std::string>>;
    void RefreshCitySuggestionsAsync();
    void UpdateCitySuggestItems(std::string const& query, CityAliasMap const& extraAliases = {});
    void ScheduleCityAliasLookup(std::string const& trimmedQuery);
    std::string ResolveCitySuggestionLabel(IInspectable const& item) const;
    void ApplyCityFilter(std::string query);
    void UpdateCityFilterUi();
    // 解析并生成向前端网页注入的地图配置（包括瓦片源、坐标边界等）
    json BuildMapConfigJson() const;
    // 读取 MBTiles metadata 表并规范化格式、边界和矢量图层信息
    std::optional<MbTilesInfo> LoadMbTilesInfo(const fs::path& path) const;
    struct ResourceRequest {
        mimage::map::ResourceWork work;
        winrt::Microsoft::Web::WebView2::Core::CoreWebView2WebResourceRequestedEventArgs args{nullptr};
        winrt::Windows::Foundation::Deferral deferral{nullptr};
        mimage::core::TimelineRequest request;
        bool completed = false;
    };
    void StartResourceRequests();
    winrt::fire_and_forget ServeResourceAsync(std::shared_ptr<ResourceRequest> work);
    void CompleteResourceRequest(std::shared_ptr<ResourceRequest> const& work,
        mimage::map::ResourceBytes const& response,
        winrt::Windows::Storage::Streams::InMemoryRandomAccessStream const& stream = nullptr);
    // 根据从 WebView 传来的边界坐标信息，从数据库查询并在底部面板展示对应的照片列表
    void LoadImagesForBoundsAsync(json msg);
    // 刷新底部照片面板的数据源、标题及空状态
    void PopulatePhotoPanel(const std::vector<mimage::models::ImageItem>& images, const std::string& title);
    void SubscribeThumbnailNotifications();
    void UnsubscribeThumbnailNotifications();
    void SubscribeLibraryNotifications();
    void UnsubscribeLibraryNotifications();
    void OnThumbnailGenerated(int64_t imageId, const std::string& thumbnailPath);
    winrt::hstring PanelSourceForImage(const mimage::models::ImageItem& image) const;

    winrt::Windows::Foundation::Collections::IObservableVector<winrt::hstring> m_panelImageSources{ nullptr };
    winrt::Windows::Foundation::Collections::IObservableVector<winrt::hstring> m_citySuggestionSources{ nullptr };
    std::vector<std::string> m_panelFilePaths;
    std::vector<int64_t> m_panelImageIds;
    std::vector<mimage::models::ImageItem> m_panelImages;
    std::unordered_set<int64_t> m_panelPreviewReady, m_mapMarkerIds;
    std::shared_ptr<mimage::map::KnownThumbnailCache> m_knownThumbnails =
        std::make_shared<mimage::map::KnownThumbnailCache>(4096);
    std::optional<MbTilesInfo> m_mbTiles;
    std::wstring m_pmTilesPath;
    std::wstring m_tileFolder;
    std::wstring m_thumbnailFolder;
    uint64_t m_thumbnailViewportGeneration = 0;
    uint64_t m_thumbnailSubscriptionToken = 0;
    mimage::core::PhotoManager::LibrarySubscriptionToken m_libraryChangedToken = 0;
    uint64_t m_locationLoadGeneration = 0;
    uint64_t m_suggestionLoadGeneration = 0;
    uint64_t m_aliasLoadGeneration = 0;
    bool m_locationLoadInProgress = false;
    bool m_locationsInjected = false;
    bool m_mapNavigated = false;
    bool m_pageActive = true;
    uint64_t m_viewportRequestId = 0;
    uint64_t m_panelLoadGeneration = 0;
    uint64_t m_tileGeneration = 0;
    std::string m_cityFilter;
    bool m_cityFilterHasMatches = false;
    bool m_hasCityFilterCenter = false;
    double m_cityFilterCenterLat = 0.0;
    double m_cityFilterCenterLon = 0.0;
    bool m_hasOverseasSuggestions = false;
    std::vector<mimage::data::CitySuggestionItem> m_citySuggestions;
    std::vector<std::string> m_visibleCitySuggestionDisplays;
    std::vector<std::string> m_visibleCitySuggestionLabels;
    mimage::core::TimelineRequest m_locationRequest, m_panelRequest, m_suggestionRequest, m_aliasRequest;
    mimage::core::TimelineRequest m_tileRequest = std::make_shared<mimage::core::TimelineRequestContext>();
    mimage::task::LatestRequestWorker m_locationWorker, m_panelWorker, m_suggestionWorker, m_aliasWorker;
    winrt::Microsoft::Web::WebView2::Core::CoreWebView2 m_coreWebView{ nullptr };
    winrt::event_token m_navigationStartingToken{};
    winrt::event_token m_webResourceRequestedToken{};
    std::deque<std::shared_ptr<ResourceRequest>> m_resourceQueue;
    size_t m_activeResourceReads = 0;
    std::shared_ptr<mimage::map::ResourceCache> m_resourceCache = std::make_shared<mimage::map::ResourceCache>();
    mimage::core::TileReleaseConfig m_tileReleaseConfig;
    std::shared_ptr<std::atomic<bool>> m_tileTransferCancelled = std::make_shared<std::atomic<bool>>(false);
    bool m_tileTransferActive = false;
    bool m_tileBannerDismissed = false;
};

} // namespace winrt::MImageNew::implementation

namespace winrt::MImageNew::factory_implementation {
struct MapPage : MapPageT<MapPage, implementation::MapPage> {};
} // namespace winrt::MImageNew::factory_implementation
