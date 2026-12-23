#pragma once
#include <algorithm>
#include <cmath>

namespace mimage::core {
enum class ThumbnailBand { Outside, Near, Visible };

inline ThumbnailBand ClassifyThumbnail(double top, double height, double viewportHeight) {
    if (!std::isfinite(top) || !std::isfinite(height) ||
        !std::isfinite(viewportHeight) || height <= 0 || viewportHeight <= 0) {
        return ThumbnailBand::Outside;
    }
    const double bottom = top + height;
    if (bottom > 0 && top < viewportHeight) return ThumbnailBand::Visible;
    const double expansion = std::max(200.0, viewportHeight * 0.75);
    if (bottom > -expansion && top < viewportHeight + expansion) return ThumbnailBand::Near;
    return ThumbnailBand::Outside;
}
} // namespace mimage::core
