// [主要功能]: 应用程序设置页面实现
#include "pch.h"
#include "Core/Localization.h"
#include "Views/LocalizedControls.h"
#include <winrt/Microsoft.UI.Xaml.Automation.h>
#include "InteractionMotion.h"
#include "SettingsPage.xaml.h"
#include "Core/AppSettings.h"
#include "Core/AlbumImportPolicy.h"
#include "Core/AiServiceClient.h"
#include "Core/AiServiceController.h"
#include "Core/AiSyncCoordinator.h"
#include "Core/AiPreferences.h"
#include "Core/DiagnosticLog.h"
#include "Core/OfflineGeocoder.h"
#include "Core/PathHelpers.h"
#include "Core/PhotoManager.h"
#include "Data/Database.h"
#include "Data/ImageRepository.h"
#include "Image/MediaFormats.h"
#include <shobjidl_core.h>
#include <winrt/Windows.ApplicationModel.DataTransfer.h>
#include <winrt/Windows.Data.Json.h>

using namespace winrt::Microsoft::UI::Xaml;
using namespace winrt::Microsoft::UI::Xaml::Controls;

namespace winrt::MImageNew::implementation {
using mimage::i18n::Tr;
namespace {
    void SetStatusMessage(TextBlock const& block, winrt::hstring const& message) {
        if (!block) return;
        block.Text(message);
        block.Visibility(message.empty() ? Visibility::Collapsed : Visibility::Visible);
    }

    std::optional<std::wstring> ShellItemPath(IShellItem* item) {
        PWSTR rawPath = nullptr;
        if (!item || FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &rawPath)) || !rawPath) {
            return std::nullopt;
        }

        std::wstring path(rawPath);
        CoTaskMemFree(rawPath);
        return path.empty() ? std::nullopt : std::optional<std::wstring>(path);
    }

    std::optional<std::wstring> PickFolderPath(const wchar_t* title) {
        IFileOpenDialog* rawDialog = nullptr;
        if (FAILED(CoCreateInstance(
            CLSID_FileOpenDialog,
            nullptr,
            CLSCTX_INPROC_SERVER,
            IID_PPV_ARGS(&rawDialog)))) {
            return std::nullopt;
        }

        winrt::com_ptr<IFileOpenDialog> dialog;
        dialog.attach(rawDialog);
        dialog->SetOptions(FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_PICKFOLDERS);
        dialog->SetTitle(title);

        HRESULT hr = dialog->Show(GetForegroundWindow());
        if (FAILED(hr)) {
            return std::nullopt;
        }

        IShellItem* rawItem = nullptr;
        if (FAILED(dialog->GetResult(&rawItem))) {
            return std::nullopt;
        }

        winrt::com_ptr<IShellItem> item;
        item.attach(rawItem);
        return ShellItemPath(item.get());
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

    int IndexForTheme(mimage::core::AppThemeMode mode) {
        switch (mode) {
        case mimage::core::AppThemeMode::Light: return 1;
        case mimage::core::AppThemeMode::Dark: return 2;
        default: return 0;
        }
    }

    struct ParsedAiStatus {
        std::wstring text;
        std::wstring catalogId;
        std::string fingerprint;
        bool paused = false;
        bool hasActiveWork = false;
        bool hasClip = false;
        bool hasDino = false;
        int64_t totalJobs = 0;
        int64_t clipCovered = 0;
        int64_t potionIndexed = 0;
    };

    ParsedAiStatus ParseAndFormatAiStatus(const std::wstring& prefix, const std::string& statusJson) {
        using winrt::Windows::Data::Json::JsonObject;
        ParsedAiStatus out;
        try {
            JsonObject result{ nullptr };
            if (!JsonObject::TryParse(winrt::to_hstring(statusJson), result) || !result) {
                out.text = prefix + Tr(L"AI 服务返回的数据格式无效。", L"Invalid AI service response.");
                return out;
            }
            out.catalogId = result.HasKey(L"catalog_id") ? std::wstring(result.GetNamedString(L"catalog_id", L"")) : L"";
            out.fingerprint = result.HasKey(L"catalog_fingerprint") ? winrt::to_string(result.GetNamedString(L"catalog_fingerprint", L"")) : "";
            out.paused = result.HasKey(L"paused") ? result.GetNamedBoolean(L"paused", false) : false;

            int64_t doneCount = 0;
            int64_t pendingCount = 0;
            int64_t runningCount = 0;
            int64_t failedCount = 0;
            if (result.HasKey(L"jobs")) {
                try {
                    auto jobs = result.GetNamedObject(L"jobs");
                    auto jobNum = [&jobs](const wchar_t* name) {
                        return jobs.HasKey(name) ? static_cast<int64_t>(jobs.GetNamedNumber(name, 0)) : 0;
                    };
                    doneCount = jobNum(L"done");
                    pendingCount = jobNum(L"pending");
                    runningCount = jobNum(L"running");
                    failedCount = jobNum(L"failed");
                } catch (...) {}
            }
            out.totalJobs = doneCount + pendingCount + runningCount + failedCount;
            out.hasActiveWork = !out.paused && (pendingCount + runningCount) > 0;

            const auto deviceActive = result.HasKey(L"device_active")
                ? std::wstring(result.GetNamedString(L"device_active", L"cpu"))
                : L"cpu";
            std::wstring loadedList;
            if (result.HasKey(L"models_loaded")) {
                try {
                    for (auto const& val : result.GetNamedArray(L"models_loaded")) {
                        if (!loadedList.empty()) loadedList += L", ";
                        loadedList += std::wstring(val.GetString());
                    }
                } catch (...) {}
            }
            if (loadedList.empty()) loadedList = Tr(L"待按需加载", L"Loaded on demand");

            int64_t dinoIndexed = 0;
            int64_t clipIndexed = 0;
            int64_t potionIndexed = 0;
            if (result.HasKey(L"profiles")) {
                try {
                    auto profiles = result.GetNamedObject(L"profiles");
                    if (profiles.HasKey(L"dino")) {
                        out.hasDino = true;
                        try {
                            auto dinoObj = profiles.GetNamedObject(L"dino");
                            dinoIndexed = static_cast<int64_t>(dinoObj.GetNamedNumber(L"indexed", 0));
                        } catch (...) {}
                    }
                    if (profiles.HasKey(L"clip")) {
                        out.hasClip = true;
                        try {
                            auto clipObj = profiles.GetNamedObject(L"clip");
                            clipIndexed = static_cast<int64_t>(clipObj.GetNamedNumber(L"indexed", 0));
                            if (clipObj.HasKey(L"jobs")) {
                                try {
                                    auto cj = clipObj.GetNamedObject(L"jobs");
                                    out.clipCovered = static_cast<int64_t>(cj.GetNamedNumber(L"done", 0)) +
                                        static_cast<int64_t>(cj.GetNamedNumber(L"pending", 0)) +
                                        static_cast<int64_t>(cj.GetNamedNumber(L"running", 0));
                                } catch (...) {}
                            }
                        } catch (...) {}
                    }
                    if (profiles.HasKey(L"potion")) {
                        try {
                            auto potionObj = profiles.GetNamedObject(L"potion");
                            potionIndexed = static_cast<int64_t>(potionObj.GetNamedNumber(L"indexed", 0));
                            out.potionIndexed = potionIndexed;
                        } catch (...) {}
                    }
                } catch (...) {}
            }

            const auto totalLibrary = mimage::core::PhotoManager::Instance().GetImageCount();
            out.text = prefix + Tr(L"图库：", L"Library: ") + out.catalogId +
                Tr(L"（共 ", L" (") + std::to_wstring(totalLibrary) + Tr(L" 张）| 设备：", L" photos) | Device: ") +
                (deviceActive == L"cuda" ? L"CUDA GPU" : L"CPU") +
                Tr(L" | 已加载模型：", L" | Models: ") + loadedList +
                Tr(L"\nCLIP 向量 ", L"\nCLIP vectors: ") + std::to_wstring(clipIndexed) +
                Tr(L"，DINO 向量 ", L", DINO vectors: ") + std::to_wstring(dinoIndexed) +
                Tr(L"，元数据向量 ", L", metadata vectors: ") + std::to_wstring(potionIndexed) +
                Tr(L" | 队列：", L" | Queue: ") + (out.paused ? Tr(L"已暂停", L"Paused") : Tr(L"运行中", L"Running")) +
                Tr(L"（完成 ", L" (done ") + std::to_wstring(doneCount) +
                Tr(L"，等待 ", L", pending ") + std::to_wstring(pendingCount) +
                Tr(L"，进行中 ", L", running ") + std::to_wstring(runningCount) +
                Tr(L"，失败 ", L", failed ") + std::to_wstring(failedCount) + Tr(L"）", L")");
        } catch (...) {
            out.text = prefix + Tr(L"解析 AI 状态异常。", L"Could not parse AI status.");
        }
        return out;
    }
}

