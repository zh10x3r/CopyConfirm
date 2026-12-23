#pragma once

#include <windows.h>
#include <cwchar>
#include <optional>
#include <string>
#include "localization.hpp"

namespace copyconfirm {
struct ColorScheme {
    const wchar_t* key;
    const wchar_t* chinese;
    const wchar_t* english;
    // Straight ARGB. Only the panel and border have partial opacity.
    DWORD background, border, icon, checkmark, caption;

    const wchar_t* Name(Language language) const {
        return language == Language::English ? english : chinese;
    }
};

// Keep the original white panel first as the default for new and existing installations.
inline constexpr ColorScheme ColorSchemes[]{
    {L"classic", L"经典白", L"Classic White",
        0xFAFDFDFD, 0x50D2D2D2, 0xFF393939, 0xFFFFFFFF, 0xFF393939},
    {L"graphite", L"石墨黑 × 薄荷绿", L"Graphite × Mint",
        0xCC262626, 0x55FFFFFF, 0xFF42BE65, 0xFF262626, 0xFFFFFFFF},
    {L"forest", L"森林绿 × 嫩叶绿", L"Forest × Leaf",
        0xCC216E1F, 0x55FFFFFF, 0xFF70E17B, 0xFF216E1F, 0xFFFFFFFF},
    {L"cobalt", L"钴蓝 × 雪白", L"Cobalt × Snow",
        0xCC1257CC, 0x55FFFFFF, 0xFFFFFFFF, 0xFF1257CC, 0xFFFFFFFF},
    {L"glacier", L"冰川青 × 深海蓝", L"Glacier × Deep Sea",
        0xCC99DEEA, 0x402E6276, 0xFF2E6276, 0xFFFFFFFF, 0xFF123C4D},
};
inline constexpr UINT SchemeCount = _countof(ColorSchemes);

inline std::optional<UINT> FindColorScheme(const wchar_t* key) {
    for (UINT i = 0; i < SchemeCount; ++i) {
        if (_wcsicmp(key, ColorSchemes[i].key) == 0) return i;
    }
    return {};
}

inline UINT LoadColorScheme(const std::wstring& path) {
    wchar_t key[32]{};
    if (!path.empty())
        GetPrivateProfileStringW(L"General", L"ColorScheme", L"", key, _countof(key), path.c_str());
    return FindColorScheme(key).value_or(0);
}

inline bool SaveColorScheme(const std::wstring& path, UINT index) {
    // Popup Settings replaces [Popup] as a whole, so keep this independent preference in [General].
    return !path.empty() && index < SchemeCount &&
        WritePrivateProfileStringW(L"General", L"ColorScheme", ColorSchemes[index].key, path.c_str());
}
}
