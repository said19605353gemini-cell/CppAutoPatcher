#pragma once

#include "hash_utils.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace patcher {

struct ManifestEntry {
    // Patcher exe'sinin bulundugu klasore gore normalize edilmis goreli yol (ornek: pack/root.epk)
    std::wstring relativePath;
    // Kucuk harf hex hash
    std::string expectedHash;
    HashAlgorithm algorithm = HashAlgorithm::Sha256;
    std::optional<std::uint64_t> expectedSize;
    // Opsiyonel: GitHub Release asset adi veya tam indirme URL'si
    std::wstring assetHint;
};

// Path traversal ('..'), surucu harfi ('C:\'), UNC ve mutlak yollari engeller.
// Gecerliyse ileri egik cizgi ('/') ile normalize edilmis goreli yol dondurur.
bool NormalizeAndValidateRelativePath(const std::wstring& rawPath, std::wstring& outNormalized);

// crclist.txt / crclsit.txt icerigini cozer.
// Desteklenen satir formatlari:
//   pack/root.pack/<sha256>
//   pack/root.pack|<sha256>
//   pack/root.pack|<sha256>|<boyut_veya_asset_adi>
//   pack/root.pack|<sha256>|<boyut>|<asset_adi_veya_url>
//   <sha256>  pack/root.pack     (sha256sum formati)
//   <sha256> *pack/root.pack     (sha256sum binary formati)
//   pack/root.pack <sha256>
// Ayiricilar: '/', '|', ';', '\t', veya bosluk
bool ParseManifest(
    const std::string& content,
    std::vector<ManifestEntry>& outEntries,
    std::vector<std::wstring>& outWarnings,
    std::wstring& outError);

} // namespace patcher
