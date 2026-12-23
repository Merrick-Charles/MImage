// [主要功能]: 单张大图详情页面实现
#include "pch.h"
#include "Core/Localization.h"
#include "Views/LoadFailureText.h"
#include <winrt/Microsoft.UI.Xaml.Automation.h>
#include "InteractionMotion.h"
#include <robuffer.h>
#include <winrt/Microsoft.UI.Input.h>
#include <winrt/Microsoft.UI.Xaml.Hosting.h>
#include <winrt/Windows.ApplicationModel.DataTransfer.h>
#include <winrt/Windows.System.h>
#include <winrt/Windows.UI.ViewManagement.h>
#include "Image/MediaFormats.h"
#include "PreviewPage.xaml.h"
#include "RemovalPrompt.h"
#include "Core/PhotoManager.h"
#include "Core/DiagnosticLog.h"
#include "Core/PathHelpers.h"
#include "Core/AppSettings.h"
#include "Core/CacheManager.h"
#include "Image/ThumbnailGenerator.h"
#include "Image/DecodeSafetyLimits.h"
#include "Image/ImagingApartment.h"
#include "Image/SourceIoGate.h"
#include "Task/TaskQueue.h"
#include "Models/ImageItem.h"
#include "ThemeResourceHelper.h"

using namespace winrt::Windows::Foundation;
using namespace winrt::Microsoft::UI::Xaml;
using namespace winrt::Microsoft::UI::Xaml::Controls;
using namespace winrt::Microsoft::UI::Xaml::Input;
using namespace winrt::Microsoft::UI::Xaml::Navigation;
using namespace winrt::Microsoft::UI::Xaml::Media;
using namespace winrt::Microsoft::UI::Xaml::Media::Imaging;

namespace winrt::MImageNew::implementation {
using mimage::i18n::Tr;
namespace {
    constexpr int PreviewWindowRadius = 60;
    constexpr int PreviewWindowSize = PreviewWindowRadius * 2 + 1;
    constexpr float PreviewMinZoom = 1.0f;
    constexpr float PreviewMaxZoom = 5.0f;
    constexpr float PreviewZoomStep = 1.25f;
    constexpr int PreviewFastMaxPixel = 2400;
    constexpr auto PreviewOriginalIdleDelay = std::chrono::milliseconds(350);
    std::mutex g_navigationContextMutex;
    std::vector<mimage::models::ImageItem> g_navigationImages;
    std::string g_navigationSelectedPath;
    std::atomic<uint64_t> g_previewCachePruneCounter{ 0 };

    // SCHED-02: Decouple cache mtime touch & directory pruning from the preview first-frame critical path.
    void SchedulePreviewCacheMaintenanceAsync(std::wstring previewPath) {
        if (previewPath.empty()) return;
        const uint64_t count = g_previewCachePruneCounter.fetch_add(1, std::memory_order_relaxed) + 1;
        mimage::task::TaskQueue::Instance().Enqueue(
            [path = std::move(previewPath), count]() {
                std::error_code ec;
                std::filesystem::last_write_time(
                    path,
                    std::filesystem::file_time_type::clock::now(),
                    ec);
                // Throttle full directory enumeration to once every 8 preview loads
                if (count == 1 || (count % 8) == 0) {
                    constexpr uint64_t MaxPreviewCacheBytes = 2ULL * 1024ULL * 1024ULL * 1024ULL;
                    mimage::core::CacheManager::Instance().PrunePreviewCache(
                        MaxPreviewCacheBytes,
                        path);
                }
            },
            mimage::task::TaskPriority::Low);
    }

    double EffectiveViewportSize(double reportedViewport, double actualSize) {
        if (std::isfinite(reportedViewport) && reportedViewport > 1.0) {
            return reportedViewport;
        }
        if (std::isfinite(actualSize) && actualSize > 1.0) {
            return actualSize;
        }
        return 1.0;
    }

    bool HasThumbnailPath(const mimage::models::ImageItem& image) {
        // Consume the database snapshot first. BitmapImage reports cache read
        // errors asynchronously; source fingerprint checks belong to workers.
        return !image.thumbnailPath.empty();
    }

    winrt::hstring PreviewLoadingDotsText(int step) {
        switch (step % 3) {
        case 0: return Tr(L"正在加载.", L"Loading.");
        case 1: return Tr(L"正在加载..", L"Loading..");
        default: return Tr(L"正在加载...", L"Loading...");
        }
    }

    std::string FormatPreviewLoadFailure(const mimage::image::LoadFailure& failure) {
        using mimage::image::LoadError;
        std::string reason;
        switch (failure.kind) {
        case LoadError::None:
        case LoadError::Cancelled:
            return {};
        case LoadError::Timeout:
            reason = Tr("无法加载：加载超时，请重试或检查磁盘与图片文件", "Loading timed out. Retry or check the drive and file.");
            break;
        case LoadError::Missing:
            reason = Tr("无法加载：原文件不存在或所在磁盘未连接", "Original file missing or drive disconnected.");
            break;
        case LoadError::Access:
            reason = Tr("无法加载：无法读取文件（权限不足或被占用）", "Cannot read the file. Check permissions or whether the file is in use.");
            break;
        case LoadError::Empty:
            reason = Tr("无法加载：文件为空或已损坏，无法解码", "The file is empty or damaged and cannot be decoded.");
            break;
        case LoadError::Changed:
            reason = Tr("无法加载：图片在加载过程中发生变化，请重新加载", "The image changed while loading. Reload to try again.");
            break;
        case LoadError::Decode:
            reason = Tr("无法加载：文件损坏、解码错位或缺少对应格式解码器", "The image may be damaged or a decoder may be missing.");
            break;
        case LoadError::Cache:
            reason = Tr("无法加载：缓存写入失败（请检查磁盘空间和目录权限）", "Could not write to the cache. Check free space and permissions.");
            break;
        default:
            reason = Tr("无法加载：图片加载发生异常", "Could not load the image.");
            break;
        }
        if (!failure.stage.empty()) {
            reason += " [" + mimage::ui::LoadFailureText(failure.stage) + "]";
        }
        if (!failure.detail.empty()) {
            reason += Tr("\n原因详情：", "\nDetails: ") + mimage::ui::LoadFailureText(failure.detail);
        }
        return reason;
    }

    std::string FileExtensionText(const std::string& filePath) {
        if (filePath.empty()) {
            return Tr("未知类型", "Unknown type");
        }

        auto extension = fs::path(filePath).extension().string();
        if (extension.empty()) {
            return Tr("未知类型", "Unknown type");
        }

        std::transform(extension.begin(), extension.end(), extension.begin(),
            [](unsigned char ch) { return static_cast<char>(std::toupper(ch)); });
        return extension.substr(extension[0] == '.' ? 1 : 0) + Tr(" 文件", " file");
    }

