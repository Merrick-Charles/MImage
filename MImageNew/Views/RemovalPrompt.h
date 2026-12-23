#pragma once
#include <cstdint>
#include <functional>
#include <vector>
#include <winrt/Microsoft.UI.Xaml.Controls.h>

namespace winrt::MImageNew::implementation {
winrt::Microsoft::UI::Xaml::Controls::StackPanel RemovalNoticeHost();
uint64_t RemovalRevision();
void ClearRemovalNotices();
void RequestRemoval(winrt::Microsoft::UI::Xaml::FrameworkElement const& anchor,
                    std::vector<int64_t> ids, int64_t albumId,
                    std::function<void(bool undo)> changed);
}
