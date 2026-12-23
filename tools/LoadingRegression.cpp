#include "pch.h"
#include "Image/MediaFlight.h"
#include "Image/ThumbnailGenerator.h"
#include "Image/ImagingApartment.h"
#include "Task/LatestRequestWorker.h"
#include "Image/ImageDecoder.h"
#include "Image/DecodeSafetyLimits.h"
#include "Image/RawDecodePolicy.h"
#include "Image/MediaFormats.h"
#include "Image/SourceIoGate.h"
#include "Image/DecodeIsolation.h"
#include "Image/ExifReader.h"
#include "Core/CacheManager.h"
#include "Task/TaskQueue.h"
#include <future>
#include <iostream>

using namespace std::chrono_literals;
using namespace mimage::image;
static void Require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }

static void TestFormatContract(const fs::path& root) {
    namespace formats = mimage::image::formats;
    const auto& accepted = formats::AcceptedExtensions();
    Require(accepted.size() == 33, "format admission unexpectedly changed");
    std::set<std::wstring> picker;
    const auto& pattern = formats::OpenDialogPattern();
    size_t begin = 0;
    while (begin < pattern.size()) {
        auto end = pattern.find(L';', begin);
        if (end == std::wstring::npos) end = pattern.size();
        Require(pattern[begin] == L'*', "picker contains a non-extension filter");
        Require(picker.insert(pattern.substr(begin + 1, end - begin - 1)).second,
            "picker contains duplicate formats");
        begin = end + 1;
    }
    Require(picker == std::set<std::wstring>(accepted.begin(), accepted.end()),
        "picker and scan admission disagree");
    const std::set<std::string> expectedRaw{
        ".dng", ".cr2", ".cr3", ".nef", ".arw", ".orf", ".rw2",
        ".pef", ".raf", ".3fr", ".mef", ".mrw", ".x3f", ".erf"};
    for (auto extension : accepted) {
        const auto narrow = winrt::to_string(extension);
        auto upper = extension;
        for (auto& ch : upper) if (ch >= L'a' && ch <= L'z') ch -= L'a' - L'A';
        Require(formats::IsAcceptedExtension(upper), "scan admission is case-sensitive");
        const auto terms = formats::SearchExtensions(narrow);
        Require(std::find(terms.begin(), terms.end(), narrow.substr(1)) != terms.end(),
            "an admitted image cannot be searched by type");
        for (const auto& term : terms)
            Require(formats::IsAcceptedExtension("." + term), "search admits an unregistered type");
        const auto widePath = L"C:\\相册.with.dot\\照片" + upper;
        const auto utf8Path = winrt::to_string(widePath);
        const bool raw = expectedRaw.contains(narrow);
        Require(formats::IsRawPath(std::wstring_view(widePath)) == raw &&
            formats::IsRawPath(std::string_view(utf8Path)) == raw,
            "preview/thumbnail/metadata/decoder RAW classification diverges");
    }
    Require(formats::SearchExtensions(".JpEg") == std::vector<std::string>{"jpg", "jpeg", "jpe", "jfif"},
        "JPEG family aliases are incomplete");
    Require(formats::SearchExtensions("TIFF") == std::vector<std::string>{"tif", "tiff"},
        "TIFF family aliases are incomplete");
    Require(formats::SearchExtensions("jpg.exe").empty() &&
        !formats::IsAcceptedExtension("jpg") && !formats::IsAcceptedExtension(".jpg ") &&
        !formats::IsRawPath("C:\\folder.cr3\\no-extension") &&
        !formats::IsRawPath(L"C:/folder.cr3/no-extension") &&
        !formats::IsRawPath("C:\\photo.cr3.jpg") &&
        formats::IsDngPath(L"C:\\image.DNG"), "extension/path boundaries disagree");
    // Exercise the actual decoder and preview dispatch with the formerly
    // search-only CR3 extension. Deliberately invalid bytes must keep a RAW
    // failure reason rather than promising codec support or failing silently.
    auto cr3 = root / L"invalid.CR3";
    { std::ofstream out(cr3); out << "not a camera file"; }
    auto decoded = ImageDecoder::DecodeAuto(cr3.wstring());
    Require(!decoded.bitmap && decoded.failure.kind == LoadError::Decode &&
        decoded.failure.stage == "RAW open" && !decoded.failure.detail.empty(),
        "CR3 decoder routing or failure details diverge");
    LoadFailure failure;
    auto key = ThumbnailGenerator::BuildCacheKey(cr3.wstring(), 1600);
    key.variant = MediaVariant::Preview;
    const auto result = ThumbnailGenerator::GeneratePreview(key, (root / L"cr3-cache").wstring(), {}, &failure);
    Require(result.empty() && failure.kind == LoadError::Decode &&
        failure.stage == "RAW open" && !failure.detail.empty(),
        "CR3 preview routing or failure details diverge");
    Require(formats::SearchExtensions("photo").size()==27 && formats::SearchExtensions("raw").size()==14 &&
        formats::SearchExtensions("video").size()==6, "media category registry diverged");
    Require(formats::IsVideoPath(std::string("C:/media/MOVIE.MP4")) &&
        !formats::IsRawPath(std::string("C:/media/MOVIE.MP4")), "video routed as RAW");
    std::cout << "PASS: 33-format picker/scan/search contract, 27 images / 14 RAW / 6 videos, UTF-8/wide paths, CR3 failure reasons\n";
}

