#pragma once
#include <winrt/Microsoft.UI.Xaml.Controls.h>
namespace winrt::MImageNew::implementation {
    template <typename D, typename... I>
    using ImageGridPage_base = ::winrt::Microsoft::UI::Xaml::Controls::PageT<D, I...>;
}
