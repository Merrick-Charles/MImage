#pragma once
#include "MediaLoad.h"
#include "LoadMetrics.h"
#include <condition_variable>
#include <memory>
#include <mutex>
#include <unordered_map>

namespace mimage::image {
// The publication path is the identity across thumbnail/preview callers. One
// owner publishes a complete outcome; waiters can cancel without blocking it.
class MediaFlight {
    struct Flight {
        std::mutex mutex;
        std::condition_variable changed;
        bool complete = false;
        MediaLoadResult result;
    };
    std::mutex mutex;
    std::unordered_map<std::wstring, std::shared_ptr<Flight>> flights;
public:
    template<class Factory>
    MediaLoadResult Run(const std::wstring& key, const std::function<bool()>& cancel, Factory&& factory,
        std::chrono::milliseconds waitLimit = std::chrono::seconds(30)) {
        LoadBudget budget(cancel, waitLimit);
        for (;;) {
            if (budget.Stop()) return { {}, budget.Failure("等待共享图片任务") };
            std::shared_ptr<Flight> flight;
            bool owner = false;
            {
                std::lock_guard lock(mutex);
                auto it = flights.find(key);
                if (it == flights.end()) {
                    auto value = std::make_shared<Flight>();
                    it = flights.emplace(key, std::move(value)).first;
                    owner = true;
                }
                flight = it->second;
            }
            if (!owner) {
                LoadMetricScope wait(LoadMetric::SharedWait);
                std::unique_lock lock(flight->mutex);
                while (!flight->complete) {
                    if (budget.Stop()) return { {}, budget.Failure("等待共享图片任务") };
                    flight->changed.wait_for(lock, std::chrono::milliseconds(20));
                }
                if (flight->result.failure.IsCancelled()) continue;
                return flight->result;
            }
            MediaLoadResult result;
            try { result = factory(); }
            catch (const std::exception& error) { result.failure = { LoadError::Unexpected, "图片任务", 0, error.what() }; }
            catch (...) { result.failure = { LoadError::Unexpected, "图片任务", 0, "未知异常" }; }
            if (result.path.empty() && !result.failure)
                result.failure = { LoadError::Decode, "图片生成", 0, "解码器未返回可用图像" };
            {
                std::lock_guard lock(mutex);
                auto it = flights.find(key);
                if (it != flights.end() && it->second == flight) flights.erase(it);
            }
            {
                std::lock_guard lock(flight->mutex);
                flight->result = result;
                flight->complete = true;
            }
            flight->changed.notify_all();
            return result;
        }
    }
};
} // namespace mimage::image
