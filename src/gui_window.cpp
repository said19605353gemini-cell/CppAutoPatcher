#include "gui_window.hpp"
#include "http_client.hpp"
#include "github_release.hpp"
#include "settings_dialog.hpp"

#include <dwmapi.h>
#include <shellapi.h>
#include <windowsx.h>
#include <unknwn.h>
#include <objidl.h>
#include <gdiplus.h>

#include <algorithm>
#include <cmath>
#include <memory>

namespace patcher {

namespace {

constexpr UINT WM_APP_PATCH_UPDATE   = WM_APP + 101;
constexpr UINT WM_APP_PATCH_FINISHED = WM_APP + 102;
constexpr UINT WM_APP_HTML_LOADED    = WM_APP + 103;
constexpr UINT_PTR TIMER_ANIM_ID     = 1;

constexpr int kLogicalWidth  = 740;
constexpr int kLogicalHeight = 492;
constexpr int kMaxLogLines   = 600;

std::wstring EscapeHtmlW(const std::wstring& s) {
    std::wstring out;
    out.reserve(s.size());
    for (wchar_t c : s) {
        if (c == L'&') out += L"&amp;";
        else if (c == L'<') out += L"&lt;";
        else if (c == L'>') out += L"&gt;";
        else if (c == L'"') out += L"&quot;";
        else out.push_back(c);
    }
    return out;
}

std::wstring BuildNoticeHtml(const std::wstring& title, const std::wstring& subtitle, bool isError) {
    const wchar_t* accent = isError ? L"#f87171" : L"#38bdf8";
    std::wstring html =
        L"<!DOCTYPE html><html><head><meta charset='UTF-8'><style>"
        L"body{margin:0;padding:24px;font-family:'Segoe UI',sans-serif;background:#0a0e14;color:#e8eef8;}"
        L".box{background:#141a24;border:1px solid #242e3f;border-left:4px solid ";
    html += accent;
    html +=
        L";border-radius:10px;padding:18px 20px;}"
        L".t{font-size:15px;font-weight:600;margin-bottom:6px;}"
        L".s{font-size:13px;color:#93a3ba;line-height:1.5;}"
        L"</style></head><body><div class='box'><div class='t'>";
    html += EscapeHtmlW(title);
    html += L"</div><div class='s'>";
    html += EscapeHtmlW(subtitle);
    html += L"</div></div></body></html>";
    return html;
}

std::wstring CurrentTimeStamp() {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t buf[16]{};
    swprintf_s(buf, L"%02u:%02u:%02u", st.wHour, st.wMinute, st.wSecond);
    return buf;
}

std::wstring FormatSizeHuman(std::uint64_t bytes) {
    const double d = static_cast<double>(bytes);
    wchar_t buf[64]{};
    if (bytes >= 1024ULL * 1024ULL * 1024ULL) {
        swprintf_s(buf, L"%.2f GB", d / (1024.0 * 1024.0 * 1024.0));
    } else if (bytes >= 1024ULL * 1024ULL) {
        swprintf_s(buf, L"%.1f MB", d / (1024.0 * 1024.0));
    } else if (bytes >= 1024ULL) {
        swprintf_s(buf, L"%.0f KB", d / 1024.0);
    } else {
        swprintf_s(buf, L"%llu B", bytes);
    }
    return buf;
}

std::wstring FormatSpeedHuman(double bytesPerSec) {
    wchar_t buf[64]{};
    if (bytesPerSec >= 1024.0 * 1024.0) {
        swprintf_s(buf, L"%.1f MB/s", bytesPerSec / (1024.0 * 1024.0));
    } else if (bytesPerSec >= 1024.0) {
        swprintf_s(buf, L"%.0f KB/s", bytesPerSec / 1024.0);
    } else if (bytesPerSec > 1.0) {
        swprintf_s(buf, L"%.0f B/s", bytesPerSec);
    }
    return buf;
}

void BuildRoundedRectPath(Gdiplus::GraphicsPath& path, const Gdiplus::RectF& rect, float radius) {
    const float r = std::min(radius, std::min(rect.Width, rect.Height) * 0.5f);
    if (r <= 0.5f) {
        path.AddRectangle(rect);
        return;
    }
    const float d = r * 2.0f;
    path.AddArc(rect.X, rect.Y, d, d, 180.0f, 90.0f);
    path.AddArc(rect.X + rect.Width - d, rect.Y, d, d, 270.0f, 90.0f);
    path.AddArc(rect.X + rect.Width - d, rect.Y + rect.Height - d, d, d, 0.0f, 90.0f);
    path.AddArc(rect.X, rect.Y + rect.Height - d, d, d, 90.0f, 90.0f);
    path.CloseFigure();
}

void FillRoundedRect(Gdiplus::Graphics& g, const Gdiplus::RectF& rect, float radius, const Gdiplus::Brush& brush) {
    Gdiplus::GraphicsPath path;
    BuildRoundedRectPath(path, rect, radius);
    g.FillPath(&brush, &path);
}

void DrawRoundedRect(Gdiplus::Graphics& g, const Gdiplus::RectF& rect, float radius, const Gdiplus::Pen& pen) {
    Gdiplus::GraphicsPath path;
    BuildRoundedRectPath(path, rect, radius);
    g.DrawPath(&pen, &path);
}

Gdiplus::RectF ToRectF(const RECT& r) {
    return Gdiplus::RectF(
        static_cast<float>(r.left),
        static_cast<float>(r.top),
        static_cast<float>(r.right - r.left),
        static_cast<float>(r.bottom - r.top));
}

bool PtIn(const RECT& r, POINT p) {
    return PtInRect(&r, p) != FALSE;
}

} // namespace

PatcherGuiWindow::PatcherGuiWindow(PatcherConfig cfg, std::filesystem::path baseDir)
    : cfg_(std::move(cfg)), baseDir_(std::move(baseDir)) {
    viewState_.statusHeadline = GetStrings(cfg_.language).ready;
    viewState_.releaseTag = cfg_.releaseTag;
}

PatcherGuiWindow::~PatcherGuiWindow() {
    StopWorkerSync();
    StopNewsThreadSync();
    newsView_.Shutdown();
}

int PatcherGuiWindow::Dip(int logicalPx) const {
    return MulDiv(logicalPx, static_cast<int>(dpi_), 96);
}

float PatcherGuiWindow::DipF(float logicalPx) const {
    return logicalPx * (static_cast<float>(dpi_) / 96.0f);
}

PatcherGuiWindow::LayoutRects PatcherGuiWindow::ComputeLayout() const {
    LayoutRects l{};
    RECT client{};
    if (hwnd_) {
        GetClientRect(hwnd_, &client);
    } else {
        client = {0, 0, Dip(kLogicalWidth), Dip(kLogicalHeight)};
    }

    const int W = client.right;
    const int H = client.bottom;
    const int pad = Dip(18);
    const int headerH = Dip(46);

    l.header = {0, 0, W, headerH};
    const int sysBtnW = Dip(36);
    const int sysBtnH = Dip(28);
    const int sysBtnTop = Dip(9);
    l.btnClose = {W - Dip(10) - sysBtnW, sysBtnTop, W - Dip(10), sysBtnTop + sysBtnH};
    l.btnMin = {l.btnClose.left - Dip(4) - sysBtnW, sysBtnTop, l.btnClose.left - Dip(4), sysBtnTop + sysBtnH};

    // 8 dil butonu baslik cubugunun sag tarafinda (TR EN DE ES PL RO PT RU)
    const int langW = Dip(28);
    const int langH = Dip(22);
    const int langGap = Dip(3);
    const int langTop = Dip(12);
    const int langCount = static_cast<int>(kAllLanguages.size());
    int langRight = l.btnMin.left - Dip(10);
    l.btnLangs.resize(static_cast<size_t>(langCount));
    for (int i = langCount - 1; i >= 0; --i) {
        l.btnLangs[static_cast<size_t>(i)] = {langRight - langW, langTop, langRight, langTop + langH};
        langRight -= (langW + langGap);
    }

    const int footerH = Dip(42);
    const int footerBottom = H - Dip(16);
    const int footerTop = footerBottom - footerH;

    const int progH = Dip(62);
    const int progBottom = footerTop - Dip(12);
    const int progTop = progBottom - progH;
    l.progressCard = {pad, progTop, W - pad, progBottom};

    // Ana duyuru / log alani (pencerenin ana odagi)
    const int contentTop = headerH + Dip(12);
    const int contentBottom = progTop - Dip(12);
    l.contentCard = {pad, contentTop, W - pad, contentBottom};
    l.btnToggleLog = {l.contentCard.right - Dip(10) - Dip(108), l.contentCard.top + Dip(4), l.contentCard.right - Dip(10), l.contentCard.top + Dip(26)};
    l.newsArea = {l.contentCard.left + Dip(2), l.contentCard.top + Dip(30), l.contentCard.right - Dip(2), l.contentCard.bottom - Dip(2)};
    l.logTextArea = {l.contentCard.left + Dip(12), l.contentCard.top + Dip(34), l.contentCard.right - Dip(16), l.contentCard.bottom - Dip(10)};

    // Sade alt buton satiri: [Yenile] [Ayarlar] [Sunucular...]   ...   [Oyun Ayarlari] [OYUNU BASLAT]
    const int secTop = footerTop + Dip(3);
    const int secBottom = footerBottom - Dip(1);
    l.btnScan = {pad, secTop, pad + Dip(38), secBottom};
    l.btnSettings = {l.btnScan.right + Dip(6), secTop, l.btnScan.right + Dip(6) + Dip(38), secBottom};

    l.btnLaunch = {W - pad - Dip(184), footerTop, W - pad, footerBottom};
    l.btnGameConfig = {l.btnLaunch.left - Dip(10) - Dip(124), secTop, l.btnLaunch.left - Dip(10), secBottom};

    // Sunucu secim butonlari (birden fazla sunucu varsa veya mevcut sunucu secimi icin kompakt piller)
    const auto effServers = GetEffectiveServers(cfg_);
    const int srvLeft = l.btnSettings.right + Dip(10);
    const int srvRight = l.btnGameConfig.left - Dip(10);
    const int availSrvW = std::max(0, srvRight - srvLeft);
    if (!effServers.empty() && availSrvW >= Dip(54)) {
        const int count = static_cast<int>(effServers.size());
        const int gap = Dip(6);
        const int maxPerW = Dip(106);
        const int perW = std::min(maxPerW, std::max(Dip(44), (availSrvW - gap * (count - 1)) / count));
        int curX = srvLeft;
        for (int i = 0; i < count; ++i) {
            if (curX + Dip(40) > srvRight) break;
            const int rx = std::min(srvRight, curX + perW);
            l.btnServers.push_back({curX, secTop + Dip(2), rx, secBottom - Dip(2)});
            curX = rx + gap;
        }
    }

    return l;
}

PatcherGuiWindow::HitTarget PatcherGuiWindow::HitTestButton(POINT pt) const {
    const auto l = ComputeLayout();
    if (PtIn(l.btnClose, pt)) return {ButtonId::Close, -1};
    if (PtIn(l.btnMin, pt)) return {ButtonId::Minimize, -1};
    for (size_t i = 0; i < l.btnLangs.size(); ++i) {
        if (PtIn(l.btnLangs[i], pt)) return {ButtonId::LangBtn, static_cast<int>(i)};
    }
    if (PtIn(l.btnToggleLog, pt)) return {ButtonId::ToggleLog, -1};
    for (size_t i = 0; i < l.btnServers.size(); ++i) {
        if (PtIn(l.btnServers[i], pt)) return {ButtonId::ServerBtn, static_cast<int>(i)};
    }
    if (PtIn(l.btnScan, pt)) return {ButtonId::ScanOrCancel, -1};
    if (PtIn(l.btnSettings, pt)) return {ButtonId::Settings, -1};
    if (PtIn(l.btnGameConfig, pt)) return {ButtonId::GameConfig, -1};
    if (PtIn(l.btnLaunch, pt)) return {ButtonId::Launch, -1};
    return {};
}

bool PatcherGuiWindow::CreateAndShow(int nCmdShow) {
    const HINSTANCE hInst = GetModuleHandleW(nullptr);
    const wchar_t* kClassName = L"CppAutoPatcherMainWnd";

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = StaticWndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kClassName;
    RegisterClassExW(&wc);

    HDC screenDc = GetDC(nullptr);
    const UINT sysDpi = screenDc ? static_cast<UINT>(GetDeviceCaps(screenDc, LOGPIXELSX)) : 96;
    if (screenDc) ReleaseDC(nullptr, screenDc);
    dpi_ = sysDpi;

    const int width = Dip(kLogicalWidth);
    const int height = Dip(kLogicalHeight);

    RECT workArea{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &workArea, 0);
    const int x = workArea.left + ((workArea.right - workArea.left) - width) / 2;
    const int y = workArea.top + ((workArea.bottom - workArea.top) - height) / 2;

    hwnd_ = CreateWindowExW(
        WS_EX_APPWINDOW,
        kClassName,
        cfg_.windowTitle.c_str(),
        WS_POPUP | WS_MINIMIZEBOX | WS_SYSMENU,
        x, y, width, height,
        nullptr,
        nullptr,
        hInst,
        this);

    if (!hwnd_) {
        return false;
    }

    dpi_ = GetDpiForWindow(hwnd_);
    const int adjW = Dip(kLogicalWidth);
    const int adjH = Dip(kLogicalHeight);
    if (adjW != width || adjH != height) {
        SetWindowPos(hwnd_, nullptr, 0, 0, adjW, adjH, SWP_NOMOVE | SWP_NOZORDER);
    }

    const DWORD cornerPref = 2 /* DWMWCP_ROUND */;
    DwmSetWindowAttribute(hwnd_, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &cornerPref, sizeof(cornerPref));
    const BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd_, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));

    ShowWindow(hwnd_, nCmdShow);
    UpdateWindow(hwnd_);

    const auto initLayout = ComputeLayout();
    newsView_.Initialize(hwnd_, initLayout.newsArea);
    UpdateNewsViewPlacement();
    StartFetchNewsHtml();

    if (cfg_.autoCheckOnStartup) {
        OnStartPatch();
    }

    return true;
}

