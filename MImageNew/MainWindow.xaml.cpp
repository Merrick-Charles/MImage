// [主要功能]: 主窗口界面与核心交互逻辑实现
#include "pch.h"
#include "Core/Localization.h"
#include "Views/LocalizedControls.h"
#include "Views/InteractionMotion.h"
#include "Views/RemovalPrompt.h"
#include "Image/MediaFormats.h"
#include "MainWindow.xaml.h"
#include "Resource.h"
#include "Core/AlbumImportPolicy.h"
#include "Core/PhotoManager.h"
#include "Core/AppSettings.h"
#include "Core/AiPreferences.h"
#include "Core/DiagnosticLog.h"
#include "Data/AlbumRepository.h"
#include "Data/Database.h"
#include "Data/ImageRepository.h"
#include "Data/TimelineReadSession.h"
#include "Data/PhotoSearch.h"
#include "Views/ImageGridPage.xaml.h"
#include "Views/MapPage.xaml.h"
#include "Views/SettingsPage.xaml.h"
#include "Task/TaskQueue.h"
#include <microsoft.ui.xaml.window.h>
#include <shobjidl_core.h>
#include <winrt/Microsoft.UI.Windowing.h>
#include <winrt/Microsoft.UI.Xaml.Automation.h>
#include <winrt/Microsoft.UI.Xaml.Input.h>
#include <winrt/Windows.UI.h>
#include <winrt/Windows.UI.ViewManagement.h>
#include "Views/ThemeResourceHelper.h"
#include <winrt/Microsoft.UI.Xaml.Media.Animation.h>

using namespace winrt::Microsoft::UI::Xaml;
using namespace winrt::Microsoft::UI::Xaml::Controls;
using namespace winrt::Microsoft::UI::Xaml::Input;
using namespace winrt::Microsoft::UI::Xaml::Media;
using namespace winrt::Microsoft::UI::Xaml::Navigation;
using namespace winrt::Windows::UI::Xaml::Interop;

namespace winrt::MImageNew::implementation {
using mimage::i18n::Tr;
namespace {
    constexpr uint32_t StaticMenuItemCount = 5;

    TypeName PageType(const wchar_t* name) {
        return { winrt::hstring(name), TypeKind::Metadata };
    }

    HWND WindowHandle(winrt::Microsoft::UI::Xaml::Window const& window) {
        HWND hwnd{};
        auto nativeWindow = window.as<IWindowNative>();
        winrt::check_hresult(nativeWindow->get_WindowHandle(&hwnd));
        return hwnd;
    }

    void SetWindowIcons(HWND hwnd) {
        // Use the same embedded icon as Explorer, including in unpackaged builds.
        // LR_SHARED keeps the handles valid for the lifetime of the module.
        const auto dpi = ::GetDpiForWindow(hwnd);
        auto setIcon = [hwnd, dpi](WPARAM kind, int width, int height) {
            const auto icon = ::LoadImageW(::GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDI_MIMAGE),
                IMAGE_ICON, ::GetSystemMetricsForDpi(width, dpi), ::GetSystemMetricsForDpi(height, dpi), LR_SHARED);
            if (icon) {
                ::SendMessageW(hwnd, WM_SETICON, kind, reinterpret_cast<LPARAM>(icon));
            } else {
                mimage::core::DiagnosticLog::Write("APP", "Could not load embedded MImage icon");
            }
        };
        setIcon(ICON_BIG, SM_CXICON, SM_CYICON);
        setIcon(ICON_SMALL, SM_CXSMICON, SM_CYSMICON);
    }

    std::optional<std::wstring> ShellItemPath(IShellItem* item) {
        PWSTR rawPath = nullptr;
        if (!item || FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &rawPath)) || !rawPath) {
            return std::nullopt;
        }

        std::wstring path(rawPath);
        CoTaskMemFree(rawPath);
        if (path.empty()) {
            return std::nullopt;
        }

        return path;
    }

    winrt::com_ptr<IFileOpenDialog> CreateFileOpenDialog(
        FILEOPENDIALOGOPTIONS options,
        const wchar_t* title) {
        IFileOpenDialog* rawDialog = nullptr;
        if (FAILED(CoCreateInstance(
            CLSID_FileOpenDialog,
            nullptr,
            CLSCTX_INPROC_SERVER,
            IID_PPV_ARGS(&rawDialog)))) {
            return nullptr;
        }

        winrt::com_ptr<IFileOpenDialog> dialog;
        dialog.attach(rawDialog);
        dialog->SetOptions(options);
        dialog->SetTitle(title);
        return dialog;
    }

    std::optional<std::wstring> PickFolderPath(HWND owner, const wchar_t* title) {
        auto dialog = CreateFileOpenDialog(
            FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_PICKFOLDERS,
            title);
        if (!dialog || FAILED(dialog->Show(owner))) {
            return std::nullopt;
        }

        IShellItem* rawItem = nullptr;
        if (FAILED(dialog->GetResult(&rawItem)) || !rawItem) {
            return std::nullopt;
        }

        winrt::com_ptr<IShellItem> item;
        item.attach(rawItem);
        return ShellItemPath(item.get());
    }

    std::vector<std::wstring> PickImageFilePaths(HWND owner, const wchar_t* title) {
        auto dialog = CreateFileOpenDialog(
            FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_FILEMUSTEXIST | FOS_ALLOWMULTISELECT,
            title);
        if (!dialog) {
            return {};
        }

        COMDLG_FILTERSPEC filters[] = {
            { Tr(L"图片和视频文件", L"Images and videos"), mimage::image::formats::OpenDialogPattern().c_str() },
            { Tr(L"所有文件", L"All files"), L"*.*" }
        };
        dialog->SetFileTypes(static_cast<UINT>(std::size(filters)), filters);
        dialog->SetFileTypeIndex(1);

        if (FAILED(dialog->Show(owner))) {
            return {};
        }

        IShellItemArray* rawItems = nullptr;
        if (FAILED(dialog->GetResults(&rawItems)) || !rawItems) {
            return {};
        }
        winrt::com_ptr<IShellItemArray> items;
        items.attach(rawItems);

        DWORD count = 0;
        if (FAILED(items->GetCount(&count))) {
            return {};
        }

        std::vector<std::wstring> paths;
        paths.reserve(count);
        for (DWORD i = 0; i < count; ++i) {
            IShellItem* rawItem = nullptr;
            if (SUCCEEDED(items->GetItemAt(i, &rawItem)) && rawItem) {
                winrt::com_ptr<IShellItem> item;
                item.attach(rawItem);
                if (auto path = ShellItemPath(item.get())) {
                    paths.push_back(std::move(*path));
                }
            }
        }
        return paths;
    }

    winrt::hstring ImportStatusText(
        const mimage::core::ScanResult& result,
        int64_t targetAlbumId = -1) {
        return winrt::to_hstring(
            mimage::core::FormatImportStatusMessage(result, targetAlbumId));
    }
}

