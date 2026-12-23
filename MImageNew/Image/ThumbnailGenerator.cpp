// [主要功能]: 高性能缩略图生成器实现
#include "pch.h"
#include "MediaFormats.h"
#include <libraw/libraw.h>
#include "ThumbnailGenerator.h"
#include "ImageDecoder.h"
#include "SourceIoGate.h"
#include "MediaFlight.h"
#include "MediaTrace.h"
#include "LoadMetrics.h"
#include "DecodeIsolation.h"
#include "DecodeSafetyLimits.h"
#include "RawDecodePolicy.h"
#include "Core/DiagnosticLog.h"

#include <memory>
#include <shobjidl_core.h>
#pragma comment(lib, "gdi32.lib")

namespace mimage::image {

// ===========================================================================
//  Helper: FNV-1a 64-bit hash of a wstring (for thumbnail filenames)
// ===========================================================================
static uint64_t FnvHashWstring(const std::wstring& s) {
    constexpr uint64_t FNV_OFFSET = 14695981039346656037ULL;
    constexpr uint64_t FNV_PRIME  = 1099511628211ULL;
    uint64_t hash = FNV_OFFSET;
    auto bytes = reinterpret_cast<const uint8_t*>(s.data());
    size_t byteCount = s.size() * sizeof(wchar_t);
    for (size_t i = 0; i < byteCount; ++i) {
        hash ^= bytes[i];
        hash *= FNV_PRIME;
    }
    return hash;
}

// ===========================================================================
//  Helper: build output filename "thumb_{hash}.jpg"
// ===========================================================================
static uint64_t HashCacheKey(const MediaCacheKey& key) {
    uint64_t hash = FnvHashWstring(key.sourcePath);
    auto combine = [&hash](uint64_t value) {
        constexpr uint64_t FNV_PRIME = 1099511628211ULL;
        for (size_t i = 0; i < sizeof(value); ++i) {
            hash ^= static_cast<uint8_t>(value & 0xff);
            hash *= FNV_PRIME;
            value >>= 8;
        }
    };
    combine(static_cast<uint64_t>(key.variant));
    combine(static_cast<uint64_t>(key.targetSize));
    combine(key.sourceSize);
    combine(static_cast<uint64_t>(key.sourceWriteTime));
    combine(static_cast<uint64_t>(key.pipelineVersion));
    return hash;
}

MediaCacheKey ThumbnailGenerator::BuildCacheKey(
    const std::wstring& sourcePath,
    int thumbSize) {

    MediaCacheKey key;
    key.sourcePath = fs::absolute(fs::path(sourcePath)).lexically_normal().wstring();
    key.variant = MediaVariant::Thumbnail;
    key.targetSize = thumbSize;
    key.pipelineVersion = PipelineVersion;

    std::error_code ec;
    key.sourceSize = fs::file_size(sourcePath, ec);
    if (ec) {
        key.sourceSize = 0;
        ec.clear();
    }

    auto writeTime = fs::last_write_time(sourcePath, ec);
    if (!ec) {
        key.sourceWriteTime = static_cast<int64_t>(
            writeTime.time_since_epoch().count());
    }
    return key;
}

std::wstring ThumbnailGenerator::GetCachePath(
    const MediaCacheKey& key,
    const std::wstring& outputDir) {

    uint64_t h = HashCacheKey(key);

    // Ensure output directory exists
    std::error_code ec;
    fs::create_directories(outputDir, ec);

    // Build filename with 16-char hex hash
    wchar_t buf[128];
    swprintf_s(buf, L"thumb_%016llX.jpg",
        static_cast<unsigned long long>(h));

    std::wstring result = outputDir;
    if (!result.empty() && result.back() != L'\\' && result.back() != L'/') {
        result += L'\\';
    }
    result += buf;
    return result;
}

static bool SourceFingerprintMatches(const MediaCacheKey& key) {
    auto current = ThumbnailGenerator::BuildCacheKey(
        key.sourcePath,
        key.targetSize);
    current.variant = key.variant;
    current.pipelineVersion = key.pipelineVersion;
    return current == key;
}

// Each RAW request needs its own extraction file. LibRaw's thumbnail writer only
// accepts a path, so include process, time, source, and a monotonic counter in
// the name instead of sharing one fixed file across worker threads.
static std::wstring BuildRawTempPath(const std::wstring& sourcePath,
                                     const std::wstring& outputDir) {
    static std::atomic_uint64_t nextId{ 0 };

    const auto timestamp = static_cast<uint64_t>(
        std::chrono::steady_clock::now().time_since_epoch().count());
    const auto requestId = nextId.fetch_add(1, std::memory_order_relaxed);

    wchar_t filename[160];
    swprintf_s(
        filename,
        L"_raw_thumb_%08lX_%016llX_%016llX_%016llX.tmp",
        static_cast<unsigned long>(GetCurrentProcessId()),
        static_cast<unsigned long long>(timestamp),
        static_cast<unsigned long long>(requestId),
        static_cast<unsigned long long>(FnvHashWstring(sourcePath)));

    fs::path tempPath(outputDir);
    tempPath /= filename;
    return tempPath.wstring();
}

static std::wstring BuildPublishTempPath(const std::wstring& finalPath) {
    static std::atomic_uint64_t nextId{ 0 };

    const auto requestId = nextId.fetch_add(1, std::memory_order_relaxed);
    wchar_t suffix[96];
    swprintf_s(
        suffix,
        L".%08lX.%016llX.tmp",
        static_cast<unsigned long>(GetCurrentProcessId()),
        static_cast<unsigned long long>(requestId));
    return finalPath + suffix;
}

class ScopedTempFile final {
public:
    explicit ScopedTempFile(std::wstring path) : m_path(std::move(path)) {}

