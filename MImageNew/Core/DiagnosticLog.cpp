// [主要功能]: 诊断日志记录工具实现，用于调试输出
#include "pch.h"
#include "DiagnosticLog.h"
#include "Image/LoadMetrics.h"

namespace mimage::core {
namespace {
    constexpr uintmax_t MaxLogBytes = 8ULL * 1024ULL * 1024ULL;
    constexpr int RetentionDays = 3;
    std::mutex g_logMutex;
    std::ofstream g_logStream;
    std::wstring g_logPath;
    uintmax_t g_logBytes = 0;
    uint32_t g_pendingFlushLines = 0;
    std::string g_lastPruneDate;

    std::string Timestamp()
    {
        auto now = std::chrono::system_clock::now();
        auto time = std::chrono::system_clock::to_time_t(now);
        std::tm local{};
        localtime_s(&local, &time);

        auto milliseconds = std::chrono::duration_cast<std::chrono::milliseconds>(
            now.time_since_epoch()) % 1000;

        char buffer[40]{};
        std::snprintf(
            buffer,
            sizeof(buffer),
            "%04d-%02d-%02d %02d:%02d:%02d.%03lld",
            local.tm_year + 1900,
            local.tm_mon + 1,
            local.tm_mday,
            local.tm_hour,
            local.tm_min,
            local.tm_sec,
            static_cast<long long>(milliseconds.count()));
        return buffer;
    }

    std::tm LocalTimeNow()
    {
        auto now = std::chrono::system_clock::now();
        auto time = std::chrono::system_clock::to_time_t(now);
        std::tm local{};
        localtime_s(&local, &time);
        return local;
    }

    std::string DateStamp(std::tm const& local)
    {
        char buffer[16]{};
        std::snprintf(
            buffer,
            sizeof(buffer),
            "%04d-%02d-%02d",
            local.tm_year + 1900,
            local.tm_mon + 1,
            local.tm_mday);
        return buffer;
    }

    std::wstring BaseLogDirectory()
    {
        PWSTR localAppData = nullptr;
        if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &localAppData))) {
            return L".";
        }

        std::wstring basePath(localAppData);
        CoTaskMemFree(localAppData);
        basePath += L"\\MImage";

        std::error_code ec;
        fs::create_directories(basePath, ec);
        return basePath;
    }

    std::wstring LogPathForDate(std::tm const& local)
    {
        return BaseLogDirectory() + L"\\diagnostics_" +
            winrt::to_hstring(DateStamp(local)).c_str() + std::wstring(L".log");
    }

    bool IsDiagnosticLogFile(fs::path const& path)
    {
        auto filename = path.filename().wstring();
        return (filename.rfind(L"diagnostics_", 0) == 0 &&
                path.extension() == L".log") ||
            filename == L"diagnostics.log";
    }

    void PruneOldLogsLocked()
    {
        auto local = LocalTimeNow();
        auto today = DateStamp(local);
        if (g_lastPruneDate == today) {
            return;
        }
        g_lastPruneDate = today;

        auto basePath = BaseLogDirectory();
        auto cutoff = fs::file_time_type::clock::now() - std::chrono::hours(24 * RetentionDays);
        std::error_code ec;
        for (auto const& entry : fs::directory_iterator(basePath, ec)) {
            if (ec) {
                break;
            }
            if (!entry.is_regular_file(ec) || !IsDiagnosticLogFile(entry.path())) {
                continue;
            }
            auto writeTime = entry.last_write_time(ec);
            if (!ec && writeTime < cutoff) {
                fs::remove(entry.path(), ec);
                ec.clear();
            }
        }
    }
}

// [核心方法]: 获取日志文件的路径。默认存储在 LocalAppData\MImage 目录下
std::wstring DiagnosticLog::GetPath()
{
    return LogPathForDate(LocalTimeNow());
}

