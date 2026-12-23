// [主要功能]: 应用程序入口点与生命周期管理头文件
#pragma once

#include "App.xaml.g.h"

namespace winrt::MImageNew::implementation
{
    /// <summary>
    /// App 类是整个应用程序的入口点，负责管理应用程序的生命周期。
    /// 继承自 AppT<App> 以实现 XAML 应用程序框架所需的接口。
    /// </summary>
    struct App : AppT<App>
    {
        /// <summary>
        /// 应用程序的默认构造函数。
        /// 在此初始化全局状态，如日志记录器、异常处理机制等。
        /// </summary>
        App();

        /// <summary>
        /// 当应用程序被最终用户正常启动时调用。
        /// </summary>
        /// <param name="e">关于启动请求和过程的详细信息。</param>
        void OnLaunched(winrt::Microsoft::UI::Xaml::LaunchActivatedEventArgs const&);

    private:
        winrt::Microsoft::UI::Xaml::Window window{ nullptr };
    };
}