static void TestSharedWork() {
    MediaFlight flight;
    std::promise<void> entered, release;
    auto released = release.get_future().share();
    auto owner = std::async(std::launch::async, [&] {
        return flight.Run(L"cancel-waiter", {}, [&] {
            entered.set_value(); released.wait(); return MediaLoadResult{ L"ready", {} };
        });
    });
    Require(entered.get_future().wait_for(2s) == std::future_status::ready, "owner did not start");
    std::atomic<bool> cancel = false;
    std::atomic<int> waiterChecks = 0;
    std::promise<void> waiterJoined;
    auto waiter = std::async(std::launch::async, [&] {
        return flight.Run(L"cancel-waiter", [&] {
            if (++waiterChecks == 2) waiterJoined.set_value();
            return cancel.load();
        }, []() -> MediaLoadResult {
            throw std::runtime_error("waiter unexpectedly became owner");
        });
    });
    const bool joinedOwner = waiterJoined.get_future().wait_for(2s) == std::future_status::ready;
    cancel = true;
    const bool waiterFinished = waiter.wait_for(300ms) == std::future_status::ready;
    release.set_value(); // Always release before reporting a failed assertion.
    Require(joinedOwner && waiterFinished, "cancelled waiter blocked behind decoder");
    Require(waiter.get().failure.IsCancelled(), "cancellation became permanent image failure");
    Require(owner.get().path == L"ready", "waiter cancellation stopped owner");

    auto error = flight.Run(L"error", {}, []() -> MediaLoadResult { throw std::runtime_error("codec test exception"); });
    Require(error.failure.kind == LoadError::Unexpected && !error.failure.detail.empty(), "exception lost its reason");
    Require(flight.Run(L"error", {}, [] { return MediaLoadResult{ L"recovered", {} }; }).path == L"recovered", "failed flight poisoned later loads");

    std::promise<void> timeoutEntered, timeoutRelease;
    auto timeoutReleased = timeoutRelease.get_future().share();
    auto busy = std::async(std::launch::async, [&] {
        return flight.Run(L"busy", {}, [&] {
            timeoutEntered.set_value(); timeoutReleased.wait(); return MediaLoadResult{ L"done", {} };
        });
    });
    timeoutEntered.get_future().wait();
    auto timed = flight.Run(L"busy", {}, [] { return MediaLoadResult{}; }, 40ms);
    timeoutRelease.set_value();
    Require(timed.failure.kind == LoadError::Timeout && !timed.failure.IsCancelled(), "wait budget not reported as timeout");
    Require(busy.get().path == L"done", "timeout damaged shared owner");

    std::promise<void> cancelOwnerEntered, cancelOwnerRelease, joined;
    auto ownerRelease = cancelOwnerRelease.get_future().share();
    auto cancelledOwner = std::async(std::launch::async, [&] {
        return flight.Run(L"owner-cancel", {}, [&] {
            cancelOwnerEntered.set_value(); ownerRelease.wait();
            return MediaLoadResult{ {}, { LoadError::Cancelled, "test", 0, {} } };
        });
    });
    cancelOwnerEntered.get_future().wait();
    std::atomic<int> checks = 0;
    auto liveWaiter = std::async(std::launch::async, [&] {
        return flight.Run(L"owner-cancel", [&] {
            if (++checks == 2) joined.set_value(); // Inside the owner's wait loop.
            return false;
        }, [] { return MediaLoadResult{ L"retried", {} }; });
    });
    const bool didJoin = joined.get_future().wait_for(2s) == std::future_status::ready;
    cancelOwnerRelease.set_value();
    Require(didJoin && cancelledOwner.get().failure.IsCancelled() && liveWaiter.get().path == L"retried",
        "live waiter inherited the cancelled owner's result");
}

static void WriteOrientedJpeg(const fs::path& path, USHORT direction = 6, int thumbnailDirection = -1) {
    auto factory = ImageDecoder::GetFactory();
    winrt::com_ptr<IWICStream> stream;
    winrt::check_hresult(factory->CreateStream(stream.put()));
    winrt::check_hresult(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE));
    winrt::com_ptr<IWICBitmapEncoder> encoder;
    winrt::check_hresult(factory->CreateEncoder(GUID_ContainerFormatJpeg, nullptr, encoder.put()));
    winrt::check_hresult(encoder->Initialize(stream.get(), WICBitmapEncoderNoCache));
    winrt::com_ptr<IWICBitmapFrameEncode> frame;
    winrt::check_hresult(encoder->CreateNewFrame(frame.put(), nullptr));
    winrt::check_hresult(frame->Initialize(nullptr));
    constexpr UINT width = 4096, height = 3072, stride = width * 3;
    winrt::check_hresult(frame->SetSize(width, height));
    auto format = GUID_WICPixelFormat24bppBGR;
    winrt::check_hresult(frame->SetPixelFormat(&format));
    Require(format == GUID_WICPixelFormat24bppBGR, "unexpected JPEG fixture format");
    winrt::com_ptr<IWICMetadataQueryWriter> metadata;
    winrt::check_hresult(frame->GetMetadataQueryWriter(metadata.put()));
    PROPVARIANT orientation{};
    orientation.vt = VT_UI2; orientation.uiVal = direction;
    winrt::check_hresult(metadata->SetMetadataByName(L"/app1/ifd/{ushort=274}", &orientation));
    if (thumbnailDirection >= 0) {
        // Independently laid out display pixels for orientation6. The thumbnail
        // is already upright and has its own IFD1 orientation1, unlike IFD0.
        const UINT thumbWidth = thumbnailDirection == 6 ? 128 : 96;
        const UINT thumbHeight = thumbnailDirection == 6 ? 96 : 128;
        const UINT thumbStride = thumbWidth * 3;
        std::vector<BYTE> thumbPixels(thumbStride * thumbHeight);
        const BYTE colors[4][3] = { {255,0,0}, {0,0,255}, {0,255,255}, {0,255,0} };
        const BYTE rawColors[4][3] = { {0,0,255}, {0,255,0}, {255,0,0}, {0,255,255} };
        for (UINT y = 0; y < thumbHeight; ++y) for (UINT x = 0; x < thumbWidth; ++x) {
            const auto index = (y >= thumbHeight / 2 ? 2 : 0) + (x >= thumbWidth / 2 ? 1 : 0);
            const auto* color = thumbnailDirection == 6 ? rawColors[index] : colors[index];
            std::copy_n(color, 3, &thumbPixels[y * thumbStride + x * 3]);
        }
        winrt::com_ptr<IWICBitmap> thumb;
        winrt::check_hresult(factory->CreateBitmapFromMemory(thumbWidth, thumbHeight,
            GUID_WICPixelFormat24bppBGR, thumbStride, static_cast<UINT>(thumbPixels.size()),
            thumbPixels.data(), thumb.put()));
        winrt::check_hresult(frame->SetThumbnail(thumb.get()));
        if (thumbnailDirection > 0) {
            PROPVARIANT thumbDirection{};
            thumbDirection.vt = VT_UI2; thumbDirection.uiVal = static_cast<USHORT>(thumbnailDirection);
            winrt::check_hresult(metadata->SetMetadataByName(L"/app1/thumb/{ushort=274}", &thumbDirection));
        }
    }
    std::vector<BYTE> pixels(stride * height);
    for (UINT y = 0; y < height; ++y) for (UINT x = 0; x < width; ++x) {
        auto* pixel = &pixels[y * stride + x * 3];
        pixel[0] = y >= height / 2 && x < width / 2 ? 255 : 0;
        pixel[1] = x >= width / 2 ? 255 : 0;
        pixel[2] = (y < height / 2 && x < width / 2) ||
            (y >= height / 2 && x >= width / 2) ? 255 : 0;
    }
    winrt::check_hresult(frame->WritePixels(height, stride, static_cast<UINT>(pixels.size()), pixels.data()));
    winrt::check_hresult(frame->Commit());
    winrt::check_hresult(encoder->Commit());
}

