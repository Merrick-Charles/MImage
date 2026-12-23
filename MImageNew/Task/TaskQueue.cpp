// [主要功能]: 支持多优先级的后台异步任务队列实现
#include "pch.h"
#include "TaskQueue.h"
#include "Core/DiagnosticLog.h"
#include "Image/LoadMetrics.h"
#include "Image/SourceIoGate.h"

namespace mimage::task {

namespace {

class ScopedComApartment final {
public:
    ScopedComApartment()
        : m_result(CoInitializeEx(nullptr, COINIT_MULTITHREADED))
    {
        if (FAILED(m_result) && m_result != RPC_E_CHANGED_MODE) {
            core::DiagnosticLog::Write(
                "QUEUE",
                "worker COM initialization failed hr=" +
                std::to_string(static_cast<unsigned long>(m_result)));
        }
    }

    ~ScopedComApartment()
    {
        if (SUCCEEDED(m_result)) {
            CoUninitialize();
        }
    }

private:
    HRESULT m_result;
};

// C++/Win32 内核调度联动：执行 Low 级后台维护任务时临时下调 OS 线程相对优先级，避免与 UI/Preview 争抢时间片
class ScopedWorkerOsPriority final {
public:
    explicit ScopedWorkerOsPriority(TaskPriority priority) noexcept
        : m_lowered(priority == TaskPriority::Low)
    {
        if (m_lowered) {
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        }
    }

    ~ScopedWorkerOsPriority() noexcept
    {
        if (m_lowered) {
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL);
        }
    }

private:
    bool m_lowered = false;
};

image::SourceIoPriority MapToIoPriority(TaskPriority priority) noexcept
{
    switch (priority) {
    case TaskPriority::Critical: return image::SourceIoPriority::CriticalPreview;
    case TaskPriority::High:     return image::SourceIoPriority::HighViewport;
    case TaskPriority::Normal:   return image::SourceIoPriority::NormalPrefetch;
    case TaskPriority::Low:
    default:                     return image::SourceIoPriority::LowMaintenance;
    }
}

} // namespace

std::atomic<TaskQueue*> TaskQueue::s_instance{ nullptr };

TaskQueue::TaskQueue()
{
    unsigned int hardware = std::max(1u, std::thread::hardware_concurrency());
    unsigned int count = hardware >= 12 ? 6u : (hardware >= 8 ? 5u : (hardware >= 4 ? 4u : 3u));
    m_criticalConcurrencyLimit = 1;
    // Keep active viewport decode jobs aligned with SourceIoGate's normal I/O
    // budget. Extra high-priority workers would only wait inside the gate and
    // delay newer viewport work from being selected.
    m_highConcurrencyLimit = hardware >= 4 ? 2 : 1;
    m_normalConcurrencyLimit = 1;
    m_lowConcurrencyLimit = 1;
    for (unsigned int i = 0; i < count; ++i)
    {
        m_workers.emplace_back([this] { WorkerLoop(); });
    }
    s_instance.store(this, std::memory_order_release);
    core::DiagnosticLog::Write(
        "QUEUE",
        "initialized workers=" + std::to_string(count) +
        " limits={critical:" + std::to_string(m_criticalConcurrencyLimit) +
        ",high:" + std::to_string(m_highConcurrencyLimit) +
        ",normal:" + std::to_string(m_normalConcurrencyLimit) +
        ",low:" + std::to_string(m_lowConcurrencyLimit) + "}");
}

TaskQueue::~TaskQueue()
{
    Shutdown();
    s_instance.store(nullptr, std::memory_order_release);
}

TaskQueue& TaskQueue::Instance()
{
    static TaskQueue instance;
    return instance;
}

