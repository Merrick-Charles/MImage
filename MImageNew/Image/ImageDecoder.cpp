// [主要功能]: 图像解码器实现
#include "pch.h"
#include <winrt/Windows.Storage.FileProperties.h>
#include "MediaFormats.h"
#include <libraw/libraw.h>
#include "ImageDecoder.h"
#include "DecodeSafetyLimits.h"
#include "RawDecodePolicy.h"
#include "MediaTrace.h"
#include "Core/DiagnosticLog.h"
#include <cstdint>
#include <limits>


namespace mimage::image {

namespace {

uint16_t ReadExifOrientation(IWICBitmapFrameDecode* frame, bool embeddedThumbnail)
{
    if (!frame) {
        return embeddedThumbnail ? 0 : 1;
    }

    winrt::com_ptr<IWICMetadataQueryReader> metadata;
    if (FAILED(frame->GetMetadataQueryReader(metadata.put())) || !metadata) {
        return embeddedThumbnail ? 0 : 1;
    }

    auto readPath = [&](LPCWSTR path) -> uint16_t {
        PROPVARIANT value{};
        PropVariantInit(&value);
        uint32_t orientation = 0;
        if (SUCCEEDED(metadata->GetMetadataByName(path, &value))) {
            if (value.vt == VT_UI2) {
                orientation = value.uiVal;
            }
            else if (value.vt == VT_UI4) {
                orientation = value.ulVal;
            }
        }
        PropVariantClear(&value);
        return orientation >= 1 && orientation <= 8 ? static_cast<uint16_t>(orientation) : 0;
    };

    // IFD0 describes the main pixels; IFD1/SubIFD describes embedded pixels.
    // A thumbnail may already be upright even when the main image is not.
    uint16_t orientation = readPath(embeddedThumbnail ?
        L"/app1/thumb/{ushort=274}" : L"/app1/ifd/{ushort=274}");
    if (orientation == 0) {
        orientation = readPath(embeddedThumbnail ?
            L"/ifd/thumb/{ushort=274}" : L"/ifd/{ushort=274}");
    }
    // An untagged embedded bitmap has ambiguous orientation. Let the caller
    // use main-frame pixels instead of guessing from dimensions or IFD0.
    return orientation ? orientation : (embeddedThumbnail ? 0 : 1);
}

WICBitmapTransformOptions TransformForExifOrientation(uint16_t orientation)
{
    switch (orientation) {
    case 2: return WICBitmapTransformFlipHorizontal;
    case 3: return WICBitmapTransformRotate180;
    case 4: return WICBitmapTransformFlipVertical;
    case 5:
        return static_cast<WICBitmapTransformOptions>(
            WICBitmapTransformRotate270 | WICBitmapTransformFlipHorizontal);
    case 6: return WICBitmapTransformRotate90;
    case 7:
        return static_cast<WICBitmapTransformOptions>(
            WICBitmapTransformRotate90 | WICBitmapTransformFlipHorizontal);
    case 8: return WICBitmapTransformRotate270;
    default: return WICBitmapTransformRotate0;
    }
}

} // namespace

// ===========================================================================
//  GetFactory  – 创建当前调用使用的 WIC 图像工厂。
//  不跨 apartment 缓存 COM 接口，确保 factory 在调用链结束时、工作线程
//  CoUninitialize 之前释放；创建失败也不会污染后续调用。
// ===========================================================================
winrt::com_ptr<IWICImagingFactory> ImageDecoder::GetFactory() {
    winrt::com_ptr<IWICImagingFactory> factory;
    HRESULT hr = CoCreateInstance(
        CLSID_WICImagingFactory,
        nullptr,
        CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(factory.put()));
    if (FAILED(hr)) {
        OutputDebugStringA(("ImageDecoder: CoCreateInstance WICImagingFactory failed hr=" +
            std::to_string(static_cast<unsigned long>(hr)) + "\n").c_str());
    }
    return factory;
}

winrt::com_ptr<IWICBitmapSource> ImageDecoder::ScaleToSize(
    winrt::com_ptr<IWICBitmapSource> source, int size) {

    if (!source || size <= 0) return nullptr;

    try {
        UINT srcW = 0, srcH = 0;
        source->GetSize(&srcW, &srcH);
        if (srcW == 0 || srcH == 0) return nullptr;

        auto factory = ImageDecoder::GetFactory();
        if (!factory) return nullptr;

        // --- 1. Scale so the smaller dimension equals `size` ---
        // This ensures the thumbnail has sufficient resolution for a `size`x`size` box,
        // while preserving the panoramic aspect ratio.
        double scale = static_cast<double>(size) / static_cast<double>(std::min(srcW, srcH));
        // Keep pathological panoramas from allocating multi-gigabyte previews.
        constexpr double MaxDimension = 16384.0;
        constexpr double MaxPixels = 64.0 * 1024.0 * 1024.0;
        scale = std::min(scale, MaxDimension / std::max(srcW, srcH));
        scale = std::min(scale, std::sqrt(MaxPixels / (static_cast<double>(srcW) * srcH)));
        
        // Prevent upscaling if the original image is smaller than the requested thumbnail size
        if (scale > 1.0) {
            return source;
        }

        UINT scaledW = std::max(1u, static_cast<UINT>(srcW * scale + 0.5));
        UINT scaledH = std::max(1u, static_cast<UINT>(srcH * scale + 0.5));

        winrt::com_ptr<IWICBitmapScaler> scaler;
        HRESULT hr = factory->CreateBitmapScaler(scaler.put());
        if (FAILED(hr)) {
            OutputDebugStringA("ScaleForThumbnail: CreateBitmapScaler failed\n");
            return nullptr;
        }

        hr = scaler->Initialize(
            source.get(),
            scaledW,
            scaledH,
            WICBitmapInterpolationModeFant);

        if (FAILED(hr)) {
            OutputDebugStringA("ScaleForThumbnail: scaler Initialize failed\n");
            return nullptr;
        }

        return scaler;
    }
    catch (const std::exception& e) {
        OutputDebugStringA(("ScaleForThumbnail std::exception: " + std::string(e.what()) + "\n").c_str());
    }
    catch (...) {
        OutputDebugStringA("ScaleForThumbnail: unknown exception\n");
    }
    return nullptr;
}

winrt::com_ptr<IWICBitmapSource> ImageDecoder::NormalizeOrientation(
    winrt::com_ptr<IWICBitmapSource> source,
    winrt::com_ptr<IWICBitmapFrameDecode> frame, int targetSize, bool embeddedThumbnail) {

    if (!source) {
        return nullptr;
    }

    const auto orientation = ReadExifOrientation(frame.get(), embeddedThumbnail);
    if (orientation == 0) return nullptr;

    // Place the scaler immediately after the decoder so JPEG native reduction
    // runs before rotation. Cache the reduced pixels to avoid repeated decoder
    // pulls when a rotator/encoder requests non-sequential rows.
    if (targetSize > 0) {
        source = ScaleToSize(source, targetSize);
        if (!source) return nullptr;
    }
    auto transform = TransformForExifOrientation(orientation);
    if (transform == WICBitmapTransformRotate0) {
        return source;
    }

    auto factory = GetFactory();
    if (!factory) {
        return source;
    }

    if (targetSize > 0) {
        winrt::com_ptr<IWICBitmap> cached;
        auto hr = factory->CreateBitmapFromSource(source.get(), WICBitmapCacheOnLoad, cached.put());
        if (FAILED(hr)) return nullptr;
        source = cached;
    }

    winrt::com_ptr<IWICBitmapFlipRotator> rotator;
    HRESULT hr = factory->CreateBitmapFlipRotator(rotator.put());
    if (FAILED(hr) || !rotator) {
        return source;
    }

    hr = rotator->Initialize(source.get(), transform);
    if (FAILED(hr)) {
        OutputDebugStringA("NormalizeOrientation: flip/rotate Initialize failed\n");
        return source;
    }
    return rotator;
}

// ===========================================================================
//  Decode  – WIC 解码器，用于标准图像格式
//  读取图片尺寸，并将解码出的像素数据统一转换为 32bpp BGRA 格式，便于后续处理。
// ===========================================================================
DecodedImage ImageDecoder::Decode(const std::wstring& filePath, int targetSize) {
    DecodedImage result;

    try {
        auto factory = GetFactory();
        if (!factory) { result.failure = { LoadError::Decode, "创建 WIC 工厂", 0, {} }; return result; }

        winrt::com_ptr<IWICBitmapDecoder> decoder;
        HRESULT hr = factory->CreateDecoderFromFilename(
            filePath.c_str(),
            nullptr,                     // no preferred vendor
            GENERIC_READ,
            WICDecodeMetadataCacheOnDemand,
            decoder.put());
        if (FAILED(hr)) {
            result.failure = HresultFailure("WIC 打开文件", hr);
            OutputDebugStringA(("Decode: CreateDecoderFromFilename failed for " +
                winrt::to_string(filePath) + "\n").c_str());
            return result;
        }

        winrt::com_ptr<IWICBitmapFrameDecode> frame;
        hr = decoder->GetFrame(0, frame.put());
        if (FAILED(hr)) {
            result.failure = HresultFailure("WIC 读取首帧", hr);
            OutputDebugStringA(("Decode: GetFrame failed for " +
                winrt::to_string(filePath) + "\n").c_str());
            return result;
        }

        UINT rawW = 0, rawH = 0;
        hr = frame->GetSize(&rawW, &rawH);
        if (FAILED(hr)) {
            result.failure = HresultFailure("WIC 获取尺寸", hr);
            return result;
        }
        if (auto dimFailure = ValidateImageDimensions(rawW, rawH, "WIC 尺寸校验")) {
            result.failure = std::move(dimFailure);
            return result;
        }

        winrt::com_ptr<IWICBitmapSource> oriented;
        TraceCodecCall("WIC scale/orientation", filePath, [&] {
            oriented = NormalizeOrientation(frame.as<IWICBitmapSource>(), frame, targetSize);
            return oriented ? S_OK : E_FAIL;
        });
        if (!oriented) {
            result.failure = { LoadError::Decode, "应用图片方向", 0, {} };
            return result;
        }

        // Get display dimensions after applying EXIF orientation.
        UINT width = 0, height = 0;
        oriented->GetSize(&width, &height);
        result.width  = static_cast<int>(width);
        result.height = static_cast<int>(height);

        // Convert to 32bpp BGRA for consistent pixel format
        winrt::com_ptr<IWICFormatConverter> converter;
        hr = factory->CreateFormatConverter(converter.put());
        if (FAILED(hr)) {
            result.failure = HresultFailure("WIC 创建格式转换器", hr);
            OutputDebugStringA("Decode: CreateFormatConverter failed\n");
            return result;
        }

        hr = converter->Initialize(
            oriented.get(),
            GUID_WICPixelFormat32bppBGRA,
            WICBitmapDitherTypeNone,
            nullptr,       // no palette
            0.0f,          // alpha threshold
            WICBitmapPaletteTypeMedianCut);
        if (FAILED(hr)) {
            result.failure = HresultFailure("WIC 转换像素格式", hr);
            OutputDebugStringA(("Decode: FormatConverter Initialize failed for " +
                winrt::to_string(filePath) + "\n").c_str());
            return result;
        }

        result.bitmap = converter;
    }
    catch (const std::exception& e) {
        result.failure = { LoadError::Unexpected, "WIC 解码", 0, e.what() };
        OutputDebugStringA(("Decode std::exception: " + std::string(e.what()) + "\n").c_str());
    }
    catch (...) {
        result.failure = { LoadError::Unexpected, "WIC 解码", 0, {} };
        OutputDebugStringA("Decode: unknown exception\n");
    }

    return result;
}

// ===========================================================================
//  DecodeRaw  – LibRaw 解码器，用于处理 RAW 图像格式
//  配置 LibRaw 使用 half_size(半尺寸)、相机的白平衡，以及 sRGB 色彩空间输出，并封装为 WIC 格式。
// ===========================================================================
DecodedImage ImageDecoder::DecodeVideo(const std::wstring& filePath, int targetSize) {
    DecodedImage result;
#ifndef MIMAGE_DECODE_WORKER
    (void)filePath; (void)targetSize;
    result.failure = { LoadError::Decode, "video isolation", 0, "Video codecs must run in the decode worker." };
#else
    try {
        using namespace winrt::Windows::Storage;
        using namespace winrt::Windows::Storage::FileProperties;
        auto file = StorageFile::GetFileFromPathAsync(filePath).get();
        auto thumbnail = file.GetThumbnailAsync(ThumbnailMode::SingleItem,
            static_cast<uint32_t>(std::clamp(targetSize,1,16384)), ThumbnailOptions::ResizeThumbnail).get();
        if (!thumbnail || thumbnail.Type() != ThumbnailType::Image ||
            thumbnail.Size() == 0 || thumbnail.Size() > 64ull*1024*1024) {
            result.failure = { LoadError::Decode, "video thumbnail", 0,
                "Windows could not extract a video frame; the file or installed codec may be unsupported." };
            return result;
        }
        winrt::Windows::Storage::Streams::DataReader reader(thumbnail.GetInputStreamAt(0));
        const auto length = static_cast<uint32_t>(thumbnail.Size());
        if (reader.LoadAsync(length).get() != length) {
            result.failure = { LoadError::Decode, "video thumbnail stream", 0, "Incomplete video thumbnail." };
            return result;
        }
        std::vector<BYTE> bytes(length); reader.ReadBytes(bytes);
        auto factory = GetFactory();
        winrt::com_ptr<IWICStream> stream;
        winrt::check_hresult(factory->CreateStream(stream.put()));
        winrt::check_hresult(stream->InitializeFromMemory(bytes.data(),length));
        winrt::com_ptr<IWICBitmapDecoder> decoder;
        winrt::check_hresult(factory->CreateDecoderFromStream(stream.get(),nullptr,WICDecodeMetadataCacheOnLoad,decoder.put()));
        winrt::com_ptr<IWICBitmapFrameDecode> frame;
        winrt::check_hresult(decoder->GetFrame(0,frame.put()));
        auto source = NormalizeOrientation(frame.as<IWICBitmapSource>(),frame,targetSize);
        if (!source) {
            result.failure = { LoadError::Decode, "WIC 方向矫正失败", E_FAIL, {} };
            return result;
        }
        winrt::com_ptr<IWICBitmap> pixels;
        // Materialize before the temporary encoded byte buffer is destroyed.
        winrt::check_hresult(factory->CreateBitmapFromSource(source.get(),WICBitmapCacheOnLoad,pixels.put()));
        UINT width=0,height=0; winrt::check_hresult(pixels->GetSize(&width,&height));
        result.bitmap=pixels; result.width=width; result.height=height;
    } catch (const winrt::hresult_error& error) {
        result.failure=HresultFailure("video thumbnail",error.code());
    } catch (const std::exception& error) {
        result.failure={LoadError::Decode,"video thumbnail",0,error.what()};
    }
#endif
    return result;
}

DecodedImage ImageDecoder::DecodeRaw(
    const std::wstring& filePath, bool halfSize, std::function<bool()> shouldCancel) {
    DecodedImage result;
    LoadBudget budget(std::move(shouldCancel));
    std::string stage = "RAW open";
    auto stopped = [&] { if (!budget.Stop()) return false; result.failure = budget.Failure(stage); return true; };
    auto failed = [&](int code) {
        if (code == LIBRAW_SUCCESS) return false;
        result.failure = budget.Stop() ? budget.Failure(stage) :
            LoadFailure{ LoadError::Decode, stage, code, LibRaw::strerror(code) };
        return true;
    };
    try {
        if (stopped()) return result;
        auto raw = std::make_unique<LibRaw>();
        raw->set_progress_handler([](void* data, LibRaw_progress, int, int) -> int {
            return static_cast<LoadBudget*>(data)->Stop() ? 1 : 0;
        }, &budget);
        if (failed(TraceCodecCall(stage, filePath, [&] { return raw->open_file(filePath.c_str()); })) || stopped()) return result;
        if (raw->imgdata.sizes.width > 0 || raw->imgdata.sizes.height > 0) {
            if (auto dimFailure = ValidateImageDimensions(
                    raw->imgdata.sizes.width, raw->imgdata.sizes.height, "RAW 尺寸校验")) {
                result.failure = std::move(dimFailure);
                return result;
            }
        }
        if (raw->imgdata.sizes.raw_width > 0 || raw->imgdata.sizes.raw_height > 0) {
            if (auto dimFailure = ValidateImageDimensions(
                    raw->imgdata.sizes.raw_width, raw->imgdata.sizes.raw_height, "RAW 传感器尺寸校验")) {
                result.failure = std::move(dimFailure);
                return result;
            }
        }
        ConfigureRawDecodeParams(raw->imgdata.params, halfSize);
        stage = "RAW unpack";
        if (failed(TraceCodecCall(stage, filePath, [&] { return raw->unpack(); })) || stopped()) return result;

        stage = "RAW process";
        if (failed(TraceCodecCall(stage, filePath, [&] { return raw->dcraw_process(); })) || stopped()) return result;
        stage = "RAW pixels";
        int code = LIBRAW_SUCCESS;
        auto* pixels = raw->dcraw_make_mem_image(&code);
        std::unique_ptr<libraw_processed_image_t, decltype(&LibRaw::dcraw_clear_mem)>
            memory(pixels, LibRaw::dcraw_clear_mem);
        if (failed(code) || stopped()) return result;
        if (!pixels || pixels->data_size == 0 || pixels->type != LIBRAW_IMAGE_BITMAP ||
            pixels->colors != 3 || pixels->bits != 8 || pixels->width == 0 || pixels->height == 0 ||
            static_cast<uint64_t>(pixels->width) * pixels->height * 3 > pixels->data_size) {
            result.failure = { LoadError::Decode, stage, 0, "Unsupported RAW pixel layout" };
            return result;
        }
        result.width = pixels->width;
        result.height = pixels->height;
        result.bitmap = CreateBitmapFromPixels(pixels->data, pixels->width, pixels->height, pixels->width * 3);
        if (!result.bitmap) result.failure = { LoadError::Decode, stage, 0, "Cannot create WIC bitmap" };
    } catch (const std::exception& error) {
        result.failure = { LoadError::Unexpected, stage, 0, error.what() };
    } catch (...) { result.failure = { LoadError::Unexpected, stage, 0, {} }; }
    return result;
}

// ===========================================================================
//  DecodeAuto  – 自动检测格式并分发
//  DNG 优先尝试可用的 WIC 解码器，失败再使用 LibRaw；系统未必安装相应 codec。
// ===========================================================================
DecodedImage ImageDecoder::DecodeAuto(const std::wstring& filePath, std::function<bool()> shouldCancel, int targetSize) {
    if (formats::IsVideoPath(filePath)) return DecodeVideo(filePath,targetSize);
    // WIC codecs are optional on a given system. DNG keeps its existing
    // WIC-first fallback; the remaining admitted RAW types use LibRaw.
    if (formats::IsDngPath(filePath)) {
        auto result = Decode(filePath, targetSize);
        if (result.bitmap) return result;
        return DecodeRaw(filePath, true, shouldCancel);
    }
    if (formats::IsRawPath(filePath)) return DecodeRaw(filePath, true, shouldCancel);

    return Decode(filePath, targetSize);
}

// ===========================================================================
//  CreateBitmapFromPixels  – 将裸像素数据封装为 WIC 位图
//  先创建 24bpp RGB 内存位图，然后转换为标准的 32bpp BGRA 格式。
// ===========================================================================
winrt::com_ptr<IWICBitmapSource> ImageDecoder::CreateBitmapFromPixels(
    const uint8_t* data, int width, int height, int stride) {

    winrt::com_ptr<IWICBitmapSource> result;

    if (!data || width <= 0 || height <= 0 || stride <= 0) return result;

    try {
        auto factory = GetFactory();
        if (!factory) return result;

        const auto totalBytes = static_cast<uint64_t>(stride) * height;
        if (totalBytes > UINT_MAX) return result;
        UINT dataSize = static_cast<UINT>(totalBytes);

        winrt::com_ptr<IWICBitmap> bitmap;
        HRESULT hr = factory->CreateBitmapFromMemory(
            static_cast<UINT>(width),
            static_cast<UINT>(height),
            GUID_WICPixelFormat24bppRGB,
            static_cast<UINT>(stride),
            dataSize,
            const_cast<BYTE*>(data),
            bitmap.put());

        if (FAILED(hr)) {
            OutputDebugStringA("CreateBitmapFromPixels: CreateBitmapFromMemory failed\n");
            return result;
        }

        // Convert the 24bpp RGB bitmap to 32bpp BGRA format for compatibility with all WIC operations
        winrt::com_ptr<IWICFormatConverter> converter;
        hr = factory->CreateFormatConverter(converter.put());
        if (FAILED(hr)) {
            OutputDebugStringA("CreateBitmapFromPixels: CreateFormatConverter failed\n");
            return result;
        }

        hr = converter->Initialize(
            bitmap.get(),
            GUID_WICPixelFormat32bppBGRA,
            WICBitmapDitherTypeNone,
            nullptr,       // no palette
            0.0f,          // alpha threshold
            WICBitmapPaletteTypeMedianCut);

        if (FAILED(hr)) {
            OutputDebugStringA("CreateBitmapFromPixels: FormatConverter Initialize failed\n");
            return result;
        }

        result = converter;
    }
    catch (const std::exception& e) {
        OutputDebugStringA(("CreateBitmapFromPixels std::exception: " + std::string(e.what()) + "\n").c_str());
    }
    catch (...) {
        OutputDebugStringA("CreateBitmapFromPixels: unknown exception\n");
    }

    return result;
}

// ===========================================================================
//  ProbeDimensions (OPT-23) - 快速探测文件分辨率与方向（仅读取文件头元数据）
// ===========================================================================
bool ImageDecoder::ProbeDimensions(
    const std::wstring& filePath,
    int& width,
    int& height,
    int& orientation) {
    width = height = 0;
    orientation = 1;

    try {
        auto factory = GetFactory();
        if (!factory) return false;

        winrt::com_ptr<IWICBitmapDecoder> decoder;
        HRESULT hr = factory->CreateDecoderFromFilename(
            filePath.c_str(),
            nullptr,
            GENERIC_READ,
            WICDecodeMetadataCacheOnDemand,
            decoder.put());
        if (FAILED(hr)) return false;

        winrt::com_ptr<IWICBitmapFrameDecode> frame;
        hr = decoder->GetFrame(0, frame.put());
        if (FAILED(hr)) return false;

        UINT rawW = 0, rawH = 0;
        hr = frame->GetSize(&rawW, &rawH);
        if (FAILED(hr) || rawW == 0 || rawH == 0) return false;

        orientation = static_cast<int>(ReadExifOrientation(frame.get(), false));
        if (orientation <= 0 || orientation > 8) orientation = 1;

        if (orientation >= 5 && orientation <= 8) {
            width = static_cast<int>(rawH);
            height = static_cast<int>(rawW);
        } else {
            width = static_cast<int>(rawW);
            height = static_cast<int>(rawH);
        }
        return true;
    } catch (...) {
        return false;
    }
}

// ===========================================================================
//  DecodeRegion (OPT-23) - 视口流式分块瓦片解码器，仅解出当前视口 ROI 矩形区域
// ===========================================================================
DecodedTile ImageDecoder::DecodeRegion(
    const std::wstring& filePath,
    int roiX,
    int roiY,
    int roiWidth,
    int roiHeight,
    std::function<bool()> shouldCancel) {

    DecodedTile result;
    if (shouldCancel && shouldCancel()) {
        result.failure = { LoadError::Cancelled, "视口瓦片解码取消", 0, {} };
        return result;
    }

    try {
        auto factory = GetFactory();
        if (!factory) {
            result.failure = { LoadError::Decode, "创建 WIC 工厂", 0, {} };
            return result;
        }

        winrt::com_ptr<IWICBitmapDecoder> decoder;
        HRESULT hr = factory->CreateDecoderFromFilename(
            filePath.c_str(),
            nullptr,
            GENERIC_READ,
            WICDecodeMetadataCacheOnDemand,
            decoder.put());
        if (FAILED(hr)) {
            result.failure = HresultFailure("WIC 打开文件解码瓦片", hr);
            return result;
        }

        if (shouldCancel && shouldCancel()) return result;

        winrt::com_ptr<IWICBitmapFrameDecode> frame;
        hr = decoder->GetFrame(0, frame.put());
        if (FAILED(hr)) {
            result.failure = HresultFailure("WIC 读取首帧解码瓦片", hr);
            return result;
        }

        UINT rawW = 0, rawH = 0;
        hr = frame->GetSize(&rawW, &rawH);
        if (FAILED(hr) || rawW == 0 || rawH == 0) {
            result.failure = { LoadError::Decode, "获取图像尺寸失败", 0, {} };
            return result;
        }
        if (auto dimFailure = ValidateImageDimensions(rawW, rawH, "瓦片尺寸校验")) {
            result.failure = std::move(dimFailure);
            return result;
        }

        uint16_t orientation = ReadExifOrientation(frame.get(), false);
        const bool isRotated90 = (orientation >= 5 && orientation <= 8);
        const int dispW = static_cast<int>(isRotated90 ? rawH : rawW);
        const int dispH = static_cast<int>(isRotated90 ? rawW : rawH);

        result.originalWidth = dispW;
        result.originalHeight = dispH;

        // Clamp display ROI to image boundaries
        const int cRoiX = std::clamp(roiX, 0, dispW - 1);
        const int cRoiY = std::clamp(roiY, 0, dispH - 1);
        const int cRoiW = std::clamp(roiWidth, 1, dispW - cRoiX);
        const int cRoiH = std::clamp(roiHeight, 1, dispH - cRoiY);

        // Map display ROI to raw frame coordinates
        int rawRoiX = cRoiX;
        int rawRoiY = cRoiY;
        int rawRoiW = cRoiW;
        int rawRoiH = cRoiH;

        switch (orientation) {
        case 2: // Flip Horizontal
            rawRoiX = static_cast<int>(rawW) - (cRoiX + cRoiW);
            break;
        case 3: // Rotate 180
            rawRoiX = static_cast<int>(rawW) - (cRoiX + cRoiW);
            rawRoiY = static_cast<int>(rawH) - (cRoiY + cRoiH);
            break;
        case 4: // Flip Vertical
            rawRoiY = static_cast<int>(rawH) - (cRoiY + cRoiH);
            break;
        case 5: // Rotate 270 + Flip H
            rawRoiX = cRoiY;
            rawRoiY = cRoiX;
            rawRoiW = cRoiH;
            rawRoiH = cRoiW;
            break;
        case 6: // Rotate 90 CW
            rawRoiX = cRoiY;
            rawRoiY = static_cast<int>(rawH) - (cRoiX + cRoiW);
            rawRoiW = cRoiH;
            rawRoiH = cRoiW;
            break;
        case 7: // Rotate 90 + Flip H
            rawRoiX = static_cast<int>(rawW) - (cRoiY + cRoiH);
            rawRoiY = static_cast<int>(rawH) - (cRoiX + cRoiW);
            rawRoiW = cRoiH;
            rawRoiH = cRoiW;
            break;
        case 8: // Rotate 270 CW
            rawRoiX = static_cast<int>(rawW) - (cRoiY + cRoiH);
            rawRoiY = cRoiX;
            rawRoiW = cRoiH;
            rawRoiH = cRoiW;
            break;
        default:
            break;
        }

        rawRoiX = std::clamp(rawRoiX, 0, static_cast<int>(rawW) - 1);
        rawRoiY = std::clamp(rawRoiY, 0, static_cast<int>(rawH) - 1);
        rawRoiW = std::clamp(rawRoiW, 1, static_cast<int>(rawW) - rawRoiX);
        rawRoiH = std::clamp(rawRoiH, 1, static_cast<int>(rawH) - rawRoiY);

        if (shouldCancel && shouldCancel()) return result;

        // Extract sub-rectangle directly from decoder frame
        winrt::com_ptr<IWICBitmap> rawTileBitmap;
        hr = factory->CreateBitmapFromSourceRect(
            frame.get(),
            static_cast<UINT>(rawRoiX),
            static_cast<UINT>(rawRoiY),
            static_cast<UINT>(rawRoiW),
            static_cast<UINT>(rawRoiH),
            rawTileBitmap.put());

        // Fallback: if codec doesn't support sub-rect directly on frame, try format converter first
        if (FAILED(hr) || !rawTileBitmap) {
            winrt::com_ptr<IWICFormatConverter> frameConv;
            if (SUCCEEDED(factory->CreateFormatConverter(frameConv.put())) &&
                SUCCEEDED(frameConv->Initialize(frame.get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0.0f, WICBitmapPaletteTypeMedianCut))) {
                hr = factory->CreateBitmapFromSourceRect(
                    frameConv.get(),
                    static_cast<UINT>(rawRoiX),
                    static_cast<UINT>(rawRoiY),
                    static_cast<UINT>(rawRoiW),
                    static_cast<UINT>(rawRoiH),
                    rawTileBitmap.put());
            }
        }

        if (FAILED(hr) || !rawTileBitmap) {
            result.failure = HresultFailure("WIC 提取视口瓦片源矩形", hr);
            return result;
        }

        if (shouldCancel && shouldCancel()) return result;

        winrt::com_ptr<IWICBitmapSource> orientedSource = rawTileBitmap;
        auto transform = TransformForExifOrientation(orientation);
        if (transform != WICBitmapTransformRotate0) {
            winrt::com_ptr<IWICBitmapFlipRotator> rotator;
            hr = factory->CreateBitmapFlipRotator(rotator.put());
            if (SUCCEEDED(hr) && rotator) {
                if (SUCCEEDED(rotator->Initialize(rawTileBitmap.get(), transform))) {
                    orientedSource = rotator;
                }
            }
        }

        winrt::com_ptr<IWICFormatConverter> converter;
        hr = factory->CreateFormatConverter(converter.put());
        if (SUCCEEDED(hr) && converter) {
            if (SUCCEEDED(converter->Initialize(
                orientedSource.get(),
                GUID_WICPixelFormat32bppBGRA,
                WICBitmapDitherTypeNone,
                nullptr,
                0.0f,
                WICBitmapPaletteTypeMedianCut))) {
                orientedSource = converter;
            }
        }

        UINT outW = 0, outH = 0;
        orientedSource->GetSize(&outW, &outH);
        if (outW == 0 || outH == 0) {
            result.failure = { LoadError::Decode, "视口瓦片尺寸无效", 0, {} };
            return result;
        }

        const uint64_t totalBytes64 = static_cast<uint64_t>(outW) * static_cast<uint64_t>(outH) * 4ULL;
        constexpr uint64_t kMaxTileBytes = 256ULL * 1024ULL * 1024ULL;
        if (totalBytes64 > kMaxTileBytes || totalBytes64 > (std::numeric_limits<UINT>::max)()) {
            result.failure = { LoadError::Decode, "视口瓦片尺寸超出内存保护上限", 0, {} };
            return result;
        }

        const UINT stride = outW * 4;
        const UINT bufferSize = static_cast<UINT>(totalBytes64);
        result.bgraPixels.resize(bufferSize);

        WICRect copyRect{ 0, 0, static_cast<INT>(outW), static_cast<INT>(outH) };
        hr = orientedSource->CopyPixels(&copyRect, stride, bufferSize, result.bgraPixels.data());
        if (FAILED(hr)) {
            result.failure = HresultFailure("WIC 拷贝视口瓦片像素", hr);
            result.bgraPixels.clear();
            return result;
        }

        result.roiX = cRoiX;
        result.roiY = cRoiY;
        result.roiWidth = static_cast<int>(outW);
        result.roiHeight = static_cast<int>(outH);
    }
    catch (const std::exception& e) {
        result.failure = { LoadError::Unexpected, "视口瓦片解码异常", 0, e.what() };
        result.bgraPixels.clear();
    }
    catch (...) {
        result.failure = { LoadError::Unexpected, "视口瓦片解码未知异常", 0, {} };
        result.bgraPixels.clear();
    }

    return result;
}

} // namespace mimage::image