static void WriteBitmap(const fs::path& path) {
    // A real 2x2 24-bit BMP; WIC must decode and JPEG-encode these fixture bytes.
    const unsigned char bytes[] = {
        0x42,0x4d,70,0,0,0,0,0,0,0,54,0,0,0,40,0,0,0,2,0,0,0,2,0,0,0,1,0,24,0,
        0,0,0,0,16,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
        0,0,255,0,255,0,0,0,255,0,0,255,255,255,0,0 };
    std::ofstream out(path, std::ios::binary); out.write(reinterpret_cast<const char*>(bytes), sizeof(bytes));
}

static void RequireOrientationCorners(const DecodedImage& image, USHORT direction) {
    // Expected display corner order derived independently from the EXIF
    // coordinate definitions, not from the production WIC transform table.
    constexpr int corners[8][4] = {
        {0,1,2,3}, {1,0,3,2}, {3,2,1,0}, {2,3,0,1},
        {0,2,1,3}, {2,0,3,1}, {3,1,2,0}, {1,3,0,2}
    };
    constexpr BYTE colors[4][3] = { {0,0,255}, {0,255,0}, {255,0,0}, {0,255,255} };
    Require(image.bitmap && image.width > 0 && image.height > 0, "orientation matrix decode failed");
    std::vector<BYTE> pixels(image.width * image.height * 4);
    winrt::check_hresult(image.bitmap->CopyPixels(nullptr, image.width * 4,
        static_cast<UINT>(pixels.size()), pixels.data()));
    for (int corner = 0; corner < 4; ++corner) {
        int x = image.width * (corner % 2 ? 3 : 1) / 4;
        int y = image.height * (corner / 2 ? 3 : 1) / 4;
        const auto* actual = &pixels[(y * image.width + x) * 4];
        const auto* expected = colors[corners[direction - 1][corner]];
        for (int channel = 0; channel < 3; ++channel)
            if (std::abs(static_cast<int>(actual[channel]) - expected[channel]) >= 40)
                throw std::runtime_error("EXIF corner mismatch, orientation=" + std::to_string(direction));
    }
}

static void TestIoBudget() {
    Require(!SourceIoGate::Acquire(SourceIoClass::Normal, L"cancelled", [] { return true; }).IsActive(),
        "cancelled request consumed an available I/O slot");
    auto first = SourceIoGate::Acquire(SourceIoClass::Normal, L"normal-first");
    auto second = SourceIoGate::Acquire(SourceIoClass::Normal, L"normal-second");
    auto raw = SourceIoGate::Acquire(SourceIoClass::Raw, L"raw-independent");
    Require(first.IsActive() && second.IsActive() && raw.IsActive(), "I/O class budgets were coupled");
    std::atomic<bool> cancel = false;
    auto blocked = std::async(std::launch::async, [&] {
        return SourceIoGate::Acquire(SourceIoClass::Normal, L"normal-third", [&] { return cancel.load(); });
    });
    const bool respectedBudget = blocked.wait_for(60ms) == std::future_status::timeout;
    cancel = true;
    const bool cancelled = blocked.wait_for(300ms) == std::future_status::ready;
    first = {}; second = {}; // Release even if an assertion below fails.
    Require(respectedBudget && cancelled && !blocked.get().IsActive(), "normal I/O budget or cancellation failed");
    auto moved = std::move(raw);
    Require(moved.IsActive() && !raw.IsActive(), "moving an I/O lease duplicated its slot");
}

static void TestCachePruning(const fs::path& root) {
    using mimage::core::detail::PruneMediaCacheDirectory;
    const auto directory = root / L"prune-fixture";
    fs::create_directory(directory);
    const auto old = fs::file_time_type::clock::now() - 2h;
    auto file = [&](const wchar_t* name, int size, bool age = true) {
        const auto path = directory / name;
        { std::ofstream out(path, std::ios::binary); out << std::string(size, 'x'); }
        if (age) fs::last_write_time(path, old);
        return path;
    };
    const auto orphan = file(L"thumb_0000000000000001.jpg", 7);
    const auto referenced = file(L"thumb_0000000000000002.jpg", 11);
    const auto recent = file(L"thumb_0000000000000003.jpg", 13, false);
    const auto arbitraryJpeg = file(L"personal.jpg", 17);
    const auto arbitraryTemp = file(L"personal.tmp", 19);
    const auto oldStage = file(L"thumb_0000000000000001.jpg.00000001.0000000000000001.tmp", 23);
    const auto liveStage = file(L"thumb_0000000000000003.jpg.00000001.0000000000000001.tmp", 29, false);
    const auto oldRaw = file(L"_raw_thumb_00000001_0000000000000001_0000000000000002_0000000000000003.tmp", 31);
    const auto directoryWithCacheName = directory / L"thumb_0000000000000004.jpg";
    fs::create_directory(directoryWithCacheName);
    auto protectedPath = referenced.wstring();
    std::transform(protectedPath.begin(), protectedPath.end(), protectedPath.begin(),
        [](wchar_t ch) { return static_cast<wchar_t>(std::towupper(ch)); });
    const auto removed = PruneMediaCacheDirectory(directory.wstring(), { protectedPath });
    Require(removed == 61 && !fs::exists(orphan) && !fs::exists(oldStage) && !fs::exists(oldRaw),
        "unreferenced JPEG or stale owned temporary files were not pruned");
    Require(fs::exists(referenced) && fs::exists(recent) && fs::exists(liveStage) &&
        fs::exists(arbitraryJpeg) && fs::exists(arbitraryTemp) && fs::is_directory(directoryWithCacheName),
        "pruning deleted protected, fresh, unrelated files or a directory");

    const auto oldest = file(L"thumb_0000000000000005.jpg", 37);
    fs::last_write_time(oldest, old - 1h);
    const auto newer = file(L"thumb_0000000000000006.jpg", 41);
    const auto removedForBudget = PruneMediaCacheDirectory(directory.wstring(), { protectedPath }, 65);
    Require(removedForBudget == 37 && !fs::exists(oldest) && fs::exists(newer) && fs::exists(recent),
        "preview byte budget did not evict the oldest eligible JPEG first");
    Require(PruneMediaCacheDirectory(directory.wstring(), { protectedPath }, 0) == 41 &&
        fs::exists(referenced) && fs::exists(recent) && fs::exists(liveStage),
        "preview pruning did not preserve protected and recently written files");
    const auto batchDirectory = root / L"prune-batch-fixture";
    fs::create_directory(batchDirectory);
    for (unsigned int i = 0; i < 257; ++i) {
        wchar_t name[40]; swprintf_s(name, L"thumb_%016X.jpg", i);
        const auto path = batchDirectory / name;
        { std::ofstream out(path); out.put('x'); }
        fs::last_write_time(path, old);
    }
    Require(PruneMediaCacheDirectory(batchDirectory.wstring(), {}, 0) == 256 &&
        PruneMediaCacheDirectory(batchDirectory.wstring(), {}, 0) == 1,
        "cache prune deletion batch was not bounded or could not resume");
    std::cout << "PASS: cache ownership, recent publication/staging protection, case-insensitive references, byte eviction; I/O budgets/cancellation\n";
}

