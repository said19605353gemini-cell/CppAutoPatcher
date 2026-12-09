#define _WINSOCK_DEPRECATED_NO_WARNINGS
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include "config.hpp"
#include "crclist_builder.hpp"
#include "diag_logger.hpp"
#include "github_release.hpp"
#include "hash_utils.hpp"
#include "http_client.hpp"
#include "json_mini.hpp"
#include "manifest.hpp"
#include "patch_engine.hpp"

#include <atomic>
#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

namespace {

int g_failures = 0;

#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << " -> " << (msg) << "\n";      \
            ++g_failures;                                                                          \
        }                                                                                          \
    } while (0)

std::string Sha256OfString(const std::string& s) {
    std::string hex;
    const bool ok = patcher::ComputeBufferHash(s.data(), s.size(), patcher::HashAlgorithm::Sha256, hex);
    assert(ok);
    (void)ok;
    return hex;
}

void WriteTextFile(const fs::path& p, const std::string& data) {
    if (p.has_parent_path()) {
        fs::create_directories(p.parent_path());
    }
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f.write(data.data(), static_cast<std::streamsize>(data.size()));
}

std::string ReadTextFile(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

// Gercek WinHTTP isteklerini ve GitHub 302 yonlendirmelerini test eden hafif yerel HTTP sunucusu
class MockReleaseHttpServer {
public:
    struct RouteResponse {
        int status = 200;
        std::string body;
        std::string redirectLocation;
        size_t simulateTruncateAfterBytes = 0; // >0 ise Content-Length tam gonderilir ama erken kesilir
        bool supportRange = false;
        int transient503Count = 0; // >0 ise ilk N istekte HTTP 503 doner, sonra normal yanit verir
        int transientDropCount = 0; // >0 ise ilk N istekte yanit gondermeden baglantiyi keser (transport hatasi simulasyonu)
    };

    explicit MockReleaseHttpServer(std::map<std::string, RouteResponse> routes)
        : routes_(std::move(routes)) {}

    ~MockReleaseHttpServer() { Stop(); }

    bool Start() {
        WSADATA wsa{};
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return false;
        wsaInit_ = true;

        listenSock_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (listenSock_ == INVALID_SOCKET) return false;

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0; // ephemeral port

        if (bind(listenSock_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) return false;
        if (listen(listenSock_, SOMAXCONN) == SOCKET_ERROR) return false;

        int len = sizeof(addr);
        if (getsockname(listenSock_, reinterpret_cast<sockaddr*>(&addr), &len) == SOCKET_ERROR) return false;
        port_ = ntohs(addr.sin_port);

        running_ = true;
        thread_ = std::thread([this]() { ServeLoop(); });
        return true;
    }

    void Stop() {
        running_ = false;
        if (listenSock_ != INVALID_SOCKET) {
            closesocket(listenSock_);
            listenSock_ = INVALID_SOCKET;
        }
        if (thread_.joinable()) {
            thread_.join();
        }
        if (wsaInit_) {
            WSACleanup();
            wsaInit_ = false;
        }
    }

    std::wstring BaseUrl() const {
        return L"http://127.0.0.1:" + std::to_wstring(port_);
    }

    uint16_t Port() const {
        return port_;
    }

    void SetRoute(const std::string& path, RouteResponse resp) {
        std::lock_guard<std::mutex> lk(mu_);
        routes_[path] = std::move(resp);
    }

    int GetHitCount(const std::string& path) {
        std::lock_guard<std::mutex> lk(mu_);
        return hits_[path];
    }

    std::string GetLastRequest(const std::string& path) {
        std::lock_guard<std::mutex> lk(mu_);
        return lastRequests_[path];
    }

private:
    void ServeLoop() {
        while (running_) {
            SOCKET client = accept(listenSock_, nullptr, nullptr);
            if (client == INVALID_SOCKET) {
                break;
            }
            char buf[4096]{};
            const int n = recv(client, buf, sizeof(buf) - 1, 0);
            if (n > 0) {
                std::string req(buf, static_cast<size_t>(n));
                const auto sp1 = req.find(' ');
                const auto sp2 = (sp1 == std::string::npos) ? std::string::npos : req.find(' ', sp1 + 1);
                std::string path = (sp1 != std::string::npos && sp2 != std::string::npos)
                    ? req.substr(sp1 + 1, sp2 - sp1 - 1)
                    : "/";

                RouteResponse resp;
                bool dropConnection = false;
                {
                    std::lock_guard<std::mutex> lk(mu_);
                    ++hits_[path];
                    lastRequests_[path] = req;
                    auto it = routes_.find(path);
                    if (it != routes_.end()) {
                        if (it->second.transientDropCount > 0) {
                            --it->second.transientDropCount;
                            dropConnection = true;
                        } else if (it->second.transient503Count > 0) {
                            --it->second.transient503Count;
                            resp.status = 503;
                            resp.body = "Temporary Unavailable";
                        } else {
                            resp = it->second;
                        }
                    } else {
                        resp.status = 404;
                        resp.body = "Not Found";
                    }
                }

                if (dropConnection) {
                    closesocket(client);
                    continue;
                }

                std::ostringstream raw;
                if (resp.supportRange && resp.status == 200) {
                    const auto rpos = req.find("Range: bytes=");
                    if (rpos != std::string::npos) {
                        const size_t startNum = rpos + 13;
                        const size_t dash = req.find('-', startNum);
                        size_t offset = 0;
                        if (dash != std::string::npos) {
                            offset = static_cast<size_t>(std::stoull(req.substr(startNum, dash - startNum)));
                        }
                        if (offset < resp.body.size()) {
                            const std::string slice = resp.body.substr(offset);
                            raw << "HTTP/1.1 206 Partial Content\r\n"
                                << "Content-Range: bytes " << offset << "-" << (resp.body.size() - 1) << "/" << resp.body.size() << "\r\n"
                                << "Content-Length: " << slice.size() << "\r\n"
                                << "Connection: close\r\n\r\n"
                                << slice;
                            const std::string out = raw.str();
                            send(client, out.data(), static_cast<int>(out.size()), 0);
                            closesocket(client);
                            continue;
                        }
                    }
                }

                raw << "HTTP/1.1 " << resp.status << " " << (resp.status == 302 ? "Found" : (resp.status == 200 ? "OK" : "Error")) << "\r\n";
                if (!resp.redirectLocation.empty()) {
                    raw << "Location: " << resp.redirectLocation << "\r\n";
                }
                raw << "Content-Length: " << resp.body.size() << "\r\n";
                raw << "Connection: close\r\n\r\n";
                if (resp.simulateTruncateAfterBytes > 0 && resp.simulateTruncateAfterBytes < resp.body.size()) {
                    raw << resp.body.substr(0, resp.simulateTruncateAfterBytes);
                } else {
                    raw << resp.body;
                }

                const std::string out = raw.str();
                send(client, out.data(), static_cast<int>(out.size()), 0);
            }
            closesocket(client);
        }
    }

    std::map<std::string, RouteResponse> routes_;
    std::map<std::string, int> hits_;
    std::map<std::string, std::string> lastRequests_;
    std::mutex mu_;
    SOCKET listenSock_ = INVALID_SOCKET;
    uint16_t port_ = 0;
    std::atomic<bool> running_{false};
    std::thread thread_;
    bool wsaInit_ = false;
};

void TestHashing() {
    std::string hex;
    CHECK(patcher::ComputeBufferHash("", 0, patcher::HashAlgorithm::Sha256, hex), "empty sha256");
    CHECK(hex == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855", "empty sha256 value");

    CHECK(patcher::ComputeBufferHash("abc", 3, patcher::HashAlgorithm::Sha256, hex), "abc sha256");
    CHECK(hex == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "abc sha256 value");

    CHECK(patcher::ComputeBufferHash("abc", 3, patcher::HashAlgorithm::Sha1, hex), "abc sha1");
    CHECK(hex == "a9993e364706816aba3e25717850c26c9cd0d89d", "abc sha1 value");

    const fs::path tempFile = fs::temp_directory_path() / L"patcher_test_hash.bin";
    WriteTextFile(tempFile, "abc");
    std::uint64_t fsize = 0;
    CHECK(patcher::ComputeFileHash(tempFile, patcher::HashAlgorithm::Sha256, hex, &fsize), "file sha256");
    CHECK(fsize == 3, "file size");
    CHECK(hex == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "file sha256 value");
    fs::remove(tempFile);
}

void TestManifestParsingAndSecurity() {
    const std::string shaA = Sha256OfString("pack A");
    const std::string shaB = Sha256OfString("pack B");
    const std::string shaC = Sha256OfString("pack C");
    const std::string shaD = Sha256OfString("pack D");

    std::string manifest;
    manifest += "# yorum satiri\n";
    manifest += "pack/root.pack/" + shaA + "\n";          // Kullanicinin istedigi format
    manifest += "pack\\locale.pack|" + shaB + "|1234\n";  // Pipe + backslash + boyut
    manifest += shaC + "  bin/client.exe\n";              // sha256sum formati
    manifest += "data/ui.bin " + shaD + "\n";             // bosluk ayirici
    manifest += "../escape.exe/" + shaA + "\n";           // Guvenlik ihlali: atlanmali
    manifest += "C:\\Windows\\system.dll|" + shaA + "\n"; // Mutlak yol: atlanmali

    std::vector<patcher::ManifestEntry> entries;
    std::vector<std::wstring> warnings;
    std::wstring err;
    CHECK(patcher::ParseManifest(manifest, entries, warnings, err), "manifest parse");
    CHECK(entries.size() == 4, "valid entry count == 4");
    CHECK(warnings.size() == 2, "rejected traversal warnings == 2");

    if (entries.size() == 4) {
        CHECK(entries[0].relativePath == L"pack/root.pack", "slash format path");
        CHECK(entries[0].expectedHash == shaA, "slash format hash");
        CHECK(entries[1].relativePath == L"pack/locale.pack", "normalized backslash");
        CHECK(entries[1].expectedSize == 1234, "parsed size");
        CHECK(entries[2].relativePath == L"bin/client.exe", "sha256sum path");
        CHECK(entries[3].relativePath == L"data/ui.bin", "space separated path");
    }
}

void TestJsonParser() {
    const std::string raw = R"({
        "tag_name": "da",
        "name": "Test Release",
        "assets": [
            {"name": "crclist.txt", "size": 256, "browser_download_url": "https://example.com/crclist.txt"},
            {"name": "root.pack", "size": 1024, "browser_download_url": "https://example.com/root.pack"}
        ]
    })";
    patcher::JsonValue root;
    std::string err;
    CHECK(patcher::ParseJson(raw, root, &err), "json parse");
    CHECK(root.GetString("tag_name") == "da", "json tag_name");
    const auto* assets = root.Get("assets");
    CHECK(assets && assets->IsArray() && assets->AsArray()->size() == 2, "json assets array");

    std::wstring owner, repo, tag, manifest;
    CHECK(patcher::TryParseGitHubReleaseUrl(
              L"https://github.com/said19605353gemini-cell/autopatcher/releases/download/da/crclist.txt",
              owner, repo, tag, manifest),
          "url parse");
    CHECK(owner == L"said19605353gemini-cell", "url owner");
    CHECK(repo == L"autopatcher", "url repo");
    CHECK(tag == L"da", "url tag");
    CHECK(manifest == L"crclist.txt", "url manifest");
}

void TestEndToEndPatchingDirectAndApi() {
    const std::string upToDateContent = "UPTODATE_CONTENT_OK";
    const std::string validRootContent = "NEW_ROOT_PACK_DATA_FROM_GITHUB";
    const std::string newFileContent = "MISSING_NEW_SUBDIR_FILE";

    const std::string shaUpToDate = Sha256OfString(upToDateContent);
    const std::string shaRoot = Sha256OfString(validRootContent);
    const std::string shaNew = Sha256OfString(newFileContent);

    const std::string crclist =
        "pack/uptodate.pack/" + shaUpToDate + "\n" +
        "pack/root.pack/" + shaRoot + "\n" +
        "sub/newfile.bin/" + shaNew + "\n";

    std::map<std::string, MockReleaseHttpServer::RouteResponse> routes;
    routes["/said19605353gemini-cell/autopatcher/releases/download/da/crclist.txt"] = {200, crclist, ""};
    // GitHub 302 yonlendirme simülasyonu
    routes["/said19605353gemini-cell/autopatcher/releases/download/da/root.pack"] = {302, "", "/cdn/root.pack"};
    routes["/cdn/root.pack"] = {200, validRootContent, ""};
    routes["/said19605353gemini-cell/autopatcher/releases/download/da/newfile.bin"] = {200, newFileContent, ""};
    routes["/said19605353gemini-cell/autopatcher/releases/download/da/uptodate.pack"] = {200, upToDateContent, ""};

    MockReleaseHttpServer server(routes);
    CHECK(server.Start(), "mock server start");

    const fs::path testDir = fs::temp_directory_path() / L"cpp_autopatcher_e2e_test";
    fs::remove_all(testDir);
    fs::create_directories(testDir);

    // Baslangic durumu: uptodate.pack dogru SHA, root.pack bozuk/eski SHA, sub/newfile.bin yok
    WriteTextFile(testDir / L"pack/uptodate.pack", upToDateContent);
    WriteTextFile(testDir / L"pack/root.pack", "OLD_CORRUPTED_OR_OUTDATED_ROOT_PACK");

    patcher::PatcherConfig cfg;
    cfg.servers.clear();
    cfg.manifestUrl = server.BaseUrl() + L"/said19605353gemini-cell/autopatcher/releases/download/da/crclist.txt";
    cfg.downloadBaseUrl = server.BaseUrl() + L"/said19605353gemini-cell/autopatcher/releases/download/da/";
    cfg.githubOwner = L"said19605353gemini-cell";
    cfg.githubRepo = L"autopatcher";
    cfg.releaseTag = L"da";
    cfg.manifestFile = L"crclist.txt";
    cfg.useGitHubApi = false;
    cfg.webBaseUrl = server.BaseUrl();

    patcher::PatchProgressState finalState;
    patcher::PatchCallbacks cb;
    cb.onProgress = [&](const patcher::PatchProgressState& st) {
        finalState = st;
    };

    std::atomic<bool> cancel{false};
    const bool ok = patcher::RunPatchCycle(cfg, testDir, cb, cancel);

    CHECK(ok, "e2e direct url patch cycle succeeds");
    CHECK(finalState.upToDateCount == 1, "1 file already up to date");
    CHECK(finalState.updatedCount == 2, "2 files downloaded and updated");
    CHECK(finalState.failedCount == 0, "0 failures");
    CHECK(server.GetHitCount("/said19605353gemini-cell/autopatcher/releases/download/da/uptodate.pack") == 0,
          "uptodate file was NOT downloaded");
    CHECK(server.GetHitCount("/cdn/root.pack") == 1, "redirected root.pack downloaded once");
    CHECK(ReadTextFile(testDir / L"pack/root.pack") == validRootContent, "root.pack replaced cleanly");
    CHECK(ReadTextFile(testDir / L"sub/newfile.bin") == newFileContent, "missing subdir file created");

    // Eski owner/repo/tag modunda (manifestUrl bos) da ayni sekilde calistigini dogrula
    cfg.servers.clear();
    cfg.manifestUrl.clear();
    cfg.downloadBaseUrl.clear();
    WriteTextFile(testDir / L"pack/root.pack", "OUTDATED_AGAIN");
    const bool okLegacy = patcher::RunPatchCycle(cfg, testDir, cb, cancel);
    CHECK(okLegacy, "e2e legacy owner/repo/tag fallback succeeds");
    CHECK(ReadTextFile(testDir / L"pack/root.pack") == validRootContent, "root.pack replaced in legacy mode");

    // Bozuk indirme testi: sunucu yanlis SHA icerikli dosya donerse mevcut dosya korunmali
    server.Stop();

    std::map<std::string, MockReleaseHttpServer::RouteResponse> badRoutes;
    badRoutes["/said19605353gemini-cell/autopatcher/releases/download/da/crclist.txt"] = {200, "pack/root.pack/" + shaRoot + "\n", ""};
    badRoutes["/said19605353gemini-cell/autopatcher/releases/download/da/root.pack"] = {200, "TAMPERED_DOWNLOAD", ""};

    MockReleaseHttpServer badServer(badRoutes);
    CHECK(badServer.Start(), "bad server start");

    WriteTextFile(testDir / L"pack/root.pack", "ORIGINAL_BEFORE_BAD_DL");
    cfg.servers.clear();
    cfg.manifestUrl = badServer.BaseUrl() + L"/said19605353gemini-cell/autopatcher/releases/download/da/crclist.txt";
    cfg.downloadBaseUrl = badServer.BaseUrl() + L"/said19605353gemini-cell/autopatcher/releases/download/da/";
    cfg.webBaseUrl = badServer.BaseUrl();
    const bool badOk = patcher::RunPatchCycle(cfg, testDir, cb, cancel);
    CHECK(!badOk, "tampered download must fail verification");
    CHECK(ReadTextFile(testDir / L"pack/root.pack") == "ORIGINAL_BEFORE_BAD_DL",
          "tampered download must NOT overwrite local file");
    CHECK(!fs::exists(testDir / L"pack/root.pack.patchtmp"), "temp file cleaned up after failed verification");

    badServer.Stop();
    fs::remove_all(testDir);
}

void TestCrclistBuilder() {
    const fs::path base = fs::temp_directory_path() / L"cpp_crclist_builder_test";
    const fs::path srcDir = base / L"client";
    const fs::path uploadDir = base / L"upload";
    fs::remove_all(base);

    WriteTextFile(srcDir / L"pack/root.pack", "PACK_DATA_1");
    WriteTextFile(srcDir / L"pack/locale.pack", "PACK_DATA_2");
    WriteTextFile(srcDir / L"client.exe", "EXE_DATA");

    patcher::CrclistBuildOptions opts;
    opts.sourceDir = srcDir;
    opts.outputManifestPath = uploadDir / L"crclist.txt";
    opts.copyAssetsDir = uploadDir;
    opts.format = patcher::ManifestLineFormat::Slash;
    opts.algorithm = patcher::HashAlgorithm::Sha256;

    const auto res = patcher::BuildCrclistFromDirectory(opts);
    CHECK(res.success, "crclist builder succeeded");
    CHECK(res.entries.size() == 3, "crclist builder found 3 files");
    CHECK(fs::exists(uploadDir / L"crclist.txt"), "crclist.txt written");
    CHECK(fs::exists(uploadDir / L"root.pack"), "root.pack copied to upload dir");
    CHECK(fs::exists(uploadDir / L"locale.pack"), "locale.pack copied to upload dir");
    CHECK(fs::exists(uploadDir / L"client.exe"), "client.exe copied to upload dir");

    // Uretilen crclist.txt gercek ParseManifest ile okunabilmeli
    std::vector<patcher::ManifestEntry> parsed;
    std::vector<std::wstring> warnings;
    std::wstring parseErr;
    CHECK(patcher::ParseManifest(ReadTextFile(uploadDir / L"crclist.txt"), parsed, warnings, parseErr),
          "generated crclist parses cleanly");
    CHECK(parsed.size() == 3, "parsed 3 entries from generated crclist");

    fs::remove_all(base);
}

void TestMultiServerFailoverAndResume() {
    const std::string file1Data = "FILE_ONE_FROM_MIRROR_2";
    const std::string file2Data = "FILE_TWO_FROM_MIRROR_3";
    const std::string bigFileData = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ_RESUME_PAYLOAD"; // 51 bayt

    // big.pack, f2.pack'ten once geliyor ki s2'de yarida kesilip s3'te 206 ile kaldigi yerden devam etsin!
    const std::string crclist =
        "pack/f1.pack/" + Sha256OfString(file1Data) + "\n" +
        "pack/big.pack/" + Sha256OfString(bigFileData) + "\n" +
        "pack/f2.pack/" + Sha256OfString(file2Data) + "\n";

    // Sunucu 1: tamamen bozuk (500)
    std::map<std::string, MockReleaseHttpServer::RouteResponse> s1Routes;
    s1Routes["/da/crclist.txt"] = {500, "down", ""};
    s1Routes["/da/f1.pack"] = {500, "down", ""};

    // Sunucu 2: manifest + f1 saglam, f2 500 hatasi veriyor, big.pack yarida kesiliyor (16 bayt gonderip kopuyor)
    std::map<std::string, MockReleaseHttpServer::RouteResponse> s2Routes;
    s2Routes["/da/crclist.txt"] = {200, crclist, ""};
    s2Routes["/da/f1.pack"] = {200, file1Data, ""};
    s2Routes["/da/f2.pack"] = {500, "mirror2 error on f2", ""};
    s2Routes["/da/big.pack"] = {200, bigFileData, "", 16, false};

    // Sunucu 3: f2 saglam + big.pack icin 206 Partial Content Range destegiyle kaldigi yerden (16. bayttan) devam ediyor!
    std::map<std::string, MockReleaseHttpServer::RouteResponse> s3Routes;
    s3Routes["/da/crclist.txt"] = {200, crclist, ""};
    s3Routes["/da/f1.pack"] = {200, file1Data, ""};
    s3Routes["/da/f2.pack"] = {200, file2Data, ""};
    s3Routes["/da/big.pack"] = {200, bigFileData, "", 0, true};

    MockReleaseHttpServer s1(s1Routes), s2(s2Routes), s3(s3Routes);
    CHECK(s1.Start(), "server 1 start");
    CHECK(s2.Start(), "server 2 start");
    CHECK(s3.Start(), "server 3 start");

    const fs::path testDir = fs::temp_directory_path() / L"cpp_multiserver_failover_test";
    fs::remove_all(testDir);
    fs::create_directories(testDir);

    patcher::PatcherConfig cfg;
    cfg.useGitHubApi = false;
    cfg.launchExe = L"mygame.exe";
    cfg.configExe = L"myconfig.exe";
    cfg.indexHtmlUrl = L"https://example.com/da/index.html";
    cfg.language = patcher::AppLanguage::De;
    cfg.servers = {
        {L"Bozuk Sunucu", s1.BaseUrl() + L"/da/crclist.txt", s1.BaseUrl() + L"/da/"},
        {L"Kismi Sunucu", s2.BaseUrl() + L"/da/crclist.txt", s2.BaseUrl() + L"/da/"},
        {L"Tam Yedek",    s3.BaseUrl() + L"/da/crclist.txt", s3.BaseUrl() + L"/da/"}
    };

    // SaveConfig / LoadConfig coklu sunucu, exe adlari, index_url ve dil kayit testini dogrula
    CHECK(patcher::SaveConfig(testDir, cfg), "save multi-server ini");
    const auto reloaded = patcher::LoadConfig(testDir);
    CHECK(reloaded.servers.size() == 3, "reloaded 3 servers");
    CHECK(reloaded.servers[2].name == L"Tam Yedek", "reloaded server 3 name");
    CHECK(reloaded.servers[2].downloadBaseUrl == s3.BaseUrl() + L"/da/", "reloaded server 3 base url");
    CHECK(reloaded.launchExe == L"mygame.exe", "reloaded launchExe");
    CHECK(reloaded.configExe == L"myconfig.exe", "reloaded configExe");
    CHECK(reloaded.indexHtmlUrl == L"https://example.com/da/index.html", "reloaded indexHtmlUrl");
    CHECK(reloaded.language == patcher::AppLanguage::De, "reloaded language");
    const auto htmlUrls = patcher::GetIndexHtmlCandidateUrls(reloaded);
    CHECK(htmlUrls.size() == 4, "index.html candidate URLs include primary + 3 server fallbacks");

    // 8 dil kodu ve primary_server siralamasi testi
    CHECK(patcher::ParseLanguageCode("tr") == patcher::AppLanguage::Tr, "lang tr");
    CHECK(patcher::ParseLanguageCode("en") == patcher::AppLanguage::En, "lang en");
    CHECK(patcher::ParseLanguageCode("de") == patcher::AppLanguage::De, "lang de");
    CHECK(patcher::ParseLanguageCode("es") == patcher::AppLanguage::Es, "lang es");
    CHECK(patcher::ParseLanguageCode("pl") == patcher::AppLanguage::Pl, "lang pl");
    CHECK(patcher::ParseLanguageCode("ro") == patcher::AppLanguage::Ro, "lang ro");
    CHECK(patcher::ParseLanguageCode("pt") == patcher::AppLanguage::Pt, "lang pt");
    CHECK(patcher::ParseLanguageCode("ru") == patcher::AppLanguage::Ru, "lang ru");

    patcher::PatcherConfig prioCfg = reloaded;
    prioCfg.primaryServerIndex = 1;
    const auto order = patcher::GetOrderedServerIndices(prioCfg);
    CHECK(order.size() == 3 && order[0] == 1 && order[1] == 2 && order[2] == 0, "ordered server indices wrap around from primaryServerIndex");
    CHECK(patcher::SaveConfig(testDir, prioCfg), "save primary_server");
    const auto reloadedPrio = patcher::LoadConfig(testDir);
    CHECK(reloadedPrio.primaryServerIndex == 1, "reloaded primaryServerIndex == 1");

    patcher::PatchProgressState finalState;
    patcher::PatchCallbacks cb;
    cb.onProgress = [&](const patcher::PatchProgressState& st) {
        finalState = st;
    };

    std::atomic<bool> cancel{false};
    const bool ok = patcher::RunPatchCycle(reloaded, testDir, cb, cancel);

    CHECK(ok, "multi-server failover + resume succeeds");
    CHECK(finalState.updatedCount == 3, "all 3 files updated via failover");
    CHECK(finalState.failedCount == 0, "0 failures");
    CHECK(ReadTextFile(testDir / L"pack/f1.pack") == file1Data, "f1 from server 2");
    CHECK(ReadTextFile(testDir / L"pack/f2.pack") == file2Data, "f2 failed over to server 3");
    CHECK(ReadTextFile(testDir / L"pack/big.pack") == bigFileData, "big.pack resumed via 206 and verified SHA");
    CHECK(s2.GetHitCount("/da/big.pack") == 1, "big.pack attempted on s2 once");
    CHECK(s3.GetHitCount("/da/big.pack") == 1, "big.pack resumed on s3 once");

    s1.Stop();
    s2.Stop();
    s3.Stop();
    fs::remove_all(testDir);
}

void TestFreshManifestAndIndexRefreshAndRetry() {
    const std::string packV1 = "PACK_DATA_V1";
    const std::string crclistV1 = "pack/data.pack/" + Sha256OfString(packV1) + "\n";
    const std::string indexV1 = "<html><head></head><body>Fresh Index V1</body></html>";

    std::map<std::string, MockReleaseHttpServer::RouteResponse> routes;
    // Ilk istekte 503 donup retry ile 200 basariyla indirilmesini test et
    routes["/da/crclist.txt"] = {200, crclistV1, "", 0, false, 1};
    routes["/da/data.pack"] = {200, packV1, ""};
    routes["/da/index.html"] = {200, indexV1, "", 0, false, 1};

    MockReleaseHttpServer srv(routes);
    CHECK(srv.Start(), "refresh test server start");

    const fs::path testDir = fs::temp_directory_path() / L"cpp_fresh_refresh_test";
    fs::remove_all(testDir);
    fs::create_directories(testDir);

    // Dizinde daha onceden eski crclist.txt ve index.html bulunsun
    WriteTextFile(testDir / L"crclist.txt", "OLD_STALE_LOCAL_CRCLIST\n");
    WriteTextFile(testDir / L"index.html", "<html><body>OLD_STALE_INDEX</body></html>");

    patcher::PatcherConfig cfg;
    cfg.useGitHubApi = false;
    cfg.servers = {
        {L"Ana", srv.BaseUrl() + L"/da/crclist.txt", srv.BaseUrl() + L"/da/"}
    };
    cfg.indexHtmlUrl = srv.BaseUrl() + L"/da/index.html";

    patcher::PatchCallbacks cb;
    std::atomic<bool> cancel{false};

    // 1. acilis: gecici 503'u retry ile asip dizindeki eski crclist.txt'yi yenilemeli
    CHECK(patcher::RunPatchCycle(cfg, testDir, cb, cancel), "first cycle with transient 503 retry succeeds");
    CHECK(ReadTextFile(testDir / L"crclist.txt") == crclistV1, "local crclist.txt overwritten with fresh download");
    CHECK(ReadTextFile(testDir / L"pack/data.pack") == packV1, "pack updated from fresh crclist");
    CHECK(srv.GetLastRequest("/da/crclist.txt").find("no-cache") != std::string::npos,
          "crclist request sends no-cache headers");

    // 2. acilis: dizinde crclist.txt artik mevcut olsa bile tekrardan sunucudan indirmeli
    const int hitsBeforeSecondRun = srv.GetHitCount("/da/crclist.txt");
    CHECK(patcher::RunPatchCycle(cfg, testDir, cb, cancel), "second cycle also re-downloads crclist.txt");
    CHECK(srv.GetHitCount("/da/crclist.txt") > hitsBeforeSecondRun, "crclist.txt re-downloaded on every cycle");

    // index.html bypassCache retry + yerel dosyayi guncelleme
    patcher::HttpClient http;
    patcher::HttpResponse idxResp;
    std::wstring idxErr;
    const auto headers = patcher::BuildGitHubHeaders(cfg, false);
    CHECK(http.DownloadToMemory(cfg.indexHtmlUrl, headers, idxResp, &cancel, &idxErr, true), "index.html retry fetch succeeds");
    CHECK(idxResp.statusCode == 200 && idxResp.body == indexV1, "index.html returns fresh content");
    CHECK(srv.GetLastRequest("/da/index.html").find("no-cache") != std::string::npos,
          "index.html request sends no-cache headers");
    CHECK(patcher::WriteFileBytesAtomically(testDir / L"index.html", idxResp.body, L".newstmp", &idxErr),
          "index.html atomically overwrites existing disk file");
    CHECK(ReadTextFile(testDir / L"index.html") == indexV1, "local index.html updated on disk");

    // GitHub release klasor URL'si (sonda '/' olmadan) ayristirma kontrolu
    std::wstring po, pr, pt, pm;
    CHECK(patcher::TryParseGitHubReleaseUrl(
              L"https://github.com/said19605353gemini-cell/autopatcher/releases/download/da",
              po, pr, pt, pm) && pt == L"da" && pm.empty(),
          "parse bare tag download URL without trailing slash");

    srv.Stop();

    // Eksik asset (HTTP 404) durumunda hata basliginin doğrudan dosya adini ve sebebini gosterdigini dogrula
    std::map<std::string, MockReleaseHttpServer::RouteResponse> errRoutes;
    errRoutes["/da/crclist.txt"] = {200, "missing_client.exe/" + Sha256OfString("abc") + "\n", ""};
    MockReleaseHttpServer errSrv(errRoutes);
    CHECK(errSrv.Start(), "error headline server start");
    patcher::PatcherConfig errCfg;
    errCfg.useGitHubApi = false;
    errCfg.servers = {{L"Ana", errSrv.BaseUrl() + L"/da/crclist.txt", errSrv.BaseUrl() + L"/da/"}};
    patcher::PatchProgressState errState;
    patcher::PatchCallbacks errCb;
    errCb.onProgress = [&](const patcher::PatchProgressState& st) { errState = st; };
    CHECK(!patcher::RunPatchCycle(errCfg, testDir, errCb, cancel), "missing asset fails");
    CHECK(errState.statusHeadline.find(L"missing_client.exe") != std::wstring::npos &&
              errState.statusHeadline.find(L"404") != std::wstring::npos,
          "failure headline includes filename and HTTP 404 reason");
    errSrv.Stop();

    // Acilis oncesi index.html, crclist.txt ve crclsit.txt temizligi testi
    WriteTextFile(testDir / L"index.html", "old_index");
    WriteTextFile(testDir / L"crclist.txt", "old_crc");
    WriteTextFile(testDir / L"crclsit.txt", "old_crc_typo");
    patcher::CleanupLocalManifestAndIndex(testDir, cfg, true);
    CHECK(!fs::exists(testDir / L"index.html"), "startup cleanup removes index.html");
    CHECK(!fs::exists(testDir / L"crclist.txt"), "startup cleanup removes crclist.txt");
    CHECK(!fs::exists(testDir / L"crclsit.txt"), "startup cleanup removes crclsit.txt");

    // GitHub releases/tag/da ve releases/latest URL otomatik donusumu testi
    const std::wstring tagUrl = L"https://github.com/said19605353gemini-cell/autopatcher/releases/tag/da";
    CHECK(patcher::NormalizeGitHubReleaseBaseUrl(tagUrl) ==
              L"https://github.com/said19605353gemini-cell/autopatcher/releases/download/da/",
          "tag URL normalizes to download base URL");
    CHECK(patcher::NormalizeGitHubReleaseFileUrl(tagUrl, L"crclist.txt") ==
              L"https://github.com/said19605353gemini-cell/autopatcher/releases/download/da/crclist.txt",
          "tag URL normalizes to crclist download URL");
    CHECK(patcher::NormalizeGitHubReleaseFileUrl(tagUrl, L"index.html") ==
              L"https://github.com/said19605353gemini-cell/autopatcher/releases/download/da/index.html",
          "tag URL normalizes to index.html download URL");
    CHECK(patcher::NormalizeGitHubReleaseBaseUrl(L"https://github.com/u/r/releases/latest") ==
              L"https://github.com/u/r/releases/latest/download/",
          "releases/latest normalizes to releases/latest/download/");

    // crclist.txt -> index.html indirme -> arayuz onIndexUpdated -> salt-okunur eski dosyayi silip yerine koyma testi
    std::map<std::string, MockReleaseHttpServer::RouteResponse> unifiedRoutes;
    const std::string unifiedHtml = "<html><head><meta charset='UTF-8'></head><body>Unified Index</body></html>";
    const std::string roPackNew = "NEW_PACK_REPLACED_READONLY";
    unifiedRoutes["/da/index.html"] = {200, unifiedHtml, ""};
    unifiedRoutes["/da/ro.pack"] = {200, roPackNew, ""};
    unifiedRoutes["/da/crclist.txt"] = {
        200,
        "index.html/" + Sha256OfString(unifiedHtml) + "\npack/ro.pack/" + Sha256OfString(roPackNew) + "\n",
        ""};
    MockReleaseHttpServer unifiedSrv(unifiedRoutes);
    CHECK(unifiedSrv.Start(), "unified index + crclist server start");

    patcher::PatcherConfig unifiedCfg;
    unifiedCfg.useGitHubApi = false;
    unifiedCfg.indexHtmlUrl = unifiedSrv.BaseUrl() + L"/da/index.html";
    unifiedCfg.servers = {{L"Ana", unifiedSrv.BaseUrl() + L"/da/crclist.txt", unifiedSrv.BaseUrl() + L"/da/"}};

    WriteTextFile(testDir / L"index.html", "OLD_INDEX_MUST_BE_DELETED");
    WriteTextFile(testDir / L"crclist.txt", "OLD_CRC_MUST_BE_DELETED");
    WriteTextFile(testDir / L"pack/ro.pack", "OLD_READONLY_PACK");
    SetFileAttributesW((testDir / L"pack/ro.pack").c_str(), FILE_ATTRIBUTE_READONLY);

    bool sawIndexLoadingHeadline = false;
    bool gotIndexCallback = false;
    bool callbackFileMatched = false;
    fs::path notifiedPath;
    patcher::PatchCallbacks unifiedCb;
    unifiedCb.onProgress = [&](const patcher::PatchProgressState& st) {
        if (st.statusHeadline == patcher::GetStrings(unifiedCfg.language).newsLoadingTitle) {
            sawIndexLoadingHeadline = true;
        }
    };
    unifiedCb.onIndexUpdated = [&](bool ok, const fs::path& localPath, const std::wstring&) {
        gotIndexCallback = ok;
        notifiedPath = localPath;
        callbackFileMatched = fs::exists(localPath) && (ReadTextFile(localPath) == unifiedHtml);
    };
    CHECK(patcher::RunPatchCycle(unifiedCfg, testDir, unifiedCb, cancel), "unified index+crclist cycle succeeds");
    CHECK(sawIndexLoadingHeadline, "progress showed index.html loading step");
    CHECK(gotIndexCallback && callbackFileMatched, "onIndexUpdated points to fresh local index.html in directory");
    CHECK(notifiedPath == (testDir / L"index.html"), "index.html saved directly inside target directory");
    CHECK(ReadTextFile(testDir / L"pack/ro.pack") == roPackNew, "read-only old pack deleted and replaced cleanly");
    CHECK(unifiedSrv.GetHitCount("/da/index.html") == 1, "index.html already up to date in Stage 2 after download");
    SetFileAttributesW((testDir / L"pack/ro.pack").c_str(), FILE_ATTRIBUTE_NORMAL);
    unifiedSrv.Stop();

    // Tani logu (autopatcher_syserr.txt) testi
    const fs::path diagDir = testDir / L"diag_test";
    patcher::InitDiagLogger(diagDir, false);
    patcher::DiagLog(patcher::DiagLevel::Error, L"HTTP", L"Sample diagnostic error line [kod=12007]");
    patcher::ShutdownDiagLogger();
    const std::string syserrTxt = ReadTextFile(diagDir / L"autopatcher_syserr.txt");
    CHECK(syserrTxt.find("[ERR  ] [HTTP] Sample diagnostic error line [kod=12007]") != std::string::npos,
          "autopatcher_syserr.txt records exact timestamped diagnostic line");

    // Ayni taban URL altinda farkli liste/HTML dosya adlari (tr2.txt + duyuru2.html) testi
    std::map<std::string, MockReleaseHttpServer::RouteResponse> customRoutes;
    const std::string tr2Html = "<html><body>TR2 Duyuru</body></html>";
    const std::string tr2Pack = "TR2_PACK_PAYLOAD";
    customRoutes["/da/crclist.txt"] = {200, "pack/tr2.pack/" + Sha256OfString("OTHER") + "\n", ""};
    customRoutes["/da/index.html"] = {200, "<html><body>TR1</body></html>", ""};
    customRoutes["/da/tr2.txt"] = {200, "pack/tr2.pack/" + Sha256OfString(tr2Pack) + "\n", ""};
    customRoutes["/da/duyuru2.html"] = {200, tr2Html, ""};
    customRoutes["/da/tr2.pack"] = {200, tr2Pack, ""};
    MockReleaseHttpServer customSrv(customRoutes);
    CHECK(customSrv.Start(), "custom filenames server start");

    patcher::PatcherConfig customCfg;
    customCfg.useGitHubApi = false;
    customCfg.servers = {
        {L"TR1", L"", customSrv.BaseUrl() + L"/da/", L"crclist.txt", L"index.html"},
        {L"TR2", L"", customSrv.BaseUrl() + L"/da/", L"tr2.txt", L"duyuru2.html"}
    };
    customCfg.primaryServerIndex = 1;
    CHECK(patcher::SaveConfig(testDir, customCfg), "save custom per-server filenames ini");
    const auto loadedCustom = patcher::LoadConfig(testDir);
    CHECK(loadedCustom.servers.size() == 2, "both servers kept even with same base URL");
    CHECK(loadedCustom.servers[1].manifestFile == L"tr2.txt", "server 2 manifestFile == tr2.txt");
    CHECK(loadedCustom.servers[1].indexFile == L"duyuru2.html", "server 2 indexFile == duyuru2.html");

    fs::path customIdxPath;
    bool customIdxOk = false;
    patcher::PatchCallbacks customCb;
    customCb.onIndexUpdated = [&](bool ok, const fs::path& lp, const std::wstring&) {
        customIdxOk = ok;
        customIdxPath = lp;
    };
    CHECK(patcher::RunPatchCycle(loadedCustom, testDir, customCb, cancel), "custom filenames patch cycle succeeds");
    CHECK(customIdxOk && customIdxPath == (testDir / L"duyuru2.html"), "duyuru2.html downloaded and passed to UI");
    CHECK(ReadTextFile(testDir / L"duyuru2.html") == tr2Html, "duyuru2.html content saved cleanly");
    CHECK(ReadTextFile(testDir / L"tr2.txt").find("pack/tr2.pack") != std::string::npos, "tr2.txt saved cleanly");
    CHECK(ReadTextFile(testDir / L"pack/tr2.pack") == tr2Pack, "tr2.pack downloaded and verified via tr2.txt");
    customSrv.Stop();

    fs::remove_all(testDir);
}

void TestDnsFallbackAndPrimaryManifestRecovery() {
    const fs::path testDir = fs::temp_directory_path() / L"cpp_autopatcher_test_dns_recovery";
    fs::remove_all(testDir);
    fs::create_directories(testDir);
    patcher::InitDiagLogger(testDir, false);

    const std::string htmlPayload = "<html><body>Redirected Hop2 OK</body></html>";
    const std::string packPayload = "DNS_FALLBACK_PACK_DATA";
    const std::string manifestPayload = "pack/root.pack/" + Sha256OfString(packPayload) + "\n";

    std::map<std::string, MockReleaseHttpServer::RouteResponse> routes;
    routes["/assets/index.html"] = {200, htmlPayload, ""};
    routes["/da/root.pack"] = {200, packPayload, ""};
    MockReleaseHttpServer::RouteResponse transientManifest{200, manifestPayload, ""};
    transientManifest.transientDropCount = 4; // Ilk manifest denemesi 4 transport hatasi alip crclsit 404 sonrasi kurtarilmali
    routes["/da/crclist.txt"] = transientManifest;

    MockReleaseHttpServer srv(routes);
    CHECK(srv.Start(), "dns/recovery mock server start");

    srv.SetRoute(
        "/da/index.html",
        {302, "", "http://hop2-dns-bypass.invalid:" + std::to_string(srv.Port()) + "/assets/index.html"});

    patcher::SetDnsFallbackOverrideForTest(L"dns-bypass-test.invalid", L"127.0.0.1");
    patcher::SetDnsFallbackOverrideForTest(L"hop2-dns-bypass.invalid", L"127.0.0.1");

    patcher::HttpClient http;
    std::atomic<bool> cancel{false};
    patcher::HttpResponse resp;
    std::wstring err;
    const std::wstring url =
        L"http://dns-bypass-test.invalid:" + std::to_wstring(srv.Port()) + L"/da/index.html";
    const bool memOk = http.DownloadToMemory(url, {}, resp, &cancel, &err, true);
    if (!memOk || resp.statusCode != 200) {
        std::wcerr << L"[DIAG mem] err=" << err << L" status=" << resp.statusCode << L"\n";
    }
    CHECK(memOk && resp.statusCode == 200, "WinHTTP DNS fallback across redirect hops succeeds");
    CHECK(resp.body == htmlPayload, "WinHTTP DNS fallback body matches redirected target");

    const fs::path packOut = testDir / L"root.pack";
    int dlStatus = 0;
    const std::wstring fileUrl =
        L"http://dns-bypass-test.invalid:" + std::to_wstring(srv.Port()) + L"/da/root.pack";
    const bool fileOk = http.DownloadToFile(fileUrl, {}, packOut, dlStatus, nullptr, &cancel, &err, 0);
    if (!fileOk || dlStatus != 200) {
        std::wcerr << L"[DIAG file] err=" << err << L" status=" << dlStatus << L"\n";
    }
    CHECK(fileOk && dlStatus == 200, "DownloadToFile succeeds via DNS fallback");
    CHECK(ReadTextFile(packOut) == packPayload, "DownloadToFile payload matches");

    patcher::SetDnsFallbackOverrideForTest(L"", L"");

    patcher::PatcherConfig cfg;
    cfg.useGitHubApi = false;
    cfg.downloadBaseUrl = srv.BaseUrl() + L"/da/";
    cfg.manifestUrl = cfg.downloadBaseUrl + L"crclist.txt";
    cfg.servers = {{L"Ana", L"", cfg.downloadBaseUrl, L"crclist.txt", L"index.html"}};
    patcher::ReleaseInfo emptyRelease{};
    emptyRelease.directFallbackMode = true;
    std::string fetchedManifest;
    std::wstring usedManifest;
    std::wstring mfErr;
    const bool mfOk = patcher::DownloadManifestFromRelease(
        cfg, emptyRelease, http, fetchedManifest, usedManifest, &cancel, {}, &mfErr);
    if (!mfOk) {
        std::wcerr << L"[DIAG mf] err=" << mfErr << L"\n";
    }
    CHECK(mfOk, "primary crclist.txt recovers after fallback crclsit.txt reaches server");
    CHECK(usedManifest == L"crclist.txt", "recovered manifest name is crclist.txt");
    CHECK(fetchedManifest == manifestPayload, "recovered manifest body matches");
    CHECK(srv.GetHitCount("/da/crclsit.txt") >= 1, "crclsit.txt fallback was attempted once");
    CHECK(srv.GetHitCount("/da/crclist.txt") >= 5, "crclist.txt was retried after crclsit.txt reached server");

    srv.Stop();
    patcher::ShutdownDiagLogger();
    if (g_failures > 0) {
        std::cerr << "--- SYSLOG ---\n" << ReadTextFile(testDir / L"autopatcher_syserr.txt") << "--- END SYSLOG ---\n";
    }
    fs::remove_all(testDir);
}

} // namespace

int main() {
    TestHashing();
    TestManifestParsingAndSecurity();
    TestJsonParser();
    TestEndToEndPatchingDirectAndApi();
    TestCrclistBuilder();
    TestMultiServerFailoverAndResume();
    TestFreshManifestAndIndexRefreshAndRetry();
    TestDnsFallbackAndPrimaryManifestRecovery();

    if (g_failures == 0) {
        std::cout << "ALL TESTS PASSED!\n";
        return 0;
    }
    std::cerr << g_failures << " TEST(S) FAILED.\n";
    return 1;
}