int PatcherGuiWindow::RunMessageLoop() {
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return static_cast<int>(msg.wParam);
}

LRESULT CALLBACK PatcherGuiWindow::StaticWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    PatcherGuiWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = reinterpret_cast<PatcherGuiWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        if (self) self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<PatcherGuiWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    if (self) {
        return self->HandleMessage(msg, wParam, lParam);
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT PatcherGuiWindow::HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_ERASEBKGND:
            return 1;

        case WM_PAINT:
            OnPaint();
            return 0;

        case WM_NCHITTEST: {
            POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            ScreenToClient(hwnd_, &pt);
            const auto l = ComputeLayout();
            bool onLangBtn = false;
            for (const auto& r : l.btnLangs) {
                if (PtIn(r, pt)) { onLangBtn = true; break; }
            }
            if (PtIn(l.header, pt) && !PtIn(l.btnMin, pt) && !PtIn(l.btnClose, pt) && !onLangBtn) {
                return HTCAPTION;
            }
            return HTCLIENT;
        }

        case WM_MOUSEMOVE: {
            if (!mouseTracking_) {
                TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd_, 0};
                TrackMouseEvent(&tme);
                mouseTracking_ = true;
            }
            POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            OnMouseMove(pt);
            return 0;
        }

        case WM_MOUSELEAVE:
            mouseTracking_ = false;
            if (hoveredBtn_.id != ButtonId::None) {
                hoveredBtn_ = {};
                InvalidateRect(hwnd_, nullptr, FALSE);
            }
            return 0;

        case WM_LBUTTONDOWN: {
            POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            OnLButtonDown(pt);
            return 0;
        }

        case WM_LBUTTONUP: {
            POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            OnLButtonUp(pt);
            return 0;
        }

        case WM_MOUSEWHEEL: {
            const int delta = GET_WHEEL_DELTA_WPARAM(wParam);
            OnMouseWheel(delta);
            return 0;
        }

        case WM_TIMER:
            if (wParam == TIMER_ANIM_ID) {
                animTick_ = (animTick_ + 1) % 360;
                InvalidateRect(hwnd_, nullptr, FALSE);
            }
            return 0;

        case WM_DPICHANGED: {
            dpi_ = HIWORD(wParam);
            const auto* suggested = reinterpret_cast<const RECT*>(lParam);
            SetWindowPos(hwnd_, nullptr,
                         suggested->left, suggested->top,
                         suggested->right - suggested->left,
                         suggested->bottom - suggested->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            UpdateNewsViewPlacement();
            InvalidateRect(hwnd_, nullptr, FALSE);
            return 0;
        }

        case WM_APP_PATCH_UPDATE:
            DrainWorkerUpdates();
            InvalidateRect(hwnd_, nullptr, FALSE);
            return 0;

        case WM_APP_PATCH_FINISHED:
            DrainWorkerUpdates();
            isRunning_ = false;
            patchSuccess_ = (wParam != 0);
            KillTimer(hwnd_, TIMER_ANIM_ID);
            InvalidateRect(hwnd_, nullptr, FALSE);
            return 0;

        case WM_APP_HTML_LOADED: {
            std::wstring html;
            {
                std::lock_guard<std::mutex> lk(newsMutex_);
                if (hasPendingNewsHtml_) {
                    html = std::move(pendingNewsHtml_);
                    hasPendingNewsHtml_ = false;
                }
            }
            if (!html.empty()) {
                newsView_.SetHtmlContent(html);
            }
            return 0;
        }

        case WM_CLOSE:
            StopWorkerSync();
            StopNewsThreadSync();
            newsView_.Shutdown();
            DestroyWindow(hwnd_);
            return 0;

        case WM_DESTROY:
            KillTimer(hwnd_, TIMER_ANIM_ID);
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd_, msg, wParam, lParam);
}

