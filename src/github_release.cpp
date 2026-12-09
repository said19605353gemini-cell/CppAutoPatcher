#include "github_release.hpp"
#include "json_mini.hpp"

#include <algorithm>
#include <cctype>

namespace patcher {

namespace {

std::wstring TrimTrailingSlash(std::wstring s) {
    while (!s.empty() && s.back() == L'/') {
        s.pop_back();
    }
    return s;
}

std::wstring ToLowerWide(std::wstring s) {
    for (wchar_t& c : s) {
        if (c >= L'A' && c <= L'Z') {
            c = c - L'A' + L'a';
        }
    }
    return s;
}

bool EqualsIgnoreCaseW(const std::wstring& a, const std::wstring& b) {
    return ToLowerWide(a) == ToLowerWide(b);
}

std::wstring ReplaceSlash(const std::wstring& s, wchar_t replacement) {
    std::wstring out = s;
    for (wchar_t& c : out) {
        if (c == L'/' || c == L'\\') {
            c = replacement;
        }
    }
    return out;
}

std::wstring BasenameOf(const std::wstring& relPath) {
    const auto pos = relPath.find_last_of(L"/\\");
    return (pos == std::wstring::npos) ? relPath : relPath.substr(pos + 1);
}

std::wstring UrlEncodeSegment(const std::wstring& w) {
    const std::string utf8 = WideToUtf8(w);
    static constexpr wchar_t kHex[] = L"0123456789ABCDEF";
    std::wstring out;
    out.reserve(utf8.size());
    for (unsigned char c : utf8) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<wchar_t>(c));
        } else {
            out.push_back(L'%');
            out.push_back(kHex[(c >> 4U) & 0x0FU]);
            out.push_back(kHex[c & 0x0FU]);
        }
    }
    return out;
}

std::wstring BuildDirectAssetUrl(const PatcherConfig& cfg, const std::wstring& assetName) {
    const std::wstring baseUrl = GetEffectiveDownloadBaseUrl(cfg);
    if (baseUrl.empty()) {
        return {};
    }
    if (assetName.find(L'/') != std::wstring::npos) {
        return baseUrl + assetName;
    }
    return baseUrl + UrlEncodeSegment(assetName);
}

bool ParseReleaseObject(const JsonValue& obj, ReleaseInfo& out) {
    if (!obj.IsObject()) {
        return false;
    }
    out.tagName = Utf8ToWide(obj.GetString("tag_name"));
    out.releaseName = Utf8ToWide(obj.GetString("name"));
    out.body = Utf8ToWide(obj.GetString("body"));
    out.assets.clear();

    const JsonValue* assetsVal = obj.Get("assets");
    if (assetsVal && assetsVal->IsArray()) {
        for (const auto& item : *assetsVal->AsArray()) {
            if (!item.IsObject()) continue;
            ReleaseAsset asset;
            asset.name = Utf8ToWide(item.GetString("name"));
            asset.downloadUrl = Utf8ToWide(item.GetString("browser_download_url"));
            asset.size = item.GetUInt64("size").value_or(0);
            if (!asset.name.empty() && !asset.downloadUrl.empty()) {
                out.assets.push_back(std::move(asset));
            }
        }
    }
    return !out.tagName.empty() || !out.assets.empty();
}

const ReleaseAsset* FindAssetByName(const ReleaseInfo& release, const std::wstring& name) {
    for (const auto& a : release.assets) {
        if (EqualsIgnoreCaseW(a.name, name)) {
            return &a;
        }
    }
    return nullptr;
}

} // namespace

std::vector<HttpHeader> BuildGitHubHeaders(const PatcherConfig& cfg, bool isApiCall) {
    std::vector<HttpHeader> headers;
    headers.push_back({L"User-Agent", L"CppAutoPatcher/1.0"});
    if (isApiCall) {
        headers.push_back({L"Accept", L"application/vnd.github+json"});
        headers.push_back({L"X-GitHub-Api-Version", L"2022-11-28"});
    } else {
        headers.push_back({L"Accept", L"application/octet-stream, */*"});
    }
    if (!cfg.githubToken.empty()) {
        headers.push_back({L"Authorization", L"Bearer " + cfg.githubToken});
    }
    return headers;
}

