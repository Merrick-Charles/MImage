#pragma once

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>

namespace mimage::image {

enum class SourceIoClass {
    Normal,
    Raw
};

// I/O 门控优先级：穿透页面专用线程与通用线程池，防止后台维护抢占当前预览与可见视口槽位
enum class SourceIoPriority : uint8_t {
    CriticalPreview = 0, // PreviewPage 当前正在打开的主图
    HighViewport    = 1, // ImageGridPage 当前可见视口缩略图
    NormalPrefetch  = 2, // 视口邻近环 & PreviewPage ±1 紧邻预取
    LowMaintenance  = 3  // 全库后台缺失缩略图维护
};

class SourceIoGate {
public:
    class Lease {
    public:
        Lease() = default;
        Lease(const Lease&) = delete;
        Lease& operator=(const Lease&) = delete;
        Lease(Lease&& other) noexcept;
        Lease& operator=(Lease&& other) noexcept;
        ~Lease();
        bool IsActive() const { return m_active; }

    private:
        friend class SourceIoGate;
        explicit Lease(SourceIoClass ioClass);
        SourceIoClass m_ioClass = SourceIoClass::Normal;
        bool m_active = false;
    };

    // 线程局部 I/O 优先级守卫（RAII）：工作线程在进入解码链前自动绑定当前任务紧急程度
    class ScopedPriority {
    public:
        explicit ScopedPriority(SourceIoPriority priority) noexcept;
        ScopedPriority(const ScopedPriority&) = delete;
        ScopedPriority& operator=(const ScopedPriority&) = delete;
        ~ScopedPriority() noexcept;

    private:
        SourceIoPriority m_previous;
    };

    static SourceIoPriority CurrentThreadPriority() noexcept;

    static Lease Acquire(
        SourceIoClass ioClass,
        const std::wstring& sourcePath,
        std::function<bool()> shouldCancel = {},
        SourceIoPriority priority = CurrentThreadPriority());

    static uint64_t AverageWaitMs(SourceIoClass ioClass);

private:
    static void Release(SourceIoClass ioClass);
};

} // namespace mimage::image
