#include "hash_utils.hpp"

#include <windows.h>
#include <bcrypt.h>

#include <array>
#include <cctype>
#include <vector>

namespace patcher {

namespace {

constexpr std::array<std::uint32_t, 256> BuildCrc32Table() {
    std::array<std::uint32_t, 256> table{};
    for (std::uint32_t i = 0; i < 256; ++i) {
        std::uint32_t c = i;
        for (int k = 0; k < 8; ++k) {
            c = (c & 1U) ? (0xEDB88320U ^ (c >> 1U)) : (c >> 1U);
        }
        table[i] = c;
    }
    return table;
}

constexpr auto kCrc32Table = BuildCrc32Table();

std::string BytesToHexLower(const std::uint8_t* data, size_t len) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.resize(len * 2);
    for (size_t i = 0; i < len; ++i) {
        out[i * 2] = kHex[(data[i] >> 4) & 0x0F];
        out[i * 2 + 1] = kHex[data[i] & 0x0F];
    }
    return out;
}

struct ScopedAlgHandle {
    BCRYPT_ALG_HANDLE h = nullptr;
    ~ScopedAlgHandle() {
        if (h) {
            BCryptCloseAlgorithmProvider(h, 0);
        }
    }
};

struct ScopedHashHandle {
    BCRYPT_HASH_HANDLE h = nullptr;
    ~ScopedHashHandle() {
        if (h) {
            BCryptDestroyHash(h);
        }
    }
};

struct ScopedFileHandle {
    HANDLE h = INVALID_HANDLE_VALUE;
    ~ScopedFileHandle() {
        if (h != INVALID_HANDLE_VALUE) {
            CloseHandle(h);
        }
    }
};

const wchar_t* BCryptAlgorithmId(HashAlgorithm algo) {
    switch (algo) {
        case HashAlgorithm::Sha256: return BCRYPT_SHA256_ALGORITHM;
        case HashAlgorithm::Sha1:   return BCRYPT_SHA1_ALGORITHM;
        case HashAlgorithm::Sha512: return BCRYPT_SHA512_ALGORITHM;
        case HashAlgorithm::Md5:    return BCRYPT_MD5_ALGORITHM;
        case HashAlgorithm::Crc32:  return nullptr;
    }
    return nullptr;
}

std::wstring FormatWin32Error(DWORD err) {
    wchar_t* msg = nullptr;
    const DWORD flags = FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS;
    const DWORD len = FormatMessageW(flags, nullptr, err, 0, reinterpret_cast<LPWSTR>(&msg), 0, nullptr);
    std::wstring result;
    if (len > 0 && msg) {
        result.assign(msg, len);
        while (!result.empty() && (result.back() == L'\r' || result.back() == L'\n' || result.back() == L' ')) {
            result.pop_back();
        }
        LocalFree(msg);
    } else {
        result = L"Hata kodu: " + std::to_wstring(err);
    }
    return result;
}

} // namespace

std::optional<HashAlgorithm> DetectHashAlgorithmByHexLength(size_t hexLength) {
    switch (hexLength) {
        case 64:  return HashAlgorithm::Sha256;
        case 40:  return HashAlgorithm::Sha1;
        case 128: return HashAlgorithm::Sha512;
        case 32:  return HashAlgorithm::Md5;
        case 8:   return HashAlgorithm::Crc32;
        default:  return std::nullopt;
    }
}

const wchar_t* HashAlgorithmName(HashAlgorithm algo) {
    switch (algo) {
        case HashAlgorithm::Sha256: return L"SHA-256";
        case HashAlgorithm::Sha1:   return L"SHA-1";
        case HashAlgorithm::Sha512: return L"SHA-512";
        case HashAlgorithm::Md5:    return L"MD5";
        case HashAlgorithm::Crc32:  return L"CRC32";
    }
    return L"UNKNOWN";
}

bool IsHexString(const std::string& s) {
    if (s.empty()) {
        return false;
    }
    for (unsigned char c : s) {
        if (!std::isxdigit(c)) {
            return false;
        }
    }
    return true;
}

