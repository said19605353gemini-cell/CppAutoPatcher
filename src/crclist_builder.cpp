#include "crclist_builder.hpp"
#include "config.hpp"
#include "manifest.hpp"

#include <algorithm>
#include <fstream>
#include <sstream>
#include <unordered_map>

namespace fs = std::filesystem;

namespace patcher {

namespace {

std::wstring ToLowerW(std::wstring s) {
    for (wchar_t& c : s) {
        if (c >= L'A' && c <= L'Z') c = c - L'A' + L'a';
    }
    return s;
}

std::wstring CleanPrefix(std::wstring prefix) {
    for (wchar_t& c : prefix) {
        if (c == L'\\') c = L'/';
    }
    while (!prefix.empty() && prefix.front() == L'/') prefix.erase(prefix.begin());
    while (!prefix.empty() && prefix.back() == L'/') prefix.pop_back();
    return prefix;
}

bool ShouldIgnoreGeneratedFile(const std::wstring& relNormalized) {
    const std::wstring lower = ToLowerW(relNormalized);
    const auto slash = lower.find_last_of(L'/');
    const std::wstring name = (slash == std::wstring::npos) ? lower : lower.substr(slash + 1);
    if (name == L"crclist.txt" || name == L"crclsit.txt" ||
        name == L"autopatcher.exe" || name == L"crclistgen.exe" || name == L"crclistgenerator.exe" ||
        name == L"patcher.ini" || name == L"thumbs.db" || name == L"desktop.ini") {
        return true;
    }
    if (name.size() > 9 && name.compare(name.size() - 9, 9, L".patchtmp") == 0) return true;
    if (name.size() > 4 && name.compare(name.size() - 4, 4, L".old") == 0) return true;
    return false;
}

} // namespace

CrclistBuildResult BuildCrclistFromDirectory(
    const CrclistBuildOptions& opts,
    const CrclistProgressCallback& progressCb,
    const std::atomic<bool>* cancelFlag) {

    CrclistBuildResult res;

    std::error_code ec;
    if (opts.sourceDir.empty() || !fs::exists(opts.sourceDir, ec) || !fs::is_directory(opts.sourceDir, ec)) {
        res.error = L"Kaynak klasör bulunamadı: " + opts.sourceDir.wstring();
        return res;
    }

    const fs::path outManifest = opts.outputManifestPath.empty()
        ? (opts.sourceDir / L"crclist.txt")
        : opts.outputManifestPath;

    const std::wstring prefix = CleanPrefix(opts.pathPrefix);
    const bool outExists = fs::exists(outManifest, ec);

    struct ScannedFile {
        fs::path fullPath;
        std::wstring relPath;
    };
    std::vector<ScannedFile> files;

    std::error_code iterEc;
    for (fs::recursive_directory_iterator it(opts.sourceDir, iterEc), end; it != end && !iterEc; it.increment(iterEc)) {
        if (cancelFlag && cancelFlag->load(std::memory_order_relaxed)) {
            res.error = L"İşlem iptal edildi.";
            return res;
        }
        std::error_code itemEc;
        const auto& entry = *it;
        if (!entry.is_regular_file(itemEc) || itemEc) continue;

        const fs::path rel = fs::relative(entry.path(), opts.sourceDir, itemEc);
        if (itemEc) continue;

        std::wstring candidateRel = rel.wstring();
        if (!prefix.empty()) {
            candidateRel = prefix + L"/" + candidateRel;
        }

        std::wstring normRel;
        if (!NormalizeAndValidateRelativePath(candidateRel, normRel)) {
            res.warnings.push_back(L"Geçersiz yol atlandı: " + candidateRel);
            continue;
        }
        if (ShouldIgnoreGeneratedFile(normRel)) {
            continue;
        }
        if (outExists && fs::equivalent(entry.path(), outManifest, itemEc) && !itemEc) {
            continue;
        }

        files.push_back({entry.path(), normRel});
    }

    if (files.empty()) {
        res.error = L"Seçilen klasörde işlenecek dosya bulunamadı.";
        return res;
    }

    std::sort(files.begin(), files.end(), [](const ScannedFile& a, const ScannedFile& b) {
        return ToLowerW(a.relPath) < ToLowerW(b.relPath);
    });

    std::ostringstream manifestStream;
    if (opts.includeHeaderComment) {
        manifestStream << "# AutoPatcher Manifest (" << WideToUtf8(HashAlgorithmName(opts.algorithm)) << ")\n";
    }

    const bool doCopyAssets = !opts.copyAssetsDir.empty();
    if (doCopyAssets) {
        fs::create_directories(opts.copyAssetsDir, ec);
        if (ec) {
            res.error = L"Asset kopyalama klasörü oluşturulamadı: " + opts.copyAssetsDir.wstring();
            return res;
        }
    }

    std::unordered_map<std::wstring, std::wstring> seenAssetNames;
    res.entries.reserve(files.size());

    for (std::size_t i = 0; i < files.size(); ++i) {
        if (cancelFlag && cancelFlag->load(std::memory_order_relaxed)) {
            res.error = L"İşlem iptal edildi.";
            return res;
        }

        const auto& f = files[i];
        if (progressCb) {
            progressCb(i, files.size(), f.relPath);
        }

        GeneratedFileEntry outEntry;
        outEntry.relativePath = f.relPath;
        std::wstring hashErr;
        if (!ComputeFileHash(f.fullPath, opts.algorithm, outEntry.hash, &outEntry.size, {}, cancelFlag, &hashErr)) {
            res.error = L"Hash hesaplanamadı (" + f.relPath + L"): " + hashErr;
            return res;
        }

        const std::string relUtf8 = WideToUtf8(outEntry.relativePath);
        switch (opts.format) {
            case ManifestLineFormat::Slash:
                manifestStream << relUtf8 << "/" << outEntry.hash << "\n";
                break;
            case ManifestLineFormat::Pipe:
                manifestStream << relUtf8 << "|" << outEntry.hash << "|" << outEntry.size << "\n";
                break;
            case ManifestLineFormat::Sha256Sum:
                manifestStream << outEntry.hash << "  " << relUtf8 << "\n";
                break;
        }

        if (doCopyAssets) {
            const auto slashPos = outEntry.relativePath.find_last_of(L'/');
            const std::wstring baseName = (slashPos == std::wstring::npos) ? outEntry.relativePath : outEntry.relativePath.substr(slashPos + 1);
            const std::wstring lowerBase = ToLowerW(baseName);
            std::wstring targetAssetName = baseName;

            if (seenAssetNames.contains(lowerBase)) {
                targetAssetName = outEntry.relativePath;
                for (wchar_t& ch : targetAssetName) {
                    if (ch == L'/') ch = L'_';
                }
                res.warnings.push_back(L"Aynı isimli dosya çakışması: " + baseName + L" -> " + targetAssetName);
            } else {
                seenAssetNames[lowerBase] = outEntry.relativePath;
            }

            outEntry.copiedAssetName = targetAssetName;
            const fs::path dst = opts.copyAssetsDir / targetAssetName;
            if (!fs::equivalent(f.fullPath, dst, ec)) {
                ec.clear();
                fs::copy_file(f.fullPath, dst, fs::copy_options::overwrite_existing, ec);
                if (ec) {
                    res.error = L"Dosya kopyalanamadı (" + targetAssetName + L")";
                    return res;
                }
            }
        }

        res.entries.push_back(std::move(outEntry));
    }

    if (progressCb) {
        progressCb(files.size(), files.size(), L"");
    }

    res.manifestText = manifestStream.str();

    if (outManifest.has_parent_path()) {
        fs::create_directories(outManifest.parent_path(), ec);
    }
    std::ofstream out(outManifest, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        res.error = L"Manifest dosyası yazılamadı: " + outManifest.wstring();
        return res;
    }
    out.write(res.manifestText.data(), static_cast<std::streamsize>(res.manifestText.size()));
    if (!out.good()) {
        res.error = L"Manifest dosyası yazılırken disk hatası oluştu.";
        return res;
    }

    res.success = true;
    return res;
}

} // namespace patcher
