#include "news_webview.hpp"

#include <shellapi.h>
#include <shlobj.h>

#ifdef PATCHER_HAS_WEBVIEW2
#include <wrl.h>
#include <WebView2.h>
#endif

namespace patcher {

struct NewsWebView::Impl {
    HWND parentHwnd = nullptr;
    RECT bounds{};
    bool visible = true;
    bool runtimeAvailable = false;
    bool ready = false;
    std::wstring pendingHtml;
    std::shared_ptr<bool> alive = std::make_shared<bool>(true);

#ifdef PATCHER_HAS_WEBVIEW2
    Microsoft::WRL::ComPtr<ICoreWebView2Controller> controller;
    Microsoft::WRL::ComPtr<ICoreWebView2> webview;
    EventRegistrationToken navStartingToken{};
    bool hasNavToken = false;
#endif
};

namespace {

#ifdef PATCHER_HAS_WEBVIEW2
std::wstring GetWebViewUserDataFolder() {
    PWSTR localAppData = nullptr;
    std::wstring dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &localAppData)) && localAppData) {
        dir = std::wstring(localAppData) + L"\\CppAutoPatcher\\WebView2";
        CoTaskMemFree(localAppData);
    }
    return dir;
}

bool StartsWithIgnoreCaseW(const std::wstring& s, const std::wstring& prefix) {
    if (s.size() < prefix.size()) return false;
    for (size_t i = 0; i < prefix.size(); ++i) {
        wchar_t a = s[i];
        wchar_t b = prefix[i];
        if (a >= L'A' && a <= L'Z') a = a - L'A' + L'a';
        if (b >= L'A' && b <= L'Z') b = b - L'A' + L'a';
        if (a != b) return false;
    }
    return true;
}
#endif

} // namespace

NewsWebView::NewsWebView() : impl_(std::make_unique<Impl>()) {}

NewsWebView::~NewsWebView() {
    Shutdown();
}

bool NewsWebView::Initialize(HWND parentHwnd, const RECT& initialBounds) {
    impl_->parentHwnd = parentHwnd;
    impl_->bounds = initialBounds;

#ifndef PATCHER_HAS_WEBVIEW2
    return false;
#else
    const std::wstring userDataFolder = GetWebViewUserDataFolder();
    Impl* rawImpl = impl_.get();
    std::shared_ptr<bool> alive = impl_->alive;

    const HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(
        nullptr,
        userDataFolder.empty() ? nullptr : userDataFolder.c_str(),
        nullptr,
        Microsoft::WRL::Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
            [rawImpl, alive](HRESULT envResult, ICoreWebView2Environment* env) -> HRESULT {
                if (!*alive || FAILED(envResult) || !env) {
                    return S_OK;
                }
                env->CreateCoreWebView2Controller(
                    rawImpl->parentHwnd,
                    Microsoft::WRL::Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                        [rawImpl, alive](HRESULT ctrlResult, ICoreWebView2Controller* controller) -> HRESULT {
                            if (!*alive || FAILED(ctrlResult) || !controller) {
                                return S_OK;
                            }

                            rawImpl->controller = controller;
                            controller->get_CoreWebView2(&rawImpl->webview);
                            rawImpl->runtimeAvailable = (rawImpl->webview != nullptr);
                            rawImpl->ready = rawImpl->runtimeAvailable;

                            Microsoft::WRL::ComPtr<ICoreWebView2Controller2> ctrl2;
                            if (SUCCEEDED(controller->QueryInterface(IID_PPV_ARGS(&ctrl2))) && ctrl2) {
                                const COREWEBVIEW2_COLOR bg{255, 10, 14, 20}; // #0A0E14
                                ctrl2->put_DefaultBackgroundColor(bg);
                            }

                            if (rawImpl->webview) {
                                Microsoft::WRL::ComPtr<ICoreWebView2Settings> settings;
                                if (SUCCEEDED(rawImpl->webview->get_Settings(&settings)) && settings) {
                                    settings->put_AreDefaultContextMenusEnabled(FALSE);
                                    settings->put_AreDevToolsEnabled(FALSE);
                                    settings->put_IsStatusBarEnabled(FALSE);
                                    settings->put_IsZoomControlEnabled(FALSE);
                                }

                                // index.html icindeki kullanici tiklamali dis baglantilari varsayilan tarayicida ac
                                rawImpl->webview->add_NavigationStarting(
                                    Microsoft::WRL::Callback<ICoreWebView2NavigationStartingEventHandler>(
                                        [](ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs* args) -> HRESULT {
                                            if (!args) return S_OK;
                                            BOOL isUserInitiated = FALSE;
                                            args->get_IsUserInitiated(&isUserInitiated);
                                            if (!isUserInitiated) {
                                                return S_OK;
                                            }
                                            LPWSTR rawUri = nullptr;
                                            if (SUCCEEDED(args->get_Uri(&rawUri)) && rawUri) {
                                                const std::wstring uri(rawUri);
                                                CoTaskMemFree(rawUri);
                                                if (StartsWithIgnoreCaseW(uri, L"http://") ||
                                                    StartsWithIgnoreCaseW(uri, L"https://")) {
                                                    args->put_Cancel(TRUE);
                                                    ShellExecuteW(nullptr, L"open", uri.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                                                }
                                            }
                                            return S_OK;
                                        }).Get(),
                                    &rawImpl->navStartingToken);
                                rawImpl->hasNavToken = true;
                            }

                            controller->put_Bounds(rawImpl->bounds);
                            controller->put_IsVisible(rawImpl->visible ? TRUE : FALSE);

                            if (rawImpl->webview && !rawImpl->pendingHtml.empty()) {
                                rawImpl->webview->NavigateToString(rawImpl->pendingHtml.c_str());
                            }
                            return S_OK;
                        }).Get());
                return S_OK;
            }).Get());

    impl_->runtimeAvailable = SUCCEEDED(hr);
    return impl_->runtimeAvailable;
#endif
}

void NewsWebView::SetBounds(const RECT& bounds) {
    impl_->bounds = bounds;
#ifdef PATCHER_HAS_WEBVIEW2
    if (impl_->controller) {
        impl_->controller->put_Bounds(bounds);
    }
#endif
}

void NewsWebView::SetVisible(bool visible) {
    impl_->visible = visible;
#ifdef PATCHER_HAS_WEBVIEW2
    if (impl_->controller) {
        impl_->controller->put_IsVisible(visible ? TRUE : FALSE);
    }
#endif
}

void NewsWebView::SetHtmlContent(const std::wstring& html) {
    impl_->pendingHtml = html;
#ifdef PATCHER_HAS_WEBVIEW2
    if (impl_->webview && !html.empty()) {
        impl_->webview->NavigateToString(html.c_str());
    }
#endif
}

void NewsWebView::Shutdown() {
    if (!impl_) return;
    *impl_->alive = false;
#ifdef PATCHER_HAS_WEBVIEW2
    if (impl_->webview && impl_->hasNavToken) {
        impl_->webview->remove_NavigationStarting(impl_->navStartingToken);
        impl_->hasNavToken = false;
    }
    if (impl_->controller) {
        impl_->controller->Close();
        impl_->controller.Reset();
    }
    impl_->webview.Reset();
#endif
    impl_->ready = false;
}

bool NewsWebView::IsRuntimeAvailable() const {
    return impl_ && impl_->runtimeAvailable;
}

bool NewsWebView::IsReady() const {
    return impl_ && impl_->ready;
}

} // namespace patcher
