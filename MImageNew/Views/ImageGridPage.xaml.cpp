// [主要功能]: 照片瀑布流网格展示页面实现
#include "pch.h"
#include "Core/Localization.h"
#include "Views/LoadFailureText.h"
#include "Views/LocalizedControls.h"
#include "InteractionMotion.h"
#include "ImageGridPage.xaml.h"
#include "RemovalPrompt.h"
#include "PreviewPage.xaml.h"
#include "Core/PhotoManager.h"
#include "Core/PathHelpers.h"
#include "Core/AppSettings.h"
#include "Core/DiagnosticLog.h"
#include "Task/TaskQueue.h"
#include "Data/AlbumRepository.h"
#include "Data/Database.h"
#include "Data/PhotoDatePolicy.h"
#include "Data/PhotoSearch.h"
#include "Core/ThumbnailWindow.h"
#include "Core/GalleryGeometry.h"
#include "Core/AiServiceClient.h"
#include "Core/AiServiceController.h"
#include "Core/AiPreferences.h"
#include "Core/AiSyncCoordinator.h"
#include "Image/MediaFormats.h"
#include <winrt/Microsoft.UI.Input.h>
#include <winrt/Microsoft.UI.Xaml.Automation.h>
#include <winrt/Microsoft.UI.Xaml.Documents.h>
#include <winrt/Microsoft.UI.Xaml.Hosting.h>
#include <winrt/Microsoft.UI.Text.h>
#include <winrt/Windows.ApplicationModel.DataTransfer.h>
#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.System.h>
#include <winrt/Windows.UI.ViewManagement.h>
#include "ThemeResourceHelper.h"

using namespace winrt::Windows::Foundation;
using namespace winrt::Microsoft::UI::Xaml;
using namespace winrt::Microsoft::UI::Xaml::Controls;
using namespace winrt::Microsoft::UI::Xaml::Input;
using namespace winrt::Microsoft::UI::Xaml::Media;
using namespace winrt::Microsoft::UI::Xaml::Navigation;
using namespace winrt::Microsoft::UI::Xaml::Media::Imaging;
using namespace winrt::Windows::UI::Xaml::Interop;

namespace winrt::MImageNew::implementation {
using mimage::i18n::Tr;
namespace {
    constexpr int ImagePageSize = 96;
    constexpr double GroupedTileHeight = 200.0;
    constexpr double GroupedTileSlotWidth = 20.0;
    constexpr double GroupedTileSlotHeight = 204.0;
    constexpr double EstimatedItemsPerRow = 5.0;
    constexpr double EstimatedRowHeight = 224.0;
    constexpr int VisibleThumbnailRadius = 4;
    constexpr int NearThumbnailRadius = 8;

    ScrollViewer FindScrollViewer(DependencyObject const& root) {
        if (!root) return nullptr;
        if (auto scroll = root.try_as<ScrollViewer>()) return scroll;
        const int count = VisualTreeHelper::GetChildrenCount(root);
        for (int i = 0; i < count; ++i) {
            if (auto scroll = FindScrollViewer(VisualTreeHelper::GetChild(root, i))) {
                return scroll;
            }
        }
        return nullptr;
    }

    FrameworkElement FindNamedElement(DependencyObject const& root, std::wstring_view name) {
        if (!root) return nullptr;
        if (auto element = root.try_as<FrameworkElement>(); element && element.Name() == name)
            return element;
        const int count = VisualTreeHelper::GetChildrenCount(root);
        for (int i = 0; i < count; ++i)
            if (auto found = FindNamedElement(VisualTreeHelper::GetChild(root, i), name)) return found;
        return nullptr;
    }

    TypeName PageType(const wchar_t* name) {
        return { winrt::hstring(name), TypeKind::Metadata };
    }

    std::string BuildSearchTextPayload(
        const std::string& freeText,
        int topK,
        const std::string& serverMode,
        const std::vector<int64_t>* allowedIds) {
        using winrt::Windows::Data::Json::JsonArray;
        using winrt::Windows::Data::Json::JsonObject;
        using winrt::Windows::Data::Json::JsonValue;

        std::string clampedQuery = freeText;
        if (clampedQuery.size() > 512) {
            size_t cut = 512;
            while (cut > 0 && (static_cast<unsigned char>(clampedQuery[cut]) & 0xC0) == 0x80) {
                --cut;
            }
            clampedQuery = clampedQuery.substr(0, cut);
        }

        JsonObject req;
        req.Insert(L"query", JsonValue::CreateStringValue(winrt::to_hstring(clampedQuery)));
        req.Insert(L"top_k", JsonValue::CreateNumberValue(static_cast<double>(topK)));
        req.Insert(L"mode", JsonValue::CreateStringValue(winrt::to_hstring(serverMode)));
        if (allowedIds != nullptr) {
            JsonArray arr;
            for (int64_t id : *allowedIds) {
                arr.Append(JsonValue::CreateNumberValue(static_cast<double>(id)));
            }
            req.Insert(L"allowed_ids", arr);
        }
        return winrt::to_string(req.Stringify());
    }

#ifdef _DEBUG
    std::wstring ImageGridLogPath()
    {
        wchar_t tempPath[MAX_PATH]{};
        if (GetTempPathW(static_cast<DWORD>(std::size(tempPath)), tempPath) == 0) {
            return L"MImage_imagegrid_debug.log";
        }
        return std::wstring(tempPath) + L"MImage_imagegrid_debug.log";
    }
#endif

    void ImageGridDebugLog(const std::string& message)
    {
#ifdef _DEBUG
        std::ofstream log(fs::path(ImageGridLogPath()), std::ios::app);
        if (log) {
            log << message << "\n";
        }
#endif
        OutputDebugStringA(("MImage ImageGrid: " + message + "\n").c_str());
    }

    void ImageGridDebugLog(const std::string& context, winrt::hresult_error const& ex)
    {
        ImageGridDebugLog(context + " hresult=0x" + std::format("{:08X}", static_cast<uint32_t>(ex.code())) +
            " message=" + winrt::to_string(ex.message()));
    }

    std::string NonEmptyOrDash(const std::string& value) {
        return value.empty() ? "-" : value;
    }

    std::string FileSizeText(int64_t bytes) {
        constexpr double kb = 1024.0;
        constexpr double mb = kb * 1024.0;
        constexpr double gb = mb * 1024.0;

        std::ostringstream stream;
        stream.setf(std::ios::fixed);

        if (bytes >= static_cast<int64_t>(gb)) {
            stream.precision(2);
            stream << (bytes / gb) << " GB";
        } else if (bytes >= static_cast<int64_t>(mb)) {
            stream.precision(2);
            stream << (bytes / mb) << " MB";
        } else if (bytes >= static_cast<int64_t>(kb)) {
            stream.precision(1);
            stream << (bytes / kb) << " KB";
        } else {
            stream << bytes << " B";
        }

        return stream.str();
    }

    void AppendDetailLine(std::ostringstream& stream, const std::string& label, const std::string& value) {
        stream << label << ": " << NonEmptyOrDash(value) << "\n";
    }