    std::string FileSizeText(int64_t bytes) {
        constexpr double kb = 1024.0;
        constexpr double mb = kb * 1024.0;
        constexpr double gb = mb * 1024.0;

        if (bytes <= 0) {
            return Tr("未知大小", "Unknown size");
        }

        if (bytes >= static_cast<int64_t>(gb)) {
            return std::format("{:.2f} GB", bytes / gb);
        }
        if (bytes >= static_cast<int64_t>(mb)) {
            return std::format("{:.1f} MB", bytes / mb);
        }
        if (bytes >= static_cast<int64_t>(kb)) {
            return std::format("{:.1f} KB", bytes / kb);
        }
        return std::to_string(bytes) + " B";
    }
}

void PreviewPage::ApplyLanguage() {
    using winrt::Microsoft::UI::Xaml::Automation::AutomationProperties;
    Language(Tr(L"zh-CN", L"en-US"));
    ToolTipService::SetToolTip(BackButton(), winrt::box_value(Tr(L"返回画廊 (Esc / Space)", L"Back to gallery (Esc / Space)")));
    BackLabel().Text(Tr(L"返回", L"Back"));
    ToolTipService::SetToolTip(ZoomOutButton(), winrt::box_value(Tr(L"缩小", L"Zoom out")));
    AutomationProperties::SetName(ZoomOutButton(), Tr(L"缩小", L"Zoom out"));
    ToolTipService::SetToolTip(ZoomResetButton(), winrt::box_value(Tr(L"重置为 100%", L"Reset to 100%")));
    AutomationProperties::SetName(ZoomResetButton(), Tr(L"重置缩放为 100%", L"Reset zoom to 100%"));
    ToolTipService::SetToolTip(ZoomInButton(), winrt::box_value(Tr(L"放大", L"Zoom in")));
    AutomationProperties::SetName(ZoomInButton(), Tr(L"放大", L"Zoom in"));
    ToolTipService::SetToolTip(FavoriteButton(), winrt::box_value(Tr(L"收藏 (F)", L"Toggle favorite (F)")));
    AutomationProperties::SetName(FavoriteButton(), Tr(L"收藏", L"Favorite"));
    ToolTipService::SetToolTip(InfoButton(), winrt::box_value(Tr(L"切换右侧检查器 (I)", L"Toggle details (I)")));
    AutomationProperties::SetName(InfoButton(), Tr(L"切换信息面板", L"Toggle details"));
    ToolTipService::SetToolTip(MoreButton(), winrt::box_value(Tr(L"更多操作", L"More actions")));
    AutomationProperties::SetName(MoreButton(), Tr(L"更多操作", L"More actions"));
    OpenFileMenuItem().Text(Tr(L"打开文件", L"Open file"));
    ShowInFileExplorerMenuItem().Text(Tr(L"在资源管理器中定位", L"Show in File Explorer"));
    CopyItem().Text(Tr(L"复制完整路径", L"Copy full path"));
    CopyFilenameMenuItem().Text(Tr(L"复制文件名", L"Copy filename"));
    ToggleDetailsMenuItem().Text(Tr(L"显示/隐藏信息栏", L"Toggle details"));
    DeleteItem().Text(Tr(L"从索引移除", L"Remove from library"));
    LoadingStatusText().Text(Tr(L"正在加载…", L"Loading…"));
    ReloadButton().Content(winrt::box_value(Tr(L"重新加载", L"Reload")));
    ToolTipService::SetToolTip(PrevButton(), winrt::box_value(Tr(L"上一张 (←)", L"Previous (←)")));
    AutomationProperties::SetName(PrevButton(), Tr(L"上一张", L"Previous"));
    ToolTipService::SetToolTip(NextButton(), winrt::box_value(Tr(L"下一张 (→)", L"Next (→)")));
    AutomationProperties::SetName(NextButton(), Tr(L"下一张", L"Next"));
    PhotoPropertiesLabel().Text(Tr(L"图像属性", L"Photo properties"));
    DetailsAndExifLabel().Text(Tr(L"基本信息与 EXIF", L"Details and EXIF"));
    SizeLabel().Text(Tr(L"尺寸", L"Size"));
    FileSizeLabel().Text(Tr(L"文件大小", L"File size"));
    FormatLabel().Text(Tr(L"格式", L"Format"));
    TakenLabel().Text(Tr(L"拍摄时间", L"Taken"));
    ModifiedLabel().Text(Tr(L"修改时间", L"Modified"));
    CameraLabel().Text(Tr(L"相机", L"Camera"));
    LensLabel().Text(Tr(L"镜头", L"Lens"));
    ExposureLabel().Text(Tr(L"曝光参数", L"Exposure"));
    ApertureLabel().Text(Tr(L"光圈", L"Aperture"));
    LocationLabel().Text(Tr(L"地点", L"Location"));
    PathLabel().Text(Tr(L"路径", L"Path"));
    TagsLabel().Text(Tr(L"标签", L"Tags"));
    PreviewNoTagsText().Text(Tr(L"暂无标签", L"No tags"));
}

// 构造函数：初始化组件并设置侧边信息面板的初始状态为隐藏
PreviewPage::PreviewPage() {
    InitializeComponent();
    ApplyLanguage();
    mimage::ui::BindToolbarFeedback({BackButton(), ZoomOutButton(), ZoomResetButton(), ZoomInButton(),
                                     FavoriteButton(), InfoButton(), MoreButton()});

    // Info panel starts hidden
    InfoPanel().Visibility(Visibility::Collapsed);
    InfoPanelColumn().Width(GridLengthHelper::FromPixels(0));
    m_originalLoadTimer = DispatcherTimer();
    m_originalLoadTimer.Interval(PreviewOriginalIdleDelay);
    m_originalLoadTimer.Tick([this](IInspectable const&, IInspectable const&) {
        m_originalLoadTimer.Stop();
        LoadOriginalForGeneration(m_pendingOriginalGeneration);
    });
    m_loadingDotsTimer = DispatcherTimer();
    m_loadingDotsTimer.Interval(std::chrono::milliseconds(400));
    m_loadingDotsTimer.Tick([this](IInspectable const&, IInspectable const&) {
        if (LoadingStatusPanel().Visibility() != Visibility::Visible) {
            m_loadingDotsTimer.Stop();
            return;
        }
        m_loadingDotsStep = (m_loadingDotsStep + 1) % 3;
        LoadingStatusText().Text(PreviewLoadingDotsText(m_loadingDotsStep));
    });
    m_loadWatchdog = DispatcherTimer();
    m_loadWatchdog.Interval(std::chrono::seconds(30));
    m_tileDebounceTimer = DispatcherTimer();
    m_tileDebounceTimer.Interval(std::chrono::milliseconds(60));
    m_tileDebounceTimer.Tick([this](IInspectable const&, IInspectable const&) {
        m_tileDebounceTimer.Stop();
        RequestTileOverlay();
    });
    m_loadWatchdog.Tick([this](IInspectable const&, IInspectable const&) {
        m_loadWatchdog.Stop();
        m_originalLoadTimer.Stop();
        // Ignore late completion and retain any already readable lower layer.
        m_activeImageLoadGeneration->store(++m_imageLoadGeneration, std::memory_order_release);
        if (m_previewRequest) m_previewRequest->Cancel();
        m_originalLoadStarted = m_previewTierLoadStarted = false;
        m_rawPreviewLoadStarted = m_rawHighQualityStarted = false;
        if (PreviewPlaceholderImage().Source()) {
            PreviewImage().Source(PreviewPlaceholderImage().Source());
            PreviewImage().Opacity(1.0);
            PreviewPlaceholderImage().Source(nullptr);
        }
        StopLoadingIndicator();
        // If a preview or image is already visible, do not alarm the user with a timeout banner.
        if (PreviewImage().Source() && PreviewImage().Opacity() > 0.0) {
            mimage::core::DiagnosticLog::Write(
                "PREVIEW",
                "Watchdog fired but preview is already visible image=" +
                std::to_string(m_currentImageId) + "; retaining preview without failure banner");
            return;
        }
        ShowLoadFailure({ mimage::image::LoadError::Timeout, Tr("预览加载", "Load preview"), 0,
            Tr("30 秒内未完成；已有预览会保留，底层磁盘或解码调用可能仍在退出", "Timed out after 30 seconds. The existing preview will stay visible while disk or decoder operations finish.") });
    });
    SubscribeThumbnailNotifications();
    Loaded([this](IInspectable const&, RoutedEventArgs const&) {
        m_pageActive = true;
        SubscribeThumbnailNotifications();
        if (m_resumePreviewOnLoad && !m_imageList.empty()) UpdateDisplay();
    });
    Unloaded([this](IInspectable const&, RoutedEventArgs const&) {
        m_pageActive = false;
        m_resumePreviewOnLoad = true;
        m_originalLoadTimer.Stop();
        m_loadWatchdog.Stop();
        if (m_loadingDotsTimer) m_loadingDotsTimer.Stop();
        m_activeImageLoadGeneration->store(++m_imageLoadGeneration, std::memory_order_release);
        m_activePreviewImageId->store(-1, std::memory_order_release);
        if (m_previewRequest) m_previewRequest->Cancel();
        UnsubscribeThumbnailNotifications();
        m_decodedBitmapLru.Clear();
        if (m_tileDebounceTimer) m_tileDebounceTimer.Stop();
        ClearTileOverlay();
    });
    UpdatePreviewContentSize();
    UpdateZoomText();
    ActualThemeChanged([weakThis = get_weak()](FrameworkElement const&, IInspectable const&) {
        if (auto self = weakThis.get()) {
            mimage::ui::ApplyThemeAccentButtonState(*self, self->InfoButton(), self->m_infoVisible, true);
            if (auto favBtn = self->FavoriteButton()) {
                const bool isFavorite = self->m_currentIndex < self->m_imageList.size() &&
                    self->m_imageList[self->m_currentIndex].favorite;
                if (isFavorite) {
                    if (auto brush = mimage::ui::LookupThemeBrush(*self, L"EagleFavoriteBrush")) {
                        favBtn.Foreground(brush);
                    }
                } else {
                    favBtn.ClearValue(Control::ForegroundProperty());
                }
            }
        }
    });
}

PreviewPage::~PreviewPage() {
    m_pageActive = false;
    if (m_originalLoadTimer) m_originalLoadTimer.Stop();
    if (m_loadWatchdog) m_loadWatchdog.Stop();
    if (m_loadingDotsTimer) m_loadingDotsTimer.Stop();
    m_activeImageLoadGeneration->fetch_add(1, std::memory_order_acq_rel);
    m_activePreviewImageId->store(-1, std::memory_order_release);
    if (m_previewRequest) m_previewRequest->Cancel();
    UnsubscribeThumbnailNotifications();
    m_decodedBitmapLru.Clear();
    if (m_tileDebounceTimer) m_tileDebounceTimer.Stop();
    ClearTileOverlay();
}

void PreviewPage::SubscribeThumbnailNotifications() {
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
    m_thumbnailSubscriptionToken =
        mimage::core::PhotoManager::Instance().AddThumbnailGeneratedCallback(
            [weakThis = get_weak(), dispatcher](
                int64_t imageId,
                const std::string& thumbnailPath) {
                dispatcher.TryEnqueue(
                    [weakThis, imageId, thumbnailPath]() {
                        try {
                            auto strong = weakThis.get();
                            if (!strong || !strong->m_pageActive) {
                                return;
                            }
                            strong->OnThumbnailGenerated(imageId, thumbnailPath);
                        } catch (...) {}
                    });
            });
}

void PreviewPage::UnsubscribeThumbnailNotifications() {
    if (m_thumbnailSubscriptionToken == 0) {
        return;
    }
    mimage::core::PhotoManager::Instance().RemoveThumbnailGeneratedCallback(
        m_thumbnailSubscriptionToken);
    m_thumbnailSubscriptionToken = 0;
}

// 静态方法：设置从其他页面传递过来的导航上下文数据（图片集合和初始选中图片路径），供本页面使用
void PreviewPage::SetNavigationContext(
    std::vector<mimage::models::ImageItem> images,
    const std::string& selectedPath) {

    std::lock_guard<std::mutex> lock(g_navigationContextMutex);
    g_navigationImages = std::move(images);
    g_navigationSelectedPath = selectedPath;
}

// 响应页面导航事件，从导航参数中读取初始要加载的图像路径并触发加载逻辑
void PreviewPage::OnNavigatedTo(NavigationEventArgs const& e) {
    winrt::hstring param;
    try {
        param = winrt::unbox_value<winrt::hstring>(e.Parameter());
    }
    catch (...) {
        mimage::core::DiagnosticLog::Write(
            "PREVIEW",
            "navigation skipped invalid parameter");
        return;
    }

    auto filePath = winrt::to_string(param);
    if (filePath.empty()) {
        mimage::core::DiagnosticLog::Write(
            "PREVIEW",
            "navigation skipped empty path");
        return;
    }

    NavigateToImage(filePath);
    DispatcherQueue().TryEnqueue([weakThis = get_weak()] {
        if (auto self = weakThis.get()) {
            self->Focus(FocusState::Programmatic);
        }
    });
}

void PreviewPage::NavigateToImage(const std::string& filePath) {
    LoadPreviewWindowForPath(filePath);
    UpdateDisplay();
    PopulateFilmstrip();
}

void PreviewPage::LoadPreviewWindowForPath(const std::string& filePath) {
    if (LoadNavigationContextForPath(filePath)) {
        return;
    }

    auto& pm = mimage::core::PhotoManager::Instance();
    m_totalImageCount = pm.GetImageCount();
    m_windowOffset = 0;
    m_currentIndex = 0;
    m_currentImageId = -1;
    m_imageList.clear();

    int position = pm.GetImagePositionByPath(filePath, false);
    if (position < 0) {
        if (auto item = pm.GetImageByPath(filePath)) {
            m_imageList.push_back(*item);
            m_currentImageId = item->id;
            m_totalImageCount = std::max(1, m_totalImageCount);
            return;
        }

        LoadPreviewWindowAtAbsoluteIndex(0);
        return;
    }

    LoadPreviewWindowAtAbsoluteIndex(position);
    for (size_t i = 0; i < m_imageList.size(); ++i) {
        if (m_imageList[i].filePath == filePath || m_imageList[i].thumbnailPath == filePath) {
            m_currentIndex = i;
            m_currentImageId = m_imageList[i].id;
            break;
        }
    }
}

bool PreviewPage::LoadNavigationContextForPath(const std::string& filePath) {
    std::vector<mimage::models::ImageItem> contextImages;
    {
        std::lock_guard<std::mutex> lock(g_navigationContextMutex);
        if (g_navigationSelectedPath != filePath || g_navigationImages.empty()) {
            return false;
        }
        contextImages = std::move(g_navigationImages);
        g_navigationImages.clear();
        g_navigationSelectedPath.clear();
    }

    auto found = std::find_if(
        contextImages.begin(),
        contextImages.end(),
        [&filePath](auto const& image) {
            return image.filePath == filePath || image.thumbnailPath == filePath;
        });
    if (found == contextImages.end()) {
        return false;
    }

    int absoluteIndex = static_cast<int>(std::distance(contextImages.begin(), found));
    m_navigationImageList = std::move(contextImages);
    m_hasNavigationContext = true;
    m_totalImageCount = static_cast<int>(m_navigationImageList.size());
    int offset = std::max(0, absoluteIndex - PreviewWindowRadius);
    if (offset + PreviewWindowSize > m_totalImageCount) {
        offset = std::max(0, m_totalImageCount - PreviewWindowSize);
    }
    int count = std::min(PreviewWindowSize, m_totalImageCount - offset);
    m_imageList.assign(
        m_navigationImageList.begin() + offset,
        m_navigationImageList.begin() + offset + count);
    m_windowOffset = offset;
    m_currentIndex = static_cast<size_t>(absoluteIndex - offset);
    m_currentImageId = m_imageList[m_currentIndex].id;

    mimage::core::DiagnosticLog::Write(
        "PREVIEW",
        "use navigation context selectedImage=" + std::to_string(m_currentImageId) +
        " count=" + std::to_string(m_imageList.size()) +
        " path=" + filePath);
    return true;
}

void PreviewPage::LoadPreviewWindowAtAbsoluteIndex(int absoluteIndex) {
    if (m_hasNavigationContext) {
        m_totalImageCount = static_cast<int>(m_navigationImageList.size());
        if (m_totalImageCount <= 0) {
            m_imageList.clear();
            m_windowOffset = 0;
            m_currentIndex = 0;
            m_currentImageId = -1;
            return;
        }

        absoluteIndex = std::clamp(absoluteIndex, 0, m_totalImageCount - 1);
        int offset = std::max(0, absoluteIndex - PreviewWindowRadius);
        if (offset + PreviewWindowSize > m_totalImageCount) {
            offset = std::max(0, m_totalImageCount - PreviewWindowSize);
        }
        int count = std::min(PreviewWindowSize, m_totalImageCount - offset);
        m_imageList.assign(
            m_navigationImageList.begin() + offset,
            m_navigationImageList.begin() + offset + count);
        m_windowOffset = offset;
        m_currentIndex = static_cast<size_t>(absoluteIndex - offset);
        m_currentImageId = m_imageList[m_currentIndex].id;
        return;
    }

    auto& pm = mimage::core::PhotoManager::Instance();
    m_totalImageCount = pm.GetImageCount();
    if (m_totalImageCount <= 0) {
        m_imageList.clear();
        m_windowOffset = 0;
        m_currentIndex = 0;
        m_currentImageId = -1;
        return;
    }

    absoluteIndex = std::clamp(absoluteIndex, 0, m_totalImageCount - 1);
    int offset = std::max(0, absoluteIndex - PreviewWindowRadius);
    if (offset + PreviewWindowSize > m_totalImageCount) {
        offset = std::max(0, m_totalImageCount - PreviewWindowSize);
    }

    m_imageList = pm.GetImages(PreviewWindowSize, offset, false);
    m_windowOffset = offset;
    if (m_imageList.empty()) {
        m_currentIndex = 0;
        m_currentImageId = -1;
        return;
    }

    auto localIndex = absoluteIndex - m_windowOffset;
    m_currentIndex = static_cast<size_t>(std::clamp(localIndex, 0, static_cast<int>(m_imageList.size()) - 1));
    m_currentImageId = m_imageList[m_currentIndex].id;
}

int PreviewPage::CurrentAbsoluteIndex() const {
    return m_windowOffset + static_cast<int>(m_currentIndex);
}

// 核心渲染逻辑：根据当前选中索引加载并显示高清大图，同时更新底部胶片带、导航按钮和右侧属性面板状态
void PreviewPage::UpdateDisplay(bool forceRegenerate) {
    if (m_currentIndex >= m_imageList.size()) return;
    m_forcePreviewRegeneration = forceRegenerate;
    m_resumePreviewOnLoad = false;
    if (m_previewRequest) m_previewRequest->Cancel();
    ShowLoadFailure({});
    StartLoadingIndicator();
    StartLoadWatchdog();

    auto& img = m_imageList[m_currentIndex];
    m_currentImageId = img.id;
    m_activePreviewImageId->store(img.id, std::memory_order_release);
    ScheduleFilmstripThumbnailRequests();
    uint64_t loadGeneration = ++m_imageLoadGeneration;
    m_activeImageLoadGeneration->store(
        loadGeneration,
        std::memory_order_release);
    m_originalLoadTimer.Stop();
    m_pendingOriginalGeneration = loadGeneration;
    m_originalLoadStarted = false;
    m_originalReady = false;
    m_previewTierLoadStarted = false;
    m_currentIsRaw = mimage::image::formats::IsRawPath(img.filePath);
    m_rawPreviewLoadStarted = false;
    m_rawHighQualityStarted = false;
    ClearTileOverlay();

    // OPT-19: 检查解码位图内存字节预算 LRU 缓存池 (0ms 瞬时命中上屏)
    bool isCachedFullRes = false;
    winrt::Microsoft::UI::Xaml::Media::Imaging::BitmapImage cachedBmp = nullptr;
    if (!m_forcePreviewRegeneration) {
        cachedBmp = m_decodedBitmapLru.Get(img.id, &isCachedFullRes);
    }

    if (cachedBmp) {
        m_loadWatchdog.Stop();
        StopLoadingIndicator();
        PreviewImage().Source(cachedBmp);
        PreviewImage().Opacity(1.0);
        PreviewPlaceholderImage().Source(nullptr);
        ShowLoadFailure({});
        m_originalReady = isCachedFullRes;
        m_previewTierLoadStarted = true;
        mimage::core::DiagnosticLog::Write(
            "PREVIEW",
            "memory LRU hit image=" + std::to_string(img.id) +
            " fullRes=" + std::to_string(isCachedFullRes) +
            " cacheBytes=" + std::to_string(m_decodedBitmapLru.TotalBytes()));
        PrefetchAdjacentPreviews(loadGeneration);
        if (!isCachedFullRes) {
            if (m_currentIsRaw) {
                ScheduleRawPreviewLoad(loadGeneration, true);
            } else {
                ScheduleOriginalLoad(loadGeneration, false);
            }
        }
    } else {
        PreviewImage().Opacity(0.0);
        PreviewImage().Source(nullptr);
        PreviewPlaceholderImage().Source(nullptr);

        try {
            bool hasThumbnail = HasThumbnailPath(img);

            BitmapImage fastPreview;
            fastPreview.ImageOpened([weakThis = get_weak(), loadGeneration](
                IInspectable const&,
                RoutedEventArgs const&) {
                if (auto self = weakThis.get()) {
                    if (self->m_imageLoadGeneration == loadGeneration) {
                        self->SchedulePreviewTierLoad(loadGeneration);
                    }
                }
            });
            fastPreview.ImageFailed([weakThis = get_weak(), loadGeneration](
                IInspectable const&,
                ExceptionRoutedEventArgs const&) {
                if (auto self = weakThis.get()) {
                    if (self->m_imageLoadGeneration == loadGeneration) {
                        self->SchedulePreviewTierLoad(loadGeneration);
                    }
                }
            });
            if (hasThumbnail) {
                fastPreview.UriSource(Uri(mimage::core::ToFileUri(img.thumbnailPath)));
            } else {
                SchedulePreviewTierLoad(loadGeneration);
            }
            if (hasThumbnail) {
                PreviewPlaceholderImage().Source(fastPreview);
            }
        } catch (...) {
            PreviewImage().Opacity(0.0);
            PreviewImage().Source(nullptr);
            SchedulePreviewTierLoad(loadGeneration);
        }
    }
    UpdatePreviewContentSize();
    ResetZoom();

    // Update filename
    FileNameText().Text(winrt::to_hstring(img.filename));

    // Update counter
    auto absoluteIndex = CurrentAbsoluteIndex();
    auto counter = std::to_wstring(static_cast<int64_t>(absoluteIndex) + 1) +
        L" / " + std::to_wstring(m_totalImageCount);
    ImageCounter().Text(counter);

    // Update favorite button color
    if (img.favorite) {
        if (auto brush = mimage::ui::LookupThemeBrush(*this, L"EagleFavoriteBrush")) {
            FavoriteButton().Foreground(brush);
        }
    } else {
        FavoriteButton().ClearValue(Control::ForegroundProperty());
    }

    // Update prev/next button visibility
    PrevButton().IsEnabled(m_currentIndex > 0 || m_windowOffset > 0);
    NextButton().IsEnabled(m_currentIndex + 1 < m_imageList.size() || CurrentAbsoluteIndex() + 1 < m_totalImageCount);

    // Update info panel if visible
    if (m_infoVisible) {
        UpdateInfoPanel();
    }
}

void PreviewPage::StartLoadingIndicator() {
    m_loadingDotsStep = 0;
    LoadingStatusText().Text(PreviewLoadingDotsText(m_loadingDotsStep));
    LoadingStatusPanel().Visibility(Visibility::Visible);
    if (m_loadingDotsTimer && !m_loadingDotsTimer.IsEnabled()) {
        m_loadingDotsTimer.Start();
    }
}

void PreviewPage::StopLoadingIndicator() {
    if (m_loadingDotsTimer) {
        m_loadingDotsTimer.Stop();
    }
    LoadingStatusPanel().Visibility(Visibility::Collapsed);
}

void PreviewPage::ShowLoadFailure(const mimage::image::LoadFailure& failure) {
    m_loadFailure = failure;
    const bool hasFailure = failure && !failure.IsCancelled();
    if (hasFailure) {
        m_loadWatchdog.Stop();
        StopLoadingIndicator();
    }
    LoadFailureText().Text(winrt::to_hstring(hasFailure ? FormatPreviewLoadFailure(failure) : std::string{}));
    LoadFailurePanel().Visibility(hasFailure ? Visibility::Visible : Visibility::Collapsed);
    if (hasFailure) mimage::core::DiagnosticLog::Write("PREVIEW",
        "image=" + std::to_string(m_currentImageId) + " " + failure.Message());
}

void PreviewPage::StartLoadWatchdog() {
    m_loadWatchdog.Stop();
    m_loadWatchdog.Start();
}

void PreviewPage::RevealPreviewImage() {
    StopLoadingIndicator();
    const bool hadPlaceholder = PreviewPlaceholderImage().Source() != nullptr;
    PreviewImage().Opacity(1.0);
    PreviewPlaceholderImage().Source(nullptr);
    try {
        if (hadPlaceholder && winrt::Windows::UI::ViewManagement::UISettings().AnimationsEnabled()) {
            auto visual = winrt::Microsoft::UI::Xaml::Hosting::ElementCompositionPreview::GetElementVisual(PreviewImage());
            auto compositor = visual.Compositor();
            auto easing = compositor.CreateCubicBezierEasingFunction({ 0.22f, 1.0f }, { 0.36f, 1.0f });
            auto fadeAnim = compositor.CreateScalarKeyFrameAnimation();
            fadeAnim.InsertKeyFrame(0.0f, 0.0f);
            fadeAnim.InsertKeyFrame(1.0f, 1.0f, easing);
            fadeAnim.Duration(std::chrono::milliseconds(160));
            visual.StartAnimation(L"Opacity", fadeAnim);
        }
    } catch (...) {
    }
}

void PreviewPage::OnRetryImageClick(IInspectable const&, RoutedEventArgs const&) {
    UpdateDisplay(true);
}

void PreviewPage::SubmitPreviewTask(uint64_t generation, std::function<void()> task) {
    if (m_previewRequest) m_previewRequest->Cancel();
    auto request = std::make_shared<mimage::core::TimelineRequestContext>();
    request->generation = generation;
    m_previewRequest = request;
    auto dispatcher = DispatcherQueue();
    auto weakThis = get_weak();
    // Only arm the 30s timeout watchdog if nothing is currently visible on screen.
    // If a lower-tier/fast preview is already visible, background enhancement must not trigger a user timeout error.
    if (!PreviewImage().Source() || PreviewImage().Opacity() <= 0.0) {
        StartLoadWatchdog();
    }
    m_previewWorker.Submit(request, [task = std::move(task)] {
        // SCHED-04: Elevate both OS thread priority and SourceIoGate priority for interactive preview
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
        mimage::image::SourceIoGate::ScopedPriority ioPriority(mimage::image::SourceIoPriority::CriticalPreview);
        mimage::image::ImagingApartment apartment;
        task();
    }, [dispatcher, weakThis, request] {
        mimage::image::LoadFailure failure{ mimage::image::LoadError::Unexpected, Tr("预览任务", "Preview task"), 0, {} };
        try { throw; }
        catch (const std::exception& error) { failure.detail = error.what(); }
        catch (...) {}
        dispatcher.TryEnqueue([weakThis, request, failure] {
            auto self = weakThis.get();
            if (!self || request->IsCancelled() || self->m_imageLoadGeneration != request->generation) return;
            self->m_previewTierLoadStarted = false;
            self->m_rawPreviewLoadStarted = false;
            self->m_rawHighQualityStarted = false;
            if (self->PreviewImage().Source() && self->PreviewImage().Opacity() > 0.0) {
                mimage::core::DiagnosticLog::Write("PREVIEW", "preview task failed in background; keeping visible preview: " + failure.Message());
                return;
            }
            self->ShowLoadFailure(failure);
        });
    });
}

void PreviewPage::ScheduleOriginalLoad(
    uint64_t loadGeneration,
    bool immediate) {

    if (loadGeneration == m_imageLoadGeneration && m_currentIsRaw) {
        ScheduleRawPreviewLoad(
            loadGeneration,
            immediate && m_zoomFactor > PreviewMinZoom + 0.01f);
        return;
    }

    if (loadGeneration != m_imageLoadGeneration ||
        m_originalLoadStarted ||
        m_originalReady) {
        return;
    }

    m_pendingOriginalGeneration = loadGeneration;
    m_originalLoadTimer.Stop();
    if (immediate) {
        LoadOriginalForGeneration(loadGeneration);
    }
    else {
        m_originalLoadTimer.Start();
    }
}

void PreviewPage::LoadOriginalForGeneration(uint64_t loadGeneration) {
    if (loadGeneration != m_imageLoadGeneration ||
        m_originalLoadStarted ||
        m_originalReady ||
        m_currentIndex >= m_imageList.size()) {
        return;
    }

    auto& currentItem = m_imageList[m_currentIndex];
    auto filePathW = winrt::to_hstring(currentItem.filePath);

    // OPT-23: 若元数据尺寸缺失，轻量读取文件头元数据 (< 0.1ms)
    if (currentItem.width <= 0 || currentItem.height <= 0) {
        int w = 0, h = 0, orient = 1;
        if (mimage::image::ImageDecoder::ProbeDimensions(std::wstring(filePathW.c_str()), w, h, orient)) {
            currentItem.width = w;
            currentItem.height = h;
            currentItem.orientation = orient;
        }
    }
    if (currentItem.width > 0 && currentItem.height > 0) {
        if (auto dimFailure = mimage::image::ValidateImageDimensions(
                static_cast<uint64_t>(currentItem.width),
                static_cast<uint64_t>(currentItem.height),
                Tr("预览尺寸校验", "Validate preview size"))) {
            ShowLoadFailure(dimFailure);
            PreviewImage().Opacity(0.0);
            PreviewImage().Source(nullptr);
            return;
        }
    }

    bool isUltraHighRes = mimage::image::IsUltraHighResolution(currentItem.width, currentItem.height);

    m_originalLoadStarted = true;
    StartLoadWatchdog();
    try {
        auto imageUri = Uri(mimage::core::ToFileUri(currentItem.filePath));
        BitmapImage fullResolution;
        if (m_forcePreviewRegeneration) fullResolution.CreateOptions(BitmapCreateOptions::IgnoreImageCache);

        // OPT-23: 超高像素 (>= 8192px 或 >= 50MP) 图片将基础全景层封顶至 4096px，
        // 彻底杜绝 400MB+ 显存分配及 Direct3D 纹理尺寸超限 (> 16384px) 崩溃
        if (isUltraHighRes) {
            if (currentItem.width >= currentItem.height) {
                fullResolution.DecodePixelWidth(mimage::image::UltraHighResBaseDecodeSize);
            } else {
                fullResolution.DecodePixelHeight(mimage::image::UltraHighResBaseDecodeSize);
            }
        }

        fullResolution.ImageOpened([weakThis = get_weak(), loadGeneration, isUltraHighRes](
            IInspectable const& sender,
            RoutedEventArgs const&) {
            if (auto self = weakThis.get()) {
                if (self->m_imageLoadGeneration != loadGeneration) {
                    return;
                }
                self->ShowLoadFailure({});
                self->m_loadWatchdog.Stop();
                self->m_originalReady = true;
                self->RevealPreviewImage();
                if (auto bmp = sender.try_as<BitmapImage>()) {
                    size_t estBytes = std::max<size_t>(2048 * 2048 * 4, static_cast<size_t>(bmp.PixelWidth()) * static_cast<size_t>(bmp.PixelHeight()) * 4);
                    self->m_decodedBitmapLru.Put(self->m_currentImageId, bmp, estBytes, !isUltraHighRes, self->m_currentImageId);
                }
                if (isUltraHighRes && self->m_zoomFactor > 1.25f) {
                    self->ScheduleTileOverlayUpdate();
                }
                mimage::core::DiagnosticLog::Write(
                    "PREVIEW",
                    "original ready image=" +
                        std::to_string(self->m_currentImageId) +
                        " isUltraHighRes=" + std::to_string(isUltraHighRes));
            }
        });
        fullResolution.ImageFailed([weakThis = get_weak(), loadGeneration](
            IInspectable const&,
            ExceptionRoutedEventArgs const& error) {
            if (auto self = weakThis.get()) {
                if (self->m_imageLoadGeneration != loadGeneration) {
                    return;
                }
                self->m_originalLoadStarted = false;
                if (self->PreviewPlaceholderImage().Source()) {
                    self->PreviewImage().Source(self->PreviewPlaceholderImage().Source());
                    self->PreviewImage().Opacity(1.0);
                    self->PreviewPlaceholderImage().Source(nullptr);
                    mimage::core::DiagnosticLog::Write(
                        "PREVIEW",
                        "original failed; restored placeholder layer image=" +
                            std::to_string(self->m_currentImageId));
                    return;
                }
                auto failure = self->m_loadFailure;
                using mimage::image::LoadError;
                if (failure.kind != LoadError::Missing && failure.kind != LoadError::Access &&
                    failure.kind != LoadError::Empty && failure.kind != LoadError::Changed && failure.kind != LoadError::Timeout)
                    failure = { LoadError::Decode, "Original bitmap", 0, winrt::to_string(error.ErrorMessage()) };
                self->ShowLoadFailure(failure);
                self->PreviewImage().Opacity(0.0);
                self->PreviewImage().Source(nullptr);
                mimage::core::DiagnosticLog::Write(
                    "PREVIEW",
                    "original failed image=" +
                        std::to_string(self->m_currentImageId));
            }
        });
        if (PreviewImage().Source()) PreviewPlaceholderImage().Source(PreviewImage().Source());
        PreviewImage().Source(fullResolution);
        fullResolution.UriSource(imageUri);
    }
    catch (winrt::hresult_error const& error) {
        ShowLoadFailure(mimage::image::HresultFailure("Original URI", error.code().value));
        m_originalLoadStarted = false;
        PreviewImage().Opacity(0.0);
        PreviewImage().Source(nullptr);
    }
    catch (...) {
        ShowLoadFailure({ mimage::image::LoadError::Unexpected, "Original URI", 0, {} });
        m_originalLoadStarted = false;
        PreviewImage().Opacity(0.0);
        PreviewImage().Source(nullptr);
    }
}

void PreviewPage::SchedulePreviewTierLoad(uint64_t loadGeneration) {
    if (loadGeneration != m_imageLoadGeneration ||
        m_previewTierLoadStarted ||
        m_originalReady ||
        m_currentIndex >= m_imageList.size()) {
        return;
    }

    if (m_currentIsRaw) {
        ScheduleRawPreviewLoad(loadGeneration, false);
        return;
    }

    m_previewTierLoadStarted = true;
    const auto sourcePath = std::wstring(winrt::to_hstring(
        m_imageList[m_currentIndex].filePath));
    const bool forceRegenerate = m_forcePreviewRegeneration;
    auto activeGeneration = m_activeImageLoadGeneration;
    auto dispatcher = DispatcherQueue();
    auto weakThis = get_weak();
    SubmitPreviewTask(loadGeneration,
        [sourcePath, loadGeneration, forceRegenerate, activeGeneration, dispatcher, weakThis]() {
            auto shouldCancel = [activeGeneration, loadGeneration]() {
                return activeGeneration->load(std::memory_order_acquire) !=
                    loadGeneration;
            };
            auto cacheKey =
                mimage::image::ThumbnailGenerator::BuildCacheKey(
                    sourcePath,
                    PreviewFastMaxPixel);
            cacheKey.variant = mimage::image::MediaVariant::Preview;

            auto cacheDirectory =
                mimage::core::CacheManager::Instance().GetPreviewDir();
            auto previewPath =
                mimage::image::ThumbnailGenerator::GetCachePath(
                    cacheKey,
                    cacheDirectory);
            mimage::image::LoadFailure failure;
            std::error_code ec;
            if (forceRegenerate || !fs::is_regular_file(previewPath, ec) || ec) {
                previewPath =
                    mimage::image::ThumbnailGenerator::GeneratePreview(
                        cacheKey,
                        cacheDirectory,
                        shouldCancel, &failure);
            }
            if (shouldCancel()) {
                previewPath.clear();
            }
            // SCHED-02: Enqueue UI frame immediately; defer cache touch & prune to Low background task.
            if (!previewPath.empty()) {
                SchedulePreviewCacheMaintenanceAsync(previewPath);
            }

            dispatcher.TryEnqueue(
                [previewPath, failure, loadGeneration, forceRegenerate, weakThis]() {
                    auto self = weakThis.get();
                    if (!self ||
                        self->m_imageLoadGeneration != loadGeneration ||
                        previewPath.empty()) {
                        if (self &&
                            self->m_imageLoadGeneration == loadGeneration) {
                            self->m_previewTierLoadStarted = false;
                            self->m_loadFailure = failure;
                            self->ScheduleOriginalLoad(loadGeneration, true);
                        }
                        return;
                    }

                    try {
                        BitmapImage preview;
                        if (forceRegenerate) preview.CreateOptions(BitmapCreateOptions::IgnoreImageCache);
                        preview.ImageOpened(
                            [weakThis, loadGeneration](
                                IInspectable const& sender,
                                RoutedEventArgs const&) {
                                if (auto current = weakThis.get()) {
                                    if (current->m_imageLoadGeneration !=
                                        loadGeneration) {
                                        return;
                                    }
                                    current->ShowLoadFailure({});
                                    current->RevealPreviewImage();
                                    current->m_loadWatchdog.Stop();
                                    if (auto bmp = sender.try_as<BitmapImage>()) {
                                        size_t estBytes = std::max<size_t>(1024 * 1024, static_cast<size_t>(bmp.PixelWidth()) * static_cast<size_t>(bmp.PixelHeight()) * 4);
                                        current->m_decodedBitmapLru.Put(current->m_currentImageId, bmp, estBytes, false, current->m_currentImageId);
                                    }
                                    current->PrefetchAdjacentPreviews(loadGeneration);
                                    current->ScheduleOriginalLoad(
                                        loadGeneration,
                                        false);
                                    mimage::core::DiagnosticLog::Write(
                                        "PREVIEW",
                                        "preview tier ready image=" +
                                        std::to_string(current->m_currentImageId));
                                }
                            });
                        preview.ImageFailed(
                            [weakThis, loadGeneration](
                                IInspectable const&,
                                ExceptionRoutedEventArgs const& error) {
                                if (auto current = weakThis.get()) {
                                    if (current->m_imageLoadGeneration !=
                                        loadGeneration) {
                                        return;
                                    }
                                    current->m_previewTierLoadStarted = false;
                                    current->m_loadFailure = { mimage::image::LoadError::Decode, "Preview bitmap", 0, winrt::to_string(error.ErrorMessage()) };
                                    current->ScheduleOriginalLoad(
                                        loadGeneration,
                                        true);
                                }
                            });
                        self->PreviewImage().Source(preview);
                        preview.UriSource(Uri(
                            mimage::core::ToFileUri(
                                winrt::to_string(previewPath))));
                    } catch (winrt::hresult_error const& error) {
                        self->m_loadFailure = mimage::image::HresultFailure("Preview URI", error.code().value);
                        self->m_previewTierLoadStarted = false;
                        self->ScheduleOriginalLoad(loadGeneration, true);
                    }
                });
        });
}
// 更新右侧的属性详细信息面板，包括文件名、分辨率、大小、拍摄参数（EXIF）等信息
void PreviewPage::ScheduleRawPreviewLoad(
    uint64_t loadGeneration,
    bool highQuality) {

    if (loadGeneration != m_imageLoadGeneration ||
        !m_currentIsRaw ||
        m_currentIndex >= m_imageList.size()) {
        return;
    }
    if (highQuality ? m_rawHighQualityStarted : m_rawPreviewLoadStarted) {
        return;
    }

    if (highQuality) {
        m_rawHighQualityStarted = true;
    }
    else {
        m_rawPreviewLoadStarted = true;
    }

    const auto sourcePath = std::wstring(winrt::to_hstring(
        m_imageList[m_currentIndex].filePath));
    const bool forceRegenerate = m_forcePreviewRegeneration;
    auto activeGeneration = m_activeImageLoadGeneration;
    auto dispatcher = DispatcherQueue();
    auto weakThis = get_weak();
    auto requestedAt = std::chrono::steady_clock::now();
    SubmitPreviewTask(loadGeneration,
        [sourcePath,
         loadGeneration,
         highQuality,
         forceRegenerate,
         activeGeneration,
         dispatcher,
         weakThis,
         requestedAt]() {
            auto shouldCancel = [activeGeneration, loadGeneration]() {
                return activeGeneration->load(std::memory_order_acquire) !=
                    loadGeneration;
            };
            const int targetSize = highQuality ? 7680 : PreviewFastMaxPixel;
            auto cacheKey =
                mimage::image::ThumbnailGenerator::BuildCacheKey(
                    sourcePath,
                    targetSize);
            cacheKey.variant = highQuality
                ? mimage::image::MediaVariant::Original
                : mimage::image::MediaVariant::Preview;

            auto cacheDirectory =
                mimage::core::CacheManager::Instance().GetPreviewDir();
            auto previewPath =
                mimage::image::ThumbnailGenerator::GetCachePath(
                    cacheKey,
                    cacheDirectory);
            mimage::image::LoadFailure failure;
            std::error_code ec;
            if (forceRegenerate || !fs::is_regular_file(previewPath, ec) || ec) {
                previewPath =
                    mimage::image::ThumbnailGenerator::GenerateRawPreview(
                        cacheKey,
                        cacheDirectory,
                        highQuality,
                        shouldCancel, &failure);
            }
            if (shouldCancel()) {
                previewPath.clear();
            }
            // SCHED-02: Enqueue RAW preview UI frame immediately; defer cache touch & prune to Low background task.
            if (!previewPath.empty()) {
                SchedulePreviewCacheMaintenanceAsync(previewPath);
            }

            dispatcher.TryEnqueue(
                [previewPath, failure, loadGeneration, highQuality, forceRegenerate, weakThis, requestedAt]() {
                    auto self = weakThis.get();
                    if (!self ||
                        self->m_imageLoadGeneration != loadGeneration ||
                        previewPath.empty()) {
                        if (self &&
                            self->m_imageLoadGeneration == loadGeneration) {
                            if (highQuality) {
                                self->m_rawHighQualityStarted = false;
                            }
                            else {
                                self->m_rawPreviewLoadStarted = false;
                            }
                            if (!highQuality || !self->PreviewImage().Source() || self->PreviewImage().Opacity() <= 0.0) {
                                self->ShowLoadFailure(failure);
                            } else {
                                mimage::core::DiagnosticLog::Write(
                                    "PREVIEW",
                                    "raw high-quality generation failed; keeping fast-large preview image=" +
                                    std::to_string(self->m_currentImageId));
                            }
                        }
                        return;
                    }
                    if (!highQuality && self->m_originalReady) {
                        return;
                    }

                    try {
                        BitmapImage preview;
                        if (forceRegenerate) preview.CreateOptions(BitmapCreateOptions::IgnoreImageCache);
                        preview.ImageOpened(
                            [weakThis, loadGeneration, highQuality, requestedAt](
                                IInspectable const& sender,
                                RoutedEventArgs const&) {
                                if (auto current = weakThis.get()) {
                                    if (current->m_imageLoadGeneration !=
                                        loadGeneration) {
                                        return;
                                    }
                                    current->ShowLoadFailure({});
                                    current->RevealPreviewImage();
                                    current->m_loadWatchdog.Stop();
                                    if (auto bmp = sender.try_as<BitmapImage>()) {
                                        size_t estBytes = std::max<size_t>(1024 * 1024, static_cast<size_t>(bmp.PixelWidth()) * static_cast<size_t>(bmp.PixelHeight()) * 4);
                                        current->m_decodedBitmapLru.Put(current->m_currentImageId, bmp, estBytes, highQuality, current->m_currentImageId);
                                    }
                                    if (highQuality) {
                                        current->m_originalReady = true;
                                        current->PrefetchAdjacentPreviews(loadGeneration);
                                    }
                                    else {
                                        auto elapsedMs =
                                            std::chrono::duration_cast<std::chrono::milliseconds>(
                                                std::chrono::steady_clock::now() -
                                                requestedAt).count();
                                        auto metric = static_cast<uint64_t>(
                                            std::max<int64_t>(0, elapsedMs));
                                        mimage::core::PhotoManager::Instance()
                                            .RecordDngPreviewFirstPaintMs(metric);
                                        mimage::core::DiagnosticLog::Write(
                                            "METRIC",
                                            "dngPreviewFirstPaintMs=" +
                                            std::to_string(metric) +
                                            " image=" +
                                            std::to_string(current->m_currentImageId));
                                        current->ScheduleRawPreviewLoad(
                                            loadGeneration,
                                            true);
                                    }
                                    mimage::core::DiagnosticLog::Write(
                                        "PREVIEW",
                                        std::string(highQuality
                                            ? "raw high-quality ready image="
                                            : "raw fast-large ready image=") +
                                        std::to_string(current->m_currentImageId));
                                }
                            });
                        preview.ImageFailed(
                            [weakThis, loadGeneration, highQuality](
                                IInspectable const&,
                                ExceptionRoutedEventArgs const& error) {
                                if (auto current = weakThis.get()) {
                                    if (current->m_imageLoadGeneration !=
                                        loadGeneration) {
                                        return;
                                    }
                                    if (highQuality) {
                                        current->m_rawHighQualityStarted = false;
                                        if (current->PreviewImage().Source() && current->PreviewImage().Opacity() > 0.0) {
                                            mimage::core::DiagnosticLog::Write(
                                                "PREVIEW",
                                                "raw high-quality bitmap failed; keeping fast-large preview image=" +
                                                std::to_string(current->m_currentImageId));
                                            return;
                                        }
                                    }
                                    else {
                                        current->m_rawPreviewLoadStarted = false;
                                    }
                                    current->PreviewImage().Source(nullptr);
                                    current->PreviewImage().Opacity(0.0);
                                    current->ShowLoadFailure({ mimage::image::LoadError::Decode, "RAW preview bitmap", 0, winrt::to_string(error.ErrorMessage()) });
                                }
                            });
                        if (highQuality && self->PreviewImage().Source())
                            self->PreviewPlaceholderImage().Source(self->PreviewImage().Source());
                        self->PreviewImage().Source(preview);
                        preview.UriSource(Uri(
                            mimage::core::ToFileUri(
                                winrt::to_string(previewPath))));
                    } catch (winrt::hresult_error const& error) {
                        if (highQuality) self->m_rawHighQualityStarted = false;
                        else self->m_rawPreviewLoadStarted = false;
                        if (!highQuality || !self->PreviewImage().Source() || self->PreviewImage().Opacity() <= 0.0) {
                            self->ShowLoadFailure(mimage::image::HresultFailure("RAW preview URI", error.code().value));
                        }
                    }
                });
        });
}

void PreviewPage::PrefetchAdjacentPreviews(uint64_t loadGeneration) {
    if (loadGeneration != m_imageLoadGeneration || m_imageList.empty() || m_currentIndex >= m_imageList.size()) {
        return;
    }

    const int current = static_cast<int>(m_currentIndex);
    const int count = static_cast<int>(m_imageList.size());
    const int dir = m_navigationDirection >= 0 ? 1 : -1;
    const int candidates[2] = { current + dir, current - dir };
    const int64_t originId = m_imageList[m_currentIndex].id;
    auto activeImageId = m_activePreviewImageId;
    auto dispatcher = DispatcherQueue();
    auto weakThis = get_weak();

    for (int idx : candidates) {
        if (idx < 0 || idx >= count) {
            continue;
        }
        const auto& neighbor = m_imageList[static_cast<size_t>(idx)];
        if (neighbor.filePath.empty() || mimage::image::formats::IsVideoPath(neighbor.filePath)) {
            continue;
        }
        const int64_t neighborId = neighbor.id;
        const auto sourcePath = std::wstring(winrt::to_hstring(neighbor.filePath));
        mimage::task::TaskQueue::Instance().Enqueue(
            [sourcePath, originId, neighborId, activeImageId, dispatcher, weakThis]() {
                auto shouldCancel = [activeImageId, originId, neighborId]() {
                    const int64_t currentId = activeImageId->load(std::memory_order_acquire);
                    return currentId != originId && currentId != neighborId;
                };
                if (shouldCancel()) {
                    return;
                }
                mimage::image::ImagingApartment apartment;
                auto cacheKey = mimage::image::ThumbnailGenerator::BuildCacheKey(
                    sourcePath,
                    PreviewFastMaxPixel);
                cacheKey.variant = mimage::image::MediaVariant::Preview;
                auto cacheDirectory = mimage::core::CacheManager::Instance().GetPreviewDir();
                auto previewPath = mimage::image::ThumbnailGenerator::GetCachePath(
                    cacheKey,
                    cacheDirectory);
                std::error_code ec;
                if (!previewPath.empty() && (!fs::is_regular_file(previewPath, ec) || ec)) {
                    previewPath = mimage::image::ThumbnailGenerator::GeneratePreview(
                        cacheKey,
                        cacheDirectory,
                        shouldCancel);
                }
                // OPT-19: 预取完成后在 UI 调度队列中将解码位图预热写入 LRU 缓存池
                if (!previewPath.empty() && !shouldCancel() && fs::is_regular_file(previewPath, ec)) {
                    dispatcher.TryEnqueue([weakThis, neighborId, previewPath, originId, activeImageId]() {
                        auto self = weakThis.get();
                        if (!self || self->m_activePreviewImageId->load(std::memory_order_acquire) != originId) {
                            return;
                        }
                        if (self->m_decodedBitmapLru.Contains(neighborId)) {
                            return;
                        }
                        try {
                            BitmapImage neighborBmp;
                            neighborBmp.UriSource(Uri(mimage::core::ToFileUri(winrt::to_string(previewPath))));
                            size_t estBytes = 2400 * 1800 * 4;
                            self->m_decodedBitmapLru.Put(neighborId, neighborBmp, estBytes, false, originId);
                        } catch (...) {}
                    });
                }
            },
            // SCHED-03: Promote ±1 adjacent preview prefetch to Normal so it is never queued behind Low library maintenance
            mimage::task::TaskPriority::Normal);
    }
}

void PreviewPage::UpdateInfoPanel() {
    if (m_currentIndex >= m_imageList.size()) return;

    auto& img = m_imageList[m_currentIndex];

    InfoFileName().Text(winrt::to_hstring(img.filename.empty() ? "-" : img.filename));

    const auto& modifiedDate = img.modifiedAt;
    InfoDate().Text(winrt::to_hstring(modifiedDate.empty() ? "-" : modifiedDate));
    InfoDateTaken().Text(winrt::to_hstring(img.dateTaken.empty() ? "-" : img.dateTaken));
    InfoFileType().Text(winrt::to_hstring(FileExtensionText(img.filePath)));

    if (img.width > 0 && img.height > 0) {
        InfoDimensions().Text(winrt::to_hstring(
            std::to_string(img.width) + " × " + std::to_string(img.height)));
    } else {
        InfoDimensions().Text(L"-");
    }

    InfoFileSize().Text(winrt::to_hstring(FileSizeText(img.fileSize)));

    InfoCamera().Text(winrt::to_hstring(img.cameraModel.empty() ? "-" : img.cameraModel));
    InfoLens().Text(winrt::to_hstring(img.lens.empty() ? "-" : img.lens));
    InfoExposure().Text(winrt::to_hstring(img.exposureTime.empty() ? "-" : img.exposureTime));
    InfoISO().Text(winrt::to_hstring(img.iso > 0 ? std::to_string(img.iso) : "-"));
    const auto apertureText = mimage::models::FormatApertureDisplay(img.aperture);
    InfoAperture().Text(winrt::to_hstring(apertureText.empty() ? "-" : apertureText));

    if (!img.locationName.empty()) {
        InfoLocation().Text(winrt::to_hstring(img.locationName));
    } else if (img.gpsLatitude != 0.0 || img.gpsLongitude != 0.0) {
        std::string gps = std::format("{:.4f}, {:.4f}", img.gpsLatitude, img.gpsLongitude);
        InfoLocation().Text(winrt::to_hstring(gps));
    } else {
        InfoLocation().Text(L"-");
    }

    InfoFilePath().Text(winrt::to_hstring(img.filePath.empty() ? "-" : img.filePath));

    // Update tags
    auto& pm = mimage::core::PhotoManager::Instance();
    auto tags = pm.GetTagsForImage(img.id);
    auto tagsVec = winrt::single_threaded_observable_vector<winrt::hstring>();
    for (auto& tag : tags) {
        tagsVec.Append(winrt::to_hstring(tag));
    }
    TagsRepeater().ItemsSource(tagsVec);
    if (PreviewNoTagsText()) {
        PreviewNoTagsText().Visibility(tags.empty() ? Visibility::Visible : Visibility::Collapsed);
    }
}

// 生成并填充底部的缩略图胶片带，同时添加左右边缘的空白填充垫片
void PreviewPage::PopulateFilmstrip() {
    ApplyFilmstripTemplate();

    FilmstripList().Items().Clear();
    m_filmstripImages.clear();

    auto leadingSpacer = Grid();
    leadingSpacer.Height(70);
    leadingSpacer.IsHitTestVisible(false);
    m_filmstripLeadingSpacer = leadingSpacer;
    FilmstripList().Items().Append(leadingSpacer);

    for (auto& img : m_imageList) {
        FilmstripList().Items().Append(BuildFilmstripTile(img));
    }

    auto trailingSpacer = Grid();
    trailingSpacer.Height(70);
    trailingSpacer.IsHitTestVisible(false);
    m_filmstripTrailingSpacer = trailingSpacer;
    FilmstripList().Items().Append(trailingSpacer);

    UpdateFilmstripEdgeSpacers();
    SyncFilmstripSelection(true);
}

void PreviewPage::ApplyFilmstripTemplate() {
    FilmstripList().ItemTemplate(nullptr);
}

void PreviewPage::SyncFilmstripSelection(bool disableAnimation) {
    if (m_imageList.empty() || m_currentIndex >= m_imageList.size()) {
        FilmstripList().SelectedIndex(-1);
        return;
    }

    FilmstripList().SelectedIndex(static_cast<int32_t>(m_currentIndex + 1));
    CenterFilmstripOnCurrent(disableAnimation);
}

ScrollViewer PreviewPage::FindFilmstripScrollViewer(DependencyObject const& root) const {
    if (!root) {
        return nullptr;
    }

    if (auto scrollViewer = root.try_as<ScrollViewer>()) {
        return scrollViewer;
    }

    const int childCount = VisualTreeHelper::GetChildrenCount(root);
    for (int i = 0; i < childCount; ++i) {
        if (auto scrollViewer = FindFilmstripScrollViewer(VisualTreeHelper::GetChild(root, i))) {
            return scrollViewer;
        }
    }
    return nullptr;
}

void PreviewPage::CenterFilmstripOnCurrent(bool disableAnimation) {
    if (m_imageList.empty() || m_currentIndex >= m_imageList.size()) {
        return;
    }

    const int32_t filmstripIndex = static_cast<int32_t>(m_currentIndex + 1);
    const uint64_t generation = ++m_filmstripCenterGeneration;
    auto item = FilmstripList().Items().GetAt(filmstripIndex);
    FilmstripList().ScrollIntoView(item);

    auto weakThis = get_weak();
    DispatcherQueue().TryEnqueue([weakThis, generation, filmstripIndex, disableAnimation]() {
        auto self = weakThis.get();
        if (!self || generation != self->m_filmstripCenterGeneration) {
            return;
        }

        auto scrollViewer = self->FindFilmstripScrollViewer(self->FilmstripList());
        auto container = self->FilmstripList().ContainerFromIndex(filmstripIndex).try_as<FrameworkElement>();
        if (!scrollViewer || !container || scrollViewer.ViewportWidth() <= 0.0) {
            return;
        }

        auto position = container.TransformToVisual(scrollViewer).TransformPoint(Point{ 0.0f, 0.0f });
        double targetOffset = scrollViewer.HorizontalOffset() + position.X +
            container.ActualWidth() / 2.0 - scrollViewer.ViewportWidth() / 2.0;
        targetOffset = std::clamp(targetOffset, 0.0, scrollViewer.ScrollableWidth());

        auto horizontalOffset = winrt::box_value(targetOffset)
            .as<winrt::Windows::Foundation::IReference<double>>();
        scrollViewer.ChangeView(horizontalOffset, nullptr, nullptr, disableAnimation);

        mimage::core::DiagnosticLog::Write(
            "PREVIEW",
            "filmstrip centered localIndex=" + std::to_string(self->m_currentIndex) +
            " absoluteIndex=" + std::to_string(self->CurrentAbsoluteIndex()) +
            " offset=" + std::to_string(targetOffset));
    });
}

void PreviewPage::UpdateFilmstripEdgeSpacers() {
    const double viewportWidth = std::max(0.0, FilmstripList().ActualWidth());
    const double spacerWidth = std::max(0.0, viewportWidth / 2.0 - 37.0);
    if (m_filmstripLeadingSpacer) {
        m_filmstripLeadingSpacer.Width(spacerWidth);
    }
    if (m_filmstripTrailingSpacer) {
        m_filmstripTrailingSpacer.Width(spacerWidth);
    }
}

void PreviewPage::OnFilmstripSizeChanged(IInspectable const&, SizeChangedEventArgs const&) {
    UpdateFilmstripEdgeSpacers();
    CenterFilmstripOnCurrent(true);
}

double PreviewPage::FilmstripTileWidth(const mimage::models::ImageItem& image) const {
    constexpr double baseSize = 70.0;
    if (mimage::core::AppSettings::GetThumbnailAspectMode() != mimage::core::ThumbnailAspectMode::Fit) {
        return baseSize;
    }

    double ratio = image.aspectRatio();
    if (!std::isfinite(ratio) || ratio <= 0.0) {
        ratio = 1.0;
    }

    return std::clamp(baseSize * ratio, baseSize * 0.55, baseSize * 3.2);
}

FrameworkElement PreviewPage::BuildFilmstripTile(const mimage::models::ImageItem& image) {
    const bool hasThumbnail = HasThumbnailPath(image);
    auto source = hasThumbnail ? mimage::core::ToFileUri(image.thumbnailPath) : winrt::hstring();

    auto tile = Grid();
    tile.Width(FilmstripTileWidth(image));
    tile.Height(70);
    tile.Margin(ThicknessHelper::FromUniformLength(2));
    tile.CornerRadius(winrt::Microsoft::UI::Xaml::CornerRadius{ 4, 4, 4, 4 });
    tile.Background(SolidColorBrush(Windows::UI::Color{ 13, 255, 255, 255 }));
    tile.Background(SolidColorBrush(Windows::UI::Color{ 0, 0, 0, 0 }));

    auto imageControl = Image();
    imageControl.Width(tile.Width());
    imageControl.Height(70);
    imageControl.HorizontalAlignment(HorizontalAlignment::Stretch);
    imageControl.VerticalAlignment(VerticalAlignment::Stretch);
    imageControl.Stretch(
        mimage::core::AppSettings::GetThumbnailAspectMode() ==
            mimage::core::ThumbnailAspectMode::Fit
        ? Stretch::Uniform
        : Stretch::UniformToFill);
    if (hasThumbnail) {
        auto bitmap = BitmapImage(Uri(source));
        bitmap.DecodePixelHeight(140);
        imageControl.Source(bitmap);
    }
    tile.Children().Append(imageControl);
    m_filmstripImages[image.id] = imageControl;
    return tile;
}

void PreviewPage::ScheduleFilmstripThumbnailRequests() {
    if (m_imageList.empty() || m_currentIndex >= m_imageList.size()) {
        return;
    }

    auto& photoManager = mimage::core::PhotoManager::Instance();
    m_thumbnailViewportGeneration = photoManager.BeginThumbnailViewport();
    const int current = static_cast<int>(m_currentIndex);
    const int count = static_cast<int>(m_imageList.size());

    auto requestAt = [&](int index, mimage::task::TaskPriority priority) {
        if (index < 0 || index >= count) {
            return;
        }
        auto const& image = m_imageList[static_cast<size_t>(index)];
        // GenerateThumbnailCore validates freshness on the background worker.
        photoManager.RequestThumbnail(
            image.id,
            priority,
            m_thumbnailViewportGeneration);
    };

    requestAt(current, mimage::task::TaskPriority::High);
    for (int distance = 1; distance <= 6; ++distance) {
        int forward = current + distance * m_navigationDirection;
        int backward = current - distance * m_navigationDirection;
        auto priority = distance <= 2
            ? mimage::task::TaskPriority::High
            : mimage::task::TaskPriority::Normal;
        requestAt(forward, priority);
        requestAt(backward, priority);
    }

}

void PreviewPage::OnThumbnailGenerated(
    int64_t imageId,
    const std::string& thumbnailPath) {

    if (!m_pageActive) {
        return;
    }

    auto found = m_filmstripImages.find(imageId);
    if (found == m_filmstripImages.end() || !found->second ||
        thumbnailPath.empty()) {
        return;
    }

    try {
        auto bitmap = BitmapImage();
        bitmap.DecodePixelHeight(140);
        bitmap.UriSource(Uri(mimage::core::ToFileUri(thumbnailPath)));
        found->second.Source(bitmap);
    }
    catch (...) {
    }
}

void PreviewPage::UpdatePreviewContentSize() {
    double width = std::max(1.0, ImageSurface().ActualWidth());
    double height = std::max(1.0, ImageSurface().ActualHeight());
    PreviewContentHost().Width(width);
    PreviewContentHost().Height(height);
}

void PreviewPage::ApplyPreviewTransform() {
    auto host = PreviewContentHost();
    host.CenterPoint({ 0.0f, 0.0f, 0.0f });
    host.Scale({ m_zoomFactor, m_zoomFactor, 1.0f });
    host.Translation({
        static_cast<float>(m_zoomTranslationX),
        static_cast<float>(m_zoomTranslationY),
        0.0f
    });
}

void PreviewPage::ConstrainPreviewTranslation() {
    double viewportWidth = std::max(1.0, ImageSurface().ActualWidth());
    double viewportHeight = std::max(1.0, ImageSurface().ActualHeight());
    double contentWidth = std::max(1.0, PreviewContentHost().Width()) * m_zoomFactor;
    double contentHeight = std::max(1.0, PreviewContentHost().Height()) * m_zoomFactor;

    if (contentWidth <= viewportWidth) {
        m_zoomTranslationX = (viewportWidth - contentWidth) * 0.5;
    }
    else {
        m_zoomTranslationX = std::clamp(
            m_zoomTranslationX,
            viewportWidth - contentWidth,
            0.0);
    }

    if (contentHeight <= viewportHeight) {
        m_zoomTranslationY = (viewportHeight - contentHeight) * 0.5;
    }
    else {
        m_zoomTranslationY = std::clamp(
            m_zoomTranslationY,
            viewportHeight - contentHeight,
            0.0);
    }
}

void PreviewPage::UpdateZoomText() {
    int percent = static_cast<int>(std::round(m_zoomFactor * 100.0f));
    ZoomText().Text(std::to_wstring(percent) + L"%");
    ZoomOutButton().IsEnabled(m_zoomFactor > PreviewMinZoom + 0.01f);
    ZoomInButton().IsEnabled(m_zoomFactor < PreviewMaxZoom - 0.01f);
}

void PreviewPage::SetZoom(float zoomFactor, bool disableAnimation) {
    zoomFactor = std::clamp(zoomFactor, PreviewMinZoom, PreviewMaxZoom);
    ChangeZoomAroundViewportCenter(zoomFactor, disableAnimation);
}

void PreviewPage::ChangeZoomAroundViewportCenter(float zoomFactor, bool disableAnimation) {
    (void)disableAnimation;
    double viewportWidth = std::max(1.0, ImageSurface().ActualWidth());
    double viewportHeight = std::max(1.0, ImageSurface().ActualHeight());
    ChangeZoomAroundViewportPoint(
        zoomFactor,
        viewportWidth * 0.5,
        viewportHeight * 0.5,
        true);
}

void PreviewPage::ChangeZoomAroundViewportPoint(
    float zoomFactor,
    double anchorX,
    double anchorY,
    bool disableAnimation) {

    (void)disableAnimation;
    zoomFactor = std::clamp(zoomFactor, PreviewMinZoom, PreviewMaxZoom);
    if (zoomFactor > PreviewMinZoom + 0.01f) {
        ScheduleOriginalLoad(m_imageLoadGeneration, true);
    }
    if (std::abs(zoomFactor - m_zoomFactor) < 0.0001f) {
        return;
    }

    double viewportWidth = std::max(1.0, ImageSurface().ActualWidth());
    double viewportHeight = std::max(1.0, ImageSurface().ActualHeight());
    anchorX = std::clamp(anchorX, 0.0, viewportWidth);
    anchorY = std::clamp(anchorY, 0.0, viewportHeight);

    // PicView ApplyScaleAroundPoint 的原式：
    // childPoint = (controlPoint - translate) / oldScale
    // newTranslate = controlPoint - newScale * childPoint
    double contentPointX = (anchorX - m_zoomTranslationX) / m_zoomFactor;
    double contentPointY = (anchorY - m_zoomTranslationY) / m_zoomFactor;
    m_zoomTranslationX = anchorX - zoomFactor * contentPointX;
    m_zoomTranslationY = anchorY - zoomFactor * contentPointY;
    m_zoomFactor = zoomFactor;
    ConstrainPreviewTranslation();
    ApplyPreviewTransform();
    UpdateZoomText();
    ScheduleTileOverlayUpdate();
}

void PreviewPage::ResetZoom() {
    m_zoomFactor = PreviewMinZoom;
    m_zoomTranslationX = 0.0;
    m_zoomTranslationY = 0.0;
    ConstrainPreviewTranslation();
    ApplyPreviewTransform();
    UpdateZoomText();
    ClearTileOverlay();
}

void PreviewPage::StepZoom(float multiplier) {
    SetZoom(m_zoomFactor * multiplier, true);
}

void PreviewPage::OnZoomOutClick(IInspectable const&, RoutedEventArgs const&) {
    StepZoom(1.0f / PreviewZoomStep);
}

void PreviewPage::OnZoomResetClick(IInspectable const&, RoutedEventArgs const&) {
    ResetZoom();
}

void PreviewPage::OnZoomInClick(IInspectable const&, RoutedEventArgs const&) {
    StepZoom(PreviewZoomStep);
}

void PreviewPage::OnPreviewDoubleTapped(IInspectable const&, DoubleTappedRoutedEventArgs const& args) {
    if (m_zoomFactor > PreviewMinZoom + 0.01f) {
        ResetZoom();
    } else {
        SetZoom(2.0f, true);
    }
    args.Handled(true);
}

void PreviewPage::OnPreviewPointerWheelChanged(IInspectable const&, PointerRoutedEventArgs const& args) {
    if ((::GetKeyState(VK_CONTROL) & 0x8000) == 0) {
        return;
    }

    // ImageSurface 是未变换的 viewport 坐标系；不要相对已缩放内容取点。
    auto pointerPoint = args.GetCurrentPoint(ImageSurface());
    auto position = pointerPoint.Position();
    int delta = pointerPoint.Properties().MouseWheelDelta();
    if (delta > 0) {
        ChangeZoomAroundViewportPoint(m_zoomFactor * PreviewZoomStep, position.X, position.Y, true);
    } else if (delta < 0) {
        ChangeZoomAroundViewportPoint(m_zoomFactor / PreviewZoomStep, position.X, position.Y, true);
    }
    args.Handled(true);
}

void PreviewPage::OnPreviewPointerPressed(IInspectable const&, PointerRoutedEventArgs const& args) {
    if (m_zoomFactor <= PreviewMinZoom + 0.01f) {
        return;
    }

    auto pointerPoint = args.GetCurrentPoint(ImageSurface());
    if (!pointerPoint.Properties().IsMiddleButtonPressed()) {
        return;
    }

    m_isMiddleButtonPanning = true;
    m_lastPanPoint = pointerPoint.Position();
    PreviewScrollViewer().CapturePointer(args.Pointer());
    args.Handled(true);
}

void PreviewPage::OnPreviewPointerMoved(IInspectable const&, PointerRoutedEventArgs const& args) {
    if (!m_isMiddleButtonPanning) {
        return;
    }

    auto pointerPoint = args.GetCurrentPoint(ImageSurface());
    if (!pointerPoint.Properties().IsMiddleButtonPressed()) {
        EndMiddleButtonPan(args);
        return;
    }

    auto position = pointerPoint.Position();
    double deltaX = position.X - m_lastPanPoint.X;
    double deltaY = position.Y - m_lastPanPoint.Y;
    m_lastPanPoint = position;

    m_zoomTranslationX += deltaX;
    m_zoomTranslationY += deltaY;
    ConstrainPreviewTranslation();
    ApplyPreviewTransform();
    ScheduleTileOverlayUpdate();
    args.Handled(true);
}

void PreviewPage::OnPreviewPointerReleased(IInspectable const&, PointerRoutedEventArgs const& args) {
    EndMiddleButtonPan(args);
}

void PreviewPage::EndMiddleButtonPan(PointerRoutedEventArgs const& args) {
    if (!m_isMiddleButtonPanning) {
        return;
    }

    m_isMiddleButtonPanning = false;
    PreviewScrollViewer().ReleasePointerCapture(args.Pointer());
    args.Handled(true);
}

void PreviewPage::OnImageSurfaceSizeChanged(
    IInspectable const&,
    SizeChangedEventArgs const& args) {
    auto oldWidth = std::max(1.0, PreviewContentHost().Width());
    auto oldHeight = std::max(1.0, PreviewContentHost().Height());
    auto viewportWidthBefore = std::max(1.0, static_cast<double>(args.PreviousSize().Width));
    auto viewportHeightBefore = std::max(1.0, static_cast<double>(args.PreviousSize().Height));
    double normalizedX = std::clamp(
        ((viewportWidthBefore * 0.5 - m_zoomTranslationX) / m_zoomFactor) / oldWidth,
        0.0,
        1.0);
    double normalizedY = std::clamp(
        ((viewportHeightBefore * 0.5 - m_zoomTranslationY) / m_zoomFactor) / oldHeight,
        0.0,
        1.0);
    double newViewportWidth = std::max(1.0, static_cast<double>(args.NewSize().Width));
    double newViewportHeight = std::max(1.0, static_cast<double>(args.NewSize().Height));

    PreviewContentHost().Width(newViewportWidth);
    PreviewContentHost().Height(newViewportHeight);
    m_zoomTranslationX =
        newViewportWidth * 0.5 - m_zoomFactor * (normalizedX * newViewportWidth);
    m_zoomTranslationY =
        newViewportHeight * 0.5 - m_zoomFactor * (normalizedY * newViewportHeight);
    ConstrainPreviewTranslation();
    ApplyPreviewTransform();
    ScheduleTileOverlayUpdate();
}

void PreviewPage::OnPreviewScrollViewChanged(IInspectable const&, ScrollViewerViewChangedEventArgs const&) {
    // ScrollViewer 仅承担裁剪；缩放和平移由 PreviewContentHost 的 Composition 变换维护。
}

void PreviewPage::OnPageKeyDown(IInspectable const&, KeyRoutedEventArgs const& args) {
    switch (args.Key()) {
    case Windows::System::VirtualKey::Delete:
        OnDeleteClick(nullptr, nullptr);
        args.Handled(true);
        break;
    case Windows::System::VirtualKey::Left:
        OnPrevClick(nullptr, nullptr);
        args.Handled(true);
        break;
    case Windows::System::VirtualKey::Right:
        OnNextClick(nullptr, nullptr);
        args.Handled(true);
        break;
    case Windows::System::VirtualKey::Escape:
    case Windows::System::VirtualKey::Space:
        Frame().GoBack();
        args.Handled(true);
        break;
    case Windows::System::VirtualKey::F:
        OnFavoriteClick(nullptr, nullptr);
        args.Handled(true);
        break;
    case Windows::System::VirtualKey::I:
        OnInfoClick(nullptr, nullptr);
        args.Handled(true);
        break;
    case Windows::System::VirtualKey::G:
        // Toggle filmstrip visibility
        if (Filmstrip().Visibility() == Visibility::Visible) {
            Filmstrip().Visibility(Visibility::Collapsed);
        } else {
            Filmstrip().Visibility(Visibility::Visible);
        }
        args.Handled(true);
        break;
    default:
        break;
    }
}

// 返回按钮点击事件：关闭预览视图，回到上一个页面
void PreviewPage::OnBackClick(IInspectable const&, RoutedEventArgs const&) {
    Frame().GoBack();
}

// 上一张按钮点击事件：切换当前视图至上一张图片，并在需要时重新加载更多数据
void PreviewPage::OnPrevClick(IInspectable const&, RoutedEventArgs const&) {
    m_navigationDirection = -1;
    if (m_currentIndex > 0) {
        m_currentIndex--;
        m_currentImageId = m_imageList[m_currentIndex].id;
        UpdateDisplay();
        SyncFilmstripSelection();
    } else if (m_windowOffset > 0) {
        LoadPreviewWindowAtAbsoluteIndex(m_windowOffset - 1);
        UpdateDisplay();
        PopulateFilmstrip();
    }
}

// 下一张按钮点击事件：切换当前视图至下一张图片，并在需要时向后加载更多数据
void PreviewPage::OnNextClick(IInspectable const&, RoutedEventArgs const&) {
    m_navigationDirection = 1;
    if (m_currentIndex + 1 < m_imageList.size()) {
        m_currentIndex++;
        m_currentImageId = m_imageList[m_currentIndex].id;
        UpdateDisplay();
        SyncFilmstripSelection();
    } else if (CurrentAbsoluteIndex() + 1 < m_totalImageCount) {
        LoadPreviewWindowAtAbsoluteIndex(CurrentAbsoluteIndex() + 1);
        UpdateDisplay();
        PopulateFilmstrip();
    }
}

// 收藏按钮点击事件：切换当前图片的喜爱状态并更新数据库
void PreviewPage::OnFavoriteClick(IInspectable const&, RoutedEventArgs const&) {
    if (m_currentImageId < 0) return;

    auto& pm = mimage::core::PhotoManager::Instance();
    bool newState = pm.ToggleFavorite(m_currentImageId);

    // Update local state
    m_imageList[m_currentIndex].favorite = newState;

    // Update button color
    if (newState) {
        if (auto brush = mimage::ui::LookupThemeBrush(*this, L"EagleFavoriteBrush")) {
            FavoriteButton().Foreground(brush);
        }
    } else {
        FavoriteButton().ClearValue(Control::ForegroundProperty());
    }
}

// 信息按钮点击事件：打开或关闭右侧的信息显示面板
void PreviewPage::OnInfoClick(IInspectable const&, RoutedEventArgs const&) {
    m_infoVisible = !m_infoVisible;

    auto panel = InfoPanel();
    if (m_infoVisible) UpdateInfoPanel();
    const bool targetVisible = m_infoVisible;
    m_sidebarMotion.Play(panel, panel.Children().GetAt(0), m_infoVisible, 0.0,
        [weak = get_weak(), targetVisible] {
            if (auto self = weak.get(); self && self->m_infoVisible == targetVisible) {
                self->InfoPanelColumn().Width(
                    GridLengthHelper::FromPixels(targetVisible ? self->InfoPanel().Width() : 0.0));
            }
        });
    mimage::ui::ApplyThemeAccentButtonState(*this, InfoButton(), m_infoVisible, true);
}

// 复制按钮点击事件：将当前图片的路径放入剪贴板，以便其它应用使用
void PreviewPage::OnCopyClick(IInspectable const&, RoutedEventArgs const&) {
    if (auto img = CurrentImage()) {
        CopyTextToClipboard(img->filePath);
    }
}

// 复制文件名点击事件：仅将图片的文件名存入剪贴板
void PreviewPage::OnCopyFileNameClick(IInspectable const&, RoutedEventArgs const&) {
    if (auto img = CurrentImage()) {
        CopyTextToClipboard(img->filename);
    }
}

// 打开按钮点击事件：使用系统关联的默认应用打开当前文件
void PreviewPage::OnOpenFileClick(IInspectable const&, RoutedEventArgs const&) {
    OpenCurrentWithDefaultApp();
}

// 在资源管理器中显示按钮点击事件：打开系统资源管理器并高亮选中该文件
void PreviewPage::OnOpenInExplorerClick(IInspectable const&, RoutedEventArgs const&) {
    OpenCurrentInExplorer();
}

// 删除按钮点击事件：从图库数据库中移除图片记录并展示相邻图片，不删除磁盘原文件
void PreviewPage::OnDeleteClick(IInspectable const&, RoutedEventArgs const&) {
    auto image = CurrentImage();
    if (!image || image->id <= 0) return;
    const auto index = CurrentAbsoluteIndex();
    RequestRemoval(MoreButton(), {image->id}, -1,
        [weak = get_weak(), item = *image, index](bool undo) {
            auto self = weak.get();
            if (!self || !self->IsLoaded()) return;
            int target = index;
            auto& pm = mimage::core::PhotoManager::Instance();
            if (self->m_hasNavigationContext) {
                auto& list = self->m_navigationImageList;
                auto it = std::find_if(list.begin(), list.end(), [&](auto const& row) { return row.id == item.id; });
                if (undo && it == list.end()) {
                    target = std::clamp(index, 0, static_cast<int>(list.size()));
                    list.insert(list.begin() + target, item);
                } else if (!undo && it != list.end()) {
                    list.erase(it);
                }
                self->m_totalImageCount = static_cast<int>(list.size());
            } else {
                self->m_totalImageCount = pm.GetImageCount();
                if (undo) target = pm.GetImagePositionByPath(item.filePath, false);
            }
            if (self->m_totalImageCount <= 0) {
                if (self->Frame().CanGoBack()) self->Frame().GoBack();
                return;
            }
            self->LoadPreviewWindowAtAbsoluteIndex(target);
            self->UpdateDisplay();
            self->PopulateFilmstrip();
        });
}

// 预览区域右键点击：构建并弹出针对当前照片的操作上下文菜单
void PreviewPage::OnPreviewRightTapped(IInspectable const& sender, RightTappedRoutedEventArgs const& args) {
    auto target = sender.try_as<FrameworkElement>();
    if (!target) {
        target = ImageSurface();
    }

    auto flyout = BuildPreviewContextMenu();
    flyout.ShowAt(target, args.GetPosition(target));
    args.Handled(true);
}

MenuFlyout PreviewPage::BuildPreviewContextMenu() {
    auto flyout = MenuFlyout();
    auto img = CurrentImage();
    if (!img) {
        return flyout;
    }

    auto openItem = MenuFlyoutItem();
    openItem.Text(Tr(L"打开文件", L"Open file"));
    FontIcon openIcon;
    openIcon.Glyph(L"\xE8A7");
    openItem.Icon(openIcon);
    openItem.Click([this](IInspectable const&, RoutedEventArgs const&) {
        OpenCurrentWithDefaultApp();
    });
    flyout.Items().Append(openItem);

    auto explorerItem = MenuFlyoutItem();
    explorerItem.Text(Tr(L"在资源管理器中定位", L"Show in File Explorer"));
    FontIcon explorerIcon;
    explorerIcon.Glyph(L"\xE838");
    explorerItem.Icon(explorerIcon);
    explorerItem.Click([this](IInspectable const&, RoutedEventArgs const&) {
        OpenCurrentInExplorer();
    });
    flyout.Items().Append(explorerItem);

    flyout.Items().Append(MenuFlyoutSeparator());

    auto favoriteItem = MenuFlyoutItem();
    favoriteItem.Text(img->favorite ? Tr(L"取消收藏", L"Remove from favorites") : Tr(L"收藏", L"Favorite"));
    FontIcon favoriteIcon;
    favoriteIcon.Glyph(L"\xE006");
    favoriteItem.Icon(favoriteIcon);
    favoriteItem.Click({ this, &PreviewPage::OnFavoriteClick });
    flyout.Items().Append(favoriteItem);

    auto infoItem = MenuFlyoutItem();
    infoItem.Text(m_infoVisible ? Tr(L"隐藏信息面板", L"Hide details") : Tr(L"显示信息面板", L"Show details"));
    FontIcon infoIcon;
    infoIcon.Glyph(L"\xE946");
    infoItem.Icon(infoIcon);
    infoItem.Click({ this, &PreviewPage::OnInfoClick });
    flyout.Items().Append(infoItem);

    auto albumSubMenu = MenuFlyoutSubItem();
    albumSubMenu.Text(Tr(L"添加到相册", L"Add to album"));
    auto& pm = mimage::core::PhotoManager::Instance();
    auto albums = pm.GetAlbums();
    if (albums.empty()) {
        auto noAlbums = MenuFlyoutItem();
        noAlbums.Text(Tr(L"暂无相册", L"No albums"));
        noAlbums.IsEnabled(false);
        albumSubMenu.Items().Append(noAlbums);
    } else {
        for (auto const& album : albums) {
            auto albumItem = MenuFlyoutItem();
            albumItem.Text(winrt::to_hstring(album.name));
            auto albumId = album.id;
            auto imageId = m_currentImageId;
            albumItem.Click([albumId, imageId](IInspectable const&, RoutedEventArgs const&) {
                if (imageId > 0) {
                    mimage::core::PhotoManager::Instance().AddImageToAlbum(albumId, imageId);
                }
            });
            albumSubMenu.Items().Append(albumItem);
        }
    }
    flyout.Items().Append(albumSubMenu);

    flyout.Items().Append(MenuFlyoutSeparator());

    auto copyPathItem = MenuFlyoutItem();
    copyPathItem.Text(Tr(L"复制完整路径", L"Copy full path"));
    FontIcon copyPathIcon;
    copyPathIcon.Glyph(L"\xE8C8");
    copyPathItem.Icon(copyPathIcon);
    copyPathItem.Click([this](IInspectable const&, RoutedEventArgs const&) {
        OnCopyClick(nullptr, nullptr);
    });
    flyout.Items().Append(copyPathItem);

    auto copyNameItem = MenuFlyoutItem();
    copyNameItem.Text(Tr(L"复制文件名", L"Copy filename"));
    FontIcon copyNameIcon;
    copyNameIcon.Glyph(L"\xE8C8");
    copyNameItem.Icon(copyNameIcon);
    copyNameItem.Click([this](IInspectable const&, RoutedEventArgs const&) {
        OnCopyFileNameClick(nullptr, nullptr);
    });
    flyout.Items().Append(copyNameItem);

    flyout.Items().Append(MenuFlyoutSeparator());

    auto deleteItem = MenuFlyoutItem();
    deleteItem.Text(Tr(L"从索引移除", L"Remove from library"));
    FontIcon deleteIcon;
    deleteIcon.Glyph(L"\xE74D");
    deleteItem.Icon(deleteIcon);
    deleteItem.Click({ this, &PreviewPage::OnDeleteClick });
    flyout.Items().Append(deleteItem);

    return flyout;
}

mimage::models::ImageItem* PreviewPage::CurrentImage() {
    if (m_currentIndex >= m_imageList.size()) {
        return nullptr;
    }
    return &m_imageList[m_currentIndex];
}

void PreviewPage::CopyTextToClipboard(std::string const& text) {
    Windows::ApplicationModel::DataTransfer::DataPackage dataPackage;
    dataPackage.SetText(winrt::to_hstring(text));
    Windows::ApplicationModel::DataTransfer::Clipboard::SetContent(dataPackage);
}

void PreviewPage::OpenCurrentInExplorer() {
    auto img = CurrentImage();
    if (!img || img->filePath.empty()) {
        return;
    }

    auto path = winrt::to_hstring(img->filePath);
    if (!mimage::core::SafeRevealInExplorer(path.c_str())) {
        mimage::core::DiagnosticLog::Write("PREVIEW", "Cannot reveal missing or unsafe path: " + img->filePath);
    }
}

void PreviewPage::OpenCurrentWithDefaultApp() {
    auto img = CurrentImage();
    if (!img || img->filePath.empty()) {
        return;
    }

    auto path = winrt::to_hstring(img->filePath);
    if (!mimage::core::SafeOpenLocalFile(path.c_str())) {
        mimage::core::DiagnosticLog::Write("PREVIEW", "Cannot open missing or unsafe path: " + img->filePath);
    }
}

// 底部胶片带选中项变更事件：当用户在缩略图列表中点击了其他图片时，同步更新主视图
void PreviewPage::OnFilmstripSelectionChanged(IInspectable const&, SelectionChangedEventArgs const&) {
    auto idx = FilmstripList().SelectedIndex();
    if (idx <= 0 || static_cast<size_t>(idx) > m_imageList.size()) {
        return;
    }

    const size_t imageIndex = static_cast<size_t>(idx - 1);
    if (imageIndex != m_currentIndex) {
        m_currentIndex = imageIndex;
        m_currentImageId = m_imageList[m_currentIndex].id;
        UpdateDisplay();
    }
    CenterFilmstripOnCurrent();
}

// ===========================================================================
//  OPT-23: 超高像素 (100MP+) 视口流式分块瓦片金字塔解码器实现
// ===========================================================================

void PreviewPage::ScheduleTileOverlayUpdate() {
    if (m_currentIndex >= m_imageList.size()) {
        ClearTileOverlay();
        return;
    }

    const auto& item = m_imageList[m_currentIndex];
    if (m_zoomFactor <= 1.25f || !mimage::image::IsUltraHighResolution(item.width, item.height)) {
        ClearTileOverlay();
        return;
    }

    if (m_tileDebounceTimer) {
        m_tileDebounceTimer.Stop();
        m_tileDebounceTimer.Start();
    }
}

void PreviewPage::ClearTileOverlay() {
    if (m_tileDebounceTimer) {
        m_tileDebounceTimer.Stop();
    }
    m_tileLoadGeneration++;
    if (TileOverlayImage()) {
        TileOverlayImage().Visibility(Visibility::Collapsed);
        TileOverlayImage().Source(nullptr);
    }
}

void PreviewPage::GetImageDisplayBounds(double& dispX, double& dispY, double& dispW, double& dispH) {
    if (m_currentIndex >= m_imageList.size()) {
        dispX = dispY = dispW = dispH = 0.0;
        return;
    }

    const auto& item = m_imageList[m_currentIndex];
    double aspect = item.aspectRatio();
    if (aspect <= 0.0001) aspect = 1.0;

    double hostW = std::max(1.0, PreviewContentHost().Width());
    double hostH = std::max(1.0, PreviewContentHost().Height());
    double containerAspect = hostW / hostH;

    if (aspect > containerAspect) {
        dispW = hostW;
        dispH = hostW / aspect;
        dispX = 0.0;
        dispY = (hostH - dispH) * 0.5;
    } else {
        dispH = hostH;
        dispW = hostH * aspect;
        dispX = (hostW - dispW) * 0.5;
        dispY = 0.0;
    }
}

bool PreviewPage::CalculateVisibleRoi(int& outRoiX, int& outRoiY, int& outRoiW, int& outRoiH) {
    if (m_currentIndex >= m_imageList.size()) return false;
    const auto& item = m_imageList[m_currentIndex];

    int origW = item.width;
    int origH = item.height;
    if (origW <= 0 || origH <= 0) return false;

    int dispOrigW = origW;
    int dispOrigH = origH;
    if (item.orientation >= 5 && item.orientation <= 8) {
        dispOrigW = origH;
        dispOrigH = origW;
    }

    double viewportW = std::max(1.0, ImageSurface().ActualWidth());
    double viewportH = std::max(1.0, ImageSurface().ActualHeight());

    double dispX = 0, dispY = 0, dispW = 0, dispH = 0;
    GetImageDisplayBounds(dispX, dispY, dispW, dispH);
    if (dispW <= 0 || dispH <= 0) return false;

    // Viewport bounds in PreviewContentHost coordinate space:
    // hostPoint = (viewportPoint - translation) / zoom
    double zoom = std::max(0.01f, m_zoomFactor);
    double visLeft = (0.0 - m_zoomTranslationX) / zoom;
    double visTop = (0.0 - m_zoomTranslationY) / zoom;
    double visRight = (viewportW - m_zoomTranslationX) / zoom;
    double visBottom = (viewportH - m_zoomTranslationY) / zoom;

    // Intersect with displayed image rectangle
    double intLeft = std::max(visLeft, dispX);
    double intTop = std::max(visTop, dispY);
    double intRight = std::min(visRight, dispX + dispW);
    double intBottom = std::min(visBottom, dispY + dispH);

    if (intRight <= intLeft || intBottom <= intTop) {
        return false;
    }

    // Add 10% safety margin around visible ROI for seamless panning
    double padX = (intRight - intLeft) * 0.10;
    double padY = (intBottom - intTop) * 0.10;
    intLeft = std::max(dispX, intLeft - padX);
    intTop = std::max(dispY, intTop - padY);
    intRight = std::min(dispX + dispW, intRight + padX);
    intBottom = std::min(dispY + dispH, intBottom + padY);

    // Map to original display pixel coordinates
    double rX = ((intLeft - dispX) / dispW) * dispOrigW;
    double rY = ((intTop - dispY) / dispH) * dispOrigH;
    double rW = ((intRight - intLeft) / dispW) * dispOrigW;
    double rH = ((intBottom - intTop) / dispH) * dispOrigH;

    outRoiX = std::clamp(static_cast<int>(std::floor(rX)), 0, dispOrigW - 1);
    outRoiY = std::clamp(static_cast<int>(std::floor(rY)), 0, dispOrigH - 1);
    outRoiW = std::clamp(static_cast<int>(std::ceil(rW)), 1, dispOrigW - outRoiX);
    outRoiH = std::clamp(static_cast<int>(std::ceil(rH)), 1, dispOrigH - outRoiY);

    return true;
}

void PreviewPage::RequestTileOverlay() {
    if (m_currentIndex >= m_imageList.size()) return;
    const auto& item = m_imageList[m_currentIndex];
    if (m_zoomFactor <= 1.25f || !mimage::image::IsUltraHighResolution(item.width, item.height)) {
        ClearTileOverlay();
        return;
    }

    uint64_t tileGen = ++m_tileLoadGeneration;
    uint64_t imageGen = m_imageLoadGeneration;
    int64_t currentId = m_currentImageId;
    std::wstring filePath = std::wstring(winrt::to_hstring(item.filePath).c_str());

    int roiX = 0, roiY = 0, roiW = 0, roiH = 0;
    if (!CalculateVisibleRoi(roiX, roiY, roiW, roiH)) {
        ClearTileOverlay();
        return;
    }

    auto activeImageGen = m_activeImageLoadGeneration;
    auto dispatcher = DispatcherQueue();
    auto weakThis = get_weak();

    mimage::task::TaskQueue::Instance().Enqueue(
        [filePath, roiX, roiY, roiW, roiH, tileGen, imageGen, currentId, activeImageGen, dispatcher, weakThis]() {
            auto shouldCancel = [activeImageGen, imageGen]() {
                return activeImageGen->load(std::memory_order_acquire) != imageGen;
            };
            if (shouldCancel()) return;

            mimage::image::ImagingApartment apartment;
            auto tile = mimage::image::ImageDecoder::DecodeRegion(
                filePath, roiX, roiY, roiW, roiH, shouldCancel);

            if (tile.bgraPixels.empty() || shouldCancel()) return;

            dispatcher.TryEnqueue([weakThis, tile = std::move(tile), tileGen, imageGen]() {
                auto self = weakThis.get();
                if (!self || self->m_imageLoadGeneration != imageGen || self->m_tileLoadGeneration != tileGen) {
                    return;
                }
                self->ApplyTileOverlay(tile, tileGen);
            });
        },
        mimage::task::TaskPriority::High);
}

void PreviewPage::ApplyTileOverlay(const mimage::image::DecodedTile& tile, uint64_t tileGen) {
    if (tileGen != m_tileLoadGeneration || tile.bgraPixels.empty()) {
        return;
    }
    if (m_currentIndex >= m_imageList.size()) {
        ClearTileOverlay();
        return;
    }

    try {
        winrt::Microsoft::UI::Xaml::Media::Imaging::WriteableBitmap wb(tile.roiWidth, tile.roiHeight);
        auto buffer = wb.PixelBuffer();
        uint8_t* dst = nullptr;
        auto byteAccess = buffer.as<::Windows::Storage::Streams::IBufferByteAccess>();
        if (byteAccess && SUCCEEDED(byteAccess->Buffer(&dst)) && dst) {
            std::memcpy(dst, tile.bgraPixels.data(), tile.bgraPixels.size());
            wb.Invalidate();
            TileOverlayImage().Source(wb);

            double dispX = 0, dispY = 0, dispW = 0, dispH = 0;
            GetImageDisplayBounds(dispX, dispY, dispW, dispH);

            if (tile.originalWidth > 0 && tile.originalHeight > 0 && dispW > 0 && dispH > 0) {
                double left = dispX + (static_cast<double>(tile.roiX) / tile.originalWidth) * dispW;
                double top = dispY + (static_cast<double>(tile.roiY) / tile.originalHeight) * dispH;
                double width = (static_cast<double>(tile.roiWidth) / tile.originalWidth) * dispW;
                double height = (static_cast<double>(tile.roiHeight) / tile.originalHeight) * dispH;

                winrt::Microsoft::UI::Xaml::Controls::Canvas::SetLeft(TileOverlayImage(), left);
                winrt::Microsoft::UI::Xaml::Controls::Canvas::SetTop(TileOverlayImage(), top);
                TileOverlayImage().Width(width);
                TileOverlayImage().Height(height);
                TileOverlayImage().Visibility(Visibility::Visible);
            }
        }
    } catch (...) {
        ClearTileOverlay();
    }
}

} // namespace winrt::MImageNew::implementation
