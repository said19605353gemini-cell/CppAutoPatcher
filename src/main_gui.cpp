#include "config.hpp"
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
    auto cfg = patcher::LoadConfig(baseDir);

    int exitCode = 0;
    {
        patcher::PatcherGuiWindow window(std::move(cfg), baseDir);
        if (!window.CreateAndShow(nCmdShow)) {
            MessageBoxW(nullptr, L"Ana pencere olusturulamadi.", L"Hata", MB_OK | MB_ICONERROR);
            exitCode = 1;
        } else {
            exitCode = window.RunMessageLoop();
        }
    }

    Gdiplus::GdiplusShutdown(gdiToken);
    CoUninitialize();
    return exitCode;
}