    std::string FileTimeToIsoDate(FILETIME const& fileTime) {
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

    bool FileExists(const std::string& path) {
        if (path.empty()) {
            return false;
        }

        auto widePath = std::wstring(winrt::to_hstring(path));
        DWORD attributes = GetFileAttributesW(widePath.c_str());
        return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
    }

    bool IsBlankPlaceholderSource(std::wstring_view source) {
        return source.starts_with(L"ms-appx:///Assets/Blank.png");
    }

    winrt::hstring LoadingDotsText(int step) {
        switch (step % 3) {
        case 0: return Tr(L"正在加载.", L"Loading.");
        case 1: return Tr(L"正在加载..", L"Loading..");
        default: return Tr(L"正在加载...", L"Loading...");
        }
    }

    winrt::hstring ItemCountText(size_t count) {
        return winrt::to_hstring(count) + Tr(L" 个项目", count == 1 ? L" item" : L" items");
    }

    std::string FormatLoadFailureDisplay(const mimage::image::LoadFailure& failure) {
        using mimage::image::LoadError;
        std::string reason;
        switch (failure.kind) {
        case LoadError::None:
        case LoadError::Cancelled:
            return {};
        case LoadError::Timeout:
            reason = Tr("无法加载：加载超时，请重试或检查磁盘连接", "Loading timed out. Retry or check the drive connection.");
            break;
        case LoadError::Missing:
            reason = Tr("无法加载：文件不存在或所在磁盘未连接", "File missing or drive disconnected.");
            break;
        case LoadError::Access:
            reason = Tr("无法加载：无法读取文件（权限不足或被占用）", "Cannot read the file. Check permissions or whether the file is in use.");
            break;
        case LoadError::Empty:
            reason = Tr("无法加载：文件为空或已损坏", "The file is empty or damaged.");
            break;
        case LoadError::Changed:
            reason = Tr("无法加载：文件在加载过程中发生变化", "The file changed while loading.");
            break;
        case LoadError::Decode:
            if (failure.detail.find("超出安全上限") != std::string::npos) {
                reason = Tr("无法加载：", "Could not load: ") + mimage::ui::LoadFailureText(failure.detail);
            } else {
                reason = Tr("无法加载：文件损坏、解码错位或格式不支持", "The file may be damaged or unsupported.");
            }
            break;
        case LoadError::Cache:
            reason = Tr("无法加载：缓存写入失败（请检查磁盘空间）", "Could not write to the cache. Check free disk space.");
            break;
        default:
            if (failure.stage.find("decode worker") != std::string::npos) {
                reason = Tr("无法加载：隔离解码器异常已安全拦截", "The isolated decoder stopped unexpectedly.");
            } else {
                reason = Tr("无法加载：加载发生异常", "Could not load the file.");
            }
            break;
        }
        if (!failure.stage.empty()) {
            reason += "\n[" + mimage::ui::LoadFailureText(failure.stage) + "]";
        }
        return reason;
    }

    BitmapImage TileBitmapSource(winrt::hstring const& source) {
        if (IsBlankPlaceholderSource(std::wstring_view(source.c_str(), source.size()))) {
            return nullptr;
        }
        auto bitmap = BitmapImage(Uri(source));
        // Cached thumbnails (768px short edge) and FAST-01 small files (<=960px) are
        // already bounded on disk; avoid crushing portrait/tall images with a fixed DecodePixelHeight.
        return bitmap;
    }

    winrt::hstring FormatBadgeLabel(const std::string& filePath, bool includeVideoIcon = true) {
        std::string ext;
        auto dot = filePath.find_last_of('.');
        if (dot != std::string::npos && dot + 1 < filePath.size()) {
            ext = filePath.substr(dot + 1);
            for (char& c : ext) {
                c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            }
        }
        if (ext == "JPEG") ext = "JPG";
        if (ext == "TIFF") ext = "TIF";
        if (ext.empty()) ext = "IMG";
        if (includeVideoIcon && mimage::image::formats::IsVideoPath(filePath)) {
            return L"▶ " + winrt::to_hstring(ext);
        }
        return winrt::to_hstring(ext);
    }

    Image FindTileImage(Panel const& root) {
        if (!root) return nullptr;
        for (auto child : root.Children()) {
            if (auto image = child.try_as<Image>()) return image;
            if (auto border = child.try_as<Border>()) {
                if (auto innerImage = border.Child().try_as<Image>()) return innerImage;
            }
        }
        return nullptr;
    }
}

void ImageGridPage::RunImageDataLoad(uint64_t generation, ImageDataTask task) {
    CancelTimelineTarget();
    if (m_timelineRequest) m_timelineRequest->Cancel();
    auto request = std::make_shared<mimage::core::TimelineRequestContext>();
    request->generation = generation;
    m_timelineRequest = request;
    m_scheduledThumbnailWindow.clear();
    m_hasScheduledThumbnailWindow = false;
    auto dispatcher = DispatcherQueue();
    auto weakThis = get_weak();
    // Preserve the operation when the cached page is unloaded mid-query.
    m_resumeImageDataLoad = [this, task]() {
        m_isLoadingPage = true;
        RunImageDataLoad(m_imageLoadGeneration, task);
    };
    m_imageDataWorker.Submit(request,
        [request, task = std::move(task)]() {
            if (request->IsCancelled()) return;
            mimage::data::TimelineReadSession session(
                mimage::data::Database::Instance().OpenReadConnection(), request);
            mimage::data::ImageRepository repo(session.Handle());
            task(repo, request, session);
        },
        [weakThis, dispatcher, request]() {
            std::string message = "image data load failed";
            try { throw; }
            catch (const std::exception& error) { message += std::string(": ") + error.what(); }
            catch (...) {}
            mimage::core::DiagnosticLog::Write("GRID", message);
            dispatcher.TryEnqueue([weakThis, request]() {
                auto self = weakThis.get();
                if (!self || request->IsCancelled() ||
                    self->m_timelineRequest != request) return;
                self->m_isLoadingPage = false;
                self->m_resumeImageDataLoad = {};
                if (self->m_currentImages.empty()) {
                    self->EmptyMessage().Text(Tr(L"无法加载照片，请稍后重试", L"Could not load photos. Try again later."));
                    self->EmptyMessage().Visibility(Visibility::Visible);
                }
            });
        });
}

void ImageGridPage::ApplyLanguage() {
    using winrt::Microsoft::UI::Xaml::Automation::AutomationProperties;
    m_renderedEnglish = mimage::i18n::IsEnglish();
    Language(Tr(L"zh-CN", L"en-US"));
    GalleryTitle().Text(Tr(L"所有照片", L"All Photos"));
    AutomationProperties::SetName(MediaFilterBox(), Tr(L"媒体类型筛选", L"Media type"));
    AllMediaOption().Content(winrt::box_value(Tr(L"全部媒体", L"All media")));
    PhotosOption().Content(winrt::box_value(Tr(L"图片", L"Photos")));
    VideosOption().Content(winrt::box_value(Tr(L"视频", L"Videos")));
    AutomationProperties::SetName(SortOrderBox(), Tr(L"排序方式", L"Sort order"));
    NewestOption().Content(winrt::box_value(Tr(L"最新在前", L"Newest")));
    OldestOption().Content(winrt::box_value(Tr(L"最早在前", L"Oldest")));
    m_updatingMediaFilter = true;
    mimage::ui::RefreshSelectionText(MediaFilterBox());
    mimage::ui::RefreshSelectionText(SortOrderBox());
    m_updatingMediaFilter = false;
    ToolTipService::SetToolTip(SelectModeButton(), winrt::box_value(Tr(L"切换多选模式", L"Toggle multi-select")));
    SelectLabel().Text(Tr(L"多选", L"Select"));
    ToolTipService::SetToolTip(SlideshowButton(), winrt::box_value(Tr(L"从首张开始预览", L"Preview from the first photo")));
    AutomationProperties::SetName(InspectorToggleButton(), Tr(L"切换照片信息面板", L"Toggle photo details"));
    ToolTipService::SetToolTip(InspectorToggleButton(), winrt::box_value(Tr(L"切换照片信息面板", L"Toggle photo details")));
    EmptyMessage().Text(Tr(L"暂无照片，添加或拖入图片/文件夹即可开始整理", L"Add or drop photos or folders here to get started"));
    AutomationProperties::SetName(TimelineStartButton(), Tr(L"回到开头", L"Back to top"));
    ToolTipService::SetToolTip(TimelineStartButton(), winrt::box_value(Tr(L"回到最新照片", L"Go to the latest photo")));
    AutomationProperties::SetName(TimelineSlider(), Tr(L"按日期快速浏览照片", L"Browse photos by date"));
    ToolTipService::SetToolTip(TimelineSlider(), winrt::box_value(Tr(L"拖动时间轴，或用方向键跳转", L"Drag the timeline or use the arrow keys")));
    TimelineDate().Text(Tr(L"时间轴", L"Timeline"));
    InspectorEmptyTitle().Text(Tr(L"所有照片", L"All Photos"));
    OverviewLabel().Text(Tr(L"视图统计", L"Overview"));
    TotalLabel().Text(Tr(L"项目总数", L"Total"));
    LoadedLabel().Text(Tr(L"已加载项目", L"Loaded"));
    FilterLabel().Text(Tr(L"筛选状态", L"Filter"));
    InspectorEmptyFilterText().Text(Tr(L"全部媒体", L"All media"));
    ToolTipService::SetToolTip(InspectorPreviewArea(), winrt::box_value(Tr(L"双击进入大图预览", L"Double-click to preview")));
    PreviewButton().Content(winrt::box_value(Tr(L"预览", L"Preview")));
    LocateButton().Content(winrt::box_value(Tr(L"定位", L"Locate")));
    CopyButton().Content(winrt::box_value(Tr(L"复制", L"Copy")));
    RemoveSingleSelectionButton().Content(winrt::box_value(Tr(L"从索引移除", L"Remove from library")));
    TagsLabel().Text(Tr(L"标签", L"Tags"));
    InspectorNoTagsText().Text(Tr(L"暂无标签", L"No tags"));
    DetailsLabel().Text(Tr(L"基本信息", L"Details"));
    SizeLabel().Text(Tr(L"尺寸", L"Size"));
    FileSizeLabel().Text(Tr(L"文件大小", L"File size"));
    FormatLabel().Text(Tr(L"格式", L"Format"));
    TakenLabel().Text(Tr(L"拍摄时间", L"Taken"));
    ModifiedLabel().Text(Tr(L"修改时间", L"Modified"));
    CameraLabel().Text(Tr(L"相机", L"Camera"));
    LensLabel().Text(Tr(L"镜头", L"Lens"));
    ExposureLabel().Text(Tr(L"曝光参数", L"Exposure"));
    LocationLabel().Text(Tr(L"地点", L"Location"));
    PathLabel().Text(Tr(L"路径", L"Path"));
    BatchActionsLabel().Text(Tr(L"批量操作", L"Batch actions"));
    PreviewFirstButton().Content(winrt::box_value(Tr(L"打开首项预览 (Space)", L"Preview first (Space)")));
    CopySelectedPathsButton().Content(winrt::box_value(Tr(L"复制全部选中路径", L"Copy selected paths")));
    RemoveSelectionButton().Content(winrt::box_value(Tr(L"从索引移除选中项", L"Remove from library")));
    DeselectAllButton().Content(winrt::box_value(Tr(L"取消选择 (Esc)", L"Deselect all (Esc)")));
}

// 构造函数：初始化组件，配置导航缓存模式，绑定数据源并设置滚动防抖动定时器，订阅缩略图生成回调
ImageGridPage::ImageGridPage() {
    ImageGridDebugLog("ImageGridPage ctor begin");
    InitializeComponent();
    ApplyLanguage();
    m_seenRemovalRevision = RemovalRevision();
    mimage::ui::BindToolbarFeedback({SelectModeButton(), SlideshowButton(), InspectorToggleButton()});
    NavigationCacheMode(winrt::Microsoft::UI::Xaml::Navigation::NavigationCacheMode::Required);

    m_imageSources = winrt::single_threaded_observable_vector<winrt::hstring>();
    ImageGrid().ItemsSource(m_imageSources);
    m_renderedAspectFit =
        mimage::core::AppSettings::GetThumbnailAspectMode() ==
        mimage::core::ThumbnailAspectMode::Fit;

    ActualThemeChanged([weakThis = get_weak()](FrameworkElement const&, IInspectable const&) {
        if (auto self = weakThis.get()) {
            mimage::ui::ApplyThemeAccentButtonState(*self, self->SelectModeButton(), self->m_multiSelectClickMode);
            mimage::ui::ApplyThemeAccentButtonState(*self, self->InspectorToggleButton(), self->m_inspectorVisible, true);
            self->UpdateSelectionVisuals();
            if (self->m_groupByDate) {
                self->RebuildTimelineMarkers();
            }
            if (auto cardBrush = mimage::ui::LookupThemeBrush(*self, L"EagleCardSurfaceBrush")) {
                for (auto const& pooledTile : self->m_tileRecyclePool) {
                    if (pooledTile) {
                        pooledTile.Background(cardBrush);
                    }
                }
            }
        }
    });

    m_scrollDebounceTimer = DispatcherTimer();
    m_scrollDebounceTimer.Interval(std::chrono::milliseconds(300));
    m_scrollDebounceTimer.Tick([this](IInspectable const&, IInspectable const&) {
        m_scrollDebounceTimer.Stop();
        if (m_pendingScrollOffset >= 0) {
            auto target = m_pendingTimelineLoadTarget;
            if (!target.IsValid()) {
                target.requestedOffset = m_pendingScrollOffset;
            }
            m_pendingScrollOffset = -1;
            m_pendingTimelineLoadTarget = {};
            mimage::core::DiagnosticLog::Write(
                "GRID",
                "scroll debounce load targetIndex=" +
                    std::to_string(target.requestedOffset) +
                " bucket=" +
                    (target.fromTimelineBucket ? target.bucketKey : "-"));
            LoadImagePageAtOffset(target);
        }
    });

    m_viewportTimer = DispatcherTimer();
    m_viewportTimer.Interval(std::chrono::milliseconds(50));
    m_viewportTimer.Tick([this](IInspectable const&, IInspectable const&) {
        m_viewportTimer.Stop();
        ScheduleViewportThumbnails();
    });
    m_timelineInputTimer = DispatcherTimer();
    m_timelineInputTimer.Interval(std::chrono::milliseconds(180));
    m_timelineInputTimer.Tick([this](IInspectable const&, IInspectable const&) {
        m_timelineInputTimer.Stop();
        const int index = std::exchange(m_pendingTimelineIndex, -1);
        if (m_pageActive && index >= 0) JumpToTimelineIndex(index);
    });
    m_timelineAnchorTimer = DispatcherTimer();
    m_timelineAnchorTimer.Interval(std::chrono::milliseconds(mimage::core::timeline::TargetReach::IntervalMs));
    m_timelineAnchorTimer.Tick([this](IInspectable const&, IInspectable const&) { ConfirmTimelineTarget(); });
    m_loadingDotsTimer = DispatcherTimer();
    m_loadingDotsTimer.Interval(std::chrono::milliseconds(400));
    m_loadingDotsTimer.Tick([this](IInspectable const&, IInspectable const&) { TickLoadingDots(); });
    // A new user scroll supersedes confirmation of an earlier jump, including
    // wheel events already handled by ScrollViewer's own template.
    const auto cancelJump = PointerEventHandler([weakThis=get_weak()](IInspectable const&, PointerRoutedEventArgs const&) {
        if (auto self=weakThis.get()) {
            self->CancelTimelineTarget();
            self->m_timelineInputTimer.Stop();
            self->m_pendingTimelineIndex = -1;
        }
    });
    GroupedScroll().AddHandler(UIElement::PointerWheelChangedEvent(), winrt::box_value(cancelJump), true);
    GroupedScroll().AddHandler(UIElement::PointerPressedEvent(), winrt::box_value(cancelJump), true);
    GroupedScroll().AddHandler(UIElement::KeyDownEvent(), winrt::box_value(KeyEventHandler(
        [weakThis=get_weak()](IInspectable const&, KeyRoutedEventArgs const& args) {
            if (args.Handled()) return;
            using winrt::Windows::System::VirtualKey;
            if (args.Key() == VirtualKey::Up || args.Key() == VirtualKey::Down ||
                args.Key() == VirtualKey::PageUp || args.Key() == VirtualKey::PageDown ||
                args.Key() == VirtualKey::Home || args.Key() == VirtualKey::End) {
                if (auto self=weakThis.get()) {
                    self->CancelTimelineTarget();
                    self->m_timelineInputTimer.Stop();
                    self->m_pendingTimelineIndex = -1;
                }
            }
        })), true);
    TimelineStartButton().Click([weakThis=get_weak()](IInspectable const&, RoutedEventArgs const&) {
        if (auto self=weakThis.get()) self->JumpToTimelineIndex(0);
    });
    GroupedScroll().SizeChanged([this](IInspectable const&, SizeChangedEventArgs const&) {
        RelayoutPhotoGroups(true);
    });
    TimelineMarkers().SizeChanged([this](IInspectable const&, SizeChangedEventArgs const&) {
        RebuildTimelineMarkers();
    });
    SizeChanged([this](IInspectable const&, SizeChangedEventArgs const&) {
        QueueViewportThumbnails();
    });
    LayoutUpdated([this](IInspectable const&, IInspectable const&) {
        bool layoutChanged = false;
        if (!m_photoGroups.empty() && std::abs(PhotoContentWidth() - m_photoContentWidth) > 0.5) {
            RelayoutPhotoGroups(true);
            layoutChanged = true;
        }
        if (UpdateTimelineTrackGeometry()) {
            RebuildTimelineMarkers();
            layoutChanged = true;
        }
        if (layoutChanged || !m_hasScheduledThumbnailWindow) {
            QueueViewportThumbnails();
        }
    });
    ImageGrid().ContainerContentChanging([this](ListViewBase const&, ContainerContentChangingEventArgs const&) {
        QueueViewportThumbnails();
    });
    auto subscribeLibraryChanged = [this]() {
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
        m_libraryChangedToken = mimage::core::PhotoManager::Instance().AddLibraryChangedCallback(
            [weakThis = get_weak(), dispatcher]() {
                dispatcher.TryEnqueue([weakThis]() {
                    if (auto self = weakThis.get()) {
                        if (self->m_pageActive) {
                            self->RefreshCurrentView();
                        }
                    }
                });
            });
    };
    SubscribeThumbnailNotifications();
    subscribeLibraryChanged();
    Loaded([this, subscribeLibraryChanged](IInspectable const&, RoutedEventArgs const&) {
        m_pageActive = true;
        SubscribeThumbnailNotifications();
        subscribeLibraryChanged();
        if (m_resumeImageDataLoad) {
            auto resume = m_resumeImageDataLoad;
            resume();
        } else {
            // Preview navigation may have advanced the shared viewport.
            if (m_timelineRequest) m_timelineRequest->Cancel();
            m_timelineRequest = std::make_shared<mimage::core::TimelineRequestContext>();
            m_timelineRequest->generation = m_imageLoadGeneration;
            m_scheduledThumbnailWindow.clear();
            m_hasScheduledThumbnailWindow = false;
            QueueViewportThumbnails();
        }
    });
    Unloaded([this](IInspectable const&, RoutedEventArgs const&) {
        m_pageActive = false;
        CancelTimelineTarget();
        if (m_flatScroll) {
            m_flatScroll.ViewChanged(m_flatScrollToken);
            m_flatScroll = nullptr;
        }
        m_scrollDebounceTimer.Stop();
        m_viewportTimer.Stop();
        m_timelineInputTimer.Stop();
        if (m_loadingDotsTimer) m_loadingDotsTimer.Stop();
        m_pendingTimelineIndex = -1;
        m_suppressProgrammaticScroll = false;
        m_pendingScrollOffset = -1;
        m_pendingTimelineLoadTarget = {};
        if (m_timelineRequest) m_timelineRequest->Cancel();
        m_isLoadingPage = false;
        UnsubscribeThumbnailNotifications();
        if (m_libraryChangedToken != 0) {
            mimage::core::PhotoManager::Instance().RemoveLibraryChangedCallback(m_libraryChangedToken);
            m_libraryChangedToken = 0;
        }
    });

    LoadImages();
    ImageGridDebugLog("ImageGridPage ctor end");
}

ImageGridPage::~ImageGridPage() {
    if (m_libraryChangedToken != 0) {
        mimage::core::PhotoManager::Instance().RemoveLibraryChangedCallback(m_libraryChangedToken);
        m_libraryChangedToken = 0;
    }
    CancelTimelineTarget();
    if (m_timelineRequest) m_timelineRequest->Cancel();
    if (m_scrollDebounceTimer) m_scrollDebounceTimer.Stop();
    if (m_viewportTimer) m_viewportTimer.Stop();
    if (m_timelineInputTimer) m_timelineInputTimer.Stop();
    if (m_loadingDotsTimer) m_loadingDotsTimer.Stop();
    if (m_flatScroll) m_flatScroll.ViewChanged(m_flatScrollToken);
    UnsubscribeThumbnailNotifications();
}

void ImageGridPage::SubscribeThumbnailNotifications() {
    auto dispatcher = DispatcherQueue();
    if (!dispatcher) {
        dispatcher = winrt::Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread();
    }
    if (!dispatcher) {
        return;
    }
    auto& pm = mimage::core::PhotoManager::Instance();
    if (m_thumbnailFailureSubscriptionToken == 0) {
        m_thumbnailFailureSubscriptionToken = pm.AddThumbnailFailedCallback(
            [weakThis = get_weak(), dispatcher](int64_t id, const mimage::image::LoadFailure&) {
                dispatcher.TryEnqueue([weakThis, id] {
                    try {
                        if (auto current = weakThis.get(); current && current->m_pageActive)
                            current->UpdateTileFailure(id, mimage::core::PhotoManager::Instance().GetThumbnailFailure(id));
                    } catch (winrt::hresult_error const& ex) {
                        mimage::core::DiagnosticLog::Write("UI", "ThumbnailFailed UI error: " + winrt::to_string(ex.message()));
                    } catch (std::exception const& ex) {
                        mimage::core::DiagnosticLog::Write("UI", "ThumbnailFailed UI error: " + std::string(ex.what()));
                    } catch (...) {}
                });
            });
    }
    if (m_thumbnailSubscriptionToken == 0) {
        m_thumbnailSubscriptionToken = pm.AddThumbnailGeneratedCallback(
            [weakThis = get_weak(), dispatcher](int64_t imageId, const std::string& thumbPath) {
                dispatcher.TryEnqueue([weakThis, imageId, thumbPath]() {
                    try {
                        auto strong = weakThis.get();
                        if (!strong || !strong->m_pageActive) {
                            return;
                        }
                        strong->OnThumbnailGenerated(imageId, thumbPath);
                    } catch (winrt::hresult_error const& ex) {
                        mimage::core::DiagnosticLog::Write("UI", "ThumbnailGenerated UI error: " + winrt::to_string(ex.message()));
                    } catch (std::exception const& ex) {
                        mimage::core::DiagnosticLog::Write("UI", "ThumbnailGenerated UI error: " + std::string(ex.what()));
                    } catch (...) {}
                });
            });
    }
}

void ImageGridPage::UnsubscribeThumbnailNotifications() {
    if (m_thumbnailFailureSubscriptionToken) {
        mimage::core::PhotoManager::Instance().RemoveThumbnailGeneratedCallback(m_thumbnailFailureSubscriptionToken);
        m_thumbnailFailureSubscriptionToken = 0;
    }
    if (m_thumbnailSubscriptionToken == 0) {
        return;
    }
    mimage::core::PhotoManager::Instance().RemoveThumbnailGeneratedCallback(
        m_thumbnailSubscriptionToken);
    m_thumbnailSubscriptionToken = 0;
}

// 处理页面导航进入事件，根据传入的参数类型（如相册、GPS、地点名称或空白）来触发特定的图像加载逻辑
void ImageGridPage::OnNavigatedTo(NavigationEventArgs const& e) {
    const bool languageChanged = m_renderedEnglish != mimage::i18n::IsEnglish();
    if (languageChanged) ApplyLanguage();
    bool currentFit =
        mimage::core::AppSettings::GetThumbnailAspectMode() ==
        mimage::core::ThumbnailAspectMode::Fit;
    bool aspectChanged = currentFit != m_renderedAspectFit;
    m_renderedAspectFit = currentFit;

    if (e.NavigationMode() == winrt::Microsoft::UI::Xaml::Navigation::NavigationMode::Back) {
        if (languageChanged && m_activeViewKind == ActiveViewKind::AllPhotos) {
            LoadImages();
        } else if (languageChanged || m_seenRemovalRevision != RemovalRevision()) {
            RefreshCurrentView();
        } else if (aspectChanged && !m_currentImages.empty()) {
            RenderCurrentImages();
        } else {
            UpdateSelectionVisuals();
            UpdateInspectorPanel();
        }
        DispatcherQueue().TryEnqueue([weakThis = get_weak()] {
            if (auto self = weakThis.get()) {
                self->Focus(FocusState::Programmatic);
            }
        });
        return;
    }

    auto param = e.Parameter();
    if (!param) {
        if (languageChanged || m_currentAlbumId != -1 ||
            m_activeViewKind != ActiveViewKind::AllPhotos ||
            mimage::core::PhotoManager::Instance().GetImageCount() != m_totalImageCount) {
            m_currentAlbumId = -1;
            LoadImages();
        }
        else if (aspectChanged && !m_currentImages.empty()) {
            RenderCurrentImages();
        }
        return;
    }

    auto tag = winrt::unbox_value<winrt::hstring>(param);
    auto tagStr = winrt::to_string(tag);

    if (tagStr.starts_with("album_")) {
        auto idStr = tagStr.substr(6);
        int64_t albumId = std::stoll(idStr);
        m_currentAlbumId = albumId;
        LoadImagesForAlbum(albumId);
    } else if (tagStr.starts_with("gps_")) {
        m_currentAlbumId = -1;
        auto payload = tagStr.substr(4);
        auto sep = payload.find('_');
        if (sep != std::string::npos) {
            try {
                double latitude = std::stod(payload.substr(0, sep));
                double longitude = std::stod(payload.substr(sep + 1));
                LoadImagesForGpsCoordinate(latitude, longitude);
            } catch (...) {
                LoadImages();
            }
        } else {
            LoadImages();
        }
    } else if (tagStr.starts_with("location_")) {
        m_currentAlbumId = -1;
        auto locationName = tagStr.substr(9);
        LoadImagesForLocation(locationName);
    } else {
        m_currentAlbumId = -1;
        LoadImages();
    }
}

void ImageGridPage::PopulateGrid(const std::vector<mimage::models::ImageItem>& images) {
    m_incrementalMode = false;
    m_currentImages = images;
    m_thumbnailFocusIndex = 0;
    RenderCurrentImages();
}

void ImageGridPage::ClearRenderedImages() {
    m_tileFailurePanels.clear();
    m_loadingTileStartTick.clear();
    m_retriedTileIds.clear();
    if (m_loadingDotsTimer) m_loadingDotsTimer.Stop();

    // OPT-21: 先将卡片从旧 Canvas 视觉父容器中彻底解绑，再回收到对象复用池，避免同帧复用时报已有父容器错误或残留旧变换状态
    for (auto& group : m_photoGroups) {
        if (group.panel) {
            group.panel.Children().Clear();
        }
    }

    for (auto const& [id, tile] : m_groupTileByImageId) {
        if (tile && m_tileRecyclePool.size() < kMaxTileRecyclePoolSize) {
            if (auto grid = tile.try_as<Grid>(); grid && grid.Children().Size() >= 5) {
                if (auto img = grid.Children().GetAt(0).try_as<Image>()) {
                    img.Source(nullptr); // 及时释放位图源，防止驻留未压缩内存
                    img.Tag(nullptr);
                    try {
                        auto visual = winrt::Microsoft::UI::Xaml::Hosting::ElementCompositionPreview::GetElementVisual(img);
                        visual.StopAnimation(L"Scale");
                        visual.StopAnimation(L"Opacity");
                        visual.Scale({ 1.0f, 1.0f, 1.0f });
                        visual.Opacity(1.0f);
                    } catch (...) {}
                }
                ToolTipService::SetToolTip(grid, nullptr);
                grid.Tag(nullptr);
                m_tileRecyclePool.push_back(grid);
            }
        }
    }

    if (DateGroupsHost()) {
        ClearVisualTreeImages(DateGroupsHost());
    }
    if (ImageGrid()) {
        int count = ImageGrid().Items().Size();
        for (int i = 0; i < count; ++i) {
            auto container = ImageGrid().ContainerFromIndex(i);
            if (container) {
                ClearVisualTreeImages(container);
            }
        }
    }

    m_imageSources.Clear();
    DateGroupsHost().Children().Clear();
    m_groupSources.clear();
    m_filePaths.clear();
    m_imageIds.clear();
    m_sourceToFilePath.clear();
    m_sourceToImageId.clear();
    m_sourceToImageIndex.clear();
    m_groupTileByImageId.clear();
    m_groupImageByImageId.clear();
    m_photoGroups.clear();
    ++m_photoLayoutEpoch;
    m_topSpacer = nullptr;
    m_bottomSpacer = nullptr;
    m_activeGroupKey.clear();
}

void ImageGridPage::RenderCurrentImages() {
    m_renderedAspectFit =
        mimage::core::AppSettings::GetThumbnailAspectMode() ==
        mimage::core::ThumbnailAspectMode::Fit;
    ClearRenderedImages();
    RebuildTimelineMarkers();

    if (!m_preserveResultOrder) {
        auto images = m_currentImages;
        std::stable_sort(images.begin(), images.end(),
            [this](const auto& left, const auto& right) {
                auto leftKey = SortKey(left);
                auto rightKey = SortKey(right);
                if (m_sortAscending) {
                    return leftKey < rightKey;
                }
                return leftKey > rightKey;
            });
        m_currentImages = std::move(images);
    }

    if (m_currentImages.empty()) {
        EmptyMessage().Visibility(Visibility::Visible);
        ImageGrid().Visibility(Visibility::Collapsed);
        GroupedScroll().Visibility(Visibility::Collapsed);
        UpdateInspectorPanel();
        return;
    }

    EmptyMessage().Visibility(Visibility::Collapsed);

    ApplyThumbnailTemplate();
    if (m_groupByDate) {
        RenderGroupedImages();
    } else {
        RenderFlatImages();
    }
    QueueViewportThumbnails();
}

void ImageGridPage::ResetIncrementalImageLoad(bool groupByDate) {
    CancelTimelineTarget();
    m_scrollingTowardStart = false;
    m_lastGroupedOffset = 0;
    m_incrementalMode = true;
    m_groupByDate = groupByDate;
    m_loadedOffset = 0;
    m_renderedOffset = 0;
    m_totalImageCount = 0;
    m_pageCursorSortKey.clear();
    m_pageCursorId = 0;
    m_hasPageCursor = false;
    m_hasMoreImages = true;
    m_isLoadingPage = false;
    m_currentImages.clear();
    m_pendingScrollOffset = -1;
    m_pendingTimelineLoadTarget = {};
    m_lastTimelineJumpLoadTick = 0;
    m_lastTimelineJumpLoadBucketKey.clear();
    ClearRenderedImages();
    m_thumbnailFocusIndex = 0;
    m_scrollDebounceTimer.Stop();
    m_timelineBuckets.clear();
    m_timelineBucketsEstimatedHeight = 0.0;
    if (m_timelineInputTimer) m_timelineInputTimer.Stop();
    m_pendingTimelineIndex = -1;
    RebuildTimelineMarkers();

    EmptyMessage().Visibility(Visibility::Collapsed);
    ApplyThumbnailTemplate();
    if (m_groupByDate) {
        ImageGrid().Visibility(Visibility::Collapsed);
        GroupedScroll().Visibility(Visibility::Visible);
        if (auto scroll = GroupedScroll(); scroll && scroll.VerticalOffset() > 0.0) {
            scroll.ChangeView(nullptr, 0.0, nullptr, true);
        }
    } else {
        GroupedScroll().Visibility(Visibility::Collapsed);
        ImageGrid().Visibility(Visibility::Visible);
        ImageGrid().ItemsSource(m_imageSources);
    }

    LoadNextImagePage(true);
}

void ImageGridPage::LoadNextImagePage(bool reset) {
    if (!reset) {
        LoadNextImagePageAsync();
        return;
    }

    if (m_isLoadingPage) {
        return;
    }

    m_isLoadingPage = true;
    const auto generation = ++m_imageLoadGeneration;
    const int64_t albumId = m_currentAlbumId;
    const bool ascending = m_sortAscending;
    auto dispatcher = DispatcherQueue();
    auto weakThis = get_weak();

    RunImageDataLoad(
        generation,
        [generation, albumId, ascending, dispatcher, weakThis]
        (auto& repo, auto const& request, auto& session) {
            const int totalImageCount = albumId > 0
                ? repo.GetCountByAlbum(albumId)
                : repo.GetCount();
            session.Check();
            auto buckets = albumId > 0
                ? std::vector<mimage::models::TimelineBucket>{}
                : repo.GetTimelineBuckets(ascending);
            session.Check();
            std::vector<mimage::models::ImageItem> images;
            if (albumId > 0) {
                images = repo.GetByAlbum(albumId, ImagePageSize, 0, ascending);
            }
            else {
                images = repo.GetAll(ImagePageSize, 0, ascending);
            }

            session.Check();
            if (request->IsCancelled()) return;
            dispatcher.TryEnqueue(
                [generation, totalImageCount, request, buckets = std::move(buckets),
                 images = std::move(images), weakThis]() mutable {
                    auto self = weakThis.get();
                    if (!self || request->IsCancelled() || self->m_timelineRequest != request ||
                        self->m_imageLoadGeneration != generation) {
                        return;
                    }

                    self->m_loadedOffset = static_cast<int>(images.size());
                    self->m_renderedOffset = 0;
                    self->m_totalImageCount = totalImageCount;
                    self->RefreshTimelineBuckets(buckets);
                    self->m_hasMoreImages = images.size() >= ImagePageSize;
                    self->UpdatePageCursor(images);
                    self->m_currentImages.clear();
                    self->ClearRenderedImages();
                    self->m_resumeImageDataLoad = {};

                    ImageGridDebugLog(
                        "LoadNextImagePage reset count=" +
                        std::to_string(images.size()) +
                        " loadedOffset=" + std::to_string(self->m_loadedOffset));

                    if (images.empty()) {
                        self->m_isLoadingPage = false;
                        self->GalleryCount().Text(Tr(L"0 个项目", L"0 items"));
                        self->GalleryVisibleDate().Text(L"");
                        self->EmptyMessage().Visibility(Visibility::Visible);
                        self->ImageGrid().Visibility(Visibility::Collapsed);
                        self->GroupedScroll().Visibility(Visibility::Collapsed);
                        self->UpdateInspectorPanel();
                        return;
                    }

                    self->EmptyMessage().Visibility(Visibility::Collapsed);
                    self->GroupedScroll().Visibility(self->m_groupByDate ? Visibility::Visible : Visibility::Collapsed);
                    self->ImageGrid().Visibility(self->m_groupByDate ? Visibility::Collapsed : Visibility::Visible);
                    self->AddTopSpacer();
                    self->AppendImagePage(images);
                    self->AddBottomSpacer();
                    self->m_isLoadingPage = false;
                    self->QueueViewportThumbnails();
                });
        });
}

void ImageGridPage::LoadNextImagePageAsync() {
    if (m_isLoadingPage || !m_hasMoreImages) {
        return;
    }

    m_isLoadingPage = true;
    const auto generation = ++m_imageLoadGeneration;
    const int offset = m_loadedOffset;
    const int64_t albumId = m_currentAlbumId;
    const bool ascending = m_sortAscending;
    const bool hasCursor = m_hasPageCursor;
    const std::string cursorSortKey = m_pageCursorSortKey;
    const int64_t cursorId = m_pageCursorId;
    auto dispatcher = DispatcherQueue();
    auto weakThis = get_weak();

    RunImageDataLoad(
        generation,
        [generation, offset, albumId, ascending, hasCursor, cursorSortKey,
         cursorId, dispatcher, weakThis]
        (auto& repo, auto const& request, auto& session) {
            std::vector<mimage::models::ImageItem> images;
            if (albumId > 0 && hasCursor) {
                images = repo.GetByAlbumAfterCursor(
                    albumId,
                    ImagePageSize,
                    cursorSortKey,
                    cursorId,
                    ascending);
            }
            else if (albumId > 0) {
                images = repo.GetByAlbum(albumId, ImagePageSize, offset, ascending);
            }
            else if (hasCursor) {
                images = repo.GetAfterCursor(
                    ImagePageSize,
                    cursorSortKey,
                    cursorId,
                    ascending);
            }
            else {
                images = repo.GetAll(ImagePageSize, offset, ascending);
            }

            session.Check();
            if (request->IsCancelled()) return;
            dispatcher.TryEnqueue(
                [generation, offset, request, images = std::move(images), weakThis]() mutable {
                    auto self = weakThis.get();
                    if (!self || request->IsCancelled() || self->m_timelineRequest != request ||
                        self->m_imageLoadGeneration != generation) {
                        return;
                    }

                    if (self->m_scrollingTowardStart &&
                        self->m_currentImages.size() + images.size() > ImagePageSize * 2) {
                        // Do not let late forward prefetch evict the leading
                        // photos after the user has reversed direction.
                        self->m_isLoadingPage = false;
                        self->m_resumeImageDataLoad = {};
                        self->QueueViewportThumbnails();
                        return;
                    }
                    self->m_resumeImageDataLoad = {};
                    self->m_hasMoreImages = images.size() >= ImagePageSize;
                    self->m_loadedOffset = offset + static_cast<int>(images.size());
                    self->UpdatePageCursor(images);

                    ImageGridDebugLog(
                        "LoadNextImagePageAsync count=" + std::to_string(images.size()) +
                        " loadedOffset=" + std::to_string(self->m_loadedOffset));

                    if (images.empty()) {
                        self->m_isLoadingPage = false;
                        if (self->m_currentImages.empty()) {
                            self->EmptyMessage().Visibility(Visibility::Visible);
                            self->ImageGrid().Visibility(Visibility::Collapsed);
                            self->GroupedScroll().Visibility(Visibility::Collapsed);
                        }
                        return;
                    }

                    const auto anchor = self->CaptureViewportPhotoAnchor();
                    self->EmptyMessage().Visibility(Visibility::Collapsed);
                    self->RemoveBottomSpacer();
                    self->AddTopSpacer();
                    self->AppendImagePage(images);
                    self->TrimGroupedWindowToTail();
                    self->AddBottomSpacer();
                    self->RestoreViewportPhotoAnchor(anchor);
                    self->m_isLoadingPage = false;
                    self->QueueViewportThumbnails();
                });
        });
}

void ImageGridPage::LoadImagePageAtOffset(int offset) {
    TimelineLoadTarget target;
    target.requestedOffset = offset;
    LoadImagePageAtOffset(target);
}

void ImageGridPage::LoadImagePageAtOffset(TimelineLoadTarget target) {
    if (m_currentAlbumId > 0) {
        return;
    }

    if (m_totalImageCount <= 0) {
        return;
    }

    if (!target.IsValid()) {
        target.requestedOffset = m_renderedOffset;
    }

    int requestedOffset = std::clamp(
        target.requestedOffset,
        0,
        std::max(0, m_totalImageCount - 1));
    int previousOffset = m_renderedOffset;
    int offset = (requestedOffset / ImagePageSize) * ImagePageSize;
    int loadLimit = ImagePageSize;
    int bucketOffset = 0;
    if (target.fromTimelineBucket &&
        target.bucketEndOffset > target.bucketStartOffset) {
        int bucketStart = std::clamp(
            target.bucketStartOffset,
            0,
            std::max(0, m_totalImageCount - 1));
        int bucketEnd = std::clamp(
            target.bucketEndOffset,
            bucketStart + 1,
            m_totalImageCount);
        int maxBucketOffset = std::max(bucketStart, bucketEnd - ImagePageSize);
        int centeredOffset = requestedOffset - (ImagePageSize / 2);
        offset = std::clamp(centeredOffset, bucketStart, maxBucketOffset);
        loadLimit = std::clamp(bucketEnd - offset, 1, ImagePageSize);
        bucketOffset = std::max(0, offset - bucketStart);
    }
    if (target.preserveViewport) {
        const auto range = mimage::core::timeline::PreviousWindow(m_renderedOffset, m_totalImageCount);
        if (range.count <= 0) return;
        offset = range.first;
        loadLimit = range.count;
    }
    m_pendingScrollOffset = -1;
    m_pendingTimelineLoadTarget = {};
    m_isLoadingPage = true;
    const auto generation = ++m_imageLoadGeneration;
    const bool ascending = m_sortAscending;
    const bool fromTimelineBucket = target.fromTimelineBucket;
    const bool preserveViewport = target.preserveViewport;
    const std::string bucketKey = target.bucketKey;
    const double bucketLocalRatio = target.bucketLocalRatio;
    auto dispatcher = DispatcherQueue();
    auto weakThis = get_weak();

    RunImageDataLoad(
        generation,
        [generation, offset, requestedOffset, previousOffset, loadLimit,
         bucketOffset, ascending, fromTimelineBucket, bucketKey, bucketLocalRatio, preserveViewport,
         dispatcher, weakThis]
        (auto& repo, auto const& request, auto& session) {
            request->bucketKey = bucketKey;
            request->bucketStart = offset - bucketOffset;
            request->bucketEnd = offset + loadLimit;
            auto images = fromTimelineBucket && !bucketKey.empty()
                ? repo.GetImagesByTimelineBucket(
                    bucketKey,
                    loadLimit,
                    bucketOffset,
                    ascending)
                : repo.GetAll(
                    loadLimit,
                    offset,
                    ascending);
            session.Check();
            if (images.empty() && fromTimelineBucket) {
                images = repo.GetAll(loadLimit, offset, ascending);
            }
            session.Check();
            if (request->IsCancelled()) return;
            dispatcher.TryEnqueue(
                [generation, offset, requestedOffset, previousOffset,
                 loadLimit, bucketOffset, fromTimelineBucket, bucketKey, bucketLocalRatio, preserveViewport, request,
                 images = std::move(images), weakThis]() mutable {
                    auto self = weakThis.get();
                    if (!self || request->IsCancelled() || self->m_timelineRequest != request ||
                        self->m_imageLoadGeneration != generation) {
                        return;
                    }

                    const auto anchor = preserveViewport ? self->CaptureViewportPhotoAnchor() : ViewportPhotoAnchor{};
                    if (preserveViewport && (images.empty() || (anchor.id &&
                        std::none_of(images.begin(), images.end(), [&](auto const& image) { return image.id == anchor.id; })))) {
                        // The user moved beyond the overlap while SQL was running.
                        self->m_isLoadingPage = false;
                        self->m_resumeImageDataLoad = {};
                        self->QueueViewportThumbnails();
                        return;
                    }
                    self->m_currentImages.clear();
                    self->ClearRenderedImages();
                    self->m_renderedOffset = offset;
                    self->m_loadedOffset = offset + static_cast<int>(images.size());
                    self->m_hasMoreImages =
                        self->m_loadedOffset < self->m_totalImageCount;
                    self->UpdatePageCursor(images);
                    size_t focusIndex = images.empty()
                        ? 0
                        : static_cast<size_t>(std::clamp(
                            requestedOffset - offset,
                            0,
                            static_cast<int>(images.size()) - 1));
                    self->m_thumbnailFocusIndex = focusIndex;
                    mimage::core::DiagnosticLog::Write(
                        "GRID",
                        "load target render target before thumbnail schedule requestedIndex=" +
                            std::to_string(requestedOffset) +
                        " pageOffset=" + std::to_string(offset) +
                        " limit=" + std::to_string(loadLimit) +
                        " bucketOffset=" + std::to_string(bucketOffset) +
                        " focusIndex=" + std::to_string(focusIndex) +
                        " count=" + std::to_string(images.size()) +
                        " bucket=" +
                            (fromTimelineBucket ? bucketKey : "-") +
                        " bucketLocalRatio=" +
                            std::to_string(bucketLocalRatio) +
                        " generation=" +
                            std::to_string(self->m_thumbnailViewportGeneration));

                    ImageGridDebugLog(
                        "LoadImagePageAtOffset offset=" + std::to_string(offset) +
                        " count=" + std::to_string(images.size()));

                    self->EmptyMessage().Visibility(
                        images.empty() ? Visibility::Visible : Visibility::Collapsed);
                    self->GroupedScroll().Visibility(self->m_groupByDate ? Visibility::Visible : Visibility::Collapsed);
                    self->ImageGrid().Visibility(self->m_groupByDate ? Visibility::Collapsed : Visibility::Visible);
                    self->AddTopSpacer();
                    self->AppendImagePage(images);
                    self->AddBottomSpacer();
                    if (preserveViewport) self->RestoreViewportPhotoAnchor(anchor);
                    else self->AnchorGroupedScrollToTimelineTarget(requestedOffset, generation);
                    self->m_isLoadingPage = false;
                    self->m_resumeImageDataLoad = {};
                    self->QueueViewportThumbnails();
                });
        });
}

void ImageGridPage::CancelTimelineTarget() {
    m_timelineAnchor.Cancel();
    if (m_timelineAnchorTimer) m_timelineAnchorTimer.Stop();
    m_suppressProgrammaticScroll = false;
}

void ImageGridPage::AnchorGroupedScrollToTimelineTarget(int requestedOffset, uint64_t generation) {
    CancelTimelineTarget();
    if (!m_groupByDate || !m_pageActive || requestedOffset < 0 || m_currentImages.empty()) return;
    // A later user intent may still be in the input debounce interval.
    if (m_pendingTimelineIndex >= 0 || m_pendingScrollOffset >= 0) return;
    ++m_photoLayoutEpoch; // Invalidate any queued resize-preservation anchor.
    m_timelineAnchor.Begin(requestedOffset, generation);
    m_timelineAnchorTimer.Start();
    auto request = m_timelineRequest;
    const auto version = m_timelineAnchor.version;
    DispatcherQueue().TryEnqueue([weakThis=get_weak(), generation, request, version]() {
        if (auto self=weakThis.get(); self && self->m_pageActive && self->m_timelineAnchor.Active() &&
            self->m_timelineAnchor.version == version &&
            self->m_timelineAnchor.generation == generation && self->m_timelineRequest == request &&
            request && !request->IsCancelled()) {
            self->GroupedScroll().UpdateLayout();
            self->ConfirmTimelineTarget();
        }
    });
}

void ImageGridPage::ConfirmTimelineTarget() {
    using namespace mimage::core::timeline;
    if (!m_timelineAnchor.Active() || !m_pageActive || !m_groupByDate || !m_timelineRequest ||
        m_timelineRequest->IsCancelled() || m_timelineAnchor.generation != m_imageLoadGeneration) {
        CancelTimelineTarget();
        return;
    }
    const int target = m_timelineAnchor.index;
    const int attempt = m_timelineAnchor.attempts + 1;
    auto scroll = GroupedScroll();
    FrameworkElement tile{nullptr};
    if (ContainsIndex(target, m_renderedOffset, m_currentImages.size())) {
        auto found = m_groupTileByImageId.find(m_currentImages[target - m_renderedOffset].id);
        if (found != m_groupTileByImageId.end()) tile = found->second;
    }
    Rect bounds{};
    bool realized = tile && tile.ActualWidth() > 0 && tile.ActualHeight() > 0;
    try {
        if (realized) bounds = tile.TransformToVisual(scroll).TransformBounds(
            Rect{0,0,static_cast<float>(tile.ActualWidth()),static_cast<float>(tile.ActualHeight())});
    } catch (winrt::hresult_error const&) { realized = false; }
    const auto result = m_timelineAnchor.Observe(realized, bounds.Y, bounds.Height, scroll.ViewportHeight());
    if (result != ReachResult::Pending) {
        m_timelineAnchorTimer.Stop();
        m_suppressProgrammaticScroll = false;
        mimage::core::DiagnosticLog::Write("GRID", "timeline target " +
            std::string(result == ReachResult::Reached ? "reached" : "not visible after retry limit") +
            " index=" + std::to_string(target) + " attempts=" + std::to_string(attempt));
        if (result == ReachResult::Reached) UpdateTimelinePosition();
        else GalleryVisibleDate().Text(Tr(L"无法定位照片：布局尚未就绪，请重试", L"The layout is still loading. Try again."));
        QueueViewportThumbnails();
        return;
    }
    // ChangeView accepting an offset is not proof of arrival. Observe the
    // realized tile again on the next dispatcher tick, as Photos does.
    if (realized) ScrollToPhoto(m_currentImages[target - m_renderedOffset].id);
    else scroll.InvalidateMeasure();
    QueueViewportThumbnails();
}

void ImageGridPage::AppendImagePage(const std::vector<mimage::models::ImageItem>& images) {
    for (auto const& img : images) {
        m_currentImages.push_back(img);
        if (m_groupByDate) {
            AppendGroupedImage(img);
        } else {
            m_imageSources.Append(AddImageSource(img));
        }
    }
    if (m_groupByDate) RelayoutPhotoGroups();
    GalleryCount().Text(ItemCountText(m_incrementalMode ? m_totalImageCount : m_currentImages.size()));
    UpdateInspectorPanel();
}

void ImageGridPage::UpdatePageCursor(
    const std::vector<mimage::models::ImageItem>& images) {
    if (images.empty()) {
        return;
    }

    auto const& last = images.back();
    m_pageCursorSortKey = SortKey(last);
    m_pageCursorId = last.id;
    m_hasPageCursor = true;
}

ImageGridPage::ViewportPhotoAnchor ImageGridPage::CaptureViewportPhotoAnchor() {
    ViewportPhotoAnchor nearest;
    double distance = std::numeric_limits<double>::max();
    const double viewport = GroupedScroll().ViewportHeight();
    for (const auto& image : m_currentImages) {
        auto found = m_groupTileByImageId.find(image.id);
        if (found == m_groupTileByImageId.end() || found->second.ActualHeight() <= 0) continue;
        const auto bounds = found->second.TransformToVisual(GroupedScroll()).TransformBounds(
            Rect{0,0,static_cast<float>(found->second.ActualWidth()),static_cast<float>(found->second.ActualHeight())});
        if (bounds.Y + bounds.Height > 0 && bounds.Y < viewport) return {image.id, bounds.Y};
        if (std::abs(bounds.Y) < distance) { nearest = {image.id, bounds.Y}; distance = std::abs(bounds.Y); }
    }
    return nearest;
}

void ImageGridPage::RestoreViewportPhotoAnchor(ViewportPhotoAnchor const& anchor) {
    if (!anchor.id) return;
    // One layout compensation at data commit; never a target-reach loop.
    // An off-screen anchor retains the user's position rather than pulling it into view.
    m_preservingViewport = true;
    try {
        GroupedScroll().UpdateLayout();
        ScrollToPhoto(anchor.id, anchor.top);
        m_lastGroupedOffset = GroupedScroll().VerticalOffset();
    } catch (...) { m_preservingViewport = false; throw; }
    m_preservingViewport = false;
}

double ImageGridPage::FirstPhotoTop() {
    if (m_currentImages.empty()) return std::numeric_limits<double>::quiet_NaN();
    auto found = m_groupTileByImageId.find(m_currentImages.front().id);
    if (found == m_groupTileByImageId.end() || found->second.ActualHeight() <= 0)
        return std::numeric_limits<double>::quiet_NaN();
    return found->second.TransformToVisual(GroupedScroll()).TransformPoint(Point{0,0}).Y;
}

void ImageGridPage::LoadPreviousImageWindow() {
    if (m_isLoadingPage || m_renderedOffset <= 0 || m_currentAlbumId > 0) return;
    m_scrollDebounceTimer.Stop();
    TimelineLoadTarget target;
    target.requestedOffset = m_renderedOffset - 1;
    target.preserveViewport = true;
    mimage::core::DiagnosticLog::Write("GRID", "prepend window preserving viewport first=" +
        std::to_string(m_renderedOffset) + " firstTop=" + std::to_string(FirstPhotoTop()));
    LoadImagePageAtOffset(target);
}

void ImageGridPage::TrimGroupedWindowToTail() {
    constexpr size_t MaxRenderedGroupedItems = ImagePageSize * 2;
    if (!m_groupByDate || m_currentAlbumId > 0 || m_currentImages.size() <= MaxRenderedGroupedItems) return;
    const size_t removeCount = m_currentImages.size() - MaxRenderedGroupedItems;
    m_currentImages.erase(m_currentImages.begin(), m_currentImages.begin() + static_cast<std::ptrdiff_t>(removeCount));
    m_renderedOffset += static_cast<int>(removeCount);
    ClearRenderedImages();
    AddTopSpacer();
    for (auto const& image : m_currentImages) AppendGroupedImage(image);
    RelayoutPhotoGroups();
    // The caller restores its pre-append anchor after reinstalling the spacer.
}

uint64_t ImageGridPage::BeginThumbnailViewport() {
    m_thumbnailViewportGeneration =
        mimage::core::PhotoManager::Instance().BeginThumbnailViewport();
    mimage::core::DiagnosticLog::Write(
        "GRID",
        "activate viewport generation=" + std::to_string(m_thumbnailViewportGeneration) +
        " renderedOffset=" + std::to_string(m_renderedOffset) +
        " loadedOffset=" + std::to_string(m_loadedOffset));
    return m_thumbnailViewportGeneration;
}

void ImageGridPage::QueueViewportThumbnails() {
    if (!m_pageActive || !m_viewportTimer) return;
    if (!m_groupByDate && !m_flatScroll) {
        m_flatScroll = FindScrollViewer(ImageGrid());
        if (m_flatScroll) {
            m_flatScrollToken = m_flatScroll.ViewChanged(
                [weakThis = get_weak()](IInspectable const&, ScrollViewerViewChangedEventArgs const&) {
                    if (auto self = weakThis.get()) self->QueueViewportThumbnails();
                });
        }
    }
    // Coalesce repeated layout/scroll events without trailing-only starvation.
    if (!m_viewportTimer.IsEnabled()) m_viewportTimer.Start();
}

void ImageGridPage::ScheduleViewportThumbnails() {
    if (!m_pageActive || m_currentImages.empty() || m_isLoadingPage) return;
    if (!m_timelineRequest || m_timelineRequest->IsCancelled()) return;
    UpdateTimelinePosition();

    struct Candidate { int64_t id; bool visible; double distance; };
    std::vector<Candidate> candidates;
    auto viewport = m_groupByDate ? GroupedScroll().as<FrameworkElement>()
                                 : ImageGrid().as<FrameworkElement>();
    const double viewportHeight = m_groupByDate
        ? GroupedScroll().ViewportHeight()
        : (m_flatScroll ? m_flatScroll.ViewportHeight() : viewport.ActualHeight());
    bool hasGeometry = false;
    for (size_t index = 0; index < m_currentImages.size(); ++index) {
        auto const& image = m_currentImages[index];
        FrameworkElement tile{ nullptr };
        if (m_groupByDate) {
            auto found = m_groupTileByImageId.find(image.id);
            if (found != m_groupTileByImageId.end()) tile = found->second;
        } else {
            tile = ImageGrid().ContainerFromIndex(static_cast<int>(index)).try_as<FrameworkElement>();
        }
        if (!tile || tile.ActualHeight() <= 0 || tile.ActualWidth() <= 0 || viewportHeight <= 0) continue;
        // OPT-21: 检查 tile 是否真正挂载在视觉树中，避免 TransformToVisual 抛出 COM 异常打乱 UI 调度
        if (!tile.Parent()) continue;
        try {
            auto bounds = tile.TransformToVisual(viewport).TransformBounds(Rect{
                0, 0, static_cast<float>(tile.ActualWidth()), static_cast<float>(tile.ActualHeight()) });
            hasGeometry = true;
            auto band = mimage::core::ClassifyThumbnail(bounds.Y, bounds.Height, viewportHeight);
            if (band != mimage::core::ThumbnailBand::Outside) {
                candidates.push_back({ image.id, band == mimage::core::ThumbnailBand::Visible,
                    std::abs(bounds.Y + bounds.Height * 0.5 - viewportHeight * 0.5) });
            }
        } catch (winrt::hresult_error const&) {
            // The container can leave the visual tree during window replacement.
        }
    }

    std::vector<std::pair<int64_t, bool>> window;
    for (auto const& candidate : candidates) window.emplace_back(candidate.id, candidate.visible);
    if (!hasGeometry) {
        // Before first arrange, retain a small focal fallback. LayoutUpdated
        // replaces it with actual visible/expanded bounds after arrange.
        const size_t focus = std::min(m_thumbnailFocusIndex, m_currentImages.size() - 1);
        const size_t first = focus > NearThumbnailRadius ? focus - NearThumbnailRadius : 0;
        const size_t last = std::min(m_currentImages.size(), focus + NearThumbnailRadius + 1);
        for (size_t index = first; index < last; ++index) {
            window.emplace_back(m_currentImages[index].id,
                std::abs(static_cast<int>(index) - static_cast<int>(focus)) <= VisibleThumbnailRadius);
        }
    }
    auto& pm = mimage::core::PhotoManager::Instance();
    if (m_hasScheduledThumbnailWindow && window == m_scheduledThumbnailWindow &&
        m_thumbnailViewportGeneration == pm.CurrentThumbnailViewportGeneration()) return;

    const uint64_t scheduleNowTick = GetTickCount64();
    for (auto const& [id, visible] : window) {
        if (m_loadingTileStartTick.contains(id)) {
            bool wasInWindow = std::any_of(
                m_scheduledThumbnailWindow.begin(),
                m_scheduledThumbnailWindow.end(),
                [id](auto const& prev) { return prev.first == id; });
            if (!wasInWindow) {
                m_loadingTileStartTick[id] = scheduleNowTick;
            }
        }
    }
    m_scheduledThumbnailWindow = window;
    m_hasScheduledThumbnailWindow = true;
    BeginThumbnailViewport();
    const auto request = m_timelineRequest;
    auto shouldCancel = [request] { return request->IsCancelled(); };
    // High is LIFO: submit far-to-near so the center is decoded first.
    std::stable_sort(candidates.begin(), candidates.end(), [](auto const& a, auto const& b) {
        return a.distance > b.distance;
    });
    if (hasGeometry) {
        for (auto const& candidate : candidates) {
            pm.RequestThumbnail(candidate.id, candidate.visible
                ? mimage::task::TaskPriority::High : mimage::task::TaskPriority::Normal,
                m_thumbnailViewportGeneration, shouldCancel);
        }
    } else {
        for (auto const& [id, visible] : window) {
            pm.RequestThumbnail(id, visible ? mimage::task::TaskPriority::High
                : mimage::task::TaskPriority::Normal, m_thumbnailViewportGeneration, shouldCancel);
        }
    }
    mimage::core::DiagnosticLog::Write("GRID",
        "actual viewport thumbnail window count=" + std::to_string(window.size()) +
        " geometry=" + std::to_string(hasGeometry ? 1 : 0) +
        " generation=" + std::to_string(m_thumbnailViewportGeneration));
}

void ImageGridPage::RemoveBottomSpacer() {
    if (!m_bottomSpacer) {
        return;
    }

    auto children = DateGroupsHost().Children();
    if (children.Size() > 0 && children.GetAt(children.Size() - 1) == m_bottomSpacer) {
        children.RemoveAtEnd();
    }
    m_bottomSpacer = nullptr;
}

void ImageGridPage::AddTopSpacer() {
    if (m_topSpacer || m_currentAlbumId > 0 || m_totalImageCount <= 0) {
        return;
    }

    m_topSpacer = Border();
    m_topSpacer.Background(SolidColorBrush(winrt::Windows::UI::Color{ 0, 0, 0, 0 }));
    DateGroupsHost().Children().Append(m_topSpacer);
    UpdateScrollSpacers();
}

void ImageGridPage::AddBottomSpacer() {
    if (m_currentAlbumId > 0 || m_totalImageCount <= 0) {
        return;
    }

    RemoveBottomSpacer();
    m_bottomSpacer = Border();
    m_bottomSpacer.Background(SolidColorBrush(winrt::Windows::UI::Color{ 0, 0, 0, 0 }));
    DateGroupsHost().Children().Append(m_bottomSpacer);
    UpdateScrollSpacers();
}

void ImageGridPage::UpdateScrollSpacers() {
    if (m_topSpacer) {
        double topHeight = EstimateTimelineBucketRangeHeight(0, m_renderedOffset);
        if (topHeight <= 0.0) {
            topHeight = EstimateGroupedContentHeight(m_renderedOffset);
        }
        m_topSpacer.Height(topHeight);
    }
    if (m_bottomSpacer) {
        double bottomHeight = EstimateTimelineBucketRangeHeight(
            m_loadedOffset,
            m_totalImageCount);
        if (bottomHeight <= 0.0) {
            bottomHeight = EstimateGroupedContentHeight(
                std::max(0, m_totalImageCount - m_loadedOffset));
        }
        m_bottomSpacer.Height(bottomHeight);
    }
}

double ImageGridPage::EstimateGroupedContentHeight(int count) {
    if (count <= 0) {
        return 0.0;
    }

    double averageRatio = 1.0;
    if (mimage::core::AppSettings::GetThumbnailAspectMode() ==
        mimage::core::ThumbnailAspectMode::Fit && !m_currentImages.empty()) {
        double total = 0;
        for (auto const& image : m_currentImages) {
            const double ratio = image.aspectRatio();
            total += std::isfinite(ratio) && ratio > 0 ? std::clamp(ratio,0.56,3.0) : 1.0;
        }
        averageRatio = total / m_currentImages.size();
    }
    const double width = PhotoContentWidth();
    const double perRow = std::max(1.0,std::floor((width+14)/(280*averageRatio+14)));
    const double height = std::min(width/averageRatio,
        std::clamp((width-(perRow-1)*14)/(perRow*averageRatio),112.0,800.0));
    // Off-screen spacers remain estimates; date jumps use real realized tile bounds.
    return std::max(1.0,std::ceil(count/perRow)*(height+14)-14);
}

double ImageGridPage::RemainingToRenderedWindowEnd() {
    auto scroll = GroupedScroll();
    const double viewportHeight = std::max(scroll.ViewportHeight(), scroll.ActualHeight());
    const double viewportBottom = scroll.VerticalOffset() + viewportHeight;

    double bottomSpacerHeight = 0.0;
    if (m_bottomSpacer) {
        bottomSpacerHeight = std::max(m_bottomSpacer.ActualHeight(), m_bottomSpacer.Height());
    }

    double renderedWindowEnd = DateGroupsHost().ActualHeight() - bottomSpacerHeight;
    if (renderedWindowEnd <= 1.0) {
        const double topSpacerHeight = m_topSpacer
            ? std::max(m_topSpacer.ActualHeight(), m_topSpacer.Height())
            : 0.0;
        renderedWindowEnd = topSpacerHeight +
            EstimateGroupedContentHeight(static_cast<int>(m_currentImages.size()));
    }

    return renderedWindowEnd - viewportBottom;
}

void ImageGridPage::RefreshTimelineBuckets(
    const std::vector<mimage::models::TimelineBucket>& buckets) {
    m_timelineBuckets.clear();
    m_timelineBucketsEstimatedHeight = 0.0;

    if (m_currentAlbumId > 0) {
        return;
    }

    m_timelineBuckets.reserve(buckets.size());
    for (auto const& bucket : buckets) {
        if (bucket.count <= 0) {
            continue;
        }
        TimelineBucketRuntime runtime;
        runtime.key = bucket.key;
        runtime.count = bucket.count;
        m_timelineBuckets.push_back(std::move(runtime));
    }

    RebuildTimelineBucketGeometry();
    int bucketItemCount = 0;
    for (auto const& bucket : m_timelineBuckets) {
        bucketItemCount += bucket.count;
    }

    mimage::core::DiagnosticLog::Write(
        "GRID",
        "timeline buckets refreshed count=" +
            std::to_string(m_timelineBuckets.size()) +
        " itemCount=" + std::to_string(bucketItemCount) +
        " estimatedHeight=" +
            std::to_string(m_timelineBucketsEstimatedHeight) +
        " ascending=" + std::to_string(m_sortAscending ? 1 : 0));
}

void ImageGridPage::RebuildTimelineBucketGeometry() {
    int offset = 0;
    double top = 0.0;
    for (auto& bucket : m_timelineBuckets) {
        bucket.startOffset = offset;
        bucket.endOffset = offset + bucket.count;
        bucket.estimatedHeight = EstimateGroupedContentHeight(bucket.count);
        if (bucket.estimatedHeight <= 0.0) {
            bucket.estimatedHeight = GroupedTileSlotHeight;
        }
        bucket.top = top;
        bucket.bottom = top + bucket.estimatedHeight;
        offset = bucket.endOffset;
        top = bucket.bottom;
    }
    m_timelineBucketsEstimatedHeight = top;
    RebuildTimelineMarkers();
}

bool ImageGridPage::HasTimelineBucketTargeting() const {
    return m_currentAlbumId <= 0 &&
        m_groupByDate &&
        m_totalImageCount > ImagePageSize &&
        !m_timelineBuckets.empty() &&
        m_timelineBucketsEstimatedHeight > 1.0;
}

ImageGridPage::TimelineLoadTarget ImageGridPage::TargetOffsetFromTimelineBuckets(
    double verticalOffset,
    double scrollableHeight) {

    TimelineLoadTarget target;
    if (!HasTimelineBucketTargeting() || scrollableHeight <= 1.0) {
        target.requestedOffset = m_renderedOffset;
        return target;
    }

    const double ratio = std::clamp(verticalOffset / scrollableHeight, 0.0, 1.0);
    const double targetY = ratio * m_timelineBucketsEstimatedHeight;

    auto selected = m_timelineBuckets.end();
    for (auto it = m_timelineBuckets.begin(); it != m_timelineBuckets.end(); ++it) {
        if (targetY < it->bottom) {
            selected = it;
            break;
        }
    }
    if (selected == m_timelineBuckets.end()) {
        selected = std::prev(m_timelineBuckets.end());
    }

    const double bucketHeight = std::max(1.0, selected->estimatedHeight);
    const double localRatio = std::clamp(
        (targetY - selected->top) / bucketHeight,
        0.0,
        1.0);
    const int localOffset = static_cast<int>(std::round(
        localRatio * std::max(0, selected->count - 1)));
    const int maxOffset = std::max(0, m_totalImageCount - 1);
    const int targetOffset = std::clamp(
        selected->startOffset + localOffset,
        0,
        maxOffset);
    target.requestedOffset = targetOffset;
    target.bucketStartOffset = selected->startOffset;
    target.bucketEndOffset = selected->endOffset;
    target.bucketLocalRatio = localRatio;
    target.bucketKey = selected->key;
    target.fromTimelineBucket = true;

    if (selected->key != m_lastTimelineBucketLogKey ||
        std::abs(targetOffset - m_lastTimelineBucketLogTarget) >= ImagePageSize) {
        m_lastTimelineBucketLogKey = selected->key;
        m_lastTimelineBucketLogTarget = targetOffset;
        mimage::core::DiagnosticLog::Write(
            "GRID",
            "timeline bucket target verticalOffset=" +
                std::to_string(verticalOffset) +
            " scrollableHeight=" + std::to_string(scrollableHeight) +
            " ratio=" + std::to_string(ratio) +
            " bucket=" + selected->key +
            " bucketStart=" + std::to_string(selected->startOffset) +
            " bucketEnd=" + std::to_string(selected->endOffset) +
            " targetIndex=" + std::to_string(targetOffset));
    }

    return target;
}

double ImageGridPage::EstimateTimelineBucketRangeHeight(
    int startOffset,
    int endOffset) const {

    if (!HasTimelineBucketTargeting() || startOffset >= endOffset) {
        return 0.0;
    }

    const int clampedStart = std::clamp(startOffset, 0, m_totalImageCount);
    const int clampedEnd = std::clamp(endOffset, 0, m_totalImageCount);
    if (clampedStart >= clampedEnd) {
        return 0.0;
    }

    double totalHeight = 0.0;
    for (auto const& bucket : m_timelineBuckets) {
        const int overlapStart = std::max(clampedStart, bucket.startOffset);
        const int overlapEnd = std::min(clampedEnd, bucket.endOffset);
        if (overlapStart >= overlapEnd || bucket.count <= 0) {
            continue;
        }

        const double fraction = static_cast<double>(overlapEnd - overlapStart) /
            static_cast<double>(bucket.count);
        totalHeight += bucket.estimatedHeight * std::clamp(fraction, 0.0, 1.0);
    }
    return totalHeight;
}

ImageGridPage::TimelineLoadTarget ImageGridPage::TargetOffsetFromScrollPosition() {
    TimelineLoadTarget target;
    if (m_totalImageCount <= ImagePageSize) {
        target.requestedOffset = 0;
        return target;
    }

    auto scroll = GroupedScroll();
    auto scrollable = scroll.ScrollableHeight();
    if (scrollable <= 1.0) {
        target.requestedOffset = m_renderedOffset;
        return target;
    }

    if (HasTimelineBucketTargeting()) {
        return TargetOffsetFromTimelineBuckets(
            scroll.VerticalOffset(),
            scrollable);
    }

    double ratio = std::clamp(scroll.VerticalOffset() / scrollable, 0.0, 1.0);
    int maxOffset = std::max(0, m_totalImageCount - 1);
    target.requestedOffset = static_cast<int>(std::round(ratio * maxOffset));
    return target;
}

void ImageGridPage::AppendGroupedImage(const mimage::models::ImageItem& image) {
    // Photos GalleryView keeps a fixed visible-date header, rather than
    // inserting date headings between photos. Preserve collection order.
    const std::string key = "gallery";
    if (m_photoGroups.empty() || key != m_photoGroups.back().key) {
        auto panel = Canvas();
        panel.HorizontalAlignment(HorizontalAlignment::Left);
        DateGroupsHost().Children().Append(panel);
        m_photoGroups.push_back({ key, panel, {}, {}, {} });
    }
    auto tile = BuildImageTile(image, true);
    tile.Margin(ThicknessHelper::FromUniformLength(0));
    auto& group = m_photoGroups.back();
    group.ratios.push_back(mimage::core::AppSettings::GetThumbnailAspectMode() ==
        mimage::core::ThumbnailAspectMode::Fit ? image.aspectRatio() : 1.0);
    group.tiles.push_back(tile);
    group.imageIds.push_back(image.id);
    group.panel.Children().Append(tile);
}

double ImageGridPage::PhotoContentWidth() {
    const auto scroll = GroupedScroll();
    const double width = scroll.ViewportWidth() > 0 ? scroll.ViewportWidth() : scroll.ActualWidth();
    return std::max(1.0, width - 48.0);
}

bool ImageGridPage::ScrollToPhoto(int64_t imageId, double relativeTop) {
    const auto found = m_groupTileByImageId.find(imageId);
    if (found == m_groupTileByImageId.end() || !found->second || found->second.ActualHeight() <= 0)
        return false;
    auto scroll = GroupedScroll();
    auto bounds = found->second.TransformToVisual(scroll).TransformBounds(
        Rect{0,0,static_cast<float>(found->second.ActualWidth()),static_cast<float>(found->second.ActualHeight())});
    const double target = mimage::core::timeline::PreserveViewportOffset(
        scroll.VerticalOffset(), bounds.Y, relativeTop, scroll.ScrollableHeight());
    if (std::abs(target - scroll.VerticalOffset()) > 0.5) {
        m_suppressProgrammaticScroll = true;
        auto offset = winrt::box_value(target).as<winrt::Windows::Foundation::IReference<double>>();
        if (!scroll.ChangeView(nullptr, offset, nullptr, true)) m_suppressProgrammaticScroll = false;
    }
    QueueViewportThumbnails();
    return true;
}

void ImageGridPage::RelayoutPhotoGroups(bool preserveAnchor) {
    if (m_photoGroups.empty() || !m_groupByDate) return;
    int64_t anchorId = 0;
    double anchorTop = 24;
    if (preserveAnchor && !m_timelineAnchor.Active()) {
        double best = std::numeric_limits<double>::max();
        const auto scroll = GroupedScroll();
        const double viewportH = scroll ? scroll.ViewportHeight() : 0.0;
        for (auto const& group : m_photoGroups) {
            if (!group.panel || group.tiles.empty()) continue;
            float panelTop = 0.0f;
            try {
                panelTop = group.panel.TransformToVisual(scroll).TransformPoint({ 0.0f, 0.0f }).Y;
            } catch (...) {
                continue;
            }
            const double panelH = group.panel.ActualHeight();
            if (panelH > 0.0 && panelTop + panelH <= 0.0) continue;
            if (viewportH > 0.0 && panelTop >= viewportH) break;
            const size_t count = std::min(group.tiles.size(), group.imageIds.size());
            for (size_t i = 0; i < count; ++i) {
                auto const& tile = group.tiles[i];
                const double tileH = tile.ActualHeight();
                if (tileH <= 0.0) continue;
                const double top = static_cast<double>(panelTop) + Canvas::GetTop(tile);
                if (top + tileH > 0.0 && top < best) {
                    best = top;
                    anchorId = group.imageIds[i];
                    anchorTop = top;
                }
            }
        }
    }
    m_photoContentWidth = PhotoContentWidth();
    // Photos GalleryView medium River resources: min112 / target280 / max800,
    // ImageGutterToDouble=14. The pure algorithm retains the recovered [.56,3] ratio bounds.
    mimage::core::gallery::RiverOptions options{280,112,800,14};
    for (auto& group : m_photoGroups) {
        auto layout = mimage::core::gallery::BuildRiverLayout(group.ratios, m_photoContentWidth, options);
        group.panel.Width(m_photoContentWidth);
        group.panel.Height(layout.height);
        for (auto const& rect : layout.tiles) {
            auto tile = group.tiles[rect.index];
            tile.Width(rect.width); tile.Height(rect.height);
            Canvas::SetLeft(tile, rect.x); Canvas::SetTop(tile, rect.y);
            if (auto grid = tile.try_as<Grid>(); grid && grid.Children().Size()) {
                if (auto image = grid.Children().GetAt(0).try_as<Image>()) {
                    image.Width(rect.width); image.Height(rect.height);
                }
            }
        }
    }
    RebuildTimelineBucketGeometry();
    UpdateScrollSpacers();
    const auto epoch = ++m_photoLayoutEpoch;
    if (anchorId) {
        auto request = m_timelineRequest;
        DispatcherQueue().TryEnqueue([weakThis=get_weak(), epoch, request, anchorId, anchorTop] {
            if (auto self=weakThis.get(); self && self->m_pageActive && self->m_photoLayoutEpoch==epoch &&
                self->m_timelineRequest==request && (!request || !request->IsCancelled()) && !self->m_timelineAnchor.Active()) {
                self->GroupedScroll().UpdateLayout();
                self->ScrollToPhoto(anchorId, anchorTop);
            }
        });
    }
    QueueViewportThumbnails();
}

bool ImageGridPage::UpdateTimelineTrackGeometry() {
    // Use the native Slider template's thumb travel area, not an assumed
    // canvas height minus a fixed margin. Labels and ticks share that origin.
    const auto track = FindNamedElement(TimelineSlider(), L"VerticalTemplate");
    const auto thumb = FindNamedElement(TimelineSlider(), L"VerticalThumb");
    if (!track || !thumb || track.ActualHeight() <= thumb.ActualHeight() || thumb.ActualHeight() <= 0)
        return false;
    const auto origin = track.TransformToVisual(TimelineMarkers()).TransformPoint(Point{0,0});
    const double top = origin.Y + thumb.ActualHeight() / 2;
    const double height = track.ActualHeight() - thumb.ActualHeight();
    if (std::abs(top - m_timelineTrackTop) < 0.25 && std::abs(height - m_timelineTrackHeight) < 0.25)
        return false;
    m_timelineTrackTop = top; m_timelineTrackHeight = height;
    return true;
}

void ImageGridPage::RebuildTimelineMarkers() {
    auto rail = TimelineRail();
    auto markers = TimelineMarkers();
    if (!rail || !markers) return;
    const bool visible = m_groupByDate && m_incrementalMode && m_currentAlbumId <= 0 &&
        m_totalImageCount > 0 && !m_timelineBuckets.empty();
    rail.Visibility(visible ? Visibility::Visible : Visibility::Collapsed);
    markers.Children().Clear();
    if (!visible) { m_timelineTrackTop = m_timelineTrackHeight = -1; return; }
    m_updatingTimeline = true;
    if (auto slider = TimelineSlider()) {
        slider.Maximum(std::max(1, m_totalImageCount - 1));
    }
    m_updatingTimeline = false;
    UpdateTimelineTrackGeometry();
    const double width = markers.ActualWidth();
    if (m_timelineTrackHeight <= 0 || width <= 0) return;
    auto makeText = [](winrt::hstring const& text) {
        auto block = TextBlock();
        block.Text(text);
        block.FontSize(12);
        winrt::Microsoft::UI::Xaml::Documents::Typography::SetNumeralAlignment(
            block, winrt::Microsoft::UI::Xaml::FontNumeralAlignment::Tabular);
        block.TextWrapping(TextWrapping::NoWrap);
        block.Measure(Size{std::numeric_limits<float>::infinity(), std::numeric_limits<float>::infinity()});
        return block;
    };
    const auto measured = makeText(L"2013");
    const double labelHeight = std::max(1.0f, measured.DesiredSize().Height);
    std::vector<mimage::core::timeline::DateBucket> buckets;
    buckets.reserve(m_timelineBuckets.size());
    for (auto const& bucket : m_timelineBuckets)
        buckets.push_back({bucket.key, bucket.startOffset, bucket.endOffset});
    const auto elements = mimage::core::timeline::BuildElements(buckets, m_totalImageCount,
        m_timelineTrackHeight, labelHeight, m_sortAscending);
    auto dotBrush = mimage::ui::LookupThemeBrush(*this, L"EagleTextTertiaryBrush");
    for (auto const& element : elements) {
        if (!element.label) {
            auto dot = Border();
            dot.Width(4);
            dot.Height(4);
            dot.CornerRadius(winrt::Microsoft::UI::Xaml::CornerRadius{ 2, 2, 2, 2 });
            dot.Background(dotBrush ? dotBrush : Foreground());
            dot.Opacity(0.40);
            dot.Tag(winrt::box_value(false));
            Canvas::SetLeft(dot, std::max(0.0, width - 15.0));
            Canvas::SetTop(dot, m_timelineTrackTop + element.top + (labelHeight - 4.0) / 2.0);
            TimelineMarkers().Children().Append(dot);
            continue;
        }
        auto text = makeText(winrt::to_hstring(element.text == "未知" ? Tr("未知", "N/A") : element.text));
        text.FontSize(11);
        const double textWidth = text.DesiredSize().Width;
        auto button = Button();
        button.Content(text);
        button.MinWidth(0); button.MinHeight(0);
        button.Width(std::max(width, textWidth));
        button.Height(labelHeight);
        button.Padding(ThicknessHelper::FromUniformLength(0));
        button.HorizontalContentAlignment(HorizontalAlignment::Right);
        button.VerticalContentAlignment(VerticalAlignment::Top);
        button.Background(SolidColorBrush(winrt::Windows::UI::Color{0,0,0,0}));
        button.BorderThickness(ThicknessHelper::FromUniformLength(0));
        button.Opacity(0.65);
        button.Tag(winrt::box_value(true));
        ToolTipService::SetToolTip(button, winrt::box_value(winrt::to_hstring(element.secondary)));
        winrt::Microsoft::UI::Xaml::Automation::AutomationProperties::SetName(button,
            winrt::to_hstring(Tr("跳转到 ", "Jump to ") + element.secondary));
        button.Click([weakThis=get_weak(), index=element.index](IInspectable const&, RoutedEventArgs const&) {
            if (auto self=weakThis.get()) self->JumpToTimelineIndex(index);
        });
        Canvas::SetLeft(button, width - button.Width() - 2.0);
        Canvas::SetTop(button, m_timelineTrackTop + element.top);
        TimelineMarkers().Children().Append(button);
    }
}

void ImageGridPage::UpdateTimelineSpotlight(double pointerY) {
    if (!TimelineMarkers()) return;

    if (auto pill = TimelineFloatingPill()) {
        const double pillHeight = pill.ActualHeight() > 0 ? pill.ActualHeight() : 24.0;
        const double markersHeight = TimelineMarkers().ActualHeight() > 0 ? TimelineMarkers().ActualHeight() : 400.0;
        const double boundedY = std::clamp(pointerY - pillHeight / 2.0, 0.0,
            std::max(0.0, markersHeight - pillHeight));

        if (auto trans = pill.RenderTransform().try_as<TranslateTransform>()) {
            trans.Y(boundedY);
        } else {
            TranslateTransform newTrans;
            newTrans.Y(boundedY);
            pill.RenderTransform(newTrans);
        }
        if (pill.Opacity() == 0) {
            pill.Opacity(1.0);
            mimage::ui::FadeIn(pill, 140, 4);
        }
    }

    // 根据当前悬停高度计算对应月份并在悬浮徽章中显示
    if (m_timelineTrackHeight > 0 && m_totalImageCount > 0 && !m_timelineBuckets.empty()) {
        double ratio = std::clamp((pointerY - m_timelineTrackTop) / m_timelineTrackHeight, 0.0, 1.0);
        int targetIdx = std::clamp(static_cast<int>(std::round(ratio * (m_totalImageCount - 1))), 0, m_totalImageCount - 1);
        for (auto const& bucket : m_timelineBuckets) {
            if (targetIdx >= bucket.startOffset && targetIdx < bucket.endOffset) {
                if (auto dateBlock = TimelineDate()) {
                    dateBlock.Text(winrt::to_hstring(mimage::core::gallery::ValidMonthKey(bucket.key) ?
                        bucket.key : std::string(Tr("未知日期", "Unknown date"))));
                }
                break;
            }
        }
    }

    // 光标移动到右侧时间轴时：焦点时间高亮，其余时间产生虚化/淡化效果 (Windows Photos 聚光效果)
    for (auto child : TimelineMarkers().Children()) {
        if (!child) continue;
        if (auto fe = child.try_as<FrameworkElement>()) {
            const double top = Canvas::GetTop(fe);
            const double h = fe.ActualHeight() > 0 ? fe.ActualHeight() : 16.0;
            const double center = top + h / 2.0;
            const double dy = std::abs(center - pointerY);

            if (dy < 24.0) {
                fe.Opacity(1.0);
                if (auto btn = fe.try_as<Button>()) {
                    if (auto tb = btn.Content().try_as<TextBlock>()) {
                        tb.FontWeight(winrt::Windows::UI::Text::FontWeight{ 600 });
                    }
                }
            } else {
                const double factor = std::clamp((dy - 24.0) / 110.0, 0.0, 1.0);
                const double dimmedOpacity = 1.0 - factor * 0.78; // 1.0 down to 0.22
                fe.Opacity(dimmedOpacity);
                if (auto btn = fe.try_as<Button>()) {
                    if (auto tb = btn.Content().try_as<TextBlock>()) {
                        tb.FontWeight(winrt::Windows::UI::Text::FontWeight{ 400 });
                    }
                }
            }
        }
    }
}

void ImageGridPage::ResetTimelineSpotlight() {
    if (auto pill = TimelineFloatingPill()) {
        pill.Opacity(0.0);
    }
    if (auto markers = TimelineMarkers()) {
        for (auto child : markers.Children()) {
            if (!child) continue;
            if (auto fe = child.try_as<FrameworkElement>()) {
                bool isLabel = false;
                if (fe.Tag()) {
                    try { isLabel = winrt::unbox_value<bool>(fe.Tag()); } catch (...) {}
                }
                fe.Opacity(isLabel ? 0.65 : 0.40);
                if (auto btn = fe.try_as<Button>()) {
                    if (auto tb = btn.Content().try_as<TextBlock>()) {
                        tb.FontWeight(winrt::Windows::UI::Text::FontWeight{ 400 });
                    }
                }
            }
        }
    }
}

void ImageGridPage::OnTimelineRailPointerEntered(IInspectable const&, PointerRoutedEventArgs const& args) {
    if (!m_groupByDate || m_totalImageCount <= 0 || !TimelineMarkers()) return;
    try {
        auto point = args.GetCurrentPoint(TimelineMarkers()).Position();
        UpdateTimelineSpotlight(point.Y);
    } catch (...) {}
}

void ImageGridPage::OnTimelineRailPointerMoved(IInspectable const&, PointerRoutedEventArgs const& args) {
    if (!m_groupByDate || m_totalImageCount <= 0 || !TimelineMarkers()) return;
    try {
        auto curPoint = args.GetCurrentPoint(TimelineMarkers());
        auto pos = curPoint.Position();
        UpdateTimelineSpotlight(pos.Y);

        if (curPoint.Properties().IsLeftButtonPressed()) {
            if (m_timelineTrackHeight > 0 && TimelineSlider()) {
                double ratio = std::clamp((pos.Y - m_timelineTrackTop) / m_timelineTrackHeight, 0.0, 1.0);
                int index = std::clamp(static_cast<int>(std::round(ratio * (m_totalImageCount - 1))), 0, m_totalImageCount - 1);
                TimelineSlider().Value(index);
            }
        }
    } catch (...) {}
}

void ImageGridPage::OnTimelineRailPointerExited(IInspectable const&, PointerRoutedEventArgs const&) {
    try {
        ResetTimelineSpotlight();
    } catch (...) {}
}

void ImageGridPage::OnSelectModeClick(IInspectable const&, RoutedEventArgs const&) {
    m_multiSelectClickMode = !m_multiSelectClickMode;
    if (ImageGrid()) {
        ImageGrid().IsMultiSelectCheckBoxEnabled(false);
        if (m_multiSelectClickMode) {
            ImageGrid().SelectionMode(ListViewSelectionMode::Multiple);
        } else {
            ImageGrid().SelectionMode(ListViewSelectionMode::Extended);
        }
    }
    if (auto btn = SelectModeButton()) {
        mimage::ui::ApplyThemeAccentButtonState(*this, btn, m_multiSelectClickMode);
    }
    UpdateSelectionVisuals();
}

void ImageGridPage::OnSlideshowClick(IInspectable const&, RoutedEventArgs const&) {
    if (!m_filePaths.empty()) {
        NavigateToPreview(m_filePaths[0]);
    }
}

void ImageGridPage::OnTimelineValueChanged(IInspectable const&,
    winrt::Microsoft::UI::Xaml::Controls::Primitives::RangeBaseValueChangedEventArgs const& args) {
    if (m_updatingTimeline || !m_pageActive || !m_timelineInputTimer ||
        !m_incrementalMode || !m_groupByDate || m_currentAlbumId > 0 || m_totalImageCount <= 0) return;
    CancelTimelineTarget();
    m_pendingTimelineIndex = std::clamp(static_cast<int>(std::round(args.NewValue())), 0, m_totalImageCount - 1);
    for (auto const& bucket : m_timelineBuckets) {
        if (m_pendingTimelineIndex >= bucket.startOffset && m_pendingTimelineIndex < bucket.endOffset) {
            if (auto dateText = TimelineDate()) {
                dateText.Text(winrt::to_hstring(mimage::core::gallery::ValidMonthKey(bucket.key) ?
                    bucket.key : std::string(Tr("未知日期", "Unknown date"))));
            }
            break;
        }
    }
    m_timelineInputTimer.Stop();
    m_timelineInputTimer.Start();
}

void ImageGridPage::JumpToTimelineIndex(int index) {
    if (!m_pageActive || !m_incrementalMode || !m_groupByDate || m_currentAlbumId > 0 ||
        m_totalImageCount <= 0) return;
    m_scrollingTowardStart = false;
    m_timelineInputTimer.Stop();
    m_pendingTimelineIndex = -1;
    m_scrollDebounceTimer.Stop();
    m_pendingScrollOffset = -1; m_pendingTimelineLoadTarget = {};
    index = std::clamp(index,0,m_totalImageCount-1);
    const int local = index - m_renderedOffset;
    if (!m_isLoadingPage && local >= 0 && local < static_cast<int>(m_currentImages.size())) {
        AnchorGroupedScrollToTimelineTarget(index, m_imageLoadGeneration);
        return;
    }
    TimelineLoadTarget target;
    target.requestedOffset = index;
    for (auto const& bucket : m_timelineBuckets) {
        if (index >= bucket.startOffset && index < bucket.endOffset) {
            target.bucketStartOffset=bucket.startOffset; target.bucketEndOffset=bucket.endOffset;
            target.bucketKey=bucket.key; target.fromTimelineBucket=true;
            target.bucketLocalRatio=static_cast<double>(index-bucket.startOffset)/std::max(1,bucket.count);
            break;
        }
    }
    LoadImagePageAtOffset(target); // Existing latest-wins read worker cancels the previous query.
}

void ImageGridPage::UpdateTimelinePosition() {
    m_hasVisiblePhotos = false;
    if (!m_groupByDate || m_currentImages.empty()) return;
    int index = m_renderedOffset;
    std::string firstDate, lastDate;
    const double viewportHeight = GroupedScroll().ViewportHeight();
    for (size_t i=0;i<m_currentImages.size();++i) {
        auto found=m_groupTileByImageId.find(m_currentImages[i].id);
        if (found==m_groupTileByImageId.end() || found->second.ActualHeight()<=0) continue;
        auto bounds=found->second.TransformToVisual(GroupedScroll()).TransformBounds(
            Rect{0,0,static_cast<float>(found->second.ActualWidth()),static_cast<float>(found->second.ActualHeight())});
        if (bounds.Y+bounds.Height>0 && bounds.Y<viewportHeight) {
            m_hasVisiblePhotos = true;
            if (firstDate.empty()) {
                index=m_renderedOffset+static_cast<int>(i);
                firstDate=DateGroupKey(m_currentImages[i]);
            }
            lastDate=DateGroupKey(m_currentImages[i]);
        }
    }
    if (!firstDate.empty()) {
        const auto label = [this](const std::string& date) {
            return date.size()>=10 && mimage::core::gallery::ValidMonthKey(date.substr(0,7)) ?
                DateGroupLabel(date) : winrt::hstring(Tr(L"日期未知", L"Unknown date"));
        };
        GalleryVisibleDate().Text(label(firstDate) +
            (lastDate==firstDate ? winrt::hstring() : L" – " + label(lastDate)));
    }
    if (!m_hasVisiblePhotos || m_timelineAnchor.Active() || m_pendingTimelineIndex>=0 ||
        !m_incrementalMode || m_currentAlbumId>0 || m_totalImageCount<=0) return;
    m_updatingTimeline=true;
    if (auto slider = TimelineSlider()) {
        slider.Value(std::clamp(index,0,m_totalImageCount-1));
    }
    m_updatingTimeline=false;
    for (auto const& bucket:m_timelineBuckets) {
        if (index>=bucket.startOffset && index<bucket.endOffset) {
            if (auto dateText = TimelineDate()) {
                dateText.Text(winrt::to_hstring(mimage::core::gallery::ValidMonthKey(bucket.key) ?
                    bucket.key : std::string(Tr("未知日期", "Unknown date"))));
            }
            break;
        }
    }
}

void ImageGridPage::ApplyThumbnailTemplate() {
    auto templateName =
        mimage::core::AppSettings::GetThumbnailAspectMode() == mimage::core::ThumbnailAspectMode::Fit
        ? L"FitThumbnailTemplate"
        : L"SquareThumbnailTemplate";
    ImageGrid().ItemTemplate(Resources().Lookup(winrt::box_value(templateName)).as<DataTemplate>());
}

winrt::hstring ImageGridPage::AddImageSource(const mimage::models::ImageItem& img) {
    std::string sourcePath = DisplaySourcePath(img);
    auto source = mimage::core::ToFileUri(sourcePath);
    int32_t index = static_cast<int32_t>(m_filePaths.size());
    m_filePaths.push_back(img.filePath);
    m_imageIds.push_back(img.id);
    auto key = std::wstring(source.c_str());
    m_sourceToFilePath[key] = img.filePath;
    m_sourceToImageId[key] = img.id;
    m_sourceToImageIndex[key] = index;

    return source;
}

std::string ImageGridPage::DisplaySourcePath(const mimage::models::ImageItem& image) const {
    // DisplaySourcePath fast path: avoid filesystem freshness probes on the UI thread.
    if (!image.thumbnailPath.empty()) {
        return image.thumbnailPath;
    }

    return "ms-appx:///Assets/Blank.png?id=" + std::to_string(image.id);
}

double ImageGridPage::ThumbnailTileWidth(const mimage::models::ImageItem& image, double baseSize) const {
    if (mimage::core::AppSettings::GetThumbnailAspectMode() !=
        mimage::core::ThumbnailAspectMode::Fit) {
        return baseSize;
    }

    double ratio = image.aspectRatio();
    if (!std::isfinite(ratio) || ratio <= 0.0) {
        ratio = 1.0;
    }

    return std::clamp(baseSize * ratio, 60.0, 640.0);
}

FrameworkElement ImageGridPage::BuildImageTile(const mimage::models::ImageItem& image, bool grouped) {
    double baseSize = GroupedTileHeight;
    double width = ThumbnailTileWidth(image, baseSize);
    auto source = AddImageSource(image);

    Grid tile{ nullptr };
    Image imageControl{ nullptr };
    Border failurePanel{ nullptr };
    Border badge{ nullptr };
    Border selectionRing{ nullptr };
    Border selectionCheck{ nullptr };

    // OPT-21: 优先从复用池弹出已有 XAML 容器卡片，实现零分配就地重绑定
    if (grouped && !m_tileRecyclePool.empty()) {
        tile = m_tileRecyclePool.back();
        m_tileRecyclePool.pop_back();

        if (tile && tile.Children().Size() >= 5) {
            imageControl = tile.Children().GetAt(0).try_as<Image>();
            failurePanel = tile.Children().GetAt(1).try_as<Border>();
            badge = tile.Children().GetAt(2).try_as<Border>();
            selectionRing = tile.Children().GetAt(3).try_as<Border>();
            selectionCheck = tile.Children().GetAt(4).try_as<Border>();
        }
    }

    auto cardBrush = mimage::ui::LookupThemeBrush(*this, L"EagleCardSurfaceBrush");

    if (!tile || !imageControl || !failurePanel || !badge || !selectionRing || !selectionCheck) {
        auto tileScrimBrush = mimage::ui::LookupThemeBrush(*this, L"EagleTileScrimBrush");
        auto hoverOverlayBrush = mimage::ui::LookupThemeBrush(*this, L"EagleTileHoverOverlayBrush");
        auto overlayBorderBrush = mimage::ui::LookupThemeBrush(*this, L"EagleTileOverlayBorderBrush");
        auto badgeTextBrush = mimage::ui::LookupThemeBrush(*this, L"EagleBadgeTextBrush");
        auto subtleBorderBrush = mimage::ui::LookupThemeBrush(*this, L"EagleBorderSubtleBrush");
        auto checkBorderBrush = mimage::ui::LookupThemeBrush(*this, L"EagleSelectionCheckBorderBrush");

        tile = Grid();
        tile.Width(width);
        tile.Height(baseSize);
        tile.CornerRadius(winrt::Microsoft::UI::Xaml::CornerRadius{4,4,4,4});
        tile.Margin(ThicknessHelper::FromUniformLength(2));
        if (cardBrush) {
            tile.Background(cardBrush);
        }
        tile.Tag(winrt::box_value(source));
        tile.PointerEntered({ this, &ImageGridPage::OnGridItemPointerEntered });
        tile.PointerExited({ this, &ImageGridPage::OnGridItemPointerExited });
        if (grouped) {
            tile.IsDoubleTapEnabled(true);
            tile.Tapped({ this, &ImageGridPage::OnImageTileTapped });
            tile.DoubleTapped({ this, &ImageGridPage::OnImageTileDoubleTapped });
            tile.RightTapped({ this, &ImageGridPage::OnImageTileRightTapped });
        }

        imageControl = Image();
        imageControl.Tag(winrt::box_value(source));
        imageControl.Loaded({ this, &ImageGridPage::OnTileImageLoaded });
        imageControl.ImageOpened({ this, &ImageGridPage::OnTileImageOpened });
        imageControl.ImageFailed({ this, &ImageGridPage::OnTileImageFailed });
        imageControl.Width(width);
        imageControl.Height(baseSize);
        imageControl.HorizontalAlignment(HorizontalAlignment::Stretch);
        imageControl.VerticalAlignment(VerticalAlignment::Stretch);
        imageControl.Source(TileBitmapSource(source));
        imageControl.Stretch(grouped ? Stretch::UniformToFill :
            mimage::core::AppSettings::GetThumbnailAspectMode() ==
                mimage::core::ThumbnailAspectMode::Fit
            ? Stretch::Uniform
            : Stretch::UniformToFill);
        tile.Children().Append(imageControl);

        failurePanel = Border();
        failurePanel.Tag(winrt::box_value(L"LoadError"));
        if (tileScrimBrush) {
            failurePanel.Background(tileScrimBrush);
        }
        failurePanel.CornerRadius(winrt::Microsoft::UI::Xaml::CornerRadius{ 4, 4, 4, 4 });
        failurePanel.Padding(ThicknessHelper::FromUniformLength(6));
        failurePanel.Visibility(Visibility::Collapsed);
        failurePanel.IsHitTestVisible(false);
        auto reason = TextBlock();
        if (badgeTextBrush) {
            reason.Foreground(badgeTextBrush);
        }
        reason.TextWrapping(TextWrapping::Wrap);
        reason.FontSize(11);
        reason.MaxLines(5);
        reason.HorizontalAlignment(HorizontalAlignment::Center);
        reason.VerticalAlignment(VerticalAlignment::Center);
        reason.TextAlignment(TextAlignment::Center);
        failurePanel.Child(reason);
        tile.Children().Append(failurePanel);

        // Eagle 4.0 .type-label format badge
        const bool isVideo = mimage::image::formats::IsVideoPath(image.filePath);
        badge = Border();
        badge.Tag(winrt::box_value(L"FormatBadge"));
        badge.HorizontalAlignment(HorizontalAlignment::Left);
        badge.VerticalAlignment(isVideo ? VerticalAlignment::Bottom : VerticalAlignment::Top);
        badge.Margin(ThicknessHelper::FromUniformLength(6));
        badge.Padding(ThicknessHelper::FromLengths(4, 2, 4, 2));
        badge.CornerRadius(winrt::Microsoft::UI::Xaml::CornerRadius{ 4, 4, 4, 4 });
        if (hoverOverlayBrush) {
            badge.Background(hoverOverlayBrush);
        }
        if (overlayBorderBrush) {
            badge.BorderBrush(overlayBorderBrush);
        }
        badge.BorderThickness(ThicknessHelper::FromUniformLength(1));
        badge.IsHitTestVisible(false);
        auto text = TextBlock();
        text.Text(FormatBadgeLabel(image.filePath, true));
        text.FontSize(11);
        text.FontWeight(winrt::Windows::UI::Text::FontWeight{ 600 });
        if (badgeTextBrush) {
            text.Foreground(badgeTextBrush);
        }
        badge.Child(text);
        tile.Children().Append(badge);

        // Eagle 4.0 Selection & Hover Ring (.box-shadow 0 0 0 2px #3297FF)
        selectionRing = Border();
        selectionRing.Tag(winrt::box_value(L"SelectionRing"));
        selectionRing.CornerRadius(winrt::Microsoft::UI::Xaml::CornerRadius{ 4, 4, 4, 4 });
        selectionRing.BorderThickness(ThicknessHelper::FromUniformLength(1));
        if (subtleBorderBrush) {
            selectionRing.BorderBrush(subtleBorderBrush);
        }
        selectionRing.IsHitTestVisible(false);
        tile.Children().Append(selectionRing);

        // Eagle 4.0 Multi-Select Checkbox Badge (Top-Right)
        selectionCheck = Border();
        selectionCheck.Tag(winrt::box_value(L"SelectionCheck"));
        selectionCheck.HorizontalAlignment(HorizontalAlignment::Right);
        selectionCheck.VerticalAlignment(VerticalAlignment::Top);
        selectionCheck.Margin(ThicknessHelper::FromUniformLength(6));
        selectionCheck.Width(22);
        selectionCheck.Height(22);
        selectionCheck.CornerRadius(winrt::Microsoft::UI::Xaml::CornerRadius{ 4, 4, 4, 4 });
        if (hoverOverlayBrush) {
            selectionCheck.Background(hoverOverlayBrush);
        }
        if (checkBorderBrush) {
            selectionCheck.BorderBrush(checkBorderBrush);
        }
        selectionCheck.BorderThickness(ThicknessHelper::FromUniformLength(1.5));
        selectionCheck.Visibility(Visibility::Collapsed);
        selectionCheck.IsHitTestVisible(false);
        auto checkIcon = FontIcon();
        checkIcon.Glyph(L"\xE73E");
        checkIcon.FontSize(12);
        if (badgeTextBrush) {
            checkIcon.Foreground(badgeTextBrush);
        }
        checkIcon.HorizontalAlignment(HorizontalAlignment::Center);
        checkIcon.VerticalAlignment(VerticalAlignment::Center);
        checkIcon.Visibility(Visibility::Collapsed);
        selectionCheck.Child(checkIcon);
        tile.Children().Append(selectionCheck);
    } else {
        // 复用模式：就地更新控件几何尺寸与数据源
        tile.Width(width);
        tile.Height(baseSize);
        if (cardBrush) {
            tile.Background(cardBrush);
        }
        ToolTipService::SetToolTip(tile, nullptr);
        tile.Tag(winrt::box_value(source));
        imageControl.Tag(winrt::box_value(source));
        imageControl.Width(width);
        imageControl.Height(baseSize);
        imageControl.Source(TileBitmapSource(source));
        imageControl.Stretch(grouped ? Stretch::UniformToFill :
            mimage::core::AppSettings::GetThumbnailAspectMode() ==
                mimage::core::ThumbnailAspectMode::Fit
            ? Stretch::Uniform
            : Stretch::UniformToFill);
        failurePanel.Visibility(Visibility::Collapsed);

        const bool isVideo = mimage::image::formats::IsVideoPath(image.filePath);
        badge.VerticalAlignment(isVideo ? VerticalAlignment::Bottom : VerticalAlignment::Top);
        if (auto text = badge.Child().try_as<TextBlock>()) {
            text.Text(FormatBadgeLabel(image.filePath, true));
        }
    }

    m_tileFailurePanels.insert_or_assign(image.id, failurePanel);
    if (auto existingFailure = mimage::core::PhotoManager::Instance().GetThumbnailFailure(image.id);
        existingFailure && !existingFailure.IsCancelled()) {
        UpdateTileFailure(image.id, existingFailure);
    } else if (IsBlankPlaceholderSource(std::wstring_view(source.c_str(), source.size()))) {
        SetTileLoading(image.id);
    }
    if (grouped) {
        m_groupTileByImageId.insert_or_assign(image.id, tile);
        m_groupImageByImageId.insert_or_assign(image.id, imageControl);
    }
    ApplyTileSelectionVisual(tile, IsImageIdSelected(image.id), false);

    if (!grouped) {
        auto moreButton = Button();
        moreButton.HorizontalAlignment(HorizontalAlignment::Right);
        moreButton.VerticalAlignment(VerticalAlignment::Bottom);
        moreButton.Width(28);
        moreButton.Height(28);
        moreButton.Margin(ThicknessHelper::FromUniformLength(4));
        moreButton.CornerRadius(winrt::Microsoft::UI::Xaml::CornerRadius{ 4, 4, 4, 4 });
        moreButton.Content(winrt::box_value(L"\xE712"));
        if (auto iconFont = Application::Current().Resources().TryLookup(winrt::box_value(L"SymbolThemeFontFamily")).try_as<winrt::Microsoft::UI::Xaml::Media::FontFamily>()) {
            moreButton.FontFamily(iconFont);
        }
        moreButton.FontSize(12);
        moreButton.Visibility(Visibility::Collapsed);
        if (auto btnBg = mimage::ui::LookupThemeBrush(*this, L"EagleOverlayButtonBackgroundBrush")) {
            moreButton.Background(btnBg);
        }
        if (auto btnFg = mimage::ui::LookupThemeBrush(*this, L"EagleBadgeTextBrush")) {
            moreButton.Foreground(btnFg);
        }
        if (auto btnBorder = mimage::ui::LookupThemeBrush(*this, L"EagleBorderStrongBrush")) {
            moreButton.BorderBrush(btnBorder);
        }
        moreButton.BorderThickness(ThicknessHelper::FromUniformLength(1));
        moreButton.Padding(ThicknessHelper::FromUniformLength(0));
        winrt::Microsoft::UI::Xaml::Automation::AutomationProperties::SetName(moreButton, Tr(L"更多操作", L"More actions"));
        moreButton.Click({ this, &ImageGridPage::OnGridItemMoreClick });
        tile.Children().Append(moreButton);
    }

    return tile;
}

void ImageGridPage::RenderFlatImages() {
    TimelineRail().Visibility(Visibility::Collapsed);
    GalleryVisibleDate().Text(L"");
    GalleryCount().Text(ItemCountText(m_currentImages.size()));
    GroupedScroll().Visibility(Visibility::Collapsed);
    ImageGrid().Visibility(Visibility::Visible);
    ImageGrid().ItemsSource(m_imageSources);

    for (auto& img : m_currentImages) {
        m_imageSources.Append(AddImageSource(img));
    }
    UpdateInspectorPanel();
}

void ImageGridPage::RenderGroupedImages() {
    ImageGrid().Visibility(Visibility::Collapsed);
    GroupedScroll().Visibility(Visibility::Visible);
    if (m_incrementalMode) {
        AddTopSpacer();
    }
    for (auto const& image : m_currentImages) AppendGroupedImage(image);
    RelayoutPhotoGroups();
    if (m_incrementalMode) {
        AddBottomSpacer();
    } else if (auto scroll = GroupedScroll()) {
        scroll.ChangeView(nullptr, 0.0, nullptr, true);
    }
    RebuildTimelineMarkers();
    GalleryCount().Text(ItemCountText(m_incrementalMode ? m_totalImageCount : m_currentImages.size()));
    UpdateInspectorPanel();
}

std::string ImageGridPage::SortKey(const mimage::models::ImageItem& image) const {
    return mimage::data::dates::LibrarySortKey(image);
}

std::string ImageGridPage::FileModifiedKey(const mimage::models::ImageItem& image) const {
    if (image.filePath.empty()) {
        return {};
    }

    auto path = std::wstring(winrt::to_hstring(image.filePath));
    WIN32_FILE_ATTRIBUTE_DATA attributes{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &attributes)) {
        return {};
    }

