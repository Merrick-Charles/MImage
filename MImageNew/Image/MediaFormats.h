#pragma once
#include <array>
#include <string>
#include <string_view>
#include <vector>

namespace mimage::image::formats {

// Admission and routing policy only. Installed WIC codecs, the LibRaw build,
// camera variant and file integrity still determine whether decoding succeeds.
// Keep imports, picker filters, search and all RAW consumers on this registry.
struct Format { std::string_view extension; bool raw; bool video = false; };
inline constexpr std::array Registry{
    Format{".jpg", false}, Format{".jpeg", false}, Format{".png", false},
    Format{".bmp", false}, Format{".gif", false}, Format{".tiff", false},
    Format{".tif", false}, Format{".heic", false}, Format{".heif", false},
    Format{".webp", false}, Format{".jpe", false}, Format{".jfif", false},
    Format{".avif", false}, Format{".dng", true}, Format{".cr2", true},
    Format{".cr3", true}, Format{".nef", true}, Format{".arw", true},
    Format{".orf", true}, Format{".rw2", true}, Format{".pef", true},
    Format{".raf", true}, Format{".3fr", true}, Format{".mef", true},
    Format{".mrw", true}, Format{".x3f", true}, Format{".erf", true},
    Format{".mp4", false, true}, Format{".mov", false, true}, Format{".m4v", false, true},
    Format{".mkv", false, true}, Format{".avi", false, true}, Format{".wmv", false, true}
};

template<class Char> inline bool EqualExtension(
    std::basic_string_view<Char> value, std::string_view ascii) {
    if (value.size() != ascii.size()) return false;
    for (size_t i = 0; i < value.size(); ++i) {
        auto ch = value[i];
        if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
        if (ch != static_cast<Char>(ascii[i])) return false;
    }
    return true;
}

template<class Char> inline std::basic_string_view<Char> ExtensionOf(
    std::basic_string_view<Char> path) {
    const auto dot = path.find_last_of(static_cast<Char>('.'));
    if (dot == path.npos) return {};
    const auto slash = path.find_last_of(static_cast<Char>('/'));
    const auto backslash = path.find_last_of(static_cast<Char>('\\'));
    const auto separator = slash == path.npos ? backslash :
        backslash == path.npos ? slash : (slash > backslash ? slash : backslash);
    if (separator != path.npos && dot < separator) return {};
    return path.substr(dot);
}

template<class Char> inline const Format* Find(std::basic_string_view<Char> extension) {
    for (const auto& format : Registry)
        if (EqualExtension(extension, format.extension)) return &format;
    return nullptr;
}

inline bool IsAcceptedExtension(std::string_view ext) { return Find(ext) != nullptr; }
inline bool IsAcceptedExtension(std::wstring_view ext) { return Find(ext) != nullptr; }
inline bool IsRawPath(std::string_view path) {
    const auto format = Find(ExtensionOf(path)); return format && format->raw;
}
inline bool IsRawPath(std::wstring_view path) {
    const auto format = Find(ExtensionOf(path)); return format && format->raw;
}
inline bool IsDngPath(std::wstring_view path) { return EqualExtension(ExtensionOf(path), ".dng"); }
template<class Char> inline bool IsVideoPath(std::basic_string_view<Char> path) {
    const auto format = Find(ExtensionOf(path)); return format && format->video;
}
inline bool IsVideoPath(const std::wstring& path) { return IsVideoPath(std::wstring_view(path)); }
inline bool IsVideoPath(const std::string& path) { return IsVideoPath(std::string_view(path)); }

inline const std::vector<std::wstring>& AcceptedExtensions() {
    static const auto result = [] {
        std::vector<std::wstring> values;
        for (const auto& format : Registry)
            values.emplace_back(format.extension.begin(), format.extension.end());
        return values;
    }();
    return result;
}

inline const std::wstring& OpenDialogPattern() {
    static const auto result = [] {
        std::wstring value;
        for (const auto& extension : AcceptedExtensions()) {
            if (!value.empty()) value += L';';
            value += L'*'; value += extension;
        }
        return value;
    }();
    return result;
}

inline std::vector<std::string> SearchExtensions(std::string value) {
    for (auto& ch : value) if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
    if (!value.empty() && value.front() == '.') value.erase(0, 1);
    if (value == "photo" || value == "image" || value == "raw" || value == "video") {
        std::vector<std::string> result;
        for (const auto& format : Registry)
            if (value == "raw" ? format.raw : value == "video" ? format.video : !format.video)
                result.emplace_back(format.extension.substr(1));
        return result;
    }
    if (value == "jpg" || value == "jpeg" || value == "jpe" || value == "jfif")
        return {"jpg", "jpeg", "jpe", "jfif"};
    if (value == "tif" || value == "tiff") return {"tif", "tiff"};
    if (IsAcceptedExtension("." + value)) return {value};
    return {};
}

} // namespace mimage::image::formats
