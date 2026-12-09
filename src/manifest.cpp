#include "manifest.hpp"
#include "config.hpp"

#include <algorithm>
#include <sstream>
#include <unordered_map>

namespace patcher {

namespace {

std::string Trim(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) {
        ++a;
    }
    size_t b = s.size();
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) {
        --b;
    }
    return s.substr(a, b - a);
}

std::string Unquote(const std::string& s) {
    if (s.size() >= 2 && ((s.front() == '"' && s.back() == '"') || (s.front() == '\'' && s.back() == '\''))) {
        return s.substr(1, s.size() - 2);
    }
    return s;
}

std::vector<std::string> SplitDelimited(const std::string& line, char delim) {
    std::vector<std::string> parts;
    std::string cur;
    for (char c : line) {
        if (c == delim) {
            parts.push_back(Trim(cur));
            cur.clear();
        } else {
            cur.push_back(c);
        }
    }
    parts.push_back(Trim(cur));
    return parts;
}

bool TryParseUInt64(const std::string& s, std::uint64_t& out) {
    if (s.empty()) return false;
    std::uint64_t val = 0;
    for (unsigned char c : s) {
        if (c < '0' || c > '9') return false;
        const std::uint64_t digit = static_cast<std::uint64_t>(c - '0');
        if (val > (UINT64_MAX - digit) / 10ULL) return false;
        val = val * 10ULL + digit;
    }
    out = val;
    return true;
}

bool IsValidHashToken(const std::string& token, HashAlgorithm& outAlgo) {
    if (!IsHexString(token)) {
        return false;
    }
    const auto detected = DetectHashAlgorithmByHexLength(token.size());
    if (!detected.has_value()) {
        return false;
    }
    outAlgo = *detected;
    return true;
}

bool IsWindowsReservedSegment(const std::wstring& seg) {
    std::wstring upper;
    upper.reserve(seg.size());
    for (wchar_t c : seg) {
        if (c >= L'a' && c <= L'z') upper.push_back(c - L'a' + L'A');
        else upper.push_back(c);
    }
    const auto dot = upper.find(L'.');
    const std::wstring base = (dot == std::wstring::npos) ? upper : upper.substr(0, dot);
    if (base == L"CON" || base == L"PRN" || base == L"AUX" || base == L"NUL") return true;
    if (base.size() == 4 && (base.rfind(L"COM", 0) == 0 || base.rfind(L"LPT", 0) == 0) &&
        base[3] >= L'1' && base[3] <= L'9') {
        return true;
    }
    return false;
}

} // namespace

bool NormalizeAndValidateRelativePath(const std::wstring& rawPath, std::wstring& outNormalized) {
    if (rawPath.empty()) {
        return false;
    }

    std::wstring cleaned = rawPath;
    for (wchar_t& c : cleaned) {
        if (c == L'\\') c = L'/';
        if (c == L'\0' || c < 32) return false;
    }

    // Mutlak yol / UNC / surucu harfi kontrolu
    if (cleaned.front() == L'/') {
        return false;
    }
    if (cleaned.size() >= 2 && cleaned[1] == L':') {
        return false;
    }

    // Baslangictaki "./" kismini temizle
    while (cleaned.rfind(L"./", 0) == 0) {
        cleaned.erase(0, 2);
    }

    if (cleaned.empty() || cleaned.back() == L'/') {
        return false;
    }

    std::vector<std::wstring> segments;
    size_t start = 0;
    while (start < cleaned.size()) {
        const size_t slash = cleaned.find(L'/', start);
        const std::wstring seg = (slash == std::wstring::npos)
            ? cleaned.substr(start)
            : cleaned.substr(start, slash - start);

        if (seg.empty() || seg == L"." || seg == L"..") {
            return false;
        }
        for (wchar_t c : seg) {
            if (c == L'<' || c == L'>' || c == L':' || c == L'"' || c == L'|' || c == L'?' || c == L'*') {
                return false;
            }
        }
        if (seg.back() == L' ' || seg.back() == L'.' || IsWindowsReservedSegment(seg)) {
            return false;
        }
        segments.push_back(seg);
        if (slash == std::wstring::npos) {
            break;
        }
        start = slash + 1;
    }

    if (segments.empty()) {
        return false;
    }

    outNormalized.clear();
    for (size_t i = 0; i < segments.size(); ++i) {
        if (i > 0) outNormalized.push_back(L'/');
        outNormalized += segments[i];
    }
    return true;
}