    return FileTimeToIsoDate(attributes.ftLastWriteTime);
}

std::string ImageGridPage::DateGroupKey(const mimage::models::ImageItem& image) const {
    auto key = SortKey(image);
    if (key.size() >= 10 && key[4] == '-' && key[7] == '-') {
        return key.substr(0, 10);
    }
    return "unknown";
}

winrt::hstring ImageGridPage::DateGroupLabel(const std::string& key) const {
    if (key == "unknown" || key.size() < 10) {
        return Tr(L"未知日期", L"Unknown date");
    }

    if (mimage::i18n::IsEnglish()) return winrt::to_hstring(key);
    try {
        int year = std::stoi(key.substr(0, 4));
        int month = std::stoi(key.substr(5, 2));
        int day = std::stoi(key.substr(8, 2));
        return winrt::hstring(
            std::to_wstring(year) + L"\x5E74" +
            std::to_wstring(month) + L"\x6708" +
            std::to_wstring(day) + L"\x65E5");
    } catch (...) {
        return winrt::to_hstring(key);
    }
}

// 加载所有图库中的图像并重置为增量加载模式，显示空状态提示信息
void ImageGridPage::ResetMediaFilter(bool enabled) {
    m_updatingMediaFilter = true;
    m_mediaFilter.clear(); m_searchText.clear();
    MediaFilterBox().SelectedIndex(0);
    MediaFilterBox().Visibility(enabled ? Visibility::Visible : Visibility::Collapsed);
    m_updatingMediaFilter = false;
}

void ImageGridPage::RefreshCurrentView() {
    const bool removalChanged = m_seenRemovalRevision != RemovalRevision();
    m_seenRemovalRevision = RemovalRevision();
    switch (m_activeViewKind) {
    case ActiveViewKind::Search:
        SetSearchQuery(m_searchText);
        break;
    case ActiveViewKind::Album:
        if (m_currentAlbumId > 0) {
            LoadImagesForAlbum(m_currentAlbumId);
        } else {
            LoadImages();
        }
        break;
    case ActiveViewKind::Location:
        if (!m_activeLocationFilter.empty()) {
            LoadImagesForLocation(m_activeLocationFilter);
        } else {
            LoadImages();
        }
        break;
    case ActiveViewKind::GpsCoordinate:
        if (m_hasActiveGpsFilter) {
            LoadImagesForGpsCoordinate(m_activeGpsLat, m_activeGpsLon);
        } else {
            LoadImages();
        }
        break;
    case ActiveViewKind::SimilarImages:
        if (removalChanged) FindSimilarImagesAsync(m_similarSourceId, m_similarSourcePath);
        break;
    case ActiveViewKind::AllPhotos:
    default:
        ResetIncrementalImageLoad(m_groupByDate);
        break;
    }
}

void ImageGridPage::LoadImages() {
    m_preserveResultOrder = false;
    m_activeViewKind = ActiveViewKind::AllPhotos;
    m_activeLocationFilter.clear();
    m_hasActiveGpsFilter = false;
    m_searchText.clear();
    m_selectedImageIds.clear();
    m_selectedItemsCache.clear();
    m_lastSelectedAnchorId = -1;
    ResetMediaFilter(true);
    GalleryTitle().Text(Tr(L"所有照片", L"All Photos"));
    GalleryVisibleDate().Text(L"");
    SearchSummary().Visibility(Visibility::Collapsed);
    m_currentAlbumId = -1;
    m_returnAlbumId = -1;
    EmptyMessage().Text(Tr(L"暂无照片，添加文件夹即可开始整理", L"Add a folder to start organizing photos"));
    ResetIncrementalImageLoad(true);
    UpdateInspectorPanel();
}

// 根据指定的相册 ID 加载该相册内的图像，并重置增量加载模式
void ImageGridPage::LoadImagesForAlbum(int64_t albumId) {
    m_preserveResultOrder = false;
    m_activeViewKind = ActiveViewKind::Album;
    m_activeLocationFilter.clear();
    m_hasActiveGpsFilter = false;
    m_searchText.clear();
    m_selectedImageIds.clear();
    m_selectedItemsCache.clear();
    m_lastSelectedAnchorId = -1;
    ResetMediaFilter(false);
    std::wstring albumTitle = Tr(L"相册", L"Album");
    for (const auto& album : mimage::core::PhotoManager::Instance().GetAlbums()) {
        if (album.id == albumId && !album.name.empty()) {
            albumTitle = std::wstring(winrt::to_hstring(album.name).c_str());
            break;
        }
    }
    TimelineRail().Visibility(Visibility::Collapsed);
    GalleryVisibleDate().Text(L"");
    GalleryTitle().Text(winrt::hstring(albumTitle));
    SearchSummary().Visibility(Visibility::Collapsed);
    m_currentAlbumId = albumId;
    m_returnAlbumId = albumId;
    EmptyMessage().Text(Tr(L"当前相册暂无照片", L"This album is empty"));
    ResetIncrementalImageLoad(true);
    UpdateInspectorPanel();
}

// 根据特定的地理位置名称从数据库中查询并加载照片，采用自适应比例网格展示
void ImageGridPage::LoadImagesForLocation(const std::string& locationName) {
    m_preserveResultOrder = false;
    m_activeViewKind = ActiveViewKind::Location;
    m_activeLocationFilter = locationName;
    m_hasActiveGpsFilter = false;
    m_searchText.clear();
    m_currentAlbumId = -1;
    m_returnAlbumId = -1;
    m_selectedImageIds.clear();
    m_selectedItemsCache.clear();
    m_lastSelectedAnchorId = -1;
    ResetMediaFilter(false);
    TimelineRail().Visibility(Visibility::Collapsed);
    GalleryVisibleDate().Text(L"");
    GalleryTitle().Text(winrt::to_hstring(locationName));
    SearchSummary().Visibility(Visibility::Collapsed);
    m_groupByDate = true;
    m_incrementalMode = false;
    m_scrollDebounceTimer.Stop();
    m_pendingScrollOffset = -1;
    m_pendingTimelineLoadTarget = {};
    m_isLoadingPage = true;
    const auto generation = ++m_imageLoadGeneration;
    auto dispatcher = DispatcherQueue();
    auto weakThis = get_weak();
    RunImageDataLoad(generation,
        [generation, locationName, dispatcher, weakThis]
        (auto& repo, auto const& request, auto& session) {
            auto images = repo.GetByLocation(locationName);
            session.Check();
            if (request->IsCancelled()) return;
            dispatcher.TryEnqueue(
                [generation, request, images = std::move(images), weakThis]() mutable {
                    auto self = weakThis.get();
                    if (!self || request->IsCancelled() || self->m_timelineRequest != request ||
                        self->m_imageLoadGeneration != generation) {
                        return;
                    }
                    self->m_isLoadingPage = false;
                    self->m_resumeImageDataLoad = {};
                    self->PopulateGrid(images);
                });
        });
}

// 根据 GPS 坐标（经纬度）从数据库查询周边图像并加载，采用自适应比例网格展示
void ImageGridPage::LoadImagesForGpsCoordinate(double latitude, double longitude) {
    m_preserveResultOrder = false;
    m_activeViewKind = ActiveViewKind::GpsCoordinate;
    m_activeLocationFilter.clear();
    m_activeGpsLat = latitude;
    m_activeGpsLon = longitude;
    m_hasActiveGpsFilter = true;
    m_searchText.clear();
    m_currentAlbumId = -1;
    m_returnAlbumId = -1;
    m_selectedImageIds.clear();
    m_selectedItemsCache.clear();
    m_lastSelectedAnchorId = -1;
    ResetMediaFilter(false);
    TimelineRail().Visibility(Visibility::Collapsed);
    GalleryVisibleDate().Text(L"");
    GalleryTitle().Text(Tr(L"此地点的照片", L"Photos at this location"));
    SearchSummary().Visibility(Visibility::Collapsed);
    m_groupByDate = true;
    m_incrementalMode = false;
    m_scrollDebounceTimer.Stop();
    m_pendingScrollOffset = -1;
    m_pendingTimelineLoadTarget = {};
    m_isLoadingPage = true;
    const auto generation = ++m_imageLoadGeneration;
    auto dispatcher = DispatcherQueue();
    auto weakThis = get_weak();
    RunImageDataLoad(generation,
        [generation, latitude, longitude, dispatcher, weakThis]
        (auto& repo, auto const& request, auto& session) {
            auto images = repo.GetByGpsCoordinate(latitude, longitude);
            session.Check();
            if (request->IsCancelled()) return;
            dispatcher.TryEnqueue(
                [generation, request, images = std::move(images), weakThis]() mutable {
                    auto self = weakThis.get();
                    if (!self || request->IsCancelled() || self->m_timelineRequest != request ||
                        self->m_imageLoadGeneration != generation) {
                        return;
                    }
                    self->m_isLoadingPage = false;
                    self->m_resumeImageDataLoad = {};
                    self->PopulateGrid(images);
                });
        });
}

// 执行全局搜索查询，根据关键字加载相关图像并停止增量加载，采用自适应比例网格展示
void ImageGridPage::OnMediaFilterChanged(IInspectable const&, SelectionChangedEventArgs const&) {
    if (m_updatingMediaFilter || !m_imageSources) return;
    auto selected = MediaFilterBox().SelectedItem().try_as<ComboBoxItem>();
    if (!selected || !selected.Tag()) return;
    m_mediaFilter = winrt::to_string(winrt::unbox_value<winrt::hstring>(selected.Tag()));
    SetSearchQuery(m_searchText);
}

void ImageGridPage::SetSearchQuery(const std::string& query) {
    m_preserveResultOrder = false;
    m_searchText = query;
    MediaFilterBox().Visibility(Visibility::Visible);
    if (m_mediaFilter.empty() && query.find_first_not_of(" \t\r\n") == std::string::npos) {
        const int64_t albumToRestore = m_currentAlbumId > 0 ? m_currentAlbumId : m_returnAlbumId;
        if (albumToRestore > 0) {
            LoadImagesForAlbum(albumToRestore);
        } else {
            LoadImages();
        }
        return;
    }

    if (m_currentAlbumId > 0) {
        m_returnAlbumId = m_currentAlbumId;
    }
    m_activeViewKind = ActiveViewKind::Search;
    m_activeLocationFilter.clear();
    m_hasActiveGpsFilter = false;
    m_selectedImageIds.clear();
    m_selectedItemsCache.clear();
    m_lastSelectedAnchorId = -1;
    m_currentAlbumId = -1;
    m_groupByDate = true;
    m_incrementalMode = false;
    GalleryTitle().Text(Tr(L"搜索结果", L"Search results"));
    GalleryCount().Text(Tr(L"正在查找…", L"Searching…"));
    TimelineRail().Visibility(Visibility::Collapsed);
    GalleryVisibleDate().Text(L"");
    m_scrollDebounceTimer.Stop();
    m_pendingScrollOffset = -1;
    m_pendingTimelineLoadTarget = {};
    m_isLoadingPage = true;
    const auto generation = ++m_imageLoadGeneration;
    auto dispatcher = DispatcherQueue();
    auto weakThis = get_weak();
    const std::string filteredQuery = mimage::data::search::WithTypeFilter(query, m_mediaFilter);
    const std::string mode = mimage::core::AiPreferences::GetSearchModeUtf8();
    const auto split = mimage::data::search::SplitQueryTerms(filteredQuery);
    const bool runSemantic = (mode == "smart" || mode == "clip") && !split.freeText.empty();

    RunImageDataLoad(generation,
        [generation, filteredQuery, mode, split, runSemantic, dispatcher, weakThis]
        (auto& repo, auto const& request, auto& session) {
            std::vector<mimage::models::ImageItem> images;
            bool hasMore = false;
            bool preserveOrder = false;
            std::wstring customSummary;
            std::wstring customError;

            if (!runSemantic) {
                images = repo.Search(filteredQuery, 201);
                session.Check();
                if (request->IsCancelled()) return;
                hasMore = images.size() > 200;
                if (hasMore) images.resize(200);
            } else {
                const bool hasStructured = !split.structuredQuery.empty();
                std::vector<int64_t> allowedIds;
                bool scopeEmpty = false;
                if (hasStructured) {
                    allowedIds = repo.GetMatchingIdsForSearch(split.structuredQuery, 50000);
                    session.Check();
                    if (request->IsCancelled()) return;
                    scopeEmpty = allowedIds.empty();
                }

                std::vector<int64_t> exactIds;
                if (mode == "smart" && !scopeEmpty) {
                    exactIds = repo.GetMatchingIdsForSearch(filteredQuery, 201);
                    session.Check();
                    if (request->IsCancelled()) return;
                }

                std::vector<int64_t> semanticIds;
                bool aiSucceeded = false;
                if (!scopeEmpty) {
                    try {
                        if (request->IsCancelled()) return;
                        auto& controller = mimage::core::AiServiceController::Instance();
                        auto conn = controller.Current();
                        if (!conn.port || conn.token.empty()) {
                            auto discovered = mimage::core::AiServiceController::Discover(
                                {}, mimage::core::AiPreferences::GetAiDeviceUtf8());
                            if (request->IsCancelled()) return;
                            conn = controller.EnsureStarted(discovered);
                            if (request->IsCancelled()) return;
                            mimage::core::AiSyncCoordinator::Instance().EnqueueFullDeltaSyncAsync();
                        }
                        if (request->IsCancelled()) return;

                        const std::string serverMode = (mode == "clip") ? "clip" : "hybrid";
                        const std::string payload = BuildSearchTextPayload(
                            split.freeText, 200, serverMode, hasStructured ? &allowedIds : nullptr);
                        auto callSearch = [&](const mimage::core::AiConnection& c) {
                            mimage::core::AiServiceClient client(c.port, c.token, 20000, c.catalogFingerprint);
                            return client.Post(L"/search/text", payload);
                        };
                        auto resp = callSearch(conn);
                        if (resp.status == 409) {
                            if (request->IsCancelled()) return;
                            controller.ClearConnection();
                            auto discovered = mimage::core::AiServiceController::Discover(
                                {}, mimage::core::AiPreferences::GetAiDeviceUtf8());
                            if (request->IsCancelled()) return;
                            conn = controller.EnsureStarted(discovered);
                            if (request->IsCancelled()) return;
                            resp = callSearch(conn);
                        }
                        if (request->IsCancelled()) return;

                        if (resp.status == 200) {
                            using winrt::Windows::Data::Json::JsonObject;
                            auto root = JsonObject::Parse(winrt::to_hstring(resp.body));
                            if (root.HasKey(L"hits")) {
                                for (auto const& val : root.GetNamedArray(L"hits")) {
                                    const int64_t id = static_cast<int64_t>(val.GetObject().GetNamedNumber(L"item_id", 0));
                                    if (id > 0) semanticIds.push_back(id);
                                }
                            }
                            aiSucceeded = true;
                        } else if (mode == "clip") {
                            customError = Tr(L"AI 语义检索服务返回异常 HTTP ", L"AI search failed (HTTP ") + std::to_wstring(resp.status) + Tr(L"。", L").");
                        }
                    } catch (const std::exception& ex) {
                        if (mode == "clip") {
                            customError = Tr(L"AI 语义检索失败：", L"AI search failed: ") + winrt::to_hstring(ex.what());
                        }
                    } catch (...) {
                        if (mode == "clip") {
                            customError = Tr(L"无法连接本地 AI 语义检索服务，请先在“设置 -> AI 搜索”启动服务。", L"Start the local service under Settings → AI Search.");
                        }
                    }
                } else {
                    aiSucceeded = true;
                }

                if (request->IsCancelled()) return;
                std::vector<int64_t> finalIds;
                if (mode == "clip") {
                    finalIds = std::move(semanticIds);
                    preserveOrder = true;
                    hasMore = finalIds.size() >= 200;
                } else if (aiSucceeded) {
                    finalIds = mimage::data::search::FuseRrfRanks({ semanticIds, exactIds }, 200, 60.0, { 1.0, 0.85 });
                    preserveOrder = true;
                    hasMore = (semanticIds.size() >= 200 || exactIds.size() > 200);
                    if (!finalIds.empty()) {
                        customSummary = winrt::to_hstring(
                            Tr("智能混合匹配 ", "Smart search found ") + std::to_string(finalIds.size()) +
                            Tr(" 个结果（AI ", " results (AI ") + std::to_string(semanticIds.size()) +
                            Tr(" / 元数据 ", " / metadata ") + std::to_string(exactIds.size()) + Tr("）", ")"));
                    }
                } else {
                    if (exactIds.size() > 200) {
                        hasMore = true;
                        exactIds.resize(200);
                    }
                    finalIds = std::move(exactIds);
                    customSummary = finalIds.empty()
                        ? Tr(L"AI 服务未就绪，且精确筛选无匹配", L"AI unavailable. No exact matches.")
                        : winrt::to_hstring(
                            std::to_string(finalIds.size()) + Tr(" 条文件名/元数据结果（AI 服务未就绪，已自动降级）", " filename or metadata matches (AI unavailable)"));
                }

                if (!finalIds.empty() && customError.empty()) {
                    images = repo.GetByIds(finalIds);
                    session.Check();
                    if (request->IsCancelled()) return;
                }
            }

            dispatcher.TryEnqueue(
                [generation, request, hasMore, preserveOrder, customSummary = std::move(customSummary),
                 customError = std::move(customError), images = std::move(images), weakThis]() mutable {
                    auto self = weakThis.get();
                    if (!self || request->IsCancelled() || self->m_timelineRequest != request ||
                        self->m_imageLoadGeneration != generation) {
                        return;
                    }
                    self->m_isLoadingPage = false;
                    self->m_resumeImageDataLoad = {};
                    self->m_preserveResultOrder = preserveOrder;

                    if (!customError.empty()) {
                        self->m_currentImages.clear();
                        self->ClearRenderedImages();
                        self->EmptyMessage().Text(customError);
                        self->GalleryCount().Text(Tr(L"0 个项目", L"0 items"));
                        self->EmptyMessage().Visibility(Visibility::Visible);
                        self->ImageGrid().Visibility(Visibility::Collapsed);
                        self->GroupedScroll().Visibility(Visibility::Collapsed);
                        self->SearchSummary().Text(customError);
                        self->SearchSummary().Visibility(Visibility::Visible);
                        return;
                    }
                    if (images.empty()) {
                        self->m_currentImages.clear();
                        self->ClearRenderedImages();
                        self->EmptyMessage().Text(Tr(L"没有符合搜索条件的照片", L"No photos match your search"));
                        self->GalleryCount().Text(Tr(L"0 个项目", L"0 items"));
                        self->EmptyMessage().Visibility(Visibility::Visible);
                        self->ImageGrid().Visibility(Visibility::Collapsed);
                        self->GroupedScroll().Visibility(Visibility::Collapsed);
                        self->SearchSummary().Text(customSummary.empty() ? Tr(L"无搜索结果", L"No results") : customSummary);
                        self->SearchSummary().Visibility(Visibility::Visible);
                        return;
                    }
                    self->PopulateGrid(images);
                    if (!customSummary.empty()) {
                        self->SearchSummary().Text(customSummary);
                    } else {
                        self->SearchSummary().Text(hasMore
                            ? Tr(L"已显示前 200 条匹配结果，请缩小搜索范围以查看更多", L"Showing the first 200 matches. Refine your search for more specific results.")
                            : winrt::to_hstring(std::to_string(images.size()) + Tr(" 条搜索结果", images.size() == 1 ? " search result" : " search results")));
                    }
                    self->SearchSummary().Visibility(Visibility::Visible);
                });
        });
}

void ImageGridPage::UpdateGridLayout() {
    // Grid layout is handled by ItemsWrapGrid in XAML
}

void ImageGridPage::NavigateToPreview(const std::string& filePath) {
    if (filePath.empty()) {
        mimage::core::DiagnosticLog::Write("GRID", "navigate preview skipped empty path");
        return;
    }
    if (mimage::image::formats::IsVideoPath(filePath)) {
        const auto path=winrt::to_hstring(filePath);
        if (!mimage::core::SafeOpenLocalFile(path.c_str()))
            mimage::core::DiagnosticLog::Write("VIDEO","System video player could not open " + filePath);
        return;
    }

    auto photoContext=m_currentImages;
    std::erase_if(photoContext,[](const auto& item) { return mimage::image::formats::IsVideoPath(item.filePath); });
    PreviewPage::SetNavigationContext(photoContext, filePath);
    mimage::core::DiagnosticLog::Write(
        "GRID",
        "navigate preview contextCount=" + std::to_string(m_currentImages.size()) +
        " path=" + filePath +
        " albumId=" + std::to_string(m_currentAlbumId) +
        " incremental=" + std::to_string(m_incrementalMode));
    Frame().Navigate(
        PageType(L"MImageNew.PreviewPage"),
        winrt::box_value(winrt::to_hstring(filePath)));
}

// Eagle 4.0 交互模型：网格项单击选中并实时联动右侧 240px 检查器，双击或按 Space 进入大图预览
void ImageGridPage::OnImageClick(IInspectable const&, ItemClickEventArgs const& args) {
    auto clickedItem = args.ClickedItem();
    if (!clickedItem) return;

    auto clickedPath = SourceFromItem(clickedItem);
    if (clickedPath.empty()) return;

    auto idIt = m_sourceToImageId.find(std::wstring(clickedPath.c_str()));
    if (idIt == m_sourceToImageId.end() || idIt->second <= 0) {
        return;
    }

    const int64_t imageId = idIt->second;
    const bool shiftPressed = (::GetKeyState(VK_SHIFT) & 0x8000) != 0;
    const bool ctrlPressed = (::GetKeyState(VK_CONTROL) & 0x8000) != 0 || m_multiSelectClickMode;

    if (shiftPressed) {
        SelectImageIdRange(imageId);
    } else if (ctrlPressed) {
        ToggleImageIdSelection(imageId);
    } else {
        SelectSingleImageId(imageId);
    }
    this->Focus(FocusState::Programmatic);
}

// Eagle 4.0 交互模型（流式分组布局）：单击选中卡片并联动右侧 240px 检查器（支持 Ctrl/Shift 多选）
void ImageGridPage::OnImageTileTapped(IInspectable const& sender, TappedRoutedEventArgs const& args) {
    auto element = sender.try_as<FrameworkElement>();
    if (!element || !element.Tag()) {
        return;
    }

    winrt::hstring source;
    try {
        source = winrt::unbox_value<winrt::hstring>(element.Tag());
    } catch (...) {
        return;
    }

    auto idIt = m_sourceToImageId.find(std::wstring(source.c_str()));
    if (idIt == m_sourceToImageId.end() || idIt->second <= 0) {
        return;
    }

    const int64_t imageId = idIt->second;
    const bool shiftPressed = (::GetKeyState(VK_SHIFT) & 0x8000) != 0;
    const bool ctrlPressed = (::GetKeyState(VK_CONTROL) & 0x8000) != 0 || m_multiSelectClickMode;

    if (shiftPressed) {
        SelectImageIdRange(imageId);
    } else if (ctrlPressed) {
        ToggleImageIdSelection(imageId);
    } else {
        SelectSingleImageId(imageId);
    }

    this->Focus(FocusState::Programmatic);
    args.Handled(true);
}

// Eagle 4.0 交互模型（流式分组布局）：双击卡片进入大图预览页面
void ImageGridPage::OnImageTileDoubleTapped(IInspectable const& sender, DoubleTappedRoutedEventArgs const& args) {
    auto element = sender.try_as<FrameworkElement>();
    if (!element || !element.Tag()) {
        return;
    }

    winrt::hstring source;
    try {
        source = winrt::unbox_value<winrt::hstring>(element.Tag());
    } catch (...) {
        return;
    }

    auto idIt = m_sourceToImageId.find(std::wstring(source.c_str()));
    if (idIt != m_sourceToImageId.end() && idIt->second > 0) {
        SelectSingleImageId(idIt->second);
    }

    auto found = m_sourceToFilePath.find(std::wstring(source.c_str()));
    if (found != m_sourceToFilePath.end()) {
        args.Handled(true);
        NavigateToPreview(found->second);
        return;
    }

    mimage::core::DiagnosticLog::Write(
        "GRID",
        "tile double-tap ignored missing file mapping source=" + winrt::to_string(source));
}

// 处理图片瓦片上的右击事件：获取对应的图片上下文信息并构建上下文菜单供用户操作
void ImageGridPage::OnImageTileRightTapped(IInspectable const& sender, RightTappedRoutedEventArgs const& args) {
    auto element = sender.try_as<FrameworkElement>();
    if (!element || !element.Tag()) {
        return;
    }

    winrt::hstring source;
    try {
        source = winrt::unbox_value<winrt::hstring>(element.Tag());
    } catch (...) {
        return;
    }

    auto key = std::wstring(source.c_str());
    auto fileIt = m_sourceToFilePath.find(key);
    auto idIt = m_sourceToImageId.find(key);
    auto indexIt = m_sourceToImageIndex.find(key);
    if (fileIt == m_sourceToFilePath.end()) {
        return;
    }

    const auto filePath = fileIt->second;
    const auto imageId = idIt == m_sourceToImageId.end() ? -1 : idIt->second;
    const auto imageIndex = indexIt == m_sourceToImageIndex.end() ? -1 : indexIt->second;
    if (imageId > 0 && !IsImageIdSelected(imageId)) {
        SelectSingleImageId(imageId);
    }
    const bool isMultiSelect = m_selectedImageIds.size() > 1;
    auto flyout = MenuFlyout();

    auto deleteItem = MenuFlyoutItem();
    if (m_currentAlbumId > 0) {
        deleteItem.Text(isMultiSelect
            ? winrt::to_hstring(Tr("从相册移出 ", "Remove from album: ") + std::to_string(m_selectedImageIds.size()) + Tr(" 项", " items"))
            : Tr(L"从相册移出", L"Remove from album"));
    } else {
        deleteItem.Text(isMultiSelect
            ? winrt::to_hstring(Tr("从索引移除 ", "Remove from library: ") + std::to_string(m_selectedImageIds.size()) + Tr(" 项", " items"))
            : Tr(L"从索引移除", L"Remove from library"));
    }
    FontIcon deleteIcon;
    deleteIcon.Glyph(L"\xE74D");
    deleteItem.Icon(deleteIcon);
    deleteItem.IsEnabled(imageId > 0);
    deleteItem.Click([weak = get_weak(), element, album = m_currentAlbumId, ids = m_selectedImageIds]
                     (IInspectable const&, RoutedEventArgs const&) {
        if (auto self = weak.get()) self->ConfirmSelectionRemoval(element, ids, album);
    });
    flyout.Items().Append(deleteItem);

    auto copyItem = MenuFlyoutItem();
    copyItem.Text(isMultiSelect
        ? winrt::to_hstring(Tr("复制 ", "Copy ") + std::to_string(m_selectedImageIds.size()) + Tr(" 条路径", " paths"))
        : Tr(L"复制路径", L"Copy path"));
    FontIcon copyIcon;
    copyIcon.Glyph(L"\xE8C8");
    copyItem.Icon(copyIcon);
    copyItem.Click([this, filePath](IInspectable const&, RoutedEventArgs const&) {
        if (m_selectedImageIds.size() > 1) {
            OnInspectorCopyPathClick(nullptr, nullptr);
            return;
        }
        winrt::Windows::ApplicationModel::DataTransfer::DataPackage dataPackage;
        dataPackage.SetText(winrt::to_hstring(filePath));
        winrt::Windows::ApplicationModel::DataTransfer::Clipboard::SetContent(dataPackage);
    });
    flyout.Items().Append(copyItem);

    if (imageIndex >= 0 && !isMultiSelect) {
        auto detailsItem = MenuFlyoutItem();
        detailsItem.Text(Tr(L"查看详情", L"View details"));
        FontIcon detailsIcon;
        detailsIcon.Glyph(L"\xE946");
        detailsItem.Icon(detailsIcon);
        detailsItem.Click([this, imageIndex](IInspectable const&, RoutedEventArgs const&) {
            ShowImageDetailsDialog(imageIndex);
        });
        flyout.Items().Append(detailsItem);
    }

    if (imageId > 0 && !isMultiSelect && !mimage::image::formats::IsVideoPath(filePath)) {
        auto aiSearchItem = MenuFlyoutItem();
        aiSearchItem.Text(Tr(L"查找相似图片 (AI)", L"Find similar photos (AI)"));
        FontIcon aiSearchIcon;
        aiSearchIcon.Glyph(L"\xE721");
        aiSearchItem.Icon(aiSearchIcon);
        aiSearchItem.Click([this, imageId, filePath](IInspectable const&, RoutedEventArgs const&) {
            FindSimilarImagesAsync(imageId, filePath);
        });
        flyout.Items().Append(aiSearchItem);
    }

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
            if (m_currentAlbumId > 0 && album.id == m_currentAlbumId) {
                continue;
            }
            auto albumItem = MenuFlyoutItem();
            albumItem.Text(winrt::to_hstring(album.name));
            auto albumId = album.id;
            albumItem.Click([this, imageId, albumId](IInspectable const&, RoutedEventArgs const&) {
                if (m_selectedImageIds.size() > 1) {
                    for (int64_t selectedId : m_selectedImageIds) {
                        if (selectedId > 0) {
                            mimage::core::PhotoManager::Instance().AddImageToAlbum(albumId, selectedId);
                        }
                    }
                    return;
                }
                if (imageId > 0) {
                    mimage::core::PhotoManager::Instance().AddImageToAlbum(albumId, imageId);
                }
            });
            albumSubMenu.Items().Append(albumItem);
        }
        if (albumSubMenu.Items().Size() == 0) {
            auto noneItem = MenuFlyoutItem();
            noneItem.Text(Tr(L"暂无其他相册", L"No other albums"));
            noneItem.IsEnabled(false);
            albumSubMenu.Items().Append(noneItem);
        }
    }
    flyout.Items().Append(albumSubMenu);

    auto openItem = MenuFlyoutItem();
    openItem.Text(Tr(L"在资源管理器中显示", L"Show in File Explorer"));
    FontIcon openIcon;
    openIcon.Glyph(L"\xE838");
    openItem.Icon(openIcon);
    openItem.Click([filePath](IInspectable const&, RoutedEventArgs const&) {
        auto path = winrt::to_hstring(filePath);
        mimage::core::SafeRevealInExplorer(path.c_str());
    });
    flyout.Items().Append(openItem);

    flyout.ShowAt(element, args.GetPosition(element));
    args.Handled(true);
}

