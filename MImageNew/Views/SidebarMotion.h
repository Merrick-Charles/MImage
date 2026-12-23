#pragma once

#include "Core/SidebarMotionCurve.h"
#include "InteractionMotion.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <functional>
#include <memory>

namespace mimage::ui {

// Keep the panel at its full layout width and animate clip + translation
// strictly on the GPU Composition thread, avoiding UI-thread per-frame callbacks.
class SidebarMotion {
    using Clock = std::chrono::steady_clock;
    struct State {
        uint64_t generation{};
        Clock::time_point started{};
        double startProgress{};
        double travel{};
        double durationMs{};
        bool opening{};
        bool active{ false };
        winrt::Microsoft::UI::Composition::CompositionScopedBatch activeBatch{ nullptr };
    };
    std::shared_ptr<State> m_state = std::make_shared<State>();

public:
    void Play(winrt::Microsoft::UI::Xaml::FrameworkElement const& panel,
              winrt::Microsoft::UI::Xaml::UIElement const& content,
              bool opening, double rail = 0, std::function<void()> settled = {}) {
        using namespace winrt::Microsoft::UI::Xaml;
        using namespace winrt::Microsoft::UI::Composition;
        using Hosting::ElementCompositionPreview;

        const double width = panel.Width();
        const double travel = width - rail;
        double start = opening ? 0.0 : 1.0;
        if (m_state->active && m_state->durationMs > 0.0) {
            const auto elapsed = std::chrono::duration<double, std::milli>(
                Clock::now() - m_state->started).count();
            const double t = std::clamp(elapsed / m_state->durationMs, 0.0, 1.0);
            start = SampleSidebarProgress(m_state->startProgress, m_state->travel, m_state->opening, t);
        }
        const uint64_t gen = ++m_state->generation;
        m_state->activeBatch = nullptr;

        auto finish = [panel, content, opening, rail, settled] {
            if (!opening && !rail) panel.Visibility(Visibility::Collapsed);
            if (settled) settled();
            panel.IsHitTestVisible(true);
            try {
                ElementCompositionPreview::GetElementVisual(panel).Clip(nullptr);
                if (content && rail <= 0.0) {
                    ElementCompositionPreview::SetIsTranslationEnabled(content, true);
                    auto contentProps = ElementCompositionPreview::GetElementVisual(content).Properties();
                    contentProps.StopAnimation(L"Translation");
                    contentProps.InsertVector3(L"Translation", { 0.0f, 0.0f, 0.0f });
                }
            } catch (winrt::hresult_error const&) {}
        };

        panel.Visibility(Visibility::Visible);
        if (!MotionEnabled() || !(travel > 0.0) || !content) {
            m_state->active = false;
            finish();
            return;
        }

        try {
            panel.IsHitTestVisible(opening);
            auto panelVisual = ElementCompositionPreview::GetElementVisual(panel);
            auto compositor = panelVisual.Compositor();

            auto mask = compositor.CreateRectangleClip();
            mask.Top(0.0f);
            mask.Bottom(static_cast<float>(panel.ActualHeight() > 0.0 ? panel.ActualHeight() : 16384.0));
            const float startClip = static_cast<float>(ComputeSidebarClipEdge(start, width, rail));
            const float endClip = static_cast<float>(ComputeSidebarClipEdge(opening ? 1.0 : 0.0, width, rail));
            if (rail > 0.0) {
                mask.Left(0.0f);
                mask.Right(startClip);
            } else {
                mask.Left(startClip);
                mask.Right(static_cast<float>(width));
            }
            // Keep clip bottom dynamically bound to panel visual height on the GPU.
            auto bottomExpr = compositor.CreateExpressionAnimation(L"visual.Size.Y");
            bottomExpr.SetReferenceParameter(L"visual", panelVisual);
            mask.StartAnimation(L"Bottom", bottomExpr);
            panelVisual.Clip(mask);

            const double durationMs = ComputeSidebarDurationMs(start, opening);
            const auto duration = std::chrono::milliseconds(
                static_cast<int64_t>(std::llround(durationMs)));
            auto easeOut = compositor.CreateCubicBezierEasingFunction({ 0.16f, 1.0f }, { 0.30f, 1.0f });
            auto settleEase = compositor.CreateCubicBezierEasingFunction({ 0.33f, 0.0f }, { 0.67f, 1.0f });

            auto clipAnim = compositor.CreateScalarKeyFrameAnimation();
            clipAnim.InsertKeyFrame(0.0f, startClip);
            clipAnim.InsertKeyFrame(1.0f, endClip, easeOut);
            clipAnim.Duration(duration);

            Vector3KeyFrameAnimation translateAnim{ nullptr };
            CompositionPropertySet contentProps{ nullptr };
            if (rail <= 0.0) {
                ElementCompositionPreview::SetIsTranslationEnabled(content, true);
                contentProps = ElementCompositionPreview::GetElementVisual(content).Properties();
                contentProps.StopAnimation(L"Translation");
                const float startX = static_cast<float>(ComputeSidebarOffsetX(start, travel, rail));
                const float endX = static_cast<float>(ComputeSidebarOffsetX(opening ? 1.0 : 0.0, travel, rail));
                contentProps.InsertVector3(L"Translation", { startX, 0.0f, 0.0f });
                translateAnim = compositor.CreateVector3KeyFrameAnimation();
                translateAnim.InsertKeyFrame(0.0f, { startX, 0.0f, 0.0f });
                if (opening) {
                    const double peakProgress = ComputeSidebarOpenPeakProgress(start, travel);
                    if (peakProgress > 1.0) {
                        const float peakX = static_cast<float>(ComputeSidebarOffsetX(peakProgress, travel, rail));
                        translateAnim.InsertKeyFrame(static_cast<float>(SidebarOpenPeakT), { peakX, 0.0f, 0.0f }, easeOut);
                        translateAnim.InsertKeyFrame(1.0f, { endX, 0.0f, 0.0f }, settleEase);
                    } else {
                        translateAnim.InsertKeyFrame(1.0f, { endX, 0.0f, 0.0f }, easeOut);
                    }
                } else {
                    translateAnim.InsertKeyFrame(1.0f, { endX, 0.0f, 0.0f }, easeOut);
                }
                translateAnim.Duration(duration);
            }

            m_state->started = Clock::now();
            m_state->startProgress = start;
            m_state->travel = travel;
            m_state->durationMs = durationMs;
            m_state->opening = opening;
            m_state->active = true;

            auto batch = compositor.CreateScopedBatch(CompositionBatchTypes::Animation);
            try {
                mask.StartAnimation(rail > 0.0 ? L"Right" : L"Left", clipAnim);
                if (translateAnim && contentProps) {
                    contentProps.StartAnimation(L"Translation", translateAnim);
                }
            } catch (...) {
                batch.End();
                throw;
            }
            m_state->activeBatch = batch;
            batch.Completed([weakState = std::weak_ptr<State>(m_state), gen, finish](auto const&, auto const&) {
                auto state = weakState.lock();
                if (!state || state->generation != gen) return;
                state->active = false;
                state->activeBatch = nullptr;
                finish();
            });
            batch.End();
        } catch (winrt::hresult_error const&) {
            m_state->active = false;
            m_state->activeBatch = nullptr;
            finish();
        }
    }
};

} // namespace mimage::ui
