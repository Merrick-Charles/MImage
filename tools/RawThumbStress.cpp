// [测试工具]: 使用真实 RAW 文件并发压测 ThumbnailGenerator::GenerateFromRaw。
// 输出目录由调用方传入；不会写入源图片目录。
#include "pch.h"

#include "Image/ThumbnailGenerator.h"
#include "Image/ImageDecoder.h"

#include <atomic>
#include <iostream>

namespace {

struct TaskResult {
    bool ok = false;
    std::wstring source;
    std::wstring output;
    std::string error;
    long long elapsedMs = 0;
};

std::string Narrow(const std::wstring& value)
{
    return winrt::to_string(value);
}

bool IsRawTempFile(const fs::directory_entry& entry)
{
    if (!entry.is_regular_file()) {
        return false;
    }
    const auto name = entry.path().filename().wstring();
    return name.rfind(L"_raw_thumb_", 0) == 0 &&
        entry.path().extension() == L".tmp";
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
    if (argc < 4) {
        std::wcerr << L"Usage: RawThumbStress.exe <outputDir> <repeat> <raw1> [raw2...]\n";
        return 2;
    }

    const std::wstring outputDir = argv[1];
    const int repeat = std::max(1, _wtoi(argv[2]));
    std::vector<std::wstring> sources;
    for (int i = 3; i < argc; ++i) {
        sources.emplace_back(argv[i]);
    }

    std::error_code ec;
    fs::create_directories(outputDir, ec);
    if (ec) {
        std::cerr << "create_directories failed: " << ec.message() << "\n";
        return 3;
    }

    std::vector<std::wstring> jobs;
    jobs.reserve(sources.size() * repeat);
    for (int r = 0; r < repeat; ++r) {
        for (auto const& source : sources) {
            jobs.push_back(source);
        }
    }

    const unsigned int hardware = std::max(1u, std::thread::hardware_concurrency());
    const size_t workerCount = std::min<size_t>(
        std::max<size_t>(2, hardware >= 12 ? 6 : 4),
        jobs.size());
    std::vector<TaskResult> results(jobs.size());
    std::atomic_size_t next{ 0 };

    auto startedAll = std::chrono::steady_clock::now();
    std::vector<std::thread> workers;
    workers.reserve(workerCount);
    for (size_t worker = 0; worker < workerCount; ++worker) {
        workers.emplace_back([&]() {
            HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            const bool shouldUninitialize = SUCCEEDED(hr);
            for (;;) {
                const size_t index = next.fetch_add(1, std::memory_order_relaxed);
                if (index >= jobs.size()) {
                    break;
                }

                auto const& source = jobs[index];
                auto started = std::chrono::steady_clock::now();
                TaskResult result;
                result.source = source;
                try {
                    auto output = mimage::image::ThumbnailGenerator::GenerateFromRaw(
                        source,
                        outputDir,
                        256);
                    result.output = output;
                    if (output.empty()) {
                        result.error = "empty output";
                    }
                    else if (!fs::is_regular_file(output)) {
                        result.error = "output missing";
                    }
                    else {
                        auto decoded = mimage::image::ImageDecoder::Decode(output);
                        if (!decoded.bitmap || decoded.width <= 0 || decoded.height <= 0) {
                            result.error = "output is not decodable";
                        }
                        else {
                            result.ok = true;
                        }
                    }
                }
                catch (const std::exception& e) {
                    result.error = e.what();
                }
                catch (...) {
                    result.error = "unknown exception";
                }

                result.elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - started).count();
                results[index] = std::move(result);
            }
            if (shouldUninitialize) {
                CoUninitialize();
            }
        });
    }

    for (auto& worker : workers) {
        worker.join();
    }

    int failed = 0;
    long long maxElapsed = 0;
    for (auto const& result : results) {
        maxElapsed = std::max(maxElapsed, result.elapsedMs);
        if (!result.ok) {
            ++failed;
            std::cerr << "FAILED source=\"" << Narrow(result.source)
                << "\" error=\"" << result.error << "\" output=\""
                << Narrow(result.output) << "\" elapsedMs=" << result.elapsedMs << "\n";
        }
    }

    size_t rawTempLeftovers = 0;
    for (fs::directory_iterator it(outputDir, ec), end; !ec && it != end; it.increment(ec)) {
        if (IsRawTempFile(*it)) {
            ++rawTempLeftovers;
        }
    }

    const auto totalMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - startedAll).count();
    std::cout << "jobs=" << jobs.size()
        << " workers=" << workerCount
        << " failed=" << failed
        << " rawTempLeftovers=" << rawTempLeftovers
        << " totalMs=" << totalMs
        << " maxTaskMs=" << maxElapsed
        << "\n";

    return failed == 0 && rawTempLeftovers == 0 ? 0 : 1;
}
