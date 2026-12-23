#pragma once

#include <algorithm>

namespace mimage::ui {

inline constexpr double SidebarOpenDurationMs = 220.0;
inline constexpr double SidebarCloseDurationMs = 180.0;
inline constexpr double SidebarMinReversalDurationMs = 80.0;
inline constexpr double SidebarMaxOpenRecoilDip = 0.8;
inline constexpr double SidebarOpenRecoilRatio = 0.015;
inline constexpr double SidebarOpenPeakT = 0.72;

inline double InterpolateSidebarSmoothstep(double from, double to, double t) {
    const double clamped = std::clamp(t, 0.0, 1.0);
    return from + (to - from) * clamped * clamped * (3.0 - 2.0 * clamped);
}

inline double ComputeSidebarOpenPeakProgress(double start, double travel) {
    if (!(travel > 0.0)) {
        return 1.0;
    }
    const double recoil = std::clamp(
        (1.0 - start) * SidebarOpenRecoilRatio,
        0.0,
        SidebarMaxOpenRecoilDip / travel);
    return 1.0 + recoil;
}

inline double ComputeSidebarDurationMs(double start, bool opening) {
    const double base = opening ? SidebarOpenDurationMs : SidebarCloseDurationMs;
    const double remaining = std::clamp(opening ? (1.0 - start) : start, 0.0, 1.0);
    return std::max(SidebarMinReversalDurationMs, base * remaining);
}

inline double SampleSidebarProgress(double start, double travel, bool opening, double t) {
    const double clampedT = std::clamp(t, 0.0, 1.0);
    if (!opening) {
        return InterpolateSidebarSmoothstep(start, 0.0, clampedT);
    }
    if (!(travel > 0.0)) {
        return InterpolateSidebarSmoothstep(start, 1.0, clampedT);
    }
    // Keep opening settle ultra-subtle: <= 0.8 DIP and single gentle settle (no multi-bounce).
    const double peak = ComputeSidebarOpenPeakProgress(start, travel);
    if (clampedT < SidebarOpenPeakT) {
        return InterpolateSidebarSmoothstep(start, peak, clampedT / SidebarOpenPeakT);
    }
    return InterpolateSidebarSmoothstep(
        peak,
        1.0,
        (clampedT - SidebarOpenPeakT) / (1.0 - SidebarOpenPeakT));
}

inline double ComputeSidebarClipEdge(double progress, double width, double rail) {
    const double travel = std::max(0.0, width - rail);
    const double visible = std::clamp(progress, 0.0, 1.0);
    if (rail > 0.0) {
        return rail + travel * visible;
    }
    return travel * (1.0 - visible);
}

inline double ComputeSidebarOffsetX(double progress, double travel, double rail) {
    if (rail > 0.0) {
        // Keep the compact 48px icon rail pinned at X=0 so icons never twitch on settle.
        return 0.0;
    }
    return (1.0 - progress) * travel;
}

} // namespace mimage::ui
