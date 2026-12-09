#include "http_client.hpp"
#include "config.hpp"
#include "diag_logger.hpp"

#ifndef _WINSOCK_DEPRECATED_NO_WARNINGS
#define _WINSOCK_DEPRECATED_NO_WARNINGS
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <winhttp.h>
#include <windns.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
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
        res += L" [kod=" + std::to_wstring(err) + L"]";
    } else {
        res = L"WinHTTP hata kodu: " + std::to_wstring(err);
    }
    return res;
}

const wchar_t* ProxyModeName(DWORD accessType) {
    switch (accessType) {
        case WINHTTP_ACCESS_TYPE_NO_PROXY:        return L"NO_PROXY";
        case WINHTTP_ACCESS_TYPE_DEFAULT_PROXY:   return L"DEFAULT_PROXY";
        case WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY: return L"AUTOMATIC_PROXY";
        default:                                  return L"OTHER_PROXY";
    }
}

std::wstring SafeUrlForLog(const std::wstring& url) {
    const auto q = url.find(L'?');
    return (q == std::wstring::npos) ? url : (url.substr(0, q) + L"?<query>");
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

std::vector<DWORD> GetPreferredProxyModes() {
    WINHTTP_CURRENT_USER_IE_PROXY_CONFIG ieCfg{};
    const bool gotCfg = (WinHttpGetIEProxyConfigForCurrentUser(&ieCfg) != FALSE);
    const bool hasExplicitProxyOrPac =
        gotCfg &&
        ((ieCfg.lpszProxy != nullptr && ieCfg.lpszProxy[0] != L'\0') ||
         (ieCfg.lpszAutoConfigUrl != nullptr && ieCfg.lpszAutoConfigUrl[0] != L'\0'));
    if (gotCfg) {
        if (ieCfg.lpszAutoConfigUrl) GlobalFree(ieCfg.lpszAutoConfigUrl);
        if (ieCfg.lpszProxy) GlobalFree(ieCfg.lpszProxy);
        if (ieCfg.lpszProxyBypass) GlobalFree(ieCfg.lpszProxyBypass);
    }

    if (hasExplicitProxyOrPac) {
        return {
            WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
            WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
            WINHTTP_ACCESS_TYPE_NO_PROXY,
            WINHTTP_ACCESS_TYPE_NO_PROXY
        };
    }

    // Normal sistemlerde WPAD acilis gecikmesini onlemek icin once dogrudan baglanti dene
    return {
        WINHTTP_ACCESS_TYPE_NO_PROXY,
        WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
        WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_ACCESS_TYPE_NO_PROXY
    };
}

std::mutex g_dnsOverrideMutex;
std::unordered_map<std::wstring, std::wstring> g_dnsOverrides;

std::wstring ToLowerAscii(std::wstring s) {
    for (wchar_t& c : s) {
        if (c >= L'A' && c <= L'Z') {
            c = c - L'A' + L'a';
        }
    }
    return s;
}

std::wstring FormatIp4Address(IP4_ADDRESS ip) {
    return std::to_wstring(ip & 0xFF) + L"." +
           std::to_wstring((ip >> 8) & 0xFF) + L"." +
           std::to_wstring((ip >> 16) & 0xFF) + L"." +
           std::to_wstring((ip >> 24) & 0xFF);
}

bool TryDnsQueryA(const std::wstring& host, PIP4_ARRAY serverList, DWORD flags, std::wstring& outIp, DNS_STATUS& outStatus) {
    outIp.clear();
    PDNS_RECORDW rec = nullptr;
    outStatus = DnsQuery_W(host.c_str(), DNS_TYPE_A, flags, serverList, &rec, nullptr);
    if (outStatus == ERROR_SUCCESS && rec != nullptr) {
        for (PDNS_RECORDW p = rec; p != nullptr; p = p->pNext) {
            if (p->wType == DNS_TYPE_A && p->Flags.S.Section == DnsSectionAnswer) {
                outIp = FormatIp4Address(p->Data.A.IpAddress);
                break;
            }
        }
        if (outIp.empty()) {
            for (PDNS_RECORDW p = rec; p != nullptr; p = p->pNext) {
                if (p->wType == DNS_TYPE_A) {
                    outIp = FormatIp4Address(p->Data.A.IpAddress);
                    break;
                }
            }
        }
    }
    if (rec != nullptr) {
        DnsRecordListFree(rec, DnsFreeRecordList);
    }
    return !outIp.empty();
}

// Windows dnscache negatif onbellegini ve bozuk IPv6 DNS sunucularini atlayarak IPv4 A kaydi cozer.
bool ResolveHostIPv4WithDnsApi(const std::wstring& host, std::wstring& outIp, std::wstring& outSource) {
    outIp.clear();
    outSource.clear();

    {
        std::lock_guard<std::mutex> lock(g_dnsOverrideMutex);
        auto it = g_dnsOverrides.find(ToLowerAscii(host));
        if (it != g_dnsOverrides.end() && !it->second.empty()) {
            outIp = it->second;
            outSource = L"test-override";
            return true;
        }
    }

    DNS_STATUS stSys = 0;
    if (TryDnsQueryA(host, nullptr, DNS_QUERY_BYPASS_CACHE | DNS_QUERY_WIRE_ONLY, outIp, stSys)) {
        outSource = L"sys-wire";
        return true;
    }

    IP4_ARRAY cfDns{};
    cfDns.AddrCount = 1;
    cfDns.AddrArray[0] = 0x01010101; // 1.1.1.1
    DNS_STATUS stCf = 0;
    if (TryDnsQueryA(host, &cfDns, DNS_QUERY_BYPASS_CACHE | DNS_QUERY_NO_HOSTS_FILE, outIp, stCf)) {
        outSource = L"dns-1.1.1.1";
        return true;
    }

    IP4_ARRAY ggDns{};
    ggDns.AddrCount = 1;
    ggDns.AddrArray[0] = 0x08080808; // 8.8.8.8
    DNS_STATUS stGg = 0;
    if (TryDnsQueryA(host, &ggDns, DNS_QUERY_BYPASS_CACHE | DNS_QUERY_NO_HOSTS_FILE, outIp, stGg)) {
        outSource = L"dns-8.8.8.8";
        return true;
    }

    DiagLog(
        DiagLevel::Warn,
        L"DNS",
        L"WinDNS IPv4 cozumleme basarisiz host=" + host +
            L" st_sys=" + std::to_wstring(stSys) +
            L" st_1.1.1.1=" + std::to_wstring(stCf) +
            L" st_8.8.8.8=" + std::to_wstring(stGg));
    return false;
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

bool SendAllBytes(SOCKET s, const char* data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        const int chunk = static_cast<int>(std::min<size_t>(len - sent, 64U * 1024U));
        const int n = send(s, data + sent, chunk, 0);
        if (n <= 0) {
            return false;
        }
        sent += static_cast<size_t>(n);
    }
    return true;
}

bool StartsWithIgnoreCaseAscii(const std::string& s, const char* prefix) {
    const size_t pLen = std::strlen(prefix);
    if (s.size() < pLen) return false;
    for (size_t i = 0; i < pLen; ++i) {
        char a = s[i];
        char b = prefix[i];
        if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = static_cast<char>(b - 'A' + 'a');
        if (a != b) return false;
    }
    return true;
}

// Win10 gibi WINHTTP_OPTION_RESOLUTION_HOSTNAME (165) desteklemeyen sistemlerde,
// TLS SNI + sertifika dogrulamasini bozmadan cozulmus IPv4'e dogrudan baglanan gecici yerel relay.
class LoopbackDnsBypassProxy {
public:
    LoopbackDnsBypassProxy(INTERNET_PORT targetPort, const std::wstring& resolvedIpW)
        : targetPort_(targetPort) {
        std::string ipAscii;
        ipAscii.reserve(resolvedIpW.size());
        for (wchar_t ch : resolvedIpW) {
            if (ch >= 32 && ch < 127) {
                ipAscii.push_back(static_cast<char>(ch));
            }
        }
        validAddr_ = (inet_pton(AF_INET, ipAscii.c_str(), &resolvedAddr_) == 1);
    }

    ~LoopbackDnsBypassProxy() {
        Stop();
    }

    LoopbackDnsBypassProxy(const LoopbackDnsBypassProxy&) = delete;
    LoopbackDnsBypassProxy& operator=(const LoopbackDnsBypassProxy&) = delete;

    bool Start(std::wstring& outProxyStr) {
        outProxyStr.clear();
        if (!validAddr_) return false;

        WSADATA wsa{};
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
            return false;
        }
        wsaInit_ = true;

        listenSock_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (listenSock_ == INVALID_SOCKET) {
            Stop();
            return false;
        }

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        if (bind(listenSock_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
            Stop();
            return false;
        }
        if (listen(listenSock_, 8) == SOCKET_ERROR) {
            Stop();
            return false;
        }

        int len = sizeof(addr);
        if (getsockname(listenSock_, reinterpret_cast<sockaddr*>(&addr), &len) == SOCKET_ERROR) {
            Stop();
            return false;
        }
        localPort_ = ntohs(addr.sin_port);
        outProxyStr = L"127.0.0.1:" + std::to_wstring(localPort_);

        acceptThread_ = std::thread([this]() { AcceptLoop(); });
        return true;
    }

    void Stop() {
        stop_.store(true, std::memory_order_release);
        if (listenSock_ != INVALID_SOCKET) {
            closesocket(listenSock_);
            listenSock_ = INVALID_SOCKET;
        }
        {
            std::lock_guard<std::mutex> lk(sockMu_);
            for (SOCKET s : activeSockets_) {
                if (s != INVALID_SOCKET) {
                    shutdown(s, SD_BOTH);
                }
            }
        }
        if (acceptThread_.joinable()) {
            acceptThread_.join();
        }
        for (auto& t : workers_) {
            if (t.joinable()) {
                t.join();
            }
        }
        workers_.clear();
        if (wsaInit_) {
            WSACleanup();
            wsaInit_ = false;
        }
    }

private:
    void RegisterSocket(SOCKET s) {
        std::lock_guard<std::mutex> lk(sockMu_);
        activeSockets_.push_back(s);
    }

    void UnregisterAndCloseSocket(SOCKET& s) {
        if (s == INVALID_SOCKET) return;
        {
            std::lock_guard<std::mutex> lk(sockMu_);
            activeSockets_.erase(
                std::remove(activeSockets_.begin(), activeSockets_.end(), s),
                activeSockets_.end());
        }
        closesocket(s);
        s = INVALID_SOCKET;
    }

    SOCKET ConnectRemote() {
        SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (s == INVALID_SOCKET) return INVALID_SOCKET;
        RegisterSocket(s);

        u_long nonBlock = 1;
        ioctlsocket(s, FIONBIO, &nonBlock);

        sockaddr_in dst{};
        dst.sin_family = AF_INET;
        dst.sin_addr = resolvedAddr_;
        dst.sin_port = htons(targetPort_);

        int rc = connect(s, reinterpret_cast<const sockaddr*>(&dst), sizeof(dst));
        if (rc == SOCKET_ERROR) {
            const int wsaErr = WSAGetLastError();
            if (wsaErr != WSAEWOULDBLOCK) {
                UnregisterAndCloseSocket(s);
                return INVALID_SOCKET;
            }
            bool connected = false;
            for (int waitMs = 0; waitMs < 10000 && !stop_.load(std::memory_order_acquire); waitMs += 200) {
                fd_set wfds;
                fd_set efds;
                FD_ZERO(&wfds);
                FD_ZERO(&efds);
                FD_SET(s, &wfds);
                FD_SET(s, &efds);
                timeval tv{0, 200 * 1000};
                const int sel = select(0, nullptr, &wfds, &efds, &tv);
                if (sel > 0) {
                    int soErr = 0;
                    int soLen = sizeof(soErr);
                    if (getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&soErr), &soLen) == 0 &&
                        soErr == 0 && FD_ISSET(s, &wfds)) {
                        connected = true;
                    }
                    break;
                }
                if (sel == SOCKET_ERROR) {
                    break;
                }
            }
            if (!connected) {
                UnregisterAndCloseSocket(s);
                return INVALID_SOCKET;
            }
        }

        u_long block = 0;
        ioctlsocket(s, FIONBIO, &block);
        return s;
    }

    void RelayBidirectional(SOCKET client, SOCKET remote) {
        std::vector<char> buf(64 * 1024);
        bool clientOpen = true;
        bool remoteOpen = true;

        while (!stop_.load(std::memory_order_acquire) && (clientOpen || remoteOpen)) {
            fd_set rfds;
            FD_ZERO(&rfds);
            if (clientOpen) FD_SET(client, &rfds);
            if (remoteOpen) FD_SET(remote, &rfds);

            timeval tv{0, 250 * 1000};
            const int sel = select(0, &rfds, nullptr, nullptr, &tv);
            if (sel == SOCKET_ERROR) {
                break;
            }
            if (sel == 0) {
                continue;
            }

            if (clientOpen && FD_ISSET(client, &rfds)) {
                const int n = recv(client, buf.data(), static_cast<int>(buf.size()), 0);
                if (n > 0) {
                    if (!SendAllBytes(remote, buf.data(), static_cast<size_t>(n))) {
                        break;
                    }
                } else if (n == 0) {
                    shutdown(remote, SD_SEND);
                    clientOpen = false;
                } else {
                    break;
                }
            }

            if (remoteOpen && FD_ISSET(remote, &rfds)) {
                const int n = recv(remote, buf.data(), static_cast<int>(buf.size()), 0);
                if (n > 0) {
                    if (!SendAllBytes(client, buf.data(), static_cast<size_t>(n))) {
                        break;
                    }
                } else if (n == 0) {
                    shutdown(client, SD_SEND);
                    remoteOpen = false;
                } else {
                    break;
                }
            }
        }
    }

    void HandleClient(SOCKET client) {
        RegisterSocket(client);

        DWORD rcvTimeoutMs = 15000;
        setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&rcvTimeoutMs), sizeof(rcvTimeoutMs));

        std::string reqBuf;
        size_t hdrEnd = std::string::npos;
        char tmp[4096];
        while (!stop_.load(std::memory_order_acquire) && reqBuf.size() < 32768) {
            const int n = recv(client, tmp, sizeof(tmp), 0);
            if (n <= 0) {
                break;
            }
            reqBuf.append(tmp, static_cast<size_t>(n));
            hdrEnd = reqBuf.find("\r\n\r\n");
            if (hdrEnd != std::string::npos) {
                break;
            }
        }

        if (hdrEnd == std::string::npos) {
            UnregisterAndCloseSocket(client);
            return;
        }

        rcvTimeoutMs = 0;
        setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&rcvTimeoutMs), sizeof(rcvTimeoutMs));

        const size_t lineEnd = reqBuf.find("\r\n");
        const std::string firstLine = (lineEnd == std::string::npos) ? reqBuf.substr(0, hdrEnd) : reqBuf.substr(0, lineEnd);

        SOCKET remote = ConnectRemote();
        if (remote == INVALID_SOCKET) {
            static constexpr char kErr502[] = "HTTP/1.1 502 Bad Gateway\r\nConnection: close\r\nContent-Length: 0\r\n\r\n";
            SendAllBytes(client, kErr502, sizeof(kErr502) - 1);
            UnregisterAndCloseSocket(client);
            return;
        }

        const std::string leftover = reqBuf.substr(hdrEnd + 4);
        if (StartsWithIgnoreCaseAscii(firstLine, "CONNECT ")) {
            static constexpr char kConnEst[] = "HTTP/1.1 200 Connection Established\r\n\r\n";
            if (SendAllBytes(client, kConnEst, sizeof(kConnEst) - 1)) {
                if (leftover.empty() || SendAllBytes(remote, leftover.data(), leftover.size())) {
                    RelayBidirectional(client, remote);
                }
            }
        } else {
            const size_t sp1 = firstLine.find(' ');
            const size_t sp2 = (sp1 == std::string::npos) ? std::string::npos : firstLine.find(' ', sp1 + 1);
            std::string rewrittenFirst = firstLine;
            if (sp1 != std::string::npos && sp2 != std::string::npos) {
                const std::string method = firstLine.substr(0, sp1);
                const std::string uri = firstLine.substr(sp1 + 1, sp2 - sp1 - 1);
                const std::string ver = firstLine.substr(sp2 + 1);
                std::string relUri = uri;
                if (StartsWithIgnoreCaseAscii(uri, "http://")) {
                    const size_t slashPos = uri.find('/', 7);
                    relUri = (slashPos == std::string::npos) ? "/" : uri.substr(slashPos);
                }
                rewrittenFirst = method + " " + relUri + " " + ver;
            }

            std::string outReq = rewrittenFirst + "\r\n";
            if (lineEnd != std::string::npos && lineEnd + 2 <= hdrEnd) {
                size_t pos = lineEnd + 2;
                while (pos < hdrEnd) {
                    const size_t next = reqBuf.find("\r\n", pos);
                    const size_t endOfLine = (next == std::string::npos || next > hdrEnd) ? hdrEnd : next;
                    const std::string hLine = reqBuf.substr(pos, endOfLine - pos);
                    if (!StartsWithIgnoreCaseAscii(hLine, "Proxy-Connection:") &&
                        !StartsWithIgnoreCaseAscii(hLine, "Connection:")) {
                        outReq += hLine + "\r\n";
                    }
                    if (next == std::string::npos || next >= hdrEnd) {
                        break;
                    }
                    pos = next + 2;
                }
            }
            outReq += "Connection: close\r\n\r\n";
            outReq += leftover;

            if (SendAllBytes(remote, outReq.data(), outReq.size())) {
                RelayBidirectional(client, remote);
            }
        }

        UnregisterAndCloseSocket(remote);
        UnregisterAndCloseSocket(client);
    }

    void AcceptLoop() {
        while (!stop_.load(std::memory_order_acquire)) {
            SOCKET client = accept(listenSock_, nullptr, nullptr);
            if (client == INVALID_SOCKET) {
                break;
            }
            if (stop_.load(std::memory_order_acquire)) {
                closesocket(client);
                break;
            }
            workers_.emplace_back([this, client]() { HandleClient(client); });
        }
    }

    INTERNET_PORT targetPort_ = 0;
    in_addr resolvedAddr_{};
    bool validAddr_ = false;
    bool wsaInit_ = false;
    SOCKET listenSock_ = INVALID_SOCKET;
    uint16_t localPort_ = 0;
    std::atomic<bool> stop_{false};
    std::mutex sockMu_;
    std::vector<SOCKET> activeSockets_;
    std::thread acceptThread_;
    std::vector<std::thread> workers_;
};

