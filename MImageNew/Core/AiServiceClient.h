#pragma once

#include <Windows.h>
#include <winhttp.h>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#pragma comment(lib, "winhttp.lib")

namespace mimage::core {

struct AiHttpResponse {
    unsigned long status = 0;
    std::string body;
};

// Synchronous transport. Call it on a background worker, never the UI thread.
// The destination is deliberately restricted to IPv4 loopback and direct access.
class AiServiceClient {
public:
    AiServiceClient(uint16_t port, std::string token, int timeoutMs = 10000, std::string catalogFingerprint = {})
        : m_port(port), m_token(std::move(token)), m_timeoutMs(timeoutMs),
          m_catalogFingerprint(std::move(catalogFingerprint)) {
        if (!port || m_token.size() < 32 || timeoutMs <= 0 ||
            m_token.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_") != std::string::npos ||
            (!m_catalogFingerprint.empty() && (m_catalogFingerprint.size() != 64 ||
             m_catalogFingerprint.find_first_not_of("0123456789abcdef") != std::string::npos)))
            throw std::invalid_argument("invalid local AI service connection parameters");
    }

    AiHttpResponse Get(std::wstring_view path) const { return Request(L"GET", path, {}); }
    AiHttpResponse Post(std::wstring_view path, std::string_view json) const { return Request(L"POST", path, json); }

private:
    class HttpHandle {
    public:
        explicit HttpHandle(HINTERNET handle) : m_handle(handle) {
            if (!m_handle) throw std::runtime_error("WinHTTP initialization failed: " + std::to_string(GetLastError()));
        }
        ~HttpHandle() { if (m_handle) WinHttpCloseHandle(m_handle); }
        HttpHandle(const HttpHandle&) = delete;
        HttpHandle& operator=(const HttpHandle&) = delete;
        operator HINTERNET() const { return m_handle; }
    private:
        HINTERNET m_handle;
    };

    static void Check(BOOL result, const char* operation) {
        if (!result) throw std::runtime_error(std::string(operation) + " failed: " + std::to_string(GetLastError()));
    }

    AiHttpResponse Request(const wchar_t* method, std::wstring_view path, std::string_view json) const {
        if (path.empty() || path.front() != L'/' || path.find_first_of(L"\r\n") != std::wstring_view::npos ||
            json.size() > (std::numeric_limits<DWORD>::max)())
            throw std::invalid_argument("invalid AI request");
        HttpHandle session(WinHttpOpen(L"MImageNew-AI/1", WINHTTP_ACCESS_TYPE_NO_PROXY,
                                       WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
        Check(WinHttpSetTimeouts(session, m_timeoutMs, m_timeoutMs, m_timeoutMs, m_timeoutMs), "WinHttpSetTimeouts");
        HttpHandle connection(WinHttpConnect(session, L"127.0.0.1", m_port, 0));
        std::wstring target(path);
        HttpHandle request(WinHttpOpenRequest(connection, method, target.c_str(), nullptr,
                                              WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0));
        DWORD disabled = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION;
        Check(WinHttpSetOption(request, WINHTTP_OPTION_DISABLE_FEATURE, &disabled, sizeof(disabled)), "WinHttpSetOption");
        std::wstring headers = L"Authorization: Bearer ";
        headers.append(m_token.begin(), m_token.end());
        if (!m_catalogFingerprint.empty()) {
            headers += L"\r\nX-MImage-Catalog-Fingerprint: ";
            headers.append(m_catalogFingerprint.begin(), m_catalogFingerprint.end());
        }
        headers += L"\r\nContent-Type: application/json; charset=utf-8\r\n";
        Check(WinHttpSendRequest(request, headers.c_str(), static_cast<DWORD>(headers.size()),
            json.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<char*>(json.data()),
            static_cast<DWORD>(json.size()), static_cast<DWORD>(json.size()), 0), "WinHttpSendRequest");
        Check(WinHttpReceiveResponse(request, nullptr), "WinHttpReceiveResponse");
        AiHttpResponse result;
        DWORD statusSize = sizeof(result.status);
        Check(WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            WINHTTP_HEADER_NAME_BY_INDEX, &result.status, &statusSize, WINHTTP_NO_HEADER_INDEX), "WinHttpQueryHeaders");
        constexpr size_t maxResponse = 8 * 1024 * 1024;
        for (;;) {
            DWORD available = 0;
            Check(WinHttpQueryDataAvailable(request, &available), "WinHttpQueryDataAvailable");
            if (!available) break;
            if (available > maxResponse - result.body.size()) throw std::runtime_error("AI response too large");
            const size_t oldSize = result.body.size();
            result.body.resize(oldSize + available);
            DWORD read = 0;
            Check(WinHttpReadData(request, result.body.data() + oldSize, available, &read), "WinHttpReadData");
            result.body.resize(oldSize + read);
            if (!read) break;
        }
        return result;
    }

    uint16_t m_port;
    std::string m_token;
    int m_timeoutMs;
    std::string m_catalogFingerprint;
};

} // namespace mimage::core
