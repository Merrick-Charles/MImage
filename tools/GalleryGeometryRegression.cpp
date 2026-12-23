#include "Core/GalleryGeometry.h"
#include <array>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <random>
#include <string>

using namespace mimage::core::gallery;
namespace {
    size_t checks = 0;
    void Check(bool condition, const char* message) {
        ++checks;
        if (!condition) {
            std::cerr << "FAIL: " << message << '\n';
            std::exit(1);
        }
    }
    bool Near(double left, double right) {
        return std::abs(left - right) <= 1.0e-8 * std::max({ 1.0, left, right });
    }
    void CheckBounds(const RiverLayout& layout, size_t count, double width) {
        Check(layout.tiles.size() == count, "one rect per input item");
        Check(std::isfinite(layout.height) && layout.height >= 0, "finite extent");
        for (size_t index = 0; index < layout.tiles.size(); ++index) {
            const auto& tile = layout.tiles[index];
            Check(tile.index == index, "input order preserved");
            Check(std::isfinite(tile.x) && std::isfinite(tile.y) &&
                std::isfinite(tile.width) && std::isfinite(tile.height), "finite tile");
            Check(tile.x >= 0 && tile.y >= 0 && tile.width >= 0 && tile.height >= 0,
                "nonnegative tile");
            Check(tile.x + tile.width <= width + std::max(1.0, width) * 1.0e-8,
                "tile fits horizontal extent");
            Check(tile.y + tile.height <= layout.height, "tile fits vertical extent");
            if (index != 0) {
                const auto& previous = layout.tiles[index - 1];
                Check(tile.y >= previous.y, "row order monotonic");
                Check(tile.y == previous.y ? tile.x >= previous.x + previous.width
                    : tile.y >= previous.y + previous.height, "tiles do not overlap");
            }
        }
    }
}

