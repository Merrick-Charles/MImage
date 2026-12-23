// [主要功能]: 文件路径处理与转换辅助工具
#pragma once

namespace mimage::core {

inline bool IsAsciiUnreserved(wchar_t ch)
{
    return (ch >= L'A' && ch <= L'Z') ||
        (ch >= L'a' && ch <= L'z') ||
        (ch >= L'0' && ch <= L'9') ||
        ch == L'-' || ch == L'.' || ch == L'_' || ch == L'~';
}

// [核心方法]: 将 URI 路径中的特殊字符进行百分号（Percent-Encoding）编码
inline std::wstring PercentEncodeUriPath(const std::wstring& path)
{
    std::wstring encoded;
    constexpr wchar_t hex[] = L"0123456789ABCDEF";

    for (wchar_t ch : path) {
        if (IsAsciiUnreserved(ch) || ch == L'/' || ch == L':') {
            encoded.push_back(ch);
            continue;
        }

        auto utf8 = winrt::to_string(std::wstring(1, ch));
        for (unsigned char byte : utf8) {
            encoded.push_back(L'%');
            encoded.push_back(hex[(byte >> 4) & 0x0F]);
            encoded.push_back(hex[byte & 0x0F]);
        }
    }

    return encoded;
}

// [核心方法]: 将普通的文件路径字符串转换为标准的文件 URI 格式（如 file:///C:/path/to/file）
inline winrt::hstring ToFileUri(const std::string& filePath)
{
    if (filePath.empty()) {
        return {};
    }

    if (filePath.starts_with("file://") ||
        filePath.starts_with("ms-appx://") ||
        filePath.starts_with("http://") ||
        filePath.starts_with("https://")) {
        return winrt::to_hstring(filePath);
    }

    std::wstring path(winrt::to_hstring(filePath));
    std::replace(path.begin(), path.end(), L'\\', L'/');

    std::wstring uri;
    if (path.starts_with(L"//")) {
        uri = L"file:" + path;
    } else {
        uri = L"file:///" + path;
    }

    return winrt::hstring(PercentEncodeUriPath(uri));
}

// [核心方法]: 校验本地常规文件路径是否安全可用于外部 Shell 打开（拒绝 URL/协议、目录、控制字符及引号注入）
inline bool IsSafeLocalFilePath(const std::wstring& path)
{
    if (path.empty()) {
        return false;
    }

    for (wchar_t ch : path) {
        if (static_cast<unsigned>(ch) < 0x20u || ch == L'"') {
            return false;
        }
    }

    const std::filesystem::path fsPath(path);
    if (!fsPath.is_absolute()) {
        return false;
    }

    std::error_code ec;
    return std::filesystem::is_regular_file(fsPath, ec) && !ec;
}

// [核心方法]: 校验为本地常规文件后使用默认应用打开
inline bool SafeOpenLocalFile(const std::wstring& path)
{
    if (!IsSafeLocalFilePath(path)) {
        return false;
    }
    const auto result = ShellExecuteW(nullptr, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    return reinterpret_cast<INT_PTR>(result) > 32;
}

// [核心方法]: 校验为本地常规文件后在资源管理器中选中显示
inline bool SafeRevealInExplorer(const std::wstring& path)
{
    if (!IsSafeLocalFilePath(path)) {
        return false;
    }
    const std::wstring cmd = L"/select,\"" + path + L"\"";
    const auto result = ShellExecuteW(nullptr, L"open", L"explorer.exe", cmd.c_str(), nullptr, SW_SHOWNORMAL);
    return reinterpret_cast<INT_PTR>(result) > 32;
}

} // namespace mimage::core
