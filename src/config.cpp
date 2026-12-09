#include "config.hpp"

#include <windows.h>

#include <fstream>
#include <map>
#include <sstream>
#include <vector>

namespace patcher {

std::wstring Utf8ToWide(const std::string& utf8) {
    if (utf8.empty()) {
        return {};
    }
    const int needed = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (needed <= 0) {
        return {};
    }
    std::wstring result(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), result.data(), needed);
    return result;
}

std::string WideToUtf8(const std::wstring& wide) {
    if (wide.empty()) {
        return {};
    }
    const int needed = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) {
        return {};
    }
    std::string result(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), result.data(), needed, nullptr, nullptr);
    return result;
}

std::filesystem::path GetExecutablePath() {
    std::wstring buffer(MAX_PATH, L'\0');
    for (;;) {
        DWORD len = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (len == 0) {
            return {};
        }
        if (len < buffer.size() - 1) {
            buffer.resize(len);
            return std::filesystem::path(buffer);
        }
        buffer.resize(buffer.size() * 2);
    }
}

std::filesystem::path GetExecutableDirectory() {
    auto exePath = GetExecutablePath();
    if (exePath.empty()) {
        return std::filesystem::current_path();
    }
    return exePath.parent_path();
}

namespace {

std::string TrimAscii(const std::string& s) {
    size_t start = 0;
    while (start < s.size() && (s[start] == ' ' || s[start] == '\t' || s[start] == '\r' || s[start] == '\n')) {
        ++start;
    }
    size_t end = s.size();
    while (end > start && (s[end - 1] == ' ' || s[end - 1] == '\t' || s[end - 1] == '\r' || s[end - 1] == '\n')) {
        --end;
    }
    return s.substr(start, end - start);
}

std::wstring TrimWide(std::wstring s) {
    while (!s.empty() && (s.front() == L' ' || s.front() == L'\t' || s.front() == L'\r' || s.front() == L'\n')) {
        s.erase(s.begin());
    }
    while (!s.empty() && (s.back() == L' ' || s.back() == L'\t' || s.back() == L'\r' || s.back() == L'\n')) {
        s.pop_back();
    }
    return s;
}

bool ParseBool(const std::string& val, bool defaultVal) {
    auto t = TrimAscii(val);
    if (t == "1" || t == "true" || t == "TRUE" || t == "yes" || t == "evet") {
        return true;
    }
    if (t == "0" || t == "false" || t == "FALSE" || t == "no" || t == "hayir") {
        return false;
    }
    return defaultVal;
}

bool EqualsIgnoreCaseW(const std::wstring& a, const std::wstring& b) {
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

} // namespace

PatcherConfig LoadConfig(const std::filesystem::path& baseDir) {
    PatcherConfig cfg;
    if (!cfg.allowIniOverride) {
        return cfg;
    }

    const auto iniPath = baseDir / L"patcher.ini";
    std::ifstream in(iniPath, std::ios::binary);
    if (!in.is_open()) {
        return cfg;
    }

    bool hasManifestUrl = false;
    bool hasDownloadBaseUrl = false;
    bool hasLegacyRepoFields = false;
    std::map<int, PatchServer> indexedServers;

    std::string line;
    bool firstLine = true;
    while (std::getline(in, line)) {
        if (firstLine) {
            firstLine = false;
            if (line.size() >= 3 &&
                static_cast<unsigned char>(line[0]) == 0xEF &&
                static_cast<unsigned char>(line[1]) == 0xBB &&
                static_cast<unsigned char>(line[2]) == 0xBF) {
                line.erase(0, 3);
            }
        }
        auto trimmed = TrimAscii(line);
        if (trimmed.empty() || trimmed[0] == '#' || trimmed[0] == ';' || trimmed[0] == '[') {
            continue;
        }
        const auto eq = trimmed.find('=');
        if (eq == std::string::npos) {
            continue;
        }
        const auto key = TrimAscii(trimmed.substr(0, eq));
        const auto val = TrimAscii(trimmed.substr(eq + 1));

        if (key == "window_title") cfg.windowTitle = Utf8ToWide(val);
        else if (key == "manifest_url") { cfg.manifestUrl = Utf8ToWide(val); hasManifestUrl = true; }
        else if (key == "download_base_url") { cfg.downloadBaseUrl = NormalizeBaseUrlWithSlash(Utf8ToWide(val)); hasDownloadBaseUrl = true; }
        else if (key == "index_url") { cfg.indexHtmlUrl = TrimWide(Utf8ToWide(val)); }
        else if (key == "github_owner") { cfg.githubOwner = Utf8ToWide(val); hasLegacyRepoFields = true; }
        else if (key == "github_repo") { cfg.githubRepo = Utf8ToWide(val); hasLegacyRepoFields = true; }
        else if (key == "release_tag") { cfg.releaseTag = val.empty() ? L"latest" : Utf8ToWide(val); hasLegacyRepoFields = true; }
        else if (key == "manifest_file") { cfg.manifestFile = val.empty() ? L"crclist.txt" : Utf8ToWide(val); hasLegacyRepoFields = true; }
        else if (key == "launch_exe") cfg.launchExe = Utf8ToWide(val);
        else if (key == "launch_args") cfg.launchArgs = Utf8ToWide(val);
        else if (key == "config_exe") cfg.configExe = Utf8ToWide(val);
        else if (key == "config_args") cfg.configArgs = Utf8ToWide(val);
        else if (key == "language") cfg.language = ParseLanguageCode(val);
        else if (key == "github_token") cfg.githubToken = Utf8ToWide(val);
        else if (key == "api_base_url" && !val.empty()) { cfg.apiBaseUrl = Utf8ToWide(val); hasLegacyRepoFields = true; }
        else if (key == "web_base_url" && !val.empty()) { cfg.webBaseUrl = Utf8ToWide(val); hasLegacyRepoFields = true; }
        else if (key == "use_github_api") cfg.useGitHubApi = ParseBool(val, cfg.useGitHubApi);
        else if (key == "auto_check_on_startup") cfg.autoCheckOnStartup = ParseBool(val, cfg.autoCheckOnStartup);
        else if (key == "primary_server") {
            try {
                const int pIdx = std::stoi(val);
                if (pIdx >= 0) cfg.primaryServerIndex = static_cast<std::size_t>(pIdx);
            } catch (...) {
            }
        }
        else if (key.rfind("server_", 0) == 0) {
            const size_t us2 = key.find('_', 7);
            if (us2 != std::string::npos) {
                try {
                    const int idx = std::stoi(key.substr(7, us2 - 7));
                    const std::string field = key.substr(us2 + 1);
                    if (idx >= 1 && idx <= 100) {
                        auto& srv = indexedServers[idx];
                        if (field == "name") srv.name = Utf8ToWide(val);
                        else if (field == "manifest_url") srv.manifestUrl = TrimWide(Utf8ToWide(val));
                        else if (field == "download_base_url") srv.downloadBaseUrl = NormalizeBaseUrlWithSlash(Utf8ToWide(val));
                    }
                } catch (...) {
                }
            }
        }
    }

    if (hasLegacyRepoFields && !hasManifestUrl) {
        cfg.manifestUrl.clear();
        cfg.manifestUrl = GetEffectiveManifestUrl(cfg);
    }
    if (hasLegacyRepoFields && !hasDownloadBaseUrl) {
        cfg.downloadBaseUrl.clear();
        cfg.downloadBaseUrl = GetEffectiveDownloadBaseUrl(cfg);
    }

    if (!indexedServers.empty()) {
        cfg.servers.clear();
        int num = 1;
        for (auto& [idx, srv] : indexedServers) {
            if (srv.manifestUrl.empty() && !srv.downloadBaseUrl.empty()) {
                const std::wstring mfile = cfg.manifestFile.empty() ? L"crclist.txt" : cfg.manifestFile;
                srv.manifestUrl = srv.downloadBaseUrl + mfile;
            }
            if (srv.downloadBaseUrl.empty() && !srv.manifestUrl.empty()) {
                srv.downloadBaseUrl = ExtractBaseUrlFromManifestUrl(srv.manifestUrl);
            }
            if (!srv.manifestUrl.empty() || !srv.downloadBaseUrl.empty()) {
                if (srv.name.empty()) {
                    srv.name = L"Sunucu " + std::to_wstring(num);
                }
                cfg.servers.push_back(std::move(srv));
                ++num;
            }
        }
        if (!cfg.servers.empty()) {
            if (cfg.primaryServerIndex >= cfg.servers.size()) {
                cfg.primaryServerIndex = 0;
            }
            cfg.manifestUrl = cfg.servers[cfg.primaryServerIndex].manifestUrl;
            cfg.downloadBaseUrl = cfg.servers[cfg.primaryServerIndex].downloadBaseUrl;
        }
    } else if (hasManifestUrl || hasDownloadBaseUrl || hasLegacyRepoFields) {
        cfg.servers.clear();
        PatchServer primary;
        primary.name = L"Ana Sunucu";
        primary.manifestUrl = GetEffectiveManifestUrl(cfg);
        primary.downloadBaseUrl = GetEffectiveDownloadBaseUrl(cfg);
        if (!primary.manifestUrl.empty() || !primary.downloadBaseUrl.empty()) {
            cfg.servers.push_back(std::move(primary));
        }
    }

    return cfg;
}

bool SaveConfig(const std::filesystem::path& baseDir, const PatcherConfig& cfg) {
    const auto iniPath = baseDir / L"patcher.ini";
    std::ofstream out(iniPath, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        return false;
    }

    const auto effServers = GetEffectiveServers(cfg);
    const std::size_t activeIdx = (!effServers.empty() && cfg.primaryServerIndex < effServers.size()) ? cfg.primaryServerIndex : 0;
    const std::wstring primaryM = effServers.empty() ? GetEffectiveManifestUrl(cfg) : effServers[activeIdx].manifestUrl;
    const std::wstring primaryB = effServers.empty() ? GetEffectiveDownloadBaseUrl(cfg) : effServers[activeIdx].downloadBaseUrl;

    out << "# AutoPatcher Yapilandirma Dosyasi\n"
        << "[AutoPatcher]\n"
        << "window_title=" << WideToUtf8(cfg.windowTitle) << "\n"
        << "manifest_url=" << WideToUtf8(primaryM) << "\n"
        << "download_base_url=" << WideToUtf8(primaryB) << "\n"
        << "index_url=" << WideToUtf8(GetEffectiveIndexHtmlUrl(cfg)) << "\n"
        << "github_owner=" << WideToUtf8(cfg.githubOwner) << "\n"
        << "github_repo=" << WideToUtf8(cfg.githubRepo) << "\n"
        << "release_tag=" << WideToUtf8(cfg.releaseTag) << "\n"
        << "manifest_file=" << WideToUtf8(cfg.manifestFile) << "\n"
        << "launch_exe=" << WideToUtf8(cfg.launchExe) << "\n"
        << "launch_args=" << WideToUtf8(cfg.launchArgs) << "\n"
        << "config_exe=" << WideToUtf8(cfg.configExe) << "\n"
        << "config_args=" << WideToUtf8(cfg.configArgs) << "\n"
        << "language=" << WideToUtf8(LanguageCode(cfg.language)) << "\n"
        << "use_github_api=" << (cfg.useGitHubApi ? "true" : "false") << "\n"
        << "auto_check_on_startup=" << (cfg.autoCheckOnStartup ? "true" : "false") << "\n"
        << "primary_server=" << activeIdx << "\n"
        << "server_count=" << effServers.size() << "\n";

    for (size_t i = 0; i < effServers.size(); ++i) {
        const size_t n = i + 1;
        out << "server_" << n << "_name=" << WideToUtf8(effServers[i].name) << "\n"
            << "server_" << n << "_manifest_url=" << WideToUtf8(effServers[i].manifestUrl) << "\n"
            << "server_" << n << "_download_base_url=" << WideToUtf8(effServers[i].downloadBaseUrl) << "\n";
    }

    if (!cfg.githubToken.empty()) {
        out << "github_token=" << WideToUtf8(cfg.githubToken) << "\n";
    }
    if (cfg.apiBaseUrl != L"https://api.github.com") {
        out << "api_base_url=" << WideToUtf8(cfg.apiBaseUrl) << "\n";
    }
    if (cfg.webBaseUrl != L"https://github.com") {
        out << "web_base_url=" << WideToUtf8(cfg.webBaseUrl) << "\n";
    }

    return out.good();
}

bool IsRepoConfigured(const PatcherConfig& cfg) {
    if (!GetEffectiveServers(cfg).empty()) {
        return true;
    }
    if (!cfg.manifestUrl.empty() && !cfg.downloadBaseUrl.empty()) {
        return true;
    }
    return !cfg.githubOwner.empty() && !cfg.githubRepo.empty();
}

std::wstring NormalizeBaseUrlWithSlash(std::wstring url) {
    url = TrimWide(std::move(url));
    if (url.empty()) return {};
    if (url.back() != L'/') {
        url.push_back(L'/');
    }
    return url;
}

std::wstring ExtractBaseUrlFromManifestUrl(const std::wstring& manifestUrl) {
    std::wstring s = TrimWide(manifestUrl);
    if (s.empty()) return {};
    const auto qpos = s.find_first_of(L"?#");
    if (qpos != std::wstring::npos) {
        s.resize(qpos);
    }
    const auto slash = s.rfind(L'/');
    if (slash == std::wstring::npos) {
        return {};
    }
    return s.substr(0, slash + 1);
}

std::wstring GetEffectiveManifestUrl(const PatcherConfig& cfg) {
    if (!cfg.servers.empty()) {
        const std::size_t idx = (cfg.primaryServerIndex < cfg.servers.size()) ? cfg.primaryServerIndex : 0;
        const std::wstring srvUrl = TrimWide(cfg.servers[idx].manifestUrl);
        if (!srvUrl.empty()) return srvUrl;
    }
    const std::wstring direct = TrimWide(cfg.manifestUrl);
    if (!direct.empty()) {
        return direct;
    }
    if (cfg.githubOwner.empty() || cfg.githubRepo.empty()) {
        return {};
    }
    std::wstring base = TrimWide(cfg.webBaseUrl);
    while (!base.empty() && base.back() == L'/') base.pop_back();
    const std::wstring file = cfg.manifestFile.empty() ? L"crclist.txt" : cfg.manifestFile;
    if (cfg.releaseTag.empty() || EqualsIgnoreCaseW(cfg.releaseTag, L"latest")) {
        return base + L"/" + cfg.githubOwner + L"/" + cfg.githubRepo + L"/releases/latest/download/" + file;
    }
    return base + L"/" + cfg.githubOwner + L"/" + cfg.githubRepo + L"/releases/download/" + cfg.releaseTag + L"/" + file;
}

std::wstring GetEffectiveDownloadBaseUrl(const PatcherConfig& cfg) {
    if (!cfg.servers.empty()) {
        const std::size_t idx = (cfg.primaryServerIndex < cfg.servers.size()) ? cfg.primaryServerIndex : 0;
        const std::wstring srvBase = NormalizeBaseUrlWithSlash(cfg.servers[idx].downloadBaseUrl);
        if (!srvBase.empty()) return srvBase;
    }
    const std::wstring direct = NormalizeBaseUrlWithSlash(cfg.downloadBaseUrl);
    if (!direct.empty()) {
        return direct;
    }
    if (!cfg.manifestUrl.empty()) {
        const auto extracted = ExtractBaseUrlFromManifestUrl(cfg.manifestUrl);
        if (!extracted.empty()) return extracted;
    }
    if (cfg.githubOwner.empty() || cfg.githubRepo.empty()) {
        return {};
    }
    std::wstring base = TrimWide(cfg.webBaseUrl);
    while (!base.empty() && base.back() == L'/') base.pop_back();
    if (cfg.releaseTag.empty() || EqualsIgnoreCaseW(cfg.releaseTag, L"latest")) {
        return base + L"/" + cfg.githubOwner + L"/" + cfg.githubRepo + L"/releases/latest/download/";
    }
    return base + L"/" + cfg.githubOwner + L"/" + cfg.githubRepo + L"/releases/download/" + cfg.releaseTag + L"/";
}

std::wstring GetEffectiveIndexHtmlUrl(const PatcherConfig& cfg) {
    const std::wstring direct = TrimWide(cfg.indexHtmlUrl);
    if (!direct.empty()) {
        return direct;
    }
    const std::wstring base = GetEffectiveDownloadBaseUrl(cfg);
    return base.empty() ? std::wstring() : (base + L"index.html");
}

std::vector<std::wstring> GetIndexHtmlCandidateUrls(const PatcherConfig& cfg) {
    std::vector<std::wstring> urls;
    auto addUnique = [&](const std::wstring& u) {
        const std::wstring t = TrimWide(u);
        if (t.empty()) return;
        for (const auto& existing : urls) {
            if (existing == t) return;
        }
        urls.push_back(t);
    };

    addUnique(cfg.indexHtmlUrl);
    const auto servers = GetEffectiveServers(cfg);
    for (const auto idx : GetOrderedServerIndices(cfg)) {
        const std::wstring base = NormalizeBaseUrlWithSlash(servers[idx].downloadBaseUrl);
        if (!base.empty()) {
            addUnique(base + L"index.html");
        }
    }
    return urls;
}

std::vector<std::size_t> GetOrderedServerIndices(const PatcherConfig& cfg) {
    const auto servers = GetEffectiveServers(cfg);
    std::vector<std::size_t> order;
    if (servers.empty()) return order;
    const std::size_t start = (cfg.primaryServerIndex < servers.size()) ? cfg.primaryServerIndex : 0;
    order.reserve(servers.size());
    for (std::size_t offset = 0; offset < servers.size(); ++offset) {
        order.push_back((start + offset) % servers.size());
    }
    return order;
}

std::vector<PatchServer> GetEffectiveServers(const PatcherConfig& cfg) {
    std::vector<PatchServer> result;
    const std::wstring fallbackManifestName = cfg.manifestFile.empty() ? L"crclist.txt" : cfg.manifestFile;

    auto addClean = [&](PatchServer srv) {
        srv.name = TrimWide(srv.name);
        srv.manifestUrl = TrimWide(srv.manifestUrl);
        srv.downloadBaseUrl = NormalizeBaseUrlWithSlash(srv.downloadBaseUrl);

        if (srv.manifestUrl.empty() && !srv.downloadBaseUrl.empty()) {
            srv.manifestUrl = srv.downloadBaseUrl + fallbackManifestName;
        }
        if (srv.downloadBaseUrl.empty() && !srv.manifestUrl.empty()) {
            srv.downloadBaseUrl = ExtractBaseUrlFromManifestUrl(srv.manifestUrl);
        }
        if (srv.manifestUrl.empty() && srv.downloadBaseUrl.empty()) {
            return;
        }
        if (srv.name.empty()) {
            srv.name = L"Sunucu " + std::to_wstring(result.size() + 1);
        }
        for (const auto& existing : result) {
            if (existing.manifestUrl == srv.manifestUrl && existing.downloadBaseUrl == srv.downloadBaseUrl) {
                return;
            }
        }
        result.push_back(std::move(srv));
    };

    if (!cfg.servers.empty()) {
        for (const auto& s : cfg.servers) {
            addClean(s);
        }
    } else {
        const std::wstring m = GetEffectiveManifestUrl(cfg);
        const std::wstring b = GetEffectiveDownloadBaseUrl(cfg);
        if (!m.empty() || !b.empty()) {
            addClean({L"Ana Sunucu", m, b});
        }
    }

    return result;
}

PatcherConfig MakeServerConfig(const PatcherConfig& baseCfg, const PatchServer& server) {
    PatcherConfig c = baseCfg;
    c.servers = {server};
    c.manifestUrl = TrimWide(server.manifestUrl);
    c.downloadBaseUrl = NormalizeBaseUrlWithSlash(server.downloadBaseUrl);
    if (c.manifestUrl.empty() && !c.downloadBaseUrl.empty()) {
        const std::wstring mfile = c.manifestFile.empty() ? L"crclist.txt" : c.manifestFile;
        c.manifestUrl = c.downloadBaseUrl + mfile;
    }
    if (c.downloadBaseUrl.empty() && !c.manifestUrl.empty()) {
        c.downloadBaseUrl = ExtractBaseUrlFromManifestUrl(c.manifestUrl);
    }

    std::wstring owner, repo, tag, mfile;
    if (TryParseGitHubReleaseUrl(c.manifestUrl, owner, repo, tag, mfile)) {
        c.githubOwner = owner;
        c.githubRepo = repo;
        if (!tag.empty()) c.releaseTag = tag;
        if (!mfile.empty()) c.manifestFile = mfile;
    } else {
        c.githubOwner.clear();
        c.githubRepo.clear();
        c.useGitHubApi = false;
    }
    return c;
}

bool TryParseGitHubReleaseUrl(
    const std::wstring& url,
    std::wstring& outOwner,
    std::wstring& outRepo,
    std::wstring& outTag,
    std::wstring& outManifestFile) {

    outOwner.clear();
    outRepo.clear();
    outTag.clear();
    outManifestFile.clear();

    std::wstring s = TrimWide(url);

    const std::wstring prefix = L"https://github.com/";
    const std::wstring prefixHttp = L"http://github.com/";
    if (s.rfind(prefix, 0) == 0) s.erase(0, prefix.size());
    else if (s.rfind(prefixHttp, 0) == 0) s.erase(0, prefixHttp.size());
    else return false;

    const auto qpos = s.find_first_of(L"?#");
    if (qpos != std::wstring::npos) {
        s.resize(qpos);
    }

    std::vector<std::wstring> parts;
    std::wstringstream ss(s);
    std::wstring item;
    while (std::getline(ss, item, L'/')) {
        if (!item.empty()) parts.push_back(item);
    }

    if (parts.size() < 2) {
        return false;
    }

    outOwner = parts[0];
    outRepo = parts[1];

    if (parts.size() >= 3 && parts[2] == L"releases") {
        if (parts.size() >= 5 && parts[3] == L"download") {
            outTag = parts[4];
            if (parts.size() >= 6) outManifestFile = parts[5];
        } else if (parts.size() >= 5 && parts[3] == L"latest" && parts[4] == L"download") {
            outTag = L"latest";
            if (parts.size() >= 6) outManifestFile = parts[5];
        } else if (parts.size() >= 5 && parts[3] == L"tag") {
            outTag = parts[4];
        }
    }

    return true;
}

} // namespace patcher