std::string ToLowerAscii(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

bool ComputeBufferHash(const void* data, size_t size, HashAlgorithm algo, std::string& outHexLower) {
    if (algo == HashAlgorithm::Crc32) {
        std::uint32_t crc = 0xFFFFFFFFU;
        const auto* bytes = static_cast<const std::uint8_t*>(data);
        for (size_t i = 0; i < size; ++i) {
            crc = kCrc32Table[(crc ^ bytes[i]) & 0xFFU] ^ (crc >> 8U);
        }
        crc ^= 0xFFFFFFFFU;
        std::array<std::uint8_t, 4> be = {
            static_cast<std::uint8_t>((crc >> 24U) & 0xFFU),
            static_cast<std::uint8_t>((crc >> 16U) & 0xFFU),
            static_cast<std::uint8_t>((crc >> 8U) & 0xFFU),
            static_cast<std::uint8_t>(crc & 0xFFU)
        };
        outHexLower = BytesToHexLower(be.data(), be.size());
        return true;
    }

    const wchar_t* algId = BCryptAlgorithmId(algo);
    if (!algId) {
        return false;
    }

    ScopedAlgHandle alg;
    if (BCryptOpenAlgorithmProvider(&alg.h, algId, nullptr, 0) < 0) {
        return false;
    }

    DWORD hashObjSize = 0;
    DWORD cbData = 0;
    if (BCryptGetProperty(alg.h, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&hashObjSize), sizeof(DWORD), &cbData, 0) < 0) {
        return false;
    }

    DWORD hashLen = 0;
    if (BCryptGetProperty(alg.h, BCRYPT_HASH_LENGTH, reinterpret_cast<PUCHAR>(&hashLen), sizeof(DWORD), &cbData, 0) < 0) {
        return false;
    }

    std::vector<UCHAR> hashObj(hashObjSize);
    ScopedHashHandle hash;
    if (BCryptCreateHash(alg.h, &hash.h, hashObj.data(), hashObjSize, nullptr, 0, 0) < 0) {
        return false;
    }

    const auto* ptr = static_cast<const std::uint8_t*>(data);
    size_t remaining = size;
    while (remaining > 0) {
        const ULONG chunk = static_cast<ULONG>(std::min<size_t>(remaining, 64ULL * 1024ULL * 1024ULL));
        if (BCryptHashData(hash.h, const_cast<PUCHAR>(ptr), chunk, 0) < 0) {
            return false;
        }
        ptr += chunk;
        remaining -= chunk;
    }

    std::vector<UCHAR> digest(hashLen);
    if (BCryptFinishHash(hash.h, digest.data(), hashLen, 0) < 0) {
        return false;
    }

    outHexLower = BytesToHexLower(digest.data(), digest.size());
    return true;
}