static winrt::MImageNew::implementation::MainWindow* s_mainWindowInstance = nullptr;

StackPanel RemovalNoticeHost() {
    return s_mainWindowInstance ? s_mainWindowInstance->RemovalNotices() : nullptr;
}

static void OnThemeChanged() {
    if (s_mainWindowInstance) {
        s_mainWindowInstance->ApplyTheme();
    }
}

void MainWindow::ApplyLanguage() {
    using winrt::Microsoft::UI::Xaml::Automation::AutomationProperties;
    RootGrid().Language(Tr(L"zh-CN", L"en-US"));
    const auto sidebarLabel = m_sidebarExpanded ? Tr(L"收起导航栏", L"Collapse sidebar") : Tr(L"展开导航栏", L"Expand sidebar");
    ToolTipService::SetToolTip(SidebarToggleButton(), winrt::box_value(sidebarLabel));
    AutomationProperties::SetName(SidebarToggleButton(), sidebarLabel);
    ToolTipService::SetToolTip(ImportFolderButton(), winrt::box_value(Tr(L"导入文件夹", L"Import folder")));
    ImportFolderLabel().Text(Tr(L"导入文件夹", L"Import folder"));
    ToolTipService::SetToolTip(ImportFileButton(), winrt::box_value(Tr(L"导入单个图片或视频", L"Import photos or videos")));
    ImportFilesLabel().Text(Tr(L"导入文件", L"Import files"));
    AutomationProperties::SetName(SearchModeBox(), Tr(L"搜索模式", L"Search mode"));
    ToolTipService::SetToolTip(SearchModeBox(), winrt::box_value(Tr(L"搜索模式：智能混合融合语义与文件名/标签；AI 语义纯搜画面与备注；精确筛选仅用本地关键词与语法", L"Smart combines AI with filenames and tags. AI searches images and notes. Exact uses local keywords and filters.")));
    SmartOption().Content(winrt::box_value(Tr(L"智能混合", L"Smart")));
    AiOption().Content(winrt::box_value(Tr(L"AI 语义", L"AI")));
    ExactOption().Content(winrt::box_value(Tr(L"精确筛选", L"Exact")));
    m_updatingSearchMode = true;
    mimage::ui::RefreshSelectionText(SearchModeBox());
    m_updatingSearchMode = false;
    SearchBox().PlaceholderText(Tr(L"搜索照片、日期或画面描述", L"Search photos, dates or scenes"));
    AutomationProperties::SetName(SearchBox(), Tr(L"搜索全部照片", L"Search all photos"));
    ToolTipService::SetToolTip(SearchBox(), winrt::box_value(Tr(L"输入画面描述或结合筛选语法：date:2026-1..2026-10 type:jpg,png location:深圳 tag:旅行", L"Describe a scene or add filters such as date:2026-1..2026-10 type:jpg,png location:Paris tag:travel")));
    AllPhotosNav().Content(winrt::box_value(Tr(L"所有照片", L"All Photos")));
    ToolTipService::SetToolTip(AllPhotosNav(), winrt::box_value(Tr(L"所有照片", L"All Photos")));
    MapNav().Content(winrt::box_value(Tr(L"地图", L"Map")));
    ToolTipService::SetToolTip(MapNav(), winrt::box_value(Tr(L"地图", L"Map")));
    SettingsNav().Content(winrt::box_value(Tr(L"设置", L"Settings")));
    ToolTipService::SetToolTip(SettingsNav(), winrt::box_value(Tr(L"设置", L"Settings")));
    NewAlbumNav().Content(winrt::box_value(Tr(L"新建相册", L"New Album")));
    ToolTipService::SetToolTip(NewAlbumNav(), winrt::box_value(Tr(L"新建相册", L"New Album")));
    ToolTipService::SetToolTip(TaskCenterButton(), winrt::box_value(Tr(L"查看后台任务", L"View background tasks")));
    BackgroundTasksLabel().Text(Tr(L"后台任务", L"Background Tasks"));
    ConcurrencyLabel().Text(Tr(L"同时运行", L"Concurrency"));
    TaskDetailsLabel().Text(Tr(L"任务明细", L"Task details"));
    PreviewsLabel().Text(Tr(L"图片预览", L"Previews"));
    VisibleThumbnailsLabel().Text(Tr(L"当前区域缩略图", L"Visible thumbnails"));
    NearbyPreviewsLabel().Text(Tr(L"附近照片预加载", L"Nearby previews"));
    BackgroundThumbnailsLabel().Text(Tr(L"后台生成缩略图", L"Background thumbnails"));
    RefreshLabel().Text(Tr(L"刷新", L"Refresh"));
}

MainWindow::MainWindow() {
    InitializeComponent();
    ApplyLanguage();
    mimage::ui::BindToolbarFeedback({SidebarToggleButton(), ImportFolderButton(), ImportFileButton(), TaskCenterButton()});

    SearchBox().GotFocus([weak = get_weak()](auto const&, auto const&) {
        if (auto self = weak.get()) {
            auto line = self->SearchFocusLine();
            line.Visibility(Visibility::Visible);
            mimage::ui::FadeIn(line, 120);
        }
    });
    SearchBox().LostFocus([weak = get_weak()](auto const&, auto const&) {
        if (auto self = weak.get()) self->SearchFocusLine().Visibility(Visibility::Collapsed);
    });
    s_mainWindowInstance = this;
    mimage::core::AppSettings::SetLanguageApplyFunc([] {
        if (auto window = s_mainWindowInstance) {
            window->ApplyLanguage();
            window->RefreshAlbums();
            window->UpdateSchedulerStatsUI();
        }
    });
    mimage::core::AppSettings::SetThemeApplyFunc(OnThemeChanged);

    Title(L"MImage");
    if (winrt::Microsoft::UI::Windowing::AppWindowTitleBar::IsCustomizationSupported()) {
        ExtendsContentIntoTitleBar(true);
        if (auto dragRegion = TitleBarDragRegion()) {
            SetTitleBar(dragRegion);
        }
    }
    ApplyTitleBarStyle();
    SetWindowIcons(WindowHandle(*this));

    ApplyTheme();
    ContentFrame().Navigated([this](IInspectable const&, NavigationEventArgs const&) {
        ApplyTheme();
    });

    // Navigate to All Photos by default
    ContentFrame().Navigate(PageType(L"MImageNew.ImageGridPage"));

    // 初始化搜索防抖定时器 (300毫秒)
    // 避免用户连续输入时频繁触发搜索，提高性能
    m_searchTimer = DispatcherTimer();
    m_searchTimer.Interval(std::chrono::milliseconds(300));
    m_searchTimer.Tick([this](auto const&, auto const&) {
        m_searchTimer.Stop();

        ExecutePhotoSearch(m_pendingSearchQuery);
        RefreshSearchSuggestions();
    });

    if (auto searchBox = SearchBox()) {
        searchBox.SuggestionChosen([this](AutoSuggestBox const& sender,
            AutoSuggestBoxSuggestionChosenEventArgs const& args) {
            const auto label = winrt::unbox_value<hstring>(args.SelectedItem());
            for (const auto& suggestion : m_searchSuggestions) {
                if (winrt::to_hstring(suggestion.label) == label) {
                    m_searchTimer.Stop();
                    if (m_suggestionRequest) m_suggestionRequest->Cancel();
                    m_pendingSearchQuery = suggestion.query;
                    sender.Text(winrt::to_hstring(suggestion.query));
                    break;
                }
            }
        });
    }
    m_schedulerMonitorTimer = DispatcherTimer();
    m_schedulerMonitorTimer.Interval(std::chrono::milliseconds(1000));
    m_schedulerMonitorTimer.Tick([this](auto const&, auto const&) {
        UpdateSchedulerStatsUI();
    });
    m_schedulerMonitorTimer.Start();
    UpdateSchedulerStatsUI();

    Closed([this](auto const&, auto const&) {
        ClearRemovalNotices();
        if (m_libraryChangedToken != 0) {
            mimage::core::PhotoManager::Instance().RemoveLibraryChangedCallback(m_libraryChangedToken);
            m_libraryChangedToken = 0;
        }
        if (m_schedulerMonitorTimer) m_schedulerMonitorTimer.Stop();
        m_searchTimer.Stop();
        CancelSearchSuggestions();
    });

    {
        auto dispatcher = DispatcherQueue();
        if (!dispatcher) {
            dispatcher = winrt::Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread();
        }
        if (dispatcher) {
            m_libraryChangedToken = mimage::core::PhotoManager::Instance().AddLibraryChangedCallback(
                [weakThis = get_weak(), dispatcher]() {
                    dispatcher.TryEnqueue([weakThis]() {
                        if (auto self = weakThis.get()) {
                            self->RefreshAlbums();
                        }
                    });
                });
        }
    }

    SyncSearchModeSelection();
    RefreshAlbums();
}

