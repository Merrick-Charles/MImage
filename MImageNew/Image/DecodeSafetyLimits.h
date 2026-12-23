#pragma once

#include "MediaLoad.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cwctype>
#include <fstream>
#include <string>

namespace mimage::image {

// Hard decode safety caps against decompression bombs and pathological headers.
// Comfortably allows 8K/16K photos, 200MP smartphone sensors (e.g. 16320x12288 = 200.5MP),
// medium-format multi-shot photos (up to 300 MP), and wide panoramas (up to 32768 px),
// while rejecting multi-gigabyte decompression bombs before pixel buffers are allocated.
inline constexpr uint32_t kMaxSafeImageDimension = 32768;
inline constexpr uint64_t kMaxSafeImagePixels = 300ull * 1000ull * 1000ull;

// Thresholds above which default production decoding automatically isolates into MImageDecodeWorker.
// Clean standard photos under 100 MiB and up to 200MP (16384px / 210MP) decode directly at full speed,
// while >=100 MiB files, RAWs, fake-extension/corrupt headers, and extreme sizes isolate automatically.
inline constexpr uint64_t kIsolationSizeThresholdBytes = 100ull * 1024ull * 1024ull;
inline constexpr uint32_t kIsolationDimensionThreshold = 16384;
inline constexpr uint64_t kIsolationPixelThreshold = 210ull * 1000ull * 1000ull;

// OS JobObject hard memory cap for each isolated decode worker process (3 GiB).
inline constexpr size_t kWorkerProcessMemoryLimitBytes = 3072ull * 1024ull * 1024ull;

inline LoadFailure ValidateImageDimensions(uint64_t width, uint64_t height, const std::string& stage) {
    if (width == 0 || height == 0) {
        return { LoadError::Decode, stage, 0, "图像尺寸无效 (0x0)" };
    }
    if (width > kMaxSafeImageDimension || height > kMaxSafeImageDimension ||
        width > (kMaxSafeImagePixels / height)) {
        return {
            LoadError::Decode,
            stage,
            0,
            "图像尺寸超出安全上限 (" + std::to_string(width) + "x" + std::to_string(height) + ")"
        };
    }
    return {};
}

// Lightweight zero-codec 64-byte header sniffer for default isolation routing.
// Returns true when a file is empty, large, has extension-vs-magic mismatch (fake-extension corrupt),
// or declares oversized dimensions that must run inside MImageDecodeWorker.exe.
inline bool InspectFileHeaderRisk(const std::wstring& filePath, uint64_t fileSize) noexcept {
    if (fileSize == 0 || fileSize >= kIsolationSizeThresholdBytes) {
        return true;
    }

    auto dot = filePath.find_last_of(L'.');
    if (dot == std::wstring::npos) {
        return true;
    }
    std::wstring ext = filePath.substr(dot);
    for (auto& c : ext) {
        c = static_cast<wchar_t>(std::towlower(static_cast<wint_t>(c)));
    }

    std::array<uint8_t, 64> header{};
    size_t readBytes = 0;
    try {
        std::ifstream input(filePath, std::ios::binary);
        if (!input) {
            return true;
        }
        input.read(reinterpret_cast<char*>(header.data()), static_cast<std::streamsize>(header.size()));
        readBytes = static_cast<size_t>(input.gcount());
    } catch (...) {
        return true;
    }
    if (readBytes < 12) {
        return true;
    }

    auto exceedsIsolationDims = [](uint64_t w, uint64_t h) noexcept {
        return w == 0 || h == 0 ||
            w > kIsolationDimensionThreshold ||
            h > kIsolationDimensionThreshold ||
            w > (kIsolationPixelThreshold / h);
    };

    if (ext == L".jpg" || ext == L".jpeg" || ext == L".jfif") {
        return !(header[0] == 0xFF && header[1] == 0xD8);
    }
    if (ext == L".png") {
        static constexpr uint8_t kPngSig[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
        if (readBytes < 24 || std::memcmp(header.data(), kPngSig, 8) != 0 ||
            std::memcmp(header.data() + 12, "IHDR", 4) != 0) {
            return true;
        }
        const uint32_t w = (static_cast<uint32_t>(header[16]) << 24) |
            (static_cast<uint32_t>(header[17]) << 16) |
            (static_cast<uint32_t>(header[18]) << 8) |
            static_cast<uint32_t>(header[19]);
        const uint32_t h = (static_cast<uint32_t>(header[20]) << 24) |
            (static_cast<uint32_t>(header[21]) << 16) |
            (static_cast<uint32_t>(header[22]) << 8) |
            static_cast<uint32_t>(header[23]);
        return exceedsIsolationDims(w, h);
    }
    if (ext == L".bmp" || ext == L".dib") {
        if (readBytes < 26 || header[0] != 'B' || header[1] != 'M') {
            return true;
        }
        uint32_t dibSize = 0;
        std::memcpy(&dibSize, header.data() + 14, 4);
        if (dibSize >= 40) {
            int32_t w = 0, h = 0;
            std::memcpy(&w, header.data() + 18, 4);
            std::memcpy(&h, header.data() + 22, 4);
            const int64_t absW = w < 0 ? -static_cast<int64_t>(w) : static_cast<int64_t>(w);
            const int64_t absH = h < 0 ? -static_cast<int64_t>(h) : static_cast<int64_t>(h);
            return exceedsIsolationDims(static_cast<uint64_t>(absW), static_cast<uint64_t>(absH));
        }
        return false;
    }
    if (ext == L".gif") {
        if (std::memcmp(header.data(), "GIF8", 4) != 0) {
            return true;
        }
        const uint16_t w = static_cast<uint16_t>(header[6] | (header[7] << 8));
        const uint16_t h = static_cast<uint16_t>(header[8] | (header[9] << 8));
        return exceedsIsolationDims(w, h);
    }
    if (ext == L".webp") {
        return std::memcmp(header.data(), "RIFF", 4) != 0 ||
            std::memcmp(header.data() + 8, "WEBP", 4) != 0;
    }
    if (ext == L".tif" || ext == L".tiff") {
        const bool le = header[0] == 'I' && header[1] == 'I' &&
            ((header[2] == 42 && header[3] == 0) || (header[2] == 43 && header[3] == 0));
        const bool be = header[0] == 'M' && header[1] == 'M' &&
            ((header[2] == 0 && header[3] == 42) || (header[2] == 0 && header[3] == 43));
        return !(le || be);
    }
    if (ext == L".heic" || ext == L".heif" || ext == L".avif" || ext == L".hif") {
        return std::memcmp(header.data() + 4, "ftyp", 4) != 0;
    }
    return true;
}

} // namespace mimage::image
