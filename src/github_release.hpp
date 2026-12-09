#pragma once

#include "config.hpp"
#include "http_client.hpp"
#include "manifest.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace patcher {

struct ReleaseAsset {
    std::wstring name;
    std::wstring downloadUrl;
    std::uint64_t size = 0;
};

struct ReleaseInfo {
    std::wstring tagName;
    std::wstring releaseName;
    std::wstring body;
    bool directFallbackMode = false;
    std::vector<ReleaseAsset> assets;
};

struct DownloadCandidate {
    std::wstring url;
    std::wstring displayAssetName;
    std::optional<std::uint64_t> knownSize;
};

using LogCallback = std::function<void(const std::wstring&)>;

// GitHub Release bilgisini alir (API modu; rate limit olursa direkt release URL moduna duser).
bool FetchReleaseInfo(
    const PatcherConfig& cfg,
    const HttpClient& http,
    ReleaseInfo& outRelease,
    const std::atomic<bool>* cancelFlag = nullptr,
    const LogCallback& logCb = {},
    std::wstring* outError = nullptr);

// Release icinden crclist.txt (veya crclsit.txt) dosyasini indirir.
bool DownloadManifestFromRelease(
    const PatcherConfig& cfg,
    const ReleaseInfo& release,
    const HttpClient& http,
    std::string& outManifestContent,
    std::wstring& outUsedManifestName,
    const std::atomic<bool>* cancelFlag = nullptr,
    const LogCallback& logCb = {},
    std::wstring* outError = nullptr);

// Manifest satirindaki goreli yol icin GitHub Release asset indirme adaylarini sirali uretir.
std::vector<DownloadCandidate> ResolveAssetDownloadCandidates(
    const PatcherConfig& cfg,
    const ReleaseInfo& release,
    const ManifestEntry& entry);

// GitHub istekleri icin uygun basliklari dondurur (API veya indirme icin).
std::vector<HttpHeader> BuildGitHubHeaders(const PatcherConfig& cfg, bool isApiCall);

} // namespace patcher