MainWindow::~MainWindow() {
    if (m_libraryChangedToken != 0) {
        mimage::core::PhotoManager::Instance().RemoveLibraryChangedCallback(m_libraryChangedToken);
        m_libraryChangedToken = 0;
    }
    if (m_schedulerMonitorTimer) m_schedulerMonitorTimer.Stop();
    if (m_searchTimer) m_searchTimer.Stop();
    if (m_suggestionRequest) m_suggestionRequest->Cancel();
    s_mainWindowInstance = nullptr;
    mimage::core::AppSettings::SetThemeApplyFunc(nullptr);
}

void MainWindow::ApplyTheme() {
    auto mode = mimage::core::AppSettings::GetThemeMode();
    auto theme = mimage::core::AppSettings::ToElementTheme(mode);
    RootGrid().RequestedTheme(theme);
    ApplyTitleBarStyle();

    if (auto content = Content().try_as<FrameworkElement>()) {
        content.RequestedTheme(theme);
    }

    if (auto page = ContentFrame().Content().try_as<FrameworkElement>()) {
        page.RequestedTheme(theme);
    }

    UpdateSchedulerStatsUI();
}

// 刷新侧边栏相册列表
void MainWindow::RefreshAlbums() {
    auto& pm = mimage::core::PhotoManager::Instance();
    auto albums = pm.GetAlbums();

    std::string selectedTag;
    if (auto selectedItem = SideNav().SelectedItem().try_as<NavigationViewItem>();
        selectedItem && selectedItem.Tag()) {
        selectedTag = winrt::to_string(winrt::unbox_value<winrt::hstring>(selectedItem.Tag()));
    } else if (auto page = ContentFrame().Content().try_as<ImageGridPage>();
               page && page->CurrentAlbumId() > 0) {
        selectedTag = "album_" + std::to_string(page->CurrentAlbumId());
    }

    struct RestoringNavSelectionGuard {
        bool& flag;
        bool previous;
        explicit RestoringNavSelectionGuard(bool& target) noexcept
            : flag(target), previous(target) {
            flag = true;
        }
        ~RestoringNavSelectionGuard() {
            flag = previous;
        }
    } selectionGuard{ m_restoringNavSelection };

    // Clear existing album items (keep the static import/all/map/new-album items).
    auto menuItems = SideNav().MenuItems();
    while (menuItems.Size() > StaticMenuItemCount) {
        menuItems.RemoveAtEnd();
    }

    auto resources = Application::Current().Resources();
    auto iconFont = resources.TryLookup(winrt::box_value(L"SymbolThemeFontFamily"))
                        .try_as<FontFamily>();

    // Add album entries
    for (auto& album : albums) {
        auto item = NavigationViewItem();
        FontIcon albumIcon;
        albumIcon.Glyph(L"\xE7C5");
        albumIcon.FontSize(16);
        item.Icon(albumIcon);
        winrt::Microsoft::UI::Xaml::Automation::AutomationProperties::SetName(item, winrt::to_hstring(album.name));
        ToolTipService::SetToolTip(item, winrt::box_value(winrt::to_hstring(album.name)));
        item.Tag(winrt::box_value(winrt::to_hstring("album_" + std::to_string(album.id))));

        // Build custom content: text + hover/focus "..." button
        auto contentGrid = Grid();
        ColumnDefinition col1;
        col1.Width(GridLength(1.0, GridUnitType::Star));
        ColumnDefinition col2;
        col2.Width(GridLengthHelper::Auto());
        contentGrid.ColumnDefinitions().Append(col1);
        contentGrid.ColumnDefinitions().Append(col2);

        auto textBlock = TextBlock();
        textBlock.Text(winrt::to_hstring(album.name));
        textBlock.VerticalAlignment(VerticalAlignment::Center);
        textBlock.TextTrimming(TextTrimming::CharacterEllipsis);
        Grid::SetColumn(textBlock, 0);
        contentGrid.Children().Append(textBlock);

        auto moreBtn = Button();
        moreBtn.Content(winrt::box_value(L"\xE712"));
        if (iconFont) {
            moreBtn.FontFamily(iconFont);
        }
        moreBtn.FontSize(12);
        moreBtn.Width(28);
        moreBtn.Height(28);
        moreBtn.Padding(ThicknessHelper::FromUniformLength(0));
        moreBtn.CornerRadius(winrt::Microsoft::UI::Xaml::CornerRadius{ 4, 4, 4, 4 });
        moreBtn.Background(SolidColorBrush(winrt::Windows::UI::Color{ 0, 0, 0, 0 }));
        moreBtn.BorderThickness(ThicknessHelper::FromUniformLength(0));
        moreBtn.Visibility(Visibility::Collapsed);
        winrt::Microsoft::UI::Xaml::Automation::AutomationProperties::SetName(moreBtn, Tr(L"相册操作", L"Album actions"));
        Grid::SetColumn(moreBtn, 1);
        contentGrid.Children().Append(moreBtn);

        item.Content(contentGrid);

        // Build the context flyout
        auto flyout = MenuFlyout();
        auto flyoutOpen = std::make_shared<bool>(false);
        flyout.Opened([flyoutOpen, moreBtn](IInspectable const&, IInspectable const&) {
            *flyoutOpen = true;
            moreBtn.Visibility(Visibility::Visible);
        });
        flyout.Closed([flyoutOpen, item, moreBtn](IInspectable const&, IInspectable const&) {
            *flyoutOpen = false;
            auto xamlRoot = item.XamlRoot();
            auto focused = xamlRoot ? winrt::Microsoft::UI::Xaml::Input::FocusManager::GetFocusedElement(xamlRoot) : nullptr;
            if (focused != item && focused != moreBtn) {
                moreBtn.Visibility(Visibility::Collapsed);
            }
        });

        auto renameItem = MenuFlyoutItem();
        renameItem.Text(Tr(L"重命名", L"Rename"));
        FontIcon renameIcon;
        renameIcon.Glyph(L"\xE8AC");
        renameItem.Icon(renameIcon);

        auto albumId = album.id;
        auto albumName = album.name;
        renameItem.Click([this, albumId, albumName](IInspectable const&, RoutedEventArgs const&) {
            ShowAlbumRenameDialog(albumId, albumName);
            });
        flyout.Items().Append(renameItem);

        auto deleteItem = MenuFlyoutItem();
        deleteItem.Text(Tr(L"删除", L"Delete"));
        FontIcon deleteIcon;
        deleteIcon.Glyph(L"\xE74D");
        deleteItem.Icon(deleteIcon);
        deleteItem.Click([this, albumId, albumName](IInspectable const&, RoutedEventArgs const&) {
            ShowAlbumDeleteDialog(albumId, albumName);
            });
        flyout.Items().Append(deleteItem);

        // Attach flyout to item — right-click will show it automatically
        item.ContextFlyout(flyout);

        // "..." button click shows the same flyout
        moreBtn.Click([item](IInspectable const&, RoutedEventArgs const&) {
            auto cf = item.ContextFlyout().try_as<MenuFlyout>();
            if (cf) {
                cf.ShowAt(item);
            }
            });

        // Hover and keyboard focus reveal "..." button without collapsing when moving between item and child button
        auto collapseIfUnfocused = [flyoutOpen, item, moreBtn]() {
            if (*flyoutOpen) return;
            auto xamlRoot = item.XamlRoot();
            auto focused = xamlRoot ? winrt::Microsoft::UI::Xaml::Input::FocusManager::GetFocusedElement(xamlRoot) : nullptr;
            if (focused != item && focused != moreBtn) {
                moreBtn.Visibility(Visibility::Collapsed);
            }
        };
        item.PointerEntered([moreBtn](IInspectable const&, PointerRoutedEventArgs const&) {
            moreBtn.Visibility(Visibility::Visible);
        });
        item.PointerExited([flyoutOpen, item, moreBtn](IInspectable const&, PointerRoutedEventArgs const&) {
            if (*flyoutOpen) return;
            auto xamlRoot = item.XamlRoot();
            auto focused = xamlRoot ? winrt::Microsoft::UI::Xaml::Input::FocusManager::GetFocusedElement(xamlRoot) : nullptr;
            if (focused != item && focused != moreBtn) {
                moreBtn.Visibility(Visibility::Collapsed);
            }
        });
        item.GotFocus([moreBtn](IInspectable const&, RoutedEventArgs const&) {
            moreBtn.Visibility(Visibility::Visible);
        });
        item.LostFocus([collapseIfUnfocused](IInspectable const&, RoutedEventArgs const&) {
            collapseIfUnfocused();
        });
        moreBtn.GotFocus([moreBtn](IInspectable const&, RoutedEventArgs const&) {
            moreBtn.Visibility(Visibility::Visible);
        });
        moreBtn.LostFocus([collapseIfUnfocused](IInspectable const&, RoutedEventArgs const&) {
            collapseIfUnfocused();
        });

        menuItems.Append(item);
        if (!selectedTag.empty()) {
            auto tag = winrt::to_string(winrt::unbox_value<winrt::hstring>(item.Tag()));
            if (tag == selectedTag) {
                SideNav().SelectedItem(item);
            }
        }
    }

    // Update status
    auto imageCount = pm.GetImageCount();
    auto albumCount = albums.size();
    StatusText().Text(winrt::to_hstring(
        std::to_string(imageCount) + Tr(" 张照片 | ", imageCount == 1 ? " photo | " : " photos | ") +
        std::to_string(albumCount) + Tr(" 个相册", albumCount == 1 ? " album" : " albums")));
}

