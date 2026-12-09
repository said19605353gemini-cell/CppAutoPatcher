#include "settings_dialog.hpp"

#include <dwmapi.h>
#include <commctrl.h>
#include <uxtheme.h>

#include <algorithm>
#include <sstream>
#include <vector>

namespace patcher {

namespace {

// Ana Ayarlar penceresi kontrol ID'leri
constexpr int IDC_LIST_SERVERS  = 1001;
constexpr int IDC_BTN_SRV_ADD   = 1002;
constexpr int IDC_BTN_SRV_EDIT  = 1003;
constexpr int IDC_BTN_SRV_DEL   = 1004;
constexpr int IDC_BTN_SRV_UP    = 1005;
constexpr int IDC_BTN_SRV_DOWN  = 1006;
constexpr int IDC_EDIT_EXE      = 1007;
constexpr int IDC_EDIT_CFG_EXE  = 1008;
constexpr int IDC_EDIT_INDEX    = 1009;
constexpr int IDC_EDIT_TITLE    = 1010;
constexpr int IDC_CMB_LANG      = 1011;
constexpr int IDC_EDIT_TOKEN    = 1012;
constexpr int IDC_CHK_AUTOSTART = 1013;
constexpr int IDC_CHK_API       = 1014;
constexpr int IDC_BTN_SAVE      = 1015;
constexpr int IDC_BTN_CANCEL    = 1016;

// Sunucu Ekle/Duzenle alt penceresi kontrol ID'leri
constexpr int IDC_SRV_NAME      = 1101;
constexpr int IDC_SRV_MANIF     = 1102;
constexpr int IDC_SRV_BASE      = 1103;
constexpr int IDC_SRV_DERIVE    = 1104;
constexpr int IDC_SRV_OK        = 1105;
constexpr int IDC_SRV_CANCEL    = 1106;

std::wstring GetCtrlText(HWND h) {
    const int len = GetWindowTextLengthW(h);
    if (len <= 0) return {};
    std::wstring s(static_cast<size_t>(len + 1), L'\0');
    GetWindowTextW(h, s.data(), len + 1);
    s.resize(static_cast<size_t>(len));
    while (!s.empty() && (s.front() == L' ' || s.front() == L'\t')) s.erase(s.begin());
    while (!s.empty() && (s.back() == L' ' || s.back() == L'\t')) s.pop_back();
    return s;
}

bool IsHttpUrl(const std::wstring& s) {
    return s.rfind(L"https://", 0) == 0 || s.rfind(L"http://", 0) == 0;
}

int ScaleDpi(int val, UINT dpi) {
    return MulDiv(val, static_cast<int>(dpi), 96);
}

// ============================================================================
// Alt Pencere: Tek Sunucu Ekle / Duzenle
// ============================================================================
struct ServerEditorState {
    PatchServer server;
    AppLanguage lang = AppLanguage::Tr;
    std::wstring fallbackManifestName = L"crclist.txt";
    HWND hwnd = nullptr;
    HFONT font = nullptr;
    HFONT boldFont = nullptr;
    HFONT smallFont = nullptr;
    HBRUSH bgBrush = nullptr;
    HBRUSH editBrush = nullptr;
    HWND nameEdit = nullptr;
    HWND manifEdit = nullptr;
    HWND baseEdit = nullptr;
    bool saved = false;
    bool running = true;
};

LRESULT CALLBACK ServerEditorWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* st = reinterpret_cast<ServerEditorState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));

    switch (msg) {
        case WM_CREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            st = reinterpret_cast<ServerEditorState*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
            st->hwnd = hwnd;

            const auto& tr = GetStrings(st->lang);

            BOOL dark = TRUE;
            DwmSetWindowAttribute(hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));

            const UINT dpi = GetDpiForWindow(hwnd);
            auto S = [&](int v) { return ScaleDpi(v, dpi); };

            st->font = CreateFontW(-S(14), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                   DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                   CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
            st->boldFont = CreateFontW(-S(14), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                                       DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                       CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
            st->smallFont = CreateFontW(-S(12), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                        CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
            st->bgBrush = CreateSolidBrush(RGB(22, 27, 34));
            st->editBrush = CreateSolidBrush(RGB(13, 17, 23));

            auto addLabel = [&](const wchar_t* text, int x, int y, int w, int h, HFONT f) {
                HWND lbl = CreateWindowExW(0, L"STATIC", text, WS_CHILD | WS_VISIBLE,
                                           S(x), S(y), S(w), S(h), hwnd, nullptr, nullptr, nullptr);
                SendMessageW(lbl, WM_SETFONT, reinterpret_cast<WPARAM>(f), TRUE);
            };
            auto addEdit = [&](int id, const std::wstring& val, int x, int y, int w, int h) {
                HWND ed = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", val.c_str(),
                                          WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
                                          S(x), S(y), S(w), S(h), hwnd,
                                          reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), nullptr, nullptr);
                SendMessageW(ed, WM_SETFONT, reinterpret_cast<WPARAM>(st->font), TRUE);
                return ed;
            };

            int y = 16;
            addLabel(tr.srvLblName, 20, y, 540, 20, st->boldFont);
            y += 24;
            st->nameEdit = addEdit(IDC_SRV_NAME, st->server.name, 20, y, 540, 26);
            y += 38;

            addLabel(tr.srvLblManifest, 20, y, 540, 20, st->boldFont);
            y += 24;
            st->manifEdit = addEdit(IDC_SRV_MANIF, st->server.manifestUrl, 20, y, 540, 28);
            y += 38;

            addLabel(tr.srvLblBase, 20, y, 540, 20, st->boldFont);
            y += 24;
            st->baseEdit = addEdit(IDC_SRV_BASE, st->server.downloadBaseUrl, 20, y, 408, 28);
            HWND deriveBtn = CreateWindowExW(0, L"BUTTON", tr.srvBtnDerive,
                                             WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                                             S(436), S(y), S(124), S(28), hwnd,
                                             reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_SRV_DERIVE)), nullptr, nullptr);
            SendMessageW(deriveBtn, WM_SETFONT, reinterpret_cast<WPARAM>(st->font), TRUE);
            y += 32;

            addLabel(tr.srvTip, 20, y, 540, 18, st->smallFont);
            y += 32;

            HWND okBtn = CreateWindowExW(0, L"BUTTON", tr.srvBtnOk,
                                         WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                                         S(330), S(y), S(110), S(32), hwnd,
                                         reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_SRV_OK)), nullptr, nullptr);
            SendMessageW(okBtn, WM_SETFONT, reinterpret_cast<WPARAM>(st->boldFont), TRUE);

            HWND cancelBtn = CreateWindowExW(0, L"BUTTON", tr.dlgBtnCancel,
                                             WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                                             S(450), S(y), S(110), S(32), hwnd,
                                             reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_SRV_CANCEL)), nullptr, nullptr);
            SendMessageW(cancelBtn, WM_SETFONT, reinterpret_cast<WPARAM>(st->font), TRUE);

            return 0;
        }

        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLORBTN: {
            if (st) {
                HDC hdc = reinterpret_cast<HDC>(wParam);
                SetTextColor(hdc, RGB(220, 228, 240));
                SetBkColor(hdc, RGB(22, 27, 34));
                return reinterpret_cast<LRESULT>(st->bgBrush);
            }
            break;
        }

        case WM_CTLCOLOREDIT: {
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
            const auto& tr = GetStrings(st->lang);
            const int id = LOWORD(wParam);
            if (id == IDC_SRV_DERIVE) {
                const auto mUrl = GetCtrlText(st->manifEdit);
                const auto extracted = ExtractBaseUrlFromManifestUrl(mUrl);
                if (!extracted.empty() && IsHttpUrl(extracted)) {
                    SetWindowTextW(st->baseEdit, extracted.c_str());
                } else {
                    MessageBoxW(hwnd, tr.srvMsgInvalidManifest, tr.msgTitleInfo, MB_OK | MB_ICONINFORMATION);
                }
                return 0;
            }
            if (id == IDC_SRV_OK) {
                std::wstring name = GetCtrlText(st->nameEdit);
                std::wstring mUrl = GetCtrlText(st->manifEdit);
                std::wstring bUrl = GetCtrlText(st->baseEdit);

                if (!mUrl.empty() && mUrl.back() == L'/') {
                    if (bUrl.empty()) bUrl = mUrl;
                    mUrl += st->fallbackManifestName;
                }
                if (mUrl.empty() && !bUrl.empty()) {
                    bUrl = NormalizeBaseUrlWithSlash(bUrl);
                    mUrl = bUrl + st->fallbackManifestName;
                }
                if (bUrl.empty() && !mUrl.empty()) {
                    bUrl = ExtractBaseUrlFromManifestUrl(mUrl);
                }
                bUrl = NormalizeBaseUrlWithSlash(bUrl);

                if (!IsHttpUrl(mUrl) || !IsHttpUrl(bUrl)) {
                    MessageBoxW(hwnd, tr.srvMsgInvalidUrl, tr.msgTitleWarn, MB_OK | MB_ICONWARNING);
                    return 0;
                }

                st->server.name = name;
                st->server.manifestUrl = mUrl;
                st->server.downloadBaseUrl = bUrl;
                st->saved = true;
                st->running = false;
                DestroyWindow(hwnd);
                return 0;
            }
            if (id == IDC_SRV_CANCEL) {
                st->saved = false;
                st->running = false;
                DestroyWindow(hwnd);
                return 0;
            }
            break;
        }

        case WM_CLOSE:
            if (st) {
                st->saved = false;
                st->running = false;
            }
            DestroyWindow(hwnd);
            return 0;

        case WM_DESTROY:
            if (st) {
                st->running = false;
                if (st->font) DeleteObject(st->font);
                if (st->boldFont) DeleteObject(st->boldFont);
                if (st->smallFont) DeleteObject(st->smallFont);
                if (st->bgBrush) DeleteObject(st->bgBrush);
                if (st->editBrush) DeleteObject(st->editBrush);
            }
            return 0;
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

