#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace patcher {

struct HttpHeader {
    std::wstring name;
    std::wstring value;
};

struct HttpResponse {
    int statusCode = 0;
    std::string body;
};

using DownloadProgressCallback = std::function<void(
    std::uint64_t downloadedBytes,
    std::uint64_t totalBytes,
    double bytesPerSec)>;

class HttpClient {
public:
    HttpClient() = default;
    ~HttpClient() = default;

    bool DownloadToMemory(
        const std::wstring& url,
        const std::vector<HttpHeader>& headers,
        HttpResponse& outResponse,
        const std::atomic<bool>* cancelFlag = nullptr,
        std::wstring* outError = nullptr,
        bool bypassCache = false) const;

    bool DownloadToFile(
        const std::wstring& url,
        const std::vector<HttpHeader>& headers,
        const std::filesystem::path& destPath,
        int& outStatusCode,
        const DownloadProgressCallback& progressCb = {},
        const std::atomic<bool>* cancelFlag = nullptr,
        std::wstring* outError = nullptr,
        std::uint64_t resumeFromOffset = 0) const;
};

// Test amacli DNS fallback override'i (uretim kodunda kullanilmaz; bossa temizler).
void SetDnsFallbackOverrideForTest(const std::wstring& host, const std::wstring& resolvedIp);

// Bellek icindeki baytlari gecici dosya uzerinden hedef yola atomik olarak yazar.
bool WriteFileBytesAtomically(
    const std::filesystem::path& targetPath,
    const std::string& bytes,
    const std::wstring& tempSuffix,
    std::wstring* outError = nullptr);

} // namespace patcher
