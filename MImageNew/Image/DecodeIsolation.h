#pragma once
#include "DecodeWorkerProtocol.h"
#include <chrono>
#include <functional>

namespace mimage::image {
struct IsolatedLoad {
    // False only when no decoder was started: compatibility route is safe.
    bool handled = false;
    MediaLoadResult result;
    uint64_t workerElapsedUs = 0;
    uint64_t workerPeakWorkingSet = 0;
    std::string workerMetricsJson;
    uint32_t width = 0, height = 0;
};
class DecodeIsolation {
public:
    static bool ShouldUse(const MediaCacheKey& key);
    static IsolatedLoad Run(const MediaCacheKey& key, const std::wstring& outputDir,
        worker::Operation operation, const std::function<bool()>& cancel = {},
        std::chrono::milliseconds timeout = std::chrono::seconds(30),
        const std::wstring& executableOverride = {});
};
}