bool FetchReleaseInfo(
    const PatcherConfig& cfg,
    const HttpClient& http,
    ReleaseInfo& outRelease,
    const std::atomic<bool>* cancelFlag,
    const LogCallback& logCb,
    std::wstring* outError) {

    outRelease = {};
    if (!IsRepoConfigured(cfg)) {
        if (outError) *outError = L"GitHub sahip (owner) ve depo (repo) adlari ayarlanmamis.";
        return false;
    }

    if (!cfg.useGitHubApi) {
        outRelease.directFallbackMode = true;
        std::wstring parsedOwner, parsedRepo, parsedTag, parsedFile;
        if (TryParseGitHubReleaseUrl(GetEffectiveManifestUrl(cfg), parsedOwner, parsedRepo, parsedTag, parsedFile) && !parsedTag.empty()) {
            outRelease.tagName = parsedTag;
        } else {
            outRelease.tagName = cfg.releaseTag.empty() ? L"direct" : cfg.releaseTag;
        }
        return true;
    }

    const std::wstring apiBase = TrimTrailingSlash(cfg.apiBaseUrl);
    const std::wstring owner = UrlEncodeSegment(cfg.githubOwner);
    const std::wstring repo = UrlEncodeSegment(cfg.githubRepo);
    const bool wantLatest = cfg.releaseTag.empty() || EqualsIgnoreCaseW(cfg.releaseTag, L"latest");

    const std::wstring primaryUrl = wantLatest
        ? (apiBase + L"/repos/" + owner + L"/" + repo + L"/releases/latest")
        : (apiBase + L"/repos/" + owner + L"/" + repo + L"/releases/tags/" + UrlEncodeSegment(cfg.releaseTag));

    const auto headers = BuildGitHubHeaders(cfg, true);
    HttpResponse resp;
    std::wstring httpErr;

    if (!http.DownloadToMemory(primaryUrl, headers, resp, cancelFlag, &httpErr, true)) {
        if (cancelFlag && cancelFlag->load(std::memory_order_relaxed)) {
            if (outError) *outError = httpErr;
            return false;
        }
        if (logCb) {
            logCb(L"GitHub API baglanti hatasi, dogrudan indirme moduna geciliyor: " + httpErr);
        }
        outRelease.directFallbackMode = true;
        outRelease.tagName = wantLatest ? L"latest" : cfg.releaseTag;
        return true;
    }

    if (resp.statusCode == 404 && wantLatest) {
        // Sadece pre-release varsa /releases/latest 404 donebilir; /releases?per_page=5 denenir.
        const std::wstring listUrl = apiBase + L"/repos/" + owner + L"/" + repo + L"/releases?per_page=5";
        HttpResponse listResp;
        if (http.DownloadToMemory(listUrl, headers, listResp, cancelFlag, &httpErr, true) && listResp.statusCode == 200) {
            JsonValue root;
            if (ParseJson(listResp.body, root) && root.IsArray()) {
                for (const auto& relItem : *root.AsArray()) {
                    if (relItem.GetBool("draft", false)) continue;
                    if (ParseReleaseObject(relItem, outRelease)) {
                        return true;
                    }
                }
            }
        }
        if (outError) {
            *outError = L"GitHub release bulunamadi (HTTP 404). Repo ve release durumunu kontrol edin.";
        }
        return false;
    }

    if (resp.statusCode == 403 || resp.statusCode == 429) {
        if (logCb) {
            logCb(L"GitHub API limitine ulasildi (HTTP " + std::to_wstring(resp.statusCode) +
                  L"), dogrudan indirme moduna geciliyor.");
        }
        outRelease.directFallbackMode = true;
        outRelease.tagName = wantLatest ? L"latest" : cfg.releaseTag;
        return true;
    }

    if (resp.statusCode == 404) {
        if (outError) {
            *outError = L"Belirtilen GitHub release tag'i bulunamadi: " + cfg.releaseTag;
        }
        return false;
    }

    if (resp.statusCode < 200 || resp.statusCode >= 300) {
        if (logCb) {
            logCb(L"GitHub API yaniti beklenmedik (HTTP " + std::to_wstring(resp.statusCode) +
                  L"), dogrudan indirme moduna geciliyor.");
        }
        outRelease.directFallbackMode = true;
        outRelease.tagName = wantLatest ? L"latest" : cfg.releaseTag;
        return true;
    }

    JsonValue root;
    std::string jsonErr;
    if (!ParseJson(resp.body, root, &jsonErr) || !ParseReleaseObject(root, outRelease)) {
        if (outError) {
            *outError = L"GitHub API JSON verisi okunamadi: " + Utf8ToWide(jsonErr);
        }
        return false;
    }

    return true;
}

