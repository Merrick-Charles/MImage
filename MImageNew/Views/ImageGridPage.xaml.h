// [主要功能]: 照片瀑布流网格展示页面交互逻辑
#pragma once
#include "SidebarMotion.h"
#include "Models/ImageItem.h"
#include "Image/MediaLoad.h"
#include "Task/TaskQueue.h"
#include "Core/TimelineRequest.h"
#include "Core/TimelineNavigation.h"
#include "Task/LatestRequestWorker.h"
#include "Data/TimelineReadSession.h"
#include "Data/ImageRepository.h"
#include "ImageGridPage.g.h"

namespace winrt::MImageNew::implementation {

    // 照片流/网格页面类，负责展示照片的缩略图列表、支持按日期分组、排序、选择、拖拽和菜单操作等
    struct ImageGridPage : ImageGridPageT<ImageGridPage> {
    // 构造函数：初始化组件并执行相关的后台任务订阅
    ImageGridPage();
    void OnTileImageLoaded(IInspectable const& sender, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnTileImageOpened(IInspectable const& sender, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnTileContextChanged(winrt::Microsoft::UI::Xaml::FrameworkElement const&, winrt::Microsoft::UI::Xaml::DataContextChangedEventArgs const&);
    void OnTileImageFailed(IInspectable const& sender, winrt::Microsoft::UI::Xaml::ExceptionRoutedEventArgs const& args);
    void SetTileLoading(int64_t imageId);
    void TickLoadingDots();
    void UpdateTileFailure(int64_t imageId, const mimage::image::LoadFailure& failure);
    uint64_t m_thumbnailFailureSubscriptionToken = 0;
    std::unordered_map<int64_t, winrt::Microsoft::UI::Xaml::Controls::Border> m_tileFailurePanels;
    std::unordered_map<int64_t, uint64_t> m_loadingTileStartTick;
    std::unordered_set<int64_t> m_retriedTileIds;
    winrt::Microsoft::UI::Xaml::DispatcherTimer m_loadingDotsTimer{ nullptr };
    int m_loadingDotsStep = 0;
    ~ImageGridPage();
    // 页面被导航至此时触发，用于接收导航参数（比如筛选条件）
    void OnNavigatedTo(winrt::Microsoft::UI::Xaml::Navigation::NavigationEventArgs const& e);
    // 在网格中点击图片时触发：导航到大图预览页面
    void OnImageClick(IInspectable const& sender, winrt::Microsoft::UI::Xaml::Controls::ItemClickEventArgs const& args);
    // 处理文件拖拽悬浮于网格上方的事件
    void OnGridDragOver(IInspectable const& sender, winrt::Microsoft::UI::Xaml::DragEventArgs const& args);
    // 处理文件拖放落入网格的事件：触发后台导入
    void OnGridDrop(IInspectable const& sender, winrt::Microsoft::UI::Xaml::DragEventArgs const& args);
    // 在网格空白区域或图片上右击：弹出网格视图的上下文菜单
    void OnGridRightTapped(IInspectable const& sender, winrt::Microsoft::UI::Xaml::Input::RightTappedRoutedEventArgs const& args);
    // 图片网格项右上角“更多”按钮点击事件
    void OnGridItemMoreClick(IInspectable const& sender, winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
    // 鼠标指针进入图片项区域时触发
    void OnGridItemPointerEntered(IInspectable const& sender, winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& args);
    // 鼠标指针移出图片项区域时触发
    void OnGridItemPointerExited(IInspectable const& sender, winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& args);
    // 轻触/点击图片项，在支持选择的模式下切换选中状态
    void OnImageTileTapped(IInspectable const& sender, winrt::Microsoft::UI::Xaml::Input::TappedRoutedEventArgs const& args);
    void OnImageTileDoubleTapped(IInspectable const& sender, winrt::Microsoft::UI::Xaml::Input::DoubleTappedRoutedEventArgs const& args);
    void OnGroupedScrollTapped(IInspectable const& sender, winrt::Microsoft::UI::Xaml::Input::TappedRoutedEventArgs const& args);
    void OnGridSelectionChanged(IInspectable const& sender, winrt::Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs const& args);
    void OnGridDoubleTapped(IInspectable const& sender, winrt::Microsoft::UI::Xaml::Input::DoubleTappedRoutedEventArgs const& args);
    void OnPageKeyDown(IInspectable const& sender, winrt::Microsoft::UI::Xaml::Input::KeyRoutedEventArgs const& args);
    void OnInspectorToggleClick(IInspectable const& sender, winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
    void OnInspectorPreviewDoubleTapped(IInspectable const& sender, winrt::Microsoft::UI::Xaml::Input::DoubleTappedRoutedEventArgs const& args);
    void OnInspectorOpenPreviewClick(IInspectable const& sender, winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
    void OnInspectorOpenExplorerClick(IInspectable const& sender, winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
    void OnInspectorCopyPathClick(IInspectable const& sender, winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
    void OnInspectorDeleteSelectedClick(IInspectable const& sender, winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
    void OnInspectorClearSelectionClick(IInspectable const& sender, winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
    // 右击图片项以弹出针对单张或多张图片的上下文操作菜单
    void OnImageTileRightTapped(IInspectable const& sender, winrt::Microsoft::UI::Xaml::Input::RightTappedRoutedEventArgs const& args);
    // 修改排序方式（正序、倒序）下拉框选项时触发
    void OnSortOrderSelectionChanged(
        IInspectable const& sender,
        winrt::Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs const& args);
    // 页面网格滚动条变化时触发，用于动态加载更多缩略图和管理虚拟滚动
    void OnGroupedScrollViewChanged(
        IInspectable const& sender,
        winrt::Microsoft::UI::Xaml::Controls::ScrollViewerViewChangedEventArgs const& args);
    void OnTimelineValueChanged(IInspectable const&,
        winrt::Microsoft::UI::Xaml::Controls::Primitives::RangeBaseValueChangedEventArgs const&);
    void OnTimelineRailPointerEntered(IInspectable const& sender, winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& args);
    void OnTimelineRailPointerMoved(IInspectable const& sender, winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& args);
    void OnTimelineRailPointerExited(IInspectable const& sender, winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& args);
    void OnSelectModeClick(IInspectable const& sender, winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
    void OnSlideshowClick(IInspectable const& sender, winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
    void OnMediaFilterChanged(IInspectable const&,
        winrt::Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs const&);
    // 设置当前的搜索查询条件并刷新显示内容
    void SetSearchQuery(const std::string& query);
    // 加载全部图片列表并显示在网格中
    void LoadImages();
    // 根据给定的相册 ID 加载此相册内的图片
    void LoadImagesForAlbum(int64_t albumId);
    // 根据给定的地名字符串加载相关图片
    void LoadImagesForLocation(const std::string& locationName);
    // 根据给定的 GPS 坐标（经纬度）附近加载相关图片
    void LoadImagesForGpsCoordinate(double latitude, double longitude);
    // 增量刷新当前画廊视图（用于文件系统实时变动通知）
    void RefreshCurrentView();
    int64_t CurrentAlbumId() const noexcept { return m_currentAlbumId; }
    bool IsAllPhotosView() const noexcept { return m_activeViewKind == ActiveViewKind::AllPhotos && m_currentAlbumId <= 0; }
private:
    void ApplyLanguage();
    using ImageDataTask = std::function<void(
        mimage::data::ImageRepository&, const mimage::core::TimelineRequest&,
        mimage::data::TimelineReadSession&)>;
    void RunImageDataLoad(uint64_t generation, ImageDataTask task);
    void QueueViewportThumbnails();
    void ScheduleViewportThumbnails();
    struct TimelineLoadTarget {
        int requestedOffset = -1;
        int bucketStartOffset = 0;
        int bucketEndOffset = 0;
        double bucketLocalRatio = 0.0;
        std::string bucketKey;
        bool fromTimelineBucket = false;
        bool preserveViewport = false;

        bool IsValid() const {
            return requestedOffset >= 0;
        }
    };

    // 将当前筛选集合和目标路径传给预览页，保证预览胶片带沿用同一浏览上下文
    void NavigateToPreview(const std::string& filePath);
    // 用给定图片集合替换当前模型并按平铺或日期分组模式渲染
    void PopulateGrid(const std::vector<mimage::models::ImageItem>& images);
    // 根据当前分组模式选择平铺或日期分组渲染路径
    void RenderCurrentImages();
    // 将当前图片集合渲染到普通 GridView
    void RenderFlatImages();
    // 按日期建立分组标题和 VariableSizedWrapGrid，并逐项添加图片
    void RenderGroupedImages();
    // 重置分页、视口代次、虚拟留白和空状态，然后加载首个页面
    void ResetIncrementalImageLoad(bool groupByDate);
    // 从 m_loadedOffset 顺序加载下一页；reset 时从零重新开始
    void LoadNextImagePage(bool reset);
    // 滚动触底时在后台查询下一页，完成后批量回到 UI
    void LoadNextImagePageAsync();
    // 快速滚动后直接加载目标绝对索引所在页面，优先调度该位置附近的缩略图
    void LoadImagePageAtOffset(int offset);
    void LoadImagePageAtOffset(TimelineLoadTarget target);
    void AnchorGroupedScrollToTimelineTarget(int requestedOffset, uint64_t generation);
    void ConfirmTimelineTarget();
    void CancelTimelineTarget();
    struct ViewportPhotoAnchor { int64_t id = 0; double top = 0; };
    ViewportPhotoAnchor CaptureViewportPhotoAnchor();
    void RestoreViewportPhotoAnchor(ViewportPhotoAnchor const& anchor);
    double FirstPhotoTop();
    void LoadPreviousImageWindow();
    // 将新页面追加到当前模型并增量更新可视控件
    void AppendImagePage(const std::vector<mimage::models::ImageItem>& images);
    void UpdatePageCursor(const std::vector<mimage::models::ImageItem>& images);
    void TrimGroupedWindowToTail();
    double EstimateGroupedContentHeight(int count);
    double RemainingToRenderedWindowEnd();
    // 开启新的缩略图视口代次，使旧视口低优先级任务可被廉价取消
    uint64_t BeginThumbnailViewport();
    // 将图片加入对应日期分组，必要时创建新的分组容器
    void AppendGroupedImage(const mimage::models::ImageItem& image);
    void RelayoutPhotoGroups(bool preserveAnchor = false);
    double PhotoContentWidth();
    bool ScrollToPhoto(int64_t imageId, double relativeTop = 24.0);
    bool UpdateTimelineTrackGeometry();
    void RebuildTimelineMarkers();
    void UpdateTimelinePosition();
    void UpdateTimelineSpotlight(double pointerY);
    void ResetTimelineSpotlight();
    void JumpToTimelineIndex(int index);
    void ResetMediaFilter(bool enabled);
    // 清空已实现的图片控件及相关数据源，释放图片引用
    void ClearRenderedImages();
    // 移除底部虚拟留白，避免重复添加
    void RemoveBottomSpacer();
    // 添加表示当前页面之前未实现内容高度的顶部留白
    void AddTopSpacer();
    // 添加表示当前页面之后未实现内容高度的底部留白
    void AddBottomSpacer();
    // 按剩余图片数量估算并更新上下虚拟留白高度
    void UpdateScrollSpacers();
    // 刷新全图库时间桶元数据，用于大范围跳动时按真实时间密度定位
    void RefreshTimelineBuckets(const std::vector<mimage::models::TimelineBucket>& buckets);
    // 基于时间桶 count 重建累计 offset 和估算高度
    void RebuildTimelineBucketGeometry();
    // 判断当前上下文是否可使用时间桶定位
    bool HasTimelineBucketTargeting() const;
    // 将滚动位置映射到时间桶内的全局图片 offset
    TimelineLoadTarget TargetOffsetFromTimelineBuckets(double verticalOffset, double scrollableHeight);
    // 使用时间桶估算指定全局 offset 范围内的 grouped 高度
    double EstimateTimelineBucketRangeHeight(int startOffset, int endOffset) const;
    // 将滚动条相对位置映射为整个图库中的零基目标索引
    TimelineLoadTarget TargetOffsetFromScrollPosition();
    // 禁用静态 DataTemplate，使代码生成的可变宽图片瓦片直接显示
    void ApplyThumbnailTemplate();
    // 为图片选择缩略图或原图 URI，并维护 URI 到模型的反向映射
    winrt::hstring AddImageSource(const mimage::models::ImageItem& image);
    // 返回当前用于显示的文件路径，优先采用存在的缩略图缓存
    std::string DisplaySourcePath(const mimage::models::ImageItem& image) const;
    // 构建包含图片和悬浮操作按钮的单个网格瓦片
    winrt::Microsoft::UI::Xaml::FrameworkElement BuildImageTile(const mimage::models::ImageItem& image, bool grouped);
    // Fit 模式按图片比例计算宽度，Square 模式返回固定宽度
    double ThumbnailTileWidth(const mimage::models::ImageItem& image, double baseSize) const;
    // 生成与数据库排序一致的时间键，缺失时逐级回退
    std::string SortKey(const mimage::models::ImageItem& image) const;
    // 生成 YYYY-MM-DD 日期分组键
    std::string DateGroupKey(const mimage::models::ImageItem& image) const;
    // 将日期键转换为界面分组标题
    winrt::hstring DateGroupLabel(const std::string& key) const;
    // 从磁盘读取修改时间并转换为可排序字符串
    std::string FileModifiedKey(const mimage::models::ImageItem& image) const;
    // 判断 Ctrl/Shift 等多选手势是否处于激活状态
    bool IsSelectionGestureActive() const;
    // 应用当前缩略图尺寸和显示模式到网格布局
    void UpdateGridLayout();
    // 根据当前选择和相册上下文构建图片操作菜单
    winrt::Microsoft::UI::Xaml::Controls::MenuFlyout BuildImageContextMenu(winrt::Microsoft::UI::Xaml::Controls::GridView const& gridView);
    // 构建相册选择子菜单，并捕获当前选择用于批量添加
    winrt::Microsoft::UI::Xaml::Controls::MenuFlyoutSubItem BuildAlbumPickerSubMenu(
        std::wstring const& label,
        winrt::Microsoft::UI::Xaml::Controls::GridView const& gridView);
    // 显示指定图片的文件和 EXIF 信息
    void ShowImageDetailsDialog(int32_t index);
    // 使用本地 AI 服务查找与指定图片视觉相似的图片并按相似度排序展示
    winrt::fire_and_forget FindSimilarImagesAsync(int64_t imageId, std::string filePath);
    void ConfirmSelectionRemoval(winrt::Microsoft::UI::Xaml::FrameworkElement const& anchor,
                                 std::vector<int64_t> ids, int64_t albumId);
    uint64_t m_seenRemovalRevision{};
    int64_t m_similarSourceId{};
    std::string m_similarSourcePath;
    // 将所有选中图片的原始路径写入剪贴板
    void CopySelectedPaths(winrt::Microsoft::UI::Xaml::Controls::GridView const& gridView);
    // 将所有选中图片关联到指定相册
    void AddSelectedToAlbum(winrt::Microsoft::UI::Xaml::Controls::GridView const& gridView, int64_t albumId);
    // 将指定图片设置为当前相册封面
    void SetImageAsAlbumCover(int64_t imageId);
    // 将 GridView 项索引解析为数据库图片 ID
    int64_t ImageIdAtGridIndex(winrt::Microsoft::UI::Xaml::Controls::GridView const& gridView, int32_t index);
    // 获取首个选中项在当前 GridView 中的索引
    int32_t FirstSelectedGridIndex(winrt::Microsoft::UI::Xaml::Controls::GridView const& gridView);
    // 沿视觉树向上查找图片项容器并返回其索引
    int32_t GridIndexFromSource(winrt::Microsoft::UI::Xaml::DependencyObject const& source);
    // 从代码瓦片或字符串项中提取显示源 URI
    winrt::hstring SourceFromItem(IInspectable const& item) const;
    // 沿视觉树向上查找所属 GridView
    winrt::Microsoft::UI::Xaml::Controls::GridView GridViewFromElement(winrt::Microsoft::UI::Xaml::DependencyObject const& source) const;
    // 缩略图生成完成后更新对应可视项，忽略不属于当前模型的回调
    void OnThumbnailGenerated(int64_t imageId, const std::string& thumbPath);
    void SubscribeThumbnailNotifications();
    void UnsubscribeThumbnailNotifications();
    // 递归清空视觉树中的 Image.Source，帮助页面切换时及时释放位图
    void ClearVisualTreeImages(winrt::Microsoft::UI::Xaml::DependencyObject const& element);

    struct TimelineBucketRuntime {
        std::string key;
        int count = 0;
        int startOffset = 0;
        int endOffset = 0;
        double estimatedHeight = 0.0;
        double top = 0.0;
        double bottom = 0.0;
    };

    winrt::Windows::Foundation::Collections::IObservableVector<winrt::hstring> m_imageSources{nullptr};
    std::vector<winrt::Windows::Foundation::Collections::IObservableVector<winrt::hstring>> m_groupSources;
    std::vector<mimage::models::ImageItem> m_currentImages;
    std::vector<std::string> m_filePaths;
    std::vector<int64_t> m_imageIds;
    std::unordered_map<std::wstring, std::string> m_sourceToFilePath;
    std::unordered_map<std::wstring, int64_t> m_sourceToImageId;
    std::unordered_map<std::wstring, int32_t> m_sourceToImageIndex;
    std::unordered_map<int64_t, winrt::Microsoft::UI::Xaml::FrameworkElement> m_groupTileByImageId;
    std::unordered_map<int64_t, winrt::Microsoft::UI::Xaml::Controls::Image> m_groupImageByImageId;
    struct PhotoGroup {
        std::string key;
        winrt::Microsoft::UI::Xaml::Controls::Canvas panel{ nullptr };
        std::vector<double> ratios;
        std::vector<winrt::Microsoft::UI::Xaml::FrameworkElement> tiles;
        std::vector<int64_t> imageIds;
    };
    std::vector<PhotoGroup> m_photoGroups;
    double m_photoContentWidth = 0.0;
    uint64_t m_photoLayoutEpoch = 0;
    winrt::Microsoft::UI::Xaml::DispatcherTimer m_timelineInputTimer{ nullptr };
    int m_pendingTimelineIndex = -1;
    bool m_updatingTimeline = false;
    bool m_suppressProgrammaticScroll = false;
    bool m_hasVisiblePhotos = false;
    bool m_preservingViewport = false;
    bool m_scrollingTowardStart = false;
    double m_lastGroupedOffset = 0;
    mimage::core::timeline::TargetReach m_timelineAnchor;
    winrt::Microsoft::UI::Xaml::DispatcherTimer m_timelineAnchorTimer{ nullptr };
    double m_timelineTrackTop = -1, m_timelineTrackHeight = -1;
    bool m_updatingMediaFilter = false;
    std::string m_mediaFilter;
    std::string m_searchText;
    enum class ActiveViewKind {
        AllPhotos,
        Album,
        Search,
        Location,
        GpsCoordinate,
        SimilarImages,
    };
    ActiveViewKind m_activeViewKind = ActiveViewKind::AllPhotos;
    std::string m_activeLocationFilter;
    double m_activeGpsLat = 0.0;
    double m_activeGpsLon = 0.0;
    bool m_hasActiveGpsFilter = false;
    winrt::Microsoft::UI::Xaml::Controls::Border m_topSpacer{ nullptr };
    winrt::Microsoft::UI::Xaml::Controls::Border m_bottomSpacer{ nullptr };
    std::string m_activeGroupKey;
    std::vector<TimelineBucketRuntime> m_timelineBuckets;
    double m_timelineBucketsEstimatedHeight = 0.0;
    int m_lastTimelineBucketLogTarget = -1;
    std::string m_lastTimelineBucketLogKey;
    int m_loadedOffset = 0;
    int m_renderedOffset = 0;
    int m_totalImageCount = 0;
    std::string m_pageCursorSortKey;
    int64_t m_pageCursorId = 0;
    bool m_hasPageCursor = false;
    bool m_hasMoreImages = false;
    bool m_isLoadingPage = false;
    bool m_incrementalMode = false;
    int64_t m_currentAlbumId = -1;
    int64_t m_returnAlbumId = -1;
    bool m_sortAscending = false;
    bool m_groupByDate = true;
    bool m_preserveResultOrder = false;
    winrt::Microsoft::UI::Xaml::DispatcherTimer m_scrollDebounceTimer{ nullptr };
    int m_pendingScrollOffset = -1;
    TimelineLoadTarget m_pendingTimelineLoadTarget;
    uint64_t m_lastTimelineJumpLoadTick = 0;
    std::string m_lastTimelineJumpLoadBucketKey;
    uint64_t m_imageLoadGeneration = 0;
    uint64_t m_thumbnailViewportGeneration = 0;
    uint64_t m_thumbnailSubscriptionToken = 0;
    bool m_renderedEnglish = false;
    bool m_renderedAspectFit = true;
    mimage::core::TimelineRequest m_timelineRequest;
    mimage::task::LatestRequestWorker m_imageDataWorker;
    winrt::Microsoft::UI::Xaml::DispatcherTimer m_viewportTimer{ nullptr };
    bool m_pageActive = true;
    bool m_hasScheduledThumbnailWindow = false;
    size_t m_thumbnailFocusIndex = 0;
    winrt::Microsoft::UI::Xaml::Controls::ScrollViewer m_flatScroll{ nullptr };
    winrt::event_token m_flatScrollToken{};
    std::vector<std::pair<int64_t, bool>> m_scheduledThumbnailWindow;
    std::function<void()> m_resumeImageDataLoad;
    bool IsImageIdSelected(int64_t imageId) const;
    void SelectSingleImageId(int64_t imageId);
    void ToggleImageIdSelection(int64_t imageId);
    void SelectImageIdRange(int64_t targetImageId);
    void ClearImageSelection();
    void ApplyTileSelectionVisual(winrt::Microsoft::UI::Xaml::FrameworkElement const& tileElement, bool selected, bool hovered = false);
    void UpdateSelectionVisuals();
    void UpdateInspectorPanel();
    const mimage::models::ImageItem* FindImageItemById(int64_t imageId) const;
    void CacheSelectedImageItem(int64_t imageId);
    std::unordered_map<int64_t, mimage::models::ImageItem> m_selectedItemsCache;
    std::vector<int64_t> m_selectedImageIds;
    int64_t m_lastSelectedAnchorId = -1;
    mimage::ui::SidebarMotion m_sidebarMotion;
    bool m_inspectorVisible = true;
    bool m_syncingSelection = false;
    bool m_multiSelectClickMode = false;
    uint64_t m_libraryChangedToken = 0;
    // OPT-21: 画廊无限流水深度虚拟化之元素容器复用池 (Element Recycling Pool)
    std::vector<winrt::Microsoft::UI::Xaml::Controls::Grid> m_tileRecyclePool;
    static constexpr size_t kMaxTileRecyclePoolSize = 256;
};

} // namespace winrt::MImageNew::implementation

namespace winrt::MImageNew::factory_implementation {
struct ImageGridPage : ImageGridPageT<ImageGridPage, implementation::ImageGridPage> {};
} // namespace winrt::MImageNew::factory_implementation