void SettingsPage::ApplyLanguage() {
    using winrt::Microsoft::UI::Xaml::Automation::AutomationProperties;
    RootPanel().Language(Tr(L"zh-CN", L"en-US"));
    SettingsLabel().Text(Tr(L"设置", L"Settings"));
    AppearanceLabel().Text(Tr(L"外观", L"Appearance"));
    LanguageLabel().Text(Tr(L"界面语言", L"Language"));
    AutomationProperties::SetName(LanguageBox(), Tr(L"界面语言", L"Language"));
    FollowSystemOption().Content(winrt::box_value(Tr(L"跟随系统", L"Follow system")));
    ThemeLabel().Text(Tr(L"主题模式", L"Theme"));
    AutomationProperties::SetName(ThemeBox(), Tr(L"主题模式", L"Theme"));
    UseSystemThemeOption().Content(winrt::box_value(Tr(L"跟随系统设置", L"Use system theme")));
    LightOption().Content(winrt::box_value(Tr(L"浅色", L"Light")));
    DarkOption().Content(winrt::box_value(Tr(L"深色", L"Dark")));
    LibraryLabel().Text(Tr(L"图库", L"Library"));
    ImportFolderLabel().Text(Tr(L"导入文件夹照片", L"Import Folder"));
    ChooseFolderLabel().Text(Tr(L"选择文件夹", L"Choose Folder"));
    LocationRecognitionLabel().Text(Tr(L"照片地点识别", L"Location Recognition"));
    LocationHelpLabel().Text(Tr(L"根据照片的 GPS 坐标离线识别省、市和区县。关闭后不再自动识别，已识别的地点仍可用于搜索和地图筛选。", L"Identify regions, cities and districts offline using photo GPS coordinates. Existing locations remain searchable on the map and in the library when this is off."));
    IdentifyLocationsLabel().Text(Tr(L"自动解析拍摄地点", L"Identify locations"));
    OfflineGeocodingToggle().OnContent(winrt::box_value(Tr(L"已开启", L"On")));
    OfflineGeocodingToggle().OffContent(winrt::box_value(Tr(L"已关闭", L"Off")));
    AutomationProperties::SetName(OfflineGeocodingToggle(), Tr(L"自动解析拍摄地点", L"Identify locations"));
    ThumbnailDisplayLabel().Text(Tr(L"缩略图显示", L"Thumbnail Display"));
    ThumbnailAspectRatioLabel().Text(Tr(L"网格缩略图比例", L"Thumbnail aspect ratio"));
    AutomationProperties::SetName(ThumbnailAspectBox(), Tr(L"网格缩略图比例", L"Thumbnail aspect ratio"));
    CropToSquareOption().Content(winrt::box_value(Tr(L"统一正方形裁切", L"Crop to square")));
    OriginalAspectRatioOption().Content(winrt::box_value(Tr(L"保持原图比例", L"Original aspect ratio")));
    AiSearchLabel().Text(Tr(L"AI 搜索", L"AI Search"));
    AiHelpLabel().Text(Tr(L"在本机分析照片，支持用画面描述或相似图片搜索图库。", L"Analyze photos locally to search by scene description or find similar images."));
    AutoConnectOnLaunchLabel().Text(Tr(L"启动时自动连接", L"Auto-connect on launch"));
    AiAutoStartToggle().OnContent(winrt::box_value(Tr(L"已开启", L"On")));
    AiAutoStartToggle().OffContent(winrt::box_value(Tr(L"已关闭", L"Off")));
    AutomationProperties::SetName(AiAutoStartToggle(), Tr(L"启动时自动连接 AI 服务", L"Connect to AI on launch"));
    AiDeviceLabel().Text(Tr(L"AI 计算设备", L"AI device"));
    AutomationProperties::SetName(AiDeviceBox(), Tr(L"AI 计算设备", L"AI device"));
    AutoDeviceOption().Content(winrt::box_value(Tr(L"自动（GPU 优先，显存不足回退 CPU）", L"Auto (GPU with CPU fallback)")));
    CpuOnlyOption().Content(winrt::box_value(Tr(L"仅 CPU", L"CPU only")));
    AiStartButton().Content(winrt::box_value(Tr(L"一键启动并连接", L"Start & Connect")));
    AiRefreshButton().Content(winrt::box_value(Tr(L"刷新状态", L"Refresh status")));
    AiSyncButton().Content(winrt::box_value(Tr(L"同步图库索引", L"Sync Library Index")));
    ManualConnectionExpander().Header(winrt::box_value(Tr(L"手动连接（高级）", L"Manual connection (advanced)")));
    AiPortBox().Header(winrt::box_value(Tr(L"本地服务端口", L"Local service port")));
    AiTokenBox().Header(winrt::box_value(Tr(L"本次连接令牌", L"Session token")));
    SessionHelpLabel().Text(Tr(L"连接信息仅在软件运行期间保留，手动重启服务后需重新输入令牌", L"Connection details are kept for this session only. Enter the token again after restarting the service manually."));
    AiConnectButton().Content(winrt::box_value(Tr(L"连接并刷新状态", L"Connect and refresh status")));
    ProcessQueuedTasksLabel().Text(Tr(L"处理已提交索引任务", L"Process queued tasks"));
    AiIndexToggle().OnContent(winrt::box_value(Tr(L"已开启", L"On")));
    AiIndexToggle().OffContent(winrt::box_value(Tr(L"已暂停", L"Paused")));
    AutomationProperties::SetName(AiIndexToggle(), Tr(L"处理已提交索引任务", L"Process queued tasks"));
    AiRetryButton().Content(winrt::box_value(Tr(L"重试失败项", L"Retry failed tasks")));
    if (m_aiBusy || m_aiStatusRefreshing) {
        AiStatusText().Text(Tr(L"正在联系本地 AI 服务…", L"Contacting the local AI service…"));
    } else if (m_aiCatalogFingerprint.empty()) {
        AiStatusText().Text(Tr(L"尚未连接本地 AI 服务", L"Local AI service disconnected"));
    } else {
        AiStatusText().Text(Tr(L"已连接本地 AI 服务", L"Connected to the local AI service"));
    }
    DiagnosticsLabel().Text(Tr(L"运行诊断", L"Diagnostics"));
    DiagnosticsHelpLabel().Text(Tr(L"汇总调度线程、视口刷新、队列负载、缩略图取消与磁盘读取指标", L"Monitor workers, viewport updates, task queues, thumbnail cancellations and disk reads."));
    RefreshMetricsButton().Content(winrt::box_value(Tr(L"刷新指标", L"Refresh metrics")));
    ViewDetailsLabel().Text(Tr(L"查看详情", L"View details"));
    CopyLogsLabel().Text(Tr(L"复制日志", L"Copy logs"));
    OpenFileLabel().Text(Tr(L"打开文件", L"Open file"));
    ClearLabel().Text(Tr(L"清空", L"Clear"));
}

