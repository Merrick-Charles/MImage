// [主要功能]: 运行时按视觉子树 ActualTheme 查找全局 ThemeDictionaries 画刷及切换按钮高对比辅助方法
#pragma once

#include <winrt/Microsoft.UI.Xaml.h>
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Microsoft.UI.Xaml.Media.h>
#include <winrt/Windows.Foundation.Collections.h>

namespace mimage::ui {

inline bool IsDarkTheme(winrt::Microsoft::UI::Xaml::FrameworkElement const& scope) {
    using winrt::Microsoft::UI::Xaml::Application;
    using winrt::Microsoft::UI::Xaml::ApplicationTheme;
    using winrt::Microsoft::UI::Xaml::ElementTheme;

    if (scope) {
        const auto theme = scope.ActualTheme();
        if (theme == ElementTheme::Light) {
            return false;
        }
        if (theme == ElementTheme::Dark) {
            return true;
        }
    }
    try {
        return Application::Current().RequestedTheme() != ApplicationTheme::Light;
    } catch (...) {
        return true;
    }
}

inline winrt::Microsoft::UI::Xaml::Media::Brush LookupThemeBrush(
    winrt::Microsoft::UI::Xaml::FrameworkElement const& scope,
    wchar_t const* key) {
    using winrt::Microsoft::UI::Xaml::Application;
    using winrt::Microsoft::UI::Xaml::ResourceDictionary;
    using winrt::Microsoft::UI::Xaml::Media::Brush;

    try {
        auto resources = Application::Current().Resources();
        if (auto dicts = resources.ThemeDictionaries()) {
            const auto themeKey = winrt::box_value(IsDarkTheme(scope) ? L"Default" : L"Light");
            if (auto rawDict = dicts.TryLookup(themeKey)) {
                if (auto dict = rawDict.try_as<ResourceDictionary>()) {
                    if (auto brush = dict.TryLookup(winrt::box_value(key)).try_as<Brush>()) {
                        return brush;
                    }
                }
            }
        }
        if (auto fallback = resources.TryLookup(winrt::box_value(key)).try_as<Brush>()) {
            return fallback;
        }
    } catch (...) {
    }
    return nullptr;
}

inline void ApplyThemeAccentButtonState(
    winrt::Microsoft::UI::Xaml::FrameworkElement const& scope,
    winrt::Microsoft::UI::Xaml::Controls::Button const& btn,
    bool active, bool neutral = false) {
    using winrt::Microsoft::UI::Xaml::Controls::Control;

    if (!btn) {
        return;
    }
    if (!active) {
        btn.ClearValue(Control::BackgroundProperty());
        btn.ClearValue(Control::BorderBrushProperty());
        btn.ClearValue(Control::ForegroundProperty());
        return;
    }
    if (neutral) {
        btn.Background(LookupThemeBrush(scope, L"EagleActiveBackgroundBrush"));
        btn.Foreground(LookupThemeBrush(scope, L"EagleTextPrimaryBrush"));
        btn.BorderBrush(LookupThemeBrush(scope, L"EagleBorderSubtleBrush"));
        return;
    }
    if (auto bg = LookupThemeBrush(scope, L"EagleSelectedBackgroundBrush")) {
        btn.Background(bg);
    }
    if (auto accent = LookupThemeBrush(scope, L"EaglePrimaryAccentBrush")) {
        btn.BorderBrush(accent);
        btn.Foreground(accent);
    }
}

} // namespace mimage::ui
