#include "config.hpp"
#include "diag_logger.hpp"
#include "gui_window.hpp"
#include "patch_engine.hpp"

#include <windows.h>
#include <objbase.h>
#include <commctrl.h>
#include <unknwn.h>
#include <objidl.h>
#include <gdiplus.h>

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int nCmdShow) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);

    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_STANDARD_CLASSES | ICC_WIN95_CLASSES};
    InitCommonControlsEx(&icc);

    Gdiplus::GdiplusStartupInput gdiInput;
    ULONG_PTR gdiToken = 0;
    if (Gdiplus::GdiplusStartup(&gdiToken, &gdiInput, nullptr) != Gdiplus::Ok) {
        MessageBoxW(nullptr, L"GDI+ baslatilamadi.", L"Hata", MB_OK | MB_ICONERROR);
        CoUninitialize();
        return 1;
    }

    const auto exePath = patcher::GetExecutablePath();
    patcher::CleanupLeftoverSelfUpdateFiles(exePath);

    const auto baseDir = patcher::GetExecutableDirectory();
    patcher::InitDiagLogger(baseDir, true);
    patcher::DiagLog(patcher::DiagLevel::Info, L"INIT", L"Exe: " + exePath.wstring());
    patcher::DiagLog(patcher::DiagLevel::Info, L"INIT", L"BaseDir: " + baseDir.wstring());

    std::error_code iniEc;
    const bool iniExists = std::filesystem::exists(baseDir / L"patcher.ini", iniEc);
    auto cfg = patcher::LoadConfig(baseDir);
    patcher::DiagLog(
        patcher::DiagLevel::Info,
        L"CONFIG",
        std::wstring(L"iniExists=") + (iniExists ? L"true" : L"false") +
            L" servers=" + std::to_wstring(patcher::GetEffectiveServers(cfg).size()) +
            L" primaryIdx=" + std::to_wstring(cfg.primaryServerIndex) +
            L" useApi=" + (cfg.useGitHubApi ? L"true" : L"false") +
            L" autoCheck=" + (cfg.autoCheckOnStartup ? L"true" : L"false") +
            L" manifestUrl=" + patcher::GetEffectiveManifestUrl(cfg) +
            L" indexUrl=" + patcher::GetEffectiveIndexHtmlUrl(cfg) +
            L" launchExe=" + cfg.launchExe +
            L" configExe=" + cfg.configExe);

    patcher::CleanupLocalManifestAndIndex(baseDir, cfg, true);

    int exitCode = 0;
    {
        patcher::PatcherGuiWindow window(std::move(cfg), baseDir);
        if (!window.CreateAndShow(nCmdShow)) {
            patcher::DiagLog(patcher::DiagLevel::Error, L"UI", L"Ana pencere olusturulamadi.");
            MessageBoxW(nullptr, L"Ana pencere olusturulamadi.", L"Hata", MB_OK | MB_ICONERROR);
            exitCode = 1;
        } else {
            exitCode = window.RunMessageLoop();
        }
    }

    patcher::ShutdownDiagLogger();
    Gdiplus::GdiplusShutdown(gdiToken);
    CoUninitialize();
    return exitCode;
}