int main() {
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double infinity = std::numeric_limits<double>::infinity();
    const std::array squares{ 1.0, 1.0, 1.0, 1.0, 1.0 };
    Check(BuildRiverLayout({}, 1000).tiles.empty(), "empty layout");
    for (double width : { 0.0, -1.0, nan, infinity, -infinity }) {
        const auto invalid = BuildRiverLayout(squares, width);
        Check(invalid.tiles.empty() && invalid.height == 0, "invalid width is empty");
    }

    // Golden values are independently worked from recovered Photos CIL, not
    // comparisons to another copy of the implementation.
    auto layout = BuildRiverLayout(squares, 1000);
    CheckBounds(layout, squares.size(), 1000);
    Check(Near(layout.tiles[0].width, 247) && layout.tiles[0].height == 247,
        "four-square row scales down to 247");
    Check(Near(layout.tiles[3].x, 753) && Near(layout.tiles[3].width, 247),
        "fixed four DIP gutters fill first row");
    Check(layout.tiles[4].y == 251 && layout.tiles[4].width == 250 && layout.height == 501,
        "last row never upscales and extent excludes trailing gap");

    layout = BuildRiverLayout(std::span(squares).first(4), 800);
    CheckBounds(layout, 4, 800);
    Check(Near(layout.tiles[0].width, 264) && layout.tiles[0].height == 264 &&
        layout.tiles[3].y == 268, "overflow moves last tile and grows remaining row");
    layout = BuildRiverLayout(std::span(squares).first(3), 600);
    Check(Near(layout.tiles[0].width, 298) && layout.tiles[0].height == 298 &&
        layout.tiles[2].y == 302, "minimum-height violation moves last tile");
    layout = BuildRiverLayout(std::span(squares).first(3), 508);
    Check(Near(layout.tiles[0].width, 252) && layout.tiles[2].y == 256,
        "first pass includes trailing gutter in stopping test");
    layout = BuildRiverLayout(std::span(squares).first(2), 504);
    Check(layout.tiles[0].width == 250 && layout.tiles[0].height == 250,
        "exact width preserves target height");

    const std::array portrait{ 0.1 };
    layout = BuildRiverLayout(portrait, 1000);
    Check(Near(layout.tiles[0].width, 140), "aspect lower clamp .56");
    const std::array panorama{ 100.0 };
    layout = BuildRiverLayout(panorama, 1000);
    Check(layout.tiles[0].width == 750, "aspect upper clamp three");
    layout = BuildRiverLayout(std::span(squares).first(1), 10);
    CheckBounds(layout, 1, 10);
    Check(layout.tiles[0].width == 10 && layout.tiles[0].height == 10,
        "narrow singleton fits despite Photos minimum height");
    layout = BuildRiverLayout(std::span(squares).first(1), 1000,
        RiverOptions{ 250.9, 200, 300, 4 });
    Check(layout.tiles[0].width == 250 && layout.tiles[0].height == 250,
        "target is floored before widths are calculated");
    layout = BuildRiverLayout(std::span(squares).first(3), 620,
        RiverOptions{ 250, 200, 260, 4 });
    Check(layout.tiles[0].width == 260 && layout.tiles[0].height == 260,
        "non-final growth obeys maximum height");

    const std::array broken{ nan, infinity, -infinity, 0.0, -3.0 };
    for (double width : { 1.0e-300, 0.1, 1.0, 3.0, 204.0, 5000.0, 1.0e300 }) {
        for (RiverOptions options : { RiverOptions{}, RiverOptions{ nan, infinity, -1, nan },
            RiverOptions{ 1.0e300, 1.0e300, 1.0e300, 1.0e300 },
            RiverOptions{ 0, 0, 0, -1 } }) {
            CheckBounds(BuildRiverLayout(broken, width, options), broken.size(),
                std::min(width, 1.0e9));
        }
    }
    std::mt19937_64 random(0x50484f544f53ULL);
    std::uniform_real_distribution<double> aspect(0.01, 8.0);
    std::uniform_real_distribution<double> widths(0.1, 5000.0);
    for (size_t iteration = 0; iteration < 2000; ++iteration) {
        std::vector<double> ratios(static_cast<size_t>(random() % 250));
        for (double& ratio : ratios) ratio = aspect(random);
        const double width = widths(random);
        CheckBounds(BuildRiverLayout(ratios, width), ratios.size(), width);
    }

    for (const char* month : { "0001-01", "2013-06", "2000-02", "9999-12" })
        Check(ValidMonthKey(month), "valid Gregorian month");
    for (const char* month : { "", "0000-01", "2026-00", "2026-13", "2026-1", "026-01",
        "10000-01", "2026-10-01", "2026:10", "abcd-ef", "+026-10", "2026-10 " })
        Check(!ValidMonthKey(month), "invalid month rejected");
    Check(IndexFromFraction(1, 0) == 0 && IndexFromFraction(0.5, 1) == 0, "zero/one index");
    Check(IndexFromFraction(0, 10) == 0 && IndexFromFraction(0.1, 10) == 1 &&
        IndexFromFraction(0.5, 10) == 5 && IndexFromFraction(1, 10) == 9,
        "equal interval index convention");
    for (double fraction : { nan, infinity, -infinity, -5.0 })
        Check(IndexFromFraction(fraction, 10) == 0, "invalid fraction selects first");
    Check(IndexFromFraction(8, 10) == 9, "finite fraction saturates at end");
    constexpr size_t biggest = std::numeric_limits<size_t>::max();
    Check(IndexFromFraction(1, biggest) == biggest - 1, "largest count exact endpoint");
    Check(IndexFromFraction(std::nextafter(1.0, 0.0), biggest) < biggest,
        "largest count conversion safe near endpoint");
    size_t previous = 0;
    for (size_t interval = 0; interval <= 10000; ++interval) {
        const size_t index = IndexFromFraction(static_cast<double>(interval) / 10000, biggest);
        Check(index >= previous && index < biggest, "fraction mapping monotonic and in bounds");
        previous = index;
    }
    std::cout << "PASS GalleryGeometryRegression checks=" << checks
        << " randomLayouts=2000 PhotosGoldenCases=10\n";
}