// ============================================================================
// Ana Ayarlar Penceresi (Coklu Sunucu Listesi + Exe Isimleri + Dil + Genel)
// ============================================================================
struct SettingsDialogState {
    PatcherConfig* cfg = nullptr;
    std::vector<PatchServer> servers;
    AppLanguage lang = AppLanguage::Tr;
    HWND hwnd = nullptr;
    HWND parent = nullptr;
    HFONT font = nullptr;
    HFONT boldFont = nullptr;
    HFONT smallFont = nullptr;
    HBRUSH bgBrush = nullptr;
    HBRUSH editBrush = nullptr;
    bool saved = false;
    bool running = true;

    HWND listServers = nullptr;
    HWND exeEdit = nullptr;
    HWND cfgExeEdit = nullptr;
    HWND indexUrlEdit = nullptr;
    HWND titleEdit = nullptr;
    HWND langCombo = nullptr;
    HWND tokenEdit = nullptr;
    HWND autoStartCheck = nullptr;
    HWND apiCheck = nullptr;
};

void RefreshServerListView(SettingsDialogState* st, int selectIndex) {
    if (!st || !st->listServers) return;
    const auto& tr = GetStrings(st->lang);
    SendMessageW(st->listServers, WM_SETREDRAW, FALSE, 0);
    ListView_DeleteAllItems(st->listServers);

    for (size_t i = 0; i < st->servers.size(); ++i) {
        const std::wstring idxStr = std::to_wstring(i + 1);
        const std::wstring nameStr = st->servers[i].name.empty()
            ? (std::wstring(tr.peServerWord) + L" " + idxStr)
            : st->servers[i].name;

        LVITEMW item{};
        item.mask = LVIF_TEXT;
        item.iItem = static_cast<int>(i);
        item.pszText = const_cast<LPWSTR>(idxStr.c_str());
        const int row = ListView_InsertItem(st->listServers, &item);

        ListView_SetItemText(st->listServers, row, 1, const_cast<LPWSTR>(nameStr.c_str()));
        ListView_SetItemText(st->listServers, row, 2, const_cast<LPWSTR>(st->servers[i].manifestUrl.c_str()));
        ListView_SetItemText(st->listServers, row, 3, const_cast<LPWSTR>(st->servers[i].downloadBaseUrl.c_str()));
    }

    if (selectIndex >= 0 && selectIndex < static_cast<int>(st->servers.size())) {
        ListView_SetItemState(st->listServers, selectIndex, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        ListView_EnsureVisible(st->listServers, selectIndex, FALSE);
    }
    SendMessageW(st->listServers, WM_SETREDRAW, TRUE, 0);
}

int GetSelectedServerIndex(const SettingsDialogState* st) {
    if (!st || !st->listServers) return -1;
    return ListView_GetNextItem(st->listServers, -1, LVNI_SELECTED);
}

LRESULT CALLBACK SettingsWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* st = reinterpret_cast<SettingsDialogState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));

    switch (msg) {
        case WM_CREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            st = reinterpret_cast<SettingsDialogState*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
            st->hwnd = hwnd;
            st->servers = GetEffectiveServers(*st->cfg);
            st->lang = st->cfg->language;

            const auto& tr = GetStrings(st->lang);

            BOOL dark = TRUE;
            DwmSetWindowAttribute(hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));

            const UINT dpi = GetDpiForWindow(hwnd);
            auto S = [&](int v) { return ScaleDpi(v, dpi); };

            st->font = CreateFontW(-S(14), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                   DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                   CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
            st->boldFont = CreateFontW(-S(14), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                                       DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                       CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
            st->smallFont = CreateFontW(-S(12), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                        CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
            st->bgBrush = CreateSolidBrush(RGB(22, 27, 34));
            st->editBrush = CreateSolidBrush(RGB(13, 17, 23));

            auto addLabel = [&](const wchar_t* text, int x, int y, int w, int h, HFONT f) {
                HWND lbl = CreateWindowExW(0, L"STATIC", text, WS_CHILD | WS_VISIBLE,
                                           S(x), S(y), S(w), S(h), hwnd, nullptr, nullptr, nullptr);
                SendMessageW(lbl, WM_SETFONT, reinterpret_cast<WPARAM>(f), TRUE);
                return lbl;
            };
            auto addEdit = [&](int id, const std::wstring& val, int x, int y, int w, int h, DWORD extra = 0) {
                HWND ed = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", val.c_str(),
                                          WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL | extra,
                                          S(x), S(y), S(w), S(h), hwnd,
                                          reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), nullptr, nullptr);
                SendMessageW(ed, WM_SETFONT, reinterpret_cast<WPARAM>(st->font), TRUE);
                return ed;
            };
            auto addBtn = [&](int id, const wchar_t* text, int x, int y, int w, int h, DWORD extra = 0) {
                HWND b = CreateWindowExW(0, L"BUTTON", text,
                                         WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON | extra,
                                         S(x), S(y), S(w), S(h), hwnd,
                                         reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), nullptr, nullptr);
                SendMessageW(b, WM_SETFONT, reinterpret_cast<WPARAM>((extra & BS_DEFPUSHBUTTON) ? st->boldFont : st->font), TRUE);
                return b;
            };

            addLabel(tr.dlgServersHeader, 20, 14, 620, 20, st->boldFont);

            st->listServers = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
                                              WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS,
                                              S(20), S(40), S(620), S(146), hwnd,
                                              reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_LIST_SERVERS)), nullptr, nullptr);
            SendMessageW(st->listServers, WM_SETFONT, reinterpret_cast<WPARAM>(st->font), TRUE);
            ListView_SetExtendedListViewStyle(st->listServers, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_GRIDLINES);
            SetWindowTheme(st->listServers, L"DarkMode_Explorer", nullptr);
            ListView_SetBkColor(st->listServers, RGB(13, 17, 23));
            ListView_SetTextBkColor(st->listServers, RGB(13, 17, 23));
            ListView_SetTextColor(st->listServers, RGB(230, 238, 248));

            auto addCol = [&](int idx, const wchar_t* title, int w) {
                LVCOLUMNW col{};
                col.mask = LVCF_TEXT | LVCF_WIDTH;
                col.cx = S(w);
                col.pszText = const_cast<LPWSTR>(title);
                ListView_InsertColumn(st->listServers, idx, &col);
            };
            addCol(0, L"#", 30);
            addCol(1, tr.dlgColName, 120);
            addCol(2, tr.dlgColManifest, 235);
            addCol(3, tr.dlgColBase, 225);

            RefreshServerListView(st, st->servers.empty() ? -1 : 0);

            int y = 194;
            addBtn(IDC_BTN_SRV_ADD, tr.dlgBtnAddSrv, 20, y, 140, 28);
            addBtn(IDC_BTN_SRV_EDIT, tr.dlgBtnEditSrv, 168, y, 96, 28);
            addBtn(IDC_BTN_SRV_DEL, tr.dlgBtnDelSrv, 272, y, 80, 28);
            addBtn(IDC_BTN_SRV_UP, tr.dlgBtnMoveUp, 444, y, 94, 28);
            addBtn(IDC_BTN_SRV_DOWN, tr.dlgBtnMoveDown, 546, y, 94, 28);
            y += 36;

            addLabel(tr.dlgNote, 20, y, 620, 18, st->smallFont);
            y += 28;

            // Oyun Exe & Config Exe yan yana / iki satir
            addLabel(tr.dlgLblLaunchExe, 20, y + 4, 165, 20, st->font);
            st->exeEdit = addEdit(IDC_EDIT_EXE, st->cfg->launchExe, 190, y, 190, 26);

            addLabel(tr.dlgLblConfigExe, 396, y + 4, 125, 20, st->font);
            st->cfgExeEdit = addEdit(IDC_EDIT_CFG_EXE, st->cfg->configExe, 524, y, 116, 26);
            y += 36;

            addLabel(tr.dlgLblWinTitle, 20, y + 4, 165, 20, st->font);
            st->titleEdit = addEdit(IDC_EDIT_TITLE, st->cfg->windowTitle, 190, y, 450, 26);
            y += 36;

            addLabel(tr.dlgLblIndexUrl, 20, y + 4, 165, 20, st->font);
            st->indexUrlEdit = addEdit(IDC_EDIT_INDEX, GetEffectiveIndexHtmlUrl(*st->cfg), 190, y, 450, 26);
            y += 36;

            addLabel(tr.dlgLblLanguage, 20, y + 4, 165, 20, st->font);
            st->langCombo = CreateWindowExW(0, L"COMBOBOX", L"",
                                            WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST,
                                            S(190), S(y), S(160), S(120), hwnd,
                                            reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_CMB_LANG)), nullptr, nullptr);
            SendMessageW(st->langCombo, WM_SETFONT, reinterpret_cast<WPARAM>(st->font), TRUE);
            int langCur = 0;
            for (size_t i = 0; i < kAllLanguages.size(); ++i) {
                SendMessageW(st->langCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(LanguageDisplayName(kAllLanguages[i]).c_str()));
                if (kAllLanguages[i] == st->lang) {
                    langCur = static_cast<int>(i);
                }
            }
            SendMessageW(st->langCombo, CB_SETCURSEL, langCur, 0);

            addLabel(tr.dlgLblToken, 366, y + 4, 120, 20, st->font);
            st->tokenEdit = addEdit(IDC_EDIT_TOKEN, st->cfg->githubToken, 488, y, 152, 26, ES_PASSWORD);
            y += 36;

            st->autoStartCheck = CreateWindowExW(0, L"BUTTON", tr.dlgChkAutoStart,
                                                 WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                                                 S(20), S(y), S(620), S(24), hwnd,
                                                 reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_CHK_AUTOSTART)), nullptr, nullptr);
            SendMessageW(st->autoStartCheck, WM_SETFONT, reinterpret_cast<WPARAM>(st->font), TRUE);
            SendMessageW(st->autoStartCheck, BM_SETCHECK, st->cfg->autoCheckOnStartup ? BST_CHECKED : BST_UNCHECKED, 0);
            y += 28;

            st->apiCheck = CreateWindowExW(0, L"BUTTON", tr.dlgChkApi,
                                           WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                                           S(20), S(y), S(620), S(24), hwnd,
                                           reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_CHK_API)), nullptr, nullptr);
            SendMessageW(st->apiCheck, WM_SETFONT, reinterpret_cast<WPARAM>(st->font), TRUE);
            SendMessageW(st->apiCheck, BM_SETCHECK, st->cfg->useGitHubApi ? BST_CHECKED : BST_UNCHECKED, 0);
            y += 38;

            addBtn(IDC_BTN_SAVE, tr.dlgBtnSaveStart, 370, y, 160, 32, BS_DEFPUSHBUTTON);
            addBtn(IDC_BTN_CANCEL, tr.dlgBtnCancel, 540, y, 100, 32);

            return 0;
        }

        case WM_NOTIFY: {
            if (!st) break;
            const auto* nm = reinterpret_cast<const NMHDR*>(lParam);
            if (nm && nm->idFrom == IDC_LIST_SERVERS && nm->code == NM_DBLCLK) {
                SendMessageW(hwnd, WM_COMMAND, MAKEWPARAM(IDC_BTN_SRV_EDIT, BN_CLICKED), 0);
                return 0;
            }
            break;
        }

        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLORBTN: {
            if (st) {
                HDC hdc = reinterpret_cast<HDC>(wParam);
                SetTextColor(hdc, RGB(220, 228, 240));
                SetBkColor(hdc, RGB(22, 27, 34));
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
            const auto& tr = GetStrings(st->lang);
            const int id = LOWORD(wParam);
            if (id == IDC_BTN_SRV_ADD) {
                PatchServer newSrv;
                newSrv.name = std::wstring(tr.peServerWord) + L" " + std::to_wstring(st->servers.size() + 1);
                if (ShowSingleServerEditor(hwnd, tr.srvAddTitle, st->lang, st->cfg->manifestFile, newSrv)) {
                    if (newSrv.name.empty()) {
                        newSrv.name = std::wstring(tr.peServerWord) + L" " + std::to_wstring(st->servers.size() + 1);
                    }
                    st->servers.push_back(std::move(newSrv));
                    RefreshServerListView(st, static_cast<int>(st->servers.size()) - 1);
                }
                return 0;
            }
            if (id == IDC_BTN_SRV_EDIT) {
                const int sel = GetSelectedServerIndex(st);
                if (sel < 0 || sel >= static_cast<int>(st->servers.size())) {
                    MessageBoxW(hwnd, tr.dlgMsgSelectToEdit, tr.msgTitleInfo, MB_OK | MB_ICONINFORMATION);
                    return 0;
                }
                PatchServer copy = st->servers[static_cast<size_t>(sel)];
                if (ShowSingleServerEditor(hwnd, tr.srvEditTitle, st->lang, st->cfg->manifestFile, copy)) {
                    if (copy.name.empty()) {
                        copy.name = std::wstring(tr.peServerWord) + L" " + std::to_wstring(sel + 1);
                    }
                    st->servers[static_cast<size_t>(sel)] = std::move(copy);
                    RefreshServerListView(st, sel);
                }
                return 0;
            }
            if (id == IDC_BTN_SRV_DEL) {
                const int sel = GetSelectedServerIndex(st);
                if (sel < 0 || sel >= static_cast<int>(st->servers.size())) return 0;
                if (st->servers.size() <= 1) {
                    MessageBoxW(hwnd, tr.dlgMsgNeedOneServer, tr.msgTitleWarn, MB_OK | MB_ICONWARNING);
                    return 0;
                }
                st->servers.erase(st->servers.begin() + sel);
                const int nextSel = std::min(sel, static_cast<int>(st->servers.size()) - 1);
                RefreshServerListView(st, nextSel);
                return 0;
            }
            if (id == IDC_BTN_SRV_UP) {
                const int sel = GetSelectedServerIndex(st);
                if (sel > 0 && sel < static_cast<int>(st->servers.size())) {
                    std::swap(st->servers[static_cast<size_t>(sel)], st->servers[static_cast<size_t>(sel - 1)]);
                    RefreshServerListView(st, sel - 1);
                }
                return 0;
            }
            if (id == IDC_BTN_SRV_DOWN) {
                const int sel = GetSelectedServerIndex(st);
                if (sel >= 0 && sel + 1 < static_cast<int>(st->servers.size())) {
                    std::swap(st->servers[static_cast<size_t>(sel)], st->servers[static_cast<size_t>(sel + 1)]);
                    RefreshServerListView(st, sel + 1);
                }
                return 0;
            }
            if (id == IDC_BTN_SAVE) {
                if (st->servers.empty()) {
                    MessageBoxW(hwnd, tr.dlgMsgServerRequired, tr.msgTitleWarn, MB_OK | MB_ICONWARNING);
                    return 0;
                }

                st->cfg->servers = st->servers;
                st->cfg->manifestUrl = st->servers.front().manifestUrl;
                st->cfg->downloadBaseUrl = st->servers.front().downloadBaseUrl;

                std::wstring owner, repo, tag, manifestFile;
                if (TryParseGitHubReleaseUrl(st->cfg->manifestUrl, owner, repo, tag, manifestFile)) {
                    st->cfg->githubOwner = owner;
                    st->cfg->githubRepo = repo;
                    if (!tag.empty()) st->cfg->releaseTag = tag;
                    if (!manifestFile.empty()) st->cfg->manifestFile = manifestFile;
                } else {
                    const auto slash = st->cfg->manifestUrl.find_last_of(L'/');
                    if (slash != std::wstring::npos && slash + 1 < st->cfg->manifestUrl.size()) {
                        st->cfg->manifestFile = st->cfg->manifestUrl.substr(slash + 1);
                    }
                }

                const LRESULT langIdx = SendMessageW(st->langCombo, CB_GETCURSEL, 0, 0);
                AppLanguage newLang = AppLanguage::Tr;
                if (langIdx >= 0 && static_cast<size_t>(langIdx) < kAllLanguages.size()) {
                    newLang = kAllLanguages[static_cast<size_t>(langIdx)];
                }

                std::wstring titleText = GetCtrlText(st->titleEdit);
                const std::wstring oldDefaultTitle = GetStrings(st->cfg->language).defaultWindowTitle;
                if (titleText.empty() || titleText == oldDefaultTitle) {
                    titleText = GetStrings(newLang).defaultWindowTitle;
                }

                st->cfg->language = newLang;
                st->cfg->windowTitle = titleText;
                st->cfg->indexHtmlUrl = GetCtrlText(st->indexUrlEdit);
                st->cfg->launchExe = GetCtrlText(st->exeEdit);
                st->cfg->configExe = GetCtrlText(st->cfgExeEdit);
                st->cfg->githubToken = GetCtrlText(st->tokenEdit);
                st->cfg->autoCheckOnStartup = (SendMessageW(st->autoStartCheck, BM_GETCHECK, 0, 0) == BST_CHECKED);
                st->cfg->useGitHubApi = (SendMessageW(st->apiCheck, BM_GETCHECK, 0, 0) == BST_CHECKED);
                st->saved = true;
                st->running = false;
                DestroyWindow(hwnd);
                return 0;
            }
            if (id == IDC_BTN_CANCEL) {
                st->saved = false;
                st->running = false;
                DestroyWindow(hwnd);
                return 0;
            }
            break;
        }

        case WM_CLOSE:
            if (st) {
                st->saved = false;
                st->running = false;
            }
            DestroyWindow(hwnd);
            return 0;

        case WM_DESTROY:
            if (st) {
                st->running = false;
                if (st->font) DeleteObject(st->font);
                if (st->boldFont) DeleteObject(st->boldFont);
                if (st->smallFont) DeleteObject(st->smallFont);
                if (st->bgBrush) DeleteObject(st->bgBrush);
                if (st->editBrush) DeleteObject(st->editBrush);
            }
            return 0;
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

bool ShowSingleServerEditor(HWND parentHwnd, const wchar_t* title, AppLanguage lang, const std::wstring& fallbackManifestName, PatchServer& inOutServer) {
    static bool registered = false;
    const HINSTANCE hInst = GetModuleHandleW(nullptr);
    const wchar_t* kClassName = L"CppAutoPatcherServerEditWnd";

    if (!registered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = ServerEditorWndProc;
        wc.hInstance = hInst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kClassName;
        RegisterClassExW(&wc);
        registered = true;
    }

    ServerEditorState st;
    st.server = inOutServer;
    st.lang = lang;
    st.fallbackManifestName = fallbackManifestName.empty() ? L"crclist.txt" : fallbackManifestName;

    const UINT dpi = parentHwnd ? GetDpiForWindow(parentHwnd) : 96;
    const DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU;
    const DWORD exStyle = WS_EX_DLGMODALFRAME;
    RECT clientRc = {0, 0, ScaleDpi(580, dpi), ScaleDpi(295, dpi)};
    AdjustWindowRectExForDpi(&clientRc, style, FALSE, exStyle, dpi);
    const int width = clientRc.right - clientRc.left;
    const int height = clientRc.bottom - clientRc.top;

    RECT parentRc{};
    if (!parentHwnd || !GetWindowRect(parentHwnd, &parentRc)) {
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &parentRc, 0);
    }
    const int x = parentRc.left + ((parentRc.right - parentRc.left) - width) / 2;
    const int y = parentRc.top + ((parentRc.bottom - parentRc.top) - height) / 2;

    if (parentHwnd) EnableWindow(parentHwnd, FALSE);

    HWND dlg = CreateWindowExW(exStyle, kClassName, title, style, x, y, width, height, parentHwnd, nullptr, hInst, &st);
    if (!dlg) {
        if (parentHwnd) EnableWindow(parentHwnd, TRUE);
        return false;
    }

    ShowWindow(dlg, SW_SHOW);
    UpdateWindow(dlg);

    MSG msg{};
    while (st.running && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE) {
            SendMessageW(dlg, WM_CLOSE, 0, 0);
            continue;
        }
        if (!IsDialogMessageW(dlg, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    if (parentHwnd) {
        EnableWindow(parentHwnd, TRUE);
        SetForegroundWindow(parentHwnd);
    }

    if (st.saved) {
        inOutServer = std::move(st.server);
    }
    return st.saved;
}

bool ShowSettingsDialog(HWND parentHwnd, PatcherConfig& inOutConfig) {
    static bool registered = false;
    const HINSTANCE hInst = GetModuleHandleW(nullptr);
    const wchar_t* kClassName = L"CppAutoPatcherSettingsWnd";

    if (!registered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = SettingsWndProc;
        wc.hInstance = hInst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kClassName;
        RegisterClassExW(&wc);
        registered = true;
    }

    SettingsDialogState state;
    state.cfg = &inOutConfig;
    state.parent = parentHwnd;

    const auto& tr = GetStrings(inOutConfig.language);

    const UINT dpi = parentHwnd ? GetDpiForWindow(parentHwnd) : 96;
    const DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU;
    const DWORD exStyle = WS_EX_DLGMODALFRAME;
    RECT clientRc = {0, 0, ScaleDpi(660, dpi), ScaleDpi(526, dpi)};
    AdjustWindowRectExForDpi(&clientRc, style, FALSE, exStyle, dpi);
    const int width = clientRc.right - clientRc.left;
    const int height = clientRc.bottom - clientRc.top;

    RECT parentRc{};
    if (!parentHwnd || !GetWindowRect(parentHwnd, &parentRc)) {
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &parentRc, 0);
    }
    const int x = parentRc.left + ((parentRc.right - parentRc.left) - width) / 2;
    const int y = parentRc.top + ((parentRc.bottom - parentRc.top) - height) / 2;

    if (parentHwnd) EnableWindow(parentHwnd, FALSE);

    HWND dlg = CreateWindowExW(
        exStyle,
        kClassName,
        tr.dlgTitle,
        style,
        x, y, width, height,
        parentHwnd,
        nullptr,
        hInst,
        &state);

    if (!dlg) {
        if (parentHwnd) EnableWindow(parentHwnd, TRUE);
        return false;
    }

    ShowWindow(dlg, SW_SHOW);
    UpdateWindow(dlg);

    MSG msg{};
    while (state.running && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE) {
            SendMessageW(dlg, WM_CLOSE, 0, 0);
            continue;
        }
        if (!IsDialogMessageW(dlg, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    if (parentHwnd) {
        EnableWindow(parentHwnd, TRUE);
        SetForegroundWindow(parentHwnd);
    }

    return state.saved;
}

} // namespace patcher
