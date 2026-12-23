#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <span>
#include <string_view>
#include <vector>

namespace mimage::core::gallery {

struct TileRect {
    size_t index;
    double x, y, width, height;
};

struct RiverOptions {
    double targetHeight = 250;
    double minHeight = 200;
    double maxHeight = 300;
    double gap = 4; // Project spacing; not an asserted Photos resource value.
};

struct RiverLayout {
    std::vector<TileRect> tiles;
    double height = 0;
};

// PhotosManager.dll VirtualRiverLayoutAlgorithm, tokens 0x060021ab/b4-b8:
// floor target height, clamp aspect to [.56,3], preserve gutters while scaling,
// and move the last item to the next row when shrinking is the poorer fit.
// See docs/Photos-layout-timeline-REA-2026-10-23.md for artifact-bound REA evidence.
inline RiverLayout BuildRiverLayout(
    std::span<const double> ratios, double width, RiverOptions options = {}) {
    RiverLayout result;
    if (ratios.empty() || !std::isfinite(width) || width <= 0) return result;

    // Project boundary repairs, not recovered Photos constants: bound hostile
    // dimensions, replace invalid metadata/options, and fit single narrow tiles
    // even when honoring MinHeight would put them outside the container.
    constexpr double MaxDimension = 1.0e9;
    const auto dimension = [=](double value, double fallback) {
        return std::isfinite(value) && value > 0
            ? std::clamp(value, 1.0, MaxDimension) : fallback;
    };
    width = std::min(width, MaxDimension);
    const double target = std::floor(dimension(options.targetHeight, 250));
    const double minimum = std::min(dimension(options.minHeight, 200), target);
    const double maximum = std::max(dimension(options.maxHeight, 300), target);
    const double gap = std::isfinite(options.gap) && options.gap >= 0
        ? std::min(options.gap, width) : 4.0;
    const auto aspect = [&ratios](size_t index) {
        const double value = ratios[index];
        return std::isfinite(value) && value > 0
            ? std::clamp(value, 0.56, 3.0) : 1.0;
    };
    result.tiles.reserve(ratios.size());
    size_t first = 0;
    double y = 0;
    while (first < ratios.size()) {
        size_t end = first;
        double sum = 0;
        double firstPassX = 0;
        do {
            const double tileWidth = aspect(end) * target;
            sum += tileWidth;
            firstPassX += tileWidth + gap;
            ++end;
        } while (end < ratios.size() && firstPassX < width);

        double gutters = static_cast<double>(end - first - 1) * gap;
        double available = std::max(0.0, width - gutters);
        const double rowWidth = sum + gutters;
        double scale = 1;
        const auto scaleUp = [&]() {
            return std::min(available / sum,
                end == ratios.size() ? 1.0 : maximum / target);
        };
        if (rowWidth > width) {
            scale = std::max(available / sum, minimum / target);
            if (end - first > 1) {
                const double lastWidth = aspect(end - 1) * target;
                const double overflow = rowWidth - width;
                if (overflow > lastWidth - overflow || scale * sum > available) {
                    --end;
                    sum -= lastWidth;
                    gutters -= gap;
                    available = std::max(0.0, width - gutters);
                    scale = scaleUp();
                }
            }
        } else if (rowWidth < width) {
            scale = scaleUp();
        }
        scale = std::max(0.0, std::min(scale, available / sum));
        const double scaledHeight = target * scale;
        // Subpixel narrow containers must still have positive, finite bounds.
        const double rowHeight = std::max(std::floor(scaledHeight),
            std::min(1.0, scaledHeight));
        double x = 0;
        for (size_t index = first; index < end; ++index) {
            const double tileWidth = std::min(aspect(index) * target * scale,
                std::max(0.0, width - x));
            result.tiles.push_back({ index, x, y, tileWidth, rowHeight });
            x += tileWidth + gap;
        }
        result.height = y + rowHeight;
        y = result.height + gap;
        first = end;
    }
    return result;
}

inline bool ValidMonthKey(std::string_view key) noexcept {
    if (key.size() != 7 || key[4] != '-') return false;
    for (size_t index = 0; index < key.size(); ++index) {
        if (index != 4 && (key[index] < '0' || key[index] > '9')) return false;
    }
    const bool hasYear = key.substr(0, 4) != "0000";
    const int month = (key[5] - '0') * 10 + key[6] - '0';
    return hasYear && month >= 1 && month <= 12;
}

// Equal fraction intervals map to equal item counts; the inclusive end maps to
// the final item. Empty input has no valid index and returns the sentinel zero.
inline size_t IndexFromFraction(double fraction, size_t count) noexcept {
    if (count == 0 || !std::isfinite(fraction) || fraction <= 0) return 0;
    if (fraction >= 1) return count - 1;
    const double value = fraction * static_cast<double>(count);
    // On x64, double rounds SIZE_MAX upward to 2^64. Check before conversion;
    // that rounded value is outside size_t's range and must never be cast.
    if (value >= static_cast<double>(count - 1)) return count - 1;
    return std::min(static_cast<size_t>(value), count - 1);
}

} // namespace mimage::core::gallery
