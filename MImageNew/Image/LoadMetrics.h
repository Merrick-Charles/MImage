#pragma once
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <sstream>
#include <string>

namespace mimage::image {
enum class LoadMetric : size_t {
    QueueWait, NormalIoWait, RawIoWait, SharedWait, Generation,
    CodecCall, CacheEncode, CachePublish, WorkerWait,
    RawOpen, RawUnpack, RawProcess, WicTransform, WicPixelEncode, Count
};

// Fixed storage, no source paths and no file I/O on loading threads. Percentiles
// describe the latest 1024 observations, while totals cover the whole process.
class LoadMetrics {
    static constexpr size_t Capacity = 1024;
    struct Series {
        std::array<uint64_t, Capacity> samples{};
        uint64_t count = 0, totalUs = 0, maxUs = 0;
    };
    inline static std::mutex mutex;
    inline static std::array<Series, static_cast<size_t>(LoadMetric::Count)> series{};
public:
    static void Reset() noexcept {
        try { std::lock_guard lock(mutex); series = {}; }
        catch (...) {}
    }
    static uint64_t Count(LoadMetric metric) noexcept {
        try { std::lock_guard lock(mutex); return series.at(static_cast<size_t>(metric)).count; }
        catch (...) { return 0; }
    }
    static uint64_t ElapsedUs(std::chrono::steady_clock::time_point start) noexcept {
        return static_cast<uint64_t>(std::max<int64_t>(0,
            std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - start).count()));
    }
    static void Record(LoadMetric metric, uint64_t us) noexcept {
        try {
            std::lock_guard lock(mutex);
            auto& value = series.at(static_cast<size_t>(metric));
            value.samples[value.count % Capacity] = us;
            ++value.count; value.totalUs += us; value.maxUs = std::max(value.maxUs, us);
        } catch (...) { /* Diagnostics must not change a load outcome. */ }
    }
    static std::string Json() {
        decltype(series) snapshot;
        { std::lock_guard lock(mutex); snapshot = series; }
        constexpr std::array names{ "queue_wait", "normal_io_wait", "raw_io_wait",
            "shared_wait", "generation", "codec_call", "cache_encode", "cache_publish", "worker_wait",
            "raw_open", "raw_unpack", "raw_process", "wic_transform", "wic_pixel_encode" };
        std::ostringstream out;
        out << "{\"units\":\"microseconds\",\"window_capacity\":" << Capacity << ",\"series\":{";
        for (size_t i = 0; i < snapshot.size(); ++i) {
            auto value = snapshot[i];
            const auto size = static_cast<size_t>(std::min<uint64_t>(value.count, Capacity));
            std::sort(value.samples.begin(), value.samples.begin() + size);
            const auto percentile = [&](size_t numerator) {
                return size ? value.samples[(size * numerator + 99) / 100 - 1] : 0;
            };
            if (i) out << ',';
            out << '"' << names[i] << "\":{\"count\":" << value.count
                << ",\"window_count\":" << size << ",\"total_us\":" << value.totalUs
                << ",\"max_us\":" << value.maxUs << ",\"p50_us\":" << percentile(50)
                << ",\"p95_us\":" << percentile(95) << '}';
        }
        out << "}}";
        return out.str();
    }
};

class LoadMetricScope {
    LoadMetric metric;
    std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
public:
    explicit LoadMetricScope(LoadMetric value) noexcept : metric(value) {}
    ~LoadMetricScope() { LoadMetrics::Record(metric, LoadMetrics::ElapsedUs(start)); }
};
}
