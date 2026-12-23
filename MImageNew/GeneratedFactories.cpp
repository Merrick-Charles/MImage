// [主要功能]: WinRT 工厂类自动生成文件
#include "pch.h"
#include "MainWindow.xaml.h"
#include "Views/ImageGridPage.xaml.h"
#include "Views/PreviewPage.xaml.h"
#include "Views/MapPage.xaml.h"
#include "Views/SettingsPage.xaml.h"

void* winrt_make_MImageNew_ImageGridPage()
{
    return winrt::detach_abi(winrt::make<winrt::MImageNew::factory_implementation::ImageGridPage>());
}

void* winrt_make_MImageNew_MainWindow()
{
    return winrt::detach_abi(winrt::make<winrt::MImageNew::factory_implementation::MainWindow>());
}

void* winrt_make_MImageNew_MapPage()
{
    return winrt::detach_abi(winrt::make<winrt::MImageNew::factory_implementation::MapPage>());
}

void* winrt_make_MImageNew_PreviewPage()
{
    return winrt::detach_abi(winrt::make<winrt::MImageNew::factory_implementation::PreviewPage>());
}

void* winrt_make_MImageNew_SettingsPage()
{
    return winrt::detach_abi(winrt::make<winrt::MImageNew::factory_implementation::SettingsPage>());
}

namespace winrt::MImageNew
{
    ImageGridPage::ImageGridPage() :
        ImageGridPage(winrt::make<MImageNew::implementation::ImageGridPage>())
    {
    }

    MainWindow::MainWindow() :
        MainWindow(winrt::make<MImageNew::implementation::MainWindow>())
    {
    }

    MapPage::MapPage() :
        MapPage(winrt::make<MImageNew::implementation::MapPage>())
    {
    }

    PreviewPage::PreviewPage() :
        PreviewPage(winrt::make<MImageNew::implementation::PreviewPage>())
    {
    }

    SettingsPage::SettingsPage() :
        SettingsPage(winrt::make<MImageNew::implementation::SettingsPage>())
    {
    }
}
