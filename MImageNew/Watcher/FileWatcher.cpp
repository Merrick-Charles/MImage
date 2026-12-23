// [主要功能]: 本地文件夹变动实时监控工具实现
#include "pch.h"
#include "FileWatcher.h"
#include "Image/MediaFormats.h"
#include <filesystem>

namespace fs = std::filesystem;

namespace mimage::watcher {
namespace {

std::wstring JoinWatchPath(const std::wstring& folder, const std::wstring& child)
{
    if (folder.empty()) return child;
    if (folder.back() == L'\\' || folder.back() == L'/') {
        return folder + child;
    }
    return folder + L"\\" + child;
}

} // namespace

// ---------------------------------------------------------------------------
// Construction / Destruction
// ---------------------------------------------------------------------------
FileWatcher::FileWatcher() = default;

FileWatcher::~FileWatcher()
{
    Stop();
}

// ---------------------------------------------------------------------------
// Start watching a folder recursively.
// Returns true on success.
// ---------------------------------------------------------------------------
/// <summary>
/// 启动监控任务的核心逻辑。
/// 获取目录句柄，并启动独立工作线程执行阻塞式目录变更读取。
/// </summary>
bool FileWatcher::Watch(const std::wstring& folderPath, Callback callback)
{
    if (m_watching.load(std::memory_order_acquire)) return false;
    if (!callback) return false;

    m_folderPath = folderPath;
    while (m_folderPath.size() > 3 && (m_folderPath.back() == L'\\' || m_folderPath.back() == L'/')) {
        m_folderPath.pop_back();
    }
    m_callback   = std::move(callback);

    // The blocking read runs on m_watchThread; Stop cancels it with CancelIoEx.
    m_directoryHandle = CreateFileW(
        folderPath.c_str(),
        FILE_LIST_DIRECTORY,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS,
        nullptr);

    if (m_directoryHandle == INVALID_HANDLE_VALUE)
    {
        OutputDebugStringA("[FileWatcher] CreateFileW failed\n");
        return false;
    }

    m_watching.store(true, std::memory_order_release);
    m_watchThread = std::thread([this] { WatchLoop(); });

    return true;
}

// ---------------------------------------------------------------------------
// Stop watching and tear down resources.
// ---------------------------------------------------------------------------
/// <summary>
/// 停止监控逻辑。
/// 取消工作线程上挂起的目录读取，等待线程结束后关闭目录句柄。
/// </summary>
void FileWatcher::Stop()
{
    if (!m_watching.exchange(false)) return; // already stopped

    if (m_directoryHandle != INVALID_HANDLE_VALUE)
    {
        CancelIoEx(m_directoryHandle, nullptr);
    }

    if (m_watchThread.joinable())
    {
        m_watchThread.join();
    }

    if (m_directoryHandle != INVALID_HANDLE_VALUE)
    {
        CloseHandle(m_directoryHandle);
        m_directoryHandle = INVALID_HANDLE_VALUE;
    }
}

// ---------------------------------------------------------------------------
// Background thread - read directory change notifications and dispatch.
// ---------------------------------------------------------------------------
/// <summary>
/// 后台监控线程的核心事件循环。
/// 循环阻塞读取文件系统变更，解析 FILE_NOTIFY_INFORMATION，配对重命名记录，
/// 过滤非图片文件并派发给上层批处理防抖队列。
/// </summary>
void FileWatcher::WatchLoop()
{
    // 降低监控线程 OS 优先级，绝不抢占前台 UI 渲染或主解码
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);

    // Buffer must be DWORD-aligned
    static constexpr DWORD kBufferSize = 64 * 1024;
    alignas(DWORD) BYTE buffer[kBufferSize];