int64_t MainWindow::CurrentActiveAlbumId() {
    if (auto selectedItem = SideNav().SelectedItem().try_as<NavigationViewItem>()) {
        const int64_t navAlbumId = AlbumIdFromNavItemTag(selectedItem);
        if (navAlbumId > 0) {
            return navAlbumId;
        }
        if (selectedItem.Tag()) {
            return -1;
        }
    }
    if (auto page = ContentFrame().Content().try_as<ImageGridPage>()) {
        if (page->CurrentAlbumId() > 0) {
            return page->CurrentAlbumId();
        }
    }
    return -1;
}

void MainWindow::RefreshCurrentImageGrid(int64_t preferredAlbumId) {
    int64_t selectedNavAlbumId = -1;
    bool hasExplicitNonAlbumSelection = false;
    if (auto selectedItem = SideNav().SelectedItem().try_as<NavigationViewItem>();
        selectedItem && selectedItem.Tag()) {
        selectedNavAlbumId = AlbumIdFromNavItemTag(selectedItem);
        if (selectedNavAlbumId <= 0) {
            hasExplicitNonAlbumSelection = true;
        }
    }

    auto& pm = mimage::core::PhotoManager::Instance();
    const int64_t effectiveStartAlbumId = hasExplicitNonAlbumSelection ? -1 : preferredAlbumId;
    const int64_t candidateAlbumId = selectedNavAlbumId > 0 ? selectedNavAlbumId : effectiveStartAlbumId;
    const bool candidateExists = candidateAlbumId > 0 &&
        pm.GetAlbumRepo() &&
        pm.GetAlbumRepo()->GetById(candidateAlbumId).has_value();
    const int64_t resolvedAlbumId = mimage::core::ResolvePostImportAlbumId(
        effectiveStartAlbumId,
        selectedNavAlbumId,
        candidateExists);

    auto menuItems = SideNav().MenuItems();
    if (resolvedAlbumId > 0) {
        const std::string targetTag = "album_" + std::to_string(resolvedAlbumId);
        for (uint32_t i = 0; i < menuItems.Size(); ++i) {
            if (auto navItem = menuItems.GetAt(i).try_as<NavigationViewItem>();
                navItem && navItem.Tag()) {
                auto tagStr = winrt::to_string(winrt::unbox_value<winrt::hstring>(navItem.Tag()));
                if (tagStr == targetTag) {
                    if (SideNav().SelectedItem() != navItem) {
                        m_restoringNavSelection = true;
                        SideNav().SelectedItem(navItem);
                        m_restoringNavSelection = false;
                    }
                    break;
                }
            }
        }
        SetSearchUiVisibility(Visibility::Visible);
        if (auto page = ContentFrame().Content().try_as<ImageGridPage>()) {
            page->LoadImagesForAlbum(resolvedAlbumId);
        } else {
            NavigateToImageGrid(targetTag, resolvedAlbumId);
        }
        return;
    }

    if (menuItems.Size() > 0) {
        m_restoringNavSelection = true;
        SideNav().SelectedItem(menuItems.GetAt(0));
        m_restoringNavSelection = false;
    }
    SetSearchUiVisibility(Visibility::Visible);
    if (auto page = ContentFrame().Content().try_as<ImageGridPage>()) {
        page->LoadImages();
    } else {
        ContentFrame().Navigate(PageType(L"MImageNew.ImageGridPage"));
    }
}