void SettingsPage::OnLanguageSelectionChanged(IInspectable const&, SelectionChangedEventArgs const&) {
    if (m_loading || LanguageBox().SelectedIndex() < 0) return;
    using mimage::i18n::Language;
    const auto selected = LanguageBox().SelectedIndex();
    const bool wasEnglish = mimage::i18n::IsEnglish();
    mimage::core::AppSettings::SetLanguage(selected == 1 ? Language::Chinese :
        selected == 2 ? Language::English : Language::System);
    if (wasEnglish == mimage::i18n::IsEnglish()) return;

    m_loading = true;
    ApplyLanguage();
    mimage::ui::RefreshSelectionText(ThemeBox());
    mimage::ui::RefreshSelectionText(ThumbnailAspectBox());
    mimage::ui::RefreshSelectionText(AiDeviceBox());
    if (selected == 0) mimage::ui::RefreshSelectionText(LanguageBox());
    UpdateOfflineGeocodingStatusText();
    LogStatusText().Visibility(Visibility::Collapsed);
    ImportStatusText().Visibility(Visibility::Collapsed);
    PerformanceSummaryText().Text(winrt::to_hstring(
        mimage::core::PhotoManager::Instance().GetPerformanceSnapshot()));
    m_loading = false;
    if (!m_aiCatalogFingerprint.empty() && !m_aiBusy) RefreshAiStatusLiveAsync();
}

// 构造函数：初始化组件、加载设置并应用主题
SettingsPage::SettingsPage() {
    InitializeComponent();
    ApplyLanguage();
    LoadSettings();
    ApplyTheme();
}

// 从本地配置中读取应用的主题模式与缩略图比例设置，并更新UI状态
void SettingsPage::LoadSettings() {
    m_loading = true;
    LanguageBox().SelectedIndex(static_cast<int>(mimage::core::AppSettings::GetLanguage()));
    ThemeBox().SelectedIndex(IndexForTheme(mimage::core::AppSettings::GetThemeMode()));
    ThumbnailAspectBox().SelectedIndex(
        mimage::core::AppSettings::GetThumbnailAspectMode() == mimage::core::ThumbnailAspectMode::Fit ? 1 : 0);
    auto connection = mimage::core::AiServiceController::Instance().Current();
    AiPortBox().Text(connection.port ? winrt::to_hstring(connection.port) : winrt::hstring(mimage::core::AppSettings::GetAiServicePort()));
    if (!connection.token.empty()) AiTokenBox().Password(winrt::to_hstring(connection.token));
    OfflineGeocodingToggle().IsOn(mimage::core::AppSettings::GetOfflineGeocodingEnabled());
    UpdateOfflineGeocodingStatusText(false);
    AiAutoStartToggle().IsOn(mimage::core::AppSettings::GetAiAutoStart());
    AiDeviceBox().SelectedIndex(mimage::core::AppSettings::GetAiDevice() == L"cpu" ? 1 : 0);
    PerformanceSummaryText().Text(winrt::to_hstring(
        mimage::core::PhotoManager::Instance().GetPerformanceSnapshot()));
    m_loading = false;
}