void TaskQueue::Enqueue(
    std::function<void()> task,
    TaskPriority priority,
    TaskCategory category)
{
    if (!task) return;

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_running.load(std::memory_order_acquire)) {
            core::DiagnosticLog::Write("QUEUE", "enqueue ignored after shutdown");
            return;
        }
        switch (priority)
        {
        case TaskPriority::Critical:
            m_criticalQueue.push_back(QueuedTask{ std::move(task), priority, category });
            break;
        case TaskPriority::High:
            m_highQueue.push_back(QueuedTask{ std::move(task), priority, category });
            break;
        case TaskPriority::Normal:
            m_normalQueue.push_back(QueuedTask{ std::move(task), priority, category });
            break;
        case TaskPriority::Low:
        default:
            m_lowQueue.push_back(QueuedTask{ std::move(task), priority, category });
            break;
        }
        m_pendingCount.fetch_add(1, std::memory_order_relaxed);
        if (priority == TaskPriority::Critical || priority == TaskPriority::High) {
            core::DiagnosticLog::Write(
                "QUEUE",
                std::string(priority == TaskPriority::Critical ? "enqueue critical" : "enqueue high") +
                " pending=" + std::to_string(m_pendingCount.load()) +
                " queues={critical:" + std::to_string(m_criticalQueue.size()) +
                ",high:" + std::to_string(m_highQueue.size()) +
                ",normal:" + std::to_string(m_normalQueue.size()) +
                ",low:" + std::to_string(m_lowQueue.size()) + "}");
        }
    }
    m_cv.notify_one();
}

void TaskQueue::WaitAll()
{
    std::unique_lock<std::mutex> lock(m_mutex);
    m_idleCv.wait(lock, [this] {
        return m_pendingCount.load(std::memory_order_acquire) == 0;
    });
}

size_t TaskQueue::PendingCount()
{
    return m_pendingCount.load(std::memory_order_acquire);
}

TaskQueueSnapshot TaskQueue::Snapshot()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return TaskQueueSnapshot{
        m_criticalQueue.size(),
        m_highQueue.size(),
        m_normalQueue.size(),
        m_lowQueue.size(),
        m_criticalActive,
        m_highActive,
        m_normalActive,
        m_lowActive,
        m_criticalConcurrencyLimit,
        m_highConcurrencyLimit,
        m_normalConcurrencyLimit,
        m_lowConcurrencyLimit,
        m_pendingCount.load(std::memory_order_acquire),
        m_completedCount.load(std::memory_order_acquire)
    };
}

bool TaskQueue::HasHigherPriorityPending(TaskPriority thanPriority)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    switch (thanPriority) {
    case TaskPriority::Low:
        return !m_criticalQueue.empty() || !m_highQueue.empty() || !m_normalQueue.empty() ||
               m_criticalActive > 0 || m_highActive > 0;
    case TaskPriority::Normal:
        return !m_criticalQueue.empty() || !m_highQueue.empty() || m_criticalActive > 0;
    case TaskPriority::High:
        return !m_criticalQueue.empty();
    case TaskPriority::Critical:
    default:
        return false;
    }
}

void TaskQueue::Shutdown(bool discardPending)
{
    std::vector<QueuedTask> discarded;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        const bool wasRunning = m_running.exchange(false, std::memory_order_acq_rel);
        if (discardPending) {
            auto drain = [&discarded](std::deque<QueuedTask>& queue) {
                while (!queue.empty()) {
                    discarded.push_back(std::move(queue.front()));
                    queue.pop_front();
                }
            };
            drain(m_criticalQueue);
            drain(m_highQueue);
            drain(m_normalQueue);
            drain(m_lowQueue);
            if (!discarded.empty()) {
                const size_t removed = discarded.size();
                if (m_pendingCount.fetch_sub(removed, std::memory_order_acq_rel) == removed) {
                    m_idleCv.notify_all();
                }
            }
        }
        if (wasRunning || !discarded.empty()) {
            m_cv.notify_all();
            m_idleCv.notify_all();
        }
    }

    // Release discarded closures outside m_mutex in case destructors re-enter TaskQueue.
    discarded.clear();

    std::lock_guard<std::mutex> joinLock(m_joinMutex);
    const auto currentId = std::this_thread::get_id();
    for (auto& worker : m_workers)
    {
        if (worker.joinable() && worker.get_id() != currentId)
        {
            worker.join();
        }
    }
}