bool ImageGridPage::IsSelectionGestureActive() const {
    return (::GetKeyState(VK_CONTROL) & 0x8000) != 0 ||
        (::GetKeyState(VK_SHIFT) & 0x8000) != 0;
}

// 响应排序下拉框的选择变更：设置当前是否升序，然后触发增量加载或者直接重排当前照片列表
void ImageGridPage::OnSortOrderSelectionChanged(IInspectable const&, SelectionChangedEventArgs const&) {
    if (m_updatingMediaFilter) return;
    auto selected = SortOrderBox().SelectedItem().try_as<ComboBoxItem>();
    if (!selected || !selected.Tag()) {
        return;
    }

    auto tag = winrt::unbox_value<winrt::hstring>(selected.Tag());
    m_sortAscending = winrt::to_string(tag) == "asc";
    m_preserveResultOrder = false;

    if (m_incrementalMode) {
        ResetIncrementalImageLoad(m_groupByDate);
    } else if (m_imageSources) {
        RenderCurrentImages();
    }
}

// 分组滚动的滚动事件处理：根据当前滚动的偏移量判断是否需要动态加载新的图片分页（防抖或立即加载）
void ImageGridPage::OnGroupedScrollViewChanged(
    IInspectable const&,
    winrt::Microsoft::UI::Xaml::Controls::ScrollViewerViewChangedEventArgs const& args) {

    if (!m_pageActive || !m_groupByDate) {
        return;
    }

    const double offset = GroupedScroll().VerticalOffset();
    const double delta = offset - m_lastGroupedOffset;
    m_lastGroupedOffset = offset;
    QueueViewportThumbnails();
    UpdateTimelinePosition();
    if (!m_incrementalMode) {
        return;
    }
    if (m_preservingViewport) return;
    if (m_suppressProgrammaticScroll) {
        if (!args.IsIntermediate()) m_suppressProgrammaticScroll = false;
        return;
    }
    if (m_timelineAnchor.Active() || m_pendingTimelineIndex >= 0) return;
    if (std::abs(delta) > 0.5) m_scrollingTowardStart = delta < 0;
    auto scroll = GroupedScroll();
    if (!m_isLoadingPage && mimage::core::timeline::NeedsPreviousWindow(
        m_renderedOffset, FirstPhotoTop(), scroll.ViewportHeight(), m_scrollingTowardStart)) {
        LoadPreviousImageWindow();
        return;
    }
    if (m_currentAlbumId <= 0 && m_totalImageCount > ImagePageSize) {
        auto target = TargetOffsetFromScrollPosition();
        int targetOffset = target.requestedOffset;
        if (mimage::core::timeline::NeedsWindowLoad(targetOffset, m_renderedOffset,
            m_currentImages.size(), m_hasVisiblePhotos)) {
            m_pendingScrollOffset = targetOffset;
            m_pendingTimelineLoadTarget = target;
            uint64_t nowTick = GetTickCount64();
            bool bucketChanged = target.fromTimelineBucket &&
                target.bucketKey != m_lastTimelineJumpLoadBucketKey;
            bool farJump = std::abs(targetOffset - m_renderedOffset) >
                ImagePageSize * 6;
            bool throttleElapsed = m_lastTimelineJumpLoadTick == 0 ||
                nowTick - m_lastTimelineJumpLoadTick >= 180;
            if (!m_isLoadingPage && throttleElapsed && (bucketChanged || farJump)) {
                m_lastTimelineJumpLoadTick = nowTick;
                m_lastTimelineJumpLoadBucketKey = target.fromTimelineBucket
                    ? target.bucketKey
                    : std::string();
                mimage::core::DiagnosticLog::Write(
                    "GRID",
                    "scroll jump immediate load verticalOffset=" +
                        std::to_string(scroll.VerticalOffset()) +
                    " scrollableHeight=" + std::to_string(scroll.ScrollableHeight()) +
                    " targetIndex=" + std::to_string(targetOffset) +
                    " bucket=" + (target.fromTimelineBucket ? target.bucketKey : "-") +
                    " renderedOffset=" + std::to_string(m_renderedOffset));
                m_scrollDebounceTimer.Stop();
                LoadImagePageAtOffset(target);
                return;
            }
            mimage::core::DiagnosticLog::Write(
                "GRID",
                "scroll jump verticalOffset=" + std::to_string(scroll.VerticalOffset()) +
                " scrollableHeight=" + std::to_string(scroll.ScrollableHeight()) +
                " targetIndex=" + std::to_string(targetOffset) +
                " bucket=" + (target.fromTimelineBucket ? target.bucketKey : "-") +
                " renderedOffset=" + std::to_string(m_renderedOffset));
            m_scrollDebounceTimer.Stop();
            m_scrollDebounceTimer.Start();
            return;
        }
        // Normal wheel/pan must not re-anchor an existing target just because
        // the viewport enters estimated whitespace: that snaps the user back.
        if (!m_hasVisiblePhotos && !m_isLoadingPage && m_scrollingTowardStart &&
            FirstPhotoTop() >= scroll.ViewportHeight() && m_renderedOffset > 0) {
            LoadPreviousImageWindow();
            return;
        }
    }

    m_scrollDebounceTimer.Stop();
    m_pendingScrollOffset = -1;
    m_pendingTimelineLoadTarget = {};
    if (m_scrollingTowardStart || !m_hasMoreImages || m_isLoadingPage) {
        return;
    }

    const double renderedRemaining = RemainingToRenderedWindowEnd();
    if (renderedRemaining < 900.0) {
        mimage::core::DiagnosticLog::Write(
            "GRID",
            "sequential load near rendered window end remaining=" +
                std::to_string(renderedRemaining) +
            " verticalOffset=" + std::to_string(scroll.VerticalOffset()) +
            " viewportHeight=" + std::to_string(scroll.ViewportHeight()) +
            " scrollableHeight=" + std::to_string(scroll.ScrollableHeight()) +
            " renderedOffset=" + std::to_string(m_renderedOffset) +
            " loadedOffset=" + std::to_string(m_loadedOffset));
        LoadNextImagePage(false);
    }
}