int wmain(int argc, wchar_t** argv) {
    try {
        Require(argc >= 2, "Usage: LoadingRegression <new-fixture-directory> [real-raw-path]");
        const fs::path root=fs::absolute(fs::path(argv[1])).lexically_normal();
        Require(!fs::exists(root), "fixture directory must not already exist");
        fs::create_directories(root);
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        TestFormatContract(root);
        TestSharedWork();
        TestIoBudget();
        TestCachePruning(root);
        LoadBudget alreadyExpired({}, 0ms);
        Require(alreadyExpired.Stop() && alreadyExpired.Failure("test").kind == LoadError::Timeout, "budget classification failed");
        Require(HresultFailure("test", static_cast<int32_t>(0x80070002)).kind == LoadError::Missing, "missing-file HRESULT lost");
        Require(HresultFailure("test", static_cast<int32_t>(0x80070005)).kind == LoadError::Access, "access HRESULT lost");

        auto bitmap = root / L"valid.bmp"; WriteBitmap(bitmap);
        auto empty = root / L"empty.jpg"; std::ofstream(empty).close();
        auto corrupt = root / L"corrupt.jpg"; { std::ofstream out(corrupt); out << "not a JPEG"; }
        auto output = root / L"cache";
        LoadFailure failure;
        auto generate = [&](const fs::path& file) {
            failure = {};
            return ThumbnailGenerator::Generate(ThumbnailGenerator::BuildCacheKey(file.wstring()), output.wstring(), {}, &failure);
        };
        Require(generate(root / L"missing.jpg").empty() && failure.kind == LoadError::Missing, "missing file has no reason");
        Require(generate(empty).empty() && failure.kind == LoadError::Empty, "empty file has no reason");
        Require(generate(corrupt).empty() && failure.kind == LoadError::Decode && failure.code != 0, "corrupt image HRESULT was swallowed");
        const auto valid = generate(bitmap);
        Require(!valid.empty() && !failure && fs::is_regular_file(valid), "valid WIC generation failed");
        Require(ImageDecoder::Decode(valid).bitmap != nullptr, "published JPEG is invalid");
        { std::ofstream brokenCache(valid, std::ios::binary | std::ios::trunc); brokenCache << "broken cache"; }
        Require(!generate(bitmap).empty() && ImageDecoder::Decode(valid).bitmap,
            "explicit retry could not replace a corrupt cache atomically");
        auto oriented = root / L"orientation-6.jpg";
        WriteOrientedJpeg(oriented);
        const auto orientationStarted = std::chrono::steady_clock::now();
        auto rotated = ImageDecoder::Decode(generate(oriented));
        const auto targetSize = ThumbnailGenerator::BuildCacheKey(oriented.wstring()).targetSize;
        Require(rotated.bitmap && rotated.width == targetSize &&
            rotated.height == static_cast<int>(targetSize * 4.0 / 3.0 + 0.5), "thumbnail lost EXIF rotation or size");
        std::vector<BYTE> rotatedPixels(rotated.width * rotated.height * 4);
        winrt::check_hresult(rotated.bitmap->CopyPixels(nullptr, rotated.width * 4,
            static_cast<UINT>(rotatedPixels.size()), rotatedPixels.data()));
        auto topLeft = &rotatedPixels[(20 * rotated.width + 20) * 4];
        auto topRight = &rotatedPixels[(20 * rotated.width + rotated.width - 20) * 4];
        Require(topLeft[0] > 200 && topLeft[2] < 50 && topRight[2] > 200 && topRight[0] < 50,
            "EXIF rotation changed pixel orientation");
        const auto orientationMs = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - orientationStarted).count();
        std::cout << "4096x3072 rotated JPEG: elapsedMs=" << orientationMs << '\n';
        Require(orientationMs < 10000, "rotated JPEG pipeline regressed to excessive repeated decoding");
        auto embedded = root / L"orientation-6-thumb-1.jpg";
        WriteOrientedJpeg(embedded, 6, 1);
        // At default gallery targetSize=512, a tiny 96x128 EXIF IFD1 thumbnail must be
        // rejected so recent camera JPEGs never produce blurry low-resolution thumbnails.
        auto embeddedHighRes = ImageDecoder::Decode(generate(embedded));
        std::cout << "IFD0=6 IFD1=1 at targetSize=" << targetSize << ": "
                  << embeddedHighRes.width << 'x' << embeddedHighRes.height << '\n';
        Require(embeddedHighRes.bitmap && embeddedHighRes.width == targetSize &&
            embeddedHighRes.height == static_cast<int>(targetSize * 4.0 / 3.0 + 0.5),
            "tiny 96x128 embedded EXIF thumbnail was not rejected for 512px target");
        RequireOrientationCorners(embeddedHighRes, 6);

        // When targetSize matches the embedded thumbnail's resolution (96px), the fast
        // embedded path is allowed and must still honor IFD1's independent orientation.
        auto generateSized = [&](const fs::path& file, int size) {
            failure = {};
            return ThumbnailGenerator::Generate(
                ThumbnailGenerator::BuildCacheKey(file.wstring(), size), output.wstring(), {}, &failure);
        };
        auto embeddedResult = ImageDecoder::Decode(generateSized(embedded, 96));
        std::cout << "IFD0=6 IFD1=1 at targetSize=96: " << embeddedResult.width << 'x' << embeddedResult.height << '\n';
        Require(embeddedResult.bitmap && embeddedResult.width == 96 && embeddedResult.height == 128,
            "embedded thumbnail was rotated using the main frame orientation");
        RequireOrientationCorners(embeddedResult, 6);
        for (int thumbnailDirection : { 6, 0, 9 }) {
            auto source = root / (L"main-6-thumb-" + std::to_wstring(thumbnailDirection) + L".jpg");
            WriteOrientedJpeg(source, 6, thumbnailDirection);
            auto result = ImageDecoder::Decode(generateSized(source, 96));
            RequireOrientationCorners(result, 6);
            Require(result.width == (thumbnailDirection == 6 ? 96 : 96) &&
                result.height == 128,
                "unknown/invalid thumbnail direction produced wrong dimensions");
            auto result512 = ImageDecoder::Decode(generate(source));
            RequireOrientationCorners(result512, 6);
            Require(result512.width == targetSize,
                "tiny embedded thumbnail leaked into 512px gallery output");
        }
        // Unit-test Shell / WIC / RAW embedded preview resolution gates directly.
        Require(!IsShellThumbnailSufficient(256, 192, 512) && !IsShellThumbnailSufficient(192, 256, 1600),
            "256x192 Explorer cache must be rejected for 512px/1600px targets");
        Require(IsShellThumbnailSufficient(683, 512, 512) && IsShellThumbnailSufficient(1600, 1200, 1200),
            "sufficiently large Shell cache bitmap should be accepted");
        Require(!IsEmbeddedWicThumbnailSufficient(160, 120, 4096, 3072, 512) &&
            !IsEmbeddedWicThumbnailSufficient(320, 240, 4096, 3072, 512),
            "tiny EXIF IFD1 thumbnails must be rejected for 512px gallery target");
        Require(IsEmbeddedWicThumbnailSufficient(96, 128, 4096, 3072, 96) &&
            IsEmbeddedWicThumbnailSufficient(160, 120, 160, 120, 512),
            "full-size or target-matching embedded WIC thumbnails should be accepted");
        Require(!IsEmbeddedRawPreviewSufficient(160, 120, 4096, 3072, 512, false) &&
            !IsEmbeddedRawPreviewSufficient(256, 192, 4096, 3072, 1600, false),
            "tiny embedded RAW thumbnails must be rejected");
        Require(IsEmbeddedRawPreviewSufficient(1616, 1080, 6000, 4000, 512, false) &&
            IsEmbeddedRawPreviewSufficient(1616, 1080, 6000, 4000, 1600, false) &&
            !IsEmbeddedRawPreviewSufficient(1616, 1080, 6000, 4000, 4096, true),
            "1080p DSLR embedded JPEG should serve fast tiers and upgrade via LibRaw on HQ");
        Require(IsEmbeddedRawPreviewSufficient(4096, 3072, 4096, 3072, 4096, true),
            "full-res 4096x3072 camera-developed RAW JPEG must be accepted for HQ preview");
        for (USHORT direction = 1; direction <= 8; ++direction) {
            auto source = root / (L"exif-corners-" + std::to_wstring(direction) + L".jpg");
            WriteOrientedJpeg(source, direction);
            RequireOrientationCorners(ImageDecoder::Decode(source.wstring(), 128), direction);
            RequireOrientationCorners(ImageDecoder::Decode(generate(source)), direction);
        }
        std::cout << "PASS: independent EXIF1-8 main/cache corners and IFD0/IFD1 direction ownership\n";
        auto staleKey = ThumbnailGenerator::BuildCacheKey(bitmap.wstring());
        { std::ofstream modified(bitmap, std::ios::binary | std::ios::app); modified.put('\0'); }
        Require(ThumbnailGenerator::Generate(staleKey, output.wstring(), {}, &failure).empty() &&
            failure.kind == LoadError::Changed && ImageDecoder::Decode(valid).bitmap,
            "source mutation published a stale fingerprint or damaged the previous cache");
        {
            // Exercise WIC on the same independent worker/apartment used by previews.
            mimage::task::LatestRequestWorker worker;
            auto request = std::make_shared<mimage::core::TimelineRequestContext>();
            std::promise<bool> decoded;
            auto completed = decoded.get_future();
            worker.Submit(request, [&] {
                ImagingApartment apartment;
                decoded.set_value(ImageDecoder::Decode(valid).bitmap != nullptr);
            }, [&] { decoded.set_value(false); });
            Require(completed.wait_for(3s) == std::future_status::ready && completed.get(), "preview worker cannot use WIC");
        }
        auto cancelled = ThumbnailGenerator::Generate(ThumbnailGenerator::BuildCacheKey(bitmap.wstring()), output.wstring(), [] { return true; }, &failure);
        Require(cancelled.empty() && failure.IsCancelled(), "cancelled request exposed a bad-image error");
        auto blocked = root / L"cache-is-a-file"; { std::ofstream out(blocked); out << "blocked"; }
        Require(ThumbnailGenerator::Generate(ThumbnailGenerator::BuildCacheKey(bitmap.wstring()), blocked.wstring(), {}, &failure).empty()
            && failure.kind == LoadError::Cache, "cache directory failure was not explained");
        auto raw = ImageDecoder::DecodeRaw(corrupt.wstring(), true);
        Require(!raw.bitmap && raw.failure && !raw.failure.detail.empty(), "LibRaw failure details were lost");
        Require(!ValidateImageDimensions(7680, 4320, "test"), "8K photo should be allowed");
        Require(!ValidateImageDimensions(8192, 6144, "test"), "50MP 8K 4:3 photo should be allowed");
        Require(!ValidateImageDimensions(11648, 8736, "test"), "100MP medium-format photo should be allowed");
        Require(!ValidateImageDimensions(16320, 12288, "test"), "200.5MP smartphone photo should be allowed");
        Require(!IsUltraHighResolution(7680, 4320) && !IsUltraHighResolution(8192, 6144),
            "8K / 50MP photos should load natively without 4K base downscale");
        Require(IsUltraHighResolution(16320, 12288) && UltraHighResBaseDecodeSize >= 7680,
            "200MP photo should use >=8K base layer plus ROI tiles");
        Require(!InspectFileHeaderRisk(oriented.wstring(), 54ull * 1024ull * 1024ull) &&
            !InspectFileHeaderRisk(oriented.wstring(), 99ull * 1024ull * 1024ull),
            "clean valid JPEG under 100MiB should not be blocked or unnecessarily isolated");
        Require(InspectFileHeaderRisk(oriented.wstring(), 100ull * 1024ull * 1024ull),
            "files >= 100MiB must isolate automatically");
        Require(ValidateImageDimensions(0, 100, "test").kind == LoadError::Decode, "0px dimension must be rejected");
        Require(ValidateImageDimensions(32769, 100, "test").kind == LoadError::Decode, "dimension > 32768 must be rejected");
        Require(ValidateImageDimensions(20000, 20000, "test").kind == LoadError::Decode, "400MP > 300MP bomb must be rejected");
        Require(ValidateImageDimensions(20000, 20000, "test").detail.find("超出安全上限") != std::string::npos,
            "oversized rejection detail must explain safety limit");

        // Real LibRaw dark-frame & midtone DNG regression:
        // Verify dark RAWs with per-channel BlackLevel (cblack) and read noise never blow out to pure white speckles.
        {
            auto writeSyntheticDng = [](const fs::path& path, const std::vector<uint16_t>& pixels, uint32_t w, uint32_t h) {
                std::vector<uint8_t> buf;
                auto put16 = [&](uint16_t v) { buf.push_back(v & 0xFF); buf.push_back((v >> 8) & 0xFF); };
                auto put32 = [&](uint32_t v) { for (int i = 0; i < 4; ++i) buf.push_back((v >> (i * 8)) & 0xFF); };
                struct Tag { uint16_t id, type; uint32_t count, value; };
                // Header: "II", 42, IFD offset = 8
                buf.push_back('I'); buf.push_back('I'); put16(42); put32(8);
                constexpr uint32_t kNumTags = 20;
                const uint32_t dataStart = 8 + 2 + kNumTags * 12 + 4;
                std::vector<uint8_t> extra;
                auto addBytes = [&](const void* ptr, size_t n) -> uint32_t {
                    while (extra.size() % 4 != 0) extra.push_back(0);
                    const uint32_t off = dataStart + static_cast<uint32_t>(extra.size());
                    const auto* b = static_cast<const uint8_t*>(ptr);
                    extra.insert(extra.end(), b, b + n);
                    return off;
                };
                const char make[] = "Synthetic";
                const char model[] = "DarkCam";
                const uint32_t makeOff = addBytes(make, sizeof(make));
                const uint32_t modelOff = addBytes(model, sizeof(model));
                const uint32_t blackVals[4] = { 512, 512, 512, 512 };
                const uint32_t blackOff = addBytes(blackVals, sizeof(blackVals));
                const int32_t colorMatrix[18] = {
                    10000,10000, 0,10000, 0,10000,
                    0,10000, 10000,10000, 0,10000,
                    0,10000, 0,10000, 10000,10000
                };
                const uint32_t cmOff = addBytes(colorMatrix, sizeof(colorMatrix));
                const uint32_t neutral[6] = { 10000,10000, 10000,10000, 10000,10000 };
                const uint32_t neutralOff = addBytes(neutral, sizeof(neutral));
                const uint32_t pixelOff = addBytes(pixels.data(), pixels.size() * sizeof(uint16_t));
                const uint32_t cfaRepeat = (2u) | (2u << 16);
                const uint32_t cfaPattern = 0u | (1u << 8) | (1u << 16) | (2u << 24); // RGGB
                const uint32_t dngVersion = 1u | (4u << 8);
                const Tag tags[kNumTags] = {
                    { 254, 4, 1, 0 },                               // NewSubfileType
                    { 256, 4, 1, w },                               // ImageWidth
                    { 257, 4, 1, h },                               // ImageLength
                    { 258, 3, 1, 16 },                              // BitsPerSample
                    { 259, 3, 1, 1 },                               // Compression (None)
                    { 262, 3, 1, 32803 },                           // Photometric (CFA)
                    { 271, 2, sizeof(make), makeOff },              // Make
                    { 272, 2, sizeof(model), modelOff },            // Model
                    { 273, 4, 1, pixelOff },                        // StripOffsets
                    { 277, 3, 1, 1 },                               // SamplesPerPixel
                    { 278, 4, 1, h },                               // RowsPerStrip
                    { 279, 4, 1, w * h * 2 },                       // StripByteCounts
                    { 33421, 3, 2, cfaRepeat },                     // CFARepeatPatternDim
                    { 33422, 1, 4, cfaPattern },                    // CFAPattern
                    { 50706, 1, 4, dngVersion },                    // DNGVersion
                    { 50714, 3, 2, cfaRepeat },                     // BlackLevelRepeatDim
                    { 50715, 4, 4, blackOff },                      // BlackLevel (per-channel cblack)
                    { 50717, 4, 1, 16383 },                         // WhiteLevel
                    { 50721, 10, 9, cmOff },                        // ColorMatrix1
                    { 50728, 5, 3, neutralOff },                    // AsShotNeutral
                };
                put16(static_cast<uint16_t>(kNumTags));
                for (const auto& t : tags) { put16(t.id); put16(t.type); put32(t.count); put32(t.value); }
                put32(0); // next IFD = 0
                buf.insert(buf.end(), extra.begin(), extra.end());
                std::ofstream out(path, std::ios::binary);
                out.write(reinterpret_cast<const char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
            };

            constexpr uint32_t kW = 64, kH = 64;
            std::vector<uint16_t> darkPixels(kW * kH);
            for (uint32_t y = 0; y < kH; ++y) {
                for (uint32_t x = 0; x < kW; ++x) {
                    // Pitch-black sensor read noise (0..8 counts above 512 black level).
                    darkPixels[y * kW + x] = static_cast<uint16_t>(512 + ((x * 7 + y * 13) % 9));
                }
            }
            // Sprinkle 32 dim highlights (~3.7% of dynamic range) so naive dark-frame heuristics are bypassed.
            for (uint32_t i = 0; i < 32; ++i) {
                darkPixels[(4 + i) * kW + (8 + (i % 16))] = 1100;
            }
            const auto darkDng = root / L"synthetic-dark.dng";
            writeSyntheticDng(darkDng, darkPixels, kW, kH);

            auto decodedDark = ImageDecoder::DecodeRaw(darkDng.wstring(), false);
            Require(decodedDark.bitmap && decodedDark.width > 0 && decodedDark.height > 0,
                "synthetic dark DNG failed to decode");
            std::vector<BYTE> bgra(static_cast<size_t>(decodedDark.width) * decodedDark.height * 4);
            winrt::check_hresult(decodedDark.bitmap->CopyPixels(
                nullptr, static_cast<UINT>(decodedDark.width * 4),
                static_cast<UINT>(bgra.size()), bgra.data()));
            uint64_t lumaSum = 0;
            size_t brightNoisePixels = 0;
            int maxChannel = 0;
            const size_t pixelCount = static_cast<size_t>(decodedDark.width) * decodedDark.height;
            for (size_t i = 0; i < pixelCount; ++i) {
                const int b = bgra[i * 4 + 0], g = bgra[i * 4 + 1], r = bgra[i * 4 + 2];
                const int peak = std::max({ r, g, b });
                if (peak > maxChannel) maxChannel = peak;
                if (peak >= 200) ++brightNoisePixels;
                lumaSum += static_cast<uint64_t>((r + g + b) / 3);
            }
            const double meanLuma = static_cast<double>(lumaSum) / static_cast<double>(pixelCount);
            std::cout << "Synthetic dark DNG: meanLuma=" << meanLuma
                      << " maxChannel=" << maxChannel
                      << " brightNoisePixels=" << brightNoisePixels << '\n';
            Require(brightNoisePixels == 0 && maxChannel < 120 && meanLuma < 10.0,
                "dark RAW blew out into bright/white noise (auto_bright or black-level bug)");

            // Normal midtone DNG (~25% linear -> ~53% sRGB) must stay well-exposed without auto_bright.
            std::vector<uint16_t> midPixels(kW * kH, static_cast<uint16_t>(512 + 3968));
            const auto midDng = root / L"synthetic-midtone.dng";
            writeSyntheticDng(midDng, midPixels, kW, kH);
            auto decodedMid = ImageDecoder::DecodeRaw(midDng.wstring(), false);
            Require(decodedMid.bitmap && decodedMid.width > 0 && decodedMid.height > 0,
                "synthetic midtone DNG failed to decode");
            std::vector<BYTE> midBgra(static_cast<size_t>(decodedMid.width) * decodedMid.height * 4);
            winrt::check_hresult(decodedMid.bitmap->CopyPixels(
                nullptr, static_cast<UINT>(decodedMid.width * 4),
                static_cast<UINT>(midBgra.size()), midBgra.data()));
            uint64_t midSum = 0;
            const size_t midCount = static_cast<size_t>(decodedMid.width) * decodedMid.height;
            for (size_t i = 0; i < midCount; ++i) {
                midSum += static_cast<uint64_t>((midBgra[i * 4 + 0] + midBgra[i * 4 + 1] + midBgra[i * 4 + 2]) / 3);
            }
            const double midMean = static_cast<double>(midSum) / static_cast<double>(midCount);
            std::cout << "Synthetic midtone DNG: meanLuma=" << midMean << '\n';
            Require(midMean >= 95.0 && midMean <= 180.0,
                "midtone RAW exposure shifted out of natural sRGB range");
        }
        if (argc > 3 && std::wstring(argv[3]) == L"--image") {
            auto main = ImageDecoder::Decode(argv[2], ThumbnailGenerator::BuildCacheKey(argv[2]).targetSize);
            auto result = ImageDecoder::Decode(generate(argv[2]));
            Require(main.bitmap && result.bitmap && result.width == main.width && result.height == main.height,
                "real image thumbnail disagrees with normalized main-frame dimensions");
            std::vector<BYTE> expected(main.width * main.height * 4), actual(expected.size());
            winrt::check_hresult(main.bitmap->CopyPixels(nullptr, main.width * 4,
                static_cast<UINT>(expected.size()), expected.data()));
            winrt::check_hresult(result.bitmap->CopyPixels(nullptr, result.width * 4,
                static_cast<UINT>(actual.size()), actual.data()));
            uint64_t difference = 0;
            for (size_t i = 0; i < expected.size(); ++i)
                difference += static_cast<uint64_t>(std::abs(static_cast<int>(expected[i]) - actual[i]));
            const double meanError = static_cast<double>(difference) / expected.size();
            Require(meanError < 8.0, "real image thumbnail pixels disagree with normalized main frame");
            std::cout << "Real JPEG orientation: " << result.width << 'x' << result.height
                << " meanPixelError=" << meanError << '\n';
        }
        else if (argc>3 && std::wstring(argv[3])==L"--video") {
            auto key=ThumbnailGenerator::BuildCacheKey(argv[2]);
            Require(DecodeIsolation::ShouldUse(key),"video escaped compulsory isolation");
            auto metadata=DecodeIsolation::Run(key,root.wstring(),worker::Operation::VideoMetadata,{},10s);
            Require(metadata.handled && !metadata.result.failure && metadata.width==320 && metadata.height==240,
                "video metadata worker dimensions failed");
            auto importedMetadata=ExifReader::Read(argv[2]);
            Require(importedMetadata.width==320 && importedMetadata.height==240 && importedMetadata.orientation==1,
                "video import metadata did not use isolated display dimensions");
            Require(!ImageDecoder::DecodeVideo(argv[2],512).bitmap,"video codec ran in host process");
            const auto video=generate(argv[2]);
            auto decoded=ImageDecoder::Decode(video);
            std::cout<<"Video thumbnail: "<<decoded.width<<'x'<<decoded.height<<" reason="<<failure.Message()<<'\n';
            Require(!video.empty() && !failure && decoded.bitmap && decoded.width>=64 && decoded.height>=48 &&
                std::abs(static_cast<double>(decoded.width)/decoded.height-4.0/3.0)<0.02,
                "video worker thumbnail failed");
            auto cancelledVideo=DecodeIsolation::Run(key,root.wstring(),worker::Operation::Standard,[]{return true;});
            Require(cancelledVideo.handled && cancelledVideo.result.failure.IsCancelled(),"video cancellation was lost");
            auto badVideo=root/L"corrupt-video.mp4";
            {std::ofstream bad(badVideo,std::ios::binary);bad<<"invalid video";}
            Require(generate(badVideo).empty() && failure,"unsupported video has no visible failure reason");
            std::cout<<"PASS: isolated real H264 video metadata/thumbnail, host refusal, cancellation and corrupt-video reason\n";
        }
        else if (argc > 2) {
            const auto started = std::chrono::steady_clock::now();
            const bool tiers = argc > 3 && std::wstring(argv[3]) == L"--tiers";
            const bool complete = tiers || (argc > 3 && std::wstring(argv[3]) == L"--complete");
            auto shouldCancel = [started, complete] { return !complete && std::chrono::steady_clock::now() - started >= 2s; };
            auto key = ThumbnailGenerator::BuildCacheKey(argv[2]);
            auto result = ThumbnailGenerator::GenerateFromRaw(key, output.wstring(), shouldCancel, &failure);
            const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
            std::cout << "Real RAW probe: elapsedMs=" << elapsed << " success=" << !result.empty()
                << " reason=" << failure.Message() << '\n';
            Require(!result.empty() || failure, "real RAW failure has no reason");
            if (argc > 3 && std::wstring(argv[3]) == L"--cancel-raw") {
                auto cancelStarted = std::chrono::steady_clock::now();
                auto cancelledRaw = ImageDecoder::DecodeRaw(argv[2], false, [cancelStarted] {
                    return std::chrono::steady_clock::now() - cancelStarted >= 2s;
                });
                auto cancelMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - cancelStarted).count();
                std::cout << "RAW process cancellation: elapsedMs=" << cancelMs << " reason=" << cancelledRaw.failure.Message() << '\n';
                Require(!cancelledRaw.bitmap && cancelledRaw.failure.IsCancelled(), "RAW processing ignored cooperative cancellation");
            }
            if (tiers) for (bool highQuality : { false, true }) {
                auto tierKey = ThumbnailGenerator::BuildCacheKey(argv[2], highQuality ? 4096 : 1600);
                tierKey.variant = highQuality ? MediaVariant::Original : MediaVariant::Preview;
                auto tierStarted = std::chrono::steady_clock::now();
                auto tier = ThumbnailGenerator::GenerateRawPreview(tierKey, output.wstring(), highQuality, {}, &failure);
                auto tierMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - tierStarted).count();
                std::cout << "RAW tier: highQuality=" << highQuality << " elapsedMs=" << tierMs
                    << " success=" << !tier.empty() << " reason=" << failure.Message() << '\n';
                Require(!tier.empty() || failure, "RAW tier failure has no reason");
                if (!tier.empty()) {
                    auto decodedTier = ImageDecoder::Decode(tier);
                    Require(decodedTier.bitmap != nullptr, "RAW tier published invalid JPEG");
                    std::vector<BYTE> tierBgra(static_cast<size_t>(decodedTier.width) * decodedTier.height * 4);
                    winrt::check_hresult(decodedTier.bitmap->CopyPixels(
                        nullptr, static_cast<UINT>(decodedTier.width * 4),
                        static_cast<UINT>(tierBgra.size()), tierBgra.data()));
                    uint64_t lumaSum = 0;
                    const size_t pxCount = static_cast<size_t>(decodedTier.width) * decodedTier.height;
                    for (size_t i = 0; i < pxCount; ++i) {
                        lumaSum += static_cast<uint64_t>((tierBgra[i * 4 + 0] + tierBgra[i * 4 + 1] + tierBgra[i * 4 + 2]) / 3);
                    }
                    const double tierMean = static_cast<double>(lumaSum) / static_cast<double>(pxCount);
                    std::cout << "  RAW tier decoded: " << decodedTier.width << 'x' << decodedTier.height
                              << " meanLuma=" << tierMean << '\n';
                    Require(std::min(decodedTier.width, decodedTier.height) >= (highQuality ? 2048 : 1024),
                        "RAW tier resolution dropped below expected threshold");
                }
            }
        }
        std::cout << "PASS: cancellable shared work, timeout, recovery, real WIC/LibRaw errors, cache admission and valid JPEG publication\n";

        // Test TaskQueue::ShutdownIfInitialized & Shutdown(true) as the final check
        // in main() since TaskQueue::Instance() is a process-wide singleton.
        mimage::task::TaskQueue::ShutdownIfInitialized(true);
        auto& queue = mimage::task::TaskQueue::Instance();
        std::promise<void> blockerEntered, blockerRelease;
        auto blockerEnteredFuture = blockerEntered.get_future();
        auto blockerReleased = blockerRelease.get_future().share();
        std::atomic<int> queuedExecuted{ 0 };
        std::atomic<bool> reentrantDestroyed{ false };
        struct ReentrantClosureGuard {
            mimage::task::TaskQueue& queue;
            std::atomic<int>& executed;
            std::atomic<bool>& destroyed;
            ReentrantClosureGuard(
                mimage::task::TaskQueue& q,
                std::atomic<int>& e,
                std::atomic<bool>& d)
                : queue(q), executed(e), destroyed(d) {}
            ReentrantClosureGuard(const ReentrantClosureGuard&) = delete;
            ReentrantClosureGuard& operator=(const ReentrantClosureGuard&) = delete;
            ~ReentrantClosureGuard() {
                (void)queue.PendingCount();
                (void)queue.Snapshot();
                queue.Enqueue([&] { executed.fetch_add(1, std::memory_order_relaxed); },
                    mimage::task::TaskPriority::Low);
                destroyed.store(true, std::memory_order_release);
            }
        };
        auto guard = std::make_shared<ReentrantClosureGuard>(
            queue, queuedExecuted, reentrantDestroyed);
        queue.Enqueue([&] {
            blockerEntered.set_value();
            blockerReleased.wait_for(5s);
        }, mimage::task::TaskPriority::Low);
        Require(blockerEnteredFuture.wait_for(3s) == std::future_status::ready, "TaskQueue blocker did not start");
        queue.Enqueue([guard, &queuedExecuted] {
            queuedExecuted.fetch_add(1, std::memory_order_relaxed);
        }, mimage::task::TaskPriority::Low);
        guard.reset();
        for (int i = 0; i < 9; ++i) {
            queue.Enqueue([&] { queuedExecuted.fetch_add(1, std::memory_order_relaxed); }, mimage::task::TaskPriority::Low);
        }
        auto shutdownTask = std::async(std::launch::async, [&] {
            queue.Shutdown(true);
        });
        const auto waitDeadline = std::chrono::steady_clock::now() + 2s;
        while (queue.PendingCount() > 1 && std::chrono::steady_clock::now() < waitDeadline) {
            std::this_thread::yield();
        }
        const size_t pendingBeforeRelease = queue.PendingCount();
        blockerRelease.set_value();
        Require(shutdownTask.wait_for(5s) == std::future_status::ready, "TaskQueue::Shutdown(true) timed out");
        Require(reentrantDestroyed.load(std::memory_order_acquire),
            "TaskQueue::Shutdown(true) did not destroy discarded closure cleanly outside mutex");
        Require(pendingBeforeRelease == 1, "TaskQueue::Shutdown(true) did not discard queued tasks");
        Require(queue.PendingCount() == 0 && queuedExecuted.load() == 0,
            "TaskQueue::Shutdown(true) executed discarded queued tasks or left pending count non-zero");
        queue.Enqueue([&] { queuedExecuted.fetch_add(1, std::memory_order_relaxed); }, mimage::task::TaskPriority::Critical);
        Require(queue.PendingCount() == 0 && queuedExecuted.load() == 0,
            "TaskQueue accepted post-shutdown enqueue");
        queue.Shutdown();
        mimage::task::TaskQueue::ShutdownIfInitialized(true);
        std::cout << "PASS: TaskQueue::Shutdown(true) discard/join/idempotency\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << "FAIL: " << error.what() << '\n'; return 1; }
}
