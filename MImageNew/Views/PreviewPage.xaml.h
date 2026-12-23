// [主要功能]: 单张大图详情与预览页面
#pragma once
#include "SidebarMotion.h"
#include "Image/MediaLoad.h"
#include "Image/ImageDecoder.h"
#include "Task/LatestRequestWorker.h"
#include <atomic>
#include <list>
#include <unordered_map>
#include <memory>

#include "Models/ImageItem.h"
#include "PreviewPage.g.h"

namespace winrt::MImageNew::implementation {

    // OPT-19: 解码位图内存字节预算 LRU 缓存条目
    struct DecodedBitmapEntry {
        int64_t imageId = 0;
        winrt::Microsoft::UI::Xaml::Media::Imaging::BitmapImage bitmap{ nullptr };
        size_t estimatedBytes = 0;
        bool isFullResolution = false;
    };

    // OPT-19: 预览页解码位图内存字节预算 LRU 缓存池 (默认 384MB 上限)
    class DecodedBitmapLruCache {
    public:
        explicit DecodedBitmapLruCache(size_t maxBytes = 384 * 1024 * 1024)
            : m_maxBytes(maxBytes) {}

        void Put(int64_t imageId, winrt::Microsoft::UI::Xaml::Media::Imaging::BitmapImage bitmap, size_t bytes, bool isFullRes, int64_t activeImageIdToProtect) {
            if (imageId <= 0 || !bitmap) return;
            auto it = m_map.find(imageId);
            if (it != m_map.end()) {
                m_totalBytes -= it->second->estimatedBytes;
                it->second->bitmap = bitmap;
                it->second->estimatedBytes = bytes;
                it->second->isFullResolution = isFullRes;
                m_list.splice(m_list.begin(), m_list, it->second);
                m_totalBytes += bytes;
            } else {
                m_list.push_front(DecodedBitmapEntry{ imageId, bitmap, bytes, isFullRes });
                m_map[imageId] = m_list.begin();
                m_totalBytes += bytes;
            }
            EvictIfNeeded(activeImageIdToProtect);
        }

        winrt::Microsoft::UI::Xaml::Media::Imaging::BitmapImage Get(int64_t imageId, bool* outIsFullResolution = nullptr) {
            auto it = m_map.find(imageId);
            if (it == m_map.end()) return nullptr;
            m_list.splice(m_list.begin(), m_list, it->second);
            if (outIsFullResolution) *outIsFullResolution = it->second->isFullResolution;
            return it->second->bitmap;
        }

        bool Contains(int64_t imageId) const {
            return m_map.find(imageId) != m_map.end();
        }

        void Clear() {
            m_list.clear();
            m_map.clear();
            m_totalBytes = 0;
        }

        size_t TotalBytes() const { return m_totalBytes; }
        size_t Size() const { return m_map.size(); }

    private:
        void EvictIfNeeded(int64_t activeImageIdToProtect) {
            while (m_totalBytes > m_maxBytes && m_list.size() > 1) {
                auto rit = m_list.rbegin();
                if (rit->imageId == activeImageIdToProtect) {
                    ++rit;
                    if (rit == m_list.rend()) break;
                }
                auto forwardIt = std::next(rit).base();
                m_totalBytes -= forwardIt->estimatedBytes;
                m_map.erase(forwardIt->imageId);
                m_list.erase(forwardIt);
            }
        }

        size_t m_maxBytes{ 384 * 1024 * 1024 };
        size_t m_totalBytes{ 0 };
        std::list<DecodedBitmapEntry> m_list;
        std::unordered_map<int64_t, std::list<DecodedBitmapEntry>::iterator> m_map;
    };