// 当支持的文件或文件夹拖拽悬停至网格区域时，允许进行“复制”操作并提示目标
void ImageGridPage::OnGridDragOver(IInspectable const&, DragEventArgs const& args) {
    if (args.DataView().Contains(winrt::Windows::ApplicationModel::DataTransfer::StandardDataFormats::StorageItems())) {
        args.AcceptedOperation(winrt::Windows::ApplicationModel::DataTransfer::DataPackageOperation::Copy);
        args.DragUIOverride().Caption(m_currentAlbumId > 0 ? Tr(L"添加到当前相册", L"Add to this album") : Tr(L"添加到 MImage 图库", L"Add to MImage library"));
        args.DragUIOverride().IsContentVisible(true);
        args.Handled(true);
    }
}

// SCHED-01: 响应支持的文件或文件夹拖放到网格区域：在后台导入文件夹及单个图片文件，若在相册内同步加入相册
void ImageGridPage::OnGridDrop(IInspectable const&, DragEventArgs const& args) {
    if (args.Handled() ||
        !args.DataView().Contains(winrt::Windows::ApplicationModel::DataTransfer::StandardDataFormats::StorageItems())) {
        return;
    }

    args.Handled(true);
    auto deferral = args.GetDeferral();
    auto dataView = args.DataView();
    auto dispatcher = DispatcherQueue();
    auto weakThis = get_weak();
    const int64_t targetAlbumId = m_currentAlbumId;

    [](winrt::Microsoft::UI::Xaml::DragOperationDeferral deferral,
       winrt::Windows::ApplicationModel::DataTransfer::DataPackageView dataView,
       winrt::Microsoft::UI::Dispatching::DispatcherQueue dispatcher,
       winrt::weak_ref<ImageGridPage> weakThis,
       int64_t targetAlbumId) -> winrt::fire_and_forget {
        std::vector<std::wstring> droppedPaths;
        try {
            auto items = co_await dataView.GetStorageItemsAsync();
            for (auto const& item : items) {
                auto path = item.Path();
                if (!path.empty()) {
                    droppedPaths.emplace_back(path.c_str());
                }
            }
        } catch (...) {
        }
        deferral.Complete();

        if (droppedPaths.empty()) {
            co_return;
        }

        co_await winrt::resume_background();
        auto& pm = mimage::core::PhotoManager::Instance();
        int totalFound = 0;
        int totalImported = 0;
        int addedToAlbum = 0;

        for (auto const& droppedPath : droppedPaths) {
            DWORD attrs = GetFileAttributesW(droppedPath.c_str());
            if (attrs == INVALID_FILE_ATTRIBUTES) {
                continue;
            }
            if (attrs & FILE_ATTRIBUTE_DIRECTORY) {
                auto res = pm.ScanFolderDetailed(droppedPath, targetAlbumId);
                totalFound += res.found;
                totalImported += res.imported;
                addedToAlbum += res.addedToAlbum;
            } else {
                auto res = pm.ImportImageFile(droppedPath, targetAlbumId);
                totalFound += res.found;
                totalImported += res.imported;
                addedToAlbum += res.addedToAlbum;
            }
        }

        if (totalImported > 0 || addedToAlbum > 0) {
            pm.GenerateMissingThumbnails();
        }

        dispatcher.TryEnqueue([weakThis, targetAlbumId, totalFound, totalImported, addedToAlbum] {
            if (auto self = weakThis.get()) {
                if (targetAlbumId > 0) {
                    if (self->m_currentAlbumId == targetAlbumId && (totalImported > 0 || addedToAlbum > 0)) {
                        self->LoadImagesForAlbum(targetAlbumId);
                    } else if (self->m_currentAlbumId == targetAlbumId && totalFound == 0 && self->m_currentImages.empty()) {
                        self->EmptyMessage().Text(Tr(L"未发现受支持的图片或视频文件", L"No supported images or videos found"));
                    }
                } else {
                    if (totalImported > 0) {
                        self->LoadImages();
                    } else if (self->m_currentImages.empty()) {
                        self->EmptyMessage().Text(totalFound == 0
                            ? Tr(L"未发现受支持的图片或视频文件", L"No supported images or videos found")
                            : Tr(L"所选图片已存在于图库中", L"The selected photos are already in the library"));
                    }
                }
            }
        });
    }(std::move(deferral), std::move(dataView), std::move(dispatcher), std::move(weakThis), targetAlbumId);
}

