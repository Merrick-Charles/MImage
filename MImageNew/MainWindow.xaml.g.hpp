#pragma once
#include <winrt/Microsoft.UI.Xaml.h>
namespace winrt::MImageNew::implementation {
    template <typename D, typename... I>
    using MainWindow_base = ::winrt::Microsoft::UI::Xaml::WindowT<D, I...>;
}
