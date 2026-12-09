#pragma once

#include "hash_utils.hpp"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace patcher {

enum class ManifestLineFormat {
    Slash,      // pack/root.pack/<sha>
    Pipe,       // pack/root.pack|<sha>|<boyut>
    Sha256Sum   // <sha>  pack/root.pack
};

struct CrclistBuildOptions {
    std::filesystem::path sourceDir;
    std::filesystem::path outputManifestPath;
    std::filesystem::path copyAssetsDir; // Bos degilse dosyalar bu klasore de duz sekilde kopyalanir
    std::wstring pathPrefix;             // Opsiyonel onek (ornek: L"pack")
    ManifestLineFormat format = ManifestLineFormat::Slash;
    HashAlgorithm algorithm = HashAlgorithm::Sha256;
    bool includeHeaderComment = true;
};

struct GeneratedFileEntry {
    std::wstring relativePath;
    std::string hash;
    std::uint64_t size = 0;
    std::wstring copiedAssetName;
};

struct CrclistBuildResult {
    bool success = false;
    std::wstring error;
    std::string manifestText;
    std::vector<GeneratedFileEntry> entries;
    std::vector<std::wstring> warnings;
};

using CrclistProgressCallback = std::function<void(
    std::size_t currentIndex,
    std::size_t totalFiles,
    const std::wstring& currentRelativePath)>;

CrclistBuildResult BuildCrclistFromDirectory(
    const CrclistBuildOptions& opts,
    const CrclistProgressCallback& progressCb = {},
    const std::atomic<bool>* cancelFlag = nullptr);

} // namespace patcher