// 网格区域空白或图片上的右击事件：判定点击所在的具体项并将其选中，然后显示对应的上下文操作菜单
void ImageGridPage::OnGridRightTapped(
    IInspectable const& sender,
    winrt::Microsoft::UI::Xaml::Input::RightTappedRoutedEventArgs const& args) {

    auto gridView = sender.as<GridView>();
    auto pos = args.GetPosition(gridView);

    // Walk up visual tree to find the GridViewItem container
    auto current = args.OriginalSource().try_as<DependencyObject>();
    while (current) {
        auto gvi = current.try_as<GridViewItem>();
        if (gvi) {
            auto index = gridView.IndexFromContainer(gvi);
            if (index < 0 || SourceFromItem(gridView.Items().GetAt(index)).empty()) break;

            // If right-clicked item is not in selection, select only it
            if (!gvi.IsSelected()) {
                // Deselect all first by selecting nothing, then select the target
                gridView.SelectedIndex(index);
            }

            // Build and show the context menu
            auto flyout = BuildImageContextMenu(gridView);
            flyout.ShowAt(gvi, args.GetPosition(gvi));
            args.Handled(true);
            return;
        }
        current = winrt::Microsoft::UI::Xaml::Media::VisualTreeHelper::GetParent(current);
    }

    // No item was hit; show the context menu at the grid level.
    auto flyout = BuildImageContextMenu(gridView);
    flyout.ShowAt(gridView, pos);
    args.Handled(true);
}

// 响应图片悬浮框上的“更多”按钮点击：选中对应的图片并弹出相关的上下文操作菜单
void ImageGridPage::OnGridItemMoreClick(
    IInspectable const& sender,
    RoutedEventArgs const&) {

    auto btn = sender.as<Button>();
    auto parent = winrt::Microsoft::UI::Xaml::Media::VisualTreeHelper::GetParent(btn).as<FrameworkElement>();
    // Navigate up to find the GridViewItem container
    auto current = parent.as<DependencyObject>();
    while (current) {
        auto gvi = current.try_as<GridViewItem>();
        if (gvi) {
            auto gridView = GridViewFromElement(gvi);
            auto index = gridView.IndexFromContainer(gvi);
            if (index >= 0 && !SourceFromItem(gridView.Items().GetAt(index)).empty()) {
                // Select only this item
                if (!gvi.IsSelected()) {
                    gridView.SelectedIndex(index);
                }
                auto flyout = BuildImageContextMenu(gridView);
                flyout.ShowAt(gvi, Point(0, static_cast<float>(gvi.ActualHeight())));
            }
            return;
        }
        current = winrt::Microsoft::UI::Xaml::Media::VisualTreeHelper::GetParent(current);
    }
}

// 鼠标指针进入图片瓦片：显示悬浮操作按钮、Eagle 悬停高亮边框与 150ms 缩略图微缩放
void ImageGridPage::OnGridItemPointerEntered(
    IInspectable const& sender,
    winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const&) {

    auto grid = sender.as<Grid>();
    int64_t imageId = -1;
    auto source = winrt::unbox_value_or<hstring>(grid.Tag(), L"");
    if (source.empty()) source = winrt::unbox_value_or<hstring>(grid.DataContext(), L"");
    if (!source.empty()) {
        auto found = m_sourceToImageId.find(std::wstring(source.c_str()));
        if (found != m_sourceToImageId.end()) imageId = found->second;
    }
    ApplyTileSelectionVisual(grid, imageId > 0 && IsImageIdSelected(imageId), true);

    // Hallmark Gate 11: 保持缩略图 1.0x 原比例静置，悬停仅展示操作按钮与容器描边高亮
    for (auto child : grid.Children()) {
        if (auto button = child.try_as<Button>(); button && button.Visibility() != Visibility::Visible) {
            button.Visibility(Visibility::Visible);
            mimage::ui::FadeIn(button, 120);
        }
    }
}

// 鼠标指针离开图片瓦片：隐藏悬浮操作按钮并恢复 Eagle 常态/选中态边框
void ImageGridPage::OnGridItemPointerExited(
    IInspectable const& sender,
    winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const&) {

    auto grid = sender.as<Grid>();
    int64_t imageId = -1;
    auto source = winrt::unbox_value_or<hstring>(grid.Tag(), L"");
    if (source.empty()) source = winrt::unbox_value_or<hstring>(grid.DataContext(), L"");
    if (!source.empty()) {
        auto found = m_sourceToImageId.find(std::wstring(source.c_str()));
        if (found != m_sourceToImageId.end()) imageId = found->second;
    }
    ApplyTileSelectionVisual(grid, imageId > 0 && IsImageIdSelected(imageId), false);

    for (auto child : grid.Children()) {
        if (auto button = child.try_as<Button>()) button.Visibility(Visibility::Collapsed);
    }
}

int32_t ImageGridPage::GridIndexFromSource(DependencyObject const& source) {
    auto current = source;
    while (current) {
        auto gvi = current.try_as<GridViewItem>();
        if (gvi) {
            auto gridView = GridViewFromElement(gvi);
            return gridView ? gridView.IndexFromContainer(gvi) : -1;
        }
        current = winrt::Microsoft::UI::Xaml::Media::VisualTreeHelper::GetParent(current);
    }
    return -1;
}

GridView ImageGridPage::GridViewFromElement(DependencyObject const& source) const {
    auto current = source;
    while (current) {
        if (auto gridView = current.try_as<GridView>()) {
            return gridView;
        }
        current = winrt::Microsoft::UI::Xaml::Media::VisualTreeHelper::GetParent(current);
    }
    return nullptr;
}

winrt::hstring ImageGridPage::SourceFromItem(IInspectable const& item) const {
    if (!item) {
        return {};
    }
    try {
        return winrt::unbox_value<winrt::hstring>(item);
    } catch (...) {
    }

    if (auto element = item.try_as<FrameworkElement>()) {
        if (element.Tag()) {
            try {
                return winrt::unbox_value<winrt::hstring>(element.Tag());
            } catch (...) {
            }
        }
    }
    return {};
}

int64_t ImageGridPage::ImageIdAtGridIndex(GridView const& gridView, int32_t index) {
    if (index < 0 || static_cast<uint32_t>(index) >= gridView.Items().Size()) return -1;
    auto source = SourceFromItem(gridView.Items().GetAt(index));
    auto found = m_sourceToImageId.find(std::wstring(source.c_str()));
    return found == m_sourceToImageId.end() ? -1 : found->second;
}

int32_t ImageGridPage::FirstSelectedGridIndex(GridView const& gridView) {
    auto selected = gridView.SelectedItems();
    if (selected.Size() == 0) {
        return -1;
    }

    auto first = selected.GetAt(0);
    if (auto gvi = gridView.ContainerFromItem(first).try_as<GridViewItem>()) {
        return gridView.IndexFromContainer(gvi);
    }

    auto selectedSource = SourceFromItem(first);
    auto found = m_sourceToImageIndex.find(std::wstring(selectedSource.c_str()));
    return found == m_sourceToImageIndex.end() ? -1 : found->second;
}

MenuFlyout ImageGridPage::BuildImageContextMenu(GridView const& gridView) {
    auto flyout = MenuFlyout();

    // Get selected indices and counts
    auto selectedItems = gridView.SelectedItems();
    auto selectedCount = selectedItems.Size();
    bool inAlbum = (m_currentAlbumId > 0);

    // Delete from the library or remove from the current album.
    {
        auto deleteItem = MenuFlyoutItem();
        FontIcon deleteIcon;
        deleteIcon.Glyph(L"\xE74D");
        deleteItem.Icon(deleteIcon);

        std::vector<int64_t> ids;
        FrameworkElement anchor = gridView;
        for (auto const& item : selectedItems) {
            auto source = SourceFromItem(item);
            auto it = m_sourceToImageId.find(std::wstring(source.c_str()));
            if (it != m_sourceToImageId.end()) ids.push_back(it->second);
            if (selectedCount == 1) {
                if (auto tile = gridView.ContainerFromItem(item).try_as<FrameworkElement>()) anchor = tile;
            }
        }
        deleteItem.Text(inAlbum ? Tr(L"从相册移出", L"Remove from album") : Tr(L"从索引移除", L"Remove from library"));
        deleteItem.IsEnabled(!ids.empty() && ids.size() == selectedCount);
        deleteItem.Click([weak = get_weak(), anchor, ids, album = m_currentAlbumId]
                         (IInspectable const&, RoutedEventArgs const&) {
            if (auto self = weak.get()) self->ConfirmSelectionRemoval(anchor, ids, album);
        });
        flyout.Items().Append(deleteItem);
    }

    // Set as album cover when exactly one album item is selected.
    if (inAlbum && selectedCount == 1) {
        auto coverItem = MenuFlyoutItem();
        coverItem.Text(Tr(L"设为相册封面", L"Set as album cover"));
        FontIcon coverIcon;
        coverIcon.Glyph(L"\xE17C");
        coverItem.Icon(coverIcon);
        coverItem.Click([this, gridView](IInspectable const&, RoutedEventArgs const&) {
            auto selItems = gridView.SelectedItems();
            if (selItems.Size() == 1) {
                auto gvi = gridView.ContainerFromItem(selItems.GetAt(0)).as<GridViewItem>();
                if (gvi) {
                    auto index = gridView.IndexFromContainer(gvi);
                    int64_t imgId = ImageIdAtGridIndex(gridView, index);
                    if (imgId > 0) SetImageAsAlbumCover(imgId);
                }
            }
            });
        flyout.Items().Append(coverItem);

        auto sep2 = MenuFlyoutSeparator();
        flyout.Items().Append(sep2);
    }

    // Copy selected file paths.
    {
        auto copyItem = MenuFlyoutItem();
        copyItem.Text(Tr(L"复制路径", L"Copy path"));
        FontIcon copyIcon;
        copyIcon.Glyph(L"\xE8C8");
        copyItem.Icon(copyIcon);
        copyItem.Click([this, gridView](IInspectable const&, RoutedEventArgs const&) {
            CopySelectedPaths(gridView);
            });
        flyout.Items().Append(copyItem);
    }

    if (selectedCount == 1) {
        auto detailsItem = MenuFlyoutItem();
        detailsItem.Text(Tr(L"查看详情", L"View details"));
        FontIcon detailsIcon;
        detailsIcon.Glyph(L"\xE946");
        detailsItem.Icon(detailsIcon);
        detailsItem.Click([this, gridView](IInspectable const&, RoutedEventArgs const&) {
            ShowImageDetailsDialog(FirstSelectedGridIndex(gridView));
            });
        flyout.Items().Append(detailsItem);

        int32_t firstIndex = FirstSelectedGridIndex(gridView);
        if (firstIndex >= 0 && static_cast<size_t>(firstIndex) < m_currentImages.size()) {
            const auto& selectedImg = m_currentImages[static_cast<size_t>(firstIndex)];
            if (selectedImg.id > 0 && !mimage::image::formats::IsVideoPath(selectedImg.filePath)) {
                auto aiSearchItem = MenuFlyoutItem();
                aiSearchItem.Text(Tr(L"查找相似图片 (AI)", L"Find similar photos (AI)"));
                FontIcon aiSearchIcon;
                aiSearchIcon.Glyph(L"\xE721");
                aiSearchItem.Icon(aiSearchIcon);
                const int64_t targetId = selectedImg.id;
                const std::string targetPath = selectedImg.filePath;
                aiSearchItem.Click([this, targetId, targetPath](IInspectable const&, RoutedEventArgs const&) {
                    FindSimilarImagesAsync(targetId, targetPath);
                });
                flyout.Items().Append(aiSearchItem);
            }
        }
    }

    // Add selected images to an album.
    flyout.Items().Append(BuildAlbumPickerSubMenu(Tr(L"添加到相册", L"Add to album"), gridView));

    // Locate the first selected image in File Explorer.
    if (selectedCount == 1) {
        auto openItem = MenuFlyoutItem();
        openItem.Text(Tr(L"在资源管理器中显示", L"Show in File Explorer"));
        FontIcon openIcon;
        openIcon.Glyph(L"\xE838");
        openItem.Icon(openIcon);

        openItem.Click([this, gridView](IInspectable const&, RoutedEventArgs const&) {
            auto selItems = gridView.SelectedItems();
            if (selItems.Size() > 0) {
                auto gvi = gridView.ContainerFromItem(selItems.GetAt(0)).as<GridViewItem>();
                if (gvi) {
                    auto index = gridView.IndexFromContainer(gvi);
                    auto source = SourceFromItem(gridView.Items().GetAt(index));
                    auto found = m_sourceToFilePath.find(std::wstring(source.c_str()));
                    if (found != m_sourceToFilePath.end()) {
                        auto path = winrt::to_hstring(found->second);
                        mimage::core::SafeRevealInExplorer(path.c_str());
                    }
                }
            }
            });
        flyout.Items().Append(openItem);
    }

    return flyout;
}

void ImageGridPage::ShowImageDetailsDialog(int32_t index) {
    if (index < 0 || static_cast<size_t>(index) >= m_currentImages.size()) {
        return;
    }

    int64_t imageId = m_currentImages[index].id;
    auto fullOpt = mimage::core::PhotoManager::Instance().GetImageById(imageId);
    const auto& image = fullOpt.has_value() ? *fullOpt : m_currentImages[index];
    std::ostringstream detail;

    AppendDetailLine(detail, Tr("文件名", "Filename"), image.filename);
    AppendDetailLine(detail, Tr("文件路径", "File path"), image.filePath);
    AppendDetailLine(detail, Tr("修改时间", "Modified"), image.modifiedAt.empty() ? FileModifiedKey(image) : image.modifiedAt);
    AppendDetailLine(detail, Tr("拍摄时间", "Taken"), image.dateTaken);
    AppendDetailLine(detail, Tr("入库时间", "Added"), image.dateAdded);
    detail << Tr("尺寸: ", "Dimensions: ") << image.width << " × " << image.height << "\n";
    detail << Tr("文件大小: ", "File size: ") << FileSizeText(image.fileSize) << "\n";
    AppendDetailLine(detail, Tr("相机", "Camera"), image.cameraModel);
    AppendDetailLine(detail, Tr("镜头", "Lens"), image.lens);
    AppendDetailLine(detail, Tr("焦距", "Focal length"), image.focalLength);
    AppendDetailLine(detail, Tr("曝光时间", "Exposure time"), image.exposureTime);
    detail << "ISO: " << (image.iso > 0 ? std::to_string(image.iso) : "-") << "\n";
    AppendDetailLine(detail, Tr("光圈", "Aperture"), image.aperture);
    if (std::abs(image.gpsLatitude) > 0.000001 || std::abs(image.gpsLongitude) > 0.000001) {
        detail << "GPS: " << image.gpsLatitude << ", " << image.gpsLongitude << "\n";
    } else {
        detail << "GPS: -\n";
    }
    AppendDetailLine(detail, Tr("地点", "Location"), image.locationName);
    AppendDetailLine(detail, Tr("缩略图", "Thumbnail"), image.thumbnailPath);

    auto content = ScrollViewer();
    content.MaxHeight(520);

    auto text = TextBlock();
    text.Text(winrt::to_hstring(detail.str()));
    text.TextWrapping(TextWrapping::Wrap);
    text.IsTextSelectionEnabled(true);
    winrt::Microsoft::UI::Xaml::Documents::Typography::SetNumeralAlignment(
        text, winrt::Microsoft::UI::Xaml::FontNumeralAlignment::Tabular);
    content.Content(text);

    auto dialog = ContentDialog();
    dialog.Title(winrt::box_value(Tr(L"照片详情", L"Photo details")));
    dialog.CloseButtonText(Tr(L"关闭", L"Close"));
    dialog.DefaultButton(ContentDialogButton::Close);
    dialog.Content(content);
    dialog.XamlRoot(this->XamlRoot() ? this->XamlRoot() : ImageGrid().XamlRoot());

    try {
        dialog.ShowAsync();
    } catch (winrt::hresult_error const& ex) {
        EmptyMessage().Text(Tr(L"无法显示照片详情：", L"Could not show photo details: ") + ex.message());
        EmptyMessage().Visibility(Visibility::Visible);
    }
}

