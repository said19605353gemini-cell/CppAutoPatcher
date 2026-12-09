#pragma once

#include <windows.h>

#include <memory>
#include <string>

namespace patcher {

// Gömülü Microsoft Edge WebView2 ile uzak index.html sayfasini gosteren panel.
class NewsWebView {
public:
    NewsWebView();
    ~NewsWebView();

    NewsWebView(const NewsWebView&) = delete;
    NewsWebView& operator=(const NewsWebView&) = delete;

    bool Initialize(HWND parentHwnd, const RECT& initialBounds);
    void SetBounds(const RECT& bounds);
    void SetVisible(bool visible);
    void SetHtmlContent(const std::wstring& html);
    void Shutdown();

    bool IsRuntimeAvailable() const;
    bool IsReady() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace patcher
