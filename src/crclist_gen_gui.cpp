#include "config.hpp"
#include "crclist_builder.hpp"

#include <windows.h>
#include <objbase.h>
#include <shobjidl.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <uxtheme.h>

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace fs = std::filesystem;

namespace {

constexpr UINT WM_APP_GEN_PROGRESS = WM_APP + 201;
constexpr UINT WM_APP_GEN_DONE     = WM_APP + 202;

constexpr int IDC_EDIT_SRC       = 2001;
constexpr int IDC_BTN_PICK_SRC   = 2002;
constexpr int IDC_EDIT_OUT       = 2003;
constexpr int IDC_BTN_PICK_OUT   = 2004;
constexpr int IDC_CMB_FORMAT     = 2005;
constexpr int IDC_CMB_ALGO       = 2006;
constexpr int IDC_EDIT_PREFIX    = 2007;
constexpr int IDC_CHK_COPY       = 2008;
constexpr int IDC_EDIT_COPY_DIR  = 2009;
constexpr int IDC_BTN_PICK_COPY  = 2010;
constexpr int IDC_BTN_GENERATE   = 2011;
constexpr int IDC_BTN_COPY_CLIP  = 2012;
constexpr int IDC_BTN_OPEN_OUT   = 2013;
constexpr int IDC_LIST_RESULTS   = 2014;
constexpr int IDC_PROGRESS       = 2015;
constexpr int IDC_LBL_STATUS     = 2016;

struct ProgressPayload {
    std::size_t current = 0;
    std::size_t total = 0;
    std::wstring currentFile;
};

struct AppState {
    HWND hwnd = nullptr;
    UINT dpi = 96;
    HFONT font = nullptr;
    HFONT boldFont = nullptr;
    HFONT monoFont = nullptr;
    HBRUSH bgBrush = nullptr;
    HBRUSH cardBrush = nullptr;
    HBRUSH editBrush = nullptr;

    HWND editSrc = nullptr;
    HWND btnPickSrc = nullptr;
    HWND editOut = nullptr;
    HWND btnPickOut = nullptr;
    HWND cmbFormat = nullptr;
    HWND cmbAlgo = nullptr;
    HWND editPrefix = nullptr;
    HWND chkCopy = nullptr;
    HWND editCopyDir = nullptr;
    HWND btnPickCopy = nullptr;
    HWND btnGenerate = nullptr;
    HWND btnCopyClip = nullptr;
    HWND btnOpenOut = nullptr;
    HWND listResults = nullptr;
    HWND progress = nullptr;
    HWND lblStatus = nullptr;

    // Etiketler
    HWND lblSrc = nullptr;
    HWND lblOut = nullptr;
    HWND lblFmt = nullptr;
    HWND lblAlgo = nullptr;
    HWND lblPrefix = nullptr;

    bool isRunning = false;
    std::atomic<bool> cancelFlag{false};
    std::thread worker;
    std::mutex mutex;
    ProgressPayload latestProgress;
    patcher::CrclistBuildResult lastResult;
    std::string generatedText;
    fs::path lastOutputPath;
};

int ScaleDpi(int v, UINT dpi) {
    return MulDiv(v, static_cast<int>(dpi), 96);
}

std::wstring GetEditText(HWND h) {
    const int len = GetWindowTextLengthW(h);
    if (len <= 0) return {};
    std::wstring s(static_cast<size_t>(len + 1), L'\0');
    GetWindowTextW(h, s.data(), len + 1);
    s.resize(static_cast<size_t>(len));
    while (!s.empty() && (s.front() == L' ' || s.front() == L'\t')) s.erase(s.begin());
    while (!s.empty() && (s.back() == L' ' || s.back() == L'\t')) s.pop_back();
    return s;
}

std::wstring FormatSizeHuman(std::uint64_t bytes) {
    const double d = static_cast<double>(bytes);
    wchar_t buf[64]{};
    if (bytes >= 1024ULL * 1024ULL * 1024ULL) {
        swprintf_s(buf, L"%.2f GB", d / (1024.0 * 1024.0 * 1024.0));
    } else if (bytes >= 1024ULL * 1024ULL) {
        swprintf_s(buf, L"%.2f MB", d / (1024.0 * 1024.0));
    } else if (bytes >= 1024ULL) {
        swprintf_s(buf, L"%.1f KB", d / 1024.0);
    } else {
        swprintf_s(buf, L"%llu B", bytes);
    }
    return buf;
}

bool PickFolderDialog(HWND owner, const wchar_t* title, const std::wstring& initialFolder, std::wstring& outFolder) {
    IFileOpenDialog* dlg = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg));
    if (FAILED(hr) || !dlg) return false;

    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_PATHMUSTEXIST | FOS_FORCEFILESYSTEM);
    dlg->SetTitle(title);

    if (!initialFolder.empty()) {
        IShellItem* initItem = nullptr;
        if (SUCCEEDED(SHCreateItemFromParsingName(initialFolder.c_str(), nullptr, IID_PPV_ARGS(&initItem))) && initItem) {
            dlg->SetFolder(initItem);
            initItem->Release();
        }
    }

    bool ok = false;
    if (SUCCEEDED(dlg->Show(owner))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dlg->GetResult(&item)) && item) {
            PWSTR pszPath = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &pszPath)) && pszPath) {
                outFolder = pszPath;
                CoTaskMemFree(pszPath);
                ok = true;
            }
            item->Release();
        }
    }
    dlg->Release();
    return ok;
}