void SettingsPage::OnSettingsLoaded(IInspectable const&, RoutedEventArgs const&) {
    mimage::ui::FadeIn(RootPanel(), 180, 8);
    m_aiRestoreAttempted = false;
    RestoreAiConnection();
    if (!m_aiRestoreAttempted && m_aiCatalogFingerprint.empty()) {
        if (!m_aiConnectionTimer) {
            m_aiConnectionTimer = DispatcherTimer();
            m_aiConnectionTimer.Interval(std::chrono::seconds(1));
            m_aiConnectionTimer.Tick([weakThis = get_weak()](auto const&, auto const&) {
                if (auto self = weakThis.get()) self->RestoreAiConnection();
            });
        }
        m_aiConnectionTimer.Start();
    }
}

void SettingsPage::OnSettingsUnloaded(IInspectable const&, RoutedEventArgs const&) {
    if (m_aiConnectionTimer) m_aiConnectionTimer.Stop();
    if (m_aiStatusRefreshTimer) m_aiStatusRefreshTimer.Stop();
}

void SettingsPage::UpdateAiStatusRefreshTimer(bool activeWork) {
    if (!activeWork || m_aiCatalogFingerprint.empty()) {
        if (m_aiStatusRefreshTimer) m_aiStatusRefreshTimer.Stop();
        return;
    }
    if (!m_aiStatusRefreshTimer) {
        m_aiStatusRefreshTimer = DispatcherTimer();
        m_aiStatusRefreshTimer.Interval(std::chrono::seconds(2));
        m_aiStatusRefreshTimer.Tick([weakThis = get_weak()](auto const&, auto const&) {
            if (auto self = weakThis.get()) self->RefreshAiStatusLiveAsync();
        });
    }
    if (!m_aiStatusRefreshTimer.IsEnabled()) m_aiStatusRefreshTimer.Start();
}

winrt::fire_and_forget SettingsPage::RefreshAiStatusLiveAsync() {
    auto lifetime = get_strong();
    if (m_aiBusy || m_aiStatusRefreshing || m_aiCatalogFingerprint.empty()) co_return;
    auto connection = mimage::core::AiServiceController::Instance().Current();
    if (!connection.port || connection.token.empty()) {
        UpdateAiStatusRefreshTimer(false);
        co_return;
    }
    m_aiStatusRefreshing = true;
    auto fingerprint = m_aiCatalogFingerprint;
    auto dispatcher = DispatcherQueue();
    auto weakThis = get_weak();
    co_await winrt::resume_background();

    std::string body;
    bool ok = false;
    try {
        mimage::core::AiServiceClient client(connection.port, connection.token, 3000, fingerprint);
        auto resp = client.Get(L"/status");
        if (resp.status == 200) {
            body = std::move(resp.body);
            ok = true;
        }
    } catch (...) {}

    dispatcher.TryEnqueue([weakThis, ok, body = std::move(body)]() {
        auto self = weakThis.get();
        if (!self) return;
        self->m_aiStatusRefreshing = false;
        if (!ok || self->m_aiBusy || self->m_aiCatalogFingerprint.empty()) return;
        auto parsed = ParseAndFormatAiStatus(Tr(L"已连接。", L"Connected. "), body);
        self->AiStatusText().Text(parsed.text);
        self->UpdateAiStatusRefreshTimer(parsed.hasActiveWork);
    });
}

void SettingsPage::RestoreAiConnection() {
    if (m_aiRestoreAttempted || !m_aiCatalogFingerprint.empty()) {
        if (m_aiConnectionTimer) m_aiConnectionTimer.Stop();
        return;
    }
    if (m_aiBusy) return;
    auto& controller = mimage::core::AiServiceController::Instance();
    auto connection = controller.Current();
    if (connection.token.empty()) {
        if (controller.IsStarting()) {
            m_aiObservedStarting = true;
            AiStatusText().Text(Tr(L"正在自动启动本地 AI 服务，请稍候…", L"Starting the local AI service automatically…"));
        } else if (m_aiObservedStarting) {
            m_aiObservedStarting = false;
            if (m_aiConnectionTimer) m_aiConnectionTimer.Stop();
            AiStatusText().Text(Tr(L"自动启动未完成，请点击“一键启动并连接”重试。", L"Automatic startup did not finish. Select Start & Connect to retry."));
        }
        return;
    }
    auto existingToken = winrt::to_string(AiTokenBox().Password());
    if (!existingToken.empty() && existingToken != connection.token) {
        if (m_aiConnectionTimer) m_aiConnectionTimer.Stop();
        return;
    }
    m_loading = true;
    AiPortBox().Text(winrt::to_hstring(connection.port));
    AiTokenBox().Password(winrt::to_hstring(connection.token));
    m_loading = false;
    m_aiRestoreAttempted = true;
    if (m_aiConnectionTimer) m_aiConnectionTimer.Stop();
    RunAiActionAsync(0);
}

// 获取当前配置的主题模式，并应用到根面板以更新界面样式
void SettingsPage::ApplyTheme() {
    auto theme = mimage::core::AppSettings::ToElementTheme(mimage::core::AppSettings::GetThemeMode());
    RootPanel().RequestedTheme(theme);
}

// 处理主题选择下拉框的更改事件：保存选择的主题并立即应用
void SettingsPage::OnThemeSelectionChanged(IInspectable const&, SelectionChangedEventArgs const&) {
    if (m_loading) return;

    switch (ThemeBox().SelectedIndex()) {
    case 1:
        mimage::core::AppSettings::SetThemeMode(mimage::core::AppThemeMode::Light);
        break;
    case 2:
        mimage::core::AppSettings::SetThemeMode(mimage::core::AppThemeMode::Dark);
        break;
    default:
        mimage::core::AppSettings::SetThemeMode(mimage::core::AppThemeMode::System);
        break;
    }

    ApplyTheme();
    mimage::core::AppSettings::ApplyThemeToWindow();
}

