#pragma once
#include <algorithm>
#include <cmath>
#include <optional>

namespace mimage::map {
struct Viewport {
    double south, north, west, east, centerLatitude, centerLongitude;
    bool allLongitudes = false;
};
inline double WrapLongitude(double value) noexcept {
    const double wrapped = std::fmod(value + 180.0, 360.0);
    return (wrapped < 0 ? wrapped + 360.0 : wrapped) - 180.0;
}
inline std::optional<Viewport> NormalizeViewport(
    double south, double north, double west, double east,
    double centerLatitude, double centerLongitude) noexcept {
    if (!std::isfinite(south) || !std::isfinite(north) ||
        !std::isfinite(west) || !std::isfinite(east) ||
        !std::isfinite(centerLatitude) || !std::isfinite(centerLongitude)) return {};
    if (south > north) std::swap(south, north);
    Viewport result{ std::clamp(south, -90.0, 90.0), std::clamp(north, -90.0, 90.0),
        WrapLongitude(west), WrapLongitude(east), std::clamp(centerLatitude, -90.0, 90.0),
        WrapLongitude(centerLongitude), std::abs(east - west) >= 360.0 };
    return result;
}
inline bool Contains(const Viewport& viewport, double latitude, double longitude) noexcept {
    return std::isfinite(latitude) && std::isfinite(longitude) &&
        latitude >= viewport.south && latitude <= viewport.north &&
        longitude >= -180 && longitude <= 180 &&
        (viewport.allLongitudes || (viewport.west <= viewport.east
            ? longitude >= viewport.west && longitude <= viewport.east
            : longitude >= viewport.west || longitude <= viewport.east));
}
inline std::optional<int> TmsRow(int zoom, int x, int y) noexcept {
    if (zoom < 0 || zoom > 30) return {};
    const int side = 1 << zoom;
    if (x < 0 || x >= side || y < 0 || y >= side) return {};
    return side - 1 - y;
}
} // namespace mimage::map
