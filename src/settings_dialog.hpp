#pragma once

#include "config.hpp"

#include <windows.h>

namespace patcher {

// Kullanicinin GitHub repo, tag, manifest dosyasi ve baslatilacak exe ayarlarini
// duzenleyebilecegi dialog penceresi. Kaydedilirse true dondurur.
bool ShowSettingsDialog(HWND parentHwnd, PatcherConfig& inOutConfig);

bool ShowSingleServerEditor(
    HWND parentHwnd,
    const wchar_t* title,
    AppLanguage lang,
    const std::wstring& fallbackManifestName,
    const std::wstring& fallbackIndexName,
    PatchServer& inOutServer);

} // namespace patcher