bool PickSaveManifestDialog(HWND owner, const std::wstring& initialPath, std::wstring& outPath) {
    IFileSaveDialog* dlg = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg));
    if (FAILED(hr) || !dlg) return false;

    const COMDLG_FILTERSPEC filters[] = {
        {L"Manifest Dosyası (*.txt)", L"*.txt"},
        {L"Tüm Dosyalar (*.*)", L"*.*"}
    };
    dlg->SetFileTypes(2, filters);
    dlg->SetDefaultExtension(L"txt");
    dlg->SetTitle(L"crclist.txt Kayıt Yerini Seçin");

    if (!initialPath.empty()) {
        fs::path p(initialPath);
        if (p.has_filename()) {
            dlg->SetFileName(p.filename().c_str());
        }
        if (p.has_parent_path()) {
            IShellItem* folderItem = nullptr;
            if (SUCCEEDED(SHCreateItemFromParsingName(p.parent_path().c_str(), nullptr, IID_PPV_ARGS(&folderItem))) && folderItem) {
                dlg->SetFolder(folderItem);
                folderItem->Release();
            }
        }
    } else {
        dlg->SetFileName(L"crclist.txt");
    }

    bool ok = false;
    if (SUCCEEDED(dlg->Show(owner))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dlg->GetResult(&item)) && item) {
            PWSTR pszPath = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &pszPath)) && pszPath) {
                outPath = pszPath;
                CoTaskMemFree(pszPath);
                ok = true;
            }
            item->Release();
        }
    }
    dlg->Release();
    return ok;
}

void CopyUtf8TextToClipboard(HWND owner, const std::string& utf8) {
    const std::wstring wide = patcher::Utf8ToWide(utf8);
    if (wide.empty()) return;
    if (!OpenClipboard(owner)) return;
    EmptyClipboard();
    const size_t bytes = (wide.size() + 1) * sizeof(wchar_t);
    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (hMem) {
        void* ptr = GlobalLock(hMem);
        if (ptr) {
            memcpy(ptr, wide.c_str(), bytes);
            GlobalUnlock(hMem);
            SetClipboardData(CF_UNICODETEXT, hMem);
        } else {
            GlobalFree(hMem);
        }
    }
    CloseClipboard();
}

void ApplySourceFolderDefaults(AppState* st, const fs::path& folder) {
    SetWindowTextW(st->editSrc, folder.c_str());
    const fs::path defaultOut = folder / L"crclist.txt";
    SetWindowTextW(st->editOut, defaultOut.c_str());
    if (GetEditText(st->editCopyDir).empty()) {
        const fs::path releaseDir = folder.parent_path() / (folder.filename().wstring() + L"_release");
        SetWindowTextW(st->editCopyDir, releaseDir.c_str());
    }
}