void TaskQueue::ShutdownIfInitialized(bool discardPending)
{
    if (auto* instance = s_instance.load(std::memory_order_acquire)) {
        instance->Shutdown(discardPending);
    }
}

size_t TaskQueue::ClearHighQueue()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    size_t removed = m_highQueue.size();
    m_highQueue.clear();
    if (removed > 0) {
        if (m_pendingCount.fetch_sub(removed, std::memory_order_release) == removed) {
            m_idleCv.notify_all();
        }
        m_cv.notify_all();
    }
    return removed;
}

size_t TaskQueue::RemoveCategoryLocked(
    std::deque<QueuedTask>& queue,
    TaskCategory category)
{
    size_t removed = 0;
    for (auto it = queue.begin(); it != queue.end();) {
        if (it->category == category) {
            it = queue.erase(it);
            ++removed;
        }
        else {
            ++it;
        }
    }
    return removed;
}

size_t TaskQueue::ClearViewportThumbnailQueue()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    size_t removed = 0;
    removed += RemoveCategoryLocked(m_highQueue, TaskCategory::ViewportThumbnail);
    removed += RemoveCategoryLocked(m_normalQueue, TaskCategory::ViewportThumbnail);
    removed += RemoveCategoryLocked(m_lowQueue, TaskCategory::ViewportThumbnail);
    if (removed > 0) {
        if (m_pendingCount.fetch_sub(removed, std::memory_order_release) == removed) {
            m_idleCv.notify_all();
        }
        m_cv.notify_all();
    }
    return removed;
}

size_t TaskQueue::TotalActiveLocked() const noexcept
{
    return m_criticalActive + m_highActive + m_normalActive + m_lowActive;
}

bool TaskQueue::CanRunCriticalLocked() const noexcept
{
    return !m_criticalQueue.empty() &&
           m_criticalActive < m_criticalConcurrencyLimit &&
           TotalActiveLocked() < m_workers.size();
}

bool TaskQueue::CanRunHighLocked() const noexcept
{
    // High tasks can run concurrently alongside an active Critical task as long as
    // m_criticalQueue is drained or at its limit and worker capacity exists.
    return !m_highQueue.empty() &&
           (m_criticalQueue.empty() || m_criticalActive >= m_criticalConcurrencyLimit) &&
           m_highActive < m_highConcurrencyLimit &&
           TotalActiveLocked() < m_workers.size();
}

bool TaskQueue::CanRunNormalLocked() const noexcept
{
    // Work-conserving Normal scheduling: when Critical and High queues are empty,
    // allow Normal (near-viewport & adjacent preview prefetch) to run even if
    // the last High task is still finishing, provided at least 1 worker remains
    // free for sudden interactive arrivals.
    return !m_normalQueue.empty() &&
           m_criticalQueue.empty() &&
           m_highQueue.empty() &&
           m_criticalActive == 0 &&
           m_normalActive < m_normalConcurrencyLimit &&
           (TotalActiveLocked() + 1 < m_workers.size());
}

bool TaskQueue::CanRunLowLocked() const noexcept
{
    return !m_lowQueue.empty() &&
           m_criticalQueue.empty() &&
           m_highQueue.empty() &&
           m_normalQueue.empty() &&
           m_criticalActive == 0 &&
           m_highActive == 0 &&
           m_normalActive == 0 &&
           m_lowActive < m_lowConcurrencyLimit;
}

bool TaskQueue::HasRunnableTaskLocked() const
{
    return CanRunCriticalLocked() ||
           CanRunHighLocked() ||
           CanRunNormalLocked() ||
           CanRunLowLocked();
}

