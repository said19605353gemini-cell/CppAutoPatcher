#pragma once

#include "config.hpp"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>

namespace patcher {

enum class PatchPhase {
    Idle,
    FetchingManifest,
    VerifyingLocalFiles,
    DownloadingFiles,
    Completed,
    Failed,
    Cancelled
};

enum class LogSeverity {
    Info,
    Success,
    Warning,
    Error
};

struct PatchProgressState {
    PatchPhase phase = PatchPhase::Idle;
    std::wstring statusHeadline = L"Hazir";
    std::wstring currentFile;
    std::wstring releaseTag;
    std::wstring releaseNotes;

    std::size_t checkedFiles = 0;
    std::size_t totalFiles = 0;

    std::size_t downloadIndex = 0;
    std::size_t downloadTotalCount = 0;

    std::uint64_t fileBytesDone = 0;
    std::uint64_t fileBytesTotal = 0;

    std::uint64_t overallBytesDone = 0;
    std::uint64_t overallBytesTotal = 0;

    double speedBytesPerSec = 0.0;

    std::size_t upToDateCount = 0;
    std::size_t updatedCount = 0;
    std::size_t failedCount = 0;
    std::size_t activeServerIndex = 0;
};

struct PatchCallbacks {
    std::function<void(LogSeverity severity, const std::wstring& message)> onLog;
    std::function<void(const PatchProgressState& state)> onProgress;
    std::function<void(bool ok, const std::filesystem::path& localIndexPath, const std::wstring& errorMsg)> onIndexUpdated;
    std::function<void(bool success, const std::wstring& summary)> onFinished;
};

// Ana guncelleme/dogrulama motoru (blocking olarak calisir; GUI tarafindan arkaplan thread'inde cagrilir).
bool RunPatchCycle(
    const PatcherConfig& cfg,
    const std::filesystem::path& targetDir,
    const PatchCallbacks& callbacks,
    const std::atomic<bool>& cancelFlag);

// Onceki kendi-kendini-guncelleme isleminden kalan *.old dosyalarini temizler.
void CleanupLeftoverSelfUpdateFiles(const std::filesystem::path& exePath);

// Program acilisinda veya yenilemeden once dizindeki eski index.html / crclist.txt / crclsit.txt dosyalarini siler.
void CleanupLocalManifestAndIndex(
    const std::filesystem::path& baseDir,
    const PatcherConfig& cfg,
    bool includeIndexHtml = true);

} // namespace patcher