void LayoutControls(AppState* st) {
    if (!st || !st->hwnd) return;
    RECT rc{};
    GetClientRect(st->hwnd, &rc);
    const int W = rc.right - rc.left;
    const int H = rc.bottom - rc.top;
    if (W <= 0 || H <= 0) return;

    auto S = [&](int v) { return ScaleDpi(v, st->dpi); };
    const int pad = S(16);
    const int fullW = std::max(S(300), W - pad * 2);
    const int btnW = S(124);
    const int editW = fullW - S(130) - btnW - S(16);

    int y = S(16);
    MoveWindow(st->lblSrc, pad, y + S(4), S(126), S(20), TRUE);
    MoveWindow(st->editSrc, pad + S(130), y, editW, S(26), TRUE);
    MoveWindow(st->btnPickSrc, pad + S(130) + editW + S(8), y, btnW, S(26), TRUE);

    y += S(34);
    MoveWindow(st->lblOut, pad, y + S(4), S(126), S(20), TRUE);
    MoveWindow(st->editOut, pad + S(130), y, editW, S(26), TRUE);
    MoveWindow(st->btnPickOut, pad + S(130) + editW + S(8), y, btnW, S(26), TRUE);

    y += S(36);
    MoveWindow(st->lblFmt, pad, y + S(4), S(88), S(20), TRUE);
    MoveWindow(st->cmbFormat, pad + S(92), y, S(220), S(140), TRUE);
    MoveWindow(st->lblAlgo, pad + S(326), y + S(4), S(68), S(20), TRUE);
    MoveWindow(st->cmbAlgo, pad + S(396), y, S(96), S(140), TRUE);
    MoveWindow(st->lblPrefix, pad + S(506), y + S(4), S(116), S(20), TRUE);
    MoveWindow(st->editPrefix, pad + S(624), y, std::max(S(70), fullW - S(624)), S(26), TRUE);

    y += S(36);
    const int chkW = S(290);
    MoveWindow(st->chkCopy, pad, y + S(2), chkW, S(22), TRUE);
    const int copyEditX = pad + chkW + S(8);
    const int copyEditW = std::max(S(100), fullW - chkW - btnW - S(16));
    MoveWindow(st->editCopyDir, copyEditX, y, copyEditW, S(26), TRUE);
    MoveWindow(st->btnPickCopy, copyEditX + copyEditW + S(8), y, btnW, S(26), TRUE);

    y += S(38);
    MoveWindow(st->btnGenerate, pad, y, S(230), S(32), TRUE);
    MoveWindow(st->btnCopyClip, pad + S(240), y, S(140), S(32), TRUE);
    MoveWindow(st->btnOpenOut, pad + S(390), y, S(150), S(32), TRUE);

    const int bottomAreaH = S(54);
    const int listTop = y + S(42);
    const int listH = std::max(S(100), H - listTop - bottomAreaH - S(10));
    MoveWindow(st->listResults, pad, listTop, fullW, listH, TRUE);

    // Sutun genisliklerini orantili ayarla
    const int col1 = std::max(S(180), (fullW - S(24)) * 34 / 100);
    const int col2 = S(90);
    const int col3 = std::max(S(200), fullW - S(24) - col1 - col2);
    ListView_SetColumnWidth(st->listResults, 0, col1);
    ListView_SetColumnWidth(st->listResults, 1, col2);
    ListView_SetColumnWidth(st->listResults, 2, col3);

    const int progY = listTop + listH + S(10);
    MoveWindow(st->progress, pad, progY, fullW, S(14), TRUE);
    MoveWindow(st->lblStatus, pad, progY + S(20), fullW, S(20), TRUE);
}

void UpdateCopyControlsEnabled(AppState* st) {
    const bool checked = (SendMessageW(st->chkCopy, BM_GETCHECK, 0, 0) == BST_CHECKED);
    EnableWindow(st->editCopyDir, !st->isRunning && checked);
    EnableWindow(st->btnPickCopy, !st->isRunning && checked);
}

void StopWorker(AppState* st) {
    st->cancelFlag.store(true);
    if (st->worker.joinable()) {
        st->worker.join();
    }
}