    while (m_watching.load(std::memory_order_acquire))
    {
        DWORD bytesReturned = 0;
        BOOL success = ReadDirectoryChangesW(
            m_directoryHandle,
            buffer,
            kBufferSize,
            TRUE, // watch subtree
            FILE_NOTIFY_CHANGE_FILE_NAME |
                FILE_NOTIFY_CHANGE_DIR_NAME |
                FILE_NOTIFY_CHANGE_SIZE |
                FILE_NOTIFY_CHANGE_LAST_WRITE |
                FILE_NOTIFY_CHANGE_ATTRIBUTES,
            &bytesReturned,
            nullptr,
            nullptr);

        if (!success)
        {
            if (m_watching.load(std::memory_order_acquire)) {
                OutputDebugStringA("[FileWatcher] ReadDirectoryChangesW failed\n");
            }
            break;
        }
        if (bytesReturned == 0) {
            OutputDebugStringA("[FileWatcher] ReadDirectoryChangesW buffer overflow (bytesReturned=0)\n");
            continue;
        }

        const auto dispatchEvent = [&](const FileChangeEvent& event) {
            if (m_callback && m_watching.load(std::memory_order_acquire)) {
                try {
                    m_callback(event);
                }
                catch (const std::exception& e) {
                    OutputDebugStringA(("[FileWatcher] Callback exception: " + std::string(e.what())).c_str());
                }
                catch (...) {
                    OutputDebugStringA("[FileWatcher] Unknown callback exception\n");
                }
            }
        };

        // Parse FILE_NOTIFY_INFORMATION records with explicit bounds validation
        DWORD offset = 0;
        while (offset + offsetof(FILE_NOTIFY_INFORMATION, FileName) <= bytesReturned)
        {
            const auto* fni = reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(buffer + offset);
            const DWORD availableBytes = bytesReturned - offset - static_cast<DWORD>(offsetof(FILE_NOTIFY_INFORMATION, FileName));
            if (fni->FileNameLength > availableBytes) {
                break;
            }

            const DWORD nextEntryOffset = fni->NextEntryOffset;
            auto advanceFrom = [&](const FILE_NOTIFY_INFORMATION* cur, DWORD curOffset) -> bool {
                if (cur->NextEntryOffset == 0) return false;
                if (cur->NextEntryOffset < sizeof(FILE_NOTIFY_INFORMATION) || cur->NextEntryOffset > bytesReturned - curOffset) {
                    return false;
                }
                offset = curOffset + cur->NextEntryOffset;
                return true;
            };

            std::wstring fileName(fni->FileName, fni->FileNameLength / sizeof(wchar_t));
            std::wstring fullPath = JoinWatchPath(m_folderPath, fileName);

            // Early filter: skip non-media temporary/system files (e.g. .tmp, .txt, .crdownload, Thumbs.db)
            auto ext = fs::path(fullPath).extension().wstring();
            if (!ext.empty() && !mimage::image::formats::IsAcceptedExtension(ext)) {
                if (!advanceFrom(fni, offset)) break;
                continue;
            }

            FileChangeType changeType;
            if (fni->Action == FILE_ACTION_RENAMED_OLD_NAME) {
                // Check if immediately followed by RENAMED_NEW_NAME
                if (nextEntryOffset != 0 &&
                    nextEntryOffset >= sizeof(FILE_NOTIFY_INFORMATION) &&
                    nextEntryOffset <= bytesReturned - offset) {
                    const DWORD nextOffset = offset + nextEntryOffset;
                    if (nextOffset + offsetof(FILE_NOTIFY_INFORMATION, FileName) <= bytesReturned) {
                        const auto* nextFni = reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(buffer + nextOffset);
                        const DWORD nextAvail = bytesReturned - nextOffset - static_cast<DWORD>(offsetof(FILE_NOTIFY_INFORMATION, FileName));
                        if (nextFni->FileNameLength <= nextAvail && nextFni->Action == FILE_ACTION_RENAMED_NEW_NAME) {
                            // Contiguous paired rename!
                            std::wstring newFileName(nextFni->FileName, nextFni->FileNameLength / sizeof(wchar_t));
                            std::wstring newFullPath = JoinWatchPath(m_folderPath, newFileName);

                            auto newExt = fs::path(newFullPath).extension().wstring();
                            if (newExt.empty() || mimage::image::formats::IsAcceptedExtension(newExt)) {
                                FileChangeEvent event;
                                event.type = FileChangeType::Renamed;
                                event.oldPath = fullPath;
                                event.filePath = newFullPath;
                                dispatchEvent(event);
                            } else {
                                // Accepted image/folder renamed to non-media extension (e.g. .jpg -> .tmp): remove old item
                                FileChangeEvent event;
                                event.type = FileChangeType::Removed;
                                event.filePath = fullPath;
                                dispatchEvent(event);
                            }

                            if (!advanceFrom(nextFni, nextOffset)) break;
                            continue;
                        }
                    }
                }
                // Not followed by RENAMED_NEW_NAME: moved out of watched directory
                changeType = FileChangeType::Removed;
            }
            else if (fni->Action == FILE_ACTION_RENAMED_NEW_NAME) {
                // Orphaned RENAMED_NEW_NAME: moved in from outside watched directory
                changeType = FileChangeType::Added;
            }
            else if (fni->Action == FILE_ACTION_ADDED) {
                changeType = FileChangeType::Added;
            }
            else if (fni->Action == FILE_ACTION_REMOVED) {
                changeType = FileChangeType::Removed;
            }
            else {
                changeType = FileChangeType::Modified;
            }

            // Fire callback to PhotoManager debounced batch collector
            {
                FileChangeEvent event;
                event.type     = changeType;
                event.filePath = fullPath;
                dispatchEvent(event);
            }

            if (!advanceFrom(fni, offset)) break;
        }
    }
}

} // namespace mimage::watcher