// 处理缩略图比例设置下拉框的更改事件：保存新的显示模式（裁剪或适应）
void SettingsPage::OnThumbnailAspectSelectionChanged(IInspectable const&, SelectionChangedEventArgs const&) {
    if (m_loading) return;

    mimage::core::AppSettings::SetThumbnailAspectMode(
        ThumbnailAspectBox().SelectedIndex() == 1
        ? mimage::core::ThumbnailAspectMode::Fit
        : mimage::core::ThumbnailAspectMode::Square);

    SetStatusMessage(ImportStatusText(), Tr(L"缩略图比例设置已保存，切换至“所有照片”或相册即可生效", L"Open All Photos or an album to see the new thumbnail aspect ratio."));
}

// 响应“导入文件夹”按钮点击：开始异步导入图库文件夹的操作
void SettingsPage::OnImportFolderClick(IInspectable const&, RoutedEventArgs const&) {
    ImportFolderAsync();
}

// 响应“查看日志”按钮点击：以对话框形式异步显示应用诊断日志
void SettingsPage::OnViewLogClick(IInspectable const&, RoutedEventArgs const&) {
    ShowDiagnosticLogAsync();
}

// 响应“复制日志”按钮点击：调用复制日志功能并更新状态文本
void SettingsPage::OnCopyLogClick(IInspectable const&, RoutedEventArgs const&) {
    SetStatusMessage(
        LogStatusText(),
        CopyDiagnosticLog()
        ? Tr(L"已复制诊断日志到剪贴板", L"Diagnostic logs copied")
        : Tr(L"当前诊断日志为空", L"The log is empty"));
}

// 响应“打开日志文件”按钮点击：使用默认的外部应用（如记事本）打开诊断日志文件
void SettingsPage::OnOpenLogClick(IInspectable const&, RoutedEventArgs const&) {
    auto path = mimage::core::DiagnosticLog::GetPath();
    const bool opened = mimage::core::SafeOpenLocalFile(path);
    SetStatusMessage(
        LogStatusText(),
        opened
        ? Tr(L"已打开诊断日志文件", L"Opened the diagnostic log")
        : Tr(L"无法打开诊断日志文件", L"Could not open the diagnostic log"));
}

// 响应“清除日志”按钮点击：清空诊断日志并记录清理事件
void SettingsPage::OnClearLogClick(IInspectable const&, RoutedEventArgs const&) {
    bool cleared = mimage::core::DiagnosticLog::Clear();
    SetStatusMessage(LogStatusText(), cleared ? Tr(L"诊断日志已清空", L"Diagnostic log cleared") : Tr(L"无法清空诊断日志", L"Could not clear the diagnostic log"));
    if (cleared) {
        mimage::core::DiagnosticLog::Write("SETTINGS", "diagnostic log cleared by user");
    }
}

void SettingsPage::OnRefreshPerformanceClick(
    IInspectable const&,
    RoutedEventArgs const&) {
    PerformanceSummaryText().Text(winrt::to_hstring(
        mimage::core::PhotoManager::Instance().GetPerformanceSnapshot()));
}

void SettingsPage::ResetAiConnection() {
    if (m_loading || m_aiBusy) return;
    auto connection = mimage::core::AiServiceController::Instance().Current();
    if (connection.port && winrt::to_hstring(connection.port) == AiPortBox().Text() &&
        winrt::to_hstring(connection.token) == AiTokenBox().Password()) return;
    m_aiCatalogFingerprint.clear();
    UpdateAiStatusRefreshTimer(false);
    mimage::core::AiServiceController::Instance().ClearConnection();
    AiStatusText().Text(Tr(L"连接信息已更改，请重新连接本地 AI 服务。", L"Connection details changed. Reconnect to the local AI service."));
    SetAiBusy(false);
}

void SettingsPage::SetAiBusy(bool busy) {
    m_aiBusy = busy;
    AiDeviceBox().IsEnabled(!busy);
    AiPortBox().IsEnabled(!busy);
    AiTokenBox().IsEnabled(!busy);
    AiConnectButton().IsEnabled(!busy);
    AiStartButton().IsEnabled(!busy);
    AiRefreshButton().IsEnabled(!busy);
    AiAutoStartToggle().IsEnabled(!busy);
    const bool canControl = !busy && !m_aiCatalogFingerprint.empty();
    AiSyncButton().IsEnabled(canControl);
    AiIndexToggle().IsEnabled(canControl);
    AiRetryButton().IsEnabled(canControl);
}

void SettingsPage::OnAiPortChanged(IInspectable const&, TextChangedEventArgs const&) { ResetAiConnection(); }
void SettingsPage::OnAiTokenChanged(IInspectable const&, RoutedEventArgs const&) { ResetAiConnection(); }
void SettingsPage::OnAiConnectClick(IInspectable const&, RoutedEventArgs const&) { RunAiActionAsync(0); }
void SettingsPage::OnAiIndexToggled(IInspectable const&, RoutedEventArgs const&) {
    if (m_loading || m_aiUpdating || m_aiBusy || m_aiCatalogFingerprint.empty()) return;
    if (AiIndexToggle().IsOn() != !m_aiIndexPaused) RunAiActionAsync(AiIndexToggle().IsOn() ? 2 : 1);
}
void SettingsPage::OnAiRetryClick(IInspectable const&, RoutedEventArgs const&) { RunAiActionAsync(3); }
void SettingsPage::OnAiStartClick(IInspectable const&, RoutedEventArgs const&) { StartAiAsync(); }
void SettingsPage::OnAiSyncClick(IInspectable const&, RoutedEventArgs const&) { SyncAiCatalogAsync(); }
void SettingsPage::UpdateOfflineGeocodingStatusText(bool justToggled) {
    const bool enabled = mimage::core::AppSettings::GetOfflineGeocodingEnabled();
    const bool hasDb = !mimage::core::OfflineGeocoder::DiscoverDatabasePath().empty();
    if (!enabled) {
        OfflineGeocodingStatusText().Text(
            justToggled
                ? Tr(L"已关闭离线地点解析：后台自动补全已停止，已解析的城市名称与搜索/地图筛选仍可正常使用。", L"Location recognition is off. Existing places are still available in search and map filters.")
                : Tr(L"离线地点解析当前已关闭，新导入照片仅保存经纬度坐标。", L"Location recognition is off. New imports will keep only GPS coordinates."));
        return;
    }
    if (!hasDb) {
        OfflineGeocodingStatusText().Text(Tr(L"未检测到离线地理数据库（Map/geocoder.db），当前回退为经纬度显示。", L"Offline database not found (Map/geocoder.db). Showing coordinates instead."));
        return;
    }
    OfflineGeocodingStatusText().Text(
        justToggled
            ? Tr(L"已开启离线地点解析，正在后台自动补全未解析的 GPS 照片。", L"Location recognition is on. Identifying places in the background…")
            : Tr(L"离线地理数据库已就绪（Map/geocoder.db），自动解析已启用。", L"Offline database ready (Map/geocoder.db). Location recognition is on."));
}

