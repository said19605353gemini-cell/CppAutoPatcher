#pragma once

#include <windows.h>

#include <filesystem>
#include <memory>
#include <string>

namespace patcher {

// Gömülü Microsoft Edge WebView2 ile dizine indirilen index.html sayfasini gosteren panel.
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
    void NavigateToFile(const std::filesystem::path& localHtmlPath);
    void Shutdown();

    bool IsRuntimeAvailable() const;
    bool IsReady() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace patcher