void MainWindow::NavigateToImageGrid(const std::string&, int64_t albumId) {
    if (albumId > 0) {
        ContentFrame().Navigate(PageType(L"MImageNew.ImageGridPage"),
            winrt::box_value(winrt::to_hstring("album_" + std::to_string(albumId))));
    } else {
        ContentFrame().Navigate(PageType(L"MImageNew.ImageGridPage"));
    }
}

// 动态应用自定义标题栏样式（跟随系统暗黑/明亮主题）
void MainWindow::ApplyTitleBarStyle() {
    try {
        if (!winrt::Microsoft::UI::Windowing::AppWindowTitleBar::IsCustomizationSupported()) {
            return;
        }
        auto appWindow = AppWindow();
        if (!appWindow) {
            return;
        }
        auto titleBar = appWindow.TitleBar();
        if (!titleBar) {
            return;
        }

        bool dark = false;
        auto mode = mimage::core::AppSettings::GetThemeMode();
        if (mode == mimage::core::AppThemeMode::Dark) {
            dark = true;
        } else if (mode == mimage::core::AppThemeMode::System) {
            auto bg = winrt::Windows::UI::ViewManagement::UISettings()
                .GetColorValue(winrt::Windows::UI::ViewManagement::UIColorType::Background);
            dark = (static_cast<int>(bg.R) + static_cast<int>(bg.G) + static_cast<int>(bg.B)) < 384;
        }

        auto bg = dark
            ? winrt::Windows::UI::Color{ 255, 31, 32, 35 }
            : winrt::Windows::UI::Color{ 255, 255, 255, 255 };
        auto inactiveBg = dark
            ? winrt::Windows::UI::Color{ 255, 31, 32, 35 }
            : winrt::Windows::UI::Color{ 255, 250, 250, 250 };
        auto fg = dark
            ? winrt::Windows::UI::Color{ 255, 245, 245, 245 }
            : winrt::Windows::UI::Color{ 255, 29, 33, 41 };
        auto inactiveFg = dark
            ? winrt::Windows::UI::Color{ 255, 150, 150, 150 }
            : winrt::Windows::UI::Color{ 255, 134, 144, 156 };
        auto hoverBg = dark
            ? winrt::Windows::UI::Color{ 255, 46, 48, 54 }
            : winrt::Windows::UI::Color{ 255, 240, 242, 245 };
        auto pressedBg = dark
            ? winrt::Windows::UI::Color{ 255, 58, 61, 69 }
            : winrt::Windows::UI::Color{ 255, 229, 230, 235 };

        titleBar.BackgroundColor(bg);
        titleBar.InactiveBackgroundColor(inactiveBg);
        titleBar.ButtonBackgroundColor(bg);
        titleBar.ButtonInactiveBackgroundColor(inactiveBg);
        titleBar.ButtonForegroundColor(fg);
        titleBar.ButtonInactiveForegroundColor(inactiveFg);
        titleBar.ButtonHoverBackgroundColor(hoverBg);
        titleBar.ButtonHoverForegroundColor(fg);
        titleBar.ButtonPressedBackgroundColor(pressedBg);
        titleBar.ButtonPressedForegroundColor(fg);
    }
    catch (...) {
    }
}

// 在完整导航与紧凑图标栏之间切换。
void MainWindow::OnSidebarToggleClick(IInspectable const&, RoutedEventArgs const&) {
    m_sidebarExpanded = !m_sidebarExpanded;
    auto nav = SideNav();
    auto panel = SidebarPanel();
    auto label = winrt::hstring(m_sidebarExpanded ? Tr(L"收起导航栏", L"Collapse sidebar") : Tr(L"展开导航栏", L"Expand sidebar"));
    ToolTipService::SetToolTip(SidebarToggleButton(), winrt::box_value(label));
    winrt::Microsoft::UI::Xaml::Automation::AutomationProperties::SetName(SidebarToggleButton(), label);

    nav.Width(nav.OpenPaneLength());
    panel.Width(nav.OpenPaneLength());
    if (m_sidebarExpanded) {
        nav.PaneDisplayMode(NavigationViewPaneDisplayMode::Left);
        nav.IsPaneOpen(true);
    }
    const bool targetExpanded = m_sidebarExpanded;
    m_sidebarMotion.Play(panel, nav, m_sidebarExpanded, static_cast<float>(nav.CompactPaneLength()),
        [weak = get_weak(), targetExpanded] {
            if (auto self = weak.get(); self && self->m_sidebarExpanded == targetExpanded) {
                auto side = self->SideNav();
                self->SidebarColumn().Width(GridLengthHelper::FromPixels(
                    targetExpanded ? side.OpenPaneLength() : side.CompactPaneLength()));
                if (!targetExpanded) {
                    side.Width(side.OpenPaneLength());
                    side.PaneDisplayMode(NavigationViewPaneDisplayMode::LeftCompact);
                    side.IsPaneOpen(false);
                    self->SidebarPanel().Width(side.CompactPaneLength());
                }
            }
        });
}

void MainWindow::OnNavSelectionChanged(
    NavigationView const&,
    NavigationViewSelectionChangedEventArgs const& args) {
    if (m_restoringNavSelection) return;

    auto selectedItem = args.SelectedItem().try_as<NavigationViewItem>();
    if (!selectedItem) return;

    // A pending search must not replace a newly selected album or page.
    if (m_searchTimer) m_searchTimer.Stop();
    CancelSearchSuggestions();
    m_pendingSearchQuery.clear();
    if (SearchBox()) SearchBox().Text(L"");

    auto tag = winrt::unbox_value<winrt::hstring>(selectedItem.Tag());
    auto tagStr = winrt::to_string(tag);

    if (tagStr == "all") {
        SetSearchUiVisibility(Visibility::Visible);
        ApplyTheme();
        ContentFrame().Navigate(PageType(L"MImageNew.ImageGridPage"));
    } else if (tagStr == "map") {
        SetSearchUiVisibility(Visibility::Collapsed);
        ApplyTheme();
        ContentFrame().Navigate(PageType(L"MImageNew.MapPage"));
    } else if (tagStr == "settings") {
        SetSearchUiVisibility(Visibility::Collapsed);
        ApplyTheme();
        ContentFrame().Navigate(PageType(L"MImageNew.SettingsPage"), nullptr, Media::Animation::SuppressNavigationTransitionInfo{});
    } else if (tagStr.starts_with("album_")) {
        SetSearchUiVisibility(Visibility::Visible);
        ApplyTheme();
        ContentFrame().Navigate(PageType(L"MImageNew.ImageGridPage"),
            winrt::box_value(winrt::to_hstring(tagStr)));
    }
}