void SettingsPage::OnOfflineGeocodingToggled(IInspectable const&, RoutedEventArgs const&) {
    if (m_loading) return;
    const bool enabled = OfflineGeocodingToggle().IsOn();
    mimage::core::PhotoManager::Instance().SetOfflineGeocodingEnabled(enabled);
    UpdateOfflineGeocodingStatusText(true);
}

void SettingsPage::OnAiAutoStartToggled(IInspectable const&, RoutedEventArgs const&) {
    if (m_loading) return;
    bool enabled = AiAutoStartToggle().IsOn();
    mimage::core::AppSettings::SetAiAutoStart(enabled);
    if (enabled && mimage::core::AiServiceController::Instance().Current().token.empty()) StartAiAsync();
}

void SettingsPage::OnAiDeviceSelectionChanged(IInspectable const&, SelectionChangedEventArgs const&) {
    if (m_loading || m_aiBusy) return;
    auto selected = AiDeviceBox().SelectedItem().try_as<ComboBoxItem>();
    if (!selected || !selected.Tag()) return;
    const auto device = winrt::unbox_value<winrt::hstring>(selected.Tag());
    mimage::core::AppSettings::SetAiDevice(device);
    if (!m_aiCatalogFingerprint.empty()) {
        StartAiAsync();
    }
}

winrt::fire_and_forget SettingsPage::StartAiAsync() {
    auto lifetime = get_strong();
    if (m_aiBusy) co_return;
    auto dispatcher = DispatcherQueue();
    auto weakThis = get_weak();
    SetAiBusy(true);
    AiStatusText().Text(Tr(L"正在启动本地 AI 服务，请稍候…", L"Starting the local AI service…"));
    co_await winrt::resume_background();
    mimage::core::AiConnection connection;
    std::string error;
    try {
        auto& controller = mimage::core::AiServiceController::Instance();
        connection = controller.EnsureStarted(
            mimage::core::AiServiceController::Discover({}, mimage::core::AiPreferences::GetAiDeviceUtf8()));
    } catch (const std::exception& ex) { error = ex.what(); }
    catch (...) { error = "unknown error"; }
    dispatcher.TryEnqueue([weakThis, connection = std::move(connection), error = std::move(error)]() {
        try {
            auto self = weakThis.get();
            if (!self) return;
            if (!error.empty()) {
                mimage::core::DiagnosticLog::Write("AI", "manual startup failed: " + error);
                self->m_aiCatalogFingerprint.clear();
                self->UpdateAiStatusRefreshTimer(false);
                self->AiStatusText().Text(Tr(L"启动 AI 服务失败，请检查模型和运行环境。\n", L"Could not start the AI service. Check the models and runtime.\n") + SafeToHString(error));
                self->SetAiBusy(false);
                return;
            }
            self->m_loading = true;
            self->AiPortBox().Text(winrt::to_hstring(connection.port));
            self->AiTokenBox().Password(SafeToHString(connection.token));
            self->m_loading = false;
            self->SetAiBusy(false);
            self->RunAiActionAsync(0);
        } catch (winrt::hresult_error const& ex) {
            mimage::core::DiagnosticLog::Write("AI", "StartAiAsync UI error: " + winrt::to_string(ex.message()));
        } catch (std::exception const& ex) {
            mimage::core::DiagnosticLog::Write("AI", "StartAiAsync UI error: " + std::string(ex.what()));
        } catch (...) {
            mimage::core::DiagnosticLog::Write("AI", "StartAiAsync UI unknown error");
        }
    });
}