winrt::fire_and_forget ImageGridPage::FindSimilarImagesAsync(int64_t imageId, std::string filePath) {
    auto lifetime = get_strong();
    if (imageId <= 0 || filePath.empty()) co_return;

    CancelTimelineTarget();
    if (m_timelineRequest) m_timelineRequest->Cancel();
    m_timelineRequest = std::make_shared<mimage::core::TimelineRequestContext>();
    const auto generation = ++m_imageLoadGeneration;
    m_timelineRequest->generation = generation;
    m_resumeImageDataLoad = {};

    m_preserveResultOrder = true;
    m_activeViewKind = ActiveViewKind::SimilarImages;
    m_similarSourceId = imageId;
    m_similarSourcePath = filePath;
    m_activeLocationFilter.clear();
    m_hasActiveGpsFilter = false;
    m_searchText.clear();
    ResetMediaFilter(false);
    m_selectedImageIds.clear();
    m_selectedItemsCache.clear();
    m_lastSelectedAnchorId = -1;
    if (m_currentAlbumId > 0) {
        m_returnAlbumId = m_currentAlbumId;
    }
    m_currentAlbumId = -1;
    m_groupByDate = true;
    m_incrementalMode = false;
    m_isLoadingPage = false;
    m_scrollDebounceTimer.Stop();
    m_pendingScrollOffset = -1;
    m_pendingTimelineLoadTarget = {};

    TimelineRail().Visibility(Visibility::Collapsed);
    GalleryVisibleDate().Text(L"");
    GalleryTitle().Text(Tr(L"相似图片 (AI)", L"Similar photos (AI)"));
    GalleryCount().Text(Tr(L"正在使用 AI 查找相似图片…", L"Finding similar photos…"));
    SearchSummary().Text(Tr(L"正在通过本地视觉模型检索相似图片…", L"Searching with the local vision model…"));
    SearchSummary().Visibility(Visibility::Visible);

    auto dispatcher = DispatcherQueue();
    auto weakThis = get_weak();
    co_await winrt::resume_background();

    std::vector<mimage::models::ImageItem> matchedImages;
    std::wstring error;
    bool usedImageFallback = false;

    try {
        auto& controller = mimage::core::AiServiceController::Instance();
        auto connection = controller.Current();
        if (!connection.port || connection.token.empty()) {
            try {
                connection = controller.EnsureStarted(
                    mimage::core::AiServiceController::Discover(
                        {}, mimage::core::AiPreferences::GetAiDeviceUtf8()));
            } catch (const std::exception& ex) {
                error = Tr(L"本地 AI 服务未启动，且自动启动失败：", L"Could not start the local AI service: ") + winrt::to_hstring(ex.what());
            } catch (...) {
                error = Tr(L"本地 AI 服务未启动，请先在“设置 -> AI 搜索”中启动并连接服务。", L"Start and connect the service under Settings → AI Search.");
            }
        }

        if (error.empty()) {
            std::unique_ptr<sqlite3, decltype(&sqlite3_close)> readDb(
                mimage::data::Database::Instance().OpenReadConnection(), &sqlite3_close);
            if (!readDb.get()) {
                error = Tr(L"无法打开图库只读数据库连接。", L"Could not open the library for reading.");
            } else {
                mimage::data::ImageRepository readRepo(readDb.get());
                auto queryItemOpt = readRepo.GetById(imageId);
                std::string usablePath = filePath;
                if (queryItemOpt) {
                    bool needsThumbnail = false;
                    usablePath = mimage::core::AiSyncCoordinator::ResolveAiImagePath(*queryItemOpt, needsThumbnail);
                    if (needsThumbnail) {
                        mimage::core::PhotoManager::Instance().GenerateThumbnail(imageId, 0, nullptr, nullptr);
                        queryItemOpt = readRepo.GetById(imageId);
                        if (queryItemOpt) {
                            usablePath = mimage::core::AiSyncCoordinator::ResolveAiImagePath(*queryItemOpt, needsThumbnail);
                        }
                        if (usablePath.empty()) {
                            error = Tr(L"该 RAW/HEIC 图片尚未生成可用缩略图，请稍后再试。", L"The RAW/HEIC thumbnail is still unavailable. Try again later.");
                        }
                    }
                }

                if (error.empty()) {
                    using winrt::Windows::Data::Json::JsonArray;
                    using winrt::Windows::Data::Json::JsonObject;
                    using winrt::Windows::Data::Json::JsonValue;

                    mimage::core::AiServiceClient client(
                        connection.port, connection.token, 15000, connection.catalogFingerprint);

                    JsonObject reqObj;
                    reqObj.Insert(L"item_id", JsonValue::CreateNumberValue(static_cast<double>(imageId)));
                    reqObj.Insert(L"top_k", JsonValue::CreateNumberValue(100));
                    auto resp = client.Post(L"/search/item", winrt::to_string(reqObj.Stringify()));

                    if (resp.status == 404) {
                        usedImageFallback = true;
                        const auto syncRows = readRepo.GetAiSyncRowsByIds({ imageId });
                        if (!syncRows.empty()) {
                            const auto& row = syncRows.front();
                            JsonObject itemObj;
                            itemObj.Insert(L"item_id", JsonValue::CreateNumberValue(static_cast<double>(imageId)));
                            itemObj.Insert(L"path", JsonValue::CreateStringValue(winrt::to_hstring(usablePath)));
                            itemObj.Insert(L"revision", JsonValue::CreateStringValue(
                                winrt::to_hstring(mimage::core::AiSyncCoordinator::BuildAiRevision(row.item))));
                            itemObj.Insert(L"meta_text", JsonValue::CreateStringValue(
                                winrt::to_hstring(mimage::core::AiSyncCoordinator::BuildAiMetaText(row))));
                            JsonArray arr;
                            arr.Append(itemObj);
                            JsonObject upsertPayload;
                            upsertPayload.Insert(L"items", arr);
                            try {
                                client.Post(L"/items/batch-upsert", winrt::to_string(upsertPayload.Stringify()));
                            } catch (...) {}
                        }

                        JsonObject imgReq;
                        imgReq.Insert(L"path", JsonValue::CreateStringValue(winrt::to_hstring(usablePath)));
                        imgReq.Insert(L"top_k", JsonValue::CreateNumberValue(100));
                        resp = client.Post(L"/search/image", winrt::to_string(imgReq.Stringify()));
                    }

                    if (resp.status == 409) {
                        try {
                            controller.ClearConnection();
                            connection = controller.EnsureStarted(
                                mimage::core::AiServiceController::Discover(
                                    {}, mimage::core::AiPreferences::GetAiDeviceUtf8()));
                            mimage::core::AiServiceClient retryClient(
                                connection.port, connection.token, 15000, connection.catalogFingerprint);
                            usedImageFallback = false;
                            resp = retryClient.Post(L"/search/item", winrt::to_string(reqObj.Stringify()));
                            if (resp.status == 404) {
                                usedImageFallback = true;
                                const auto syncRows = readRepo.GetAiSyncRowsByIds({ imageId });
                                if (!syncRows.empty()) {
                                    const auto& row = syncRows.front();
                                    JsonObject itemObj;
                                    itemObj.Insert(L"item_id", JsonValue::CreateNumberValue(static_cast<double>(imageId)));
                                    itemObj.Insert(L"path", JsonValue::CreateStringValue(winrt::to_hstring(usablePath)));
                                    itemObj.Insert(L"revision", JsonValue::CreateStringValue(
                                        winrt::to_hstring(mimage::core::AiSyncCoordinator::BuildAiRevision(row.item))));
                                    itemObj.Insert(L"meta_text", JsonValue::CreateStringValue(
                                        winrt::to_hstring(mimage::core::AiSyncCoordinator::BuildAiMetaText(row))));
                                    JsonArray arr;
                                    arr.Append(itemObj);
                                    JsonObject upsertPayload;
                                    upsertPayload.Insert(L"items", arr);
                                    try {
                                        retryClient.Post(L"/items/batch-upsert", winrt::to_string(upsertPayload.Stringify()));
                                    } catch (const std::exception& ex) {
                                        ::mimage::core::DiagnosticLog::Write("AI", std::string("FindSimilarImagesAsync 409 retry upsert failed: ") + ex.what());
                                    } catch (...) {
                                        ::mimage::core::DiagnosticLog::Write("AI", "FindSimilarImagesAsync 409 retry upsert failed");
                                    }
                                }

                                JsonObject imgReq;
                                imgReq.Insert(L"path", JsonValue::CreateStringValue(winrt::to_hstring(usablePath)));
                                imgReq.Insert(L"top_k", JsonValue::CreateNumberValue(100));
                                resp = retryClient.Post(L"/search/image", winrt::to_string(imgReq.Stringify()));
                            }
                        } catch (const std::exception& ex) {
                            ::mimage::core::DiagnosticLog::Write("AI", std::string("FindSimilarImagesAsync 409 retry search failed: ") + ex.what());
                        } catch (...) {
                            ::mimage::core::DiagnosticLog::Write("AI", "FindSimilarImagesAsync 409 retry search failed");
                        }
                    }

                    if (resp.status == 409) {
                        error = Tr(L"AI 服务的图库身份不匹配，请在设置页重新连接当前图库。", L"The AI service is using a different library. Reconnect in Settings.");
                    } else if (resp.status != 200) {
                        error = Tr(L"AI 相似图片检索失败，HTTP ", L"Similar photo search failed (HTTP ") + std::to_wstring(resp.status) + Tr(L"。", L").");
                    } else {
                        auto bodyJson = JsonObject::Parse(winrt::to_hstring(resp.body));
                        auto hitsArray = bodyJson.GetNamedArray(L"hits");
                        std::vector<int64_t> hitIds;
                        hitIds.reserve(hitsArray.Size());
                        bool hasSelfInHits = false;
                        for (auto const& hitVal : hitsArray) {
                            auto hitObj = hitVal.GetObject();
                            int64_t hitId = static_cast<int64_t>(hitObj.GetNamedNumber(L"item_id", 0));
                            if (hitId <= 0) continue;
                            if (hitId == imageId) hasSelfInHits = true;
                            hitIds.push_back(hitId);
                        }
                        for (auto& item : readRepo.GetByIds(hitIds)) {
                            if (!mimage::image::formats::IsVideoPath(item.filePath)) {
                                matchedImages.push_back(std::move(item));
                            }
                        }
                        if (!hasSelfInHits && queryItemOpt && !matchedImages.empty()) {
                            matchedImages.insert(matchedImages.begin(), *queryItemOpt);
                        }
                    }
                }
            }
        }
    } catch (...) {
        if (error.empty()) {
            error = Tr(L"无法连接本地 AI 服务，请在“设置 -> AI 搜索”中确认服务已启动。", L"Could not connect. Check the service under Settings → AI Search.");
        }
    }

    dispatcher.TryEnqueue([weakThis, generation, usedImageFallback,
                           matchedImages = std::move(matchedImages), error = std::move(error)]() mutable {
        auto self = weakThis.get();
        if (!self || self->m_imageLoadGeneration != generation) return;

        if (!error.empty()) {
            self->m_currentImages.clear();
            self->ClearRenderedImages();
            self->EmptyMessage().Text(error);
            self->GalleryCount().Text(Tr(L"0 个项目", L"0 items"));
            self->EmptyMessage().Visibility(Visibility::Visible);
            self->ImageGrid().Visibility(Visibility::Collapsed);
            self->GroupedScroll().Visibility(Visibility::Collapsed);
            self->SearchSummary().Text(error);
            self->SearchSummary().Visibility(Visibility::Visible);
            self->UpdateInspectorPanel();
            return;
        }

        if (matchedImages.empty()) {
            self->m_currentImages.clear();
            self->ClearRenderedImages();
            self->EmptyMessage().Text(
                Tr(L"当前 AI 索引库中暂无已完成的图片向量，请前往“设置 -> AI 搜索”点击“同步图库索引”后重试", L"No image vectors are ready. Select Sync Library Index under Settings → AI Search and try again."));
            self->GalleryCount().Text(Tr(L"0 个项目", L"0 items"));
            self->EmptyMessage().Visibility(Visibility::Visible);
            self->ImageGrid().Visibility(Visibility::Collapsed);
            self->GroupedScroll().Visibility(Visibility::Collapsed);
            self->SearchSummary().Text(Tr(L"暂无 AI 索引数据，请先同步图库索引", L"Sync the library to build the AI index."));
            self->SearchSummary().Visibility(Visibility::Visible);
            self->UpdateInspectorPanel();
            return;
        }

        self->PopulateGrid(matchedImages);
        std::wstring summary = Tr(L"找到 ", L"Found ") + std::to_wstring(matchedImages.size()) +
            Tr(L" 张视觉相似图片（按余弦相似度从高到低排序", L" similar photos (highest cosine similarity first");
        if (usedImageFallback) {
            summary += Tr(L"，当前图片已实时编码并加入索引队列", L", current photo encoded and queued for indexing");
        }
        summary += Tr(L"）", L")");
        self->SearchSummary().Text(summary);
        self->SearchSummary().Visibility(Visibility::Visible);
    });
}

MenuFlyoutSubItem ImageGridPage::BuildAlbumPickerSubMenu(std::wstring const& label, GridView const& gridView) {
    auto subMenu = MenuFlyoutSubItem();
    subMenu.Text(label);

    auto& pm = mimage::core::PhotoManager::Instance();
    auto albums = pm.GetAlbums();

    if (albums.empty()) {
        auto noAlbums = MenuFlyoutItem();
        noAlbums.Text(Tr(L"暂无相册", L"No albums"));
        noAlbums.IsEnabled(false);
        subMenu.Items().Append(noAlbums);
    } else {
        for (auto& album : albums) {
            if (m_currentAlbumId > 0 && album.id == m_currentAlbumId) continue;
            auto albumItem = MenuFlyoutItem();
            albumItem.Text(winrt::to_hstring(album.name));

            auto albumId = album.id;
            albumItem.Click([this, gridView, albumId](IInspectable const&, RoutedEventArgs const&) {
                AddSelectedToAlbum(gridView, albumId);
                });
            subMenu.Items().Append(albumItem);
        }
        if (subMenu.Items().Size() == 0) {
            auto noneItem = MenuFlyoutItem();
            noneItem.Text(Tr(L"暂无其他相册", L"No other albums"));
            noneItem.IsEnabled(false);
            subMenu.Items().Append(noneItem);
        }
    }

    return subMenu;
}

void ImageGridPage::ConfirmSelectionRemoval(FrameworkElement const& anchor,
    std::vector<int64_t> ids, int64_t albumId) {
    if (albumId != m_currentAlbumId) return;
    RequestRemoval(anchor, std::move(ids), albumId, [weak = get_weak(), albumId](bool undo) {
        if (auto self = weak.get(); self && !undo && self->m_currentAlbumId == albumId)
            self->ClearImageSelection();
    });
}

void ImageGridPage::CopySelectedPaths(GridView const& gridView) {
    auto selected = gridView.SelectedItems();

    std::wstring paths;
    for (uint32_t i = 0; i < selected.Size(); ++i) {
        auto source = SourceFromItem(selected.GetAt(i));
        auto found = m_sourceToFilePath.find(std::wstring(source.c_str()));
        if (found != m_sourceToFilePath.end()) {
            if (!paths.empty()) paths += L"\r\n";
            paths += winrt::to_hstring(found->second);
        }
    }

    if (!paths.empty()) {
        winrt::Windows::ApplicationModel::DataTransfer::DataPackage dataPackage;
        dataPackage.SetText(paths);
        winrt::Windows::ApplicationModel::DataTransfer::Clipboard::SetContent(dataPackage);
    }
}

void ImageGridPage::AddSelectedToAlbum(GridView const& gridView, int64_t albumId) {
    auto selected = gridView.SelectedItems();
    auto& pm = mimage::core::PhotoManager::Instance();

    for (uint32_t i = 0; i < selected.Size(); ++i) {
        auto source = SourceFromItem(selected.GetAt(i));
        auto found = m_sourceToImageId.find(std::wstring(source.c_str()));
        if (found != m_sourceToImageId.end() && found->second > 0) {
            pm.AddImageToAlbum(albumId, found->second);
        }
    }
}

void ImageGridPage::SetImageAsAlbumCover(int64_t imageId) {
    if (m_currentAlbumId <= 0) return;

    auto& pm = mimage::core::PhotoManager::Instance();
    auto albumRepo = pm.GetAlbumRepo();
    if (albumRepo) {
        albumRepo->SetCover(m_currentAlbumId, imageId);
    }
}

void ImageGridPage::OnTileContextChanged(FrameworkElement const& sender, DataContextChangedEventArgs const&) {
    OnTileImageLoaded(sender, {});
}

void ImageGridPage::OnTileImageLoaded(IInspectable const& sender, RoutedEventArgs const&) {
    auto image = sender.try_as<Image>();
    if (!image) return;
    auto source = winrt::unbox_value_or<hstring>(image.DataContext(), L"");
    if (source.empty()) source = winrt::unbox_value_or<hstring>(image.Tag(), L"");
    auto found = m_sourceToImageId.find(std::wstring(source.c_str()));
    if (found == m_sourceToImageId.end()) return;
    const int64_t imageId = found->second;
    auto parent = VisualTreeHelper::GetParent(image).try_as<Grid>();
    if (!parent) {
        if (auto innerParent = VisualTreeHelper::GetParent(image)) {
            parent = VisualTreeHelper::GetParent(innerParent).try_as<Grid>();
        }
    }
    if (!parent) return;

    // Apply photo dominant color or soft deterministic palette placeholder (UI-01)
    if (auto const* item = FindImageItemById(imageId)) {
        if (item->dominantColor != 0) {
            uint8_t a = (item->dominantColor >> 24) & 0xFF;
            if (a == 0) a = 0xFF;
            uint8_t r = (item->dominantColor >> 16) & 0xFF;
            uint8_t g = (item->dominantColor >> 8) & 0xFF;
            uint8_t b = item->dominantColor & 0xFF;
            parent.Background(SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(a, r, g, b)));
        } else {
            static const uint32_t MutedPalettes[] = {
                0xFF2A2D32, 0xFF283035, 0xFF302B2E, 0xFF29322E,
                0xFF322E28, 0xFF2B2E35, 0xFF33292C, 0xFF273232
            };
            uint32_t col = MutedPalettes[static_cast<uint64_t>(imageId) % 8];
            uint8_t r = (col >> 16) & 0xFF;
            uint8_t g = (col >> 8) & 0xFF;
            uint8_t b = col & 0xFF;
            parent.Background(SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(255, r, g, b)));
        }
    }

    for (auto child : parent.Children()) {
        auto panel = child.try_as<Border>();
        if (panel && winrt::unbox_value_or<hstring>(panel.Tag(), L"") == L"LoadError") {
            // A recycled container must not retain another image's failure.
            for (auto it = m_tileFailurePanels.begin(); it != m_tileFailurePanels.end();) {
                if (it->second == panel) it = m_tileFailurePanels.erase(it); else ++it;
            }
            m_tileFailurePanels.insert_or_assign(imageId, panel);
            auto failure = mimage::core::PhotoManager::Instance().GetThumbnailFailure(imageId);
            if (failure && !failure.IsCancelled()) {
                UpdateTileFailure(imageId, failure);
            } else if (IsBlankPlaceholderSource(std::wstring_view(source.c_str(), source.size())) ||
                       m_loadingTileStartTick.contains(imageId)) {
                SetTileLoading(imageId);
            } else {
                UpdateTileFailure(imageId, {});
            }
        } else if (panel && winrt::unbox_value_or<hstring>(panel.Tag(), L"") == L"FormatBadge") {
            std::string filePath;
            auto fileIt = m_sourceToFilePath.find(std::wstring(source.c_str()));
            if (fileIt != m_sourceToFilePath.end()) {
                filePath = fileIt->second;
            } else if (auto const* item = FindImageItemById(imageId)) {
                filePath = item->filePath;
            }
            auto badgeText = FormatBadgeLabel(filePath, false);
            if (!badgeText.empty()) {
                if (auto textBlock = panel.Child().try_as<TextBlock>()) {
                    textBlock.Text(badgeText);
                }
                panel.Visibility(Visibility::Visible);
            } else {
                panel.Visibility(Visibility::Collapsed);
            }
        }
    }
    ApplyTileSelectionVisual(parent, IsImageIdSelected(imageId), false);
}

void ImageGridPage::OnTileImageOpened(IInspectable const& sender, RoutedEventArgs const&) {
    OnTileImageLoaded(sender, {});
    auto image = sender.try_as<Image>();
    if (!image) return;
    auto source = winrt::unbox_value_or<hstring>(image.DataContext(), L"");
    if (source.empty()) source = winrt::unbox_value_or<hstring>(image.Tag(), L"");
    if (IsBlankPlaceholderSource(std::wstring_view(source.c_str(), source.size()))) {
        return;
    }
    auto found = m_sourceToImageId.find(std::wstring(source.c_str()));
    if (found == m_sourceToImageId.end()) return;
    const int64_t imageId = found->second;
    const bool wasLoading = m_loadingTileStartTick.erase(imageId) > 0;
    m_retriedTileIds.erase(imageId);
    if (m_loadingTileStartTick.empty() && m_loadingDotsTimer) {
        m_loadingDotsTimer.Stop();
    }
    UpdateTileFailure(imageId, {});
    if (wasLoading) {
        mimage::ui::FadeIn(image, 150);
    }
}

void ImageGridPage::OnTileImageFailed(IInspectable const& sender, ExceptionRoutedEventArgs const& args) {
    OnTileImageLoaded(sender, {});
    auto image = sender.try_as<Image>();
    if (!image) return;
    auto source = winrt::unbox_value_or<hstring>(image.DataContext(), L"");
    if (source.empty()) source = winrt::unbox_value_or<hstring>(image.Tag(), L"");
    auto found = m_sourceToImageId.find(std::wstring(source.c_str()));
    if (found == m_sourceToImageId.end()) return;
    const int64_t imageId = found->second;
    auto& pm = mimage::core::PhotoManager::Instance();
    auto existingFailure = pm.GetThumbnailFailure(imageId);
    if (existingFailure && !existingFailure.IsCancelled()) {
        UpdateTileFailure(imageId, existingFailure);
        return;
    }
    if (IsBlankPlaceholderSource(std::wstring_view(source.c_str(), source.size()))) {
        SetTileLoading(imageId);
        return;
    }
    if (m_retriedTileIds.insert(imageId).second) {
        for (auto& item : m_currentImages) {
            if (item.id == imageId && !item.thumbnailPath.empty() && item.thumbnailPath != item.filePath) {
                std::error_code ec;
                fs::remove(fs::path(std::wstring(winrt::to_hstring(item.thumbnailPath))), ec);
                break;
            }
        }
        SetTileLoading(imageId);
        pm.RequestThumbnail(imageId, mimage::task::TaskPriority::High, m_thumbnailViewportGeneration);
        return;
    }
    UpdateTileFailure(imageId,
        { mimage::image::LoadError::Decode, Tr("显示缩略图", "Display thumbnail"), 0, winrt::to_string(args.ErrorMessage()) });
}

void ImageGridPage::SetTileLoading(int64_t imageId) {
    m_loadingTileStartTick.try_emplace(imageId, GetTickCount64());
    auto found = m_tileFailurePanels.find(imageId);
    if (found != m_tileFailurePanels.end() && found->second) {
        auto panel = found->second;
        if (auto scrim = mimage::ui::LookupThemeBrush(*this, L"EagleTileScrimBrush")) {
            panel.Background(scrim);
        }
        if (auto text = panel.Child().try_as<TextBlock>()) {
            text.FontSize(12);
            text.Text(LoadingDotsText(m_loadingDotsStep));
        }
        if (auto parent = VisualTreeHelper::GetParent(panel).try_as<FrameworkElement>()) {
            ToolTipService::SetToolTip(parent, winrt::box_value(Tr(L"正在加载缩略图...", L"Loading thumbnail…")));
        }
        panel.Visibility(Visibility::Visible);
    }
    if (m_pageActive && m_loadingDotsTimer && !m_loadingDotsTimer.IsEnabled()) {
        m_loadingDotsTimer.Start();
    }
}

void ImageGridPage::TickLoadingDots() {
    if (!m_pageActive || m_loadingTileStartTick.empty()) {
        if (m_loadingDotsTimer) m_loadingDotsTimer.Stop();
        return;
    }
    m_loadingDotsStep = (m_loadingDotsStep + 1) % 3;
    const uint64_t nowTick = GetTickCount64();
    constexpr uint64_t TileLoadTimeoutMs = 30000;
    auto& pm = mimage::core::PhotoManager::Instance();

    std::vector<std::pair<int64_t, mimage::image::LoadFailure>> resolvedFailures;
    for (auto& [imageId, startTick] : m_loadingTileStartTick) {
        auto failure = pm.GetThumbnailFailure(imageId);
        if (failure && !failure.IsCancelled()) {
            resolvedFailures.emplace_back(imageId, std::move(failure));
            continue;
        }
        const bool inActiveWindow = !m_incrementalMode ||
            m_retriedTileIds.contains(imageId) ||
            std::any_of(m_scheduledThumbnailWindow.begin(), m_scheduledThumbnailWindow.end(),
                [imageId](auto const& entry) { return entry.first == imageId; });
        if (!inActiveWindow) {
            startTick = nowTick;
        } else if (nowTick >= startTick && (nowTick - startTick) >= TileLoadTimeoutMs) {
            resolvedFailures.emplace_back(
                imageId,
                mimage::image::LoadFailure{ mimage::image::LoadError::Timeout, Tr("加载缩略图", "Load thumbnail"), 0, Tr("等待缩略图生成超时", "Thumbnail generation timed out") });
            continue;
        }
        auto found = m_tileFailurePanels.find(imageId);
        if (found != m_tileFailurePanels.end() && found->second) {
            auto panel = found->second;
            if (auto text = panel.Child().try_as<TextBlock>()) {
                text.FontSize(12);
                text.Text(LoadingDotsText(m_loadingDotsStep));
            }
            panel.Visibility(Visibility::Visible);
        }
    }

    for (auto const& [imageId, failure] : resolvedFailures) {
        UpdateTileFailure(imageId, failure);
    }
    if (m_loadingTileStartTick.empty() && m_loadingDotsTimer) {
        m_loadingDotsTimer.Stop();
    }
}

void ImageGridPage::UpdateTileFailure(int64_t imageId, const mimage::image::LoadFailure& failure) {
    const bool hasFailure = failure && !failure.IsCancelled();
    if (hasFailure) {
        m_loadingTileStartTick.erase(imageId);
        if (m_loadingTileStartTick.empty() && m_loadingDotsTimer) {
            m_loadingDotsTimer.Stop();
        }
    }
    auto found = m_tileFailurePanels.find(imageId);
    if (found == m_tileFailurePanels.end() || !found->second) return;
    auto panel = found->second;
    if (!hasFailure) {
        if (m_loadingTileStartTick.contains(imageId)) {
            SetTileLoading(imageId);
            return;
        }
        if (auto text = panel.Child().try_as<TextBlock>()) text.Text(L"");
        if (auto parent = VisualTreeHelper::GetParent(panel).try_as<FrameworkElement>())
            ToolTipService::SetToolTip(parent, nullptr);
        panel.Visibility(Visibility::Collapsed);
        return;
    }
    if (auto errScrim = mimage::ui::LookupThemeBrush(*this, L"EagleTileErrorScrimBrush")) {
        panel.Background(errScrim);
    }
    const std::string displayMessage = FormatLoadFailureDisplay(failure);
    if (auto text = panel.Child().try_as<TextBlock>()) {
        text.FontSize(11);
        text.Text(winrt::to_hstring(displayMessage));
    }
    if (auto parent = VisualTreeHelper::GetParent(panel).try_as<FrameworkElement>()) {
        std::string tooltip = displayMessage;
        if (!mimage::i18n::IsEnglish()) {
            tooltip += "\n详情: " + failure.Message();
        } else {
            if (failure.code) tooltip += "\nError code: " + std::to_string(failure.code);
            const auto detail = mimage::ui::LoadFailureText(failure.detail);
            if (!detail.empty() && displayMessage.find(detail) == std::string::npos) {
                tooltip += "\nDetails: " + detail;
            }
        }
        ToolTipService::SetToolTip(parent, winrt::box_value(winrt::to_hstring(tooltip)));
    }
    panel.Visibility(Visibility::Visible);
}

