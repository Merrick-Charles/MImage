// [主要功能]: 媒体请求、缓存键和源文件指纹的基础类型
#pragma once

#include <cstdint>
#include <string>

namespace mimage::image {

enum class MediaVariant : uint8_t {
    Thumbnail,
    Preview,
    Original
};

struct MediaCacheKey {
    std::wstring sourcePath;
    MediaVariant variant = MediaVariant::Thumbnail;
    int targetSize = 0;
    uint64_t sourceSize = 0;
    int64_t sourceWriteTime = 0;
    uint32_t pipelineVersion = 1;

    bool operator==(MediaCacheKey const&) const = default;
};

struct MediaCacheKeyHash {
    size_t operator()(MediaCacheKey const& key) const noexcept {
        size_t hash = std::hash<std::wstring>{}(key.sourcePath);
        auto combine = [&hash](size_t value) {
            hash ^= value + 0x9e3779b97f4a7c15ULL + (hash << 6) + (hash >> 2);
        };
        combine(static_cast<size_t>(key.variant));
        combine(static_cast<size_t>(key.targetSize));
        combine(static_cast<size_t>(key.sourceSize));
        combine(static_cast<size_t>(key.sourceWriteTime));
        combine(static_cast<size_t>(key.pipelineVersion));
        return hash;
    }
};

struct MediaRequest {
    MediaCacheKey key;
    int64_t imageId = 0;
};

} // namespace mimage::image
