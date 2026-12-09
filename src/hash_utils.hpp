#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>

namespace patcher {

enum class HashAlgorithm {
    Sha256,
    Sha1,
    Sha512,
    Md5,
    Crc32
};

// Hex uzunluguna gore hash algoritmasini otomatik algilar
// (64=SHA-256, 40=SHA-1, 128=SHA-512, 32=MD5, 8=CRC32)
std::optional<HashAlgorithm> DetectHashAlgorithmByHexLength(size_t hexLength);

const wchar_t* HashAlgorithmName(HashAlgorithm algo);

bool IsHexString(const std::string& s);
std::string ToLowerAscii(std::string s);

// Bellek tamponu icin hash hesaplar
bool ComputeBufferHash(const void* data, size_t size, HashAlgorithm algo, std::string& outHexLower);

// Buyuk dosyalar icin streaming (128 KB bloklar) hash hesaplar
bool ComputeFileHash(
    const std::filesystem::path& filePath,
    HashAlgorithm algo,
    std::string& outHexLower,
    std::uint64_t* outFileSize = nullptr,
    const std::function<void(std::uint64_t processed, std::uint64_t total)>& progressCb = {},
    const std::atomic<bool>* cancelFlag = nullptr,
    std::wstring* outError = nullptr);

} // namespace patcher
