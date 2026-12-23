// [主要功能]: 应用程序全局配置与设置状态
#pragma once
#include "Core/Localization.h"
#include "Core/AiPreferences.h"

namespace mimage::core {

enum class ThumbnailAspectMode {
    Square,
    Fit
};

enum class AppThemeMode {
    System,
    Light,
    Dark
};

// [主要类]: 应用程序设置管理类，提供全局配置如缩略图模式和主题模式的读取与保存
class AppSettings {
public:
    static i18n::Language GetLanguage() {
        return i18n::ParseLanguage(GetString(L"Language", L"system"));
    }

    static void ApplyLanguage(i18n::Language language) {
        const bool chineseSystem = PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_CHINESE;
        i18n::english.store(i18n::UseEnglish(language, chineseSystem), std::memory_order_relaxed);
    }

    static void SetLanguage(i18n::Language language) {
        SetString(L"Language", language == i18n::Language::Chinese ? L"zh-CN" :
            language == i18n::Language::English ? L"en-US" : L"system");
        ApplyLanguage(language);
        if (s_languageApplyFunc) s_languageApplyFunc();
    }

    static void SetLanguageApplyFunc(void (*apply)()) {
        s_languageApplyFunc = apply;
    }

    // [核心方法]: 获取缩略图显示模式（方形或适应）
    static ThumbnailAspectMode GetThumbnailAspectMode() {
        return GetString(L"ThumbnailAspectMode", L"fit") == L"fit"
            ? ThumbnailAspectMode::Fit
            : ThumbnailAspectMode::Square;
    }

    // [核心方法]: 设置缩略图显示模式，并保存到本地设置
    static void SetThumbnailAspectMode(ThumbnailAspectMode mode) {
        SetString(L"ThumbnailAspectMode", mode == ThumbnailAspectMode::Fit ? L"fit" : L"square");
    }

    static std::wstring GetAiServicePort() {
        return GetString(L"AiServicePort", L"38780");
    }

    static void SetAiServicePort(const std::wstring& port) {
        SetString(L"AiServicePort", port.c_str());
    }

    static bool GetAiAutoStart() { return GetString(L"AiAutoStart", L"false") == L"true"; }
    static void SetAiAutoStart(bool enabled) { SetString(L"AiAutoStart", enabled ? L"true" : L"false"); }

    static std::wstring GetAiDevice() { return AiPreferences::GetAiDevice(); }
    static std::string GetAiDeviceUtf8() { return AiPreferences::GetAiDeviceUtf8(); }
    static void SetAiDevice(std::wstring_view device) { AiPreferences::SetAiDevice(device); }

    static std::wstring GetSearchMode() { return AiPreferences::GetSearchMode(); }
    static std::string GetSearchModeUtf8() { return AiPreferences::GetSearchModeUtf8(); }
    static void SetSearchMode(std::wstring_view mode) { AiPreferences::SetSearchMode(mode); }

    static bool GetOfflineGeocodingEnabled() { return AiPreferences::GetOfflineGeocodingEnabled(); }
    static void SetOfflineGeocodingEnabled(bool enabled) { AiPreferences::SetOfflineGeocodingEnabled(enabled); }

    // [核心方法]: 获取应用主题模式（跟随系统、亮色、暗色）
    static AppThemeMode GetThemeMode() {
        auto value = GetString(L"ThemeMode", L"system");
        if (value == L"light") return AppThemeMode::Light;
        if (value == L"dark") return AppThemeMode::Dark;
        return AppThemeMode::System;
    }

    // [核心方法]: 设置应用主题模式，并保存到本地设置
    static void SetThemeMode(AppThemeMode mode) {
        switch (mode) {
        case AppThemeMode::Light:
            SetString(L"ThemeMode", L"light");
            break;
        case AppThemeMode::Dark:
            SetString(L"ThemeMode", L"dark");
            break;
        default:
            SetString(L"ThemeMode", L"system");
            break;
        }
    }

    // [核心方法]: 将内部定义的主题模式转换为 UI 框架 (WinUI) 适用的 ElementTheme 枚举
    static winrt::Microsoft::UI::Xaml::ElementTheme ToElementTheme(AppThemeMode mode) {
        using winrt::Microsoft::UI::Xaml::ElementTheme;
        switch (mode) {
        case AppThemeMode::Light:
            return ElementTheme::Light;
        case AppThemeMode::Dark:
            return ElementTheme::Dark;
        default:
            return ElementTheme::Default;
        }
    }

    using ThemeApplyFunc = void (*)();

    // [核心方法]: 设置应用主题时的回调函数
    static void SetThemeApplyFunc(ThemeApplyFunc func) {
        s_themeApplyFunc = func;
    }

    // [核心方法]: 执行保存的主题回调函数，以立刻将主题应用到窗口
    static void ApplyThemeToWindow() {
        if (s_themeApplyFunc) {
            s_themeApplyFunc();
        }
    }

private:
    static inline void (*s_languageApplyFunc)() = nullptr;
    static inline ThemeApplyFunc s_themeApplyFunc = nullptr;

    static std::wstring GetString(const wchar_t* key, const wchar_t* fallback) {
        return SettingsStore::Get(key, fallback);
    }

    static void SetString(const wchar_t* key, const wchar_t* value) {
        SettingsStore::Set(key, value);
    }
};

} // namespace mimage::core