// [内部方法]: 检查日志文件大小，如果超出设定的最大阈值（MaxLogBytes），则清空重置日志
void DiagnosticLog::RotateIfNeededLocked(const std::wstring& path)
{
    if (g_logBytes < MaxLogBytes) {
        return;
    }

    if (g_logStream.is_open()) {
        g_logStream.close();
    }
    g_logStream.open(fs::path(path), std::ios::trunc);
    g_logBytes = 0;
    g_pendingFlushLines = 0;
    if (g_logStream) {
        auto marker = Timestamp() + " [LOG] diagnostic log rotated\n";
        g_logStream << marker;
        g_logStream.flush();
        g_logBytes = marker.size();
    }
}

// [核心方法]: 线程安全地向日志文件写入带时间戳、线程ID、分类和消息内容的日志
void DiagnosticLog::Write(const std::string& category, const std::string& message, bool flush)
{
    std::lock_guard<std::mutex> lock(g_logMutex);
    auto path = GetPath();
    PruneOldLogsLocked();
    if (g_logPath != path && g_logStream.is_open()) {
        g_logStream.flush();
        g_logStream.close();
        g_pendingFlushLines = 0;
    }
    if (!g_logStream.is_open()) {
        std::error_code ec;
        g_logBytes = fs::file_size(path, ec);
        if (ec) g_logBytes = 0;
        g_logStream.open(fs::path(path), std::ios::app);
        g_logPath = path;
    }
    RotateIfNeededLocked(path);

    std::ostringstream line;
    line << Timestamp()
        << " [T" << GetCurrentThreadId() << "]"
        << " [" << category << "] "
        << message << "\n";

    auto text = line.str();
    if (g_logStream) {
        g_logStream << text;
        g_logBytes += text.size();
        if (++g_pendingFlushLines >= 16 || flush) {
            g_logStream.flush();
            g_pendingFlushLines = 0;
        }
    }
    OutputDebugStringA(text.c_str());
}

// [核心方法]: 读取全部日志内容作为字符串返回（线程安全）
std::string DiagnosticLog::ReadAll()
{
    std::lock_guard<std::mutex> lock(g_logMutex);
    PruneOldLogsLocked();
    if (g_logStream.is_open()) {
        g_logStream.flush();
        g_pendingFlushLines = 0;
    }

    auto basePath = BaseLogDirectory();
    std::vector<fs::path> paths;
    std::error_code ec;
    for (auto const& entry : fs::directory_iterator(basePath, ec)) {
        if (ec) {
            break;
        }
        if (entry.is_regular_file(ec) && IsDiagnosticLogFile(entry.path())) {
            paths.push_back(entry.path());
        }
    }
    std::sort(paths.begin(), paths.end());

    std::ostringstream output;
    for (auto const& path : paths) {
        std::ifstream log(path, std::ios::binary);
        if (!log) {
            continue;
        }
        output << "----- " << path.filename().string() << " -----\n";
        output << log.rdbuf();
        output << "\n";
    }
    output << "[LOAD_METRICS] " << image::LoadMetrics::Json() << '\n';
    return output.str();
}

// [核心方法]: 清空日志文件并重置文件流，返回操作是否成功（线程安全）
bool DiagnosticLog::Clear()
{
    std::lock_guard<std::mutex> lock(g_logMutex);
    if (g_logStream.is_open()) {
        g_logStream.close();
    }
    auto basePath = BaseLogDirectory();
    std::error_code ec;
    for (auto const& entry : fs::directory_iterator(basePath, ec)) {
        if (ec) {
            break;
        }
        if (entry.is_regular_file(ec) && IsDiagnosticLogFile(entry.path())) {
            fs::remove(entry.path(), ec);
            ec.clear();
        }
    }
    g_logPath = GetPath();
    g_logStream.open(fs::path(g_logPath), std::ios::trunc);
    g_logBytes = 0;
    g_pendingFlushLines = 0;
    return static_cast<bool>(g_logStream);
}

} // namespace mimage::core
