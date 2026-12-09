#pragma once

#include <filesystem>
#include <string>

namespace patcher {

enum class DiagLevel {
    Info,
    Ok,
    Warn,
    Error,
    Fatal
};

// Exe klasorunde kalici autopatcher_syserr.txt dosyasini ve gerekirse crash minidump yakalayicisini baslatir.
void InitDiagLogger(const std::filesystem::path& logDir, bool installCrashHandler = true);
void ShutdownDiagLogger();

// Herhangi bir thread'den guvenle anlik (flush edilmis) syserr satiri yazar.
void DiagLog(DiagLevel level, const wchar_t* component, const std::wstring& message);

std::filesystem::path GetDiagLogPath();
std::filesystem::path GetCrashDumpPath();

} // namespace patcher
