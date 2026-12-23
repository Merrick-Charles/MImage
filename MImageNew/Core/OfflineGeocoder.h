// [主要功能]: 纯离线 WGS-84 反向地理编码引擎头文件
#pragma once
#include <charconv>
#include <cmath>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>

struct sqlite3;
struct sqlite3_stmt;

namespace mimage::core {

namespace detail {

inline std::string_view TrimAscii(std::string_view s) noexcept {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n')) {
        s.remove_prefix(1);
    }
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) {
        s.remove_suffix(1);
    }
    return s;
}

inline bool IsFiniteNumberToken(std::string_view token) noexcept {
    token = TrimAscii(token);
    if (token.empty()) {
        return false;
    }
    size_t idx = 0;
    if (token[idx] == '+' || token[idx] == '-') {
        ++idx;
    }
    if (idx >= token.size()) {
        return false;
    }

    bool hasIntDigits = false;
    while (idx < token.size() && token[idx] >= '0' && token[idx] <= '9') {
        hasIntDigits = true;
        ++idx;
    }
    if (!hasIntDigits) {
        return false;
    }

    if (idx < token.size()) {
        if (token[idx] != '.') {
            return false;
        }
        ++idx;
        bool hasFracDigits = false;
        while (idx < token.size() && token[idx] >= '0' && token[idx] <= '9') {
            hasFracDigits = true;
            ++idx;
        }
        if (!hasFracDigits || idx != token.size()) {
            return false;
        }
    }

    const std::string_view parseToken = token.front() == '+' ? token.substr(1) : token;
    double value = 0.0;
    const auto [ptr, ec] = std::from_chars(parseToken.data(), parseToken.data() + parseToken.size(), value);
    return ec == std::errc{} && ptr == parseToken.data() + parseToken.size() && std::isfinite(value);
}

} // namespace detail

struct GeocodeResult {
    std::string displayName;
    std::string city;
    std::string country;
    bool isChina = false;
};

class OfflineGeocoder {
public:
    static OfflineGeocoder& Instance();
    static bool IsCoordinateString(std::string_view text) {
        const auto trimmed = detail::TrimAscii(text);
        const auto comma = trimmed.find(',');
        if (comma == std::string_view::npos || trimmed.find(',', comma + 1) != std::string_view::npos) {
            return false;
        }
        return detail::IsFiniteNumberToken(trimmed.substr(0, comma)) &&
            detail::IsFiniteNumberToken(trimmed.substr(comma + 1));
    }
    static std::filesystem::path DiscoverDatabasePath();

    bool Initialize(const std::filesystem::path& dbPath);
    void Close();
    bool IsAvailable() const;

    std::optional<GeocodeResult> ReverseGeocode(double lat, double lon) const;
    std::string FindGlobalAliases(std::string_view query) const;

    OfflineGeocoder(const OfflineGeocoder&) = delete;
    OfflineGeocoder& operator=(const OfflineGeocoder&) = delete;

private:
    OfflineGeocoder() = default;
    ~OfflineGeocoder();

    bool InitializeLocked(const std::filesystem::path& dbPath, bool isAutoInit);
    void CloseLocked();
    bool EnsureInitializedLocked() const;

    mutable std::mutex m_mutex;
    mutable sqlite3* m_db = nullptr;
    mutable sqlite3_stmt* m_stmtAdminExact = nullptr;
    mutable sqlite3_stmt* m_stmtAdminCoastal = nullptr;
    mutable sqlite3_stmt* m_stmtGlobalWindow = nullptr;
    mutable sqlite3_stmt* m_stmtGlobalAlias = nullptr;
    mutable bool m_attemptedAutoInit = false;
    mutable bool m_loggedMissingDb = false;
};

} // namespace mimage::core