QueuedTask TaskQueue::PopTaskLocked()
{
    if (CanRunCriticalLocked())
    {
        // Interactive page-load work must not be queued behind thumbnail IO.
        auto task = std::move(m_criticalQueue.back());
        m_criticalQueue.pop_back();
        ++m_criticalActive;
        return task;
    }

    if (CanRunHighLocked())
    {
        // Latest viewport wins. Old generations remain cheap cancellation checks.
        auto task = std::move(m_highQueue.back());
        m_highQueue.pop_back();
        ++m_highActive;
        return task;
    }

    if (CanRunNormalLocked())
    {
        auto task = std::move(m_normalQueue.front());
        m_normalQueue.pop_front();
        ++m_normalActive;
        return task;
    }

    auto task = std::move(m_lowQueue.front());
    m_lowQueue.pop_front();
    ++m_lowActive;
    return task;
}

void TaskQueue::WorkerLoop()
{
    ScopedComApartment comApartment;

    while (true)
    {
        std::function<void()> task;
        TaskPriority priority = TaskPriority::Normal;

        {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_cv.wait(lock, [this] {
                return HasRunnableTaskLocked() || !m_running.load(std::memory_order_acquire);
            });

            if (!m_running.load(std::memory_order_acquire) &&
                m_criticalQueue.empty() &&
                m_highQueue.empty() &&
                m_normalQueue.empty() &&
                m_lowQueue.empty())
            {
                return;
            }

            if (!HasRunnableTaskLocked())
            {
                continue;
            }

            auto popped = PopTaskLocked();
            image::LoadMetrics::Record(image::LoadMetric::QueueWait,
                image::LoadMetrics::ElapsedUs(popped.enqueuedAt));
            task = std::move(popped.task);
            priority = popped.priority;
        }

        {
            ScopedWorkerOsPriority osPriorityGuard(priority);
            image::SourceIoGate::ScopedPriority ioPriorityGuard(MapToIoPriority(priority));
            try
            {
                task();
            }
            catch (const std::exception& e)
            {
                OutputDebugStringA(("[TaskQueue] Exception: " + std::string(e.what()) + "\n").c_str());
            }
            catch (...)
            {
                OutputDebugStringA("[TaskQueue] Unknown exception\n");
            }
        }

        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (priority == TaskPriority::Critical && m_criticalActive > 0)
            {
                --m_criticalActive;
            }
            else if (priority == TaskPriority::High && m_highActive > 0)
            {
                --m_highActive;
            }
            else if (priority == TaskPriority::Normal && m_normalActive > 0)
            {
                --m_normalActive;
            }
            else if (priority == TaskPriority::Low && m_lowActive > 0)
            {
                --m_lowActive;
            }
        }
        m_cv.notify_all();

        if (m_pendingCount.fetch_sub(1, std::memory_order_release) == 1) {
            m_idleCv.notify_all();
        }
        auto completed = m_completedCount.fetch_add(1, std::memory_order_relaxed) + 1;
        if ((priority == TaskPriority::Critical || priority == TaskPriority::High) &&
            completed % 32 == 0) {
            std::lock_guard<std::mutex> lock(m_mutex);
            core::DiagnosticLog::Write(
                "QUEUE",
                "progress completed=" + std::to_string(completed) +
                " pending=" + std::to_string(m_pendingCount.load()) +
                " queues={critical:" + std::to_string(m_criticalQueue.size()) +
                ",high:" + std::to_string(m_highQueue.size()) +
                ",normal:" + std::to_string(m_normalQueue.size()) +
                ",low:" + std::to_string(m_lowQueue.size()) +
                "} active={critical:" + std::to_string(m_criticalActive) +
                ",high:" + std::to_string(m_highActive) +
                ",normal:" + std::to_string(m_normalActive) +
                ",low:" + std::to_string(m_lowActive) + "}");
        }
    }
}

} // namespace mimage::task
