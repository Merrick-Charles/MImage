#pragma once

#include <chrono>
#include <initializer_list>
#include <winrt/Microsoft.UI.Composition.h>
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Microsoft.UI.Xaml.Controls.Primitives.h>
#include <winrt/Microsoft.UI.Xaml.Hosting.h>
#include <winrt/Windows.UI.ViewManagement.h>

namespace mimage::ui {

inline bool MotionEnabled() noexcept {
    try {
        return winrt::Windows::UI::ViewManagement::UISettings().AnimationsEnabled();
    } catch (...) {
        return false;
    }
}

// Only bind persistent toolbar controls, never virtualized photo tiles.
inline void BindToolbarFeedback(std::initializer_list<winrt::Microsoft::UI::Xaml::Controls::Button> buttons) {
    using namespace winrt::Microsoft::UI::Xaml;
    using winrt::Windows::Foundation::Numerics::float3;
    for (auto const& button : buttons) {
        button.RegisterPropertyChangedCallback(Controls::Primitives::ButtonBase::IsPressedProperty(),
            [](DependencyObject const& sender, DependencyProperty const&) {
                try {
                    auto control = sender.as<Controls::Button>();
                    auto visual = Hosting::ElementCompositionPreview::GetElementVisual(control);
                    if (!MotionEnabled()) {
                        visual.StopAnimation(L"Scale");
                        visual.Scale({1, 1, 1});
                        return;
                    }
                    const float scale = control.IsPressed() ? 0.97f : 1.0f;
                    visual.CenterPoint({static_cast<float>(control.ActualWidth() / 2),
                                        static_cast<float>(control.ActualHeight() / 2), 0});
                    auto press = visual.Compositor().CreateVector3KeyFrameAnimation();
                    press.InsertKeyFrame(1, float3{scale, scale, 1});
                    press.Duration(std::chrono::milliseconds(80));
                    visual.StartAnimation(L"Scale", press);
                } catch (winrt::hresult_error const&) {}
            });
    }
}

inline void FadeIn(winrt::Microsoft::UI::Xaml::UIElement const& element, int durationMs, float offsetY = 0) {
    if (!element || !MotionEnabled()) return;
    try {
        using winrt::Microsoft::UI::Xaml::Hosting::ElementCompositionPreview;
        auto visual = ElementCompositionPreview::GetElementVisual(element);
        auto compositor = visual.Compositor();
        auto easing = compositor.CreateCubicBezierEasingFunction({0.22f, 1}, {0.36f, 1});
        auto fade = compositor.CreateScalarKeyFrameAnimation();
        fade.InsertKeyFrame(0, 0);
        fade.InsertKeyFrame(1, 1, easing);
        fade.Duration(std::chrono::milliseconds(durationMs));
        visual.StartAnimation(L"Opacity", fade);
        if (offsetY != 0) {
            ElementCompositionPreview::SetIsTranslationEnabled(element, true);
            auto lift = compositor.CreateVector3KeyFrameAnimation();
            lift.InsertKeyFrame(0, {0, offsetY, 0});
            lift.InsertKeyFrame(1, {0, 0, 0}, easing);
            lift.Duration(fade.Duration());
            visual.Properties().StartAnimation(L"Translation", lift);
        }
    } catch (winrt::hresult_error const&) {}
}

} // namespace mimage::ui