void StartGenerate(AppState* st) {
    if (st->isRunning) {
        st->cancelFlag.store(true);
        SetWindowTextW(st->lblStatus, L"İptal ediliyor...");
        return;
    }

    const std::wstring srcStr = GetEditText(st->editSrc);
    if (srcStr.empty()) {
        MessageBoxW(st->hwnd, L"Lütfen önce taranacak klasörü seçin.", L"Klasör Seçilmedi", MB_OK | MB_ICONWARNING);
        return;
    }

    std::wstring outStr = GetEditText(st->editOut);
    if (outStr.empty()) {
        outStr = (fs::path(srcStr) / L"crclist.txt").wstring();
        SetWindowTextW(st->editOut, outStr.c_str());
    }

    patcher::CrclistBuildOptions opts;
    opts.sourceDir = srcStr;
    opts.outputManifestPath = outStr;
    opts.pathPrefix = GetEditText(st->editPrefix);

    const LRESULT fmtIdx = SendMessageW(st->cmbFormat, CB_GETCURSEL, 0, 0);
    if (fmtIdx == 1) opts.format = patcher::ManifestLineFormat::Pipe;
    else if (fmtIdx == 2) opts.format = patcher::ManifestLineFormat::Sha256Sum;
    else opts.format = patcher::ManifestLineFormat::Slash;

    const LRESULT algoIdx = SendMessageW(st->cmbAlgo, CB_GETCURSEL, 0, 0);
    if (algoIdx == 1) opts.algorithm = patcher::HashAlgorithm::Sha1;
    else if (algoIdx == 2) opts.algorithm = patcher::HashAlgorithm::Sha512;
    else opts.algorithm = patcher::HashAlgorithm::Sha256;

    if (SendMessageW(st->chkCopy, BM_GETCHECK, 0, 0) == BST_CHECKED) {
        std::wstring copyDir = GetEditText(st->editCopyDir);
        if (copyDir.empty()) {
            MessageBoxW(st->hwnd, L"Lütfen release dosyalarının toplanacağı hedef klasörü seçin.", L"Klasör Gerekli", MB_OK | MB_ICONWARNING);
            return;
        }
        opts.copyAssetsDir = copyDir;
    }

    StopWorker(st);
    ListView_DeleteAllItems(st->listResults);
    st->generatedText.clear();
    st->lastOutputPath = opts.outputManifestPath;
    st->isRunning = true;
    st->cancelFlag.store(false);

    SetWindowTextW(st->btnGenerate, L"İptal Et");
    EnableWindow(st->btnCopyClip, FALSE);
    EnableWindow(st->btnOpenOut, FALSE);
    EnableWindow(st->btnPickSrc, FALSE);
    EnableWindow(st->btnPickOut, FALSE);
    UpdateCopyControlsEnabled(st);

    SendMessageW(st->progress, PBM_SETRANGE32, 0, 100);
    SendMessageW(st->progress, PBM_SETPOS, 0, 0);
    SetWindowTextW(st->lblStatus, L"Klasör taranıyor...");

    const HWND targetHwnd = st->hwnd;
    st->worker = std::thread([st, opts, targetHwnd]() {
        auto result = patcher::BuildCrclistFromDirectory(
            opts,
            [st, targetHwnd](std::size_t idx, std::size_t total, const std::wstring& rel) {
                {
                    std::lock_guard<std::mutex> lk(st->mutex);
                    st->latestProgress = {idx, total, rel};
                }
                PostMessageW(targetHwnd, WM_APP_GEN_PROGRESS, 0, 0);
            },
            &st->cancelFlag);

        {
            std::lock_guard<std::mutex> lk(st->mutex);
            st->lastResult = std::move(result);
        }
        PostMessageW(targetHwnd, WM_APP_GEN_DONE, 0, 0);
    });
}