void ImageGridPage::OnThumbnailGenerated(int64_t imageId, const std::string& thumbPath) {
    if (!m_pageActive) return;
    if (thumbPath.empty()) {
        return;
    }
    m_loadingTileStartTick.erase(imageId);
    const bool forceReload = m_retriedTileIds.erase(imageId) > 0;
    if (m_loadingTileStartTick.empty() && m_loadingDotsTimer) {
        m_loadingDotsTimer.Stop();
    }
    UpdateTileFailure(imageId, mimage::core::PhotoManager::Instance().GetThumbnailFailure(imageId));
    for (auto& image : m_currentImages) {
        if (image.id == imageId) image.thumbnailPath = thumbPath;
    }

    winrt::hstring blankSource = L"ms-appx:///Assets/Blank.png?id=" + winrt::to_hstring(imageId);
    winrt::hstring newSource = mimage::core::ToFileUri(thumbPath);

    for (auto& image : m_currentImages) {
        if (image.id == imageId) {
            image.thumbnailPath = thumbPath;
        }
    }
    if (auto cacheIt = m_selectedItemsCache.find(imageId); cacheIt != m_selectedItemsCache.end()) {
        cacheIt->second.thumbnailPath = thumbPath;
    }

    std::wstring newKey(newSource.c_str());
    auto rebindSource = [&](winrt::hstring const& oldSource, int32_t index) {
        std::wstring oldKey(oldSource.c_str());
        if (oldKey == newKey) {
            return;
        }

        auto filePath = m_sourceToFilePath.find(oldKey);
        if (filePath != m_sourceToFilePath.end()) {
            m_sourceToFilePath[newKey] = filePath->second;
        }
        else if (index >= 0 && static_cast<size_t>(index) < m_filePaths.size()) {
            m_sourceToFilePath[newKey] = m_filePaths[static_cast<size_t>(index)];
        }
        m_sourceToFilePath.erase(oldKey);

        m_sourceToImageId[newKey] = imageId;
        m_sourceToImageId.erase(oldKey);

        auto imageIndex = m_sourceToImageIndex.find(oldKey);
        if (imageIndex != m_sourceToImageIndex.end()) {
            m_sourceToImageIndex[newKey] = imageIndex->second;
        }
        else if (index >= 0) {
            m_sourceToImageIndex[newKey] = index;
        }
        m_sourceToImageIndex.erase(oldKey);
    };

    if (m_imageSources) {
        for (uint32_t i = 0; i < m_imageSources.Size(); ++i) {
            auto currentSource = m_imageSources.GetAt(i);
            bool matchesImageId =
                static_cast<size_t>(i) < m_imageIds.size() &&
                m_imageIds[static_cast<size_t>(i)] == imageId;
            if (matchesImageId || currentSource == blankSource) {
                if (currentSource == newSource && !forceReload) continue;
                const bool wasBlank = (currentSource == blankSource || forceReload);
                rebindSource(currentSource, static_cast<int32_t>(i));
                if (currentSource == newSource && forceReload) {
                    m_imageSources.SetAt(i, blankSource);
                }
                m_imageSources.SetAt(i, newSource);
                if (!m_groupByDate && wasBlank) {
                    if (auto container = ImageGrid().ContainerFromIndex(static_cast<int32_t>(i)).try_as<GridViewItem>()) {
                        if (auto root = container.ContentTemplateRoot().try_as<Panel>()) {
                            if (auto tileImage = FindTileImage(root)) {
                                mimage::ui::FadeIn(tileImage, 150);
                            }
                        }
                    }
                }
            }
        }
    }

    if (m_groupByDate) {
        auto tileEntry = m_groupTileByImageId.find(imageId);
        if (tileEntry != m_groupTileByImageId.end() && tileEntry->second) {
            auto oldSource = blankSource;
            if (tileEntry->second.Tag()) {
                try {
                    oldSource = winrt::unbox_value<winrt::hstring>(tileEntry->second.Tag());
                }
                catch (...) {
                }
            }
            int32_t index = -1;
            auto mappedIndex = m_sourceToImageIndex.find(std::wstring(oldSource.c_str()));
            if (mappedIndex != m_sourceToImageIndex.end()) {
                index = mappedIndex->second;
            }
            if (oldSource != newSource) {
                rebindSource(oldSource, index);
                tileEntry->second.Tag(winrt::box_value(newSource));
            }
        }

        auto imageEntry = m_groupImageByImageId.find(imageId);
        if (imageEntry != m_groupImageByImageId.end() && imageEntry->second) {
            imageEntry->second.Tag(winrt::box_value(newSource));
            auto bitmap = imageEntry->second.Source().try_as<BitmapImage>();
            if (!forceReload && bitmap && bitmap.UriSource() && bitmap.UriSource().RawUri() == newSource) return;
            const bool wasBlank = forceReload || !bitmap || !bitmap.UriSource() || bitmap.UriSource().RawUri() == blankSource;
            imageEntry->second.Source(TileBitmapSource(newSource));
            if (wasBlank) mimage::ui::FadeIn(imageEntry->second, 150);
        }
    }
    if (m_selectedImageIds.size() == 1 && m_selectedImageIds.front() == imageId) {
        UpdateInspectorPanel();
    }
}

void ImageGridPage::ClearVisualTreeImages(winrt::Microsoft::UI::Xaml::DependencyObject const& element) {
    if (!element) return;

    if (auto img = element.try_as<winrt::Microsoft::UI::Xaml::Controls::Image>()) {
        img.Source(nullptr);
        return;
    }

    int count = winrt::Microsoft::UI::Xaml::Media::VisualTreeHelper::GetChildrenCount(element);
    for (int i = 0; i < count; ++i) {
        auto child = winrt::Microsoft::UI::Xaml::Media::VisualTreeHelper::GetChild(element, i);
        ClearVisualTreeImages(child);
    }
}

bool ImageGridPage::IsImageIdSelected(int64_t imageId) const {
    return std::find(m_selectedImageIds.begin(), m_selectedImageIds.end(), imageId) != m_selectedImageIds.end();
}

void ImageGridPage::CacheSelectedImageItem(int64_t imageId) {
    if (imageId <= 0) return;
    auto it = m_selectedItemsCache.find(imageId);
    if (it != m_selectedItemsCache.end() && it->second.detailsHydrated) {
        return;
    }
    // OPT-18: 按需单条水合完整 EXIF 与 GPS 元数据（主键点查 <0.05ms），无需首屏为全库实例化重型字段
    auto fullOpt = mimage::core::PhotoManager::Instance().GetImageById(imageId);
    if (fullOpt) {
        m_selectedItemsCache[imageId] = std::move(*fullOpt);
        return;
    }
    for (auto const& img : m_currentImages) {
        if (img.id == imageId) {
            m_selectedItemsCache[imageId] = img;
            return;
        }
    }
}

const mimage::models::ImageItem* ImageGridPage::FindImageItemById(int64_t imageId) const {
    if (auto it = m_selectedItemsCache.find(imageId); it != m_selectedItemsCache.end()) {
        return &it->second;
    }
    for (auto const& img : m_currentImages) {
        if (img.id == imageId) {
            return &img;
        }
    }
    return nullptr;
}

void ImageGridPage::ApplyTileSelectionVisual(FrameworkElement const& tileElement, bool selected, bool hovered) {
    auto grid = tileElement.try_as<Grid>();
    if (!grid) return;

    auto accentBrush = mimage::ui::LookupThemeBrush(*this, L"EaglePrimaryAccentBrush");
    auto selectedFillBrush = mimage::ui::LookupThemeBrush(*this, L"EagleSelectedBackgroundBrush");
    auto hoverBorderBrush = mimage::ui::LookupThemeBrush(*this, L"EagleTileHoverBorderBrush");
    auto hoverTintBrush = mimage::ui::LookupThemeBrush(*this, L"EagleTileHoverTintBrush");
    auto subtleBorderBrush = mimage::ui::LookupThemeBrush(*this, L"EagleBorderSubtleBrush");
    auto hoverOverlayBrush = mimage::ui::LookupThemeBrush(*this, L"EagleTileHoverOverlayBrush");
    auto checkBorderBrush = mimage::ui::LookupThemeBrush(*this, L"EagleSelectionCheckBorderBrush");
    auto transparentBrush = SolidColorBrush(winrt::Windows::UI::Color{ 0, 0, 0, 0 });

    for (auto child : grid.Children()) {
        auto border = child.try_as<Border>();
        if (!border) continue;
        auto tag = winrt::unbox_value_or<hstring>(border.Tag(), L"");
        if (tag == L"SelectionRing") {
            if (selected) {
                if (border.BorderThickness().Left != 2 && !m_multiSelectClickMode && m_selectedImageIds.size() == 1)
                    mimage::ui::FadeIn(border, 100);
                border.BorderThickness(ThicknessHelper::FromUniformLength(2));
                if (accentBrush) border.BorderBrush(accentBrush);
                if (selectedFillBrush) border.Background(selectedFillBrush);
            } else if (hovered) {
                border.BorderThickness(ThicknessHelper::FromUniformLength(1));
                if (hoverBorderBrush) border.BorderBrush(hoverBorderBrush);
                if (hoverTintBrush) border.Background(hoverTintBrush);
            } else {
                border.BorderThickness(ThicknessHelper::FromUniformLength(1));
                if (subtleBorderBrush) border.BorderBrush(subtleBorderBrush);
                border.Background(transparentBrush);
            }
        } else if (tag == L"SelectionCheck") {
            const bool showCheck = m_multiSelectClickMode || selected;
            border.Visibility(showCheck ? Visibility::Visible : Visibility::Collapsed);
            if (showCheck) {
                if (selected) {
                    if (accentBrush) {
                        border.Background(accentBrush);
                        border.BorderBrush(accentBrush);
                    }
                } else {
                    if (hoverOverlayBrush) border.Background(hoverOverlayBrush);
                    if (checkBorderBrush) border.BorderBrush(checkBorderBrush);
                }
                if (auto icon = border.Child().try_as<UIElement>()) {
                    icon.Visibility(selected ? Visibility::Visible : Visibility::Collapsed);
                }
            }
        }
    }
}

void ImageGridPage::UpdateSelectionVisuals() {
    for (auto const& [imageId, tile] : m_groupTileByImageId) {
        if (tile) {
            ApplyTileSelectionVisual(tile, IsImageIdSelected(imageId), false);
        }
    }

    if (!m_groupByDate && ImageGrid() && !m_syncingSelection) {
        m_syncingSelection = true;
        try {
            ImageGrid().SelectedItems().Clear();
            for (uint32_t i = 0; i < ImageGrid().Items().Size(); ++i) {
                int64_t id = ImageIdAtGridIndex(ImageGrid(), static_cast<int32_t>(i));
                const bool selected = id > 0 && IsImageIdSelected(id);
                if (selected) {
                    ImageGrid().SelectedItems().Append(ImageGrid().Items().GetAt(i));
                }
                if (auto container = ImageGrid().ContainerFromIndex(static_cast<int32_t>(i)).try_as<GridViewItem>()) {
                    if (auto root = container.ContentTemplateRoot().try_as<FrameworkElement>()) {
                        ApplyTileSelectionVisual(root, selected, false);
                    }
                }
            }
        } catch (...) {
        }
        m_syncingSelection = false;
    }
}

void ImageGridPage::SelectSingleImageId(int64_t imageId) {
    if (imageId <= 0) return;
    m_selectedImageIds.clear();
    m_selectedItemsCache.clear();
    m_selectedImageIds.push_back(imageId);
    CacheSelectedImageItem(imageId);
    m_lastSelectedAnchorId = imageId;
    UpdateSelectionVisuals();
    UpdateInspectorPanel();
}

void ImageGridPage::ToggleImageIdSelection(int64_t imageId) {
    if (imageId <= 0) return;
    auto it = std::find(m_selectedImageIds.begin(), m_selectedImageIds.end(), imageId);
    if (it != m_selectedImageIds.end()) {
        m_selectedImageIds.erase(it);
        m_selectedItemsCache.erase(imageId);
    } else {
        m_selectedImageIds.push_back(imageId);
        CacheSelectedImageItem(imageId);
        m_lastSelectedAnchorId = imageId;
    }
    UpdateSelectionVisuals();
    UpdateInspectorPanel();
}

void ImageGridPage::SelectImageIdRange(int64_t targetImageId) {
    if (targetImageId <= 0) return;
    if (m_lastSelectedAnchorId <= 0) {
        SelectSingleImageId(targetImageId);
        return;
    }

    int anchorIndex = -1;
    int targetIndex = -1;
    for (int i = 0; i < static_cast<int>(m_currentImages.size()); ++i) {
        if (m_currentImages[i].id == m_lastSelectedAnchorId) anchorIndex = i;
        if (m_currentImages[i].id == targetImageId) targetIndex = i;
    }

    if (anchorIndex < 0 || targetIndex < 0) {
        SelectSingleImageId(targetImageId);
        return;
    }

    if ((::GetKeyState(VK_CONTROL) & 0x8000) == 0) {
        m_selectedImageIds.clear();
        m_selectedItemsCache.clear();
    }

    const int first = std::min(anchorIndex, targetIndex);
    const int last = std::max(anchorIndex, targetIndex);
    for (int i = first; i <= last; ++i) {
        const int64_t id = m_currentImages[i].id;
        if (!IsImageIdSelected(id)) {
            m_selectedImageIds.push_back(id);
            m_selectedItemsCache[id] = m_currentImages[i];
        }
    }
    UpdateSelectionVisuals();
    UpdateInspectorPanel();
}

void ImageGridPage::ClearImageSelection() {
    if (m_selectedImageIds.empty()) return;
    m_selectedImageIds.clear();
    m_selectedItemsCache.clear();
    m_lastSelectedAnchorId = -1;
    UpdateSelectionVisuals();
    UpdateInspectorPanel();
}

void ImageGridPage::OnGroupedScrollTapped(IInspectable const&, TappedRoutedEventArgs const& args) {
    // Tapped on empty canvas area inside GroupedScroll (tiles mark their own Tapped as Handled)
    if (args.Handled()) return;
    ClearImageSelection();
    this->Focus(FocusState::Programmatic);
}

void ImageGridPage::OnGridSelectionChanged(IInspectable const&, SelectionChangedEventArgs const&) {
    if (m_syncingSelection || m_groupByDate || !ImageGrid()) return;

    m_syncingSelection = true;
    m_selectedImageIds.clear();
    m_selectedItemsCache.clear();
    auto selectedItems = ImageGrid().SelectedItems();
    for (uint32_t i = 0; i < selectedItems.Size(); ++i) {
        auto source = SourceFromItem(selectedItems.GetAt(i));
        auto found = m_sourceToImageId.find(std::wstring(source.c_str()));
        if (found != m_sourceToImageId.end() && found->second > 0) {
            m_selectedImageIds.push_back(found->second);
            CacheSelectedImageItem(found->second);
            m_lastSelectedAnchorId = found->second;
        }
    }
    for (uint32_t i = 0; i < ImageGrid().Items().Size(); ++i) {
        if (auto container = ImageGrid().ContainerFromIndex(static_cast<int32_t>(i)).try_as<GridViewItem>()) {
            if (auto root = container.ContentTemplateRoot().try_as<FrameworkElement>()) {
                int64_t id = ImageIdAtGridIndex(ImageGrid(), static_cast<int32_t>(i));
                ApplyTileSelectionVisual(root, id > 0 && IsImageIdSelected(id), false);
            }
        }
    }
    m_syncingSelection = false;
    UpdateInspectorPanel();
}

void ImageGridPage::OnGridDoubleTapped(IInspectable const& sender, DoubleTappedRoutedEventArgs const& args) {
    auto gridView = sender.try_as<GridView>();
    if (!gridView) return;

    auto current = args.OriginalSource().try_as<DependencyObject>();
    while (current) {
        if (auto gvi = current.try_as<GridViewItem>()) {
            int32_t index = gridView.IndexFromContainer(gvi);
            if (index >= 0 && static_cast<uint32_t>(index) < gridView.Items().Size()) {
                auto source = SourceFromItem(gridView.Items().GetAt(index));
                auto found = m_sourceToFilePath.find(std::wstring(source.c_str()));
                if (found != m_sourceToFilePath.end()) {
                    args.Handled(true);
                    NavigateToPreview(found->second);
                    return;
                }
            }
            break;
        }
        current = VisualTreeHelper::GetParent(current);
    }

    if (!m_selectedImageIds.empty()) {
        if (auto const* item = FindImageItemById(m_selectedImageIds.back())) {
            args.Handled(true);
            NavigateToPreview(item->filePath);
        }
    }
}

void ImageGridPage::OnPageKeyDown(IInspectable const&, KeyRoutedEventArgs const& args) {
    if (args.Handled()) return;

    // Do not intercept keys when an interactive text input or dropdown has focus
    if (auto original = args.OriginalSource().try_as<DependencyObject>()) {
        auto cur = original;
        while (cur) {
            if (cur.try_as<TextBox>() || cur.try_as<AutoSuggestBox>() || cur.try_as<ComboBox>()) {
                return;
            }
            cur = VisualTreeHelper::GetParent(cur);
        }
    }

    using winrt::Windows::System::VirtualKey;
    const auto key = args.Key();
    const bool ctrlPressed = (::GetKeyState(VK_CONTROL) & 0x8000) != 0;
    const bool shiftPressed = (::GetKeyState(VK_SHIFT) & 0x8000) != 0;

    if (key == VirtualKey::Delete && !m_selectedImageIds.empty()) {
        args.Handled(true);
        FrameworkElement anchor = InspectorToggleButton();
        if (m_selectedImageIds.size() == 1) {
            const int64_t targetId = m_selectedImageIds.front();
            FrameworkElement tile{ nullptr };
            if (m_groupByDate) {
                if (auto it = m_groupTileByImageId.find(targetId); it != m_groupTileByImageId.end()) {
                    tile = it->second;
                }
            } else {
                for (size_t i = 0; i < m_imageIds.size(); ++i) {
                    if (m_imageIds[i] == targetId) {
                        if (auto container = ImageGrid().ContainerFromIndex(static_cast<int32_t>(i))) {
                            tile = container.try_as<FrameworkElement>();
                        }
                        break;
                    }
                }
            }
            bool tileVisible = false;
            if (tile && tile.IsLoaded() && tile.XamlRoot() && tile.ActualWidth() > 0 && tile.ActualHeight() > 0) {
                try {
                    const auto origin = tile.TransformToVisual(*this).TransformPoint({0.0f, 0.0f});
                    tileVisible = origin.Y + static_cast<float>(tile.ActualHeight()) > 0.0f &&
                                  origin.Y < static_cast<float>(ActualHeight()) &&
                                  origin.X + static_cast<float>(tile.ActualWidth()) > 0.0f &&
                                  origin.X < static_cast<float>(ActualWidth());
                } catch (...) {
                    tileVisible = false;
                }
            }
            if (tileVisible) {
                anchor = tile;
            } else if (m_inspectorVisible && RemoveSingleSelectionButton() &&
                       RemoveSingleSelectionButton().IsLoaded()) {
                anchor = RemoveSingleSelectionButton();
            }
        }
        ConfirmSelectionRemoval(anchor, m_selectedImageIds, m_currentAlbumId);
        return;
    }

    if (key == VirtualKey::Space || key == VirtualKey::Enter) {
        if (!m_selectedImageIds.empty()) {
            if (auto const* item = FindImageItemById(m_selectedImageIds.back())) {
                args.Handled(true);
                NavigateToPreview(item->filePath);
                return;
            }
        }
    } else if (key == VirtualKey::Escape) {
        if (!m_selectedImageIds.empty()) {
            ClearImageSelection();
            args.Handled(true);
        }
    } else if (key == VirtualKey::I && !ctrlPressed) {
        OnInspectorToggleClick(nullptr, nullptr);
        args.Handled(true);
    } else if (key == VirtualKey::A && ctrlPressed) {
        if (!m_currentImages.empty()) {
            m_selectedImageIds.clear();
            m_selectedItemsCache.clear();
            for (auto const& img : m_currentImages) {
                if (img.id > 0) {
                    m_selectedImageIds.push_back(img.id);
                    m_selectedItemsCache[img.id] = img;
                }
            }
            if (!m_selectedImageIds.empty()) {
                m_lastSelectedAnchorId = m_selectedImageIds.back();
            }
            UpdateSelectionVisuals();
            UpdateInspectorPanel();
            args.Handled(true);
        }
    } else if ((key == VirtualKey::Left || key == VirtualKey::Right) && m_groupByDate && !m_currentImages.empty()) {
        int currentIndex = -1;
        if (!m_selectedImageIds.empty()) {
            const int64_t targetId = m_selectedImageIds.back();
            for (int i = 0; i < static_cast<int>(m_currentImages.size()); ++i) {
                if (m_currentImages[i].id == targetId) {
                    currentIndex = i;
                    break;
                }
            }
        }
        int nextIndex = currentIndex;
        if (currentIndex < 0) {
            nextIndex = 0;
        } else if (key == VirtualKey::Left) {
            nextIndex = std::max(0, currentIndex - 1);
        } else {
            nextIndex = std::min(static_cast<int>(m_currentImages.size()) - 1, currentIndex + 1);
        }
        if (nextIndex >= 0 && nextIndex < static_cast<int>(m_currentImages.size())) {
            const int64_t nextId = m_currentImages[nextIndex].id;
            if (shiftPressed) {
                SelectImageIdRange(nextId);
            } else {
                SelectSingleImageId(nextId);
            }
            ScrollToPhoto(nextId);
            args.Handled(true);
        }
    }
}

void ImageGridPage::OnInspectorToggleClick(IInspectable const&, RoutedEventArgs const&) {
    m_inspectorVisible = !m_inspectorVisible;
    auto panel = GalleryInspectorPanel();
    const bool targetVisible = m_inspectorVisible;
    // Defer the column resize until the GPU slide settles so Frame 0 never stalls in photo relayout.
    m_sidebarMotion.Play(panel, panel.Child(), m_inspectorVisible, 0.0,
        [weak = get_weak(), targetVisible] {
            if (auto self = weak.get(); self && self->m_inspectorVisible == targetVisible) {
                self->GalleryInspectorColumn().Width(
                    GridLengthHelper::FromPixels(targetVisible ? self->GalleryInspectorPanel().Width() : 0.0));
            }
        });
    mimage::ui::ApplyThemeAccentButtonState(*this, InspectorToggleButton(), m_inspectorVisible, true);
}

void ImageGridPage::OnInspectorPreviewDoubleTapped(IInspectable const&, DoubleTappedRoutedEventArgs const& args) {
    args.Handled(true);
    OnInspectorOpenPreviewClick(nullptr, nullptr);
}

void ImageGridPage::OnInspectorOpenPreviewClick(IInspectable const&, RoutedEventArgs const&) {
    if (m_selectedImageIds.empty()) return;
    if (auto const* item = FindImageItemById(m_selectedImageIds.front())) {
        NavigateToPreview(item->filePath);
    }
}

void ImageGridPage::OnInspectorOpenExplorerClick(IInspectable const&, RoutedEventArgs const&) {
    if (m_selectedImageIds.empty()) return;
    if (auto const* item = FindImageItemById(m_selectedImageIds.front())) {
        auto path = winrt::to_hstring(item->filePath);
        mimage::core::SafeRevealInExplorer(path.c_str());
    }
}

void ImageGridPage::OnInspectorCopyPathClick(IInspectable const&, RoutedEventArgs const&) {
    if (m_selectedImageIds.empty()) return;
    std::wstring paths;
    for (int64_t id : m_selectedImageIds) {
        if (auto const* item = FindImageItemById(id)) {
            if (!paths.empty()) paths += L"\r\n";
            paths += winrt::to_hstring(item->filePath);
        }
    }
    if (!paths.empty()) {
        winrt::Windows::ApplicationModel::DataTransfer::DataPackage dataPackage;
        dataPackage.SetText(paths);
        winrt::Windows::ApplicationModel::DataTransfer::Clipboard::SetContent(dataPackage);
    }
}

void ImageGridPage::OnInspectorDeleteSelectedClick(IInspectable const& sender, RoutedEventArgs const&) {
    auto anchor = sender.try_as<FrameworkElement>();
    if (!anchor) anchor = InspectorToggleButton();
    ConfirmSelectionRemoval(anchor, m_selectedImageIds, m_currentAlbumId);
}


void ImageGridPage::OnInspectorClearSelectionClick(IInspectable const&, RoutedEventArgs const&) {
    ClearImageSelection();
}

void ImageGridPage::UpdateInspectorPanel() {
    if (!InspectorEmptyPanel() || !InspectorSinglePanel() || !InspectorBatchPanel()) {
        return;
    }

    // Refresh cached metadata for any selected items currently in the active window
    for (int64_t id : m_selectedImageIds) {
        CacheSelectedImageItem(id);
    }
    std::erase_if(m_selectedImageIds, [this](int64_t id) {
        return FindImageItemById(id) == nullptr;
    });

    const size_t selectedCount = m_selectedImageIds.size();

    if (selectedCount == 0) {
        InspectorEmptyPanel().Visibility(Visibility::Visible);
        InspectorSinglePanel().Visibility(Visibility::Collapsed);
        InspectorBatchPanel().Visibility(Visibility::Collapsed);

        InspectorEmptyTitle().Text(GalleryTitle() ? GalleryTitle().Text() : Tr(L"所有照片", L"All Photos"));
        const int totalCount = m_incrementalMode
            ? m_totalImageCount
            : static_cast<int>(m_currentImages.size());
        InspectorEmptyCount().Text(ItemCountText(totalCount));
        InspectorEmptyLoadedCount().Text(ItemCountText(m_currentImages.size()));

        std::wstring filterDesc = Tr(L"全部媒体", L"All media");
        if (m_mediaFilter == "photo") filterDesc = Tr(L"仅图片", L"Photos only");
        else if (m_mediaFilter == "raw") filterDesc = Tr(L"仅 RAW", L"RAW only");
        else if (m_mediaFilter == "video") filterDesc = Tr(L"仅视频", L"Videos only");
        if (!m_searchText.empty()) {
            filterDesc += L" | \"" + std::wstring(winrt::to_hstring(m_searchText)) + L"\"";
        }
        InspectorEmptyFilterText().Text(filterDesc);
        return;
    }

    if (selectedCount == 1) {
        const auto* item = FindImageItemById(m_selectedImageIds.front());
        if (!item) return;

        InspectorEmptyPanel().Visibility(Visibility::Collapsed);
        InspectorSinglePanel().Visibility(Visibility::Visible);
        InspectorBatchPanel().Visibility(Visibility::Collapsed);
        if (RemoveSingleSelectionButton()) {
            RemoveSingleSelectionButton().Content(winrt::box_value(
                m_currentAlbumId > 0 ? Tr(L"从相册移出", L"Remove from album") : Tr(L"从索引移除", L"Remove from library")));
        }

        auto displaySource = mimage::core::ToFileUri(DisplaySourcePath(*item));
        InspectorPreviewImage().Source(TileBitmapSource(displaySource));
        InspectorFormatBadgeText().Text(FormatBadgeLabel(item->filePath, false));
        InspectorFileNameText().Text(winrt::to_hstring(
            item->filename.empty() ? "-" : item->filename));

        if (item->width > 0 && item->height > 0) {
            InspectorInfoDimensions().Text(winrt::to_hstring(
                std::to_string(item->width) + " × " + std::to_string(item->height)));
        } else {
            InspectorInfoDimensions().Text(L"-");
        }
        InspectorInfoFileSize().Text(winrt::to_hstring(FileSizeText(item->fileSize)));
        InspectorInfoFileType().Text(FormatBadgeLabel(item->filePath, false));
        InspectorInfoDateTaken().Text(winrt::to_hstring(NonEmptyOrDash(item->dateTaken)));
        const std::string modDate = item->modifiedAt.empty() ? FileModifiedKey(*item) : item->modifiedAt;
        InspectorInfoDateModified().Text(winrt::to_hstring(NonEmptyOrDash(modDate)));
        InspectorInfoCamera().Text(winrt::to_hstring(NonEmptyOrDash(item->cameraModel)));
        InspectorInfoLens().Text(winrt::to_hstring(NonEmptyOrDash(item->lens)));

        std::string exifSummary;
        if (item->iso > 0) exifSummary += "ISO " + std::to_string(item->iso);
        if (!item->exposureTime.empty()) {
            if (!exifSummary.empty()) exifSummary += " | ";
            exifSummary += item->exposureTime;
        }
        if (const auto apertureText = mimage::models::FormatApertureDisplay(item->aperture); !apertureText.empty()) {
            if (!exifSummary.empty()) exifSummary += " | ";
            exifSummary += apertureText;
        }
        InspectorInfoExif().Text(winrt::to_hstring(NonEmptyOrDash(exifSummary)));

        if (!item->locationName.empty()) {
            InspectorInfoLocation().Text(winrt::to_hstring(item->locationName));
        } else if (std::abs(item->gpsLatitude) > 0.000001 || std::abs(item->gpsLongitude) > 0.000001) {
            InspectorInfoLocation().Text(winrt::to_hstring(
                std::format("{:.4f}, {:.4f}", item->gpsLatitude, item->gpsLongitude)));
        } else {
            InspectorInfoLocation().Text(L"-");
        }
        InspectorInfoFilePath().Text(winrt::to_hstring(NonEmptyOrDash(item->filePath)));

        // Populate Tags
        auto tags = mimage::core::PhotoManager::Instance().GetTagsForImage(item->id);
        auto tagsVec = winrt::single_threaded_observable_vector<winrt::hstring>();
        for (auto const& tag : tags) {
            tagsVec.Append(winrt::to_hstring(tag));
        }
        InspectorTagsRepeater().ItemsSource(tagsVec);
        if (InspectorNoTagsText()) {
            InspectorNoTagsText().Visibility(tags.empty() ? Visibility::Visible : Visibility::Collapsed);
        }
        return;
    }

    // selectedCount > 1 (BATCH state)
    InspectorEmptyPanel().Visibility(Visibility::Collapsed);
    InspectorSinglePanel().Visibility(Visibility::Collapsed);
    InspectorBatchPanel().Visibility(Visibility::Visible);
    RemoveSelectionButton().Content(winrt::box_value(m_currentAlbumId > 0 ? Tr(L"从相册移出选中项", L"Remove from album") : Tr(L"从索引移除选中项", L"Remove from library")));

    int64_t totalBytes = 0;
    for (int64_t id : m_selectedImageIds) {
        if (auto const* item = FindImageItemById(id)) {
            totalBytes += std::max<int64_t>(0, item->fileSize);
        }
    }
    InspectorBatchCountText().Text(winrt::to_hstring(
        Tr("已选中 ", "Selected: ") + std::to_string(selectedCount) + Tr(" 个项目", " items")));
    InspectorBatchSizeText().Text(winrt::to_hstring(
        Tr("总大小：", "Total size: ") + FileSizeText(totalBytes)));
}

} // namespace winrt::MImageNew::implementation
