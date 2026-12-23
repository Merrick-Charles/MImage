#include "pch.h"
#include "Image/DecodeIsolation.h"
#include "Image/ThumbnailGenerator.h"
#include "Image/ImageDecoder.h"
#include "Image/LoadMetrics.h"
#include "Image/SourceIoGate.h"
#include <iostream>
#include <iomanip>

using namespace mimage::image;
using namespace std::chrono_literals;
static void Require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
static std::vector<char> Bytes(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), {}};
}
static std::vector<BYTE> Pixels(const fs::path& path, int& width, int& height) {
    auto decoded = ImageDecoder::Decode(path.wstring());
    Require(decoded.bitmap != nullptr, "output is not a decodable image");
    width = decoded.width; height = decoded.height;
    std::vector<BYTE> value(static_cast<size_t>(width) * height * 4);
    winrt::check_hresult(decoded.bitmap->CopyPixels(nullptr, width * 4,
        static_cast<UINT>(value.size()), value.data()));
    return value;
}
static void WriteFixture(const fs::path& path, REFGUID container, int orientation = 0,
    bool alpha = false, bool sixteen = false, int frames = 1) {
    auto factory = ImageDecoder::GetFactory();
    winrt::com_ptr<IWICStream> stream;
    winrt::check_hresult(factory->CreateStream(stream.put()));
    winrt::check_hresult(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE));
    winrt::com_ptr<IWICBitmapEncoder> encoder;
    winrt::check_hresult(factory->CreateEncoder(container, nullptr, encoder.put()));
    winrt::check_hresult(encoder->Initialize(stream.get(), WICBitmapEncoderNoCache));
    constexpr UINT width = 640, height = 480;
    const UINT channels = alpha ? 4 : 3, bytesPerChannel = sixteen ? 2 : 1;
    const UINT stride = width * channels * bytesPerChannel;
    for (int frameIndex = 0; frameIndex < frames; ++frameIndex) {
        std::vector<BYTE> pixels(stride * height);
        for (UINT y = 0; y < height; ++y) for (UINT x = 0; x < width; ++x) {
            const auto offset = static_cast<size_t>(y) * stride + x * channels * bytesPerChannel;
            for (UINT c = 0; c < channels; ++c) {
                const auto level = static_cast<BYTE>((x * (c + 1) + y * (4 - c) + frameIndex * 80) % 256);
                pixels[offset + c * bytesPerChannel] = level;
                if (sixteen) pixels[offset + c * 2 + 1] = level;
            }
        }
        winrt::com_ptr<IWICBitmap> bitmap;
        auto pixelFormat = sixteen ? GUID_WICPixelFormat48bppRGB :
            alpha ? GUID_WICPixelFormat32bppBGRA : GUID_WICPixelFormat24bppBGR;
        winrt::check_hresult(factory->CreateBitmapFromMemory(width, height, pixelFormat, stride,
            static_cast<UINT>(pixels.size()), pixels.data(), bitmap.put()));
        winrt::com_ptr<IWICBitmapFrameEncode> frame;
        winrt::check_hresult(encoder->CreateNewFrame(frame.put(), nullptr));
        winrt::check_hresult(frame->Initialize(nullptr));
        winrt::check_hresult(frame->SetSize(width, height));
        auto destination = pixelFormat;
        winrt::check_hresult(frame->SetPixelFormat(&destination));
        if (orientation) {
            winrt::com_ptr<IWICMetadataQueryWriter> metadata;
            winrt::check_hresult(frame->GetMetadataQueryWriter(metadata.put()));
            PROPVARIANT value{}; value.vt = VT_UI2; value.uiVal = static_cast<USHORT>(orientation);
            winrt::check_hresult(metadata->SetMetadataByName(L"/app1/ifd/{ushort=274}", &value));
        }
        winrt::com_ptr<IWICFormatConverter> converter;
        winrt::check_hresult(factory->CreateFormatConverter(converter.put()));
        winrt::check_hresult(converter->Initialize(bitmap.get(), destination,
            WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeMedianCut));
        winrt::check_hresult(frame->WriteSource(converter.get(), nullptr));
        winrt::check_hresult(frame->Commit());
    }
    winrt::check_hresult(encoder->Commit());
}
static std::wstring Direct(const MediaCacheKey& key, const fs::path& output,
    worker::Operation operation, LoadFailure& failure) {
    switch (operation) {
    case worker::Operation::Raw: return ThumbnailGenerator::GenerateFromRaw(key, output.wstring(), {}, &failure);
    case worker::Operation::RawHighQuality: return ThumbnailGenerator::GenerateRawPreview(key, output.wstring(), true, {}, &failure);
    default: return ThumbnailGenerator::Generate(key, output.wstring(), {}, &failure);
    }
}
static void NoStaging(const fs::path& output) {
    for (const auto& entry : fs::directory_iterator(output))
        Require(entry.path().filename().wstring().rfind(L"_decode_", 0) != 0, "worker staging directory leaked");
}
static void CrossValidate(const fs::path& source, const fs::path& root, const std::wstring& workerExe,
    worker::Operation operation, int size, MediaVariant variant, std::ostream& report, int& cases,
    bool isolatedFirst = false) {
    auto key = ThumbnailGenerator::BuildCacheKey(source.wstring(), size); key.variant = variant;
    LoadFailure baselineFailure;
    uint64_t directUs = 0, isolatedUs = 0;
    std::wstring baseline;
    IsolatedLoad isolated;
    fs::create_directories(root / L"isolated");
    const auto direct = [&] {
        const auto start = std::chrono::steady_clock::now();
        baseline = Direct(key, root / L"baseline", operation, baselineFailure);
        directUs = LoadMetrics::ElapsedUs(start);
    };
    const auto child = [&] {
        const auto start = std::chrono::steady_clock::now();
        isolated = DecodeIsolation::Run(key, (root / L"isolated").wstring(), operation, {}, 30s, workerExe);
        isolatedUs = LoadMetrics::ElapsedUs(start);
    };
    if (isolatedFirst) { child(); direct(); } else { direct(); child(); }
    Require(isolated.handled, "worker did not execute; comparison would be a false fallback pass");
    Require(baseline.empty() == isolated.result.path.empty(), "isolation changed success/failure");
    int width = 0, height = 0;
    if (!baseline.empty()) {
        Require(Bytes(baseline) == Bytes(isolated.result.path), "isolation changed encoded JPEG bytes");
        int otherWidth = 0, otherHeight = 0;
        auto a = Pixels(baseline, width, height);
        auto b = Pixels(isolated.result.path, otherWidth, otherHeight);
        Require(width == otherWidth && height == otherHeight && a == b, "isolation changed dimensions/orientation/pixels");
    } else {
        Require(baselineFailure.kind == isolated.result.failure.kind &&
            baselineFailure.stage == isolated.result.failure.stage &&
            baselineFailure.code == isolated.result.failure.code &&
            baselineFailure.detail == isolated.result.failure.detail, "worker lost structured failure");
    }
    if (cases++) report << ",\n";
    report << "{\"file\":" << std::quoted(winrt::to_string(source.filename().wstring()))
        << ",\"operation\":" << static_cast<uint32_t>(operation) << ",\"target\":" << size
        << ",\"order\":\"" << (isolatedFirst ? "isolated-first" : "direct-first") << '"'
        << ",\"success\":" << (!baseline.empty() ? "true" : "false")
        << ",\"direct_us\":" << directUs << ",\"isolated_us\":" << isolatedUs
        << ",\"worker_decode_us\":" << isolated.workerElapsedUs
        << ",\"worker_peak_working_set\":" << isolated.workerPeakWorkingSet
        << ",\"width\":" << width << ",\"height\":" << height
        << ",\"failure_kind\":" << static_cast<int>(baselineFailure.kind)
        << ",\"worker_metrics\":" << (isolated.workerMetricsJson.empty() ? "null" : isolated.workerMetricsJson) << '}';
    NoStaging(root / L"isolated");
}
static void Faults(const fs::path& root, const std::wstring& faultWorker, const std::wstring& normalWorker) {
    auto output = root / L"fault-output"; fs::create_directories(output);
    for (auto name : { L"fault-hang.bmp", L"fault-crash.bmp", L"fault-protocol.bmp", L"fault-startup.bmp", L"fault-delay.bmp", L"fault-longlog.bmp" })
        WriteFixture(root / name, GUID_ContainerFormatBmp);
    const auto hangKey = ThumbnailGenerator::BuildCacheKey((root / L"fault-hang.bmp").wstring());
    auto finalPath = ThumbnailGenerator::GetCachePath(hangKey, output.wstring());
    { std::ofstream previous(finalPath, std::ios::binary); previous << "previous cache must survive"; }
    const auto previous = Bytes(finalPath);
    const auto started = std::chrono::steady_clock::now();
    auto timedOut = DecodeIsolation::Run(hangKey, output.wstring(), worker::Operation::Standard, {}, 200ms, faultWorker);
    Require(timedOut.handled && timedOut.result.failure.kind == LoadError::Timeout,
        "hung worker was not terminated with a timeout");
    Require(LoadMetrics::ElapsedUs(started) < 3000000 && Bytes(finalPath) == previous,
        "timeout damaged old cache or failed to recover promptly");
    const auto cancelStarted = std::chrono::steady_clock::now();
    auto cancelled = DecodeIsolation::Run(hangKey, output.wstring(), worker::Operation::Standard,
        [cancelStarted] { return LoadMetrics::ElapsedUs(cancelStarted) > 100000; }, 5s, faultWorker);
    Require(cancelled.handled && cancelled.result.failure.IsCancelled() &&
        LoadMetrics::ElapsedUs(cancelStarted) < 3000000, "worker cancellation failed");
    for (auto name : { L"fault-crash.bmp", L"fault-protocol.bmp" }) {
        auto key = ThumbnailGenerator::BuildCacheKey((root / name).wstring());
        const auto value = DecodeIsolation::Run(key, output.wstring(), worker::Operation::Standard, {}, 5s, faultWorker);
        Require(value.handled && value.result.failure.kind == LoadError::Unexpected,
            "worker crash/missing protocol was silently retried in parent");
        Require(!fs::exists(ThumbnailGenerator::GetCachePath(key, output.wstring())), "fault published a cache");
    }
    // Another image must decode immediately after all failure modes.
    auto validKey = ThumbnailGenerator::BuildCacheKey((root / L"valid.bmp").wstring());
    auto recovered = DecodeIsolation::Run(validKey, output.wstring(), worker::Operation::Standard, {}, 5s, normalWorker);
    Require(recovered.handled && !recovered.result.path.empty(), "next image remained blocked after worker failure");
    auto unavailable = DecodeIsolation::Run(validKey, output.wstring(), worker::Operation::Standard,
        {}, 5s, (root / L"missing-worker.exe").wstring());
    Require(!unavailable.handled, "missing worker prevented compatibility path");
    auto staleKey = validKey; ++staleKey.sourceSize;
    auto stale = DecodeIsolation::Run(staleKey, output.wstring(), worker::Operation::Standard, {}, 5s, normalWorker);
    Require(stale.handled && stale.result.failure.kind == LoadError::Changed, "worker accepted stale fingerprint");
    auto beforeStart = DecodeIsolation::Run(validKey, output.wstring(), worker::Operation::Standard,
        [] { return true; }, 5s, normalWorker);
    Require(beforeStart.handled && beforeStart.result.failure.IsCancelled(), "pre-cancel reached codec");
    const auto startupKey = ThumbnailGenerator::BuildCacheKey((root / L"fault-startup.bmp").wstring());
    auto startup = DecodeIsolation::Run(startupKey, output.wstring(), worker::Operation::Standard, {}, 5s, faultWorker);
    Require(!startup.handled, "pre-codec startup failure did not allow compatibility route");
    const auto changingPath = root / L"fault-delay.bmp";
    const auto changingKey = ThumbnailGenerator::BuildCacheKey(changingPath.wstring());
    auto mutation = std::async(std::launch::async, [&] {
        std::this_thread::sleep_for(200ms);
        std::ofstream out(changingPath, std::ios::binary | std::ios::app); out.put('x');
    });
    const auto changed = DecodeIsolation::Run(changingKey, output.wstring(), worker::Operation::Standard, {}, 5s, faultWorker);
    mutation.get();
    Require(changed.handled && changed.result.failure.kind == LoadError::Changed &&
        !fs::exists(ThumbnailGenerator::GetCachePath(changingKey, output.wstring())), "changed source was published");
    auto longLogKey = ThumbnailGenerator::BuildCacheKey((root / L"fault-longlog.bmp").wstring());
    const auto longLog = DecodeIsolation::Run(longLogKey, output.wstring(), worker::Operation::Standard, {}, 300ms, faultWorker);
    Require(longLog.handled && longLog.result.failure.kind == LoadError::Timeout &&
        !winrt::to_hstring(longLog.result.failure.Message()).empty(), "UTF-8 log truncation broke error presentation");
    NoStaging(output);
    // Repeated attempts detect leaked process/job/thread handles in the parent.
    DWORD before = 0, after = 0; GetProcessHandleCount(GetCurrentProcess(), &before);
    for (int i = 0; i < 20; ++i) {
        auto value = DecodeIsolation::Run(validKey, output.wstring(), worker::Operation::Standard, {}, 5s, normalWorker);
        Require(!value.result.path.empty(), "repeated worker load failed");
    }
    GetProcessHandleCount(GetCurrentProcess(), &after);
    Require(after <= before + 2, "process/job/thread handles leaked");
    NoStaging(output);
    std::cout << "PASS: timeout, cancellation, crash, invalid protocol, old-cache protection, next-image recovery, staging/handle cleanup\n";
}
int wmain(int argc, wchar_t** argv) {
    try {
        Require(argc >= 4, "Usage: DecodeIsolationRegression <new-fixture-dir> <worker.exe> <fault-worker.exe> [real-raw-path ...]");
        const fs::path root = fs::absolute(argv[1]); Require(!fs::exists(root), "fixture must not exist");
        fs::create_directories(root);
        SetEnvironmentVariableW(L"MIMAGE_DECODE_ISOLATION", L"off");
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        // Check the percentile collector independently before instrumented work.
        for (uint64_t i = 1; i <= 100; ++i) LoadMetrics::Record(LoadMetric::QueueWait, i);
        const auto stats = LoadMetrics::Json();
        Require(stats.find("\"p50_us\":50,\"p95_us\":95") != stats.npos, "percentile calculation failed");
        for (uint64_t i = 1; i <= 2000; ++i) LoadMetrics::Record(LoadMetric::QueueWait, i);
        const auto bounded = LoadMetrics::Json();
        Require(bounded.find("\"count\":2100,\"window_count\":1024") != bounded.npos &&
            bounded.find("\"p50_us\":1488,\"p95_us\":1949") != bounded.npos, "metric window was not bounded");
        LoadMetrics::Reset();
        std::ofstream report(root / L"cross-validation.json", std::ios::binary);
        report << "{\"cache_state\":\"new application cache directories; OS cache uncontrolled\",\"cases\":[\n";
        int cases = 0;
        for (int orientation = 1; orientation <= 8; ++orientation) {
            auto path = root / (L"方向 空格-" + std::to_wstring(orientation) + L".jpg");
            WriteFixture(path, GUID_ContainerFormatJpeg, orientation);
            for (int size : { 128, 1600 }) CrossValidate(path, root, argv[2], worker::Operation::Standard,
                size, size == 128 ? MediaVariant::Thumbnail : MediaVariant::Preview, report, cases);
        }
        auto bitmap = root / L"valid.bmp"; WriteFixture(bitmap, GUID_ContainerFormatBmp);
        auto png = root / L"alpha.png"; WriteFixture(png, GUID_ContainerFormatPng, 0, true);
        auto tiff = root / L"16-bit.tiff"; WriteFixture(tiff, GUID_ContainerFormatTiff, 0, false, true);
        auto gif = root / L"animated.gif"; WriteFixture(gif, GUID_ContainerFormatGif, 0, false, false, 2);
        for (const auto& file : { bitmap, png, tiff, gif }) for (int size : { 128, 1600 })
            CrossValidate(file, root, argv[2], worker::Operation::Standard, size,
                size == 128 ? MediaVariant::Thumbnail : MediaVariant::Preview, report, cases);
        for (auto name : { L"broken.jpg", L"broken.cr3", L"empty.jpg" }) {
            const auto file = root / name;
            { std::ofstream out(file); if (file.filename() != L"empty.jpg") out << "corrupt media fixture"; }
            CrossValidate(file, root, argv[2], file.extension() == L".cr3" ? worker::Operation::Raw : worker::Operation::Standard,
                512, MediaVariant::Thumbnail, report, cases);
        }
        // Synthetic oversized-dimension BMP (40000x40000 = 1.6 GP) and PNG IHDR (40000x40000) bombs:
        // must be intercepted before allocating multi-GB buffers and must route to the isolation worker by default.
        auto writeOversizedBmp = [](const fs::path& path, int32_t w, int32_t h) {
            std::vector<uint8_t> bmp(54 + 64, 0);
            bmp[0] = 'B'; bmp[1] = 'M';
            uint32_t fileSize = static_cast<uint32_t>(bmp.size());
            uint32_t pixelOff = 54;
            uint32_t dibSize = 40;
            uint16_t planes = 1, bpp = 24;
            std::memcpy(&bmp[2], &fileSize, 4);
            std::memcpy(&bmp[10], &pixelOff, 4);
            std::memcpy(&bmp[14], &dibSize, 4);
            std::memcpy(&bmp[18], &w, 4);
            std::memcpy(&bmp[22], &h, 4);
            std::memcpy(&bmp[26], &planes, 2);
            std::memcpy(&bmp[28], &bpp, 2);
            std::ofstream out(path, std::ios::binary);
            out.write(reinterpret_cast<const char*>(bmp.data()), static_cast<std::streamsize>(bmp.size()));
        };
        auto writeOversizedPng = [](const fs::path& path, uint32_t w, uint32_t h) {
            auto putBe32 = [](std::vector<uint8_t>& v, uint32_t x) {
                v.push_back(static_cast<uint8_t>((x >> 24) & 0xFF));
                v.push_back(static_cast<uint8_t>((x >> 16) & 0xFF));
                v.push_back(static_cast<uint8_t>((x >> 8) & 0xFF));
                v.push_back(static_cast<uint8_t>(x & 0xFF));
            };
            auto crc32 = [](const uint8_t* data, size_t len) -> uint32_t {
                uint32_t c = 0xFFFFFFFFu;
                for (size_t i = 0; i < len; ++i) {
                    c ^= data[i];
                    for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
                }
                return ~c;
            };
            std::vector<uint8_t> png = { 0x89,'P','N','G',0x0D,0x0A,0x1A,0x0A };
            std::vector<uint8_t> ihdr = { 'I','H','D','R' };
            putBe32(ihdr, w); putBe32(ihdr, h);
            ihdr.push_back(8); ihdr.push_back(2); ihdr.push_back(0); ihdr.push_back(0); ihdr.push_back(0);
            putBe32(png, 13);
            png.insert(png.end(), ihdr.begin(), ihdr.end());
            putBe32(png, crc32(ihdr.data(), ihdr.size()));
            const uint8_t iend[12] = { 0,0,0,0,'I','E','N','D',0xAE,0x42,0x60,0x82 };
            png.insert(png.end(), std::begin(iend), std::end(iend));
            std::ofstream out(path, std::ios::binary);
            out.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
        };
        const auto bombBmp = root / L"bomb-40000x40000.bmp";
        const auto bombPng = root / L"bomb-40000x40000.png";
        writeOversizedBmp(bombBmp, 40000, 40000);
        writeOversizedPng(bombPng, 40000, 40000);
        fs::create_directories(root / L"bomb-direct");
        fs::create_directories(root / L"bomb-iso");
        for (const auto& bomb : { bombBmp, bombPng }) {
            const auto bombKey = ThumbnailGenerator::BuildCacheKey(bomb.wstring(), 512);
            LoadFailure directFail;
            const auto directOut = ThumbnailGenerator::Generate(bombKey, (root / L"bomb-direct").wstring(), {}, &directFail);
            Require(directOut.empty() && directFail.kind == LoadError::Decode,
                "oversized image bomb was not rejected with structured Decode failure");
            const auto isoBomb = DecodeIsolation::Run(bombKey, (root / L"bomb-iso").wstring(),
                worker::Operation::Standard, {}, 5s, argv[2]);
            std::cout << "Oversized bomb " << winrt::to_string(bomb.filename().wstring())
                      << ": handled=" << isoBomb.handled
                      << " kind=" << static_cast<int>(isoBomb.result.failure.kind)
                      << " peakMB=" << (isoBomb.workerPeakWorkingSet / (1024.0 * 1024.0))
                      << " msg=" << isoBomb.result.failure.Message() << '\n';
            Require(isoBomb.handled && isoBomb.result.path.empty() && isoBomb.result.failure.kind == LoadError::Decode,
                "isolated worker did not cleanly reject oversized image bomb");
            Require(isoBomb.workerPeakWorkingSet < 256ull * 1024ull * 1024ull,
                "oversized image bomb allocated excessive RAM before rejection");
        }
        // Verify default production isolation routing (env var unset):
        // normal small valid image stays fast in-process, while fake-extension corrupt, RAW, and oversized bombs isolate automatically.
        SetEnvironmentVariableW(L"MIMAGE_DECODE_ISOLATION", nullptr);
        Require(!DecodeIsolation::ShouldUse(ThumbnailGenerator::BuildCacheKey(bitmap.wstring())),
            "normal small valid image should remain on fast path by default");
        Require(DecodeIsolation::ShouldUse(ThumbnailGenerator::BuildCacheKey((root / L"broken.jpg").wstring())),
            "fake-extension corrupt JPEG must route to isolation worker by default");
        Require(DecodeIsolation::ShouldUse(ThumbnailGenerator::BuildCacheKey((root / L"broken.cr3").wstring())),
            "RAW image must route to isolation worker by default");
        Require(DecodeIsolation::ShouldUse(ThumbnailGenerator::BuildCacheKey(bombBmp.wstring())),
            "oversized BMP bomb must route to isolation worker by default");
        Require(DecodeIsolation::ShouldUse(ThumbnailGenerator::BuildCacheKey(bombPng.wstring())),
            "oversized PNG bomb must route to isolation worker by default");
        SetEnvironmentVariableW(L"MIMAGE_DECODE_ISOLATION", L"off");
        CrossValidate(root / L"missing.jpg", root, argv[2], worker::Operation::Standard,
            512, MediaVariant::Thumbnail, report, cases);
        for (int i = 4; i < argc; ++i) {
            CrossValidate(argv[i], root, argv[2], worker::Operation::Raw, 512, MediaVariant::Thumbnail, report, cases);
            CrossValidate(argv[i], root, argv[2], worker::Operation::Raw, 1600, MediaVariant::Preview, report, cases);
            CrossValidate(argv[i], root, argv[2], worker::Operation::RawHighQuality, 4096, MediaVariant::Original, report, cases);
            // Alternate execution order to expose warm-cache/order bias. This
            // still does not claim control of the operating system cache.
            for (bool isolatedFirst : { true, false, true }) {
                CrossValidate(argv[i], root, argv[2], worker::Operation::Raw, 512, MediaVariant::Thumbnail,
                    report, cases, isolatedFirst);
                CrossValidate(argv[i], root, argv[2], worker::Operation::RawHighQuality, 4096, MediaVariant::Original,
                    report, cases, isolatedFirst);
            }
        }
        Faults(root, argv[3], argv[2]);
        auto routedKey = ThumbnailGenerator::BuildCacheKey(bitmap.wstring());
        LoadFailure expectedFailure;
        auto expectedRoute = ThumbnailGenerator::Generate(routedKey, (root / L"route-baseline").wstring(), {}, &expectedFailure);
        SetEnvironmentVariableW(L"MIMAGE_DECODE_ISOLATION", L"all");
        Require(DecodeIsolation::ShouldUse(routedKey), "evaluation routing flag not applied");
        LoadFailure routedFailure;
        auto routed = ThumbnailGenerator::Generate(routedKey, (root / L"public-route").wstring(), {}, &routedFailure);
        Require(!routed.empty() && !routedFailure, "public generator isolation route failed");
        Require(Bytes(routed) == Bytes(expectedRoute), "public route changed JPEG bytes");
        const auto beforeFlight = LoadMetrics::Count(LoadMetric::WorkerWait);
        std::atomic<int> arrived{0};
        std::atomic<bool> release{false};
        std::vector<std::future<std::wstring>> callers;
        for (int i = 0; i < 6; ++i) callers.push_back(std::async(std::launch::async, [&] {
            winrt::init_apartment(winrt::apartment_type::multi_threaded);
            ++arrived; while (!release.load()) std::this_thread::yield();
            return ThumbnailGenerator::Generate(routedKey, (root / L"shared-route").wstring());
        }));
        while (arrived.load() < 6) std::this_thread::yield();
        release = true;
        for (auto& caller : callers) Require(Bytes(caller.get()) == Bytes(expectedRoute), "shared worker result changed");
        Require(LoadMetrics::Count(LoadMetric::WorkerWait) == beforeFlight + 1,
            "same-key public requests spawned duplicate workers");
        SetEnvironmentVariableW(L"MIMAGE_DECODE_ISOLATION", L"off");
        Require(!DecodeIsolation::ShouldUse(routedKey), "compatibility override not applied");
        report << "],\"fault_and_public_route_checks\":\"passed\",\"parent_metrics\":" << LoadMetrics::Json() << "}\n";
        report.close();
        std::cout << "PASS: " << cases << " exact JPEG bytes/pixels/dimensions or structured-error cross-validations\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << "FAIL: " << error.what() << '\n'; return 1; }
}
