#pragma once
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>

namespace mimage::core {

// Request identity is per instance; equal generation numbers on two pages do not
// imply shared ownership. Cancellation is safe to read from SQL/decoder workers.
struct TimelineRequestContext {
    uint64_t generation = 0;
    std::string bucketKey;
    int bucketStart = 0;
    int bucketEnd = 0;

    void Cancel() noexcept { cancelled.store(true, std::memory_order_release); }
    bool IsCancelled() const noexcept {
        return cancelled.load(std::memory_order_acquire);
    }

private:
    std::atomic<bool> cancelled{ false };
};

using TimelineRequest = std::shared_ptr<TimelineRequestContext>;

} // namespace mimage::core
