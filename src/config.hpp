#pragma once

#include "i18n.hpp"

#include <filesystem>
#include <string>
#include <vector>

namespace patcher {

struct PatchServer {
    std::wstring name;
    std::wstring manifestUrl;
    std::wstring downloadBaseUrl;
    std::wstring manifestFile; // Bos ise cfg.manifestFile (orn. crclist.txt, tr2.txt) kullanilir
    std::wstring indexFile;    // Bos ise cfg.indexFile (orn. index.html, duyuru.html) kullanilir
};

struct PatcherConfig {
    // Varsayilan ayarlar (exe yanindaki patcher.ini veya GUI'deki Ayarlar penceresi ile degistirilebilir)
    std::wstring windowTitle = L"AutoPatcher - Güncelleme Yöneticisi";

    // Birincil URL alanlari (servers[0] ile senkron tutulur)
    std::wstring manifestUrl = L"https://github.com/said19605353gemini-cell/autopatcher/releases/download/da/crclist.txt";
    std::wstring downloadBaseUrl = L"https://github.com/said19605353gemini-cell/autopatcher/releases/download/da/";
    std::wstring indexHtmlUrl = L"https://github.com/said19605353gemini-cell/autopatcher/releases/download/da/index.html";

    // Birden fazla sunucu / ayna (mirror) listesi - sirayla denenir, biri indirmezse digerinden devam edilir
    std::vector<PatchServer> servers = {
        {
            L"Ana Sunucu",
            L"https://github.com/said19605353gemini-cell/autopatcher/releases/download/da/crclist.txt",
            L"https://github.com/said19605353gemini-cell/autopatcher/releases/download/da/",
            L"crclist.txt",
            L"index.html"
        }
    };
    std::size_t primaryServerIndex = 0;

    // GitHub repo bilgileri (API modu veya URL bos birakilirsa kullanilir)
    std::wstring githubOwner = L"said19605353gemini-cell";
    std::wstring githubRepo = L"autopatcher";
    std::wstring releaseTag = L"da";
    std::wstring manifestFile = L"crclist.txt";
    std::wstring indexFile = L"index.html";

    std::wstring launchExe = L"metin2client.exe";
    std::wstring launchArgs = L"";
    std::wstring configExe = L"config.exe";
    std::wstring configArgs = L"";
    std::wstring githubToken = L"";

    AppLanguage language = AppLanguage::Tr;

    std::wstring apiBaseUrl = L"https://api.github.com";
    std::wstring webBaseUrl = L"https://github.com";

    bool useGitHubApi = false;
    bool autoCheckOnStartup = true;
    bool allowIniOverride = true;
};

// UTF-8 <-> UTF-16 yardimci donusumleri
std::wstring Utf8ToWide(const std::string& utf8);
std::string WideToUtf8(const std::wstring& wide);

// AutoPatcher.exe'nin bulundugu klasor ve tam yol
std::filesystem::path GetExecutableDirectory();
std::filesystem::path GetExecutablePath();

// Config yukleme / kaydetme (exe yanindaki patcher.ini)
PatcherConfig LoadConfig(const std::filesystem::path& baseDir);
bool SaveConfig(const std::filesystem::path& baseDir, const PatcherConfig& cfg);

// Yapilandirmanin gecerli URL veya GitHub repo icerip icermedigini kontrol eder
bool IsRepoConfigured(const PatcherConfig& cfg);

// Etkin Manifest URL, dosya indirme Base URL ve sunucu listesi hesaplamalari
std::wstring NormalizeBaseUrlWithSlash(std::wstring url);
std::wstring ExtractBaseUrlFromManifestUrl(const std::wstring& manifestUrl);
std::wstring ExtractFilenameFromUrl(const std::wstring& url);
std::wstring NormalizeGitHubReleaseBaseUrl(const std::wstring& url);
std::wstring NormalizeGitHubReleaseFileUrl(const std::wstring& url, const std::wstring& defaultFilename);
std::wstring GetEffectiveManifestUrl(const PatcherConfig& cfg);
std::wstring GetEffectiveDownloadBaseUrl(const PatcherConfig& cfg);
std::wstring GetEffectiveIndexHtmlUrl(const PatcherConfig& cfg);
std::vector<std::wstring> GetIndexHtmlCandidateUrls(const PatcherConfig& cfg);
std::vector<PatchServer> GetEffectiveServers(const PatcherConfig& cfg);
std::vector<std::size_t> GetOrderedServerIndices(const PatcherConfig& cfg);
PatcherConfig MakeServerConfig(const PatcherConfig& baseCfg, const PatchServer& server);

// Ornek: "https://github.com/owner/repo/releases/download/da/crclist.txt"
// URL'sinden owner, repo, tag ve manifest dosya adini otomatik ayristirir.
bool TryParseGitHubReleaseUrl(
    const std::wstring& url,
    std::wstring& outOwner,
    std::wstring& outRepo,
    std::wstring& outTag,
    std::wstring& outManifestFile);

} // namespace patcher