winrt::fire_and_forget SettingsPage::RunAiActionAsync(int action) {
    auto lifetime = get_strong();
    if (m_aiBusy || (action != 0 && m_aiCatalogFingerprint.empty())) co_return;
    std::wstring portText(AiPortBox().Text());
    unsigned int port = 0;
    if (portText.empty() || portText.size() > 5) {
        AiStatusText().Text(Tr(L"请输入 1 到 65535 之间的服务端口。", L"Enter a port between 1 and 65535."));
        co_return;
    }
    for (auto character : portText) {
        if (character < L'0' || character > L'9') {
            AiStatusText().Text(Tr(L"服务端口只能包含数字。", L"The port can contain only digits."));
            co_return;
        }
        port = port * 10 + static_cast<unsigned int>(character - L'0');
    }
    if (port == 0 || port > 65535) {
        AiStatusText().Text(Tr(L"请输入 1 到 65535 之间的服务端口。", L"Enter a port between 1 and 65535."));
        co_return;
    }
    auto token = winrt::to_string(AiTokenBox().Password());
    if (token.size() < 32 || token.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_") != std::string::npos) {
        AiStatusText().Text(Tr(L"请输入服务启动时使用的有效令牌。", L"Enter a valid token from the running service."));
        co_return;
    }

    auto fingerprint = m_aiCatalogFingerprint;
    auto dispatcher = DispatcherQueue();
    auto weakThis = get_weak();
    SetAiBusy(true);
    AiStatusText().Text(Tr(L"正在联系本地 AI 服务…", L"Contacting the local AI service…"));
    co_await winrt::resume_background();

    mimage::core::AiHttpResponse health;
    mimage::core::AiHttpResponse status;
    std::wstring error;
    try {
        mimage::core::AiServiceClient client(static_cast<uint16_t>(port), token, 5000,
                                            action == 0 ? std::string{} : fingerprint);
        if (action == 0) {
            health = client.Get(L"/health");
            if (health.status != 200) error = Tr(L"服务认证失败或服务不可用，HTTP ", L"Authentication failed or service unavailable (HTTP ") + std::to_wstring(health.status) + Tr(L"。", L").");
        } else {
            const wchar_t* path = action == 1 ? L"/jobs/pause" : action == 2 ? L"/jobs/resume" : L"/jobs/retry-failed";
            auto response = client.Post(path, "{}");
            if (response.status == 409) error = Tr(L"服务的图库身份已改变，请重新连接后再操作。", L"The library changed. Reconnect to continue.");
            else if (response.status != 200) error = Tr(L"操作失败，HTTP ", L"Operation failed (HTTP ") + std::to_wstring(response.status) + Tr(L"。", L").");
        }
        if (error.empty()) {
            status = client.Get(L"/status");
            if (status.status != 200) error = Tr(L"获取索引状态失败，HTTP ", L"Could not retrieve index status (HTTP ") + std::to_wstring(status.status) + Tr(L"。", L").");
        }
    } catch (...) {
        error = Tr(L"无法连接本地 AI 服务，请检查服务是否已启动、端口和令牌是否正确。", L"Could not connect. Check that the service is running and verify the port and token.");
    }

    dispatcher.TryEnqueue([weakThis, action, port, portText, token = std::move(token), health = std::move(health),
                           status = std::move(status), error = std::move(error)]() mutable {
        auto self = weakThis.get();
        if (!self) return;
        bool shouldAutoSync = false;
        try {
            if (!error.empty()) throw std::runtime_error("AI service request failed");
            using winrt::Windows::Data::Json::JsonObject;
            if (action == 0) {
                auto info = JsonObject::Parse(winrt::to_hstring(health.body));
                if (info.GetNamedString(L"service", L"") != L"mimagenew-ai" ||
                    info.GetNamedNumber(L"version", 0) != 1 ||
                    info.GetNamedNumber(L"catalog_guard_version", 0) != 1) {
                    error = Tr(L"服务身份或版本不匹配，请启动当前项目的 AI 服务。", L"Service identity or version mismatch. Start the AI service for this project.");
                    throw std::runtime_error("AI service identity mismatch");
                }
            }
            auto parsed = ParseAndFormatAiStatus(Tr(L"已连接。", L"Connected. "), status.body);
            if (parsed.fingerprint.size() != 64 || parsed.fingerprint.find_first_not_of("0123456789abcdef") != std::string::npos) {
                error = Tr(L"服务未提供有效图库身份，请更新 AI 服务。", L"No valid library ID received. Update the AI service.");
                throw std::runtime_error("invalid catalog fingerprint");
            }
            self->m_aiCatalogFingerprint = std::move(parsed.fingerprint);
            self->m_aiIndexPaused = parsed.paused;
            self->m_aiUpdating = true;
            self->AiIndexToggle().IsOn(!parsed.paused);
            self->m_aiUpdating = false;
            auto connection = mimage::core::AiServiceController::Instance().Current();
            connection.managed = connection.managed && connection.port == port && connection.token == token;
            connection.port = static_cast<uint16_t>(port);
            connection.token = token;
            connection.catalogFingerprint = self->m_aiCatalogFingerprint;
            mimage::core::AiServiceController::Instance().Remember(connection);
            if (action == 0) mimage::core::AppSettings::SetAiServicePort(portText);
            self->AiStatusText().Text(parsed.text);
            const auto imageCount = mimage::core::PhotoManager::Instance().GetImageCount();
            const bool hasVisual = parsed.hasClip || parsed.hasDino;
            shouldAutoSync = (action == 0 && imageCount > 0 &&
                ((hasVisual && parsed.totalJobs == 0) ||
                 (parsed.hasClip && parsed.clipCovered < imageCount) ||
                 (!hasVisual && parsed.potionIndexed == 0)));
            self->UpdateAiStatusRefreshTimer(parsed.hasActiveWork || shouldAutoSync);
        } catch (...) {
            self->m_aiCatalogFingerprint.clear();
            self->UpdateAiStatusRefreshTimer(false);
            self->m_aiUpdating = true;
            self->AiIndexToggle().IsOn(!self->m_aiIndexPaused);
            self->m_aiUpdating = false;
            self->AiStatusText().Text(error.empty() ? Tr(L"AI 服务返回的数据无效，请检查服务版本。", L"Invalid response. Check the AI service version.") : error);
        }
        self->SetAiBusy(false);
        if (shouldAutoSync) {
            mimage::core::AiSyncCoordinator::Instance().EnqueueFullDeltaSyncAsync();
        }
    });
}

