#pragma once
#include "GalleryGeometry.h"
#include <cstdint>
#include <string>

namespace mimage::core::timeline {

inline bool ContainsIndex(int target, int first, size_t count) noexcept {
    return target >= first && first >= 0 &&
        static_cast<uint64_t>(target - first) < count;
}

// Estimated global offsets are not proof that a realized tile is visible.
// In particular, a sparse month may contain only one item, not a 96-item page.
inline bool NeedsWindowLoad(int target, int first, size_t count, bool hasVisibleTile) noexcept {
    return target >= 0 && !hasVisibleTile && !ContainsIndex(target, first, count);
}

struct WindowRange { int first = 0, count = 0; };

// Prefix loading overlaps the current window so an existing photo can retain
// its viewport coordinate. Sparse month boundaries must not truncate this read.
inline WindowRange PreviousWindow(int first, int total, int pageSize = 96) noexcept {
    if (first <= 0 || first >= total || pageSize <= 0) return {};
    const int start = std::max(0, first - pageSize);
    return {start, static_cast<int>(std::min<int64_t>(total - start, int64_t(pageSize) * 2))};
}

inline bool NeedsPreviousWindow(int first, double firstTileTop, double viewport, bool movingUp) noexcept {
    if (!movingUp || first <= 0 || !std::isfinite(firstTileTop) || viewport <= 0) return false;
    const double margin = std::max(900.0, viewport * 1.5);
    return firstTileTop > -margin && firstTileTop < viewport + margin;
}

// Keep the same content point at the same screen coordinate after reflow.
inline double PreserveViewportOffset(double offset, double newTop, double oldTop, double maximum) noexcept {
    return std::clamp(offset + newTop - oldTop, 0.0, std::max(0.0, maximum));
}

inline bool TargetVisible(double top, double height, double viewport) noexcept {
    if (!std::isfinite(top) || !std::isfinite(height) || !std::isfinite(viewport) ||
        height <= 0 || viewport <= 0) return false;
    constexpr double tolerance = 0.75; // Float XAML coordinates at large extents.
    return height > viewport ? top < viewport && top + height > 0 :
        top >= -tolerance && top + height <= viewport + tolerance;
}

enum class ReachResult { Pending, Reached, Exhausted };

// Photos GalleryScrollerTask/TargetReachVerifier: cancel the old target, wait
// for realization and visible bounds, and bound confirmation to 12 attempts.
struct TargetReach {
    static constexpr int MaxAttempts = 12;
    static constexpr int IntervalMs = 100;
    int index = -1;
    uint64_t generation = 0;
    uint64_t version = 0;
    int attempts = 0;
    bool Active() const noexcept { return index >= 0; }
    void Cancel() noexcept { ++version; index = -1; attempts = 0; }
    void Begin(int target, uint64_t epoch) noexcept {
        ++version; index = target; generation = epoch; attempts = 0;
    }
    ReachResult Observe(bool realized, double top, double height, double viewport) noexcept {
        if (!Active()) return ReachResult::Exhausted;
        ++attempts;
        if (realized && TargetVisible(top, height, viewport)) {
            Cancel();
            return ReachResult::Reached;
        }
        if (attempts >= MaxAttempts) {
            Cancel();
            return ReachResult::Exhausted;
        }
        return ReachResult::Pending;
    }
};

struct DateBucket { std::string key; int first, end; };
struct Element {
    std::string text, secondary;
    int index = 0;
    double position = 0, top = 0, bottom = 0;
    bool label = false;
};

// Recovered TimelineLayout 0x06000096/9c, iterator 0x06000256 and distance
// filter 0x06000249-24b. See Photos-Timeline-Labels-REA-2026-10-24.md.
inline std::vector<Element> BuildElements(std::span<const DateBucket> buckets,
    int count, double trackHeight, double labelHeight, bool ascending) {
    std::vector<Element> elements;
    if (count <= 0 || buckets.empty() || !std::isfinite(trackHeight) ||
        !std::isfinite(labelHeight) || labelHeight <= 0) return elements;
    // Project guard for a hidden/tiny canvas; do not create negative positions.
    const int pixels = static_cast<int>(std::clamp(trackHeight, 0.0, 16384.0));
    if (pixels < labelHeight) return elements;
    struct Sample { std::string primary, secondary; int index; };
    std::vector<Sample> samples;
    samples.reserve(pixels);
    size_t bucket = 0;
    for (int pixel = 0; pixel < pixels; ++pixel) {
        // Label sampling uses first, NOT pointer mapping's upper/lower half.
        const int index = pixel == pixels - 1 ? count - 1 :
            std::clamp(static_cast<int>(pixel * (static_cast<double>(count) / trackHeight)), 0, count - 1);
        while (bucket + 1 < buckets.size() && index >= buckets[bucket].end) ++bucket;
        const auto& key = buckets[bucket].key;
        samples.push_back({gallery::ValidMonthKey(key) ? key.substr(0,4) : "未知", key, index});
    }
    auto add = [&](int position, const Sample& sample, bool label) {
        const double height = label ? labelHeight : 3.0;
        const double top = ascending ? std::min<double>(position, pixels - height) :
            std::max<double>(position - height, 0);
        elements.push_back({sample.primary, sample.secondary, sample.index,
            static_cast<double>(position), top, top + height, label});
    };
    if (ascending) add(0, samples.front(), true);
    for (int pixel = 0; pixel + 1 < pixels; ++pixel) {
        const auto& current = samples[pixel];
        const auto& next = samples[pixel + 1];
        if (current.primary != next.primary)
            add(ascending ? pixel + 1 : pixel, ascending ? next : current, true);
        else if (current.secondary != next.secondary)
            add(ascending ? pixel + 1 : pixel, current, false);
    }
    if (!ascending) add(pixels - 1, samples.back(), true);
    if (ascending) std::reverse(elements.begin(), elements.end());
    if (elements.size() < 2) return elements;
    auto distance = [ascending](const Element& a, const Element& b) {
        return ascending ? std::abs(a.bottom - b.top) : std::abs(a.top - b.bottom);
    };
    // Additional project guard: Photos uses an absolute edge distance. When
    // accessibility text is taller than 12 DIP it can accept overlapping spans.
    // Require the signed gap as well, retaining its order and label priority.
    auto respects = [&](const Element& candidate, const Element& previous) {
        const double gap = ascending ? previous.top - candidate.bottom : candidate.top - previous.bottom;
        return distance(candidate, previous) >= 12 && gap >= 12;
    };
    std::vector<Element> filtered;
    const auto& last = elements.back();
    if (respects(last, elements.front())) filtered.push_back(elements.front());
    for (size_t index = 1; index < elements.size(); ++index) {
        const auto& candidate = elements[index];
        if (index + 1 < elements.size() && !respects(last, candidate)) continue;
        if (filtered.empty() || respects(candidate, filtered.back())) {
            filtered.push_back(candidate);
        } else if (candidate.label && !filtered.back().label) {
            filtered.pop_back();
            if (filtered.empty() || respects(candidate, filtered.back()))
                filtered.push_back(candidate);
        }
    }
    return filtered;
}

} // namespace mimage::core::timeline
