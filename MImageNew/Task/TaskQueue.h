// [主要功能]: 支持多优先级的后台异步任务队列
#pragma once
#include <deque>
#include <mutex>
#include <condition_variable>
#include <thread>
#include <functional>
#include <atomic>
#include <utility>
#include <vector>
#include <chrono>

namespace mimage::task {

enum class TaskPriority { Critical, High, Normal, Low };
enum class TaskCategory { General, ViewportThumbnail };

struct QueuedTask {
    std::function<void()> task;
    TaskPriority priority = TaskPriority::Normal;
    TaskCategory category = TaskCategory::General;
    std::chrono::steady_clock::time_point enqueuedAt = std::chrono::steady_clock::now();
};

struct TaskQueueSnapshot {
    size_t criticalQueued = 0;
    size_t highQueued = 0;
    size_t normalQueued = 0;
    size_t lowQueued = 0;
    size_t criticalActive = 0;
    size_t highActive = 0;
    size_t normalActive = 0;
    size_t lowActive = 0;
    size_t criticalLimit = 0;
    size_t highLimit = 0;
    size_t normalLimit = 0;
    size_t lowLimit = 0;
    size_t pending = 0;
    uint64_t completed = 0;
};

/// <summary>
/// TaskQueue 类实现了一个支持多优先级（Critical/High/Normal/Low）、工作守恒配额预留与并发限制的后台任务队列。
/// 采用单例模式，内部通过多个工作线程异步执行提交的任务。
/// </summary>
class TaskQueue {
public:
    /// <summary>
    /// 获取全局唯一的 TaskQueue 实例。
    /// </summary>
    static TaskQueue& Instance();

    /// <summary>
    /// 将任务压入队列，并指定任务的优先级。
    /// </summary>
    /// <param name="task">要执行的函数或可调用对象。</param>
    /// <param name="priority">任务的优先级（默认：Normal）。</param>
    void Enqueue(
        std::function<void()> task,
        TaskPriority priority = TaskPriority::Normal,
        TaskCategory category = TaskCategory::General);

    /// <summary>
    /// 阻塞当前线程，直到所有待处理的任务都执行完成（基于条件变量零轮询等待）。
    /// </summary>
    void WaitAll();

    /// <summary>
    /// 获取尚未完成的任务总数，包括队列中等待执行和工作线程正在执行的任务。
    /// </summary>
    size_t PendingCount();
    TaskQueueSnapshot Snapshot();

    /// <summary>
    /// 检查是否存在高于指定优先级的待处理或活动交互任务，供 Low 维护微批次协作让路使用。
    /// </summary>
    bool HasHigherPriorityPending(TaskPriority thanPriority);

    /// <summary>
    /// 停止接收新任务，等待工作线程安全退出；当 discardPending 为 true 时丢弃尚未开始执行的新任务。
    /// </summary>
    void Shutdown(bool discardPending = false);

    /// <summary>
    /// 仅当全局 TaskQueue 已经初始化时执行 Shutdown，避免在退出清理阶段反向触发静态单例构造。
    /// </summary>
    static void ShutdownIfInitialized(bool discardPending = false);

    /// <summary>
    /// 清空所有等待中的 High 优先级任务并相应更新 pending 计数。
    /// 用于新 viewport 开始时主动丢弃旧 viewport 的缩略图请求，
    /// 避免 stale 任务占用 worker 槽位和拖慢队列 draining。
    /// 不干预已在 worker 中执行的 High 任务。
    /// </summary>
    size_t ClearHighQueue();
    size_t ClearViewportThumbnailQueue();

private:
    TaskQueue();
    ~TaskQueue();
    /// <summary>
    /// 工作线程循环：等待可运行任务，执行任务并维护各优先级的活动计数。
    /// </summary>
    void WorkerLoop();
    size_t TotalActiveLocked() const noexcept;
    bool CanRunCriticalLocked() const noexcept;
    bool CanRunHighLocked() const noexcept;
    bool CanRunNormalLocked() const noexcept;
    bool CanRunLowLocked() const noexcept;
    /// <summary>
    /// 在已持有 m_mutex 时判断是否存在满足优先级和并发限制的任务。
    /// </summary>
    bool HasRunnableTaskLocked() const;
    /// <summary>
    /// 在已持有 m_mutex 时取出一个可运行的最高优先级任务。
    /// Critical/High 使用 LIFO，使最新视口请求优先；Normal 和 Low 使用 FIFO。
    /// </summary>
    QueuedTask PopTaskLocked();
    size_t RemoveCategoryLocked(std::deque<QueuedTask>& queue, TaskCategory category);

    std::deque<QueuedTask> m_criticalQueue;
    std::deque<QueuedTask> m_highQueue;
    std::deque<QueuedTask> m_normalQueue;
    std::deque<QueuedTask> m_lowQueue;
    std::mutex m_mutex;
    std::mutex m_joinMutex;
    std::condition_variable m_cv;
    std::condition_variable m_idleCv;
    std::vector<std::thread> m_workers;
    static std::atomic<TaskQueue*> s_instance;
    std::atomic<bool> m_running{true};
    std::atomic<size_t> m_pendingCount{0};
    std::atomic<uint64_t> m_completedCount{0};
    size_t m_criticalActive = 0;
    size_t m_highActive = 0;
    size_t m_normalActive = 0;
    size_t m_lowActive = 0;
    size_t m_criticalConcurrencyLimit = 1;
    size_t m_highConcurrencyLimit = 1;
    size_t m_normalConcurrencyLimit = 1;
    size_t m_lowConcurrencyLimit = 1;
};

} // namespace mimage::task
