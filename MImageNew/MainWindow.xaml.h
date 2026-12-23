// [主要功能]: 主窗口界面与核心交互逻辑头文件
#pragma once
#include "Views/SidebarMotion.h"
#include "MainWindow.g.h"
#include "Data/PhotoSearch.h"
#include "Task/LatestRequestWorker.h"

namespace winrt::MImageNew::implementation {

/// <summary>
/// MainWindow 类代表应用程序的主窗口。
/// 它负责管理主界面的布局（如侧边栏导航、顶部搜索栏），
/// 以及响应用户的全局操作（如导入文件夹/图片、相册管理、主题切换）。
/// </summary>
struct MainWindow : MainWindowT<MainWindow> {
    /// <summary>
    /// 构造函数，初始化组件并设置默认页面、标题栏样式及搜索防抖定时器。
    /// </summary>
    MainWindow();
    void OnSidebarToggleClick(IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);

    /// <summary>
    /// 析构函数，清理全局实例引用和设置回调。
    /// </summary>
    ~MainWindow();

    /// <summary>
    /// 侧边栏导航选项发生改变时的事件处理方法。
    /// 用于在“所有图片”、“地图”、“设置”及特定相册之间进行视图切换。
    /// </summary>
    void OnNavSelectionChanged(
        winrt::Microsoft::UI::Xaml::Controls::NavigationView const& sender,
        winrt::Microsoft::UI::Xaml::Controls::NavigationViewSelectionChangedEventArgs const& args);

    /// <summary>
    /// 侧边栏导航项被点击时的事件处理方法。
    /// 用于处理按钮点击行为，如“导入文件夹”、“导入图片文件”、“新建相册”。
    /// </summary>
    void OnNavItemInvoked(
        winrt::Microsoft::UI::Xaml::Controls::NavigationView const& sender,
        winrt::Microsoft::UI::Xaml::Controls::NavigationViewItemInvokedEventArgs const& args);

    /// <summary>
    /// 搜索框提交查询（按回车或点击搜索按钮）时的事件处理方法。
    /// </summary>
    void OnSearchQuerySubmitted(
        winrt::Microsoft::UI::Xaml::Controls::AutoSuggestBox const& sender,
        winrt::Microsoft::UI::Xaml::Controls::AutoSuggestBoxQuerySubmittedEventArgs const& args);

    /// <summary>
    /// 搜索框文本发生改变时的事件处理方法（触发防抖逻辑进行实时搜索）。
    /// </summary>
    void OnSearchModeChanged(
        IInspectable const& sender,
        winrt::Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs const& args);

    void OnSearchTextChanged(
        winrt::Microsoft::UI::Xaml::Controls::AutoSuggestBox const& sender,
        winrt::Microsoft::UI::Xaml::Controls::AutoSuggestBoxTextChangedEventArgs const& args);

    /// <summary>
    /// 点击“导入文件夹”按钮的事件处理方法。
    /// </summary>
    void OnImportFolderClick(IInspectable const& sender, winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);

    /// <summary>
    /// 点击“导入图片”按钮的事件处理方法。
    /// </summary>
    void OnImportImageFileClick(IInspectable const& sender, winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);

    /// <summary>
    /// 侧边栏导航项被右键点击的事件处理方法，用于支持上下文菜单（例如相册的重命名和删除）。
    /// </summary>
    void OnNavRightTapped(
        IInspectable const& sender,
        winrt::Microsoft::UI::Xaml::Input::RightTappedRoutedEventArgs const& args);

    /// <summary>
    /// 应用当前系统或用户设置的主题（包括标题栏颜色及界面控件的样式）。
    /// </summary>
    void ApplyTheme();

    void OnToggleMaintenanceClick(IInspectable const& sender, winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
    void OnRefreshSchedulerStatsClick(IInspectable const& sender, winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
private:
    void ApplyLanguage();
    mimage::ui::SidebarMotion m_sidebarMotion;
    bool m_sidebarExpanded = true;
    void SyncSearchModeSelection();
    void SetSearchUiVisibility(winrt::Microsoft::UI::Xaml::Visibility visibility);
    void ExecutePhotoSearch(const std::string& query);
    void RefreshSearchSuggestions();
    void CancelSearchSuggestions();
    bool HasSearchFocus();
    /// <summary>
    /// 刷新侧边栏中相册列表的显示，从数据库重新加载所有相册项。
    /// </summary>
    void RefreshAlbums();

    /// <summary>
    /// 刷新当前正在显示的图片网格页面，以显示最新的图片数据。
    /// </summary>
    void RefreshCurrentImageGrid(int64_t preferredAlbumId = -1);

    int64_t CurrentActiveAlbumId();

    /// <summary>
    /// 导航到图片网格页面，可指定特定的标签或相册 ID。
    /// </summary>
    void NavigateToImageGrid(const std::string& tag = "all", int64_t albumId = -1);

    /// <summary>
    /// 根据当前深色或浅色主题，动态调整窗口标题栏的背景色和前景色。
    /// </summary>
    void ApplyTitleBarStyle();

    /// <summary>
    /// 异步弹出文件夹选择对话框，并在后台线程启动文件夹扫描与导入任务。
    /// </summary>
    winrt::fire_and_forget ImportFolderAsync();

    /// <summary>
    /// 异步弹出文件选择对话框，并在后台线程执行单张图片的导入。
    /// </summary>
    winrt::fire_and_forget ImportImageFileAsync();

    /// <summary>
    /// 显示重命名相册的对话框，并处理重命名逻辑。
    /// </summary>
    void ShowAlbumRenameDialog(int64_t albumId, const std::string& currentName);

    /// <summary>
    /// 显示删除相册的确认对话框，并处理相册的删除操作。
    /// </summary>
    void ShowAlbumDeleteDialog(int64_t albumId, const std::string& albumName);

    /// <summary>
    /// 辅助方法：从NavigationViewItem的Tag属性中解析出对应的相册ID。
    /// </summary>
    int64_t AlbumIdFromNavItemTag(winrt::Microsoft::UI::Xaml::Controls::NavigationViewItem const& item);

    winrt::Windows::Foundation::IAsyncAction m_searchDebounce{ nullptr };
    winrt::Microsoft::UI::Xaml::DispatcherTimer m_searchTimer{ nullptr };
    winrt::Microsoft::UI::Xaml::DispatcherTimer m_schedulerMonitorTimer{ nullptr };
    uint64_t m_libraryChangedToken = 0;
    void UpdateSchedulerStatsUI();
    bool m_updatingSearchMode = false;
    bool m_restoringNavSelection = false;
    std::string m_pendingSearchQuery;
    std::vector<mimage::data::search::Suggestion> m_searchSuggestions;
    mimage::core::TimelineRequest m_suggestionRequest;
    mimage::task::LatestRequestWorker m_suggestionWorker;
};

} // namespace winrt::MImageNew::implementation

namespace winrt::MImageNew::factory_implementation {

struct MainWindow : MainWindowT<MainWindow, implementation::MainWindow> {
};

} // namespace winrt::MImageNew::factory_implementation