    ScopedTempFile(const ScopedTempFile&) = delete;
    ScopedTempFile& operator=(const ScopedTempFile&) = delete;

    ~ScopedTempFile() {
        std::error_code ec;
        fs::remove(m_path, ec);
        if (ec) {
            OutputDebugStringA(("ScopedTempFile: failed to remove temp file: " +
                winrt::to_string(m_path) + ", error=" +
                std::to_string(ec.value()) + "\n").c_str());
        }
    }

    const std::wstring& Path() const noexcept {
        return m_path;
    }

private:
    std::wstring m_path;
};

static MediaFlight g_mediaFlights;

template <typename Factory>
std::wstring RunGenerationFlight(const MediaCacheKey& key, const std::wstring& outputDir,
    std::function<bool()> cancel, LoadFailure* failure, worker::Operation operation, Factory&& factory) {
    LoadMetricScope generation(LoadMetric::Generation);
    auto result = g_mediaFlights.Run(ThumbnailGenerator::GetCachePath(key, outputDir), cancel, [&] {
        LoadBudget budget(cancel);
        auto stop = [&budget] { return budget.Stop(); };
        MediaLoadResult value;
        if (stop()) { value.failure = budget.Failure("source admission"); return value; }
        WIN32_FILE_ATTRIBUTE_DATA attributes{};
        if (!GetFileAttributesExW(key.sourcePath.c_str(), GetFileExInfoStandard, &attributes)) {
            value.failure = HresultFailure("source attributes", HRESULT_FROM_WIN32(GetLastError()));
            return value;
        }
        if (attributes.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            value.failure = { LoadError::Missing, "source admission", 0, "Source is a directory" };
            return value;
        }
        if (!attributes.nFileSizeHigh && !attributes.nFileSizeLow) {
            value.failure = { LoadError::Empty, "source admission", 0, {} }; return value;
        }
        std::error_code ec;
        fs::create_directories(outputDir, ec);
        if (ec) { value.failure = { LoadError::Cache, "cache directory", ec.value(), {} }; return value; }
#ifndef MIMAGE_DECODE_WORKER
        if (DecodeIsolation::ShouldUse(key)) {
            auto isolated = DecodeIsolation::Run(key, outputDir, operation, cancel);
            if (isolated.handled) return isolated.result;
            if (formats::IsVideoPath(key.sourcePath)) {
                value.failure = { LoadError::Decode, "video worker startup", 0,
                    "Video loading requires the packaged MImageDecodeWorker executable and matching runtime." };
                return value;
            }
            // No decoder has started. Preserve compatibility when the optional
            // worker/runtime is unavailable; never retry a crashed codec here.
        }
#else
        (void)operation;
#endif
        value.path = factory(stop, &value.failure);
        if (value.path.empty() && budget.Stop()) {
            auto stage = value.failure.stage.empty() ? "image generation" : value.failure.stage;
            value.failure = budget.Failure(stage);
        }
        if (!value.path.empty()) value.failure = {};
        return value;
    });
    if (failure) *failure = result.failure;
    if (result.failure && !result.failure.IsCancelled())
        core::DiagnosticLog::Write("LOAD", result.failure.Message() + " source=" + winrt::to_string(key.sourcePath));
    return result.path;
}

bool ThumbnailGenerator::SaveAsJpegAtomically(
    winrt::com_ptr<IWICBitmapSource> source,
    const std::wstring& finalPath, LoadFailure* failure) {

    ScopedTempFile stagingFile(BuildPublishTempPath(finalPath));
    {
        LoadMetricScope encode(LoadMetric::CacheEncode);
        if (!SaveAsJpeg(source, stagingFile.Path(), 92, failure)) return false;
    }

    LoadMetricScope publish(LoadMetric::CachePublish);
    if (!MoveFileExW(
            stagingFile.Path().c_str(),
            finalPath.c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        if (failure) *failure = { LoadError::Cache, "cache publish", static_cast<int64_t>(GetLastError()), {} };
        OutputDebugStringA(("SaveAsJpegAtomically: publish failed for " +
            winrt::to_string(finalPath) + ", error=" +
            std::to_string(GetLastError()) + "\n").c_str());
        return false;
    }

    return true;
}

// ===========================================================================
//  TryGetShellCacheThumbnailSource – Windows Shell 缓存直读快径
//  直接从系统 Explorer 缩略图缓存 (thumbcache_*.db) 读取已预渲染位图。
//  SIIGBF_INCACHEONLY 保证未命中时绝不触发磁盘抽取或阻塞 I/O，0ms 快速回退。
// ===========================================================================
static winrt::com_ptr<IWICBitmapSource> TryGetShellCacheThumbnailSource(
    const std::wstring& sourcePath, int targetSize, uint64_t sourceSize = 0) {

    (void)sourceSize;
    if (targetSize <= 0 || sourcePath.empty()) {
        return nullptr;
    }

    try {
        winrt::com_ptr<IShellItemImageFactory> imageFactory;
        HRESULT hr = SHCreateItemFromParsingName(
            sourcePath.c_str(),
            nullptr,
            IID_PPV_ARGS(imageFactory.put()));
        if (FAILED(hr) || !imageFactory) {
            return nullptr;
        }

        SIZE target = { targetSize, targetSize };
        HBITMAP hBitmap = nullptr;
        // SIIGBF_INCACHEONLY: 仅从系统内存或 thumbcache.db 直读，绝不进行全图慢速解码
        // SIIGBF_THUMBNAILONLY: 仅提取缩略图，绝不回退为文件类型通用图标
        // SIIGBF_BIGGERSIZEOK: 允许返回缓存中已存在的稍大规格位图，后续由 WIC 统一缩放
        hr = imageFactory->GetImage(
            target,
            SIIGBF_INCACHEONLY | SIIGBF_THUMBNAILONLY | SIIGBF_BIGGERSIZEOK,
            &hBitmap);

        if (FAILED(hr) || !hBitmap) {
            return nullptr;
        }

        struct ScopedHBitmap {
            HBITMAP handle{ nullptr };
            ~ScopedHBitmap() { if (handle) DeleteObject(handle); }
        } scopedBitmap{ hBitmap };

        auto wicFactory = ImageDecoder::GetFactory();
        if (!wicFactory) {
            return nullptr;
        }

        winrt::com_ptr<IWICBitmap> wicBitmap;
        hr = wicFactory->CreateBitmapFromHBITMAP(
            scopedBitmap.handle,
            nullptr,
            WICBitmapIgnoreAlpha,
            wicBitmap.put());

        if (FAILED(hr) || !wicBitmap) {
            return nullptr;
        }

        UINT bw = 0, bh = 0;
        if (FAILED(wicBitmap->GetSize(&bw, &bh)) ||
            !IsShellThumbnailSufficient(bw, bh, targetSize)) {
            return nullptr;
        }
        return wicBitmap;
    }
    catch (...) {
        return nullptr;
    }
}

static winrt::com_ptr<IWICBitmapSource> TryGetWicThumbnailSource(
    const std::wstring& sourcePath, int targetSize, uint64_t sourceSize = 0) {

    if (!InspectFileHeaderRisk(sourcePath, sourceSize)) if (auto shellThumb = TryGetShellCacheThumbnailSource(sourcePath, targetSize)) {
        return shellThumb;
    }

    try {
        auto factory = ImageDecoder::GetFactory();
        if (!factory) return nullptr;

        winrt::com_ptr<IWICBitmapDecoder> decoder;
        HRESULT hr = factory->CreateDecoderFromFilename(
            sourcePath.c_str(),
            nullptr,
            GENERIC_READ,
            WICDecodeMetadataCacheOnDemand,
            decoder.put());
        if (FAILED(hr) || !decoder) {
            return nullptr;
        }

        winrt::com_ptr<IWICBitmapFrameDecode> frame;
        hr = decoder->GetFrame(0, frame.put());
        if (FAILED(hr) || !frame) {
            return nullptr;
        }

        UINT rawW = 0, rawH = 0;
        if (FAILED(frame->GetSize(&rawW, &rawH)) ||
            ValidateImageDimensions(rawW, rawH, "WIC 缩略图尺寸校验")) {
            return nullptr;
        }
        auto orient = [&](winrt::com_ptr<IWICBitmapSource> source, bool embeddedThumbnail = false) {
            winrt::com_ptr<IWICBitmapSource> result;
            TraceCodecCall("WIC scale/orientation", sourcePath, [&] {
                result = ImageDecoder::NormalizeOrientation(source, frame, targetSize, embeddedThumbnail);
                return result ? S_OK : E_FAIL;
            });
            return result;
        };
        winrt::com_ptr<IWICBitmapSource> embeddedThumb;
        if (SUCCEEDED(frame->GetThumbnail(embeddedThumb.put())) && embeddedThumb) {
            UINT embW = 0, embH = 0;
            if (SUCCEEDED(embeddedThumb->GetSize(&embW, &embH)) &&
                IsEmbeddedWicThumbnailSufficient(embW, embH, rawW, rawH, targetSize)) {
                if (auto oriented = orient(embeddedThumb, true)) return oriented;
            }
        }

        return orient(frame.as<IWICBitmapSource>());
    }
    catch (...) {
        return nullptr;
    }
}

// ===========================================================================
//  ExtractDominantColor – 快速计算位图全局加权平均主色调 (0xAARRGGBB)
//  利用 WIC 硬件加速下采样至 1x1 像素，耗时 < 0.01ms
// ===========================================================================
uint32_t ThumbnailGenerator::ExtractDominantColor(winrt::com_ptr<IWICBitmapSource> source) {
    if (!source) return 0;
    try {
        auto factory = ImageDecoder::GetFactory();
        if (!factory) return 0;

        winrt::com_ptr<IWICFormatConverter> converter;
        HRESULT hr = factory->CreateFormatConverter(converter.put());
        if (FAILED(hr)) return 0;

        hr = converter->Initialize(
            source.get(),
            GUID_WICPixelFormat32bppBGRA,
            WICBitmapDitherTypeNone,
            nullptr,
            0.0f,
            WICBitmapPaletteTypeCustom);
        if (FAILED(hr)) return 0;

        winrt::com_ptr<IWICBitmapScaler> scaler;
        hr = factory->CreateBitmapScaler(scaler.put());
        if (FAILED(hr)) return 0;

        hr = scaler->Initialize(converter.get(), 1, 1, WICBitmapInterpolationModeFant);
        if (FAILED(hr)) return 0;

        uint8_t pixel[4] = { 0 };
        WICRect rc{ 0, 0, 1, 1 };
        hr = scaler->CopyPixels(&rc, 4, sizeof(pixel), pixel);
        if (FAILED(hr)) return 0;

        const uint32_t a = 0xFF;
        const uint32_t r = pixel[2];
        const uint32_t g = pixel[1];
        const uint32_t b = pixel[0];
        return (a << 24) | (r << 16) | (g << 8) | b;
    }
    catch (...) {
        return 0;
    }
}

// ===========================================================================
//  ScaleForThumbnail  – 按比例缩放以适应缩略图尺寸
//  按照短边等于 size 的比例缩放，保留全景长宽比，同时防止对于小图进行放大。
// ===========================================================================
uint32_t ThumbnailGenerator::ExtractDominantColorFromPath(const std::wstring& sourcePath) {
    if (sourcePath.empty()) return 0;
    try {
        auto factory = ImageDecoder::GetFactory();
        if (!factory) return 0;

        winrt::com_ptr<IWICBitmapDecoder> decoder;
        HRESULT hr = factory->CreateDecoderFromFilename(
            sourcePath.c_str(),
            nullptr,
            GENERIC_READ,
            WICDecodeMetadataCacheOnDemand,
            decoder.put());
        if (FAILED(hr) || !decoder) return 0;

        winrt::com_ptr<IWICBitmapFrameDecode> frame;
        hr = decoder->GetFrame(0, frame.put());
        if (FAILED(hr) || !frame) return 0;

        return ExtractDominantColor(frame);
    }
    catch (...) {
        return 0;
    }
}

winrt::com_ptr<IWICBitmapSource> ThumbnailGenerator::ScaleForThumbnail(
    winrt::com_ptr<IWICBitmapSource> source, int size) {
    return ImageDecoder::ScaleToSize(source, size);
}

// ===========================================================================
//  SaveAsJpeg  – 将 WIC 位图编码并保存为 JPEG 文件
//  使用指定质量(quality)压缩保存，内部利用 WIC 编码器和属性包处理压缩参数。
// ===========================================================================
bool ThumbnailGenerator::SaveAsJpeg(
    winrt::com_ptr<IWICBitmapSource> source,
    const std::wstring& outputPath,
    int quality, LoadFailure* failure) {

    if (!source) return false;

    try {
        auto factory = ImageDecoder::GetFactory();
        if (!factory) return false;

        // Create encoder
        winrt::com_ptr<IWICBitmapEncoder> encoder;
        HRESULT hr = factory->CreateEncoder(
            GUID_ContainerFormatJpeg,
            nullptr,   // no preferred codec
            encoder.put());
        if (FAILED(hr)) {
            if (failure) *failure = { LoadError::Cache, "WIC JPEG encode", hr, {} };
            OutputDebugStringA("SaveAsJpeg: CreateEncoder failed\n");
            return false;
        }

        // Create a file stream for output
        winrt::com_ptr<IWICStream> stream;
        hr = factory->CreateStream(stream.put());
        if (FAILED(hr)) {
            if (failure) *failure = { LoadError::Cache, "WIC JPEG encode", hr, {} };
            OutputDebugStringA("SaveAsJpeg: CreateStream failed\n");
            return false;
        }

        hr = stream->InitializeFromFilename(outputPath.c_str(), GENERIC_WRITE);
        if (FAILED(hr)) {
            if (failure) *failure = { LoadError::Cache, "WIC JPEG encode", hr, {} };
            OutputDebugStringA(("SaveAsJpeg: InitializeFromFilename failed: " +
                winrt::to_string(outputPath) + "\n").c_str());
            return false;
        }

        hr = encoder->Initialize(stream.get(), WICBitmapEncoderNoCache);
        if (FAILED(hr)) {
            if (failure) *failure = { LoadError::Cache, "WIC JPEG encode", hr, {} };
            OutputDebugStringA("SaveAsJpeg: encoder Initialize failed\n");
            return false;
        }

        // Create new frame
        winrt::com_ptr<IWICBitmapFrameEncode> frame;
        winrt::com_ptr<IPropertyBag2> props;
        hr = encoder->CreateNewFrame(frame.put(), props.put());
        if (FAILED(hr)) {
            if (failure) *failure = { LoadError::Cache, "WIC JPEG encode", hr, {} };
            OutputDebugStringA("SaveAsJpeg: CreateNewFrame failed\n");
            return false;
        }

        // Set JPEG quality via property bag
        if (props) {
            PROPBAG2 option = {};
            option.pstrName = const_cast<LPOLESTR>(L"ImageQuality");
            VARIANT varValue;
            VariantInit(&varValue);
            varValue.vt   = VT_R4;
            varValue.fltVal = quality / 100.0f;
            props->Write(1, &option, &varValue);
            VariantClear(&varValue);
        }

        hr = frame->Initialize(props.get());
        if (FAILED(hr)) {
            if (failure) *failure = { LoadError::Cache, "WIC JPEG encode", hr, {} };
            OutputDebugStringA("SaveAsJpeg: frame Initialize failed\n");
            return false;
        }

        UINT srcW = 0, srcH = 0;
        source->GetSize(&srcW, &srcH);
        hr = frame->SetSize(srcW, srcH);
        if (FAILED(hr)) {
            if (failure) *failure = { LoadError::Cache, "WIC JPEG encode", hr, {} };
            OutputDebugStringA("SaveAsJpeg: SetSize failed\n");
            return false;
        }

        hr = TraceCodecCall("WIC pixel read/encode", outputPath, [&] { return frame->WriteSource(source.get(), nullptr); });
        if (FAILED(hr)) {
            if (failure) *failure = { LoadError::Decode, "WIC pixel read", hr, {} };
            OutputDebugStringA("SaveAsJpeg: WriteSource failed\n");
            return false;
        }

        hr = frame->Commit();
        if (FAILED(hr)) {
            if (failure) *failure = { LoadError::Cache, "WIC JPEG encode", hr, {} };
            OutputDebugStringA("SaveAsJpeg: frame Commit failed\n");
            return false;
        }

        hr = encoder->Commit();
        if (FAILED(hr)) {
            if (failure) *failure = { LoadError::Cache, "WIC JPEG encode", hr, {} };
            OutputDebugStringA("SaveAsJpeg: encoder Commit failed\n");
            return false;
        }

        return true;
    }
    catch (const std::exception& e) {
        if (failure) *failure = { LoadError::Unexpected, "WIC JPEG encode", 0, e.what() };
        OutputDebugStringA(("SaveAsJpeg std::exception: " + std::string(e.what()) + "\n").c_str());
    }
    catch (...) {
        if (failure) *failure = { LoadError::Unexpected, "WIC JPEG encode", 0, {} };
        OutputDebugStringA("SaveAsJpeg: unknown exception\n");
    }
    return false;
}

// ===========================================================================
//  Generate  – 生成缩略图主流程
//  先尝试获取内嵌缩略图；没有内嵌图时通过 ImageDecoder 解码并按比例缩小。
//  RAW 回退路径使用 LibRaw half_size 模式。
//  最后将处理完的缩略图生成哈希文件名并缓存为 JPEG。
// ===========================================================================
std::wstring ThumbnailGenerator::Generate(
    const std::wstring& sourcePath,
    const std::wstring& outputDir,
    int thumbSize) {

    return Generate(BuildCacheKey(sourcePath, thumbSize), outputDir);
}

std::wstring ThumbnailGenerator::Generate(
    const MediaCacheKey& cacheKey,
    const std::wstring& outputDir,
    std::function<bool()> shouldCancel, LoadFailure* failure,
    uint32_t* outDominantColor) {

    return RunGenerationFlight(cacheKey, outputDir, shouldCancel, failure, worker::Operation::Standard, [&](auto stop, auto error) {
        return GenerateCore(cacheKey, outputDir, stop, error, outDominantColor);
    });
}

std::wstring ThumbnailGenerator::GenerateCore(
    const MediaCacheKey& cacheKey,
    const std::wstring& outputDir,
    std::function<bool()> shouldCancel, LoadFailure* failure,
    uint32_t* outDominantColor) {

    const auto& sourcePath = cacheKey.sourcePath;
    const int thumbSize = cacheKey.targetSize;
    try {
        if (shouldCancel && shouldCancel()) {
            return {};
        }
        winrt::com_ptr<IWICBitmapSource> cropped;
        auto ioLease = SourceIoGate::Acquire(
            SourceIoClass::Normal,
            sourcePath,
            shouldCancel);
        if (!ioLease.IsActive()) {
            return {};
        }
        if (shouldCancel && shouldCancel()) {
            return {};
        }
        winrt::com_ptr<IWICBitmapSource> source;
        if (formats::IsVideoPath(sourcePath)) {
            auto video=ImageDecoder::DecodeVideo(sourcePath,thumbSize);
            source=video.bitmap;
            if (!source) { if (failure) *failure=video.failure; return {}; }
        } else source=TryGetWicThumbnailSource(sourcePath,thumbSize,cacheKey.sourceSize);
        cropped = ScaleForThumbnail(source, thumbSize);
        if (!cropped && formats::IsVideoPath(sourcePath)) {
            if (failure) *failure={LoadError::Decode,"video scaling",0,{}};
            return {};
        }
        if (!cropped) {
            if (shouldCancel && shouldCancel()) {
                return {};
            }
            auto decoded = ImageDecoder::DecodeAuto(sourcePath, shouldCancel, thumbSize);
            if (!decoded.bitmap) {
                if (failure) *failure = decoded.failure;
                OutputDebugStringA(("Generate: DecodeAuto failed for " +
                    winrt::to_string(sourcePath) + "\n").c_str());
                return {};
            }

            cropped = ScaleForThumbnail(decoded.bitmap, thumbSize);
            if (!cropped) {
                OutputDebugStringA(("Generate: ScaleForThumbnail failed for " +
                    winrt::to_string(sourcePath) + "\n").c_str());
                return {};
            }
        }
        if (outDominantColor && cropped) {
            *outDominantColor = ExtractDominantColor(cropped);
        }
        std::wstring destPath = GetCachePath(cacheKey, outputDir);
        if (!SourceFingerprintMatches(cacheKey)) {
            if (failure) *failure = { LoadError::Changed, "source fingerprint", 0, {} };
            OutputDebugStringA("Generate: source changed during decode\n");
            return {};
        }
        if (!SaveAsJpegAtomically(cropped, destPath, failure)) {
            OutputDebugStringA(("Generate: SaveAsJpeg failed for " +
                winrt::to_string(destPath) + "\n").c_str());
            return {};
        }
        if (!SourceFingerprintMatches(cacheKey)) {
            if (failure) *failure = { LoadError::Changed, "source fingerprint", 0, {} };
            std::error_code ec;
            fs::remove(destPath, ec);
            OutputDebugStringA("Generate: source changed during publish\n");
            return {};
        }

        return destPath;
    }
    catch (const std::exception& e) {
        if (failure) *failure = { LoadError::Unexpected, "WIC generation", 0, e.what() };
        OutputDebugStringA(("Generate std::exception: " + std::string(e.what()) + "\n").c_str());
    }
    catch (...) {
        if (failure) *failure = { LoadError::Unexpected, "WIC generation", 0, {} };
        OutputDebugStringA("Generate: unknown exception\n");
    }
    return {};
}

// ===========================================================================
//  GenerateFromRaw  – 专门针对 RAW 格式生成缩略图
//  优先尝试提取 RAW 内部极快生成的内嵌 JPEG 预览图。提取成功则使用该预览图进一步缩放，
//  如果提取失败（或者不支持），则回退到通过 LibRaw 完全解码后再生成缩略图的流程。
// ===========================================================================
std::wstring ThumbnailGenerator::GenerateFromRaw(
    const std::wstring& sourcePath,
    const std::wstring& outputDir,
    int thumbSize) {

    return GenerateFromRaw(BuildCacheKey(sourcePath, thumbSize), outputDir);
}

std::wstring ThumbnailGenerator::GenerateFromRaw(
    const MediaCacheKey& cacheKey,
    const std::wstring& outputDir,
    std::function<bool()> shouldCancel, LoadFailure* failure,
    uint32_t* outDominantColor) {

    return RunGenerationFlight(cacheKey, outputDir, shouldCancel, failure, worker::Operation::Raw, [&](auto stop, auto error) {
        return GenerateFromRawCore(cacheKey, outputDir, stop, error, outDominantColor);
    });
}

static winrt::com_ptr<IWICBitmapSource> TryExtractRawEmbeddedPreview(
    LibRaw& raw,
    const std::wstring& sourcePath,
    const std::wstring& outputDir,
    int targetSize,
    bool highQuality,
    const std::function<bool()>& shouldCancel) {

    if (shouldCancel && shouldCancel()) return nullptr;

    const uint32_t sensorW = raw.imgdata.sizes.width > 0
        ? static_cast<uint32_t>(raw.imgdata.sizes.width)
        : static_cast<uint32_t>(raw.imgdata.sizes.raw_width);
    const uint32_t sensorH = raw.imgdata.sizes.height > 0
        ? static_cast<uint32_t>(raw.imgdata.sizes.height)
        : static_cast<uint32_t>(raw.imgdata.sizes.raw_height);
    if ((sensorW > 0 || sensorH > 0) && ValidateImageDimensions(sensorW, sensorH, "RAW 尺寸校验")) {
        return nullptr;
    }

    int thumbErr = TraceCodecCall("RAW embedded unpack", sourcePath, [&] { return raw.unpack_thumb(); });
    if (thumbErr != LIBRAW_SUCCESS || (shouldCancel && shouldCancel())) {
        return nullptr;
    }

    const auto& thumb = raw.imgdata.thumbnail;
    constexpr uint32_t kMaxEmbeddedBytes = 64u * 1024u * 1024u;

    // Fast zero-disk-I/O memory decode for embedded JPEG previews (avoids UTF-8 fopen issues too).
    if (thumb.tformat == LIBRAW_THUMBNAIL_JPEG && thumb.thumb && thumb.tlength > 0 && thumb.tlength <= kMaxEmbeddedBytes) {
        try {
            auto factory = ImageDecoder::GetFactory();
            if (!factory) return nullptr;

            winrt::com_ptr<IWICStream> stream;
            if (FAILED(factory->CreateStream(stream.put())) || !stream) return nullptr;
            if (FAILED(stream->InitializeFromMemory(reinterpret_cast<BYTE*>(thumb.thumb), thumb.tlength))) return nullptr;

            winrt::com_ptr<IWICBitmapDecoder> decoder;
            if (FAILED(factory->CreateDecoderFromStream(stream.get(), nullptr, WICDecodeMetadataCacheOnLoad, decoder.put())) || !decoder) {
                return nullptr;
            }
            winrt::com_ptr<IWICBitmapFrameDecode> frame;
            if (FAILED(decoder->GetFrame(0, frame.put())) || !frame) return nullptr;

            UINT embW = 0, embH = 0;
            if (FAILED(frame->GetSize(&embW, &embH)) ||
                ValidateImageDimensions(embW, embH, "RAW 内嵌预览尺寸校验") ||
                !IsEmbeddedRawPreviewSufficient(embW, embH, sensorW, sensorH, targetSize, highQuality)) {
                return nullptr;
            }

            auto oriented = ImageDecoder::NormalizeOrientation(frame.as<IWICBitmapSource>(), frame, targetSize, false);
            if (!oriented) return nullptr;

            // Materialize pixels into an owned IWICBitmap before raw.recycle() frees thumb.thumb.
            winrt::com_ptr<IWICBitmap> materialized;
            if (FAILED(factory->CreateBitmapFromSource(oriented.get(), WICBitmapCacheOnLoad, materialized.put())) || !materialized) {
                return nullptr;
            }
            return materialized;
        }
        catch (...) {
            return nullptr;
        }
    }

    // Direct memory path for uncompressed RGB embedded bitmaps.
    if (thumb.tformat == LIBRAW_THUMBNAIL_BITMAP && thumb.thumb && thumb.tcolors == 3 &&
        thumb.twidth > 0 && thumb.theight > 0) {
        const uint32_t embW = static_cast<uint32_t>(thumb.twidth);
        const uint32_t embH = static_cast<uint32_t>(thumb.theight);
        const uint64_t needed = static_cast<uint64_t>(embW) * embH * 3ull;
        if (needed <= thumb.tlength &&
            !ValidateImageDimensions(embW, embH, "RAW 内嵌位图尺寸校验") &&
            IsEmbeddedRawPreviewSufficient(embW, embH, sensorW, sensorH, targetSize, highQuality)) {
            return ImageDecoder::CreateBitmapFromPixels(
                reinterpret_cast<const uint8_t*>(thumb.thumb),
                static_cast<int>(embW),
                static_cast<int>(embH),
                static_cast<int>(embW * 3));
        }
        return nullptr;
    }

    // Rare exotic thumbnail container: fall back to request-scoped temp file.
    std::error_code ec;
    fs::create_directories(outputDir, ec);
    if (ec) return nullptr;
    ScopedTempFile tempFile(BuildRawTempPath(sourcePath, outputDir));
    std::string tempUtf8 = winrt::to_string(tempFile.Path());
    if (raw.dcraw_thumb_writer(tempUtf8.c_str()) != LIBRAW_SUCCESS) return nullptr;
    auto decoded = ImageDecoder::Decode(tempFile.Path(), targetSize);
    if (!decoded.bitmap ||
        !IsEmbeddedRawPreviewSufficient(
            static_cast<uint32_t>(std::max(0, decoded.width)),
            static_cast<uint32_t>(std::max(0, decoded.height)),
            sensorW, sensorH, targetSize, highQuality)) {
        return nullptr;
    }
    return decoded.bitmap;
}

std::wstring ThumbnailGenerator::GenerateFromRawCore(
    const MediaCacheKey& cacheKey,
    const std::wstring& outputDir,
    std::function<bool()> shouldCancel, LoadFailure* failure,
    uint32_t* outDominantColor) {

    const auto& sourcePath = cacheKey.sourcePath;
    const int thumbSize = cacheKey.targetSize;
    try {
        if (shouldCancel && shouldCancel()) {
            return {};
        }
        auto ioLease = SourceIoGate::Acquire(
            SourceIoClass::Raw,
            sourcePath,
            shouldCancel);
        if (!ioLease.IsActive()) {
            return {};
        }
        if (shouldCancel && shouldCancel()) {
            return {};
        }

        // Fast-path: Windows Explorer / Camera Codec already rendered this RAW thumbnail into thumbcache.db
        if (!InspectFileHeaderRisk(sourcePath, cacheKey.sourceSize)) if (auto shellThumb = TryGetShellCacheThumbnailSource(sourcePath, thumbSize)) {
            auto cropped = ScaleForThumbnail(shellThumb, thumbSize);
            if (cropped) {
                if (outDominantColor) {
                    *outDominantColor = ExtractDominantColor(cropped);
                }
                std::wstring destPath = GetCachePath(cacheKey, outputDir);
                if (!SourceFingerprintMatches(cacheKey)) {
                    if (failure) *failure = { LoadError::Changed, "source fingerprint", 0, {} };
                    return {};
                }
                if (SaveAsJpegAtomically(cropped, destPath, failure)) {
                    if (!SourceFingerprintMatches(cacheKey)) {
                        if (failure) *failure = { LoadError::Changed, "source fingerprint", 0, {} };
                        std::error_code removeError;
                        fs::remove(destPath, removeError);
                        return {};
                    }
                    return destPath;
                }
            }
        }

        auto raw = std::make_unique<LibRaw>();
        raw->set_progress_handler([](void* state, LibRaw_progress, int, int) -> int {
            auto callback = static_cast<std::function<bool()>*>(state);
            return *callback && (*callback)() ? 1 : 0;
        }, &shouldCancel);
        std::string pathUtf8 = winrt::to_string(sourcePath);

        if (TraceCodecCall("RAW embedded open", sourcePath, [&] { return raw->open_file(sourcePath.c_str()); }) != LIBRAW_SUCCESS) {
            OutputDebugStringA(("GenerateFromRaw: open_file failed for " + pathUtf8 + "\n").c_str());
            raw->recycle();
            // Release RAW admission before entering the alternative WIC path.
            ioLease = SourceIoGate::Lease{};
            return GenerateCore(cacheKey, outputDir, shouldCancel, failure, outDominantColor);
        }

        // Try to extract a sufficiently high-resolution embedded preview directly from RAW.
        if (shouldCancel && shouldCancel()) { raw->recycle(); return {}; }
        auto embedded = TryExtractRawEmbeddedPreview(*raw, sourcePath, outputDir, thumbSize, false, shouldCancel);
        raw->recycle();
        if (shouldCancel && shouldCancel()) return {};

        if (embedded) {
            auto cropped = ScaleForThumbnail(embedded, thumbSize);
            if (cropped) {
                if (outDominantColor) {
                    *outDominantColor = ExtractDominantColor(cropped);
                }
                std::wstring destPath = GetCachePath(cacheKey, outputDir);
                if (!SourceFingerprintMatches(cacheKey)) {
                    if (failure) *failure = { LoadError::Changed, "source fingerprint", 0, {} };
                    OutputDebugStringA("GenerateFromRaw: source changed during decode\n");
                    return {};
                }
                if (SaveAsJpegAtomically(cropped, destPath, failure)) {
                    if (!SourceFingerprintMatches(cacheKey)) {
                        if (failure) *failure = { LoadError::Changed, "source fingerprint", 0, {} };
                        std::error_code removeError;
                        fs::remove(destPath, removeError);
                        OutputDebugStringA("GenerateFromRaw: source changed during publish\n");
                        return {};
                    }
                    return destPath;
                }
            }
        }

        // Fallback: half-size RAW decode (much faster than full, still sufficient
        // for a 256px thumbnail) instead of GenerateCore's full WIC decode.
        OutputDebugStringA(("GenerateFromRaw: falling back to half-size decode for " + pathUtf8 + "\n").c_str());
        try {
            if (shouldCancel && shouldCancel()) {
                return {};
            }
            auto decoded = ImageDecoder::DecodeRaw(sourcePath, true, shouldCancel);
            if (failure && !decoded.bitmap) *failure = decoded.failure;
            if (decoded.bitmap) {
                auto cropped = ScaleForThumbnail(decoded.bitmap, thumbSize);
                if (cropped && SourceFingerprintMatches(cacheKey)) {
                    std::wstring destPath = GetCachePath(cacheKey, outputDir);
                    if (SaveAsJpegAtomically(cropped, destPath, failure) && SourceFingerprintMatches(cacheKey)) {
                        return destPath;
                    }
                }
            }
        }
        catch (...) {
            OutputDebugStringA("GenerateFromRaw: half-size fallback exception\n");
        }
        if (shouldCancel && shouldCancel()) return {};
        // Release RAW admission before the alternative codec route.
        ioLease = SourceIoGate::Lease{};
        return GenerateCore(cacheKey, outputDir, shouldCancel, failure);
    }
    catch (const std::exception& e) {
        if (failure) *failure = { LoadError::Unexpected, "RAW generation", 0, e.what() };
        OutputDebugStringA(("GenerateFromRaw std::exception: " + std::string(e.what()) + "\n").c_str());
    }
    catch (...) {
        if (failure) *failure = { LoadError::Unexpected, "RAW generation", 0, {} };
        OutputDebugStringA("GenerateFromRaw: unknown exception\n");
    }
    return {};
}

std::wstring ThumbnailGenerator::GenerateRawPreview(
    const MediaCacheKey& cacheKey,
    const std::wstring& outputDir,
    bool highQuality,
    std::function<bool()> shouldCancel, LoadFailure* failure) {

    if (!highQuality) {
        return GenerateFromRaw(cacheKey, outputDir, shouldCancel, failure);
    }

    return RunGenerationFlight(cacheKey, outputDir, shouldCancel, failure, worker::Operation::RawHighQuality, [&](auto stop, auto error) -> std::wstring {
        const std::function<bool()> shouldCancel = stop;
        auto* failure = error;
        try {
            if (shouldCancel && shouldCancel()) {
                return {};
            }
            auto ioLease = SourceIoGate::Acquire(
                SourceIoClass::Raw,
                cacheKey.sourcePath,
                shouldCancel);
            if (!ioLease.IsActive()) {
                return {};
            }
            if (shouldCancel && shouldCancel()) {
                return {};
            }
            // Prefer a full-resolution camera-developed embedded JPEG when available
            // (e.g., OPPO/iPhone/Xiaomi DNGs and full-res DSLR RAWs that already bake
            // DNG ProfileToneCurve, OpcodeList bad-pixel fixes, and night denoise).
            winrt::com_ptr<IWICBitmapSource> previewSource;
            {
                auto raw = std::make_unique<LibRaw>();
                raw->set_progress_handler([](void* state, LibRaw_progress, int, int) -> int {
                    auto callback = static_cast<std::function<bool()>*>(state);
                    return *callback && (*callback)() ? 1 : 0;
                }, const_cast<void*>(static_cast<const void*>(&shouldCancel)));
                if (TraceCodecCall("RAW HQ embedded open", cacheKey.sourcePath, [&] {
                        return raw->open_file(cacheKey.sourcePath.c_str());
                    }) == LIBRAW_SUCCESS) {
                    previewSource = TryExtractRawEmbeddedPreview(
                        *raw, cacheKey.sourcePath, outputDir, cacheKey.targetSize, true, shouldCancel);
                    raw->recycle();
                }
            }
            if (shouldCancel && shouldCancel()) {
                return {};
            }
            if (!previewSource) {
                auto decoded = ImageDecoder::DecodeRaw(cacheKey.sourcePath, false, shouldCancel);
                if (!decoded.bitmap) {
                    if (failure) *failure = decoded.failure;
                    return {};
                }
                previewSource = decoded.bitmap;
            }

            auto scaled = ScaleForThumbnail(previewSource, cacheKey.targetSize);
            if (!scaled) {
                if (failure) *failure = { LoadError::Decode, "RAW scale", 0, {} };
                return {};
            }
            if (!SourceFingerprintMatches(cacheKey)) {
                if (failure) *failure = { LoadError::Changed, "source fingerprint", 0, {} };
                return {};
            }

            auto destination = GetCachePath(cacheKey, outputDir);
            if (!SaveAsJpegAtomically(scaled, destination, failure)) {
                return {};
            }
            if (!SourceFingerprintMatches(cacheKey)) {
                if (failure) *failure = { LoadError::Changed, "source fingerprint", 0, {} };
                std::error_code ec;
                fs::remove(destination, ec);
                return {};
            }
            return destination;
        }
        catch (const std::exception& error) {
            if (failure) *failure = { LoadError::Unexpected, "RAW quality preview", 0, error.what() };
            return {};
        }
        catch (...) {
            if (failure) *failure = { LoadError::Unexpected, "RAW quality preview", 0, {} };
            return {};
        }
    });
}

std::wstring ThumbnailGenerator::GeneratePreview(
    const std::wstring& sourcePath,
    const std::wstring& outputDir,
    int previewSize,
    std::function<bool()> shouldCancel, LoadFailure* failure) {

    auto cacheKey = BuildCacheKey(sourcePath, previewSize);
    cacheKey.variant = MediaVariant::Preview;
    return GeneratePreview(cacheKey, outputDir, shouldCancel, failure);
}

std::wstring ThumbnailGenerator::GeneratePreview(
    const MediaCacheKey& cacheKey,
    const std::wstring& outputDir,
    std::function<bool()> shouldCancel, LoadFailure* failure) {

    if (formats::IsRawPath(cacheKey.sourcePath)) {
        return GenerateRawPreview(cacheKey, outputDir, false, shouldCancel, failure);
    }
    return Generate(cacheKey, outputDir, shouldCancel, failure);
}

} // namespace mimage::image