void MainWindow::OnNavItemInvoked(
    NavigationView const&,
    NavigationViewItemInvokedEventArgs const& args) {

    auto invokedItem = args.InvokedItemContainer().try_as<NavigationViewItem>();
    if (!invokedItem || !invokedItem.Tag()) return;

    auto tag = winrt::unbox_value<winrt::hstring>(invokedItem.Tag());
    auto tagStr = winrt::to_string(tag);

    if (tagStr == "importFolder") {
        ImportFolderAsync();
    } else if (tagStr == "importImageFile") {
        ImportImageFileAsync();
    } else if (tagStr == "newAlbum") {
        auto& pm = mimage::core::PhotoManager::Instance();
        pm.CreateAlbum(Tr("新建相册", "New Album"));
        RefreshAlbums();
    } else if (tagStr.starts_with("album_")) {
        const int64_t invokedAlbumId = AlbumIdFromNavItemTag(invokedItem);
        if (invokedAlbumId > 0) {
            if (auto page = ContentFrame().Content().try_as<ImageGridPage>()) {
                if (page->CurrentAlbumId() != invokedAlbumId) {
                    if (m_searchTimer) m_searchTimer.Stop();
                    CancelSearchSuggestions();
                    m_pendingSearchQuery.clear();
                    if (SearchBox()) SearchBox().Text(L"");
                    SetSearchUiVisibility(Visibility::Visible);
                    page->LoadImagesForAlbum(invokedAlbumId);
                }
            }
        }
    } else if (tagStr == "all") {
        if (auto page = ContentFrame().Content().try_as<ImageGridPage>()) {
            if (!page->IsAllPhotosView()) {
                if (m_searchTimer) m_searchTimer.Stop();
                CancelSearchSuggestions();
                m_pendingSearchQuery.clear();
                if (SearchBox()) SearchBox().Text(L"");
                SetSearchUiVisibility(Visibility::Visible);
                page->LoadImages();
            }
        }
    }
}

void MainWindow::OnImportFolderClick(IInspectable const&, RoutedEventArgs const&) {
    ImportFolderAsync();
}

void MainWindow::OnImportImageFileClick(IInspectable const&, RoutedEventArgs const&) {
    ImportImageFileAsync();
}

winrt::fire_and_forget MainWindow::ImportFolderAsync() {
    // 获取当前对象的强引用，防止异步期间被销毁
    auto lifetime = get_strong();
    const int64_t targetAlbumId = CurrentActiveAlbumId();

    // 打开系统文件夹选择框
    auto folderPath = PickFolderPath(WindowHandle(*this), Tr(L"选择导入文件夹", L"Choose a folder to import"));
    if (!folderPath.has_value()) {
        co_return;
    }

    StatusText().Text(targetAlbumId > 0 ? Tr(L"正在导入文件夹到当前相册…", L"Importing folder into this album…") : Tr(L"正在导入文件夹…", L"Importing folder…"));

    // 获取UI调度器并切换到后台线程执行耗时扫描
    auto dispatcher = DispatcherQueue();
    auto weakThis = get_weak();
    co_await winrt::resume_background();

    // 在后台扫描文件夹（若处于相册内，同步关联到当前相册）
    auto& pm = mimage::core::PhotoManager::Instance();
    auto result = pm.ScanFolderDetailed(*folderPath, targetAlbumId);
    if (result.imported > 0 || result.addedToAlbum > 0) {
        pm.GenerateMissingThumbnails();
    }

    // 扫描完成后切回UI线程更新界面，保持当前相册上下文不跳回主页面
    dispatcher.TryEnqueue(winrt::Microsoft::UI::Dispatching::DispatcherQueueHandler([weakThis, result, targetAlbumId]() {
        if (auto self = weakThis.get()) {
            self->RefreshAlbums();
            self->RefreshCurrentImageGrid(targetAlbumId);
            self->StatusText().Text(ImportStatusText(result, targetAlbumId));
        }
    }));
}

winrt::fire_and_forget MainWindow::ImportImageFileAsync() {
    auto lifetime = get_strong();
    const int64_t targetAlbumId = CurrentActiveAlbumId();

    auto filePaths = PickImageFilePaths(WindowHandle(*this), Tr(L"选择导入图片", L"Select photos or videos"));
    if (filePaths.empty()) {
        co_return;
    }

    StatusText().Text(targetAlbumId > 0 ? Tr(L"正在导入图片到当前相册…", L"Importing files into this album…") : Tr(L"正在导入图片…", L"Importing files…"));

    auto dispatcher = DispatcherQueue();
    auto weakThis = get_weak();
    co_await winrt::resume_background();

    auto& pm = mimage::core::PhotoManager::Instance();
    mimage::core::ScanResult totalResult;
    for (auto const& filePath : filePaths) {
        auto single = pm.ImportImageFile(filePath, targetAlbumId);
        totalResult.found += single.found;
        totalResult.imported += single.imported;
        totalResult.skipped += single.skipped;
        totalResult.addedToAlbum += single.addedToAlbum;
        if (totalResult.detail.empty() && !single.detail.empty()) {
            totalResult.detail = single.detail;
        }
    }
    if (filePaths.size() > 1 && totalResult.found > 0 && totalResult.imported == 0) {
        totalResult.detail.clear();
    }
    if (totalResult.imported > 0 || totalResult.addedToAlbum > 0) {
        pm.GenerateMissingThumbnails();
    }

    dispatcher.TryEnqueue(winrt::Microsoft::UI::Dispatching::DispatcherQueueHandler([weakThis, totalResult, targetAlbumId]() {
        if (auto self = weakThis.get()) {
            self->RefreshAlbums();
            self->RefreshCurrentImageGrid(targetAlbumId);
            self->StatusText().Text(ImportStatusText(totalResult, targetAlbumId));
        }
    }));
}

void MainWindow::SyncSearchModeSelection() {
    auto modeBox = SearchModeBox();
    if (!modeBox) return;
    m_updatingSearchMode = true;
    const auto mode = mimage::core::AiPreferences::GetSearchMode();
    modeBox.SelectedIndex(mode == L"clip" ? 1 : (mode == L"exact" ? 2 : 0));
    m_updatingSearchMode = false;
}

