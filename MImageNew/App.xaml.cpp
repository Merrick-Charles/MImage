// [主要功能]: 应用程序入口点与生命周期管理实现
#include "pch.h"
#include "Core/Localization.h"
#include "App.xaml.h"
#include "MainWindow.xaml.h"
#include "Core/DiagnosticLog.h"
#include "Core/AppSettings.h"
#include "Core/AiPreferences.h"
#include "Core/AiServiceController.h"
#include "Core/AiSyncCoordinator.h"
#include "Core/PhotoManager.h"
#include "Data/Database.h"

using namespace winrt;
using namespace winrt::Microsoft::UI::Xaml;

using mimage::i18n::Tr;

namespace winrt::MImageNew::implementation
{
    namespace {
        winrt::fire_and_forget StartAiOnLaunch() {
            co_await winrt::resume_background();
            try {
                auto& controller = mimage::core::AiServiceController::Instance();
                controller.EnsureStarted(
                    mimage::core::AiServiceController::Discover(
                        {}, mimage::core::AiPreferences::GetAiDeviceUtf8()));
                mimage::core::AiSyncCoordinator::Instance().EnqueueFullDeltaSyncAsync();
            } catch (const std::exception& ex) {
                mimage::core::DiagnosticLog::Write("AI", std::string("automatic startup failed: ") + ex.what());
            } catch (...) {
                mimage::core::DiagnosticLog::Write("AI", "automatic startup failed");
            }
        }

#ifdef _DEBUG
        std::wstring StartupLogPath()
        {
            wchar_t tempPath[MAX_PATH]{};
            if (GetTempPathW(static_cast<DWORD>(std::size(tempPath)), tempPath) == 0) {
                return L"MImage_startup_debug.log";
            }
            return std::wstring(tempPath) + L"MImage_startup_debug.log";
        }
#endif

        void StartupDebugLog(const std::string& message)
        {
#ifdef _DEBUG
            auto line = message + "\r\n";
            HANDLE file = CreateFileW(
                StartupLogPath().c_str(),
                FILE_APPEND_DATA,
                FILE_SHARE_READ | FILE_SHARE_WRITE,
                nullptr,
                OPEN_ALWAYS,
                FILE_ATTRIBUTE_NORMAL,
                nullptr);
            if (file != INVALID_HANDLE_VALUE) {
                DWORD written = 0;
                WriteFile(file, line.data(), static_cast<DWORD>(line.size()), &written, nullptr);
                CloseHandle(file);
            }
#endif
            OutputDebugStringA((message + "\n").c_str());
        }
    }

    namespace
    {
#ifdef _DEBUG
        std::wstring UnhandledExceptionLogPath()
        {
            wchar_t tempPath[MAX_PATH]{};
            if (GetTempPathW(static_cast<DWORD>(std::size(tempPath)), tempPath) == 0)
            {
                return L"MImage_unhandled_exception.log";
            }
            return std::wstring(tempPath) + L"MImage_unhandled_exception.log";
        }
#endif

        void WriteUnhandledExceptionLog(winrt::hstring const& message)
        {
#ifdef _DEBUG
            std::ofstream log(fs::path(UnhandledExceptionLogPath()), std::ios::app);
            if (log)
            {
                log << winrt::to_string(message) << "\n";
            }
#endif
            OutputDebugStringA(("MImage unhandled exception: " + winrt::to_string(message) + "\n").c_str());
        }
    }

    /// <summary>
    /// 应用程序默认构造函数的实现。
    /// 在这里记录应用启动日志，并注册全局未处理异常的处理程序，以便在崩溃时保存现场信息。
    /// </summary>
    App::App()
    {
        mimage::core::DiagnosticLog::Write("APP", "application constructor begin");
        StartupDebugLog("App::App begin");
        UnhandledException([](IInspectable const&, UnhandledExceptionEventArgs const& e)
        {
            WriteUnhandledExceptionLog(e.Message());
            mimage::core::DiagnosticLog::Write(
                "APP",
                "unhandled exception message=" + winrt::to_string(e.Message()),
                true);
            e.Handled(true);
        });
        StartupDebugLog("App::App end");
        mimage::core::DiagnosticLog::Write("APP", "application constructor end");
    }

    /// <summary>
    /// 当应用程序启动时触发此方法。
    /// 主要职责包括：初始化核心服务（如 PhotoManager，执行数据库初始化和后台扫描），
    /// 创建主窗口 (MainWindow) 实例并将其激活显示。
    /// </summary>
    /// <param name="e">启动事件参数。</param>
    void App::OnLaunched([[maybe_unused]] LaunchActivatedEventArgs const& e)
    {
        StartupDebugLog("App::OnLaunched begin");

        mimage::core::AppSettings::ApplyLanguage(mimage::core::AppSettings::GetLanguage());

        // Initialize PhotoManager (DB, thumbnails, scanning)
        StartupDebugLog("PhotoManager::Initialize begin");
        auto& photoManager = mimage::core::PhotoManager::Instance();
        bool initialized = photoManager.Initialize();
        mimage::core::DiagnosticLog::Write(
            "APP",
            "photo manager initialize result=" + std::string(initialized ? "ok" : "failed"));
        StartupDebugLog("PhotoManager::Initialize end");

        if (!initialized) {
            std::string lastErr;
            try {
                lastErr = mimage::data::Database::Instance().GetLastError();
            } catch (...) {
                lastErr = "Unknown database error";
            }
            std::wstring message = Tr(L"照片库初始化失败，请检查数据库及诊断日志。\n", L"Could not initialize the photo library. Check the database and diagnostic logs.\n");
            if (!lastErr.empty()) {
                message += winrt::to_hstring(lastErr).c_str();
            }
            MessageBoxW(nullptr, message.c_str(), L"MImageNew", MB_OK | MB_ICONERROR);
            Exit();
            return;
        }

        StartupDebugLog("MainWindow create begin");
        window = make<MainWindow>();
        StartupDebugLog("MainWindow create end");

        StartupDebugLog("Window activate begin");
        window.Activate();
        StartupDebugLog("Window activate end");
        if (mimage::core::AppSettings::GetAiAutoStart()) StartAiOnLaunch();
    }
}
