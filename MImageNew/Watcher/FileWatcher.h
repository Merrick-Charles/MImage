// [主要功能]: 本地文件夹变动实时监控工具
#pragma once
#include <string>
#include <functional>
#include <thread>
#include <atomic>
#include <windows.h>

namespace mimage::watcher {

/// <summary>
/// 文件更改事件的枚举类型，表示文件系统的操作类型。
/// </summary>
enum class FileChangeType { Added, Removed, Modified, Renamed };

/// <summary>
/// 文件变动事件参数结构体。
/// 记录发生的变动类型以及变动相关的文件路径。
/// </summary>
struct FileChangeEvent {
    FileChangeType type;         // 事件的类型
    std::wstring   filePath;     // 受影响的文件路径（若是重命名，则为新路径）
    std::wstring   oldPath;      // 若为重命名操作，记录旧的文件路径
};

/// <summary>
/// FileWatcher 类提供了监控本地文件夹（及子文件夹）内容变动的功能。
/// 内部在独立工作线程中阻塞调用 ReadDirectoryChangesW，并通过 CancelIoEx 安全停止读取。
/// </summary>
class FileWatcher {
public:
    using Callback = std::function<void(const FileChangeEvent&)>;
    FileWatcher();
    ~FileWatcher();

    /// <summary>
    /// 开始递归监控指定的文件夹，并在发生变动时触发回调。
    /// </summary>
    /// <param name="folderPath">要监控的绝对目录路径。</param>
    /// <param name="callback">文件发生变动时的回调函数。</param>
    /// <returns>启动监控是否成功。</returns>
    bool Watch(const std::wstring& folderPath, Callback callback);

    /// <summary>
    /// 停止对目录的监控，释放内核句柄并等待后台线程安全退出。
    /// </summary>
    void Stop();

    /// <summary>
    /// 返回当前 FileWatcher 是否正在执行监控任务。
    /// </summary>
    bool IsWatching() const { return m_watching.load(); }
private:
    /// <summary>
    /// 后台工作线程的事件循环。
    /// 负责解析 ReadDirectoryChangesW 返回的数据、配对重命名事件并派发回调。
    /// </summary>
    void WatchLoop();
    std::wstring m_folderPath;
    Callback m_callback;
    HANDLE m_directoryHandle = INVALID_HANDLE_VALUE;
    std::thread m_watchThread;
    std::atomic<bool> m_watching{false};
};

} // namespace mimage::watcher
