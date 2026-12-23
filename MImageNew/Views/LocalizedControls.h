#pragma once
#include <winrt/Microsoft.UI.Xaml.Controls.h>

namespace mimage::ui {

// WinUI can keep the old string in the closed selection box after changing
// ComboBoxItem.Content. Call with selection handlers suppressed by the page.
inline void RefreshSelectionText(winrt::Microsoft::UI::Xaml::Controls::ComboBox const& box) {
    const auto index = box.SelectedIndex();
    if (index >= 0) {
        box.SelectedIndex(-1);
        box.SelectedIndex(index);
    }
}

} // namespace mimage::ui
