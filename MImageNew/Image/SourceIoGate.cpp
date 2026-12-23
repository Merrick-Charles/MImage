#include "pch.h"
#include "SourceIoGate.h"
#include "LoadMetrics.h"
#include "Core/DiagnosticLog.h"
#include <array>

namespace mimage::image {

namespace {

thread_local SourceIoPriority g_tlsIoPriority = SourceIoPriority::NormalPrefetch;

constexpr size_t PriorityIndex(SourceIoPriority priority) noexcept
{
    const auto idx = static_cast<size_t>(priority);
    return idx < 4 ? idx : 3;
}

const char* PriorityName(SourceIoPriority priority) noexcept
{
    switch (priority) {
    case SourceIoPriority::CriticalPreview: return "critical-preview";
    case SourceIoPriority::HighViewport:    return "high-viewport";
    case SourceIoPriority::NormalPrefetch:  return "normal-prefetch";
    case SourceIoPriority::LowMaintenance:  return "low-maintenance";
    default:                                return "normal-prefetch";
    }
}

struct GateState {
    std::mutex mutex;
    std::condition_variable changed;
    size_t active = 0;
    size_t limit = 1;
    std::array<size_t, 4> waitingByPriority{ 0, 0, 0, 0 };
    std::atomic<uint64_t> totalWaitMs{ 0 };
    std::atomic<uint64_t> acquireCount{ 0 };
};

bool HasHigherPriorityWaiterLocked(const GateState& state, SourceIoPriority priority) noexcept
{
    const size_t myIdx = PriorityIndex(priority);
    for (size_t i = 0; i < myIdx; ++i) {
        if (state.waitingByPriority[i] > 0) {
            return true;
        }
    }
    return false;
}

struct ScopedPriorityWaiter {
    GateState& state;
    size_t index;
    ScopedPriorityWaiter(GateState& s, SourceIoPriority p) noexcept
        : state(s), index(PriorityIndex(p))
    {
        ++state.waitingByPriority[index];
    }
    ~ScopedPriorityWaiter() noexcept
    {
        if (state.waitingByPriority[index] > 0) {
            --state.waitingByPriority[index];
        }
    }
};

GateState& NormalGate()
{
    static GateState state{ {}, {}, 0, 2 };
    return state;
}

GateState& RawGate()
{
    static GateState state{ {}, {}, 0, 1 };
    return state;
}

GateState& StateFor(SourceIoClass ioClass)
{
    return ioClass == SourceIoClass::Raw ? RawGate() : NormalGate();
}

const char* NameFor(SourceIoClass ioClass)
{
    return ioClass == SourceIoClass::Raw ? "raw" : "normal";
}

std::atomic<uint64_t> g_waitLogOrdinal{ 0 };

} // namespace

SourceIoGate::ScopedPriority::ScopedPriority(SourceIoPriority priority) noexcept
    : m_previous(g_tlsIoPriority)
{
    g_tlsIoPriority = priority;
}

SourceIoGate::ScopedPriority::~ScopedPriority() noexcept
{
    g_tlsIoPriority = m_previous;
}

SourceIoPriority SourceIoGate::CurrentThreadPriority() noexcept
{
    return g_tlsIoPriority;
}

SourceIoGate::Lease::Lease(SourceIoClass ioClass)
    : m_ioClass(ioClass),
      m_active(true)
{
}

SourceIoGate::Lease::Lease(Lease&& other) noexcept
    : m_ioClass(other.m_ioClass),
      m_active(other.m_active)
{
    other.m_active = false;
}

SourceIoGate::Lease& SourceIoGate::Lease::operator=(Lease&& other) noexcept
{
    if (this != &other) {
        if (m_active) {
            SourceIoGate::Release(m_ioClass);
        }
        m_ioClass = other.m_ioClass;
        m_active = other.m_active;
        other.m_active = false;
    }
    return *this;
}

SourceIoGate::Lease::~Lease()
{
    if (m_active) {
        SourceIoGate::Release(m_ioClass);
    }
}

SourceIoGate::Lease SourceIoGate::Acquire(
    SourceIoClass ioClass,
    const std::wstring& sourcePath,
    std::function<bool()> shouldCancel,
    SourceIoPriority priority)
{
    auto& state = StateFor(ioClass);
    LoadMetricScope waitMetric(ioClass == SourceIoClass::Raw ? LoadMetric::RawIoWait : LoadMetric::NormalIoWait);
    const auto start = std::chrono::steady_clock::now();
    size_t activeAfterAcquire = 0;
    {
        std::unique_lock<std::mutex> lock(state.mutex);
        ScopedPriorityWaiter waiterRegistration(state, priority);
        while (state.active >= state.limit || HasHigherPriorityWaiterLocked(state, priority)) {
            if (shouldCancel && shouldCancel()) {
                core::DiagnosticLog::Write(
                    "IOGATE",
                    std::string("cancel wait class=") + NameFor(ioClass) +
                    " priority=" + PriorityName(priority) +
                    " source=" + winrt::to_string(sourcePath));
                return Lease();
            }
            state.changed.wait_for(lock, std::chrono::milliseconds(25));
        }
        // A request may be cancelled before entry or while the last lease exits.
        // Do not consume an available slot for obsolete decode work.
        if (shouldCancel && shouldCancel()) return Lease();
        ++state.active;
        activeAfterAcquire = state.active;
    }

    const auto waitMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start).count();
    state.totalWaitMs.fetch_add(
        static_cast<uint64_t>(std::max<int64_t>(0, waitMs)),
        std::memory_order_relaxed);
    state.acquireCount.fetch_add(1, std::memory_order_relaxed);
    if (waitMs > 25) {
        auto ordinal = g_waitLogOrdinal.fetch_add(1, std::memory_order_relaxed);
        if (ordinal % 16 == 0) {
            core::DiagnosticLog::Write(
                "IOGATE",
                std::string("acquire class=") + NameFor(ioClass) +
                " priority=" + PriorityName(priority) +
                " waitMs=" + std::to_string(waitMs) +
                " active=" + std::to_string(activeAfterAcquire) +
                " limit=" + std::to_string(state.limit) +
                " source=" + winrt::to_string(sourcePath));
        }
    }
    return Lease(ioClass);
}

uint64_t SourceIoGate::AverageWaitMs(SourceIoClass ioClass)
{
    auto& state = StateFor(ioClass);
    auto count = state.acquireCount.load(std::memory_order_relaxed);
    if (count == 0) {
        return 0;
    }
    return state.totalWaitMs.load(std::memory_order_relaxed) / count;
}

void SourceIoGate::Release(SourceIoClass ioClass)
{
    auto& state = StateFor(ioClass);
    {
        std::lock_guard<std::mutex> lock(state.mutex);
        if (state.active > 0) {
            --state.active;
        }
    }
    // Wake all waiters so the highest-priority waiter claims the freed slot first
    state.changed.notify_all();
}

} // namespace mimage::image
