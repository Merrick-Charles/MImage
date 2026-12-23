// [主要功能]: 与打包方式无关的本地设置持久化存储（%LOCALAPPDATA%\MImage\settings.ini）
#pragma once
#include <windows.h>
#include <shlobj.h>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Storage.h>

namespace mimage::core {

// ApplicationData::Current() throws APPMODEL_ERROR_NO_PACKAGE in unpackaged
// (GitHub Release) processes. SettingsStore persists UTF-8 key=value pairs
// atomically under %LOCALAPPDATA%\MImage\settings.ini and lazily migrates any
// legacy packaged LocalSettings entries when running inside an MSIX container.
class SettingsStore {
public:
    static std::wstring Get(std::wstring_view key, std::wstring_view fallback) {
        auto& self = Instance();
        std::lock_guard lock(self.m_mutex);
        self.EnsureLoadedLocked();
        if (auto it = self.m_values.find(std::wstring(key)); it != self.m_values.end()) {
            return it->second;
        }
        if (auto legacy = ReadPackagedSetting(key)) {
            self.m_values[std::wstring(key)] = *legacy;
            self.SaveLocked();
            return *legacy;
        }
        return std::wstring(fallback);
    }

    static void Set(std::wstring_view key, std::wstring_view value) {
        auto& self = Instance();
        std::lock_guard lock(self.m_mutex);
        self.EnsureLoadedLocked();
        auto sanitized = SanitizeValue(value);
        auto& slot = self.m_values[std::wstring(key)];
        if (slot == sanitized) {
            return;
        }
        slot = std::move(sanitized);
        self.SaveLocked();
    }

    // Allows unit tests to redirect persistence to an isolated temp path.
    static void OverridePathForTesting(const std::filesystem::path& path) {
        auto& self = Instance();
        std::lock_guard lock(self.m_mutex);
        self.m_pathOverride = path;
        self.m_loaded = false;
        self.m_values.clear();
    }

private:
    static SettingsStore& Instance() {
        static SettingsStore store;
        return store;
    }

    static std::filesystem::path DefaultFilePath() {
        PWSTR localAppData = nullptr;
        std::filesystem::path base;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &localAppData)) && localAppData) {
            base = localAppData;
        }
        CoTaskMemFree(localAppData);
        if (base.empty()) {
            return {};
        }
        return base / L"MImage" / L"settings.ini";
    }

    static std::optional<std::wstring> ReadPackagedSetting(std::wstring_view key) {
        try {
            auto values = winrt::Windows::Storage::ApplicationData::Current().LocalSettings().Values();
            if (auto boxed = values.TryLookup(winrt::hstring(key))) {
                if (auto text = boxed.try_as<winrt::hstring>()) {
                    return std::wstring(*text);
                }
            }
        } catch (...) {
            // Unpackaged process: no package identity; skip legacy migration.
        }
        return std::nullopt;
    }

    static std::wstring Trim(std::wstring value) {
        const auto first = value.find_first_not_of(L" \t\r\n");
        if (first == std::wstring::npos) {
            return {};
        }
        const auto last = value.find_last_not_of(L" \t\r\n");
        return value.substr(first, last - first + 1);
    }

    static std::wstring SanitizeValue(std::wstring_view value) {
        std::wstring clean;
        clean.reserve(value.size());
        for (wchar_t ch : value) {
            if (ch == L'\r' || ch == L'\n') {
                continue;
            }
            clean.push_back(ch);
        }
        return clean;
    }

    void EnsureLoadedLocked() {
        if (m_loaded) {
            return;
        }
        m_loaded = true;
        m_path = m_pathOverride.empty() ? DefaultFilePath() : m_pathOverride;
        if (m_path.empty()) {
            return;
        }
        try {
            std::ifstream input(m_path, std::ios::binary);
            if (!input) {
                return;
            }
            std::string line;
            while (std::getline(input, line)) {
                if (line.size() >= 3 &&
                    static_cast<unsigned char>(line[0]) == 0xEF &&
                    static_cast<unsigned char>(line[1]) == 0xBB &&
                    static_cast<unsigned char>(line[2]) == 0xBF) {
                    line.erase(0, 3);
                }
                if (line.empty() || line[0] == '#' || line[0] == ';') {
                    continue;
                }
                const auto eq = line.find('=');
                if (eq == std::string::npos) {
                    continue;
                }
                auto key = Trim(std::wstring(winrt::to_hstring(line.substr(0, eq))));
                auto value = Trim(std::wstring(winrt::to_hstring(line.substr(eq + 1))));
                if (!key.empty()) {
                    m_values[std::move(key)] = std::move(value);
                }
            }
        } catch (...) {
            m_values.clear();
        }
    }

    void SaveLocked() {
        if (m_path.empty()) {
            return;
        }
        try {
            std::error_code ec;
            std::filesystem::create_directories(m_path.parent_path(), ec);
            auto temp = m_path;
            temp += L"." + std::to_wstring(GetCurrentProcessId()) + L"_" +
                    std::to_wstring(GetCurrentThreadId()) + L".tmp";
            {
                std::ofstream output(temp, std::ios::binary | std::ios::trunc);
                if (!output) {
                    return;
                }
                output << "# MImage settings (UTF-8)\n";
                for (const auto& [key, value] : m_values) {
                    output << winrt::to_string(key) << '=' << winrt::to_string(value) << '\n';
                }
                if (!output) {
                    return;
                }
            }
            if (!MoveFileExW(temp.c_str(), m_path.c_str(),
                             MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
                std::filesystem::remove(temp, ec);
            }
        } catch (...) {
        }
    }

    std::mutex m_mutex;
    bool m_loaded = false;
    std::filesystem::path m_pathOverride;
    std::filesystem::path m_path;
    std::map<std::wstring, std::wstring> m_values;
};

} // namespace mimage::core
