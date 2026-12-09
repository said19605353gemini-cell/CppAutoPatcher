#include "config.hpp"
#include "crclist_builder.hpp"

#include <iostream>
#include <string>

namespace {

std::wstring ToLowerW(std::wstring s) {
    for (wchar_t& c : s) {
        if (c >= L'A' && c <= L'Z') c = c - L'A' + L'a';
    }
    return s;
}

void PrintUsage() {
    std::wcout
        << L"Kullanim:\n"
        << L"  CrclistGen.exe <kaynak_klasor> [cikti_crclist_yolu] [secenekler]\n\n"
        << L"Secenekler:\n"
        << L"  --format slash|pipe|sha256sum   Satir formati (varsayilan: slash -> pack/root.pack/<sha>)\n"
        << L"  --algo sha256|sha1|sha512       Hash algoritmasi (varsayilan: sha256)\n"
        << L"  --prefix <onek>                 Yol oneki ekle (ornek: pack)\n"
        << L"  --copy-assets <hedef_klasor>    Dosyalari GitHub Release yuklemesine hazir tek klasore kopyalar\n\n"
        << L"Ornek:\n"
        << L"  CrclistGen.exe C:\\OyunIstemci C:\\Upload\\crclist.txt --copy-assets C:\\Upload\n";
}

} // namespace

int wmain(int argc, wchar_t* argv[]) {
    if (argc < 2) {
        PrintUsage();
        return 1;
    }

    patcher::CrclistBuildOptions opts;

    for (int i = 1; i < argc; ++i) {
        const std::wstring arg = argv[i];
        if (arg == L"-h" || arg == L"--help") {
            PrintUsage();
            return 0;
        } else if (arg == L"--format" && i + 1 < argc) {
            const std::wstring fmt = ToLowerW(argv[++i]);
            if (fmt == L"slash") opts.format = patcher::ManifestLineFormat::Slash;
            else if (fmt == L"pipe") opts.format = patcher::ManifestLineFormat::Pipe;
            else if (fmt == L"sha256sum") opts.format = patcher::ManifestLineFormat::Sha256Sum;
            else {
                std::wcerr << L"Desteklenmeyen format: " << fmt << L"\n";
                return 1;
            }
        } else if (arg == L"--algo" && i + 1 < argc) {
            const std::wstring a = ToLowerW(argv[++i]);
            if (a == L"sha256") opts.algorithm = patcher::HashAlgorithm::Sha256;
            else if (a == L"sha1") opts.algorithm = patcher::HashAlgorithm::Sha1;
            else if (a == L"sha512") opts.algorithm = patcher::HashAlgorithm::Sha512;
            else {
                std::wcerr << L"Desteklenmeyen algoritma: " << a << L"\n";
                return 1;
            }
        } else if (arg == L"--prefix" && i + 1 < argc) {
            opts.pathPrefix = argv[++i];
        } else if (arg == L"--copy-assets" && i + 1 < argc) {
            opts.copyAssetsDir = argv[++i];
        } else if (opts.sourceDir.empty()) {
            opts.sourceDir = arg;
        } else if (opts.outputManifestPath.empty()) {
            opts.outputManifestPath = arg;
        } else {
            std::wcerr << L"Bilinmeyen arguman: " << arg << L"\n";
            return 1;
        }
    }

    if (opts.outputManifestPath.empty()) {
        opts.outputManifestPath = opts.sourceDir / L"crclist.txt";
    }

    const auto result = patcher::BuildCrclistFromDirectory(opts);
    if (!result.success) {
        std::wcerr << result.error << L"\n";
        return 1;
    }

    for (const auto& w : result.warnings) {
        std::wcout << L"[!] " << w << L"\n";
    }
    for (const auto& e : result.entries) {
        std::wcout << e.relativePath << L" -> " << patcher::Utf8ToWide(e.hash) << L"\n";
    }

    std::wcout << L"\nTamamlandi! " << result.entries.size() << L" dosya yazildi -> "
               << opts.outputManifestPath.wstring() << L"\n";
    return 0;
}
