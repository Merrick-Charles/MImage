#pragma once
#include "Core/TimelineRequest.h"
#include <condition_variable>
#include <exception>
#include <functional>
#include <mutex>
#include <thread>
#include <utility>

namespace mimage::task {

// One running job and one replaceable pending job. No thread per scroll event,
// and no global generation counter shared between page instances.
class LatestRequestWorker {
public:
    using Task = std::function<void()>;
    LatestRequestWorker() : worker([this] { Run(); }) {}
    LatestRequestWorker(const LatestRequestWorker&) = delete;
    LatestRequestWorker& operator=(const LatestRequestWorker&) = delete;
    ~LatestRequestWorker() {
        {
            std::lock_guard lock(mutex);
            stopping = true;
            if (active) active->Cancel();
            if (pending.request) pending.request->Cancel();
            pending = {};
        }
        changed.notify_one();
        worker.join();
    }

    void Submit(core::TimelineRequest request, Task task, Task onError) {
        {
            std::lock_guard lock(mutex);
            if (active) active->Cancel();
            if (pending.request) pending.request->Cancel();
            pending = { std::move(request), std::move(task), std::move(onError) };
        }
        changed.notify_one();
    }

private:
    struct Job { core::TimelineRequest request; Task task; Task onError; };
    void Run() noexcept {
        for (;;) {
            Job job;
            {
                std::unique_lock lock(mutex);
                changed.wait(lock, [this] { return stopping || pending.request; });
                if (stopping) return;
                job = std::move(pending);
                pending = {};
                active = job.request;
            }
            if (!job.request->IsCancelled()) {
                try { job.task(); }
                catch (...) {
                    if (!job.request->IsCancelled() && job.onError) {
                        try { job.onError(); } catch (...) {}
                    }
                }
            }
            {
                std::lock_guard lock(mutex);
                active.reset();
            }
        }
    }
    std::mutex mutex;
    std::condition_variable changed;
    bool stopping = false;
    Job pending;
    core::TimelineRequest active;
    std::thread worker;
};
} // namespace mimage::task
