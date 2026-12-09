#pragma once

#include "config.hpp"
#include "news_webview.hpp"
#include "patch_engine.hpp"

#include <windows.h>

#include <atomic>
#include <deque>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace patcher {

struct LogEntry {
    LogSeverity severity = LogSeverity::Info;
    std::wstring timestamp;
    std::wstring text;
};

class PatcherGuiWindow {
public:
    PatcherGuiWindow(PatcherConfig cfg, std::filesystem::path baseDir);
    ~PatcherGuiWindow();

    PatcherGuiWindow(const PatcherGuiWindow&) = delete;
    PatcherGuiWindow& operator=(const PatcherGuiWindow&) = delete;

    bool CreateAndShow(int nCmdShow);
    int RunMessageLoop();

private:
    static LRESULT CALLBACK StaticWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam);

    enum class ButtonId {
        None,
        LangBtn,
        Minimize,
        Close,
        ToggleLog,
        ServerBtn,
        ScanOrCancel,
        Settings,
        GameConfig,
        Launch
    };

    struct HitTarget {
        ButtonId id = ButtonId::None;
        int index = -1;
        bool operator==(const HitTarget&) const = default;
    };

    struct LayoutRects {
        RECT header{};
        std::vector<RECT> btnLangs;
        RECT btnMin{};
        RECT btnClose{};
        RECT contentCard{};
        RECT btnToggleLog{};
        RECT newsArea{};
        RECT logTextArea{};
        RECT progressCard{};
        RECT btnScan{};
        RECT btnSettings{};
        std::vector<RECT> btnServers;
        RECT btnGameConfig{};
        RECT btnLaunch{};
    };

    LayoutRects ComputeLayout() const;
    HitTarget HitTestButton(POINT pt) const;
    int Dip(int logicalPx) const;
    float DipF(float logicalPx) const;

    void OnPaint();
    void OnMouseMove(POINT pt);
    void OnLButtonDown(POINT pt);
    void OnLButtonUp(POINT pt);
    void OnMouseWheel(int delta);
    void OnStartPatch();
    void OnCancelPatch();
    void OnOpenSettings();
    void OnSelectServer(std::size_t index);
    void OnSelectLanguage(AppLanguage lang);
    void OnLaunchConfigExe();
    void OnLaunchTarget();
    void DrainWorkerUpdates();
    void StopWorkerSync();
    void UpdateNewsViewPlacement();

    PatcherConfig cfg_;
    std::filesystem::path baseDir_;
    HWND hwnd_ = nullptr;
    UINT dpi_ = 96;

    // UI durum
    HitTarget hoveredBtn_{};
    HitTarget pressedBtn_{};
    bool mouseTracking_ = false;
    bool patchSuccess_ = false;
    bool isRunning_ = false;
    int animTick_ = 0;
    bool showLogView_ = false; // false = index.html Duyurular, true = Islem Gunlugu

    // Gömülü index.html paneli (dizine indirilen dosyadan yuklenir)
    struct PendingIndexUpdate {
        bool ready = false;
        bool ok = false;
        std::filesystem::path localPath;
        std::wstring errorDetail;
    };
    NewsWebView newsView_;
    std::mutex newsMutex_;
    PendingIndexUpdate pendingIndex_;

    // Log gorunumu
    std::vector<LogEntry> logs_;
    int scrollTopLine_ = 0;
    bool autoScroll_ = true;

    // Worker senkronizasyonu
    std::mutex mutex_;
    std::deque<LogEntry> pendingLogs_;
    PatchProgressState pendingState_;
    bool hasPendingState_ = false;
    PatchProgressState viewState_;

    std::atomic<bool> cancelFlag_{false};
    std::thread worker_;
};

} // namespace patcher
