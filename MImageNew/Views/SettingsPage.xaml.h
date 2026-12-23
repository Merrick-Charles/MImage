// [主要功能]: 应用程序设置页面（主题、关于等）
#pragma once
#include "SettingsPage.g.h"

namespace winrt::MImageNew::implementation {

    // 应用程序设置页面类，负责管理主题、缩略图比例设置以及日志等功能
    struct SettingsPage : SettingsPageT<SettingsPage> {
    // 构造函数
    SettingsPage();
    void OnSettingsLoaded(IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnSettingsUnloaded(IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);

    // 当用户在下拉列表中更改主题选择时触发的方法
    void OnLanguageSelectionChanged(IInspectable const&, winrt::Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs const&);
    void OnThemeSelectionChanged(
        IInspectable const& sender,
        winrt::Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs const& args);

    // 当用户在下拉列表中更改缩略图显示比例时触发的方法
    void OnThumbnailAspectSelectionChanged(
        IInspectable const& sender,
        winrt::Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs const& args);

    // 点击“导入文件夹”按钮时触发的方法，用于执行图库导入逻辑
    void OnImportFolderClick(IInspectable const& sender, winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);

    // 点击“查看日志”按钮时触发的方法，用于打开诊断日志窗口
    void OnViewLogClick(IInspectable const& sender, winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);

    // 点击“复制日志”按钮时触发的方法，用于将日志内容复制到剪贴板
    void OnCopyLogClick(IInspectable const& sender, winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);

    // 点击“打开日志文件”按钮时触发的方法，用于在外部编辑器中打开日志文件
    void OnOpenLogClick(IInspectable const& sender, winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);

    // 点击“清除日志”按钮时触发的方法，用于清空当前的诊断日志
    void OnClearLogClick(IInspectable const& sender, winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);
    void OnRefreshPerformanceClick(
        IInspectable const& sender,
        winrt::Microsoft::UI::Xaml::RoutedEventArgs const& args);

    void OnAiPortChanged(IInspectable const&, winrt::Microsoft::UI::Xaml::Controls::TextChangedEventArgs const&);
    void OnAiTokenChanged(IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnAiConnectClick(IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnAiIndexToggled(IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnAiRetryClick(IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnAiStartClick(IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnAiSyncClick(IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnAiAutoStartToggled(IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);
    void OnAiDeviceSelectionChanged(IInspectable const&, winrt::Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs const&);
    void OnOfflineGeocodingToggled(IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&);

private:
    void ApplyLanguage();
    // 从本地存储或配置中加载当前的应用设置
    void LoadSettings();
    void UpdateOfflineGeocodingStatusText(bool justToggled = false);
    // 将当前设置的主题应用到整个应用程序界面
    void ApplyTheme();
    // 异步导入用户选择的图像文件夹
    winrt::fire_and_forget ImportFolderAsync();
    // 异步显示应用的诊断日志信息
    winrt::fire_and_forget ShowDiagnosticLogAsync();
    // 复制诊断日志到剪贴板，返回是否复制成功
    bool CopyDiagnosticLog();
    void ResetAiConnection();
    void SetAiBusy(bool busy);
    winrt::fire_and_forget RunAiActionAsync(int action);
    winrt::fire_and_forget StartAiAsync();
    winrt::fire_and_forget SyncAiCatalogAsync();
    void RestoreAiConnection();
    void UpdateAiStatusRefreshTimer(bool activeWork);
    winrt::fire_and_forget RefreshAiStatusLiveAsync();
    bool m_loading = true;
    bool m_aiBusy = false;
    bool m_aiRestoreAttempted = false;
    bool m_aiObservedStarting = false;
    bool m_aiUpdating = false;
    bool m_aiIndexPaused = true;
    bool m_aiStatusRefreshing = false;
    std::string m_aiCatalogFingerprint;
    winrt::Microsoft::UI::Xaml::DispatcherTimer m_aiConnectionTimer{ nullptr };
    winrt::Microsoft::UI::Xaml::DispatcherTimer m_aiStatusRefreshTimer{ nullptr };
};

} // namespace winrt::MImageNew::implementation

namespace winrt::MImageNew::factory_implementation {
struct SettingsPage : SettingsPageT<SettingsPage, implementation::SettingsPage> {};
} // namespace winrt::MImageNew::factory_implementation
