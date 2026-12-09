#include "http_client.hpp"
#include "config.hpp"

#include <windows.h>
#include <winhttp.h>

#include <algorithm>
#include <chrono>
#include <vector>

namespace patcher {

namespace {

struct ScopedWinHttp {
    HINTERNET h = nullptr;
    ScopedWinHttp() = default;
    explicit ScopedWinHttp(HINTERNET handle) : h(handle) {}
    ~ScopedWinHttp() {
        if (h) WinHttpCloseHandle(h);
    }
    ScopedWinHttp(const ScopedWinHttp&) = delete;
    ScopedWinHttp& operator=(const ScopedWinHttp&) = delete;
    ScopedWinHttp(ScopedWinHttp&& other) noexcept : h(other.h) {
        other.h = nullptr;
    }
    ScopedWinHttp& operator=(ScopedWinHttp&& other) noexcept {
        if (this != &other) {
            if (h) WinHttpCloseHandle(h);
            h = other.h;
            other.h = nullptr;
        }
        return *this;
    }
    explicit operator bool() const { return h != nullptr; }
};

struct ScopedWinFile {
    HANDLE h = INVALID_HANDLE_VALUE;
    ~ScopedWinFile() {
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    }
};

struct ParsedUrl {
    bool isHttps = true;
    std::wstring host;
    INTERNET_PORT port = INTERNET_DEFAULT_HTTPS_PORT;
    std::wstring pathAndQuery;
};

std::wstring FormatHttpWin32Error(DWORD err) {
    wchar_t* msg = nullptr;
    const DWORD flags = FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                        FORMAT_MESSAGE_FROM_HMODULE | FORMAT_MESSAGE_IGNORE_INSERTS;
    HMODULE winhttpMod = GetModuleHandleW(L"winhttp.dll");
    const DWORD len = FormatMessageW(flags, winhttpMod, err, 0, reinterpret_cast<LPWSTR>(&msg), 0, nullptr);
    std::wstring res;
    if (len > 0 && msg) {
        res.assign(msg, len);
        while (!res.empty() && (res.back() == L'\r' || res.back() == L'\n' || res.back() == L' ')) {
            res.pop_back();
        }
        LocalFree(msg);
    } else {
        res = L"WinHTTP hata kodu: " + std::to_wstring(err);
    }
    return res;
}

bool CrackUrl(const std::wstring& url, ParsedUrl& out) {
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    uc.dwHostNameLength = static_cast<DWORD>(-1);
    uc.dwUrlPathLength = static_cast<DWORD>(-1);
    uc.dwExtraInfoLength = static_cast<DWORD>(-1);

    if (!WinHttpCrackUrl(url.c_str(), static_cast<DWORD>(url.size()), 0, &uc)) {
        return false;
    }

    if (uc.nScheme == INTERNET_SCHEME_HTTPS) {
        out.isHttps = true;
    } else if (uc.nScheme == INTERNET_SCHEME_HTTP) {
        out.isHttps = false;
    } else {
        return false;
    }

    if (!uc.lpszHostName || uc.dwHostNameLength == 0) {
        return false;
    }

    out.host.assign(uc.lpszHostName, uc.dwHostNameLength);
    out.port = uc.nPort;
    out.pathAndQuery.clear();
    if (uc.lpszUrlPath && uc.dwUrlPathLength > 0) {
        out.pathAndQuery.append(uc.lpszUrlPath, uc.dwUrlPathLength);
    } else {
        out.pathAndQuery = L"/";
    }
    if (uc.lpszExtraInfo && uc.dwExtraInfoLength > 0) {
        out.pathAndQuery.append(uc.lpszExtraInfo, uc.dwExtraInfoLength);
    }
    return true;
}

std::wstring ResolveRedirectUrl(const std::wstring& baseUrl, const std::wstring& location) {
    if (location.rfind(L"http://", 0) == 0 || location.rfind(L"https://", 0) == 0) {
        return location;
    }
    ParsedUrl parsed{};
    if (!CrackUrl(baseUrl, parsed)) {
        return location;
    }
    std::wstring origin = (parsed.isHttps ? L"https://" : L"http://") + parsed.host;
    const bool isDefaultPort = (parsed.isHttps && parsed.port == 443) || (!parsed.isHttps && parsed.port == 80);
    if (!isDefaultPort) {
        origin += L":" + std::to_wstring(parsed.port);
    }
    if (!location.empty() && location.front() == L'/') {
        return origin + location;
    }
    const auto slash = parsed.pathAndQuery.rfind(L'/');
    const std::wstring dir = (slash == std::wstring::npos) ? L"/" : parsed.pathAndQuery.substr(0, slash + 1);
    return origin + dir + location;
}

bool EqualsIgnoreCase(const std::wstring& a, const std::wstring& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        wchar_t ca = a[i];
        wchar_t cb = b[i];
        if (ca >= L'A' && ca <= L'Z') ca = ca - L'A' + L'a';
        if (cb >= L'A' && cb <= L'Z') cb = cb - L'A' + L'a';
        if (ca != cb) return false;
    }
    return true;
}

bool QueryHeaderString(HINTERNET request, DWORD queryFlag, std::wstring& out) {
    DWORD sizeBytes = 0;
    WinHttpQueryHeaders(request, queryFlag, WINHTTP_HEADER_NAME_BY_INDEX, nullptr, &sizeBytes, WINHTTP_NO_HEADER_INDEX);
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || sizeBytes == 0) {
        return false;
    }
    std::wstring buf(sizeBytes / sizeof(wchar_t), L'\0');
    if (!WinHttpQueryHeaders(request, queryFlag, WINHTTP_HEADER_NAME_BY_INDEX, buf.data(), &sizeBytes, WINHTTP_NO_HEADER_INDEX)) {
        return false;
    }
    while (!buf.empty() && buf.back() == L'\0') {
        buf.pop_back();
    }
    out = std::move(buf);
    return true;
}