bool DownloadManifestFromRelease(
    const PatcherConfig& cfg,
    const ReleaseInfo& release,
    const HttpClient& http,
    std::string& outManifestContent,
    std::wstring& outUsedManifestName,
    const std::atomic<bool>* cancelFlag,
    const LogCallback& logCb,
    std::wstring* outError) {

    outManifestContent.clear();
    outUsedManifestName.clear();

    std::vector<std::wstring> candidateNames;
    const std::wstring primary = cfg.manifestFile.empty() ? L"crclist.txt" : cfg.manifestFile;
    candidateNames.push_back(primary);
    if (EqualsIgnoreCaseW(primary, L"crclist.txt")) {
        candidateNames.push_back(L"crclsit.txt");
    } else if (EqualsIgnoreCaseW(primary, L"crclsit.txt")) {
        candidateNames.push_back(L"crclist.txt");
    }

    const auto dlHeaders = BuildGitHubHeaders(cfg, false);

    if (!release.directFallbackMode) {
        for (const auto& name : candidateNames) {
            const ReleaseAsset* asset = FindAssetByName(release, name);
            if (!asset) continue;

            HttpResponse resp;
            std::wstring err;
            if (!http.DownloadToMemory(asset->downloadUrl, dlHeaders, resp, cancelFlag, &err, true)) {
                if (outError) *outError = L"Manifest indirilemedi (" + asset->name + L"): " + err;
                return false;
            }
            if (resp.statusCode >= 200 && resp.statusCode < 300) {
                outManifestContent = std::move(resp.body);
                outUsedManifestName = asset->name;
                return true;
            }
            if (outError) {
                *outError = L"Manifest indirme HTTP hatasi (" + asset->name + L"): " + std::to_wstring(resp.statusCode);
            }
            return false;
        }

        if (outError) {
            *outError = L"Release icinde manifest dosyasi bulunamadi (" + primary + L").";
        }
        return false;
    }

    // Dogrudan URL modu (GitHub API olmadan / fallback)
    std::vector<std::wstring> candidateUrls;
    const std::wstring primaryUrl = GetEffectiveManifestUrl(cfg);
    if (!primaryUrl.empty()) {
        candidateUrls.push_back(primaryUrl);
        // crclist.txt <-> crclsit.txt olasi yazim farki icin otomatik yedek URL
        auto endsWithCI = [](const std::wstring& s, const std::wstring& suffix) {
            return s.size() >= suffix.size() &&
                   EqualsIgnoreCaseW(s.substr(s.size() - suffix.size()), suffix);
        };
        if (endsWithCI(primaryUrl, L"/crclist.txt")) {
            candidateUrls.push_back(primaryUrl.substr(0, primaryUrl.size() - 11) + L"crclsit.txt");
        } else if (endsWithCI(primaryUrl, L"/crclsit.txt")) {
            candidateUrls.push_back(primaryUrl.substr(0, primaryUrl.size() - 11) + L"crclist.txt");
        }
    }

    std::wstring primaryErr;
    std::wstring lastErr;
    bool primaryTransportFailed = false;

    auto tryCandidate = [&](size_t idx, bool& outTransportOk, int& outStatus, std::wstring& outStepErr) -> bool {
        outTransportOk = false;
        outStatus = 0;
        outStepErr.clear();

        const auto& url = candidateUrls[idx];
        if (logCb) {
            logCb(L"Manifest indiriliyor: " + url);
        }
        HttpResponse resp;
        std::wstring err;
        if (!http.DownloadToMemory(url, dlHeaders, resp, cancelFlag, &err, true)) {
            outStepErr = err;
            return false;
        }
        outTransportOk = true;
        outStatus = resp.statusCode;
        if (resp.statusCode >= 200 && resp.statusCode < 300) {
            outManifestContent = std::move(resp.body);
            const auto slash = url.find_last_of(L'/');
            outUsedManifestName = (slash == std::wstring::npos) ? url : url.substr(slash + 1);
            return true;
        }
        outStepErr = L"HTTP " + std::to_wstring(resp.statusCode) + L" (" + url + L")";
        return false;
    };

    for (size_t i = 0; i < candidateUrls.size(); ++i) {
        bool transportOk = false;
        int statusCode = 0;
        std::wstring stepErr;
        if (tryCandidate(i, transportOk, statusCode, stepErr)) {
            return true;
        }
        if (cancelFlag && cancelFlag->load(std::memory_order_relaxed)) {
            if (outError) *outError = stepErr;
            return false;
        }
        if (!transportOk) {
            if (i == 0) {
                primaryTransportFailed = true;
                primaryErr = stepErr;
            }
            lastErr = stepErr;
            continue;
        }

        if (i == 0) {
            primaryErr = stepErr;
            lastErr = stepErr;
        } else {
            if (statusCode != 404 || primaryErr.empty()) {
                lastErr = stepErr;
            }
            // Yedek aday sunucuya ulastiysa (orn. 404 donduyse) asil manifesti bir kez daha dene
            if (primaryTransportFailed && !candidateUrls.empty()) {
                primaryTransportFailed = false;
                bool retryTransportOk = false;
                int retryStatus = 0;
                std::wstring retryErr;
                if (tryCandidate(0, retryTransportOk, retryStatus, retryErr)) {
                    return true;
                }
                if (cancelFlag && cancelFlag->load(std::memory_order_relaxed)) {
                    if (outError) *outError = retryErr;
                    return false;
                }
                if (!retryErr.empty()) {
                    primaryErr = retryErr;
                    if (retryTransportOk && retryStatus != 404) {
                        lastErr = retryErr;
                    }
                }
            }
        }
    }

    const std::wstring finalErr = !primaryErr.empty() && lastErr.empty() ? primaryErr : (!primaryErr.empty() && lastErr.find(L"HTTP 404") != std::wstring::npos && primaryErr.find(L"HTTP 404") == std::wstring::npos ? primaryErr : lastErr);
    if (outError) {
        *outError = L"Manifest dosyasi indirilemedi: " + finalErr;
    }
    return false;
}

