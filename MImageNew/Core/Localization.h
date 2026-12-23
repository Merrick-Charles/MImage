#pragma once
#include <atomic>
#include <string_view>

namespace mimage::i18n {

enum class Language { System, Chinese, English };

constexpr Language ParseLanguage(std::wstring_view value) noexcept {
    if (value == L"zh-CN") return Language::Chinese;
    if (value == L"en-US") return Language::English;
    return Language::System;
}

constexpr bool UseEnglish(Language preference, bool chineseSystem) noexcept {
    return preference == Language::English ||
        (preference == Language::System && !chineseSystem);
}

// Background imports and tile downloads also format user-facing messages.
inline std::atomic_bool english{false};

inline bool IsEnglish() noexcept {
    return english.load(std::memory_order_relaxed);
}

template<typename Char>
inline const Char* Tr(const Char* zh, const Char* en) noexcept {
    return IsEnglish() ? en : zh;
}

} // namespace mimage::i18n