bool ComputeFileHash(
    const std::filesystem::path& filePath,
    HashAlgorithm algo,
    std::string& outHexLower,
    std::uint64_t* outFileSize,
    const std::function<void(std::uint64_t processed, std::uint64_t total)>& progressCb,
    const std::atomic<bool>* cancelFlag,
    std::wstring* outError) {

    ScopedFileHandle file;
    file.h = CreateFileW(
        filePath.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN,
        nullptr);

    if (file.h == INVALID_HANDLE_VALUE) {
        if (outError) {
            *outError = L"Dosya acilamadi: " + FormatWin32Error(GetLastError());
        }
        return false;
    }

    LARGE_INTEGER fileSizeLi{};
    if (!GetFileSizeEx(file.h, &fileSizeLi)) {
        if (outError) {
            *outError = L"Dosya boyutu okunamadi: " + FormatWin32Error(GetLastError());
        }
        return false;
    }
    const std::uint64_t totalSize = static_cast<std::uint64_t>(fileSizeLi.QuadPart);
    if (outFileSize) {
        *outFileSize = totalSize;
    }

    constexpr size_t kBufferSize = 128 * 1024;
    std::vector<std::uint8_t> buffer(kBufferSize);

    if (algo == HashAlgorithm::Crc32) {
        std::uint32_t crc = 0xFFFFFFFFU;
        std::uint64_t processed = 0;
        for (;;) {
            if (cancelFlag && cancelFlag->load(std::memory_order_relaxed)) {
                if (outError) *outError = L"Islem iptal edildi.";
                return false;
            }
            DWORD bytesRead = 0;
            if (!ReadFile(file.h, buffer.data(), static_cast<DWORD>(buffer.size()), &bytesRead, nullptr)) {
                if (outError) *outError = L"Dosya okuma hatasi: " + FormatWin32Error(GetLastError());
                return false;
            }
            if (bytesRead == 0) {
                break;
            }
            for (DWORD i = 0; i < bytesRead; ++i) {
                crc = kCrc32Table[(crc ^ buffer[i]) & 0xFFU] ^ (crc >> 8U);
            }
            processed += bytesRead;
            if (progressCb) {
                progressCb(processed, totalSize);
            }
        }
        crc ^= 0xFFFFFFFFU;
        std::array<std::uint8_t, 4> be = {
            static_cast<std::uint8_t>((crc >> 24U) & 0xFFU),
            static_cast<std::uint8_t>((crc >> 16U) & 0xFFU),
            static_cast<std::uint8_t>((crc >> 8U) & 0xFFU),
            static_cast<std::uint8_t>(crc & 0xFFU)
        };
        outHexLower = BytesToHexLower(be.data(), be.size());
        return true;
    }

    const wchar_t* algId = BCryptAlgorithmId(algo);
    if (!algId) {
        if (outError) *outError = L"Desteklenmeyen hash algoritmasi.";
        return false;
    }

    ScopedAlgHandle alg;
    if (BCryptOpenAlgorithmProvider(&alg.h, algId, nullptr, 0) < 0) {
        if (outError) *outError = L"BCrypt saglayicisi baslatilamadi.";
        return false;
    }

    DWORD hashObjSize = 0;
    DWORD cbData = 0;
    if (BCryptGetProperty(alg.h, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&hashObjSize), sizeof(DWORD), &cbData, 0) < 0) {
        if (outError) *outError = L"BCrypt nesne boyutu alinamadi.";
        return false;
    }

    DWORD hashLen = 0;
    if (BCryptGetProperty(alg.h, BCRYPT_HASH_LENGTH, reinterpret_cast<PUCHAR>(&hashLen), sizeof(DWORD), &cbData, 0) < 0) {
        if (outError) *outError = L"BCrypt hash boyutu alinamadi.";
        return false;
    }

    std::vector<UCHAR> hashObj(hashObjSize);
    ScopedHashHandle hash;
    if (BCryptCreateHash(alg.h, &hash.h, hashObj.data(), hashObjSize, nullptr, 0, 0) < 0) {
        if (outError) *outError = L"BCrypt hash nesnesi olusturulamadi.";
        return false;
    }

    std::uint64_t processed = 0;
    if (progressCb && totalSize == 0) {
        progressCb(0, 0);
    }

    for (;;) {
        if (cancelFlag && cancelFlag->load(std::memory_order_relaxed)) {
            if (outError) *outError = L"Islem iptal edildi.";
            return false;
        }
        DWORD bytesRead = 0;
        if (!ReadFile(file.h, buffer.data(), static_cast<DWORD>(buffer.size()), &bytesRead, nullptr)) {
            if (outError) *outError = L"Dosya okuma hatasi: " + FormatWin32Error(GetLastError());
            return false;
        }
        if (bytesRead == 0) {
            break;
        }
        if (BCryptHashData(hash.h, buffer.data(), bytesRead, 0) < 0) {
            if (outError) *outError = L"Hash hesaplama hatasi.";
            return false;
        }
        processed += bytesRead;
        if (progressCb) {
            progressCb(processed, totalSize);
        }
    }

    std::vector<UCHAR> digest(hashLen);
    if (BCryptFinishHash(hash.h, digest.data(), hashLen, 0) < 0) {
        if (outError) *outError = L"Hash sonuclandirma hatasi.";
        return false;
    }

    outHexLower = BytesToHexLower(digest.data(), digest.size());
    return true;
}

} // namespace patcher