std::vector<DownloadCandidate> ResolveAssetDownloadCandidates(
    const PatcherConfig& cfg,
    const ReleaseInfo& release,
    const ManifestEntry& entry) {

    std::vector<DownloadCandidate> candidates;

    auto addUniqueUrl = [&](const std::wstring& url, const std::wstring& name, std::optional<std::uint64_t> size) {
        for (const auto& existing : candidates) {
            if (existing.url == url) return;
        }
        candidates.push_back({url, name, size});
    };

    if (!entry.assetHint.empty() &&
        (entry.assetHint.rfind(L"http://", 0) == 0 || entry.assetHint.rfind(L"https://", 0) == 0)) {
        addUniqueUrl(entry.assetHint, BasenameOf(entry.relativePath), entry.expectedSize);
        return candidates;
    }

    std::vector<std::wstring> namePatterns;
    if (!entry.assetHint.empty()) {
        namePatterns.push_back(entry.assetHint);
    }
    if (entry.relativePath.find(L'/') != std::wstring::npos) {
        // GitHub Release uzerinde "pack/root.pack" genelde duz "root.pack" adiyla yuklenir
        namePatterns.push_back(BasenameOf(entry.relativePath));
        namePatterns.push_back(ReplaceSlash(entry.relativePath, L'_'));
        namePatterns.push_back(ReplaceSlash(entry.relativePath, L'.'));
        namePatterns.push_back(ReplaceSlash(entry.relativePath, L'-'));
        namePatterns.push_back(entry.relativePath);
    } else {
        namePatterns.push_back(entry.relativePath);
    }

    if (!release.directFallbackMode) {
        for (const auto& pat : namePatterns) {
            if (const ReleaseAsset* asset = FindAssetByName(release, pat)) {
                addUniqueUrl(asset->downloadUrl, asset->name, asset->size > 0 ? std::optional<std::uint64_t>(asset->size) : entry.expectedSize);
            }
        }
        return candidates;
    }

    for (const auto& pat : namePatterns) {
        const std::wstring url = BuildDirectAssetUrl(cfg, pat);
        if (!url.empty()) {
            addUniqueUrl(url, pat, entry.expectedSize);
        }
    }

    return candidates;
}

} // namespace patcher