void MainWindow::SetSearchUiVisibility(Visibility visibility) {
    if (auto container = SearchContainer()) container.Visibility(visibility);
    if (auto modeBox = SearchModeBox()) modeBox.Visibility(visibility);
    if (auto box = SearchBox()) box.Visibility(visibility);
}

void MainWindow::OnSearchModeChanged(
    IInspectable const&,
    SelectionChangedEventArgs const&) {
    if (m_updatingSearchMode) return;
    auto modeBox = SearchModeBox();
    if (!modeBox) return;
    auto selected = modeBox.SelectedItem().try_as<ComboBoxItem>();
    if (!selected || !selected.Tag()) return;
    const auto tag = winrt::unbox_value<winrt::hstring>(selected.Tag());
    mimage::core::AiPreferences::SetSearchMode(tag);
    if (auto box = SearchBox()) {
        m_pendingSearchQuery = winrt::to_string(box.Text());
    }
    if (!m_pendingSearchQuery.empty()) {
        m_searchTimer.Stop();
        CancelSearchSuggestions();
        ExecutePhotoSearch(m_pendingSearchQuery);
    }
}

void MainWindow::OnSearchQuerySubmitted(
    AutoSuggestBox const& sender,
    AutoSuggestBoxQuerySubmittedEventArgs const&) {

    if (!sender) {
        return;
    }

    m_searchTimer.Stop();
    m_pendingSearchQuery = winrt::to_string(sender.Text());
    CancelSearchSuggestions();
    ExecutePhotoSearch(m_pendingSearchQuery);
}

void MainWindow::ExecutePhotoSearch(const std::string& query) {
    auto box = SearchBox();
    if (!box || box.Visibility() != Visibility::Visible) return;
    if (auto page = ContentFrame().Content().try_as<ImageGridPage>()) {
        page->SetSearchQuery(query);
    }
}

void MainWindow::CancelSearchSuggestions() {
    if (m_suggestionRequest) m_suggestionRequest->Cancel();
    m_suggestionRequest.reset();
    m_searchSuggestions.clear();
    if (auto box = SearchBox()) {
        box.ItemsSource(nullptr);
        box.IsSuggestionListOpen(false);
    }
}

bool MainWindow::HasSearchFocus() {
    auto box = SearchBox();
    if (!box || !box.XamlRoot()) return false;
    auto focused = FocusManager::GetFocusedElement(box.XamlRoot()).try_as<DependencyObject>();
    while (focused) {
        if (focused == box) return true;
        focused = VisualTreeHelper::GetParent(focused);
    }
    return false;
}

void MainWindow::RefreshSearchSuggestions() {
    CancelSearchSuggestions();
    auto box = SearchBox();
    if (!box || m_pendingSearchQuery.empty() || box.Visibility() != Visibility::Visible ||
        !HasSearchFocus()) return;
    auto request = std::make_shared<mimage::core::TimelineRequestContext>();
    m_suggestionRequest = request;
    const auto query = m_pendingSearchQuery;
    auto dispatcher = DispatcherQueue();
    auto weakThis = get_weak();
    m_suggestionWorker.Submit(request, [request, query, dispatcher, weakThis] {
        mimage::data::TimelineReadSession session(
            mimage::data::Database::Instance().OpenReadConnection(), request);
        auto suggestions = mimage::data::search::Suggestions(
            session.Handle(),
            query,
            mimage::data::ImageRepository::ResolveOverseasLocationAliases);
        session.Check();
        dispatcher.TryEnqueue([request, query, weakThis, suggestions = std::move(suggestions)]() mutable {
            auto self = weakThis.get();
            if (!self || request->IsCancelled() || self->m_suggestionRequest != request ||
                self->m_pendingSearchQuery != query ||
                !self->HasSearchFocus()) return;
            self->m_searchSuggestions = std::move(suggestions);
            auto items = winrt::single_threaded_observable_vector<hstring>();
            for (const auto& suggestion : self->m_searchSuggestions)
                items.Append(winrt::to_hstring(suggestion.label));
            if (auto box = self->SearchBox()) {
                box.ItemsSource(items);
                box.IsSuggestionListOpen(!self->m_searchSuggestions.empty());
            }
        });
    }, [] {
        mimage::core::DiagnosticLog::Write("SEARCH", "Unable to load search suggestions");
    });
}

void MainWindow::OnSearchTextChanged(
    AutoSuggestBox const& sender,
    AutoSuggestBoxTextChangedEventArgs const& args) {

    if (!sender || !args) {
        return;
    }

    if (args.Reason() == AutoSuggestionBoxTextChangeReason::UserInput) {
        CancelSearchSuggestions();
        auto query = sender.Text();
        m_pendingSearchQuery = winrt::to_string(std::wstring(query));

        // Debounce: restart the timer
        m_searchTimer.Stop();
        const auto mode = mimage::core::AiPreferences::GetSearchModeUtf8();
        const auto split = mimage::data::search::SplitQueryTerms(m_pendingSearchQuery);
        const bool usesAi = (mode == "smart" || mode == "clip") && !split.freeText.empty();
        if (usesAi) {
            m_searchTimer.Interval(std::chrono::milliseconds(600));
        } else {
            const int totalImages = mimage::core::PhotoManager::Instance().GetImageCount();
            m_searchTimer.Interval(std::chrono::milliseconds(totalImages < 200 ? 60 : (totalImages < 10000 ? 150 : 300)));
        }
        m_searchTimer.Start();
    }
}

void MainWindow::OnNavRightTapped(
    IInspectable const&,
    winrt::Microsoft::UI::Xaml::Input::RightTappedRoutedEventArgs const& args) {
    // ContextFlyout on each item handles right-click; this is a fallback.
    // If the right-click was on a NavigationViewItem without a flyout, do nothing.
    args.Handled(false);
}

int64_t MainWindow::AlbumIdFromNavItemTag(NavigationViewItem const& item) {
    if (!item.Tag()) return -1;
    auto tag = winrt::unbox_value<winrt::hstring>(item.Tag());
    auto tagStr = winrt::to_string(tag);
    if (!tagStr.starts_with("album_")) return -1;
    try {
        return std::stoll(tagStr.substr(6));
    } catch (...) {
        return -1;
    }
}

void MainWindow::ShowAlbumRenameDialog(int64_t albumId, const std::string& currentName) {
    auto inputBox = TextBox();
    inputBox.Text(winrt::to_hstring(currentName));
    inputBox.SelectAll();

    auto dialog = ContentDialog();
    dialog.Title(winrt::box_value(Tr(L"重命名相册", L"Rename album")));
    dialog.PrimaryButtonText(Tr(L"确定", L"OK"));
    dialog.CloseButtonText(Tr(L"取消", L"Cancel"));
    dialog.DefaultButton(ContentDialogButton::Primary);
    dialog.Content(inputBox);
    dialog.XamlRoot(SideNav().XamlRoot());

    dialog.PrimaryButtonClick([this, albumId, inputBox](ContentDialog const&, ContentDialogButtonClickEventArgs const&) {
        auto newName = winrt::to_string(std::wstring(inputBox.Text()));
        if (!newName.empty()) {
            auto& pm = mimage::core::PhotoManager::Instance();
            pm.RenameAlbum(albumId, newName);
            RefreshAlbums();
        }
    });

    try {
        dialog.ShowAsync();
    } catch (winrt::hresult_error const& ex) {
        StatusText().Text(Tr(L"无法打开重命名弹窗：", L"Could not open the rename dialog: ") + ex.message());
    }
}

