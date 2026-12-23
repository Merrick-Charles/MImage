#include "pch.h"
#include <winrt/Windows.Storage.FileProperties.h>
#include "Image/DecodeWorkerProtocol.h"
#include "Image/ThumbnailGenerator.h"
#include "Image/LoadMetrics.h"
#include "Core/DiagnosticLog.h"
#include <iostream>

// This binary links the production generator/decoder without the WinUI entry
// point. Its logger writes only to its request directory, never the user log.
namespace { fs::path workerLog; }
namespace mimage::core {
void DiagnosticLog::Write(const std::string& category, const std::string& message, bool) {
    try { std::ofstream out(workerLog, std::ios::app); out << '[' << category << "] " << message << '\n'; }
    catch (...) {}
}
std::wstring DiagnosticLog::GetPath() { return workerLog.wstring(); }
std::string DiagnosticLog::ReadAll() { return {}; }
bool DiagnosticLog::Clear() { return false; }
}

int wmain(int argc, wchar_t** argv) {
    using namespace mimage::image;
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    if (argc != 2) return 2;
    const fs::path requestPath(argv[1]);
    if (!requestPath.is_absolute()) return 2;
    const auto root = requestPath.parent_path();
    workerLog = root / L"worker.log";
    try {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        const auto request = worker::ReadRequest(requestPath);
        if (request.key.pipelineVersion != ThumbnailGenerator::PipelineVersion) return 3;
#ifdef MIMAGE_WORKER_TEST_FAULTS
        if (fs::path(request.key.sourcePath).filename() == L"fault-startup.bmp") return 3;
#endif
        // The parent can fall back only before this marker; all later failures
        // are terminal outcomes of this attempt, never decoded again in parent.
        { std::ofstream ready(root / L"ready.bin", std::ios::binary); ready.put('1');
          if (!ready) return 4; }
        mimage::core::DiagnosticLog::Write("WORKER", "begin image generation");
#ifdef MIMAGE_WORKER_TEST_FAULTS
        // Fault injection exists only in a separate test binary.
        const auto fault = request.key.sourcePath;
        if (fs::path(fault).filename() == L"fault-hang.bmp") Sleep(INFINITE);
        if (fs::path(fault).filename() == L"fault-crash.bmp") TerminateProcess(GetCurrentProcess(), 0xe0000001);
        if (fs::path(fault).filename() == L"fault-protocol.bmp") return 0;
        if (fs::path(fault).filename() == L"fault-delay.bmp") Sleep(500);
        if (fs::path(fault).filename() == L"fault-longlog.bmp") {
            std::string message;
            for (int i = 0; i < 2000; ++i) message += "解码";
            mimage::core::DiagnosticLog::Write("FAULT", message);
            Sleep(INFINITE);
        }
#endif
        const auto start = std::chrono::steady_clock::now();
        worker::Response response;
        std::wstring path;
        switch (request.operation) {
        case worker::Operation::Standard:
            path = ThumbnailGenerator::Generate(request.key, root.wstring(), {}, &response.failure); break;
        case worker::Operation::Raw:
            path = ThumbnailGenerator::GenerateFromRaw(request.key, root.wstring(), {}, &response.failure); break;
        case worker::Operation::RawHighQuality:
            path = ThumbnailGenerator::GenerateRawPreview(request.key, root.wstring(), true, {}, &response.failure); break;
        case worker::Operation::VideoMetadata:
            try {
                using namespace winrt::Windows::Storage;
                using namespace winrt::Windows::Storage::FileProperties;
                auto file=StorageFile::GetFileFromPathAsync(request.key.sourcePath).get();
                auto properties=file.Properties().GetVideoPropertiesAsync().get();
                response.width=properties.Width(); response.height=properties.Height();
                auto orientation=properties.Orientation();
                if (orientation==VideoOrientation::Rotate90 || orientation==VideoOrientation::Rotate270)
                    std::swap(response.width,response.height);
                if (!response.width || !response.height)
                    response.failure={LoadError::Decode,"video metadata",0,"No video dimensions available."};
            } catch (const winrt::hresult_error& error) {
                response.failure=HresultFailure("video metadata",error.code());
            }
            break;
        }
        response.success = request.operation==worker::Operation::VideoMetadata ?
            !response.failure && response.width && response.height : !path.empty();
        response.elapsedUs = LoadMetrics::ElapsedUs(start);
        { std::ofstream metrics(root / L"metrics.json", std::ios::binary); metrics << LoadMetrics::Json(); }
        if (!response.success && !response.failure)
            response.failure = { LoadError::Decode, "isolated image generation", 0, {} };
        worker::WriteResponse(root / L"response.bin", response);
        return 0;
    } catch (const std::exception& error) {
        mimage::core::DiagnosticLog::Write("WORKER", error.what()); return 5;
    } catch (...) { return 6; }
}