bool ParseManifest(
    const std::string& content,
    std::vector<ManifestEntry>& outEntries,
    std::vector<std::wstring>& outWarnings,
    std::wstring& outError) {

    outEntries.clear();
    outWarnings.clear();
    outError.clear();

    std::istringstream stream(content);
    std::string line;
    size_t lineNo = 0;
    bool firstLine = true;
    std::unordered_map<std::wstring, size_t> indexByLowerPath;

    while (std::getline(stream, line)) {
        ++lineNo;
        if (firstLine) {
            firstLine = false;
            if (line.size() >= 3 &&
                static_cast<unsigned char>(line[0]) == 0xEF &&
                static_cast<unsigned char>(line[1]) == 0xBB &&
                static_cast<unsigned char>(line[2]) == 0xBF) {
                line.erase(0, 3);
            }
        }

        const std::string trimmed = Trim(line);
        if (trimmed.empty() || trimmed[0] == '#' || trimmed[0] == ';' || trimmed.rfind("//", 0) == 0) {
            continue;
        }

        std::string rawPathUtf8;
        std::string hashStr;
        std::optional<std::uint64_t> expectedSize;
        std::string assetHintUtf8;
        HashAlgorithm algo = HashAlgorithm::Sha256;

        char delim = '\0';
        if (trimmed.find('|') != std::string::npos) delim = '|';
        else if (trimmed.find(';') != std::string::npos) delim = ';';
        else if (trimmed.find('\t') != std::string::npos) delim = '\t';

        if (delim != '\0') {
            auto parts = SplitDelimited(trimmed, delim);
            if (parts.size() < 2) {
                outWarnings.push_back(L"Satir " + std::to_wstring(lineNo) + L" atlandi (eksik alan).");
                continue;
            }
            const std::string c0 = Unquote(parts[0]);
            const std::string c1 = Unquote(parts[1]);

            if (IsValidHashToken(c1, algo)) {
                rawPathUtf8 = c0;
                hashStr = ToLowerAscii(c1);
            } else if (IsValidHashToken(c0, algo)) {
                rawPathUtf8 = c1;
                hashStr = ToLowerAscii(c0);
                if (!rawPathUtf8.empty() && rawPathUtf8[0] == '*') {
                    rawPathUtf8.erase(0, 1);
                }
            } else {
                outWarnings.push_back(L"Satir " + std::to_wstring(lineNo) + L" atlandi (gecersiz SHA formati).");
                continue;
            }

            if (parts.size() >= 3 && !parts[2].empty()) {
                std::uint64_t parsedSize = 0;
                if (TryParseUInt64(parts[2], parsedSize)) {
                    expectedSize = parsedSize;
                } else {
                    assetHintUtf8 = Unquote(parts[2]);
                }
            }
            if (parts.size() >= 4 && !parts[3].empty()) {
                if (!expectedSize.has_value()) {
                    std::uint64_t parsedSize = 0;
                    if (TryParseUInt64(parts[3], parsedSize)) {
                        expectedSize = parsedSize;
                    } else {
                        assetHintUtf8 = Unquote(parts[3]);
                    }
                } else {
                    assetHintUtf8 = Unquote(parts[3]);
                }
            }
        } else {
            // Once "pack/root.pack/<sha>" formatini kontrol et (son '/' veya '\' sonrasi SHA/MD5 ise)
            const size_t lastSlash = trimmed.find_last_of("/\\");
            bool parsedSlashFormat = false;
            if (lastSlash != std::string::npos && lastSlash > 0 && lastSlash + 1 < trimmed.size()) {
                const std::string candidateHash = Unquote(Trim(trimmed.substr(lastSlash + 1)));
                HashAlgorithm slashAlgo = HashAlgorithm::Sha256;
                if (candidateHash.size() >= 32 && IsValidHashToken(candidateHash, slashAlgo)) {
                    hashStr = ToLowerAscii(candidateHash);
                    algo = slashAlgo;
                    rawPathUtf8 = Unquote(Trim(trimmed.substr(0, lastSlash)));
                    parsedSlashFormat = true;
                }
            }

            if (!parsedSlashFormat) {
                // Boslukla ayrilmis format: "<sha>  <dosya>" veya "<dosya> <sha>"
                const size_t firstWs = trimmed.find_first_of(" \t");
                if (firstWs == std::string::npos) {
                    outWarnings.push_back(L"Satir " + std::to_wstring(lineNo) + L" atlandi (ayirici veya gecerli SHA bulunamadi).");
                    continue;
                }
                const std::string firstTok = Unquote(Trim(trimmed.substr(0, firstWs)));
                const std::string rest = Trim(trimmed.substr(firstWs + 1));

                if (IsValidHashToken(firstTok, algo)) {
                    hashStr = ToLowerAscii(firstTok);
                    rawPathUtf8 = rest;
                    if (!rawPathUtf8.empty() && rawPathUtf8[0] == '*') {
                        rawPathUtf8.erase(0, 1);
                    }
                    rawPathUtf8 = Unquote(Trim(rawPathUtf8));
                } else {
                    const size_t lastWs = trimmed.find_last_of(" \t");
                    const std::string lastTok = Unquote(Trim(trimmed.substr(lastWs + 1)));
                    if (IsValidHashToken(lastTok, algo)) {
                        hashStr = ToLowerAscii(lastTok);
                        rawPathUtf8 = Unquote(Trim(trimmed.substr(0, lastWs)));
                    } else {
                        outWarnings.push_back(L"Satir " + std::to_wstring(lineNo) + L" atlandi (gecersiz SHA formati).");
                        continue;
                    }
                }
            }
        }

        std::wstring normalizedPath;
        if (!NormalizeAndValidateRelativePath(Utf8ToWide(rawPathUtf8), normalizedPath)) {
            outWarnings.push_back(L"Satir " + std::to_wstring(lineNo) + L" guvenlik nedeniyle reddedildi (gecersiz yol).");
            continue;
        }

        std::wstring lowerKey = normalizedPath;
        std::transform(lowerKey.begin(), lowerKey.end(), lowerKey.begin(), [](wchar_t c) {
            return (c >= L'A' && c <= L'Z') ? static_cast<wchar_t>(c - L'A' + L'a') : c;
        });

        ManifestEntry entry;
        entry.relativePath = std::move(normalizedPath);
        entry.expectedHash = std::move(hashStr);
        entry.algorithm = algo;
        entry.expectedSize = expectedSize;
        entry.assetHint = Utf8ToWide(assetHintUtf8);

        const auto dupIt = indexByLowerPath.find(lowerKey);
        if (dupIt != indexByLowerPath.end()) {
            outWarnings.push_back(L"Yinelenen kayit guncellendi: " + entry.relativePath);
            outEntries[dupIt->second] = std::move(entry);
        } else {
            indexByLowerPath[lowerKey] = outEntries.size();
            outEntries.push_back(std::move(entry));
        }
    }

    if (outEntries.empty()) {
        outError = L"Manifest dosyasinda gecerli hicbir dosya kaydi bulunamadi.";
        return false;
    }

    return true;
}

} // namespace patcher
