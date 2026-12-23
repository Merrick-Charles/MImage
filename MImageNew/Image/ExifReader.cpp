// [主要功能]: 图片 EXIF 元数据读取器实现
#include "pch.h"
#include <winrt/Windows.Storage.FileProperties.h>
#include "MediaFormats.h"
#include <libraw/libraw.h>
#include "ExifReader.h"
#include "DecodeIsolation.h"
#include "ThumbnailGenerator.h"

#include <ctime>
#include <cmath>

namespace mimage::image {

// ---------------------------------------------------------------------------
// Helper: convert known Windows property value to string
// ---------------------------------------------------------------------------
static std::string PropToString(const winrt::Windows::Foundation::IInspectable& val) {
    if (!val) return {};
    if (auto s = val.try_as<winrt::hstring>()) {
        return winrt::to_string(*s);
    }
    if (auto num = val.try_as<winrt::Windows::Foundation::IReference<double>>()) {
        char buf[64];
        sprintf_s(buf, "%.1f", num.Value());
        return buf;
    }
    if (auto num = val.try_as<winrt::Windows::Foundation::IReference<int32_t>>()) {
        return std::to_string(num.Value());
    }
    if (auto num = val.try_as<winrt::Windows::Foundation::IReference<uint32_t>>()) {
        return std::to_string(num.Value());
    }
    if (auto num = val.try_as<winrt::Windows::Foundation::IReference<uint16_t>>()) {
        return std::to_string(num.Value());
    }
    if (auto num = val.try_as<winrt::Windows::Foundation::IReference<int64_t>>()) {
        return std::to_string(num.Value());
    }
    if (auto num = val.try_as<winrt::Windows::Foundation::IReference<uint64_t>>()) {
        return std::to_string(num.Value());
    }
    if (auto num = val.try_as<winrt::Windows::Foundation::IReference<float>>()) {
        char buf[64];
        sprintf_s(buf, "%.1f", num.Value());
        return buf;
    }
    if (auto dt = val.try_as<winrt::Windows::Foundation::IReference<winrt::Windows::Foundation::DateTime>>()) {
        const FILETIME utcFt = winrt::clock::to_FILETIME(dt.Value());
        if (utcFt.dwHighDateTime == 0 && utcFt.dwLowDateTime == 0) {
            return {};
        }
        FILETIME localFt{};
        SYSTEMTIME st{};
        if (FileTimeToLocalFileTime(&utcFt, &localFt) &&
            FileTimeToSystemTime(&localFt, &st) &&
            st.wYear >= 1602 && st.wYear <= 9999) {
            char buf[32];
            sprintf_s(buf, "%04u-%02u-%02uT%02u:%02u:%02u",
                st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
            return buf;
        }
        return {};
    }
    return {};
}

// ---------------------------------------------------------------------------
// Helper: convert property value to double
// ---------------------------------------------------------------------------
static double PropToDouble(const winrt::Windows::Foundation::IInspectable& val) {
    if (!val) return 0.0;
    if (auto d = val.try_as<winrt::Windows::Foundation::IReference<double>>())
        return d.Value();
    if (auto f = val.try_as<winrt::Windows::Foundation::IReference<float>>())
        return static_cast<double>(f.Value());
    if (auto i = val.try_as<winrt::Windows::Foundation::IReference<int32_t>>())
        return static_cast<double>(i.Value());
    return 0.0;
}

// ---------------------------------------------------------------------------
// Helper: convert property value to int
// ---------------------------------------------------------------------------
static int PropToInt(const winrt::Windows::Foundation::IInspectable& val) {
    if (!val) return 0;
    if (auto i = val.try_as<winrt::Windows::Foundation::IReference<int32_t>>())
        return i.Value();
    if (auto u = val.try_as<winrt::Windows::Foundation::IReference<uint32_t>>())
        return static_cast<int>(u.Value());
    if (auto u16 = val.try_as<winrt::Windows::Foundation::IReference<uint16_t>>())
        return static_cast<int>(u16.Value());
    if (auto d = val.try_as<winrt::Windows::Foundation::IReference<double>>())
        return static_cast<int>(d.Value());
    return 0;
}

// ---------------------------------------------------------------------------
// Helper: build the list of property keys we want to retrieve
// ---------------------------------------------------------------------------
static winrt::Windows::Foundation::Collections::IVector<winrt::hstring>
BuildPropertyKeys() {
    auto keys = winrt::single_threaded_vector<winrt::hstring>();
    keys.Append(L"System.Image.HorizontalSize");
    keys.Append(L"System.Image.VerticalSize");
    keys.Append(L"System.Photo.Orientation");
    keys.Append(L"System.Photo.DateTaken");
    keys.Append(L"System.Photo.CameraModel");
    keys.Append(L"System.Photo.LensModel");
    keys.Append(L"System.Photo.FocalLength");
    keys.Append(L"System.Photo.ExposureTime");
    keys.Append(L"System.Photo.ISOSpeed");
    keys.Append(L"System.Photo.Aperture");
    keys.Append(L"System.Photo.FNumber");
    keys.Append(L"System.GPS.LatitudeDecimal");
    keys.Append(L"System.GPS.LongitudeDecimal");
    return keys;
}

// ---------------------------------------------------------------------------
// Helper: format exposure time as "1/Ns" or "Ns"
// ---------------------------------------------------------------------------
static std::string FormatExposureTime(double seconds) {
    if (seconds <= 0.0) return {};
    if (seconds < 1.0) {
        // Show as fraction: 1/N
        double recip = 1.0 / seconds;
        int n = static_cast<int>(std::round(recip));
        // Common rounding tolerances
        if (std::abs(recip - static_cast<double>(n)) < 0.02) {
            return "1/" + std::to_string(n) + "s";
        }
        char buf[32];
        sprintf_s(buf, "1/%.1fs", recip);
        return buf;
    }
    char buf[32];
    sprintf_s(buf, "%.1fs", seconds);
    return buf;
}

// ---------------------------------------------------------------------------
// Helper: format aperture as "f/N"
// ---------------------------------------------------------------------------
static std::string FormatAperture(double aperture) {
    if (aperture <= 0.0) return {};
    char buf[32];
    sprintf_s(buf, "f/%.1f", aperture);
    return buf;
}

// ---------------------------------------------------------------------------
// Helper: convert time_t (UTC) to ISO 8601 local-time string
// ---------------------------------------------------------------------------
static std::string TimeTToIso8601(time_t t) {
    if (t <= 0) return {};
    struct tm localTm{};
    localtime_s(&localTm, &t);
    char buf[64];
    strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%S", &localTm);
    return buf;
}

// ===========================================================================
//  ReadFromWic  – 使用 WinRT StorageFile 和 Properties API 读取属性
//  主要针对系统原生支持的常规格式(JPEG, PNG等)或安装了WIC解码器的格式。
// ===========================================================================
ExifData ExifReader::ReadFromWic(const std::wstring& filePath) {
    ExifData data;

    try {
        using namespace winrt::Windows::Storage;
        using namespace winrt::Windows::Foundation;
        using namespace winrt::Windows::Foundation::Collections;

        auto file = StorageFile::GetFileFromPathAsync(filePath).get();
        if (!file) return data;

        auto props = file.Properties();
        auto keys = BuildPropertyKeys();
        auto resultMap = props.RetrievePropertiesAsync(keys).get();

        // Walk the map
        data.width       = PropToInt(resultMap.Lookup(L"System.Image.HorizontalSize"));
        data.height      = PropToInt(resultMap.Lookup(L"System.Image.VerticalSize"));
        data.orientation = PropToInt(resultMap.Lookup(L"System.Photo.Orientation"));

        data.dateTaken    = PropToString(resultMap.Lookup(L"System.Photo.DateTaken"));
        data.cameraModel  = PropToString(resultMap.Lookup(L"System.Photo.CameraModel"));
        data.lens         = PropToString(resultMap.Lookup(L"System.Photo.LensModel"));

        // FocalLength is stored as double (mm)
        double fl = PropToDouble(resultMap.Lookup(L"System.Photo.FocalLength"));
        if (fl > 0.0) {
            char buf[32];
            sprintf_s(buf, "%.0fmm", fl);
            data.focalLength = buf;
        }

        // ExposureTime is stored as double (seconds)
        double et = PropToDouble(resultMap.Lookup(L"System.Photo.ExposureTime"));
        data.exposureTime = FormatExposureTime(et);

        data.iso = PropToInt(resultMap.Lookup(L"System.Photo.ISOSpeed"));

        // Aperture: try FNumber first (simpler), then Aperture
        double ap = PropToDouble(resultMap.Lookup(L"System.Photo.FNumber"));
        if (ap <= 0.0) {
            ap = PropToDouble(resultMap.Lookup(L"System.Photo.Aperture"));
        }
        data.aperture = FormatAperture(ap);

        // GPS
        double lat = PropToDouble(resultMap.Lookup(L"System.GPS.LatitudeDecimal"));
        double lon = PropToDouble(resultMap.Lookup(L"System.GPS.LongitudeDecimal"));
        if (lat != 0.0 || lon != 0.0) {
            data.gpsLatitude  = lat;
            data.gpsLongitude = lon;
            data.hasGps       = true;
        }
    }
    catch (const winrt::hresult_error& e) {
        OutputDebugStringA(("ReadFromWic hresult_error: " + winrt::to_string(e.message()) + "\n").c_str());
    }
    catch (const std::exception& e) {
        OutputDebugStringA(("ReadFromWic std::exception: " + std::string(e.what()) + "\n").c_str());
    }
    catch (...) {
        OutputDebugStringA("ReadFromWic: unknown exception\n");
    }

    return data;
}

// ===========================================================================
//  ReadFromRaw  – 使用 LibRaw 库直接解析 RAW 文件的元数据
//  避免了通过WIC读取RAW可能造成的兼容性或系统依赖问题。
// ===========================================================================
ExifData ExifReader::ReadFromRaw(const std::wstring& filePath) {
    ExifData data;

    try {
        auto raw = std::make_unique<LibRaw>();

        if (raw->open_file(filePath.c_str()) != LIBRAW_SUCCESS) {
            OutputDebugStringA(("ReadFromRaw: open_file failed for " +
                winrt::to_string(filePath) + "\n").c_str());
            return data;
        }

        // Image dimensions
        data.width  = raw->imgdata.sizes.width;
        data.height = raw->imgdata.sizes.height;

        // Camera make + model
        std::string make(raw->imgdata.idata.make);
        std::string model(raw->imgdata.idata.model);
        // Trim trailing spaces (LibRaw pads char arrays)
        auto trim = [](std::string& s) {
            while (!s.empty() && s.back() == ' ') s.pop_back();
            while (!s.empty() && s.front() == ' ') s.erase(0, 1);
        };
        trim(make);
        trim(model);
        if (!make.empty() || !model.empty()) {
            if (!make.empty() && !model.empty())
                data.cameraModel = make + " " + model;
            else
                data.cameraModel = make + model;
        }

        // ISO
        if (raw->imgdata.other.iso_speed > 0.0f) {
            data.iso = static_cast<int>(raw->imgdata.other.iso_speed);
        }

        // Timestamp → ISO 8601
        if (raw->imgdata.other.timestamp > 0) {
            data.dateTaken = TimeTToIso8601(raw->imgdata.other.timestamp);
        }

        // Aperture
        if (raw->imgdata.other.aperture > 0.0f) {
            data.aperture = FormatAperture(raw->imgdata.other.aperture);
        }

        // Shutter / exposure time
        if (raw->imgdata.other.shutter > 0.0f) {
            data.exposureTime = FormatExposureTime(raw->imgdata.other.shutter);
        }

        // Focal length
        if (raw->imgdata.other.focal_len > 0.0f) {
            char buf[32];
            sprintf_s(buf, "%.0fmm", raw->imgdata.other.focal_len);
            data.focalLength = buf;
        }

        // Lens: LibRaw stores lens info in imgdata.lens char arrays
        std::string lensStr;
        if (raw->imgdata.lens.Lens[0] != '\0') {
            lensStr = raw->imgdata.lens.Lens;
        }
        if (lensStr.empty() && raw->imgdata.lens.LensMake[0] != '\0') {
            lensStr = raw->imgdata.lens.LensMake;
        }
        trim(lensStr);
        data.lens = lensStr;

        // GPS from parsed_gps (LibRaw 0.19+)
        // The parsed_gps struct contains latitude/longitude as rational arrays
        auto& gps = raw->imgdata.other.parsed_gps;
        if (gps.latitude[0] != 0.0f || gps.latitude[1] != 0.0f || gps.latitude[2] != 0.0f) {
            double lat = gps.latitude[0] + gps.latitude[1] / 60.0 + gps.latitude[2] / 3600.0;
            if (gps.latref == 'S' || gps.latref == 's') lat = -lat;
            data.gpsLatitude = lat;
        }
        if (gps.longitude[0] != 0.0f || gps.longitude[1] != 0.0f || gps.longitude[2] != 0.0f) {
            double lon = gps.longitude[0] + gps.longitude[1] / 60.0 + gps.longitude[2] / 3600.0;
            if (gps.longref == 'W' || gps.longref == 'w') lon = -lon;
            data.gpsLongitude = lon;
        }
        data.hasGps = (data.gpsLatitude != 0.0 || data.gpsLongitude != 0.0);

        raw->recycle();
    }
    catch (const std::exception& e) {
        OutputDebugStringA(("ReadFromRaw std::exception: " + std::string(e.what()) + "\n").c_str());
    }
    catch (...) {
        OutputDebugStringA("ReadFromRaw: unknown exception\n");
    }

    return data;
}

// ===========================================================================
//  Read  – 自动根据文件扩展名分发到合适的读取方式
//  通过比对已知 RAW 格式扩展名列表进行判断。
// ===========================================================================
ExifData ExifReader::Read(const std::wstring& filePath) {
    if (formats::IsVideoPath(filePath)) {
        ExifData data;
        try {
            const auto key=ThumbnailGenerator::BuildCacheKey(filePath);
            auto metadata=DecodeIsolation::Run(key,fs::temp_directory_path().wstring(),
                worker::Operation::VideoMetadata,{},std::chrono::seconds(8));
            if (metadata.handled && !metadata.result.failure) {
                data.width=static_cast<int>(metadata.width);
                data.height=static_cast<int>(metadata.height);
            }
        } catch (...) { /* Import remains available even when video metadata is unsupported. */ }
        return data;
    }
    if (formats::IsRawPath(filePath)) return ReadFromRaw(filePath);

    return ReadFromWic(filePath);
}

} // namespace mimage::image