void MainWindow::ShowAlbumDeleteDialog(int64_t albumId, const std::string& albumName) {
    auto dialog = ContentDialog();
    dialog.Title(winrt::box_value(Tr(L"删除相册", L"Delete album")));

    auto wname = winrt::to_hstring(albumName);
    auto msg = Tr(L"确定删除相册“", L"Delete “") + wname + Tr(L"”吗？\n\n相册内的照片仍会保留在图库中。", L"”?\n\nThe photos will remain in your library.");
    dialog.Content(winrt::box_value(msg));
    dialog.PrimaryButtonText(Tr(L"删除", L"Delete"));
    dialog.CloseButtonText(Tr(L"取消", L"Cancel"));
    dialog.DefaultButton(ContentDialogButton::Close);
    dialog.XamlRoot(SideNav().XamlRoot());

    dialog.PrimaryButtonClick([this, albumId](ContentDialog const&, ContentDialogButtonClickEventArgs const&) {
        auto& pm = mimage::core::PhotoManager::Instance();
        bool deletingSelectedAlbum = false;
        if (auto selectedItem = SideNav().SelectedItem().try_as<NavigationViewItem>()) {
            deletingSelectedAlbum = AlbumIdFromNavItemTag(selectedItem) == albumId;
        }

        if (deletingSelectedAlbum) {
            SideNav().SelectedItem(nullptr);
            ContentFrame().Navigate(PageType(L"MImageNew.ImageGridPage"));
        }

        if (pm.DeleteAlbum(albumId)) {
            RefreshAlbums();
            RefreshCurrentImageGrid();
        } else {
            StatusText().Text(Tr(L"删除相册失败", L"Could not delete the album"));
        }
    });

    try {
        dialog.ShowAsync();
    } catch (winrt::hresult_error const& ex) {
        StatusText().Text(Tr(L"无法打开删除确认弹窗：", L"Could not open the confirmation dialog: ") + ex.message());
    }
}

void MainWindow::UpdateSchedulerStatsUI() {
    try {
        auto snap = mimage::task::TaskQueue::Instance().Snapshot();
        const size_t totalActive = snap.criticalActive + snap.highActive + snap.normalActive + snap.lowActive;
        const size_t totalQueued = snap.criticalQueued + snap.highQueued + snap.normalQueued + snap.lowQueued;
        const size_t totalPending = totalActive + totalQueued;
        auto rootScope = RootGrid();

        if (totalPending > 0) {
            TaskProgressRing().IsActive(true);
            TaskProgressRing().Visibility(Visibility::Visible);
            TaskStatusSummary().Text(winrt::to_hstring(
                std::to_string(totalPending) + Tr(" 项任务，", totalPending == 1 ? " task, " : " tasks, ") +
                std::to_string(totalActive) + Tr(" 项运行中", " running")));
            if (auto bg = mimage::ui::LookupThemeBrush(rootScope, L"EagleProcessingBackgroundBrush")) {
                TaskCenterStateBadge().Background(bg);
            }
            if (auto fg = mimage::ui::LookupThemeBrush(rootScope, L"EagleProcessingForegroundBrush")) {
                TaskCenterStateText().Foreground(fg);
            }
            TaskCenterStateText().Text(Tr(L"处理中", L"Working"));
        } else {
            TaskProgressRing().IsActive(false);
            TaskProgressRing().Visibility(Visibility::Collapsed);
            TaskStatusSummary().Text(Tr(L"暂无后台任务", L"No background tasks"));
            if (auto bg = mimage::ui::LookupThemeBrush(rootScope, L"EaglePositiveBackgroundBrush")) {
                TaskCenterStateBadge().Background(bg);
            }
            if (auto fg = mimage::ui::LookupThemeBrush(rootScope, L"EaglePositiveBrush")) {
                TaskCenterStateText().Foreground(fg);
            }
            TaskCenterStateText().Text(Tr(L"就绪", L"Ready"));
        }

        const size_t maxWorkers = std::max<size_t>(1, std::clamp(std::thread::hardware_concurrency(), 4u, 8u));
        ThreadPoolProgressBar().Maximum(static_cast<double>(maxWorkers));
        ThreadPoolProgressBar().Value(static_cast<double>(totalActive));
        ThreadPoolUsageText().Text(winrt::to_hstring(
            std::to_string(totalActive) + "/" + std::to_string(maxWorkers) + Tr(" 运行中，", " running, ") +
            std::to_string(totalQueued) + Tr(" 等待", " queued")));

        CriticalQueueText().Text(winrt::to_hstring(
            std::to_string(snap.criticalActive) + Tr(" 运行中，", " running, ") + std::to_string(snap.criticalQueued) + Tr(" 等待", " queued")));
        HighQueueText().Text(winrt::to_hstring(
            std::to_string(snap.highActive) + Tr(" 运行中，", " running, ") + std::to_string(snap.highQueued) + Tr(" 等待", " queued")));
        NormalQueueText().Text(winrt::to_hstring(
            std::to_string(snap.normalActive) + Tr(" 运行中，", " running, ") + std::to_string(snap.normalQueued) + Tr(" 等待", " queued")));
        LowQueueText().Text(winrt::to_hstring(
            std::to_string(snap.lowActive) + Tr(" 运行中，", " running, ") + std::to_string(snap.lowQueued) + Tr(" 等待", " queued")));

        auto& pm = mimage::core::PhotoManager::Instance();
        bool isScheduled = pm.IsBackgroundThumbnailScanScheduled();
        ToggleMaintenanceText().Text(isScheduled ? Tr(L"暂停生成缩略图", L"Pause Thumbnails") : Tr(L"恢复生成缩略图", L"Resume Thumbnails"));
    }
    catch (...) {
    }
}

void MainWindow::OnToggleMaintenanceClick(IInspectable const&, RoutedEventArgs const&) {
    auto& pm = mimage::core::PhotoManager::Instance();
    if (pm.IsBackgroundThumbnailScanScheduled()) {
        pm.CancelMissingThumbnailGeneration();
    } else {
        pm.GenerateMissingThumbnails();
    }
    UpdateSchedulerStatsUI();
}

void MainWindow::OnRefreshSchedulerStatsClick(IInspectable const&, RoutedEventArgs const&) {
    UpdateSchedulerStatsUI();
}

} // namespace winrt::MImageNew::implementation
