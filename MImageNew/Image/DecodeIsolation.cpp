#include "pch.h"
#include "DecodeIsolation.h"
#include "DecodeSafetyLimits.h"
#include "MediaFormats.h"
#include "ThumbnailGenerator.h"
#include "SourceIoGate.h"
#include "LoadMetrics.h"
#include "Core/DiagnosticLog.h"
#include <wil/resource.h>
#include <psapi.h>

namespace mimage::image {
namespace {
std::wstring WorkerExecutable() {
    std::wstring buffer(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (!length || length >= buffer.size()) return {};
    buffer.resize(length);
    return (fs::path(buffer).parent_path() / L"MImageDecodeWorker.exe").wstring();
}
bool Matches(const MediaCacheKey& key) {
    auto current = ThumbnailGenerator::BuildCacheKey(key.sourcePath, key.targetSize);
    current.variant = key.variant;
    return current == key;
}
struct PrivateDirectory {
    fs::path parent, path;
    bool created = false, mayRemove = true;
    ~PrivateDirectory() noexcept {
        // Recursive cleanup is limited to the exact GUID directory this request
        // successfully created beneath its absolute, normalized output directory.
        try {
            if (created && mayRemove && path.parent_path() == parent &&
                path.filename().wstring().rfind(L"_decode_", 0) == 0) {
                std::error_code ignored; fs::remove_all(path, ignored);
            }
        } catch (...) { /* Cleanup must not turn a recoverable load into a crash. */ }
    }
};
struct Attributes {
    std::vector<BYTE> storage;
    LPPROC_THREAD_ATTRIBUTE_LIST list = nullptr;
    ~Attributes() { if (list) DeleteProcThreadAttributeList(list); }
};
std::string LastStage(const fs::path& directory) noexcept {
    try {
    std::ifstream input(directory / L"worker.log", std::ios::binary);
    if (!input) return {};
    input.seekg(0, std::ios::end);
    const auto size = input.tellg();
    if (size > std::streamoff(2048)) input.seekg(size - std::streamoff(2048));
    else input.seekg(0);
    std::string tail((std::istreambuf_iterator<char>(input)), {});
    auto end = tail.find_last_not_of("\r\n");
    if (end == tail.npos) return {};
    auto start = tail.find_last_of('\n', end);
    auto line = tail.substr(start == tail.npos ? 0 : start + 1,
        end - (start == tail.npos ? 0 : start + 1) + 1);
    // A byte-limited tail (or termination during a write) can cut a multibyte
    // character. Never forward invalid UTF-8 into the WinUI error conversion.
    if (!line.empty() && !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
        line.data(), static_cast<int>(line.size()), nullptr, 0))
        return "Worker stage log was truncated (UTF-8)";
    return line;
    } catch (...) { return {}; }
}
}

bool DecodeIsolation::ShouldUse(const MediaCacheKey& key) {
#ifdef MIMAGE_DECODE_WORKER
    (void)key;
    return false;
#else
    if (formats::IsVideoPath(key.sourcePath)) return true;
    wchar_t mode[16]{};
    const auto length = GetEnvironmentVariableW(L"MIMAGE_DECODE_ISOLATION", mode, 16);
    if (length && length < 16) {
        if (_wcsicmp(mode, L"off") == 0) return false;
        if (_wcsicmp(mode, L"all") == 0) return true;
        if (_wcsicmp(mode, L"raw") == 0) return formats::IsRawPath(key.sourcePath);
    }
    // Production default: always isolate RAW formats and any suspicious, corrupt-header,
    // or oversized images in MImageDecodeWorker while keeping clean small/medium images fast.
    if (formats::IsRawPath(key.sourcePath)) return true;
    return InspectFileHeaderRisk(key.sourcePath, key.sourceSize);
#endif
}

IsolatedLoad DecodeIsolation::Run(const MediaCacheKey& key, const std::wstring& outputDir,
    worker::Operation operation, const std::function<bool()>& cancel,
    std::chrono::milliseconds timeout, const std::wstring& executableOverride) {
    IsolatedLoad outcome;
    LoadMetricScope timing(LoadMetric::WorkerWait);
    LoadBudget budget(cancel, timeout);
    const auto fail = [&](LoadFailure failure) {
        outcome.handled = true; outcome.result.failure = std::move(failure);
        return outcome;
    };
    if (budget.Stop()) return fail(budget.Failure("decode worker admission"));
    const auto executable = executableOverride.empty() ? WorkerExecutable() : executableOverride;
    if (executable.empty() || GetFileAttributesW(executable.c_str()) == INVALID_FILE_ATTRIBUTES)
        return outcome;
    const auto stop = [&] { return budget.Stop(); };
    auto lease = SourceIoGate::Acquire(formats::IsRawPath(key.sourcePath) ?
        SourceIoClass::Raw : SourceIoClass::Normal, key.sourcePath, stop);
    if (!lease.IsActive() || stop()) return fail(budget.Failure("decode worker admission"));
    if (!Matches(key)) return fail({ LoadError::Changed, "source fingerprint", 0, {} });

    PrivateDirectory directory;
    wil::unique_handle job;
    wil::unique_handle process;
    bool started = false;
    const auto stopProcess = [&] {
        if (process && WaitForSingleObject(process.get(), 0) != WAIT_OBJECT_0) {
            TerminateJobObject(job.get(), ERROR_CANCELLED);
            directory.mayRemove = WaitForSingleObject(process.get(), 2000) == WAIT_OBJECT_0;
        }
    };
    try {
        directory.parent = fs::absolute(outputDir).lexically_normal();
        GUID id{};
        if (FAILED(CoCreateGuid(&id))) return outcome;
        wchar_t name[64]{}; StringFromGUID2(id, name, 64);
        directory.path = directory.parent / (std::wstring(L"_decode_") + name);
        std::error_code ec;
        directory.created = fs::create_directory(directory.path, ec);
        if (!directory.created) return outcome;
        const auto requestPath = directory.path / L"request.bin";
        worker::WriteRequest(requestPath, { key, operation });

        job.reset(CreateJobObjectW(nullptr, nullptr));
        if (!job) return outcome;
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags =
            JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_PROCESS_MEMORY;
        limits.ProcessMemoryLimit = kWorkerProcessMemoryLimitBytes;
        if (!SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
            return outcome;
        Attributes attributes;
        SIZE_T bytes = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
        if (!bytes) return outcome;
        attributes.storage.resize(bytes);
        auto list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributes.storage.data());
        if (!InitializeProcThreadAttributeList(list, 1, 0, &bytes)) return outcome;
        attributes.list = list;
        HANDLE jobHandle = job.get();
        if (!UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST,
            &jobHandle, sizeof(jobHandle), nullptr, nullptr)) return outcome;
        STARTUPINFOEXW startup{};
        startup.StartupInfo.cb = sizeof(startup);
        startup.lpAttributeList = list;
        PROCESS_INFORMATION info{};
        auto command = L"\"" + executable + L"\" \"" + requestPath.wstring() + L"\"";
        if (!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, FALSE,
            CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, directory.path.c_str(),
            &startup.StartupInfo, &info)) return outcome;
        process.reset(info.hProcess);
        wil::unique_handle thread(info.hThread);
        started = true;
        for (;;) {
            const auto wait = WaitForSingleObject(process.get(), 20);
            if (wait == WAIT_OBJECT_0) break;
            if (wait == WAIT_FAILED) {
                const auto error = GetLastError(); stopProcess();
                return fail({ LoadError::Unexpected, "decode worker wait", error, LastStage(directory.path) });
            }
            if (stop()) {
                stopProcess();
                auto failure = budget.Failure("decode worker");
                failure.detail = LastStage(directory.path);
                return fail(std::move(failure));
            }
        }
        if (stop()) return fail(budget.Failure("decode worker completion"));
        DWORD exitCode = 0;
        PROCESS_MEMORY_COUNTERS memory{};
        memory.cb = sizeof(memory);
        if (K32GetProcessMemoryInfo(process.get(), &memory, sizeof(memory)))
            outcome.workerPeakWorkingSet = memory.PeakWorkingSetSize;
        if (!GetExitCodeProcess(process.get(), &exitCode)) exitCode = GetLastError();
        if (exitCode != 0) {
            // Before ready.bin is written the worker has not called any codec.
            // Missing runtimes/version handshakes may use the established path.
            if (!fs::exists(directory.path / L"ready.bin")) return outcome;
            return fail({ LoadError::Unexpected, "decode worker exit", exitCode, LastStage(directory.path) });
        }
        auto response = worker::ReadResponse(directory.path / L"response.bin");
        outcome.workerElapsedUs = response.elapsedUs;
        try {
            const auto metricsPath = directory.path / L"metrics.json";
            if (fs::file_size(metricsPath, ec) < 65536 && !ec) {
                std::ifstream metrics(metricsPath, std::ios::binary);
                outcome.workerMetricsJson.assign(std::istreambuf_iterator<char>(metrics), {});
            }
        } catch (...) { /* Optional diagnostics never invalidate decoded media. */ }
        outcome.handled = true;
        if (!response.success) { outcome.result.failure = response.failure; return outcome; }
        if (stop()) return fail(budget.Failure("decode worker publish"));
        if (!Matches(key)) return fail({ LoadError::Changed, "source fingerprint", 0, {} });
        if (operation == worker::Operation::VideoMetadata) {
            outcome.width = response.width; outcome.height = response.height;
            return outcome;
        }
        const auto staged = ThumbnailGenerator::GetCachePath(key, directory.path.wstring());
        const auto finalPath = ThumbnailGenerator::GetCachePath(key, outputDir);
        LoadMetricScope publish(LoadMetric::CachePublish);
        if (!MoveFileExW(staged.c_str(), finalPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            return fail({ LoadError::Cache, "isolated cache publish", GetLastError(), {} });
        if (!Matches(key)) {
            fs::remove(finalPath, ec);
            return fail({ LoadError::Changed, "source fingerprint", 0, {} });
        }
        outcome.result.path = finalPath;
        return outcome;
    } catch (const std::exception& error) {
        stopProcess();
        if (!started) return outcome;
        return fail({ LoadError::Unexpected, "decode worker protocol", 0, error.what() });
    } catch (...) {
        stopProcess();
        if (!started) return outcome;
        return fail({ LoadError::Unexpected, "decode worker", 0, {} });
    }
}
}