bool IsTransientHttpStatus(int statusCode) {
    return statusCode == 408 || statusCode == 429 ||
           statusCode == 500 || statusCode == 502 ||
           statusCode == 503 || statusCode == 504;
}

bool SleepWithCancel(int totalMs, const std::atomic<bool>* cancelFlag) {
    int elapsed = 0;
    while (elapsed < totalMs) {
        if (cancelFlag && cancelFlag->load(std::memory_order_relaxed)) {
            return false;
        }
        const int slice = std::min(50, totalMs - elapsed);
        Sleep(static_cast<DWORD>(slice));
        elapsed += slice;
    }
    return !(cancelFlag && cancelFlag->load(std::memory_order_relaxed));
}

bool OpenAndSendRequest(
    const std::wstring& initialUrl,
    const std::vector<HttpHeader>& headers,
    bool bypassCache,
    bool allowAutoDecompress,
    DWORD accessType,
    ScopedWinHttp& outSession,
    ScopedWinHttp& outConnect,
    ScopedWinHttp& outRequest,
    int& outStatusCode,
    std::uint64_t& outContentLength,
    const std::atomic<bool>* cancelFlag,
    std::wstring* outError) {

    outStatusCode = 0;
    outSession = ScopedWinHttp(WinHttpOpen(
        L"CppAutoPatcher/1.0",
        accessType,
        WINHTTP_NO_PROXY_NAME,
        WINHTTP_NO_PROXY_BYPASS,
        0));
    if (!outSession) {
        if (outError) *outError = L"WinHttpOpen basarisiz: " + FormatHttpWin32Error(GetLastError());
        return false;
    }

    WinHttpSetTimeouts(outSession.h, 10000, 15000, 30000, 30000);

    ParsedUrl initialParsed{};
    if (!CrackUrl(initialUrl, initialParsed)) {
        if (outError) *outError = L"Gecersiz URL: " + initialUrl;
        return false;
    }

    std::wstring currentUrl = initialUrl;
    constexpr int kMaxRedirects = 8;

    for (int hop = 0; hop <= kMaxRedirects; ++hop) {
        if (cancelFlag && cancelFlag->load(std::memory_order_relaxed)) {
            if (outError) *outError = L"Islem iptal edildi.";
            return false;
        }

        ParsedUrl parsed{};
        if (!CrackUrl(currentUrl, parsed)) {
            if (outError) *outError = L"Yonlendirme URL'si gecersiz: " + currentUrl;
            return false;
        }

        // Guvenlik: HTTPS'den duz HTTP'ye dusmeye izin verme
        if (initialParsed.isHttps && !parsed.isHttps) {
            if (outError) *outError = L"Guvenlik engeli: HTTPS -> HTTP yonlendirmesi reddedildi.";
            return false;
        }

        ScopedWinHttp connect(WinHttpConnect(outSession.h, parsed.host.c_str(), parsed.port, 0));
        if (!connect) {
            if (outError) *outError = L"Baglanti kurulamadi (" + parsed.host + L"): " + FormatHttpWin32Error(GetLastError());
            return false;
        }

        const DWORD reqFlags =
            (parsed.isHttps ? WINHTTP_FLAG_SECURE : 0U) |
            (bypassCache ? WINHTTP_FLAG_REFRESH : 0U);
        ScopedWinHttp request(WinHttpOpenRequest(
            connect.h,
            L"GET",
            parsed.pathAndQuery.c_str(),
            nullptr,
            WINHTTP_NO_REFERER,
            WINHTTP_DEFAULT_ACCEPT_TYPES,
            reqFlags));
        if (!request) {
            if (outError) *outError = L"HTTP istegi olusturulamadi: " + FormatHttpWin32Error(GetLastError());
            return false;
        }

        // Yonlendirmeleri elle yonetiyoruz ki host degisince Authorization basligi sizmasin (S3/Azure presigned 400 hatasi onlenir)
        DWORD redirectPolicy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
        WinHttpSetOption(request.h, WINHTTP_OPTION_REDIRECT_POLICY, &redirectPolicy, sizeof(redirectPolicy));

#ifdef WINHTTP_OPTION_DECOMPRESSION
        if (allowAutoDecompress) {
            DWORD decompFlags = WINHTTP_DECOMPRESSION_FLAG_ALL;
            WinHttpSetOption(request.h, WINHTTP_OPTION_DECOMPRESSION, &decompFlags, sizeof(decompFlags));
        }
#else
        (void)allowAutoDecompress;
#endif

        const bool sameOriginHost = EqualsIgnoreCase(parsed.host, initialParsed.host);
        for (const auto& h : headers) {
            if (!sameOriginHost && EqualsIgnoreCase(h.name, L"Authorization")) {
                continue;
            }
            const std::wstring line = h.name + L": " + h.value;
            WinHttpAddRequestHeaders(
                request.h,
                line.c_str(),
                static_cast<DWORD>(line.size()),
                WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
        }

        if (bypassCache) {
            static constexpr wchar_t kNoCacheHdr1[] = L"Cache-Control: no-cache, no-store, max-age=0";
            static constexpr wchar_t kNoCacheHdr2[] = L"Pragma: no-cache";
            WinHttpAddRequestHeaders(request.h, kNoCacheHdr1, static_cast<DWORD>(wcslen(kNoCacheHdr1)), WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
            WinHttpAddRequestHeaders(request.h, kNoCacheHdr2, static_cast<DWORD>(wcslen(kNoCacheHdr2)), WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
        }

        if (!WinHttpSendRequest(request.h, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0)) {
            if (outError) *outError = L"Istek gonderilemedi: " + FormatHttpWin32Error(GetLastError());
            return false;
        }

        if (!WinHttpReceiveResponse(request.h, nullptr)) {
            if (outError) *outError = L"Sunucu yaniti alinamadi: " + FormatHttpWin32Error(GetLastError());
            return false;
        }

        DWORD statusCode = 0;
        DWORD statusSize = sizeof(statusCode);
        if (!WinHttpQueryHeaders(
                request.h,
                WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                WINHTTP_HEADER_NAME_BY_INDEX,
                &statusCode,
                &statusSize,
                WINHTTP_NO_HEADER_INDEX)) {
            if (outError) *outError = L"HTTP durum kodu okunamadi.";
            return false;
        }

        if (statusCode == 301 || statusCode == 302 || statusCode == 303 || statusCode == 307 || statusCode == 308) {
            std::wstring location;
            if (!QueryHeaderString(request.h, WINHTTP_QUERY_LOCATION, location) || location.empty()) {
                if (outError) *outError = L"Yonlendirme Location basligi eksik.";
                return false;
            }
            currentUrl = ResolveRedirectUrl(currentUrl, location);
            continue;
        }

        outStatusCode = static_cast<int>(statusCode);
        outContentLength = 0;
        std::wstring lenStr;
        if (QueryHeaderString(request.h, WINHTTP_QUERY_CONTENT_LENGTH, lenStr) && !lenStr.empty()) {
            try {
                outContentLength = std::stoull(lenStr);
            } catch (...) {
                outContentLength = 0;
            }
        }

        outConnect.h = connect.h;
        connect.h = nullptr;
        outRequest.h = request.h;
        request.h = nullptr;
        return true;
    }

    if (outError) *outError = L"Cok fazla HTTP yonlendirmesi.";
    return false;
}

bool DownloadToMemoryOnce(
    const std::wstring& url,
    const std::vector<HttpHeader>& headers,
    bool bypassCache,
    DWORD accessType,
    HttpResponse& outResponse,
    const std::atomic<bool>* cancelFlag,
    std::wstring* outError) {

    outResponse = {};

    ScopedWinHttp session;
    ScopedWinHttp connect;
    ScopedWinHttp request;
    std::uint64_t contentLength = 0;

    if (!OpenAndSendRequest(
            url, headers, bypassCache, true, accessType,
            session, connect, request, outResponse.statusCode, contentLength, cancelFlag, outError)) {
        return false;
    }

    if (contentLength > 0 && contentLength < 64ULL * 1024ULL * 1024ULL) {
        outResponse.body.reserve(static_cast<size_t>(contentLength));
    }

    std::vector<char> chunk(32 * 1024);
    for (;;) {
        if (cancelFlag && cancelFlag->load(std::memory_order_relaxed)) {
            if (outError) *outError = L"Islem iptal edildi.";
            return false;
        }

        DWORD available = 0;
        if (!WinHttpQueryDataAvailable(request.h, &available)) {
            if (outError) *outError = L"Veri durumu okunamadi: " + FormatHttpWin32Error(GetLastError());
            return false;
        }
        if (available == 0) {
            break;
        }

        if (available > chunk.size()) {
            chunk.resize(std::min<DWORD>(available, 256 * 1024));
        }

        DWORD bytesRead = 0;
        const DWORD toRead = std::min<DWORD>(available, static_cast<DWORD>(chunk.size()));
        if (!WinHttpReadData(request.h, chunk.data(), toRead, &bytesRead)) {
            if (outError) *outError = L"Veri okuma hatasi: " + FormatHttpWin32Error(GetLastError());
            return false;
        }
        if (bytesRead == 0) {
            break;
        }
        outResponse.body.append(chunk.data(), bytesRead);
    }

    return true;
}

} // namespace

bool HttpClient::DownloadToMemory(
    const std::wstring& url,
    const std::vector<HttpHeader>& headers,
    HttpResponse& outResponse,
    const std::atomic<bool>* cancelFlag,
    std::wstring* outError,
    bool bypassCache) const {

    static constexpr DWORD kProxyModes[] = {
        WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
        WINHTTP_ACCESS_TYPE_NO_PROXY
    };
    static constexpr int kRetryDelaysMs[] = {150, 350};

    HttpResponse lastResp;
    std::wstring lastErr;

    for (size_t attempt = 0; attempt < 3; ++attempt) {
        if (cancelFlag && cancelFlag->load(std::memory_order_relaxed)) {
            outResponse = {};
            if (outError) *outError = L"Islem iptal edildi.";
            return false;
        }

        HttpResponse resp;
        std::wstring err;
        const bool transportOk = DownloadToMemoryOnce(url, headers, bypassCache, kProxyModes[attempt], resp, cancelFlag, &err);
        if (transportOk) {
            if (!IsTransientHttpStatus(resp.statusCode) || attempt == 2) {
                outResponse = std::move(resp);
                if (outError) *outError = err;
                return true;
            }
            lastResp = std::move(resp);
            lastErr = L"HTTP " + std::to_wstring(lastResp.statusCode);
        } else {
            if (cancelFlag && cancelFlag->load(std::memory_order_relaxed)) {
                outResponse = {};
                if (outError) *outError = err;
                return false;
            }
            lastErr = err;
        }

        if (attempt < 2) {
            if (!SleepWithCancel(kRetryDelaysMs[attempt], cancelFlag)) {
                outResponse = {};
                if (outError) *outError = L"Islem iptal edildi.";
                return false;
            }
        }
    }

    if (lastResp.statusCode > 0) {
        outResponse = std::move(lastResp);
        return true;
    }
    outResponse = {};
    if (outError) *outError = lastErr;
    return false;
}

bool ParseContentRangeHeader(const std::wstring& hdr, std::uint64_t expectedStart, std::uint64_t& outTotalSize) {
    outTotalSize = 0;
    // Ornek: "bytes 1024-4095/4096" veya "bytes 1024-4095/*"
    std::wstring s = hdr;
    for (wchar_t& c : s) {
        if (c >= L'A' && c <= L'Z') c = c - L'A' + L'a';
    }
    const std::wstring prefix = L"bytes ";
    const size_t pos = s.find(prefix);
    if (pos == std::wstring::npos) return false;
    s = s.substr(pos + prefix.size());

    const size_t dash = s.find(L'-');
    if (dash == std::wstring::npos) return false;
    std::uint64_t start = 0;
    try {
        start = std::stoull(s.substr(0, dash));
    } catch (...) {
        return false;
    }
    if (start != expectedStart) return false;

    const size_t slash = s.find(L'/', dash + 1);
    if (slash != std::wstring::npos && slash + 1 < s.size() && s[slash + 1] != L'*') {
        try {
            outTotalSize = std::stoull(s.substr(slash + 1));
        } catch (...) {
            outTotalSize = 0;
        }
    }
    return true;
}

bool HttpClient::DownloadToFile(
    const std::wstring& url,
    const std::vector<HttpHeader>& headers,
    const std::filesystem::path& destPath,
    int& outStatusCode,
    const DownloadProgressCallback& progressCb,
    const std::atomic<bool>* cancelFlag,
    std::wstring* outError,
    std::uint64_t resumeFromOffset) const {

    outStatusCode = 0;

    std::vector<HttpHeader> reqHeaders = headers;
    if (resumeFromOffset > 0) {
        reqHeaders.push_back({L"Range", L"bytes=" + std::to_wstring(resumeFromOffset) + L"-"});
    }

    ScopedWinHttp session;
    ScopedWinHttp connect;
    ScopedWinHttp request;
    std::uint64_t contentLength = 0;

    if (!OpenAndSendRequest(
            url, reqHeaders, false, false, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
            session, connect, request, outStatusCode, contentLength, cancelFlag, outError)) {
        if (cancelFlag && cancelFlag->load(std::memory_order_relaxed)) {
            return false;
        }
        // WPAD proxy hatasi/gecikmesi durumunda dogrudan baglantiyla bir kez daha dene
        if (!OpenAndSendRequest(
                url, reqHeaders, false, false, WINHTTP_ACCESS_TYPE_NO_PROXY,
                session, connect, request, outStatusCode, contentLength, cancelFlag, outError)) {
            return false;
        }
    }

    if (outStatusCode < 200 || outStatusCode >= 300) {
        if (outError) {
            *outError = L"HTTP hatası: " + std::to_wstring(outStatusCode);
        }
        return false;
    }

    bool appending = false;
    std::uint64_t startOffset = 0;
    std::uint64_t totalBytes = contentLength;

    if (resumeFromOffset > 0 && outStatusCode == 206) {
        std::wstring crHdr;
        std::uint64_t fullSize = 0;
        if (QueryHeaderString(request.h, WINHTTP_QUERY_CONTENT_RANGE, crHdr) &&
            ParseContentRangeHeader(crHdr, resumeFromOffset, fullSize)) {
            appending = true;
            startOffset = resumeFromOffset;
            if (fullSize > 0) {
                totalBytes = fullSize;
            } else if (contentLength > 0) {
                totalBytes = resumeFromOffset + contentLength;
            }
        } else {
            if (outError) *outError = L"Sunucu geçersiz Content-Range başlığı döndürdü.";
            return false;
        }
    }

    std::error_code ec;
    if (destPath.has_parent_path()) {
        std::filesystem::create_directories(destPath.parent_path(), ec);
    }

    ScopedWinFile file;
    file.h = CreateFileW(
        destPath.c_str(),
        GENERIC_WRITE,
        0,
        nullptr,
        appending ? OPEN_ALWAYS : CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);

    if (file.h == INVALID_HANDLE_VALUE) {
        if (outError) *outError = L"Hedef dosya oluşturulamadı: " + FormatHttpWin32Error(GetLastError());
        return false;
    }

    if (appending) {
        LARGE_INTEGER li{};
        li.QuadPart = static_cast<LONGLONG>(startOffset);
        if (!SetFilePointerEx(file.h, li, nullptr, FILE_BEGIN)) {
            if (outError) *outError = L"Dosya konumuna atlanamadı: " + FormatHttpWin32Error(GetLastError());
            return false;
        }
    }

    std::vector<char> buffer(64 * 1024);
    std::uint64_t newlyDownloaded = 0;
    std::uint64_t totalWrittenSoFar = startOffset;
    const auto startTime = std::chrono::steady_clock::now();
    auto lastNotify = startTime;

    if (progressCb) {
        progressCb(totalWrittenSoFar, totalBytes, 0.0);
    }

    for (;;) {
        if (cancelFlag && cancelFlag->load(std::memory_order_relaxed)) {
            FlushFileBuffers(file.h);
            if (outError) *outError = L"İndirme iptal edildi.";
            return false;
        }

        DWORD available = 0;
        if (!WinHttpQueryDataAvailable(request.h, &available)) {
            FlushFileBuffers(file.h);
            if (outError) *outError = L"Veri durumu okunamadı: " + FormatHttpWin32Error(GetLastError());
            return false;
        }
        if (available == 0) {
            break;
        }

        DWORD remaining = available;
        while (remaining > 0) {
            if (cancelFlag && cancelFlag->load(std::memory_order_relaxed)) {
                FlushFileBuffers(file.h);
                if (outError) *outError = L"İndirme iptal edildi.";
                return false;
            }

            const DWORD toRead = std::min<DWORD>(remaining, static_cast<DWORD>(buffer.size()));
            DWORD bytesRead = 0;
            if (!WinHttpReadData(request.h, buffer.data(), toRead, &bytesRead)) {
                FlushFileBuffers(file.h);
                if (outError) *outError = L"İndirme okuma hatası: " + FormatHttpWin32Error(GetLastError());
                return false;
            }
            if (bytesRead == 0) {
                remaining = 0;
                break;
            }

            DWORD written = 0;
            if (!WriteFile(file.h, buffer.data(), bytesRead, &written, nullptr) || written != bytesRead) {
                if (outError) *outError = L"Dosyaya yazma hatası: " + FormatHttpWin32Error(GetLastError());
                return false;
            }

            newlyDownloaded += bytesRead;
            totalWrittenSoFar += bytesRead;
            remaining -= bytesRead;

            const auto now = std::chrono::steady_clock::now();
            if (progressCb && std::chrono::duration_cast<std::chrono::milliseconds>(now - lastNotify).count() >= 50) {
                const double elapsed = std::chrono::duration<double>(now - startTime).count();
                const double speed = (elapsed > 0.05) ? (static_cast<double>(newlyDownloaded) / elapsed) : 0.0;
                progressCb(totalWrittenSoFar, totalBytes, speed);
                lastNotify = now;
            }
        }
    }

    // Content-Length bildirildiyse eksik erken baglanti kopmasini yakala!
    if (contentLength > 0 && newlyDownloaded < contentLength) {
        FlushFileBuffers(file.h);
        if (outError) {
            *outError = L"Bağlantı erken kesildi (" + std::to_wstring(newlyDownloaded) + L"/" + std::to_wstring(contentLength) + L" bayt).";
        }
        return false;
    }

    FlushFileBuffers(file.h);

    if (progressCb) {
        const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - startTime).count();
        const double speed = (elapsed > 0.01) ? (static_cast<double>(newlyDownloaded) / elapsed) : 0.0;
        progressCb(totalWrittenSoFar, totalBytes > 0 ? totalBytes : totalWrittenSoFar, speed);
    }

    return true;
}

bool WriteFileBytesAtomically(
    const std::filesystem::path& targetPath,
    const std::string& bytes,
    const std::wstring& tempSuffix,
    std::wstring* outError) {

    std::error_code ec;
    if (targetPath.has_parent_path()) {
        std::filesystem::create_directories(targetPath.parent_path(), ec);
        if (ec) {
            if (outError) *outError = L"Klasör oluşturulamadı: " + targetPath.parent_path().wstring();
            return false;
        }
    }

    const std::wstring suffix = tempSuffix.empty() ? L".tmp" : tempSuffix;
    const std::filesystem::path tempPath(targetPath.wstring() + suffix);

    {
        ScopedWinFile file;
        file.h = CreateFileW(
            tempPath.c_str(),
            GENERIC_WRITE,
            0,
            nullptr,
            CREATE_ALWAYS,
            FILE_ATTRIBUTE_NORMAL,
            nullptr);
        if (file.h == INVALID_HANDLE_VALUE) {
            if (outError) *outError = L"Geçici dosya oluşturulamadı: " + FormatHttpWin32Error(GetLastError());
            return false;
        }

        size_t offset = 0;
        while (offset < bytes.size()) {
            const DWORD chunk = static_cast<DWORD>(std::min<size_t>(bytes.size() - offset, 1024U * 1024U));
            DWORD written = 0;
            if (!WriteFile(file.h, bytes.data() + offset, chunk, &written, nullptr) || written != chunk) {
                if (outError) *outError = L"Dosyaya yazma hatası: " + FormatHttpWin32Error(GetLastError());
                file.h = (CloseHandle(file.h), INVALID_HANDLE_VALUE);
                DeleteFileW(tempPath.c_str());
                return false;
            }
            offset += written;
        }

        FlushFileBuffers(file.h);
    }

    if (!MoveFileExW(tempPath.c_str(), targetPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        const DWORD moveErr = GetLastError();
        DeleteFileW(tempPath.c_str());
        if (outError) *outError = L"Dosya güncellenemedi: " + FormatHttpWin32Error(moveErr);
        return false;
    }

    return true;
}

} // namespace patcher