winrt::fire_and_forget SettingsPage::SyncAiCatalogAsync() {
    auto lifetime = get_strong();
    if (m_aiBusy || m_aiCatalogFingerprint.empty()) co_return;
    auto dispatcher = DispatcherQueue();
    auto weakThis = get_weak();

    SetAiBusy(true);
    AiStatusText().Text(Tr(L"正在同步图库照片与元数据到 AI 索引队列…", L"Sending photos and metadata to the AI indexing queue…"));
    co_await winrt::resume_background();

    auto summary = mimage::core::AiSyncCoordinator::Instance().SyncAllNow();

    dispatcher.TryEnqueue([weakThis, summary = std::move(summary)]() {
        auto self = weakThis.get();
        if (!self) return;
        if (!summary.ok) {
            self->AiStatusText().Text(summary.error.empty() ? Tr(L"同步图库索引失败。", L"Library sync failed.") : summary.error);
            self->UpdateAiStatusRefreshTimer(false);
            self->SetAiBusy(false);
            return;
        }
        try {
            const auto prefix = Tr(L"已同步 ", L"Synced ") + std::to_wstring(summary.accepted) + Tr(L" 张照片 | ", L" photos | ");
            auto parsed = ParseAndFormatAiStatus(prefix, summary.statusBody);
            self->m_aiIndexPaused = parsed.paused;
            self->m_aiUpdating = true;
            self->AiIndexToggle().IsOn(!parsed.paused);
            self->m_aiUpdating = false;
            std::wstring text = parsed.text;
            if (summary.skippedNeedThumb > 0) {
                text += Tr(L"\n（另有 ", L"\nGenerating thumbnails for ") + std::to_wstring(summary.skippedNeedThumb) +
                    Tr(L" 张 RAW/HEIC 照片正在生成缩略图，完成后将自动同步。）", L" RAW/HEIC photos. They will sync automatically.");
            }
            self->AiStatusText().Text(text);
            self->UpdateAiStatusRefreshTimer(parsed.hasActiveWork);
        } catch (...) {
            self->AiStatusText().Text(Tr(L"已同步 ", L"Synced ") + std::to_wstring(summary.accepted) + Tr(L" 张照片。", L" photos."));
            self->UpdateAiStatusRefreshTimer(false);
        }
        self->SetAiBusy(false);
    });
}

// 将当前诊断日志的所有内容读取并复制到系统剪贴板，若为空则返回 false
bool SettingsPage::CopyDiagnosticLog() {
    auto text = mimage::core::DiagnosticLog::ReadAll();
    if (text.empty()) {
        return false;
    }

    winrt::Windows::ApplicationModel::DataTransfer::DataPackage package;
    package.SetText(winrt::to_hstring(text));
    winrt::Windows::ApplicationModel::DataTransfer::Clipboard::SetContent(package);
    winrt::Windows::ApplicationModel::DataTransfer::Clipboard::Flush();
    return true;
}

// 读取诊断日志并在带滚动条的对话框中显示，提供复制和关闭功能
winrt::fire_and_forget SettingsPage::ShowDiagnosticLogAsync() {
    auto lifetime = get_strong();
    winrt::apartment_context ui;
    co_await winrt::resume_background();

    auto text = mimage::core::DiagnosticLog::ReadAll();
    if (text.empty()) {
        text = Tr("暂无诊断日志记录", "No diagnostic log entries");
    } else {
        constexpr size_t kMaxDialogBytes = 256 * 1024;
        if (text.size() > kMaxDialogBytes) {
            size_t start = text.size() - kMaxDialogBytes;
            while (start < text.size() && (static_cast<unsigned char>(text[start]) & 0xC0) == 0x80) {
                ++start;
            }
            const auto nl = text.find('\n', start);
            if (nl != std::string::npos && nl + 1 < text.size()) {
                start = nl + 1;
            }
            text = Tr("... (已截断较早日志，完整内容请点击“打开文件”) ...\n", "... (Select Open file to see earlier entries) ...\n") + text.substr(start);
        }
    }

    co_await ui;
    if (!RootPanel() || !RootPanel().XamlRoot()) {
        co_return;
    }

    auto logText = TextBox();
    logText.Text(winrt::to_hstring(text));
    logText.IsReadOnly(true);
    logText.AcceptsReturn(true);
    logText.TextWrapping(TextWrapping::NoWrap);
    logText.FontSize(12);

    auto logScroll = ScrollViewer();
    logScroll.HorizontalScrollBarVisibility(ScrollBarVisibility::Auto);
    logScroll.VerticalScrollBarVisibility(ScrollBarVisibility::Auto);
    logScroll.MinWidth(680);
    logScroll.MinHeight(480);
    logScroll.Content(logText);

    auto dialog = ContentDialog();
    dialog.Title(winrt::box_value(Tr(L"诊断日志", L"Diagnostic log")));
    dialog.Content(logScroll);
    dialog.PrimaryButtonText(Tr(L"复制", L"Copy"));
    dialog.CloseButtonText(Tr(L"关闭", L"Close"));
    dialog.DefaultButton(ContentDialogButton::Close);
    dialog.XamlRoot(RootPanel().XamlRoot());
    dialog.PrimaryButtonClick([this](ContentDialog const&, ContentDialogButtonClickEventArgs const&) {
        CopyDiagnosticLog();
        SetStatusMessage(LogStatusText(), Tr(L"已复制诊断日志到剪贴板", L"Diagnostic logs copied"));
    });

    try {
        co_await dialog.ShowAsync();
    } catch (winrt::hresult_error const&) {
        SetStatusMessage(LogStatusText(), Tr(L"无法显示诊断日志", L"Could not show the diagnostic log"));
    }
}

// 弹出系统文件夹选择对话框，选中后在后台线程中扫描文件夹导入图像并生成缩略图，最后更新 UI
winrt::fire_and_forget SettingsPage::ImportFolderAsync() {
    auto lifetime = get_strong();

    auto folderPath = PickFolderPath(Tr(L"选择导入文件夹", L"Choose a folder to import"));
    if (!folderPath.has_value()) {
        co_return;
    }

    SetStatusMessage(ImportStatusText(), Tr(L"正在导入文件夹…", L"Importing folder…"));
    auto dispatcher = DispatcherQueue();
    auto weakThis = get_weak();
    co_await winrt::resume_background();

    auto& pm = mimage::core::PhotoManager::Instance();
    auto result = pm.ScanFolderDetailed(*folderPath);
    if (result.imported > 0) {
        pm.GenerateMissingThumbnails();
    }

    dispatcher.TryEnqueue(winrt::Microsoft::UI::Dispatching::DispatcherQueueHandler([weakThis, result]() {
        if (auto self = weakThis.get()) {
            SetStatusMessage(self->ImportStatusText(), winrt::to_hstring(mimage::core::FormatImportStatusMessage(result)));
            if (result.imported > 0 && !self->m_aiCatalogFingerprint.empty() && !self->m_aiBusy) {
                self->SyncAiCatalogAsync();
            }
        }
    }));
}

} // namespace winrt::MImageNew::implementation