void PatcherGuiWindow::OnMouseMove(POINT pt) {
    const HitTarget hit = HitTestButton(pt);
    if (hit != hoveredBtn_) {
        hoveredBtn_ = hit;
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void PatcherGuiWindow::OnLButtonDown(POINT pt) {
    pressedBtn_ = HitTestButton(pt);
    if (pressedBtn_.id != ButtonId::None) {
        SetCapture(hwnd_);
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void PatcherGuiWindow::OnLButtonUp(POINT pt) {
    const HitTarget wasPressed = pressedBtn_;
    pressedBtn_ = {};
    if (GetCapture() == hwnd_) {
        ReleaseCapture();
    }
    const HitTarget hit = HitTestButton(pt);
    InvalidateRect(hwnd_, nullptr, FALSE);

    if (wasPressed.id == ButtonId::None || wasPressed != hit) {
        return;
    }

    switch (hit.id) {
        case ButtonId::Close:
            SendMessageW(hwnd_, WM_CLOSE, 0, 0);
            break;
        case ButtonId::Minimize:
            ShowWindow(hwnd_, SW_MINIMIZE);
            break;
        case ButtonId::LangBtn:
            if (hit.index >= 0 && static_cast<size_t>(hit.index) < kAllLanguages.size()) {
                OnSelectLanguage(kAllLanguages[static_cast<size_t>(hit.index)]);
            }
            break;
        case ButtonId::ToggleLog:
            showLogView_ = !showLogView_;
            UpdateNewsViewPlacement();
            InvalidateRect(hwnd_, nullptr, FALSE);
            break;
        case ButtonId::ServerBtn:
            if (hit.index >= 0) {
                OnSelectServer(static_cast<std::size_t>(hit.index));
            }
            break;
        case ButtonId::ScanOrCancel:
            if (isRunning_) {
                OnCancelPatch();
            } else {
                StartFetchNewsHtml();
                OnStartPatch();
            }
            break;
        case ButtonId::Settings:
            OnOpenSettings();
            break;
        case ButtonId::GameConfig:
            OnLaunchConfigExe();
            break;
        case ButtonId::Launch:
            OnLaunchTarget();
            break;
        case ButtonId::None:
            break;
    }
}

void PatcherGuiWindow::OnMouseWheel(int delta) {
    if (!showLogView_ && newsView_.IsRuntimeAvailable()) {
        return;
    }
    const auto l = ComputeLayout();
    const int lineH = Dip(18);
    const int areaH = std::max(1, static_cast<int>(l.logTextArea.bottom - l.logTextArea.top));
    const int visibleLines = std::max(1, areaH / lineH);
    const int maxTop = std::max(0, static_cast<int>(logs_.size()) - visibleLines);

    const int step = (delta > 0) ? -3 : 3;
    scrollTopLine_ = std::clamp(scrollTopLine_ + step, 0, maxTop);
    autoScroll_ = (scrollTopLine_ >= maxTop);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void PatcherGuiWindow::OnStartPatch() {
    if (isRunning_) {
        return;
    }
    StopWorkerSync();

    logs_.clear();
    scrollTopLine_ = 0;
    autoScroll_ = true;
    patchSuccess_ = false;
    isRunning_ = true;
    cancelFlag_.store(false);

    viewState_ = PatchProgressState{};
    viewState_.phase = PatchPhase::FetchingManifest;
    viewState_.statusHeadline = GetStrings(cfg_.language).starting;
    viewState_.releaseTag = cfg_.releaseTag;

    SetTimer(hwnd_, TIMER_ANIM_ID, 60, nullptr);
    InvalidateRect(hwnd_, nullptr, FALSE);

    const PatcherConfig cfgCopy = cfg_;
    const std::filesystem::path dirCopy = baseDir_;
    const HWND targetHwnd = hwnd_;

    worker_ = std::thread([this, cfgCopy, dirCopy, targetHwnd]() {
        PatchCallbacks cb;
        cb.onLog = [this, targetHwnd](LogSeverity sev, const std::wstring& msg) {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                pendingLogs_.push_back({sev, CurrentTimeStamp(), msg});
            }
            PostMessageW(targetHwnd, WM_APP_PATCH_UPDATE, 0, 0);
        };
        cb.onProgress = [this, targetHwnd](const PatchProgressState& st) {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                pendingState_ = st;
                hasPendingState_ = true;
            }
            PostMessageW(targetHwnd, WM_APP_PATCH_UPDATE, 0, 0);
        };

        const bool ok = RunPatchCycle(cfgCopy, dirCopy, cb, cancelFlag_);
        PostMessageW(targetHwnd, WM_APP_PATCH_FINISHED, ok ? 1 : 0, 0);
    });
}

void PatcherGuiWindow::OnCancelPatch() {
    if (!isRunning_) return;
    cancelFlag_.store(true);
    viewState_.statusHeadline = GetStrings(cfg_.language).cancelling;
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void PatcherGuiWindow::OnSelectLanguage(AppLanguage nextLang) {
    const AppLanguage oldLang = cfg_.language;
    if (oldLang == nextLang) {
        return;
    }
    if (cfg_.windowTitle == GetStrings(oldLang).defaultWindowTitle) {
        cfg_.windowTitle = GetStrings(nextLang).defaultWindowTitle;
        SetWindowTextW(hwnd_, cfg_.windowTitle.c_str());
    }
    cfg_.language = nextLang;
    const auto& tr = GetStrings(nextLang);
    if (!isRunning_) {
        if (viewState_.phase == PatchPhase::Idle) {
            viewState_.statusHeadline = tr.ready;
        } else if (viewState_.phase == PatchPhase::Completed) {
            viewState_.statusHeadline = (viewState_.updatedCount > 0) ? tr.peCompletedHeadline : tr.peAllUpToDateHeadline;
        } else if (viewState_.phase == PatchPhase::Cancelled) {
            viewState_.statusHeadline = tr.cancelled;
        } else if (viewState_.phase == PatchPhase::Failed) {
            viewState_.statusHeadline = tr.peFailedHeadline;
        }
    }
    SaveConfig(baseDir_, cfg_);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void PatcherGuiWindow::OnSelectServer(std::size_t index) {
    const auto& tr = GetStrings(cfg_.language);
    if (isRunning_) {
        MessageBoxW(hwnd_, tr.msgSettingsLocked, tr.msgTitleInfo, MB_OK | MB_ICONINFORMATION);
        return;
    }
    auto servers = GetEffectiveServers(cfg_);
    if (index >= servers.size()) {
        return;
    }
    cfg_.servers = std::move(servers);
    cfg_.primaryServerIndex = index;
    cfg_.manifestUrl = cfg_.servers[index].manifestUrl;
    cfg_.downloadBaseUrl = cfg_.servers[index].downloadBaseUrl;
    SaveConfig(baseDir_, cfg_);
    StartFetchNewsHtml();
    OnStartPatch();
}

void PatcherGuiWindow::OnLaunchConfigExe() {
    const auto& tr = GetStrings(cfg_.language);
    if (cfg_.configExe.empty()) {
        MessageBoxW(hwnd_, tr.msgNoConfigExe, tr.msgTitleWarn, MB_OK | MB_ICONWARNING);
        return;
    }

    std::filesystem::path targetPath(cfg_.configExe);
    if (targetPath.is_relative()) {
        targetPath = baseDir_ / targetPath;
    }

    std::error_code ec;
    if (!std::filesystem::exists(targetPath, ec)) {
        MessageBoxW(hwnd_,
                    (std::wstring(tr.msgFileNotFoundFmt1) + targetPath.wstring() + tr.msgFileNotFoundFmt2).c_str(),
                    tr.msgTitleNotFound, MB_OK | MB_ICONWARNING);
        return;
    }

    HINSTANCE res = ShellExecuteW(
        hwnd_,
        L"open",
        targetPath.c_str(),
        cfg_.configArgs.empty() ? nullptr : cfg_.configArgs.c_str(),
        baseDir_.c_str(),
        SW_SHOWNORMAL);

    if (reinterpret_cast<INT_PTR>(res) <= 32) {
        MessageBoxW(hwnd_, tr.msgLaunchFailed, tr.msgTitleErr, MB_OK | MB_ICONERROR);
    }
}

void PatcherGuiWindow::OnOpenSettings() {
    const auto& tr = GetStrings(cfg_.language);
    if (isRunning_) {
        MessageBoxW(hwnd_, tr.msgSettingsLocked, tr.msgTitleInfo, MB_OK | MB_ICONINFORMATION);
        return;
    }

    PatcherConfig edited = cfg_;
    newsView_.SetVisible(false);
    const bool saved = ShowSettingsDialog(hwnd_, edited);
    if (saved) {
        cfg_ = edited;
        SaveConfig(baseDir_, cfg_);
        SetWindowTextW(hwnd_, cfg_.windowTitle.c_str());
        StartFetchNewsHtml();
        OnStartPatch();
    }
    UpdateNewsViewPlacement();
}

void PatcherGuiWindow::OnLaunchTarget() {
    if (isRunning_ || !patchSuccess_) {
        return;
    }
    const auto& tr = GetStrings(cfg_.language);
    if (cfg_.launchExe.empty()) {
        MessageBoxW(hwnd_, tr.msgNoLaunchExe, tr.msgTitleWarn, MB_OK | MB_ICONWARNING);
        return;
    }

    std::filesystem::path targetPath(cfg_.launchExe);
    if (targetPath.is_relative()) {
        targetPath = baseDir_ / targetPath;
    }

    std::error_code ec;
    if (!std::filesystem::exists(targetPath, ec)) {
        MessageBoxW(hwnd_,
                    (std::wstring(tr.msgFileNotFoundFmt1) + targetPath.wstring() + tr.msgFileNotFoundFmt2).c_str(),
                    tr.msgTitleNotFound, MB_OK | MB_ICONWARNING);
        return;
    }

    HINSTANCE res = ShellExecuteW(
        hwnd_,
        L"open",
        targetPath.c_str(),
        cfg_.launchArgs.empty() ? nullptr : cfg_.launchArgs.c_str(),
        baseDir_.c_str(),
        SW_SHOWNORMAL);

    if (reinterpret_cast<INT_PTR>(res) <= 32) {
        MessageBoxW(hwnd_, tr.msgLaunchFailed, tr.msgTitleErr, MB_OK | MB_ICONERROR);
    } else {
        SendMessageW(hwnd_, WM_CLOSE, 0, 0);
    }
}

void PatcherGuiWindow::DrainWorkerUpdates() {
    std::deque<LogEntry> incomingLogs;
    PatchProgressState incomingState;
    bool gotState = false;

    {
        std::lock_guard<std::mutex> lock(mutex_);
        incomingLogs.swap(pendingLogs_);
        if (hasPendingState_) {
            incomingState = pendingState_;
            hasPendingState_ = false;
            gotState = true;
        }
    }

    if (gotState) {
        viewState_ = std::move(incomingState);
    }

    if (!incomingLogs.empty()) {
        for (auto& e : incomingLogs) {
            logs_.push_back(std::move(e));
        }
        if (logs_.size() > kMaxLogLines) {
            const size_t excess = logs_.size() - kMaxLogLines;
            logs_.erase(logs_.begin(), logs_.begin() + static_cast<std::ptrdiff_t>(excess));
            scrollTopLine_ = std::max(0, scrollTopLine_ - static_cast<int>(excess));
        }

        if (autoScroll_) {
            const auto l = ComputeLayout();
            const int lineH = Dip(18);
            const int areaH = std::max(1, static_cast<int>(l.logTextArea.bottom - l.logTextArea.top));
            const int visibleLines = std::max(1, areaH / lineH);
            scrollTopLine_ = std::max(0, static_cast<int>(logs_.size()) - visibleLines);
        }
    }
}

void PatcherGuiWindow::StopWorkerSync() {
    cancelFlag_.store(true);
    if (worker_.joinable()) {
        worker_.join();
    }
}

void PatcherGuiWindow::UpdateNewsViewPlacement() {
    const auto l = ComputeLayout();
    newsView_.SetBounds(l.newsArea);
    newsView_.SetVisible(!showLogView_ && newsView_.IsRuntimeAvailable());
}

void PatcherGuiWindow::StopNewsThreadSync() {
    newsCancelFlag_.store(true);
    if (newsThread_.joinable()) {
        newsThread_.join();
    }
}

void PatcherGuiWindow::StartFetchNewsHtml() {
    StopNewsThreadSync();
    newsCancelFlag_.store(false);

    const auto& tr = GetStrings(cfg_.language);
    newsView_.SetHtmlContent(BuildNoticeHtml(tr.newsLoadingTitle, tr.newsLoadingSub, false));

    const auto candidateUrls = GetIndexHtmlCandidateUrls(cfg_);
    const auto headers = BuildGitHubHeaders(cfg_, false);
    const std::wstring errTitle = tr.newsErrorTitle;
    const std::wstring errSub = tr.newsErrorSub;
    const std::filesystem::path dirCopy = baseDir_;
    const HWND targetHwnd = hwnd_;

    newsThread_ = std::thread([this, candidateUrls, headers, errTitle, errSub, dirCopy, targetHwnd]() {
        HttpClient http;
        std::string htmlRaw;
        std::wstring usedUrl;
        std::wstring primaryErr;
        std::wstring lastErr;
        std::wstring diskSaveErr;
        bool loaded = false;

        for (size_t i = 0; i < candidateUrls.size(); ++i) {
            const auto& url = candidateUrls[i];
            if (newsCancelFlag_.load(std::memory_order_relaxed)) return;
            HttpResponse resp;
            std::wstring err;
            if (http.DownloadToMemory(url, headers, resp, &newsCancelFlag_, &err, true)) {
                if (resp.statusCode >= 200 && resp.statusCode < 300 && !resp.body.empty()) {
                    htmlRaw = std::move(resp.body);
                    usedUrl = url;
                    loaded = true;
                    break;
                }
                const std::wstring httpErr = L"HTTP " + std::to_wstring(resp.statusCode) + L" (" + url + L")";
                if (i == 0) primaryErr = httpErr;
                if (i == 0 || resp.statusCode != 404 || primaryErr.empty()) {
                    lastErr = httpErr;
                }
            } else {
                const std::wstring connErr = err + L" (" + url + L")";
                if (i == 0) primaryErr = connErr;
                lastErr = connErr;
            }
        }
        if (!loaded && !primaryErr.empty() && lastErr.find(L"HTTP 404") != std::wstring::npos &&
            primaryErr.find(L"HTTP 404") == std::wstring::npos) {
            lastErr = primaryErr;
        }

        if (newsCancelFlag_.load(std::memory_order_relaxed)) return;

        if (loaded && !htmlRaw.empty()) {
            // Dizinde daha once index.html olsa bile her acilista yenisiyle guncelle
            WriteFileBytesAtomically(dirCopy / L"index.html", htmlRaw, L".newstmp", &diskSaveErr);
        }

        auto decodeHtml = [](const std::string& bytes) -> std::wstring {
            if (bytes.empty()) return {};
            std::string s = bytes;
            if (s.size() >= 3 &&
                static_cast<unsigned char>(s[0]) == 0xEF &&
                static_cast<unsigned char>(s[1]) == 0xBB &&
                static_cast<unsigned char>(s[2]) == 0xBF) {
                s.erase(0, 3);
            }
            int needed = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), static_cast<int>(s.size()), nullptr, 0);
            UINT cp = CP_UTF8;
            DWORD flags = MB_ERR_INVALID_CHARS;
            if (needed <= 0) {
                cp = CP_ACP;
                flags = 0;
                needed = MultiByteToWideChar(cp, flags, s.data(), static_cast<int>(s.size()), nullptr, 0);
            }
            if (needed <= 0) return {};
            std::wstring out(static_cast<size_t>(needed), L'\0');
            MultiByteToWideChar(cp, flags, s.data(), static_cast<int>(s.size()), out.data(), needed);
            return out;
        };

        auto injectBaseHref = [](std::wstring& html, const std::wstring& pageUrl) {
            const std::wstring baseHref = ExtractBaseUrlFromManifestUrl(pageUrl);
            if (baseHref.empty()) return;
            std::wstring lower = html;
            for (wchar_t& c : lower) {
                if (c >= L'A' && c <= L'Z') c = c - L'A' + L'a';
            }
            if (lower.find(L"<base") != std::wstring::npos) return;
            const size_t headPos = lower.find(L"<head");
            if (headPos != std::wstring::npos) {
                const size_t gt = html.find(L'>', headPos);
                if (gt != std::wstring::npos) {
                    html.insert(gt + 1, L"<base href=\"" + EscapeHtmlW(baseHref) + L"\">");
                }
            }
        };

        std::wstring finalHtml;
        if (loaded) {
            finalHtml = decodeHtml(htmlRaw);
            if (!finalHtml.empty()) {
                injectBaseHref(finalHtml, usedUrl);
            }
        }
        if (finalHtml.empty()) {
            const std::wstring detail = lastErr.empty() ? std::wstring(errSub) : (std::wstring(errSub) + L" [" + lastErr + L"]");
            finalHtml = BuildNoticeHtml(errTitle, detail, true);
        }

        {
            std::lock_guard<std::mutex> lk(newsMutex_);
            pendingNewsHtml_ = std::move(finalHtml);
            hasPendingNewsHtml_ = true;
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (loaded) {
                pendingLogs_.push_back({LogSeverity::Success, CurrentTimeStamp(), L"index.html: " + usedUrl});
                if (!diskSaveErr.empty()) {
                    pendingLogs_.push_back({LogSeverity::Warning, CurrentTimeStamp(), L"index.html (disk): " + diskSaveErr});
                }
            } else if (!lastErr.empty()) {
                pendingLogs_.push_back({LogSeverity::Warning, CurrentTimeStamp(), L"index.html: " + lastErr});
            }
        }
        PostMessageW(targetHwnd, WM_APP_HTML_LOADED, 0, 0);
        PostMessageW(targetHwnd, WM_APP_PATCH_UPDATE, 0, 0);
    });
}

void PatcherGuiWindow::OnPaint() {
    PAINTSTRUCT ps{};
    HDC hdc = BeginPaint(hwnd_, &ps);
    RECT client{};
    GetClientRect(hwnd_, &client);
    const int W = client.right - client.left;
    const int H = client.bottom - client.top;

    if (W <= 0 || H <= 0) {
        EndPaint(hwnd_, &ps);
        return;
    }

    HDC memDc = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateCompatibleBitmap(hdc, W, H);
    HGDIOBJ oldBmp = SelectObject(memDc, bmp);

    {
        Gdiplus::Graphics g(memDc);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        g.SetTextRenderingHint(Gdiplus::TextRenderingHintClearTypeGridFit);
        g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);

        const auto layout = ComputeLayout();
        const auto& tr = GetStrings(cfg_.language);

        // Palet
        const Gdiplus::Color cBg(255, 13, 17, 23);
        const Gdiplus::Color cHeader(255, 17, 22, 30);
        const Gdiplus::Color cCard(255, 22, 27, 34);
        const Gdiplus::Color cLogBg(255, 10, 14, 20);
        const Gdiplus::Color cBorder(255, 42, 49, 61);
        const Gdiplus::Color cText(255, 238, 244, 252);
        const Gdiplus::Color cMuted(255, 145, 156, 173);
        const Gdiplus::Color cCyan(255, 56, 189, 248);
        const Gdiplus::Color cIndigo(255, 99, 102, 241);
        const Gdiplus::Color cGreen(255, 52, 211, 153);
        const Gdiplus::Color cAmber(255, 251, 191, 36);
        const Gdiplus::Color cRed(255, 248, 113, 113);

        Gdiplus::SolidBrush bgBrush(cBg);
        g.FillRectangle(&bgBrush, 0, 0, W, H);

        // Baslik cubugu
        Gdiplus::SolidBrush headerBrush(cHeader);
        g.FillRectangle(&headerBrush, 0, 0, W, layout.header.bottom);
        Gdiplus::Pen borderPen(cBorder, DipF(1.0f));
        g.DrawLine(&borderPen, 0, layout.header.bottom, W, layout.header.bottom);

        // Yazi tipleri
        Gdiplus::FontFamily fontFam(L"Segoe UI");
        Gdiplus::FontFamily monoFam(L"Consolas");
        Gdiplus::Font fontTitle(&fontFam, DipF(14.0f), Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
        Gdiplus::Font fontBadge(&fontFam, DipF(11.0f), Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
        Gdiplus::Font fontBodyBold(&fontFam, DipF(12.5f), Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
        Gdiplus::Font fontSmall(&fontFam, DipF(11.5f), Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
        Gdiplus::Font fontLog(&monoFam, DipF(12.0f), Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);

        Gdiplus::SolidBrush textBrush(cText);
        Gdiplus::SolidBrush mutedBrush(cMuted);

        Gdiplus::StringFormat centerFmt;
        centerFmt.SetAlignment(Gdiplus::StringAlignmentCenter);
        centerFmt.SetLineAlignment(Gdiplus::StringAlignmentCenter);

        Gdiplus::StringFormat leftVCenter;
        leftVCenter.SetAlignment(Gdiplus::StringAlignmentNear);
        leftVCenter.SetLineAlignment(Gdiplus::StringAlignmentCenter);
        leftVCenter.SetTrimming(Gdiplus::StringTrimmingEllipsisCharacter);
        leftVCenter.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);

        // Marka ikonu
        const Gdiplus::RectF brandRect(DipF(16), DipF(11), DipF(24), DipF(24));
        Gdiplus::LinearGradientBrush brandBrush(brandRect, cCyan, cIndigo, Gdiplus::LinearGradientModeForwardDiagonal);
        FillRoundedRect(g, brandRect, DipF(6), brandBrush);
        g.DrawString(L"AP", -1, &fontBadge, brandRect, &centerFmt, &textBrush);

        // Pencere basligi
        const float titleMaxW = layout.btnLangs.empty()
            ? DipF(340)
            : std::max(DipF(120), static_cast<float>(layout.btnLangs.front().left) - DipF(58));
        const Gdiplus::RectF titleRect(DipF(48), 0, titleMaxW, static_cast<float>(layout.header.bottom));
        g.DrawString(cfg_.windowTitle.c_str(), -1, &fontTitle, titleRect, &leftVCenter, &textBrush);

        // 8 Dil Butonu (TR EN DE ES PL RO PT RU)
        for (size_t i = 0; i < layout.btnLangs.size() && i < kAllLanguages.size(); ++i) {
            const AppLanguage langItem = kAllLanguages[i];
            const bool active = (cfg_.language == langItem);
            const bool hov = (hoveredBtn_.id == ButtonId::LangBtn && hoveredBtn_.index == static_cast<int>(i));
            const bool prs = (pressedBtn_.id == ButtonId::LangBtn && pressedBtn_.index == static_cast<int>(i));

            const Gdiplus::RectF lrf = ToRectF(layout.btnLangs[i]);
            Gdiplus::Color bg = active
                ? Gdiplus::Color(255, 24, 58, 86)
                : (prs ? Gdiplus::Color(255, 20, 26, 36) : (hov ? Gdiplus::Color(255, 36, 46, 62) : Gdiplus::Color(255, 24, 30, 40)));
            Gdiplus::Color brd = (active || hov) ? cCyan : cBorder;
            Gdiplus::Color txt = active ? cCyan : (hov ? cText : cMuted);

            Gdiplus::SolidBrush lBg(bg);
            Gdiplus::Pen lPen(brd, DipF(1.0f));
            Gdiplus::SolidBrush lTxt(txt);
            FillRoundedRect(g, lrf, DipF(5), lBg);
            DrawRoundedRect(g, lrf, DipF(5), lPen);
            g.DrawString(LanguageBadge(langItem).c_str(), -1, &fontSmall, lrf, &centerFmt, &lTxt);
        }

        // Kucult & Kapat
        auto drawSysBtn = [&](const RECT& rc, const wchar_t* glyph, ButtonId id, bool isClose) {
            const Gdiplus::RectF rf = ToRectF(rc);
            if (hoveredBtn_.id == id || pressedBtn_.id == id) {
                Gdiplus::Color bg = isClose
                    ? (pressedBtn_.id == id ? Gdiplus::Color(255, 185, 28, 28) : Gdiplus::Color(255, 220, 38, 38))
                    : (pressedBtn_.id == id ? Gdiplus::Color(255, 45, 55, 72) : Gdiplus::Color(255, 34, 42, 56));
                Gdiplus::SolidBrush b(bg);
                FillRoundedRect(g, rf, DipF(6), b);
            }
            g.DrawString(glyph, -1, &fontTitle, rf, &centerFmt, &textBrush);
        };
        drawSysBtn(layout.btnMin, L"—", ButtonId::Minimize, false);
        drawSysBtn(layout.btnClose, L"✕", ButtonId::Close, true);

        // Ana Duyuru / Gunluk Karti
        const Gdiplus::RectF contentRf = ToRectF(layout.contentCard);
        Gdiplus::SolidBrush logBgBrush(cLogBg);
        FillRoundedRect(g, contentRf, DipF(10), logBgBrush);
        DrawRoundedRect(g, contentRf, DipF(10), borderPen);

        const Gdiplus::RectF cardTitleRf(contentRf.X + DipF(14), contentRf.Y + DipF(4), DipF(240), DipF(24));
        const wchar_t* panelTitle = (showLogView_ || !newsView_.IsRuntimeAvailable()) ? tr.activityLogTitle : tr.tabNewsTitle;
        g.DrawString(panelTitle, -1, &fontBodyBold, cardTitleRf, &leftVCenter, &mutedBrush);

        // Sag ustte sade tek gecis butonu (Gunluk <-> Duyurular)
        {
            const Gdiplus::RectF trf = ToRectF(layout.btnToggleLog);
            const bool hov = (hoveredBtn_.id == ButtonId::ToggleLog);
            const bool hasErr = (viewState_.failedCount > 0 || viewState_.phase == PatchPhase::Failed);
            Gdiplus::Color bg = hov ? Gdiplus::Color(255, 34, 42, 56) : Gdiplus::Color(255, 22, 28, 38);
            Gdiplus::Color brd = hasErr && !showLogView_ ? cRed : (hov ? cCyan : cBorder);
            Gdiplus::Color txt = hasErr && !showLogView_ ? cRed : (hov ? cCyan : cMuted);
            Gdiplus::SolidBrush b(bg);
            Gdiplus::Pen p(brd, DipF(1.0f));
            Gdiplus::SolidBrush t(txt);
            FillRoundedRect(g, trf, DipF(6), b);
            DrawRoundedRect(g, trf, DipF(6), p);
            const wchar_t* toggleLbl = showLogView_ ? tr.tabNewsTitle : tr.activityLogTitle;
            g.DrawString(toggleLbl, -1, &fontSmall, trf, &centerFmt, &t);
        }

        g.DrawLine(&borderPen, contentRf.X + DipF(10), contentRf.Y + DipF(29), contentRf.X + contentRf.Width - DipF(10), contentRf.Y + DipF(29));

        if (!showLogView_ && newsView_.IsRuntimeAvailable()) {
            // WebView2 burada index.html gosterir
        } else {
            const Gdiplus::RectF textAreaRf = ToRectF(layout.logTextArea);
            const int lineH = Dip(18);
            const int visibleLines = std::max(1, static_cast<int>(textAreaRf.Height) / lineH);
            const int maxTop = std::max(0, static_cast<int>(logs_.size()) - visibleLines);
            const int startIdx = std::clamp(scrollTopLine_, 0, maxTop);
            const int endIdx = std::min<int>(static_cast<int>(logs_.size()), startIdx + visibleLines);

            g.SetClip(textAreaRf);
            for (int i = startIdx; i < endIdx; ++i) {
                const auto& entry = logs_[static_cast<size_t>(i)];
                const float yPos = textAreaRf.Y + static_cast<float>((i - startIdx) * lineH);
                const Gdiplus::RectF rowRf(textAreaRf.X, yPos, textAreaRf.Width - DipF(12), static_cast<float>(lineH));

                Gdiplus::Color lineCol = cMuted;
                const wchar_t* tag = L"[i]";
                switch (entry.severity) {
                    case LogSeverity::Success: lineCol = cGreen; tag = L"[OK]"; break;
                    case LogSeverity::Warning: lineCol = cAmber; tag = L"[!]"; break;
                    case LogSeverity::Error:   lineCol = cRed;   tag = L"[X]"; break;
                    case LogSeverity::Info:    lineCol = Gdiplus::Color(255, 192, 202, 218); tag = L"[i]"; break;
                }
                Gdiplus::SolidBrush lineBrush(lineCol);
                const std::wstring lineText = entry.timestamp + L" " + tag + L" " + entry.text;
                g.DrawString(lineText.c_str(), -1, &fontLog, rowRf, &leftVCenter, &lineBrush);
            }
            g.ResetClip();

            if (static_cast<int>(logs_.size()) > visibleLines) {
                const float trackX = contentRf.X + contentRf.Width - DipF(10);
                const float trackY = textAreaRf.Y;
                const float trackH = textAreaRf.Height;
                const float thumbRatio = static_cast<float>(visibleLines) / static_cast<float>(logs_.size());
                const float thumbH = std::max(DipF(20), trackH * thumbRatio);
                const float scrollFrac = (maxTop > 0) ? (static_cast<float>(startIdx) / static_cast<float>(maxTop)) : 0.0f;
                const float thumbY = trackY + (trackH - thumbH) * scrollFrac;
                Gdiplus::SolidBrush thumbBrush(Gdiplus::Color(255, 65, 76, 94));
                FillRoundedRect(g, Gdiplus::RectF(trackX, thumbY, DipF(4), thumbH), DipF(2), thumbBrush);
            }
        }

        // Sade Tek Ilerleme Karti
        const Gdiplus::RectF progRf = ToRectF(layout.progressCard);
        Gdiplus::SolidBrush cardBrush(cCard);
        FillRoundedRect(g, progRf, DipF(10), cardBrush);
        DrawRoundedRect(g, progRf, DipF(10), borderPen);

        Gdiplus::Color dotColor = cCyan;
        if (viewState_.phase == PatchPhase::Completed) dotColor = cGreen;
        else if (viewState_.phase == PatchPhase::Failed) dotColor = cRed;
        else if (viewState_.phase == PatchPhase::Cancelled) dotColor = cAmber;

        const float dotSize = DipF(9);
        Gdiplus::SolidBrush dotBrush(dotColor);
        g.FillEllipse(&dotBrush, progRf.X + DipF(14), progRf.Y + DipF(15), dotSize, dotSize);

        std::wstring statusLeft = viewState_.statusHeadline;
        if (isRunning_ && viewState_.speedBytesPerSec > 1.0) {
            statusLeft += L"  ·  " + FormatSpeedHuman(viewState_.speedBytesPerSec);
        }
        const Gdiplus::RectF sLeftRf(progRf.X + DipF(30), progRf.Y + DipF(9), progRf.Width - DipF(210), DipF(20));
        g.DrawString(statusLeft.c_str(), -1, &fontBodyBold, sLeftRf, &leftVCenter, &textBrush);

        double mainFrac = 0.0;
        bool indet = false;
        std::wstring statusRight;

        if (viewState_.phase == PatchPhase::Completed) {
            mainFrac = 1.0;
            statusRight = L"100%";
        } else if (viewState_.phase == PatchPhase::FetchingManifest) {
            indet = true;
            statusRight = tr.fetchingManifest;
        } else if (viewState_.phase == PatchPhase::VerifyingLocalFiles && viewState_.totalFiles > 0) {
            mainFrac = static_cast<double>(viewState_.checkedFiles) / static_cast<double>(viewState_.totalFiles);
            const int pct = static_cast<int>(std::clamp(mainFrac * 100.0, 0.0, 100.0));
            statusRight = std::to_wstring(viewState_.checkedFiles) + L"/" + std::to_wstring(viewState_.totalFiles) + L"  ·  " + std::to_wstring(pct) + L"%";
        } else if (viewState_.phase == PatchPhase::DownloadingFiles) {
            if (viewState_.overallBytesTotal > 0) {
                mainFrac = static_cast<double>(viewState_.overallBytesDone) / static_cast<double>(viewState_.overallBytesTotal);
                const int pct = static_cast<int>(std::clamp(mainFrac * 100.0, 0.0, 100.0));
                statusRight = FormatSizeHuman(viewState_.overallBytesDone) + L" / " + FormatSizeHuman(viewState_.overallBytesTotal) + L"  ·  " + std::to_wstring(pct) + L"%";
            } else if (viewState_.fileBytesTotal > 0) {
                mainFrac = static_cast<double>(viewState_.fileBytesDone) / static_cast<double>(viewState_.fileBytesTotal);
                const int pct = static_cast<int>(std::clamp(mainFrac * 100.0, 0.0, 100.0));
                statusRight = std::to_wstring(viewState_.downloadIndex) + L"/" + std::to_wstring(viewState_.downloadTotalCount) + L"  ·  " + std::to_wstring(pct) + L"%";
            } else {
                indet = true;
                statusRight = std::to_wstring(viewState_.downloadIndex) + L"/" + std::to_wstring(viewState_.downloadTotalCount);
            }
        }

        const Gdiplus::RectF sRightRf(progRf.X + progRf.Width - DipF(186), progRf.Y + DipF(9), DipF(172), DipF(20));
        Gdiplus::StringFormat rightFmt;
        rightFmt.SetAlignment(Gdiplus::StringAlignmentFar);
        rightFmt.SetLineAlignment(Gdiplus::StringAlignmentCenter);
        g.DrawString(statusRight.c_str(), -1, &fontSmall, sRightRf, &rightFmt, &mutedBrush);

        // Tek ilerleme cubugu
        const float barX = progRf.X + DipF(14);
        const float barW = progRf.Width - DipF(28);
        const Gdiplus::RectF trackRf(barX, progRf.Y + DipF(36), barW, DipF(12));
        Gdiplus::SolidBrush trackBrush(Gdiplus::Color(255, 30, 37, 48));
        FillRoundedRect(g, trackRf, DipF(6), trackBrush);

        if (indet) {
            const float segW = barW * 0.25f;
            const float t = static_cast<float>((animTick_ * 6) % 100) / 100.0f;
            const float sx = barX + (barW - segW) * t;
            const Gdiplus::RectF fillRf(sx, trackRf.Y, segW, trackRf.Height);
            Gdiplus::LinearGradientBrush grad(trackRf, cCyan, cIndigo, Gdiplus::LinearGradientModeHorizontal);
            FillRoundedRect(g, fillRf, DipF(6), grad);
        } else if (mainFrac > 0.0) {
            const float clamped = static_cast<float>(std::clamp(mainFrac, 0.0, 1.0));
            const float fw = std::max(DipF(10), barW * clamped);
            const Gdiplus::RectF fillRf(barX, trackRf.Y, fw, trackRf.Height);
            Gdiplus::LinearGradientBrush grad(trackRf, cCyan, cIndigo, Gdiplus::LinearGradientModeHorizontal);
            FillRoundedRect(g, fillRf, DipF(6), grad);
        }

        // Sade alt butonlar: [↻] [⚙] [Sunucular]   ...   [Oyun Ayarlari] [OYUNU BASLAT]
        auto drawFlatBtn = [&](const RECT& rc, const wchar_t* label, ButtonId id, int idx, bool active, bool danger, const Gdiplus::Font& f) {
            const Gdiplus::RectF rf = ToRectF(rc);
            const bool hov = (hoveredBtn_.id == id && hoveredBtn_.index == idx);
            const bool prs = (pressedBtn_.id == id && pressedBtn_.index == idx);

            Gdiplus::Color fill(255, 28, 34, 44);
            Gdiplus::Color stroke = cBorder;
            Gdiplus::Color txt = cText;

            if (danger) {
                fill = Gdiplus::Color(255, 65, 24, 29);
                stroke = Gdiplus::Color(255, 160, 50, 60);
                txt = cRed;
            } else if (active) {
                fill = Gdiplus::Color(255, 22, 54, 78);
                stroke = cCyan;
                txt = cCyan;
            }
            if (hov) {
                fill = danger ? Gdiplus::Color(255, 90, 30, 36) : Gdiplus::Color(255, 38, 46, 60);
                if (!danger) stroke = cCyan;
            }
            if (prs) {
                fill = danger ? Gdiplus::Color(255, 110, 35, 42) : Gdiplus::Color(255, 22, 27, 36);
            }

            Gdiplus::SolidBrush fb(fill);
            Gdiplus::Pen sp(stroke, DipF(1.0f));
            Gdiplus::SolidBrush tb(txt);
            FillRoundedRect(g, rf, DipF(8), fb);
            DrawRoundedRect(g, rf, DipF(8), sp);

            const Gdiplus::RectF padRf(rf.X + DipF(4), rf.Y, std::max(DipF(8), rf.Width - DipF(8)), rf.Height);
            Gdiplus::StringFormat btnFmt;
            btnFmt.SetAlignment(Gdiplus::StringAlignmentCenter);
            btnFmt.SetLineAlignment(Gdiplus::StringAlignmentCenter);
            btnFmt.SetTrimming(Gdiplus::StringTrimmingEllipsisCharacter);
            btnFmt.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);
            g.DrawString(label, -1, &f, padRf, &btnFmt, &tb);
        };

        drawFlatBtn(layout.btnScan, isRunning_ ? L"✕" : L"↻", ButtonId::ScanOrCancel, -1, false, isRunning_, fontTitle);
        drawFlatBtn(layout.btnSettings, L"⚙", ButtonId::Settings, -1, false, false, fontTitle);

        const auto effServers = GetEffectiveServers(cfg_);
        const std::size_t selectedSrvIdx = (!effServers.empty() && cfg_.primaryServerIndex < effServers.size())
            ? cfg_.primaryServerIndex
            : 0;
        const std::size_t shownSrvIdx = isRunning_
            ? (viewState_.activeServerIndex < effServers.size() ? viewState_.activeServerIndex : selectedSrvIdx)
            : selectedSrvIdx;

        for (size_t i = 0; i < layout.btnServers.size() && i < effServers.size(); ++i) {
            const std::wstring srvTxt = effServers[i].name.empty()
                ? (std::wstring(tr.peServerWord) + L" " + std::to_wstring(i + 1))
                : effServers[i].name;
            drawFlatBtn(layout.btnServers[i], srvTxt.c_str(), ButtonId::ServerBtn, static_cast<int>(i), i == shownSrvIdx, false, fontSmall);
        }

        drawFlatBtn(layout.btnGameConfig, tr.btnGameConfig, ButtonId::GameConfig, -1, false, false, fontBodyBold);

        // Primary CTA: OYUNU BASLAT (metin2client.exe)
        {
            const Gdiplus::RectF rf = ToRectF(layout.btnLaunch);
            const bool enabled = !isRunning_ && patchSuccess_;
            if (enabled) {
                Gdiplus::Color c1 = (hoveredBtn_.id == ButtonId::Launch) ? Gdiplus::Color(255, 76, 200, 255) : cCyan;
                Gdiplus::Color c2 = (hoveredBtn_.id == ButtonId::Launch) ? Gdiplus::Color(255, 115, 120, 250) : cIndigo;
                if (pressedBtn_.id == ButtonId::Launch) {
                    c1 = Gdiplus::Color(255, 40, 150, 210);
                    c2 = Gdiplus::Color(255, 75, 80, 200);
                }
                Gdiplus::LinearGradientBrush grad(rf, c1, c2, Gdiplus::LinearGradientModeHorizontal);
                FillRoundedRect(g, rf, DipF(9), grad);
                g.DrawString(tr.btnLaunchGame, -1, &fontTitle, rf, &centerFmt, &textBrush);
            } else {
                Gdiplus::SolidBrush disBrush(Gdiplus::Color(255, 30, 36, 46));
                FillRoundedRect(g, rf, DipF(9), disBrush);
                DrawRoundedRect(g, rf, DipF(9), borderPen);
                const wchar_t* lbl = isRunning_ ? tr.btnUpdating : tr.btnLaunchGame;
                g.DrawString(lbl, -1, &fontTitle, rf, &centerFmt, &mutedBrush);
            }
        }

        Gdiplus::Pen outerPen(Gdiplus::Color(255, 48, 56, 70), DipF(1.0f));
        g.DrawRectangle(&outerPen, 0, 0, W - 1, H - 1);
    }

    BitBlt(hdc, 0, 0, W, H, memDc, 0, 0, SRCCOPY);
    SelectObject(memDc, oldBmp);
    DeleteObject(bmp);
    DeleteDC(memDc);

    EndPaint(hwnd_, &ps);
}

} // namespace patcher
