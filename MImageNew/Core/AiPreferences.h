#pragma once
#include <atomic>
#include <string>
#include <string_view>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Storage.h>
#include "Core/SettingsStore.h"

namespace mimage::core {

class AiPreferences {
public:
    static std::wstring GetAiDevice() {
        auto v = GetString(L"AiDevice", L"auto");
        return (v == L"cpu" || v == L"cuda") ? v : L"auto";
    }

    static std::string GetAiDeviceUtf8() {
        return winrt::to_string(GetAiDevice());
    }

    static void SetAiDevice(std::wstring_view device) {
        if (device == L"cpu" || device == L"cuda") SetString(L"AiDevice", device);
        else SetString(L"AiDevice", L"auto");
    }

    static std::wstring GetSearchMode() {
        auto v = GetString(L"SearchMode", L"smart");
        return (v == L"clip" || v == L"exact") ? v : L"smart";
    }

    static std::string GetSearchModeUtf8() {
        return winrt::to_string(GetSearchMode());
    }

    static void SetSearchMode(std::wstring_view mode) {
        if (mode == L"clip" || mode == L"exact") SetString(L"SearchMode", mode);
        else SetString(L"SearchMode", L"smart");
    }

    static bool GetOfflineGeocodingEnabled() {
        const int cached = s_offlineGeocodingEnabled.load(std::memory_order_acquire);
        if (cached >= 0) {
            return cached != 0;
        }
        const bool enabled = GetString(L"OfflineGeocodingEnabled", L"true") != L"false";
        int expected = -1;
        s_offlineGeocodingEnabled.compare_exchange_strong(
            expected,
            enabled ? 1 : 0,
            std::memory_order_acq_rel);
        return s_offlineGeocodingEnabled.load(std::memory_order_acquire) != 0;
    }

    static void SetOfflineGeocodingEnabled(bool enabled) {
        s_offlineGeocodingEnabled.store(enabled ? 1 : 0, std::memory_order_release);
        SetString(L"OfflineGeocodingEnabled", enabled ? L"true" : L"false");
    }

private:
    static inline std::atomic<int> s_offlineGeocodingEnabled{ -1 };
    static std::wstring GetString(const wchar_t* key, const wchar_t* fallback) {
        return SettingsStore::Get(key, fallback);
    }

    static void SetString(const wchar_t* key, std::wstring_view value) {
        SettingsStore::Set(key, value);
    }
};

} // namespace mimage::core