LRESULT CALLBACK MainWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* st = reinterpret_cast<AppState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));

    switch (msg) {
        case WM_CREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            st = reinterpret_cast<AppState*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
            st->hwnd = hwnd;
            st->dpi = GetDpiForWindow(hwnd);

            const BOOL dark = TRUE;
            DwmSetWindowAttribute(hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));

            auto S = [&](int v) { return ScaleDpi(v, st->dpi); };
            st->font = CreateFontW(-S(14), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                   DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                   CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
            st->boldFont = CreateFontW(-S(14), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                                       DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                       CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
            st->monoFont = CreateFontW(-S(13), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                       DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                       CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, L"Consolas");

            st->bgBrush = CreateSolidBrush(RGB(18, 22, 29));
            st->cardBrush = CreateSolidBrush(RGB(22, 27, 34));
            st->editBrush = CreateSolidBrush(RGB(13, 17, 23));

            auto mkLabel = [&](const wchar_t* text, HFONT f) {
                HWND h = CreateWindowExW(0, L"STATIC", text, WS_CHILD | WS_VISIBLE,
                                         0, 0, 10, 10, hwnd, nullptr, nullptr, nullptr);
                SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(f), TRUE);
                return h;
            };
            auto mkEdit = [&](int id, const wchar_t* text) {
                HWND h = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", text,
                                         WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
                                         0, 0, 10, 10, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), nullptr, nullptr);
                SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(st->font), TRUE);
                return h;
            };
            auto mkBtn = [&](int id, const wchar_t* text, DWORD extra = 0) {
                HWND h = CreateWindowExW(0, L"BUTTON", text,
                                         WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON | extra,
                                         0, 0, 10, 10, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), nullptr, nullptr);
                SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>((extra & BS_DEFPUSHBUTTON) ? st->boldFont : st->font), TRUE);
                return h;
            };

            st->lblSrc = mkLabel(L"Kaynak Klasör:", st->boldFont);
            st->editSrc = mkEdit(IDC_EDIT_SRC, L"");
            st->btnPickSrc = mkBtn(IDC_BTN_PICK_SRC, L"Klasör Seç...");

            st->lblOut = mkLabel(L"crclist.txt Çıktı:", st->boldFont);
            st->editOut = mkEdit(IDC_EDIT_OUT, L"");
            st->btnPickOut = mkBtn(IDC_BTN_PICK_OUT, L"Gözat...");

            st->lblFmt = mkLabel(L"Satır Formatı:", st->font);
            st->cmbFormat = CreateWindowExW(0, L"COMBOBOX", L"",
                                            WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST,
                                            0, 0, 10, 10, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_CMB_FORMAT)), nullptr, nullptr);
            SendMessageW(st->cmbFormat, WM_SETFONT, reinterpret_cast<WPARAM>(st->font), TRUE);
            SendMessageW(st->cmbFormat, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"pack/dosya/<sha>  (Varsayılan)"));
            SendMessageW(st->cmbFormat, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"pack/dosya|<sha>|<boyut>"));
            SendMessageW(st->cmbFormat, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"<sha>  pack/dosya  (sha256sum)"));
            SendMessageW(st->cmbFormat, CB_SETCURSEL, 0, 0);

            st->lblAlgo = mkLabel(L"Algoritma:", st->font);
            st->cmbAlgo = CreateWindowExW(0, L"COMBOBOX", L"",
                                          WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST,
                                          0, 0, 10, 10, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_CMB_ALGO)), nullptr, nullptr);
            SendMessageW(st->cmbAlgo, WM_SETFONT, reinterpret_cast<WPARAM>(st->font), TRUE);
            SendMessageW(st->cmbAlgo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"SHA-256"));
            SendMessageW(st->cmbAlgo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"SHA-1"));
            SendMessageW(st->cmbAlgo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"SHA-512"));
            SendMessageW(st->cmbAlgo, CB_SETCURSEL, 0, 0);

            st->lblPrefix = mkLabel(L"Yol Öneki (Örn: pack):", st->font);
            st->editPrefix = mkEdit(IDC_EDIT_PREFIX, L"");

            st->chkCopy = CreateWindowExW(0, L"BUTTON", L"Release asset'lerini bu klasöre de topla:",
                                          WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                                          0, 0, 10, 10, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_CHK_COPY)), nullptr, nullptr);
            SendMessageW(st->chkCopy, WM_SETFONT, reinterpret_cast<WPARAM>(st->font), TRUE);
            st->editCopyDir = mkEdit(IDC_EDIT_COPY_DIR, L"");
            st->btnPickCopy = mkBtn(IDC_BTN_PICK_COPY, L"Klasör Seç...");

            st->btnGenerate = mkBtn(IDC_BTN_GENERATE, L"Tara ve crclist.txt Oluştur", BS_DEFPUSHBUTTON);
            st->btnCopyClip = mkBtn(IDC_BTN_COPY_CLIP, L"Metni Kopyala");
            st->btnOpenOut = mkBtn(IDC_BTN_OPEN_OUT, L"Çıktı Klasörünü Aç");
            EnableWindow(st->btnCopyClip, FALSE);
            EnableWindow(st->btnOpenOut, FALSE);

            st->listResults = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
                                              WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS,
                                              0, 0, 10, 10, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_LIST_RESULTS)), nullptr, nullptr);
            SendMessageW(st->listResults, WM_SETFONT, reinterpret_cast<WPARAM>(st->monoFont), TRUE);
            ListView_SetExtendedListViewStyle(st->listResults, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_GRIDLINES);
            SetWindowTheme(st->listResults, L"DarkMode_Explorer", nullptr);
            ListView_SetBkColor(st->listResults, RGB(13, 17, 23));
            ListView_SetTextBkColor(st->listResults, RGB(13, 17, 23));
            ListView_SetTextColor(st->listResults, RGB(224, 234, 246));

            auto addCol = [&](int idx, const wchar_t* title, int w) {
                LVCOLUMNW col{};
                col.mask = LVCF_TEXT | LVCF_WIDTH;
                col.cx = S(w);
                col.pszText = const_cast<LPWSTR>(title);
                ListView_InsertColumn(st->listResults, idx, &col);
            };
            addCol(0, L"Pack / Dosya Yolu", 260);
            addCol(1, L"Boyut", 90);
            addCol(2, L"SHA Doğrulama Değeri", 420);

            st->progress = CreateWindowExW(0, PROGRESS_CLASSW, L"",
                                           WS_CHILD | WS_VISIBLE | PBS_SMOOTH,
                                           0, 0, 10, 10, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_PROGRESS)), nullptr, nullptr);

            st->lblStatus = mkLabel(L"Klasör seçin veya klasörü bu pencereye sürükleyip bırakın.", st->font);

            UpdateCopyControlsEnabled(st);
            LayoutControls(st);
            DragAcceptFiles(hwnd, TRUE);
            return 0;
        }

        case WM_SIZE:
            LayoutControls(st);
            return 0;

        case WM_GETMINMAXINFO: {
            auto* mmi = reinterpret_cast<MINMAXINFO*>(lParam);
            const UINT dpi = st ? st->dpi : 96;
            mmi->ptMinTrackSize.x = ScaleDpi(720, dpi);
            mmi->ptMinTrackSize.y = ScaleDpi(480, dpi);
            return 0;
        }

        case WM_DPICHANGED: {
            if (st) {
                st->dpi = HIWORD(wParam);
                const auto* suggested = reinterpret_cast<const RECT*>(lParam);
                SetWindowPos(hwnd, nullptr,
                             suggested->left, suggested->top,
                             suggested->right - suggested->left,
                             suggested->bottom - suggested->top,
                             SWP_NOZORDER | SWP_NOACTIVATE);
                LayoutControls(st);
            }
            return 0;
        }

        case WM_DROPFILES: {
            if (st && !st->isRunning) {
                HDROP drop = reinterpret_cast<HDROP>(wParam);
                wchar_t pathBuf[MAX_PATH * 2]{};
                if (DragQueryFileW(drop, 0, pathBuf, _countof(pathBuf)) > 0) {
                    std::error_code ec;
                    fs::path p(pathBuf);
                    if (fs::is_regular_file(p, ec)) {
                        p = p.parent_path();
                    }
                    if (fs::is_directory(p, ec)) {
                        ApplySourceFolderDefaults(st, p);
                        SetWindowTextW(st->lblStatus, (L"Seçilen klasör: " + p.wstring()).c_str());
                    }
                }
                DragFinish(drop);
            }
            return 0;
        }

        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLORBTN: {
            if (st) {
                HDC hdc = reinterpret_cast<HDC>(wParam);
                SetTextColor(hdc, RGB(224, 232, 244));
                SetBkColor(hdc, RGB(18, 22, 29));
                return reinterpret_cast<LRESULT>(st->bgBrush);
            }
            break;
        }

        case WM_CTLCOLOREDIT:
        case WM_CTLCOLORLISTBOX: {
            if (st) {
                HDC hdc = reinterpret_cast<HDC>(wParam);
                SetTextColor(hdc, RGB(240, 246, 252));
                SetBkColor(hdc, RGB(13, 17, 23));
                return reinterpret_cast<LRESULT>(st->editBrush);
            }
            break;
        }

        case WM_ERASEBKGND: {
            if (st) {
                RECT rc{};
                GetClientRect(hwnd, &rc);
                FillRect(reinterpret_cast<HDC>(wParam), &rc, st->bgBrush);
                return 1;
            }
            break;
        }

        case WM_COMMAND: {
            if (!st) break;
            const int id = LOWORD(wParam);
            if (id == IDC_BTN_PICK_SRC) {
                std::wstring chosen;
                if (PickFolderDialog(hwnd, L"Pack ve Dosyaların Bulunduğu Klasörü Seçin", GetEditText(st->editSrc), chosen)) {
                    ApplySourceFolderDefaults(st, chosen);
                    SetWindowTextW(st->lblStatus, (L"Klasör seçildi: " + chosen).c_str());
                }
                return 0;
            }
            if (id == IDC_BTN_PICK_OUT) {
                std::wstring chosen;
                if (PickSaveManifestDialog(hwnd, GetEditText(st->editOut), chosen)) {
                    SetWindowTextW(st->editOut, chosen.c_str());
                }
                return 0;
            }
            if (id == IDC_CHK_COPY) {
                UpdateCopyControlsEnabled(st);
                return 0;
            }
            if (id == IDC_BTN_PICK_COPY) {
                std::wstring chosen;
                if (PickFolderDialog(hwnd, L"Release Dosyalarının Toplanacağı Klasörü Seçin", GetEditText(st->editCopyDir), chosen)) {
                    SetWindowTextW(st->editCopyDir, chosen.c_str());
                }
                return 0;
            }
            if (id == IDC_BTN_GENERATE) {
                StartGenerate(st);
                return 0;
            }
            if (id == IDC_BTN_COPY_CLIP) {
                if (!st->generatedText.empty()) {
                    CopyUtf8TextToClipboard(hwnd, st->generatedText);
                    SetWindowTextW(st->lblStatus, L"crclist.txt içeriği panoya kopyalandı!");
                }
                return 0;
            }
            if (id == IDC_BTN_OPEN_OUT) {
                if (!st->lastOutputPath.empty()) {
                    const fs::path folder = st->lastOutputPath.has_parent_path() ? st->lastOutputPath.parent_path() : st->lastOutputPath;
                    ShellExecuteW(hwnd, L"open", folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                }
                return 0;
            }
            break;
        }

        case WM_APP_GEN_PROGRESS: {
            if (!st) break;
            ProgressPayload p;
            {
                std::lock_guard<std::mutex> lk(st->mutex);
                p = st->latestProgress;
            }
            if (p.total > 0) {
                SendMessageW(st->progress, PBM_SETRANGE32, 0, static_cast<LPARAM>(p.total));
                SendMessageW(st->progress, PBM_SETPOS, static_cast<WPARAM>(p.current), 0);
            }
            if (!p.currentFile.empty()) {
                const std::wstring msgText = L"Hesaplanıyor (" + std::to_wstring(p.current + 1) + L"/" +
                                             std::to_wstring(p.total) + L"): " + p.currentFile;
                SetWindowTextW(st->lblStatus, msgText.c_str());
            }
            return 0;
        }

        case WM_APP_GEN_DONE: {
            if (!st) break;
            StopWorker(st);
            st->isRunning = false;

            patcher::CrclistBuildResult res;
            {
                std::lock_guard<std::mutex> lk(st->mutex);
                res = std::move(st->lastResult);
            }

            SetWindowTextW(st->btnGenerate, L"Tara ve crclist.txt Oluştur");
            EnableWindow(st->btnPickSrc, TRUE);
            EnableWindow(st->btnPickOut, TRUE);
            UpdateCopyControlsEnabled(st);

            if (!res.success) {
                SendMessageW(st->progress, PBM_SETPOS, 0, 0);
                SetWindowTextW(st->lblStatus, res.error.c_str());
                MessageBoxW(hwnd, res.error.c_str(), L"Hata", MB_OK | MB_ICONERROR);
                return 0;
            }

            st->generatedText = std::move(res.manifestText);
            SendMessageW(st->progress, PBM_SETRANGE32, 0, static_cast<LPARAM>(std::max<size_t>(1, res.entries.size())));
            SendMessageW(st->progress, PBM_SETPOS, static_cast<WPARAM>(res.entries.size()), 0);

            SendMessageW(st->listResults, WM_SETREDRAW, FALSE, 0);
            ListView_DeleteAllItems(st->listResults);
            for (size_t i = 0; i < res.entries.size(); ++i) {
                const auto& e = res.entries[i];
                LVITEMW item{};
                item.mask = LVIF_TEXT;
                item.iItem = static_cast<int>(i);
                item.pszText = const_cast<LPWSTR>(e.relativePath.c_str());
                const int row = ListView_InsertItem(st->listResults, &item);

                const std::wstring sizeStr = FormatSizeHuman(e.size);
                const std::wstring hashW = patcher::Utf8ToWide(e.hash);
                ListView_SetItemText(st->listResults, row, 1, const_cast<LPWSTR>(sizeStr.c_str()));
                ListView_SetItemText(st->listResults, row, 2, const_cast<LPWSTR>(hashW.c_str()));
            }
            SendMessageW(st->listResults, WM_SETREDRAW, TRUE, 0);

            EnableWindow(st->btnCopyClip, TRUE);
            EnableWindow(st->btnOpenOut, TRUE);

            std::wstring statusMsg = L"Tamamlandı! " + std::to_wstring(res.entries.size()) +
                                     L" dosya eklendi -> " + st->lastOutputPath.wstring();
            if (!res.warnings.empty()) {
                statusMsg += L" (" + std::to_wstring(res.warnings.size()) + L" uyarı)";
            }
            SetWindowTextW(st->lblStatus, statusMsg.c_str());
            return 0;
        }

        case WM_CLOSE:
            if (st) StopWorker(st);
            DestroyWindow(hwnd);
            return 0;

        case WM_DESTROY:
            if (st) {
                StopWorker(st);
                if (st->font) DeleteObject(st->font);
                if (st->boldFont) DeleteObject(st->boldFont);
                if (st->monoFont) DeleteObject(st->monoFont);
                if (st->bgBrush) DeleteObject(st->bgBrush);
                if (st->cardBrush) DeleteObject(st->cardBrush);
                if (st->editBrush) DeleteObject(st->editBrush);
            }
            PostQuitMessage(0);
            return 0;
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int nCmdShow) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);

    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_STANDARD_CLASSES | ICC_LISTVIEW_CLASSES | ICC_PROGRESS_CLASS};
    InitCommonControlsEx(&icc);

    const wchar_t* kClassName = L"CppCrclistGeneratorWnd";
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = MainWndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kClassName;
    RegisterClassExW(&wc);

    AppState state;

    HDC screenDc = GetDC(nullptr);
    const UINT sysDpi = screenDc ? static_cast<UINT>(GetDeviceCaps(screenDc, LOGPIXELSX)) : 96;
    if (screenDc) ReleaseDC(nullptr, screenDc);

    const DWORD style = WS_OVERLAPPEDWINDOW;
    RECT clientRc = {0, 0, ScaleDpi(820, sysDpi), ScaleDpi(580, sysDpi)};
    AdjustWindowRectExForDpi(&clientRc, style, FALSE, WS_EX_ACCEPTFILES, sysDpi);
    const int width = clientRc.right - clientRc.left;
    const int height = clientRc.bottom - clientRc.top;

    RECT workArea{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &workArea, 0);
    const int x = workArea.left + ((workArea.right - workArea.left) - width) / 2;
    const int y = workArea.top + ((workArea.bottom - workArea.top) - height) / 2;

    HWND hwnd = CreateWindowExW(
        WS_EX_ACCEPTFILES,
        kClassName,
        L"crclist.txt Oluşturucu - Pack & SHA Üretici",
        style,
        x, y, width, height,
        nullptr, nullptr, hInst, &state);

    if (!hwnd) {
        CoUninitialize();
        return 1;
    }

    ShowWindow(hwnd, nCmdShow);
    UpdateWindow(hwnd);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(hwnd, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    CoUninitialize();
    return static_cast<int>(msg.wParam);
}