bool OpenAndSendRequest(
    const std::wstring& initialUrl,
    const std::vector<HttpHeader>& headers,
    bool bypassCache,
    bool allowAutoDecompress,
    DWORD accessType,
    std::shared_ptr<LoopbackDnsBypassProxy>& outTunnel,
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
#ifdef WINHTTP_OPTION_IPV6_FAST_FALLBACK
    {
        BOOL fastFallback = TRUE;
        WinHttpSetOption(outSession.h, WINHTTP_OPTION_IPV6_FAST_FALLBACK, &fastFallback, sizeof(fastFallback));
    }
#endif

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
            const DWORD errCode = GetLastError();
            if (outError) *outError = L"Baglanti kurulamadi (" + parsed.host + L"): " + FormatHttpWin32Error(errCode);
            DiagLog(DiagLevel::Error, L"HTTP", L"WinHttpConnect FAIL hop=" + std::to_wstring(hop) + L" host=" + parsed.host + L" proxy=" + ProxyModeName(accessType) + L" err=" + std::to_wstring(errCode));
            return false;
        }

        const DWORD reqFlags =
            (parsed.isHttps ? WINHTTP_FLAG_SECURE : 0U) |
            (bypassCache ? WINHTTP_FLAG_REFRESH : 0U);
        const bool sameOriginHost = EqualsIgnoreCase(parsed.host, initialParsed.host);

        auto sendAndReceiveOnce = [&](HINTERNET connHandle, const std::wstring& resolutionIp, ScopedWinHttp& reqOut, DWORD& outErrCode) -> bool {
            outErrCode = 0;

            reqOut = ScopedWinHttp(WinHttpOpenRequest(
                connHandle,
                L"GET",
                parsed.pathAndQuery.c_str(),
                nullptr,
                WINHTTP_NO_REFERER,
                WINHTTP_DEFAULT_ACCEPT_TYPES,
                reqFlags));
            if (!reqOut) {
                outErrCode = GetLastError();
                if (outError) *outError = L"HTTP istegi olusturulamadi: " + FormatHttpWin32Error(outErrCode);
                DiagLog(DiagLevel::Error, L"HTTP", L"WinHttpOpenRequest FAIL hop=" + std::to_wstring(hop) + L" host=" + parsed.host + L" err=" + std::to_wstring(outErrCode));
                return false;
            }

            // Yonlendirmeleri elle yonetiyoruz ki host degisince Authorization basligi sizmasin (S3/Azure presigned 400 hatasi onlenir)
            DWORD redirectPolicy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
            WinHttpSetOption(reqOut.h, WINHTTP_OPTION_REDIRECT_POLICY, &redirectPolicy, sizeof(redirectPolicy));

#ifdef WINHTTP_OPTION_DECOMPRESSION
            if (allowAutoDecompress) {
                DWORD decompFlags = WINHTTP_DECOMPRESSION_FLAG_ALL;
                WinHttpSetOption(reqOut.h, WINHTTP_OPTION_DECOMPRESSION, &decompFlags, sizeof(decompFlags));
            }
#else
            (void)allowAutoDecompress;
#endif

            if (!resolutionIp.empty()) {
#ifdef WINHTTP_OPTION_RESOLUTION_HOSTNAME
                if (!WinHttpSetOption(
                        reqOut.h,
                        WINHTTP_OPTION_RESOLUTION_HOSTNAME,
                        const_cast<LPWSTR>(resolutionIp.c_str()),
                        static_cast<DWORD>((resolutionIp.size() + 1) * sizeof(wchar_t)))) {
                    outErrCode = GetLastError();
                    DiagLog(DiagLevel::Warn, L"DNS", L"WINHTTP_OPTION_RESOLUTION_HOSTNAME desteklenmedi/reddedildi host=" + parsed.host + L" ip=" + resolutionIp + L" err=" + std::to_wstring(outErrCode));
                    return false;
                }
#else
                return false;
#endif
            }

            for (const auto& h : headers) {
                if (!sameOriginHost && EqualsIgnoreCase(h.name, L"Authorization")) {
                    continue;
                }
                const std::wstring line = h.name + L": " + h.value;
                WinHttpAddRequestHeaders(
                    reqOut.h,
                    line.c_str(),
                    static_cast<DWORD>(line.size()),
                    WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
            }

            if (bypassCache) {
                static constexpr wchar_t kNoCacheHdr1[] = L"Cache-Control: no-cache, no-store, max-age=0";
                static constexpr wchar_t kNoCacheHdr2[] = L"Pragma: no-cache";
                WinHttpAddRequestHeaders(reqOut.h, kNoCacheHdr1, static_cast<DWORD>(wcslen(kNoCacheHdr1)), WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
                WinHttpAddRequestHeaders(reqOut.h, kNoCacheHdr2, static_cast<DWORD>(wcslen(kNoCacheHdr2)), WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
            }

            if (!WinHttpSendRequest(reqOut.h, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0)) {
                outErrCode = GetLastError();
                if (outError) *outError = L"Istek gonderilemedi (" + parsed.host + L"): " + FormatHttpWin32Error(outErrCode);
                DiagLog(DiagLevel::Warn, L"HTTP", L"WinHttpSendRequest FAIL hop=" + std::to_wstring(hop) + L" host=" + parsed.host + L" proxy=" + ProxyModeName(accessType) + L" err=" + std::to_wstring(outErrCode) + (resolutionIp.empty() ? L"" : (L" via_ip=" + resolutionIp)));
                return false;
            }

            if (!WinHttpReceiveResponse(reqOut.h, nullptr)) {
                outErrCode = GetLastError();
                if (outError) *outError = L"Sunucu yaniti alinamadi (" + parsed.host + L"): " + FormatHttpWin32Error(outErrCode);
                DiagLog(DiagLevel::Warn, L"HTTP", L"WinHttpReceiveResponse FAIL hop=" + std::to_wstring(hop) + L" host=" + parsed.host + L" proxy=" + ProxyModeName(accessType) + L" err=" + std::to_wstring(outErrCode) + (resolutionIp.empty() ? L"" : (L" via_ip=" + resolutionIp)));
                return false;
            }

            return true;
        };

        std::shared_ptr<LoopbackDnsBypassProxy> activeTunnel;
        ScopedWinHttp activeSession;
        ScopedWinHttp activeConnect = std::move(connect);
        ScopedWinHttp request;
        DWORD errCode = 0;

        if (!sendAndReceiveOnce(activeConnect.h, L"", request, errCode)) {
            if (errCode == ERROR_WINHTTP_NAME_NOT_RESOLVED &&
                !(cancelFlag && cancelFlag->load(std::memory_order_relaxed))) {
                std::wstring resolvedIp;
                std::wstring dnsSource;
                if (ResolveHostIPv4WithDnsApi(parsed.host, resolvedIp, dnsSource)) {
                    DiagLog(DiagLevel::Info, L"DNS", L"Fallback cozumu basarili hop=" + std::to_wstring(hop) + L" host=" + parsed.host + L" ip=" + resolvedIp + L" via=" + dnsSource);
                    ScopedWinHttp retryRequest;
                    DWORD retryErr = 0;
                    bool fallbackSucceeded = sendAndReceiveOnce(activeConnect.h, resolvedIp, retryRequest, retryErr);
                    if (fallbackSucceeded) {
                        request = std::move(retryRequest);
                    } else if (retryErr == ERROR_WINHTTP_INVALID_OPTION ||
                               retryErr == ERROR_INVALID_PARAMETER ||
                               retryErr == ERROR_WINHTTP_INCORRECT_HANDLE_TYPE ||
                               retryErr == 0) {
                        auto hopTunnel = std::make_shared<LoopbackDnsBypassProxy>(parsed.port, resolvedIp);
                        std::wstring proxyStr;
                        if (hopTunnel->Start(proxyStr)) {
                            ScopedWinHttp tunnelSession(WinHttpOpen(
                                L"CppAutoPatcher/1.0",
                                WINHTTP_ACCESS_TYPE_NAMED_PROXY,
                                proxyStr.c_str(),
                                WINHTTP_NO_PROXY_BYPASS,
                                0));
                            if (tunnelSession) {
                                WinHttpSetTimeouts(tunnelSession.h, 10000, 15000, 30000, 30000);
                                ScopedWinHttp tunnelConnect(WinHttpConnect(tunnelSession.h, parsed.host.c_str(), parsed.port, 0));
                                if (tunnelConnect) {
                                    ScopedWinHttp tunnelRequest;
                                    DWORD tunnelErr = 0;
                                    if (sendAndReceiveOnce(tunnelConnect.h, L"", tunnelRequest, tunnelErr)) {
                                        DiagLog(DiagLevel::Info, L"DNS", L"Loopback tunnel baglantisi basarili hop=" + std::to_wstring(hop) + L" host=" + parsed.host + L" ip=" + resolvedIp + L" via=" + dnsSource);
                                        activeTunnel = std::move(hopTunnel);
                                        activeSession = std::move(tunnelSession);
                                        activeConnect = std::move(tunnelConnect);
                                        request = std::move(tunnelRequest);
                                        fallbackSucceeded = true;
                                    }
                                }
                            }
                        }
                    }
                    if (!fallbackSucceeded) {
                        return false;
                    }
                } else {
                    return false;
                }
            } else {
                return false;
            }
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
            const std::wstring resolved = ResolveRedirectUrl(currentUrl, location);
            DiagLog(DiagLevel::Info, L"HTTP", L"Redirect hop=" + std::to_wstring(hop) + L" status=" + std::to_wstring(statusCode) + L" -> " + SafeUrlForLog(resolved));
            currentUrl = resolved;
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

        if (activeSession) {
            outSession = std::move(activeSession);
        }
        outTunnel = std::move(activeTunnel);
        outConnect = std::move(activeConnect);
        outRequest = std::move(request);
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

    std::shared_ptr<LoopbackDnsBypassProxy> tunnel;
    ScopedWinHttp session;
    ScopedWinHttp connect;
    ScopedWinHttp request;
    std::uint64_t contentLength = 0;

    if (!OpenAndSendRequest(
            url, headers, bypassCache, true, accessType,
            tunnel, session, connect, request, outResponse.statusCode, contentLength, cancelFlag, outError)) {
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

    const auto proxyModes = GetPreferredProxyModes();
    static constexpr int kRetryDelaysMs[] = {500, 1200, 2200};

    HttpResponse lastResp;
    std::wstring lastErr;

    for (size_t attempt = 0; attempt < proxyModes.size(); ++attempt) {
        if (cancelFlag && cancelFlag->load(std::memory_order_relaxed)) {
            outResponse = {};
            if (outError) *outError = L"Islem iptal edildi.";
            return false;
        }

        HttpResponse resp;
        std::wstring err;
        const auto t0 = std::chrono::steady_clock::now();
        const bool transportOk = DownloadToMemoryOnce(url, headers, bypassCache, proxyModes[attempt], resp, cancelFlag, &err);
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        DiagLog(
            transportOk && resp.statusCode >= 200 && resp.statusCode < 300 ? DiagLevel::Ok : DiagLevel::Warn,
            L"HTTP_MEM",
            L"attempt=" + std::to_wstring(attempt + 1) + L"/" + std::to_wstring(proxyModes.size()) +
                L" proxy=" + ProxyModeName(proxyModes[attempt]) +
                L" url=" + SafeUrlForLog(url) +
                L" ok=" + (transportOk ? L"1" : L"0") +
                L" status=" + std::to_wstring(resp.statusCode) +
                L" bytes=" + std::to_wstring(resp.body.size()) +
                L" ms=" + std::to_wstring(ms) +
                (err.empty() ? L"" : (L" err=" + err)));
        if (transportOk) {
            const bool isHardServer500 = (resp.statusCode == 500 && attempt >= 1);
            if (!IsTransientHttpStatus(resp.statusCode) || isHardServer500 || attempt + 1 >= proxyModes.size()) {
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

        if (attempt + 1 < proxyModes.size()) {
            const int delayMs = (transportOk && resp.statusCode == 500) ? 150 : kRetryDelaysMs[attempt];
            if (!SleepWithCancel(delayMs, cancelFlag)) {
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

    std::shared_ptr<LoopbackDnsBypassProxy> tunnel;
    ScopedWinHttp session;
    ScopedWinHttp connect;
    ScopedWinHttp request;
    std::uint64_t contentLength = 0;

    const auto dlProxyModes = GetPreferredProxyModes();
    bool sent = false;
    for (size_t i = 0; i < std::min<size_t>(2, dlProxyModes.size()); ++i) {
        if (OpenAndSendRequest(
                url, reqHeaders, false, false, dlProxyModes[i],
                tunnel, session, connect, request, outStatusCode, contentLength, cancelFlag, outError)) {
            sent = true;
            break;
        }
        if (cancelFlag && cancelFlag->load(std::memory_order_relaxed)) {
            return false;
        }
    }
    if (!sent) {
        DiagLog(DiagLevel::Error, L"HTTP_FILE", L"DownloadToFile connect FAILED url=" + SafeUrlForLog(url) + L" err=" + (outError ? *outError : L""));
        return false;
    }

    if (outStatusCode < 200 || outStatusCode >= 300) {
        if (outError) {
            *outError = L"HTTP hatası: " + std::to_wstring(outStatusCode);
        }
        DiagLog(DiagLevel::Warn, L"HTTP_FILE", L"DownloadToFile status=" + std::to_wstring(outStatusCode) + L" url=" + SafeUrlForLog(url));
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

void SetDnsFallbackOverrideForTest(const std::wstring& host, const std::wstring& resolvedIp) {
    const std::wstring key = ToLowerAscii(host);
    std::lock_guard<std::mutex> lock(g_dnsOverrideMutex);
    if (key.empty()) {
        g_dnsOverrides.clear();
        return;
    }
    if (resolvedIp.empty()) {
        g_dnsOverrides.erase(key);
    } else {
        g_dnsOverrides[key] = resolvedIp;
    }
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
