#pragma once

#include <cstdint>
#include <libraw/libraw_types.h>

namespace mimage::image {

// Deterministic viewer decode parameters for LibRaw.
// - Disables dcraw's legacy auto_bright histogram stretch so dark, night, and
//   underexposed RAW frames never blow sensor read noise up to pure white.
// - Uses BT.709 gamma (1/2.222, 4.5 toe) rather than sRGB's 12.92x linear toe
//   so 10-bit/12-bit deep shadow read noise is ~3x cleaner.
// - Enables light pre-demosaic FBDD Bayer denoise + 1x median pass to suppress
//   isolated hot-pixel white dots and Bayer chroma speckles.
inline void ConfigureRawDecodeParams(libraw_output_params_t& params, bool halfSize) noexcept {
    params.half_size = halfSize ? 1 : 0;
    params.use_camera_wb = 1;
    params.use_auto_wb = 0;
    params.output_bps = 8;
    params.output_color = 1;           // sRGB primaries
    params.gamm[0] = 1.0 / 2.222;      // BT.709 / LibRaw standard gamma power
    params.gamm[1] = 4.5;              // BT.709 linear toe slope (cleaner deep shadows than 12.92)
    params.no_auto_bright = 1;         // Never auto-stretch dark histograms to 255
    params.bright = 1.0f;              // Neutral 1.0x exposure gain
    params.highlight = 0;              // Clean highlight clip without rebuild speckles
    params.adjust_maximum_thr = 0.75f; // Standard pink-highlight guard; safe when no_auto_bright = 1
    params.fbdd_noiserd = 1;           // Light pre-demosaic Bayer denoise suppresses hot-pixel speckles
    params.med_passes = 1;             // 3x3 color-difference median pass suppresses residual chroma dots
}

// Explorer thumbcache_*.db frequently returns 256x192 / 192x256 with S_OK even
// when 512px thumbnails or 1600px previews are requested. Only accept a Shell
// cache bitmap whose short edge meets the requested targetSize.
inline bool IsShellThumbnailSufficient(
    uint32_t thumbWidth, uint32_t thumbHeight, int targetSize) noexcept {
    if (thumbWidth == 0 || thumbHeight == 0 || targetSize <= 0) {
        return false;
    }
    const uint32_t shortEdge = (thumbWidth < thumbHeight) ? thumbWidth : thumbHeight;
    return shortEdge >= static_cast<uint32_t>(targetSize);
}

// EXIF IFD1 thumbnails embedded in JPEGs are commonly 160x120 or 320x240.
// Only accept an embedded WIC thumbnail when its short edge covers the
// requested targetSize (clamped to the main image's actual short edge).
inline bool IsEmbeddedWicThumbnailSufficient(
    uint32_t thumbWidth, uint32_t thumbHeight,
    uint32_t mainWidth, uint32_t mainHeight,
    int targetSize) noexcept {
    if (thumbWidth == 0 || thumbHeight == 0 || targetSize <= 0) {
        return false;
    }
    uint32_t requiredShort = static_cast<uint32_t>(targetSize);
    if (mainWidth > 0 && mainHeight > 0) {
        const uint32_t mainShort = (mainWidth < mainHeight) ? mainWidth : mainHeight;
        if (mainShort < requiredShort) {
            requiredShort = mainShort;
        }
    }
    const uint32_t thumbShort = (thumbWidth < thumbHeight) ? thumbWidth : thumbHeight;
    return thumbShort >= requiredShort;
}

// Camera RAW files embed previews ranging from tiny 160x120 EXIF thumbs to
// full-resolution 4096x3072+ camera-developed JPEGs (which already include
// DNG ProfileToneCurve, OpcodeList bad-pixel/shading correction, and night
// multi-frame denoise).
// - Gallery / fast preview (!highQuality): reject tiny thumbs (< min(targetSize, 1024, sensorShort)).
// - High-quality preview (highQuality): use the camera-developed embedded JPEG
//   directly when its short edge is >= 75% of min(targetSize, sensorShort);
//   otherwise upgrade via full LibRaw demosaic.
inline bool IsEmbeddedRawPreviewSufficient(
    uint32_t thumbWidth, uint32_t thumbHeight,
    uint32_t sensorWidth, uint32_t sensorHeight,
    int targetSize, bool highQuality) noexcept {
    if (thumbWidth == 0 || thumbHeight == 0 || targetSize <= 0) {
        return false;
    }
    const uint32_t thumbShort = (thumbWidth < thumbHeight) ? thumbWidth : thumbHeight;
    uint32_t desiredShort = static_cast<uint32_t>(targetSize);
    if (sensorWidth > 0 && sensorHeight > 0) {
        const uint32_t sensorShort = (sensorWidth < sensorHeight) ? sensorWidth : sensorHeight;
        if (sensorShort < desiredShort) {
            desiredShort = sensorShort;
        }
    }
    if (highQuality) {
        return static_cast<uint64_t>(thumbShort) * 4ull >= static_cast<uint64_t>(desiredShort) * 3ull;
    }
    const uint32_t fastCap = (desiredShort > 1024u) ? 1024u : desiredShort;
    return thumbShort >= fastCap;
}

} // namespace mimage::image
