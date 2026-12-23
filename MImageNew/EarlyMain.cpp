// [主要功能]: 应用程序极早期初始化（WinMain）逻辑
#include "pch.h"
#include "App.xaml.h"
#include "Core/AiServiceController.h"
#include "Core/AiSyncCoordinator.h"
#include "Core/PhotoManager.h"
#include "Task/TaskQueue.h"

namespace
{
#ifdef _DEBUG
    std::wstring EarlyLogPath()
    {
        wchar_t tempPath[MAX_PATH]{};
        if (GetTempPathW(static_cast<DWORD>(std::size(tempPath)), tempPath) == 0)
        {
            return L"MImage_early_startup.log";
        }
        return std::wstring(tempPath) + L"MImage_early_startup.log";
    }
#endif

    void EarlyLog(std::string const& message)
    {
#ifdef _DEBUG
        auto line = message + "\r\n";
        HANDLE file = CreateFileW(
            EarlyLogPath().c_str(),
            FILE_APPEND_DATA,
            FILE_SHARE_READ | FILE_SHARE_WRITE,
            nullptr,
            OPEN_ALWAYS,
            FILE_ATTRIBUTE_NORMAL,
            nullptr);

        if (file != INVALID_HANDLE_VALUE)
        {
            DWORD written = 0;
            WriteFile(file, line.data(), static_cast<DWORD>(line.size()), &written, nullptr);
            CloseHandle(file);
        }
#endif
        OutputDebugStringA((message + "\n").c_str());
    }

    LONG WINAPI EarlyUnhandledExceptionFilter(EXCEPTION_POINTERS* exceptionInfo)
    {
        auto code = exceptionInfo && exceptionInfo->ExceptionRecord
            ? exceptionInfo->ExceptionRecord->ExceptionCode
            : 0;
        EarlyLog("Unhandled SEH exception before shutdown: 0x" + std::format("{:08X}", code));
        return EXCEPTION_CONTINUE_SEARCH;
    }
}

/// <summary>
/// 应用程序早期的原生入口点 (WinMain)。
/// 负责在 C++ WinRT 框架初始化前捕捉异常，并拉起 XAML 应用实例。
/// </summary>
int __stdcall wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    SetUnhandledExceptionFilter(EarlyUnhandledExceptionFilter);
    EarlyLog("wWinMain begin");

    winrt::init_apartment(winrt::apartment_type::single_threaded);
    EarlyLog("init_apartment end");

    struct ShutdownGuard
    {
        ~ShutdownGuard()
        {
            auto& photoManager = mimage::core::PhotoManager::Instance();
            photoManager.CancelThumbnailWorkForShutdown();
            photoManager.StopLibraryWatchers();
            mimage::task::TaskQueue::ShutdownIfInitialized(true);
            mimage::core::AiSyncCoordinator::Instance().Stop();
            mimage::core::AiServiceController::Instance().Stop();
        }
    } shutdownGuard;

    try
    {
        ::winrt::Microsoft::UI::Xaml::Application::Start(
            [](auto&&)
            {
                EarlyLog("Application::Start callback begin");
                ::winrt::make<::winrt::MImageNew::implementation::App>();
                EarlyLog("Application::Start callback end");
            });
    }
    catch (const winrt::hresult_error& ex)
    {
        EarlyLog(
            "Application::Start hresult_error code=0x" +
            std::format("{:08X}", static_cast<uint32_t>(ex.code())) +
            " message=\"" + winrt::to_string(ex.message()) + "\"");
        return static_cast<int>(ex.code());
    }
    catch (const std::exception& ex)
    {
        EarlyLog(std::string("Application::Start std::exception message=\"") + ex.what() + "\"");
        return -1;
    }
    catch (...)
    {
        EarlyLog("Application::Start unknown exception");
        return -1;
    }

    EarlyLog("wWinMain end");
    return 0;
}
