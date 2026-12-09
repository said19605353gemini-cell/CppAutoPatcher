#include "patch_engine.hpp"
#include "diag_logger.hpp"
#include "github_release.hpp"
#include "hash_utils.hpp"
#include "http_client.hpp"
#include "manifest.hpp"

#include <windows.h>

#include <algorithm>
#include <sstream>
#include <vector>

namespace patcher {

namespace {

struct QueuedDownload {
    ManifestEntry entry;
    std::wstring reason;
    std::uint64_t estimatedBytes = 0;
};

std::filesystem::path BuildLocalTargetPath(const std::filesystem::path& baseDir, const std::wstring& relNormalized) {
    std::filesystem::path p = baseDir;
    size_t start = 0;
    while (start < relNormalized.size()) {
        const size_t slash = relNormalized.find(L'/', start);
        const std::wstring seg = (slash == std::wstring::npos)
            ? relNormalized.substr(start)
            : relNormalized.substr(start, slash - start);
        p /= seg;
        if (slash == std::wstring::npos) break;
        start = slash + 1;
    }
    return p;
}

bool PathsEquivalentInsensitive(const std::filesystem::path& a, const std::filesystem::path& b) {
    if (a.empty() || b.empty()) return false;
    std::error_code ec;
    if (std::filesystem::exists(a, ec) && std::filesystem::exists(b, ec)) {
        if (std::filesystem::equivalent(a, b, ec)) {
            return true;
        }
    }
    auto sa = a.lexically_normal().wstring();
    auto sb = b.lexically_normal().wstring();
    auto toLower = [](std::wstring& s) {
        for (wchar_t& c : s) {
            if (c >= L'A' && c <= L'Z') c = c - L'A' + L'a';
        }
    };
    toLower(sa);
    toLower(sb);
    return sa == sb;
}

bool ReplaceFileAtomically(
    const std::filesystem::path& tempFile,
    const std::filesystem::path& targetFile,
    const std::filesystem::path& selfExePath,
    std::wstring& outError) {

    std::error_code ec;
    if (targetFile.has_parent_path()) {
        std::filesystem::create_directories(targetFile.parent_path(), ec);
        if (ec) {
            outError = L"Klasör oluşturulamadı: " + targetFile.parent_path().wstring();
            return false;
        }
    }

    if (!selfExePath.empty() && PathsEquivalentInsensitive(targetFile, selfExePath) && std::filesystem::exists(targetFile, ec)) {
        const std::filesystem::path oldPath = std::filesystem::path(targetFile.wstring() + L".old");
        DeleteFileW(oldPath.c_str());
        if (!MoveFileExW(targetFile.c_str(), oldPath.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            outError = L"Çalışan uygulama dosyası yeniden adlandırılamadı (kod " + std::to_wstring(GetLastError()) + L").";
            return false;
        }
    } else {
        // Eski dosyayi salt-okunur ozelligini temizleyerek sil, yerine dogrulanmis yeni dosyayi koy
        const DWORD attrs = GetFileAttributesW(targetFile.c_str());
        if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
            if (attrs & FILE_ATTRIBUTE_READONLY) {
                SetFileAttributesW(targetFile.c_str(), attrs & ~FILE_ATTRIBUTE_READONLY);
            }
            if (!DeleteFileW(targetFile.c_str())) {
                outError = L"Eski dosya silinemedi (kod " + std::to_wstring(GetLastError()) + L"). Dosya kullanımda olabilir.";
                return false;
            }
        }
    }

    if (!MoveFileExW(tempFile.c_str(), targetFile.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        outError = L"Dosya yerine taşınamadı (kod " + std::to_wstring(GetLastError()) + L"). Dosya kullanımda olabilir.";
        return false;
    }
    return true;
}

std::wstring FormatBytesSimple(std::uint64_t bytes) {
    const double b = static_cast<double>(bytes);
    wchar_t buf[64]{};
    if (bytes >= 1024ULL * 1024ULL * 1024ULL) {
        swprintf_s(buf, L"%.2f GB", b / (1024.0 * 1024.0 * 1024.0));
    } else if (bytes >= 1024ULL * 1024ULL) {
        swprintf_s(buf, L"%.2f MB", b / (1024.0 * 1024.0));
    } else if (bytes >= 1024ULL) {
        swprintf_s(buf, L"%.1f KB", b / 1024.0);
    } else {
        swprintf_s(buf, L"%llu B", bytes);
    }
    return buf;
}

std::wstring ServerLabel(size_t idx, const PatchServer& srv, const UiStrings& tr) {
    return std::wstring(tr.peServerWord) + L" " + std::to_wstring(idx + 1) + (srv.name.empty() ? L"" : (L" (" + srv.name + L")"));
}

void DeleteLocalFileForce(const std::filesystem::path& p) {
    if (p.empty()) return;
    const DWORD attrs = GetFileAttributesW(p.c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        if (attrs & FILE_ATTRIBUTE_READONLY) {
            SetFileAttributesW(p.c_str(), attrs & ~FILE_ATTRIBUTE_READONLY);
        }
        if (DeleteFileW(p.c_str())) {
            DiagLog(DiagLevel::Info, L"CLEAN", L"Silindi: " + p.wstring());
        } else {
            DiagLog(DiagLevel::Warn, L"CLEAN", L"Silinemedi: " + p.wstring() + L" err=" + std::to_wstring(GetLastError()));
        }
    }
}

std::wstring SanitizeSingleManifestName(const std::wstring& rawName) {
    std::wstring clean = rawName;
    const auto q = clean.find_first_of(L"?#");
    if (q != std::wstring::npos) {
        clean.erase(q);
    }
    const auto slash = clean.find_last_of(L"/\\");
    if (slash != std::wstring::npos) {
        clean = clean.substr(slash + 1);
    }
    std::wstring validated;
    if (clean.empty() || !NormalizeAndValidateRelativePath(clean, validated) || validated.find(L'/') != std::wstring::npos) {
        return {};
    }
    return validated;
}

} // namespace

void CleanupLeftoverSelfUpdateFiles(const std::filesystem::path& exePath) {
    if (exePath.empty()) return;
    const std::filesystem::path oldPath = std::filesystem::path(exePath.wstring() + L".old");
    DeleteLocalFileForce(oldPath);
}

void CleanupLocalManifestAndIndex(
    const std::filesystem::path& baseDir,
    const PatcherConfig& cfg,
    bool includeIndexHtml) {

    if (baseDir.empty()) return;

    std::vector<std::wstring> manifestNames = {L"crclist.txt", L"crclsit.txt"};
    auto addUniqueName = [&](const std::wstring& raw) {
        const std::wstring clean = SanitizeSingleManifestName(raw);
        if (clean.empty()) return;
        for (const auto& existing : manifestNames) {
            if (_wcsicmp(existing.c_str(), clean.c_str()) == 0) return;
        }
        manifestNames.push_back(clean);
    };

    addUniqueName(cfg.manifestFile);
    addUniqueName(GetEffectiveManifestUrl(cfg));
    for (const auto& s : cfg.servers) {
        addUniqueName(s.manifestFile);
        addUniqueName(s.manifestUrl);
    }

    for (const auto& m : manifestNames) {
        const auto p = baseDir / m;
        DeleteLocalFileForce(p);
        DeleteLocalFileForce(std::filesystem::path(p.wstring() + L".patchtmp"));
    }

    if (includeIndexHtml) {
        std::vector<std::wstring> htmlNames = {L"index.html"};
        auto addUniqueHtml = [&](const std::wstring& raw) {
            const std::wstring clean = SanitizeSingleManifestName(raw);
            if (clean.empty()) return;
            for (const auto& existing : htmlNames) {
                if (_wcsicmp(existing.c_str(), clean.c_str()) == 0) return;
            }
            htmlNames.push_back(clean);
        };
        addUniqueHtml(cfg.indexFile);
        addUniqueHtml(GetEffectiveIndexHtmlUrl(cfg));
        for (const auto& s : cfg.servers) {
            addUniqueHtml(s.indexFile);
        }
        for (const auto& h : htmlNames) {
            const auto idxPath = baseDir / h;
            DeleteLocalFileForce(idxPath);
            DeleteLocalFileForce(std::filesystem::path(idxPath.wstring() + L".newstmp"));
            DeleteLocalFileForce(std::filesystem::path(idxPath.wstring() + L".patchtmp"));
        }
    }
}

bool RunPatchCycle(
    const PatcherConfig& cfg,
    const std::filesystem::path& targetDir,
    const PatchCallbacks& callbacks,
    const std::atomic<bool>& cancelFlag) {

    auto emitLog = [&](LogSeverity sev, const std::wstring& msg) {
        DiagLevel dl = DiagLevel::Info;
        if (sev == LogSeverity::Success) dl = DiagLevel::Ok;
        else if (sev == LogSeverity::Warning) dl = DiagLevel::Warn;
        else if (sev == LogSeverity::Error) dl = DiagLevel::Error;
        DiagLog(dl, L"PATCH", msg);
        if (callbacks.onLog) callbacks.onLog(sev, msg);
    };
    auto emitState = [&](const PatchProgressState& st) {
        if (callbacks.onProgress) callbacks.onProgress(st);
    };
    auto finishWith = [&](bool ok, PatchPhase phase, const std::wstring& headline, const std::wstring& summary, PatchProgressState& st) {
        st.phase = phase;
        st.statusHeadline = headline;
        st.speedBytesPerSec = 0.0;
        emitState(st);
        if (callbacks.onFinished) callbacks.onFinished(ok, summary);
        return ok;
    };

    const auto& tr = GetStrings(cfg.language);

    PatchProgressState state;
    state.phase = PatchPhase::FetchingManifest;
    state.statusHeadline = tr.peConnecting;
    emitState(state);

    const auto servers = GetEffectiveServers(cfg);
    if (servers.empty()) {
        emitLog(LogSeverity::Error, tr.peConfigMissing);
        return finishWith(false, PatchPhase::Failed, tr.peManifestFailedHeadline, tr.peConfigMissingSummary, state);
    }

    emitLog(LogSeverity::Info, std::wstring(tr.peTargetDir) + targetDir.wstring());
    emitLog(LogSeverity::Info, std::wstring(tr.peServerCount) + std::to_wstring(servers.size()));

    const bool handleIndex = static_cast<bool>(callbacks.onIndexUpdated);

    // Ilk basta bir sey yapmadan dizindeki eski crclist.txt / crclsit.txt / index.html dosyalarini sil
    CleanupLocalManifestAndIndex(targetDir, cfg, handleIndex);

    HttpClient http;
    std::vector<ReleaseInfo> serverReleases(servers.size());
    std::vector<bool> serverReleaseReady(servers.size(), false);

    std::vector<ManifestEntry> entries;
    const auto serverOrderInit = GetOrderedServerIndices(cfg);
    std::size_t activeServerIdx = serverOrderInit.empty() ? 0 : serverOrderInit.front();
    state.activeServerIndex = activeServerIdx;
    bool gotValidManifest = false;
    bool manifestParseFailed = false;
    std::wstring lastManifestErr;

    // Adim 1: crclist.txt dosyasini secili sunucudan indir ve dizine kaydet
    for (const std::size_t s : serverOrderInit) {
        if (cancelFlag.load(std::memory_order_relaxed)) {
            emitLog(LogSeverity::Warning, tr.peCancelledLog);
            return finishWith(false, PatchPhase::Cancelled, tr.cancelled, tr.peCancelledSummary, state);
        }

        const auto srvCfg = MakeServerConfig(cfg, servers[s]);
        const std::wstring srvTag = L"[" + ServerLabel(s, servers[s], tr) + L"] ";
        state.activeServerIndex = s;
        state.statusHeadline = std::wstring(tr.peFetchingManifestFrom) + L" (" + ServerLabel(s, servers[s], tr) + L")...";
        emitState(state);

        emitLog(LogSeverity::Info, srvTag + tr.peManifestUrlLog + GetEffectiveManifestUrl(srvCfg));

        ReleaseInfo rel;
        std::wstring err;
        if (!FetchReleaseInfo(srvCfg, http, rel, &cancelFlag, [&](const std::wstring& m) {
            emitLog(LogSeverity::Warning, srvTag + m);
        }, &err)) {
            if (cancelFlag.load(std::memory_order_relaxed)) {
                return finishWith(false, PatchPhase::Cancelled, tr.cancelled, tr.peCancelledSummary, state);
            }
            manifestParseFailed = false;
            lastManifestErr = err;
            emitLog(LogSeverity::Warning, srvTag + tr.peUnreachable + err);
            continue;
        }

        std::string manifestContent;
        std::wstring usedManifestName;
        if (!DownloadManifestFromRelease(srvCfg, rel, http, manifestContent, usedManifestName, &cancelFlag, [&](const std::wstring& m) {
            emitLog(LogSeverity::Info, srvTag + m);
        }, &err)) {
            if (cancelFlag.load(std::memory_order_relaxed)) {
                return finishWith(false, PatchPhase::Cancelled, tr.cancelled, tr.peCancelledSummary, state);
            }
            manifestParseFailed = false;
            lastManifestErr = err;
            emitLog(LogSeverity::Warning, srvTag + tr.peManifestFail + err);
            continue;
        }

        std::vector<ManifestEntry> parsedEntries;
        std::vector<std::wstring> warnings;
        if (!ParseManifest(manifestContent, parsedEntries, warnings, err)) {
            manifestParseFailed = true;
            lastManifestErr = err;
            std::wstring preview = Utf8ToWide(manifestContent.substr(0, std::min<size_t>(manifestContent.size(), 180)));
            for (wchar_t& c : preview) {
                if (c == L'\r' || c == L'\n' || c == L'\t') c = L' ';
            }
            DiagLog(DiagLevel::Error, L"MANIFEST", L"Parse failed bytes=" + std::to_wstring(manifestContent.size()) + L" err=" + err + L" preview=[" + preview + L"]");
            emitLog(LogSeverity::Warning, srvTag + tr.peManifestParseFail + err);
            continue;
        }
        for (const auto& w : warnings) {
            emitLog(LogSeverity::Warning, w);
        }

        const std::wstring cleanName = SanitizeSingleManifestName(usedManifestName);
        const std::wstring localManifestName = cleanName.empty() ? L"crclist.txt" : cleanName;
        std::wstring saveErr;
        if (!WriteFileBytesAtomically(targetDir / localManifestName, manifestContent, L".patchtmp", &saveErr)) {
            emitLog(LogSeverity::Warning, srvTag + localManifestName + L": " + saveErr);
        }

        serverReleases[s] = std::move(rel);
        serverReleaseReady[s] = true;
        entries = std::move(parsedEntries);
        activeServerIdx = s;
        gotValidManifest = true;

        state.releaseTag = serverReleases[s].tagName.empty() ? srvCfg.releaseTag : serverReleases[s].tagName;
        state.releaseNotes = serverReleases[s].body;
        emitLog(LogSeverity::Success, srvTag + tr.peManifestSuccess + usedManifestName + L" (" + FormatBytesSimple(manifestContent.size()) + L")");
        break;
    }

    // Adim 2: index.html (veya ayarlanan HTML dosyasi) indir -> dizine kaydet -> arayuzu guncelle
    bool indexReadyOnDisk = false;
    std::wstring stage0IndexErr;
    const std::wstring cfgIdxClean = SanitizeSingleManifestName(cfg.indexFile);
    std::wstring targetIndexFileName = cfgIdxClean.empty() ? L"index.html" : cfgIdxClean;
    if (handleIndex) {
        state.phase = PatchPhase::FetchingManifest;
        state.statusHeadline = tr.newsLoadingTitle;
        emitState(state);

        const auto indexUrls = GetIndexHtmlCandidateUrls(cfg);
        const auto idxHeaders = BuildGitHubHeaders(cfg, false);
        std::string htmlRaw;
        std::wstring usedIndexUrl;
        std::wstring primaryErr;
        std::wstring lastErr;
        bool fetched = false;

        for (size_t i = 0; i < indexUrls.size(); ++i) {
            if (cancelFlag.load(std::memory_order_relaxed)) {
                emitLog(LogSeverity::Warning, tr.peCancelledLog);
                return finishWith(false, PatchPhase::Cancelled, tr.cancelled, tr.peCancelledSummary, state);
            }
            const auto& url = indexUrls[i];
            emitLog(LogSeverity::Info, L"index.html: " + url);
            HttpResponse resp;
            std::wstring err;
            if (http.DownloadToMemory(url, idxHeaders, resp, &cancelFlag, &err, true)) {
                if (resp.statusCode >= 200 && resp.statusCode < 300 && !resp.body.empty()) {
                    htmlRaw = std::move(resp.body);
                    usedIndexUrl = url;
                    fetched = true;
                    break;
                }
                const std::wstring httpErr = L"HTTP " + std::to_wstring(resp.statusCode) + L" (" + url + L")";
                if (i == 0) primaryErr = httpErr;
                if (i == 0 || resp.statusCode != 404 || primaryErr.empty()) {
                    lastErr = httpErr;
                }
            } else {
                if (cancelFlag.load(std::memory_order_relaxed)) {
                    emitLog(LogSeverity::Warning, tr.peCancelledLog);
                    return finishWith(false, PatchPhase::Cancelled, tr.cancelled, tr.peCancelledSummary, state);
                }
                const std::wstring connErr = err + L" (" + url + L")";
                if (i == 0) primaryErr = connErr;
                lastErr = connErr;
            }
        }
        if (!fetched && !primaryErr.empty() && lastErr.find(L"HTTP 404") != std::wstring::npos &&
            primaryErr.find(L"HTTP 404") == std::wstring::npos) {
            lastErr = primaryErr;
        }

        if (fetched && !htmlRaw.empty()) {
            const std::wstring urlFileName = SanitizeSingleManifestName(usedIndexUrl);
            if (!urlFileName.empty()) {
                targetIndexFileName = urlFileName;
            }
            const auto localIndexPath = targetDir / targetIndexFileName;
            std::wstring saveErr;
            if (WriteFileBytesAtomically(localIndexPath, htmlRaw, L".newstmp", &saveErr)) {
                indexReadyOnDisk = true;
                emitLog(LogSeverity::Success, targetIndexFileName + L" -> " + usedIndexUrl + L" (" + FormatBytesSimple(htmlRaw.size()) + L")");
                callbacks.onIndexUpdated(true, localIndexPath, {});
            } else {
                stage0IndexErr = saveErr;
                emitLog(LogSeverity::Warning, targetIndexFileName + L": " + saveErr);
            }
        } else {
            stage0IndexErr = lastErr;
            if (!stage0IndexErr.empty()) {
                emitLog(LogSeverity::Warning, targetIndexFileName + L": " + stage0IndexErr);
            }
        }
    }

    if (!gotValidManifest) {
        if (handleIndex && !indexReadyOnDisk) {
            callbacks.onIndexUpdated(false, {}, stage0IndexErr);
        }
        std::wstring shortDetail = lastManifestErr;
        const std::wstring dupPrefix = L"Manifest dosyasi indirilemedi: ";
        if (shortDetail.rfind(dupPrefix, 0) == 0) {
            shortDetail.erase(0, dupPrefix.size());
        }
        const std::wstring headline = manifestParseFailed
            ? (std::wstring(tr.peManifestParseFail) + shortDetail)
            : (shortDetail.empty() ? std::wstring(tr.peManifestFailedHeadline) : (std::wstring(tr.peManifestFailedHeadline) + L": " + shortDetail));
        emitLog(LogSeverity::Error, std::wstring(tr.peAllServersFailed) + lastManifestErr);
        return finishWith(false, PatchPhase::Failed, headline, lastManifestErr, state);
    }

    if (handleIndex && !indexReadyOnDisk) {
        bool manifestListsIndex = false;
        for (const auto& entry : entries) {
            if (_wcsicmp(entry.relativePath.c_str(), targetIndexFileName.c_str()) == 0 ||
                _wcsicmp(entry.relativePath.c_str(), L"index.html") == 0) {
                manifestListsIndex = true;
                break;
            }
        }
        if (!manifestListsIndex) {
            callbacks.onIndexUpdated(false, {}, stage0IndexErr);
        }
    }

    emitLog(LogSeverity::Info, std::wstring(tr.peTotalEntriesVerify) + std::to_wstring(entries.size()));

    // Asama 2: Yerel dosyalarin SHA dogrulamasi
    state.phase = PatchPhase::VerifyingLocalFiles;
    state.statusHeadline = tr.peVerifyingLocal;
    state.totalFiles = entries.size();
    state.checkedFiles = 0;
    emitState(state);

    std::vector<QueuedDownload> downloadQueue;

    for (std::size_t i = 0; i < entries.size(); ++i) {
        if (cancelFlag.load(std::memory_order_relaxed)) {
            emitLog(LogSeverity::Warning, tr.peVerifyCancelled);
            return finishWith(false, PatchPhase::Cancelled, tr.cancelled, tr.peVerifyCancelled, state);
        }

        const auto& entry = entries[i];
        state.currentFile = entry.relativePath;
        state.checkedFiles = i;
        state.fileBytesDone = 0;
        state.fileBytesTotal = 0;
        emitState(state);

        const auto localPath = BuildLocalTargetPath(targetDir, entry.relativePath);
        std::error_code ec;
        bool needDownload = false;
        std::wstring reason;

        if (!std::filesystem::exists(localPath, ec) || !std::filesystem::is_regular_file(localPath, ec)) {
            needDownload = true;
            reason = tr.peReasonMissing;
        } else {
            const auto diskSize = std::filesystem::file_size(localPath, ec);
            if (!ec && entry.expectedSize.has_value() && diskSize != *entry.expectedSize) {
                needDownload = true;
                reason = tr.peReasonSizeMismatch;
            } else {
                std::string localHash;
                std::wstring hashErr;
                if (!ComputeFileHash(
                        localPath,
                        entry.algorithm,
                        localHash,
                        nullptr,
                        [&](std::uint64_t done, std::uint64_t total) {
                            state.fileBytesDone = done;
                            state.fileBytesTotal = total;
                            emitState(state);
                        },
                        &cancelFlag,
                        &hashErr)) {
                    if (cancelFlag.load(std::memory_order_relaxed)) {
                        emitLog(LogSeverity::Warning, tr.peVerifyCancelled);
                        return finishWith(false, PatchPhase::Cancelled, tr.cancelled, tr.peVerifyCancelled, state);
                    }
                    needDownload = true;
                    reason = std::wstring(tr.peReasonReadErr) + L" (" + hashErr + L")";
                } else if (localHash != entry.expectedHash) {
                    needDownload = true;
                    reason = std::wstring(HashAlgorithmName(entry.algorithm)) + L" " + tr.peReasonHashMismatch;
                    DiagLog(DiagLevel::Info, L"VERIFY", entry.relativePath + L" local=" + Utf8ToWide(localHash) + L" expected=" + Utf8ToWide(entry.expectedHash));
                }
            }
        }

        if (needDownload) {
            std::uint64_t est = entry.expectedSize.value_or(0);
            if (est == 0 && serverReleaseReady[activeServerIdx]) {
                auto cands = ResolveAssetDownloadCandidates(MakeServerConfig(cfg, servers[activeServerIdx]), serverReleases[activeServerIdx], entry);
                if (!cands.empty() && cands.front().knownSize.has_value()) {
                    est = *cands.front().knownSize;
                }
            }
            emitLog(LogSeverity::Warning, reason + L": " + entry.relativePath + tr.peWillDownload);
            downloadQueue.push_back({entry, reason, est});
        } else {
            ++state.upToDateCount;
            emitLog(LogSeverity::Info, std::wstring(tr.peUpToDateEntry) + L" (" + HashAlgorithmName(entry.algorithm) + L"): " + entry.relativePath);
        }

        state.checkedFiles = i + 1;
        emitState(state);
    }

    if (downloadQueue.empty() && state.failedCount == 0) {
        emitLog(LogSeverity::Success, std::wstring(tr.peAllUpToDateLog1) + std::to_wstring(state.upToDateCount) + tr.peAllUpToDateLog2);
        return finishWith(true, PatchPhase::Completed, tr.peAllUpToDateHeadline, tr.peReadyToPlay, state);
    }

    // Asama 3: Yedekli sunucu gecisli (failover + Range resume) indirme
    std::wstring firstFailedHeadline;
    if (!downloadQueue.empty()) {
        state.phase = PatchPhase::DownloadingFiles;
        state.statusHeadline = tr.peDownloadingHeadline;
        state.downloadTotalCount = downloadQueue.size();
        state.downloadIndex = 0;

        std::uint64_t totalPlannedBytes = 0;
        for (const auto& q : downloadQueue) {
            totalPlannedBytes += q.estimatedBytes;
        }
        state.overallBytesTotal = totalPlannedBytes;
        state.overallBytesDone = 0;
        emitState(state);

        const auto dlHeaders = BuildGitHubHeaders(cfg, false);
        const auto selfExePath = GetExecutablePath();
        std::uint64_t completedBytesSoFar = 0;
        std::size_t preferredServerIdx = activeServerIdx;

        for (std::size_t idx = 0; idx < downloadQueue.size(); ++idx) {
            if (cancelFlag.load(std::memory_order_relaxed)) {
                emitLog(LogSeverity::Warning, tr.peDownloadCancelled);
                return finishWith(false, PatchPhase::Cancelled, tr.cancelled, tr.peDownloadCancelled, state);
            }

            const auto& item = downloadQueue[idx];
            const auto localPath = BuildLocalTargetPath(targetDir, item.entry.relativePath);
            const auto tempPath = std::filesystem::path(localPath.wstring() + L".patchtmp");

            DeleteFileW(tempPath.c_str());

            state.downloadIndex = idx + 1;
            state.currentFile = item.entry.relativePath;
            state.fileBytesDone = 0;
            state.fileBytesTotal = item.estimatedBytes;
            emitState(state);

            std::vector<std::size_t> serverOrder;
            serverOrder.push_back(preferredServerIdx);
            for (std::size_t s = 0; s < servers.size(); ++s) {
                if (s != preferredServerIdx) serverOrder.push_back(s);
            }

            bool fileVerifiedAndReplaced = false;
            std::uint64_t finalDownloadedSize = 0;
            std::wstring lastFailureReason;

            for (std::size_t orderPos = 0; orderPos < serverOrder.size() && !fileVerifiedAndReplaced; ++orderPos) {
                const std::size_t srvIdx = serverOrder[orderPos];
                const auto srvCfg = MakeServerConfig(cfg, servers[srvIdx]);
                const std::wstring srvTag = L"[" + ServerLabel(srvIdx, servers[srvIdx], tr) + L"] ";

                state.activeServerIndex = srvIdx;
                state.statusHeadline = std::wstring(tr.peDownloadingItem) + L" (" + std::to_wstring(idx + 1) + L"/" +
                                       std::to_wstring(downloadQueue.size()) + L" - " + ServerLabel(srvIdx, servers[srvIdx], tr) +
                                       L"): " + item.entry.relativePath;
                emitState(state);

                if (!serverReleaseReady[srvIdx]) {
                    ReleaseInfo rel;
                    std::wstring relErr;
                    if (!FetchReleaseInfo(srvCfg, http, rel, &cancelFlag, {}, &relErr)) {
                        if (cancelFlag.load(std::memory_order_relaxed)) {
                            DeleteFileW(tempPath.c_str());
                            return finishWith(false, PatchPhase::Cancelled, tr.cancelled, tr.peDownloadCancelled, state);
                        }
                        lastFailureReason = relErr;
                        emitLog(LogSeverity::Warning, srvTag + tr.peServerUnreachable + relErr);
                        continue;
                    }
                    serverReleases[srvIdx] = std::move(rel);
                    serverReleaseReady[srvIdx] = true;
                }

                const auto candidates = ResolveAssetDownloadCandidates(srvCfg, serverReleases[srvIdx], item.entry);
                if (candidates.empty()) {
                    lastFailureReason = tr.peNoCandidates;
                    emitLog(LogSeverity::Warning, srvTag + lastFailureReason);
                    continue;
                }

                for (const auto& cand : candidates) {
                    if (cancelFlag.load(std::memory_order_relaxed)) {
                        DeleteFileW(tempPath.c_str());
                        return finishWith(false, PatchPhase::Cancelled, tr.cancelled, tr.peDownloadCancelled, state);
                    }

                    std::error_code fsEc;
                    std::uint64_t partialBytes = 0;
                    if (std::filesystem::exists(tempPath, fsEc) && std::filesystem::is_regular_file(tempPath, fsEc)) {
                        partialBytes = std::filesystem::file_size(tempPath, fsEc);
                        if (fsEc) partialBytes = 0;
                    }

                    if (partialBytes > 0) {
                        emitLog(LogSeverity::Info, srvTag + tr.peResumingFrom + L" (" + FormatBytesSimple(partialBytes) + L"): " + item.entry.relativePath);
                    }

                    auto attemptDownloadAndVerify = [&](std::uint64_t offset, bool& outShouldRetryFromZero) -> bool {
                        outShouldRetryFromZero = false;
                        int httpStatus = 0;
                        std::wstring dlErr;
                        std::uint64_t currentFileTotal = cand.knownSize.value_or(item.estimatedBytes);

                        const bool dlOk = http.DownloadToFile(
                            cand.url,
                            dlHeaders,
                            tempPath,
                            httpStatus,
                            [&](std::uint64_t done, std::uint64_t total, double speed) {
                                const std::uint64_t effTotal = (total > 0) ? total : currentFileTotal;
                                state.fileBytesDone = done;
                                state.fileBytesTotal = effTotal;
                                state.speedBytesPerSec = speed;
                                state.overallBytesDone = completedBytesSoFar + done;
                                if (state.overallBytesDone > state.overallBytesTotal && total > 0 && item.estimatedBytes == 0) {
                                    state.overallBytesTotal += total;
                                }
                                emitState(state);
                            },
                            &cancelFlag,
                            &dlErr,
                            offset);

                        if (cancelFlag.load(std::memory_order_relaxed)) {
                            return false;
                        }

                        if (!dlOk) {
                            lastFailureReason = dlErr;
                            if (offset > 0 && (httpStatus == 416 || httpStatus == 400 || httpStatus == 200)) {
                                outShouldRetryFromZero = true;
                            }
                            return false;
                        }

                        std::string downloadedHash;
                        std::uint64_t downloadedSize = 0;
                        std::wstring hashErr;
                        if (!ComputeFileHash(tempPath, item.entry.algorithm, downloadedHash, &downloadedSize, {}, &cancelFlag, &hashErr)) {
                            lastFailureReason = hashErr;
                            DeleteFileW(tempPath.c_str());
                            return false;
                        }

                        if (downloadedHash != item.entry.expectedHash) {
                            lastFailureReason = tr.peHashMismatchErr;
                            DeleteFileW(tempPath.c_str());
                            if (offset > 0) {
                                outShouldRetryFromZero = true;
                            }
                            return false;
                        }

                        std::wstring replaceErr;
                        if (!ReplaceFileAtomically(tempPath, localPath, selfExePath, replaceErr)) {
                            lastFailureReason = replaceErr;
                            DeleteFileW(tempPath.c_str());
                            return false;
                        }

                        finalDownloadedSize = downloadedSize;
                        return true;
                    };

                    bool retryFromZero = false;
                    bool ok = attemptDownloadAndVerify(partialBytes, retryFromZero);
                    if (cancelFlag.load(std::memory_order_relaxed)) {
                        DeleteFileW(tempPath.c_str());
                        return finishWith(false, PatchPhase::Cancelled, tr.cancelled, tr.peDownloadCancelled, state);
                    }
                    // Tek sunucuda indirme yarida kaldiysa veya gecici hata olduysa 1 kez daha kaldigi yerden dene
                    if (!ok && servers.size() == 1 && !retryFromZero &&
                        lastFailureReason != tr.peHashMismatchErr &&
                        lastFailureReason.find(L"404") == std::wstring::npos) {
                        std::uint64_t nextPartial = 0;
                        if (std::filesystem::exists(tempPath, fsEc) && std::filesystem::is_regular_file(tempPath, fsEc)) {
                            nextPartial = std::filesystem::file_size(tempPath, fsEc);
                            if (fsEc) nextPartial = 0;
                        }
                        ok = attemptDownloadAndVerify(nextPartial, retryFromZero);
                        if (cancelFlag.load(std::memory_order_relaxed)) {
                            DeleteFileW(tempPath.c_str());
                            return finishWith(false, PatchPhase::Cancelled, tr.cancelled, tr.peDownloadCancelled, state);
                        }
                    }
                    if (!ok && retryFromZero) {
                        DeleteFileW(tempPath.c_str());
                        bool dummy = false;
                        ok = attemptDownloadAndVerify(0, dummy);
                        if (cancelFlag.load(std::memory_order_relaxed)) {
                            DeleteFileW(tempPath.c_str());
                            return finishWith(false, PatchPhase::Cancelled, tr.cancelled, tr.peDownloadCancelled, state);
                        }
                    }

                    if (ok) {
                        fileVerifiedAndReplaced = true;
                        preferredServerIdx = srvIdx;
                        emitLog(LogSeverity::Success,
                                srvTag + tr.peVerifiedSaved + item.entry.relativePath +
                                L" (" + FormatBytesSimple(finalDownloadedSize) + L")");
                        if (handleIndex &&
                            (_wcsicmp(item.entry.relativePath.c_str(), targetIndexFileName.c_str()) == 0 ||
                             _wcsicmp(item.entry.relativePath.c_str(), L"index.html") == 0)) {
                            indexReadyOnDisk = true;
                            callbacks.onIndexUpdated(true, localPath, {});
                        }
                        break;
                    }
                }

                if (!fileVerifiedAndReplaced && orderPos + 1 < serverOrder.size()) {
                    emitLog(LogSeverity::Warning, srvTag + tr.peServerFailover + L" (" + lastFailureReason + L")");
                }
            }

            if (!fileVerifiedAndReplaced) {
                DeleteFileW(tempPath.c_str());
                ++state.failedCount;
                if (firstFailedHeadline.empty()) {
                    firstFailedHeadline = item.entry.relativePath + L": " + lastFailureReason;
                }
                emitLog(LogSeverity::Error, std::wstring(tr.peAllServersDownloadFail) + L" (" + item.entry.relativePath + L"): " + lastFailureReason);
                continue;
            }

            completedBytesSoFar += (item.estimatedBytes > 0) ? item.estimatedBytes : finalDownloadedSize;
            state.overallBytesDone = completedBytesSoFar;
            ++state.updatedCount;
            emitState(state);
        }
    }

    if (handleIndex && !indexReadyOnDisk) {
        callbacks.onIndexUpdated(false, {}, stage0IndexErr);
    }

    if (state.failedCount > 0) {
        const std::wstring headline = firstFailedHeadline.empty()
            ? std::wstring(tr.peFailedHeadline)
            : firstFailedHeadline;
        return finishWith(false, PatchPhase::Failed, headline, tr.peCompletedWithErrors, state);
    }

    const std::wstring summary =
        std::to_wstring(state.updatedCount) + tr.peSummaryUpdated1 +
        std::to_wstring(state.upToDateCount) + tr.peSummaryUpdated2;
    emitLog(LogSeverity::Success, std::wstring(tr.peCompletedLog) + summary);
    return finishWith(true, PatchPhase::Completed, tr.peCompletedHeadline, summary, state);
}

} // namespace patcher