    // 大图预览页面类，负责展示图片的高清大图、支持缩放拖拽及相关管理操作
    struct PreviewPage : PreviewPageT<PreviewPage> {
    // 构造函数：初始化组件并设置相关事件和状态
    PreviewPage();
    void OnRetryImageClick(IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    ~PreviewPage();
    // 静态方法：设置大图预览的导航上下文，包括所有相关的图片列表以及初始选中的图片路径
    static void SetNavigationContext(
        std::vector<mimage::models::ImageItem> images,
        const std::string& selectedPath);
    // 当页面被导航到时触发，用于解析传递的参数并加载初始图像
    void OnNavigatedTo(winrt::Microsoft::UI::Xaml::Navigation::NavigationEventArgs const& e);
    // 点击返回按钮：退回到上一级页面（通常是网格视图）
    void OnBackClick(IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    // 点击上一张按钮：在图片列表中切换到前一张图片
    void OnPrevClick(IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    // 点击下一张按钮：在图片列表中切换到后一张图片
    void OnNextClick(IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    // 点击收藏按钮：切换当前图片的收藏（喜爱）状态
    void OnFavoriteClick(IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    // 点击信息按钮：切换右侧图片详细信息面板的显示或隐藏
    void OnInfoClick(IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    // 点击复制路径按钮：将当前图片的完整文件路径复制到系统剪贴板
    void OnCopyClick(IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    // 点击复制文件名按钮：仅将当前图片的文件名复制到剪贴板
    void OnCopyFileNameClick(IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    // 点击“打开文件”按钮：调用系统默认关联程序打开当前图片
    void OnOpenFileClick(IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    // 点击“在资源管理器中显示”按钮：打开文件资源管理器并定位到该图片文件
    void OnOpenInExplorerClick(IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    // 点击删除按钮：从图库数据库中移除当前图片记录并切换到相邻图片；不会删除磁盘原文件
    void OnDeleteClick(IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    // 预览区域右键点击：弹出包含操作选项的上下文菜单
    void OnPreviewRightTapped(IInspectable const&, winrt::Microsoft::UI::Xaml::Input::RightTappedRoutedEventArgs const& args);
    // 预览区域按住 Ctrl 滚动鼠标滚轮：以鼠标位置为锚点缩放图片
    void OnPreviewPointerWheelChanged(IInspectable const&, winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& args);
    // 预览区域鼠标按下：记录起始点位置以准备拖拽平移或处理其他快捷点击
    void OnPreviewPointerPressed(IInspectable const&, winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& args);
    // 预览区域鼠标移动：在放大状态下执行图片的拖拽平移逻辑
    void OnPreviewPointerMoved(IInspectable const&, winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& args);
    // 预览区域鼠标释放：结束当前的拖拽平移等手势操作
    void OnPreviewPointerReleased(IInspectable const&, winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& args);
    // 预览区域双击鼠标：在 100% 基准倍率和 200% 倍率之间切换
    void OnPreviewDoubleTapped(IInspectable const&, winrt::Microsoft::UI::Xaml::Input::DoubleTappedRoutedEventArgs const& args);
    // 图片渲染表面尺寸改变：调整内部排版和缩放显示区域
    void OnImageSurfaceSizeChanged(IInspectable const&, winrt::Microsoft::UI::Xaml::SizeChangedEventArgs const& args);
    // 预览区域 ScrollViewer 视图发生变化：刷新缩放百分比和缩放按钮状态
    void OnPreviewScrollViewChanged(IInspectable const&, winrt::Microsoft::UI::Xaml::Controls::ScrollViewerViewChangedEventArgs const& args);
    // 点击“缩小”按钮：按步长减小当前图片的缩放倍率
    void OnZoomOutClick(IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    // 点击缩放百分比按钮：将倍率重置为 100% 基准值
    void OnZoomResetClick(IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    // 点击“放大”按钮：按步长增加当前图片的缩放倍率
    void OnZoomInClick(IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    // 页面接收到键盘按键事件：处理诸如方向键切换图片、Esc 退出的快捷键功能
    void OnPageKeyDown(IInspectable const&, winrt::Microsoft::UI::Xaml::Input::KeyRoutedEventArgs const& args);
    // 底部胶片带列表选中项发生改变：同步主视图加载对应的高清大图
    void OnFilmstripSelectionChanged(IInspectable const&, winrt::Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs const& args);
    // 底部胶片带列表区域尺寸改变：调整左右垫片大小以维持布局
    void OnFilmstripSizeChanged(IInspectable const&, winrt::Microsoft::UI::Xaml::SizeChangedEventArgs const&);
    // 导航到并加载指定的图像路径（用于内部的方法调用）
    void NavigateToImage(const std::string& filePath);
private:
    void ApplyLanguage();
    void StartLoadingIndicator();
    void StopLoadingIndicator();
    void ShowLoadFailure(const mimage::image::LoadFailure& failure);
    void SubmitPreviewTask(uint64_t generation, std::function<void()> task);
    void StartLoadWatchdog();
    mimage::task::LatestRequestWorker m_previewWorker;
    mimage::core::TimelineRequest m_previewRequest;
    bool m_pageActive = true;
    bool m_resumePreviewOnLoad = false;
    bool m_forcePreviewRegeneration = false;
    mimage::image::LoadFailure m_loadFailure;
    winrt::Microsoft::UI::Xaml::DispatcherTimer m_loadWatchdog{ nullptr };
    winrt::Microsoft::UI::Xaml::DispatcherTimer m_loadingDotsTimer{ nullptr };
    int m_loadingDotsStep = 0;
    // 按当前索引渐进加载主图：先显示缩略图或受限尺寸预览，再加载原始文件
    void UpdateDisplay(bool forceRegenerate = false);
    void RevealPreviewImage();
    // 快速层稳定后延迟请求原图；放大时可立即触发
    void ScheduleOriginalLoad(uint64_t loadGeneration, bool immediate);
    // 为当前代次创建原图 BitmapImage，失败时保留快速层
    void LoadOriginalForGeneration(uint64_t loadGeneration);
    void SchedulePreviewTierLoad(uint64_t loadGeneration);
    void ScheduleRawPreviewLoad(
        uint64_t loadGeneration,
        bool highQuality);
    void PrefetchAdjacentPreviews(uint64_t loadGeneration);
    // 使用当前图片模型刷新右侧文件、EXIF、GPS 和标签信息
    void UpdateInfoPanel();
    // 根据当前预览窗口重建底部胶片带，并同步当前选中项
    void PopulateFilmstrip();
    // 胶片项由代码构建，清除 XAML DataTemplate 以避免二次包装
    void ApplyFilmstripTemplate();
    // 将胶片带选择同步到当前图片索引，并安排居中滚动
    void SyncFilmstripSelection(bool disableAnimation = false);
    // 先实现选中容器，再按实际坐标将其中心对齐胶片带视口中心
    void CenterFilmstripOnCurrent(bool disableAnimation = false);
    // 更新首尾留白，使第一张和最后一张缩略图也能位于视口中心
    void UpdateFilmstripEdgeSpacers();
    // 从 ListView 视觉树中查找其内部横向 ScrollViewer
    winrt::Microsoft::UI::Xaml::Controls::ScrollViewer FindFilmstripScrollViewer(
        winrt::Microsoft::UI::Xaml::DependencyObject const& root) const;
    // 创建胶片缩略图；缓存缺失时请求后台生成并临时使用原图低分辨率解码
    winrt::Microsoft::UI::Xaml::FrameworkElement BuildFilmstripTile(const mimage::models::ImageItem& image);
    // 按当前索引和浏览方向分级请求胶片带缩略图
    void ScheduleFilmstripThumbnailRequests();
    void SubscribeThumbnailNotifications();
    void UnsubscribeThumbnailNotifications();
    void OnThumbnailGenerated(int64_t imageId, const std::string& thumbnailPath);
    // 根据缩略图模式计算胶片项宽度，Fit 模式保留图片长宽比
    double FilmstripTileWidth(const mimage::models::ImageItem& image) const;
    // 优先消费调用页面提供的筛选上下文，否则按全库排序定位目标图片
    void LoadPreviewWindowForPath(const std::string& filePath);
    // 消费一次性导航上下文，并围绕目标图片构造有限预览窗口
    bool LoadNavigationContextForPath(const std::string& filePath);
    // 围绕绝对索引加载最多 121 张图片，限制预览页的内存和控件数量
    void LoadPreviewWindowAtAbsoluteIndex(int absoluteIndex);
    // 将预览窗口内局部索引转换为当前浏览集合中的绝对索引
    int CurrentAbsoluteIndex() const;
    // 构建当前图片的打开、收藏、相册、复制和移除操作菜单
    winrt::Microsoft::UI::Xaml::Controls::MenuFlyout BuildPreviewContextMenu();
    // 返回当前图片对象；索引无效时返回 nullptr
    mimage::models::ImageItem* CurrentImage();
    // 将 UTF-8 文本写入系统剪贴板
    void CopyTextToClipboard(std::string const& text);
    // 在资源管理器中选中当前图片文件
    void OpenCurrentInExplorer();
    // 使用系统默认关联应用打开当前图片文件
    void OpenCurrentWithDefaultApp();
    // 将缩放恢复为 100% 基准倍率
    void ResetZoom();
    // 限制缩放范围为 100%-500%，默认围绕视口中心改变倍率
    void SetZoom(float zoomFactor, bool disableAnimation = false);
    // 按固定倍率步长放大或缩小
    void StepZoom(float multiplier);
    // 以当前可见区域中心为缩放锚点
    void ChangeZoomAroundViewportCenter(float zoomFactor, bool disableAnimation);
    // 保持指定视口坐标对应的图片内容在缩放前后位于同一屏幕位置
    void ChangeZoomAroundViewportPoint(float zoomFactor, double anchorX, double anchorY, bool disableAnimation);
    // 更新缩放百分比及放大、缩小按钮的可用状态
    void UpdateZoomText();
    // 按当前倍率更新主图内容区域尺寸
    void UpdatePreviewContentSize();
    // 按当前倍率和平移量一次性提交 Composition 变换
    void ApplyPreviewTransform();
    // 将平移限制在内容边界内；内容小于 viewport 时保持居中
    void ConstrainPreviewTranslation();
    // 结束鼠标中键平移并释放指针捕获
    void EndMiddleButtonPan(winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& args);

    // OPT-23: 超高像素 (100MP+) 视口流式分块瓦片金字塔解码器
    void ScheduleTileOverlayUpdate();
    void RequestTileOverlay();
    void ApplyTileOverlay(const mimage::image::DecodedTile& tile, uint64_t tileGen);
    void ClearTileOverlay();
    bool CalculateVisibleRoi(int& outRoiX, int& outRoiY, int& outRoiW, int& outRoiH);
    void GetImageDisplayBounds(double& dispX, double& dispY, double& dispW, double& dispH);

    int64_t m_currentImageId = -1;
    std::vector<mimage::models::ImageItem> m_navigationImageList;
    std::vector<mimage::models::ImageItem> m_imageList;
    size_t m_currentIndex = 0;
    int m_windowOffset = 0;
    int m_totalImageCount = 0;
    mimage::ui::SidebarMotion m_sidebarMotion;
    bool m_infoVisible = false;
    bool m_hasNavigationContext = false;
    bool m_isMiddleButtonPanning = false;
    winrt::Windows::Foundation::Point m_lastPanPoint{};
    float m_zoomFactor = 1.0f;
    double m_zoomTranslationX = 0.0;
    double m_zoomTranslationY = 0.0;
    uint64_t m_imageLoadGeneration = 0;
    std::shared_ptr<std::atomic<uint64_t>> m_activeImageLoadGeneration =
        std::make_shared<std::atomic<uint64_t>>(0);
    std::shared_ptr<std::atomic<int64_t>> m_activePreviewImageId =
        std::make_shared<std::atomic<int64_t>>(-1);
    uint64_t m_pendingOriginalGeneration = 0;
    bool m_originalLoadStarted = false;
    bool m_originalReady = false;
    bool m_previewTierLoadStarted = false;
    bool m_currentIsRaw = false;
    bool m_rawPreviewLoadStarted = false;
    bool m_rawHighQualityStarted = false;
    winrt::Microsoft::UI::Xaml::DispatcherTimer m_originalLoadTimer{ nullptr };
    uint64_t m_filmstripCenterGeneration = 0;
    uint64_t m_thumbnailViewportGeneration = 0;
    uint64_t m_thumbnailSubscriptionToken = 0;
    int m_navigationDirection = 1;
    std::unordered_map<int64_t, winrt::Microsoft::UI::Xaml::Controls::Image>
        m_filmstripImages;
    winrt::Microsoft::UI::Xaml::FrameworkElement m_filmstripLeadingSpacer{ nullptr };
    winrt::Microsoft::UI::Xaml::FrameworkElement m_filmstripTrailingSpacer{ nullptr };
    winrt::Microsoft::UI::Xaml::DispatcherTimer m_tileDebounceTimer{ nullptr };
    uint64_t m_tileLoadGeneration = 0;
    DecodedBitmapLruCache m_decodedBitmapLru{ 384 * 1024 * 1024 };
};

} // namespace winrt::MImageNew::implementation

namespace winrt::MImageNew::factory_implementation {
struct PreviewPage : PreviewPageT<PreviewPage, implementation::PreviewPage> {};
} // namespace winrt::MImageNew::factory_implementation
