#include "diag_logger.hpp"
#include "config.hpp"

#include <windows.h>

#include <cstdio>
#include <mutex>

namespace patcher {

namespace {

std::mutex g_diagMutex;
bool g_initialized = false;
std::filesystem::path g_logDir;
std::filesystem::path g_logPath;
std::filesystem::path g_dumpPath;
LPTOP_LEVEL_EXCEPTION_FILTER g_prevFilter = nullptr;
bool g_crashHandlerInstalled = false;

const char* LevelTag(DiagLevel level) {
    switch (level) {
        case DiagLevel::Info:  return "INFO ";
        case DiagLevel::Ok:    return "OK   ";
        case DiagLevel::Warn:  return "WARN ";
        case DiagLevel::Error: return "ERR  ";
        case DiagLevel::Fatal: return "FATAL";
    }
    return "INFO ";
}

void AppendLineUnlocked(const std::string& utf8Line) {
    if (!g_initialized || g_logPath.empty()) {
        return;
    }
    HANDLE hFile = CreateFileW(
        g_logPath.c_str(),
        FILE_APPEND_DATA,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr,
        OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        return;
    }

    DWORD written = 0;
    WriteFile(hFile, utf8Line.data(), static_cast<DWORD>(utf8Line.size()), &written, nullptr);
    FlushFileBuffers(hFile);
    CloseHandle(hFile);
}

void WriteLineUnlocked(DiagLevel level, const wchar_t* component, const std::wstring& message) {
    SYSTEMTIME st{};
    GetLocalTime(&st);

    const std::string compUtf8 = component ? WideToUtf8(component) : "CORE";
    const std::string msgUtf8 = WideToUtf8(message);

    char header[96]{};
    snprintf(
        header, sizeof(header),
        "%04u-%02u-%02u %02u:%02u:%02u.%03u [T:%lu] [%s] [%s] ",
        st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
        static_cast<unsigned long>(GetCurrentThreadId()),
        LevelTag(level),
        compUtf8.c_str());

    std::string fullLine(header);
    fullLine += msgUtf8;
    fullLine += "\r\n";
    AppendLineUnlocked(fullLine);
}

// DbgHelp.dll yalnizca cokme aninda dinamik yuklenir (/MT bagimliligini korur)
using MiniDumpWriteDumpFn = BOOL(WINAPI*)(
    HANDLE hProcess,
    DWORD ProcessId,
    HANDLE hFile,
    int DumpType,
    void* ExceptionParam,
    void* UserStreamParam,
    void* CallbackParam);

#pragma pack(push, 8)
struct MiniDumpExceptionInfoCompat {
    DWORD ThreadId;
    PEXCEPTION_POINTERS ExceptionPointers;
    BOOL ClientPointers;
};
#pragma pack(pop)

LONG WINAPI CrashExceptionFilter(EXCEPTION_POINTERS* exInfo) {
    if (exInfo && exInfo->ExceptionRecord) {
        const auto* rec = exInfo->ExceptionRecord;
        wchar_t buf[512]{};

        HMODULE faultMod = nullptr;
        wchar_t modPath[MAX_PATH]{};
        unsigned long long offset = 0;
        if (GetModuleHandleExW(
                GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                reinterpret_cast<LPCWSTR>(rec->ExceptionAddress),
                &faultMod) && faultMod) {
            GetModuleFileNameW(faultMod, modPath, MAX_PATH);
            offset = static_cast<unsigned long long>(
                reinterpret_cast<uintptr_t>(rec->ExceptionAddress) - reinterpret_cast<uintptr_t>(faultMod));
        }

        swprintf_s(
            buf,
            L"Unhandled SEH Exception: code=0x%08lX addr=0x%p module=%s (+0x%llX)",
            rec->ExceptionCode,
            rec->ExceptionAddress,
            modPath[0] ? modPath : L"<unknown>",
            offset);
        DiagLog(DiagLevel::Fatal, L"CRASH", buf);

        if (!g_dumpPath.empty()) {
            HMODULE hDbgHelp = LoadLibraryW(L"dbghelp.dll");
            if (hDbgHelp) {
                auto pMiniDumpWriteDump = reinterpret_cast<MiniDumpWriteDumpFn>(
                    GetProcAddress(hDbgHelp, "MiniDumpWriteDump"));
                if (pMiniDumpWriteDump) {
                    HANDLE hDump = CreateFileW(
                        g_dumpPath.c_str(),
                        GENERIC_WRITE,
                        0,
                        nullptr,
                        CREATE_ALWAYS,
                        FILE_ATTRIBUTE_NORMAL,
                        nullptr);
                    if (hDump != INVALID_HANDLE_VALUE) {
                        MiniDumpExceptionInfoCompat mei{};
                        mei.ThreadId = GetCurrentThreadId();
                        mei.ExceptionPointers = exInfo;
                        mei.ClientPointers = FALSE;
                        // MiniDumpWithDataSegs (1) | MiniDumpWithHandleData (4) | MiniDumpWithThreadInfo (0x1000)
                        const BOOL ok = pMiniDumpWriteDump(
                            GetCurrentProcess(),
                            GetCurrentProcessId(),
                            hDump,
                            0x00001005,
                            &mei,
                            nullptr,
                            nullptr);
                        FlushFileBuffers(hDump);
                        CloseHandle(hDump);
                        DiagLog(ok ? DiagLevel::Ok : DiagLevel::Error,
                                L"CRASH",
                                ok ? (L"Minidump kaydedildi: " + g_dumpPath.wstring())
                                   : (L"Minidump yazilamadi, Win32 err=" + std::to_wstring(GetLastError())));
                    } else {
                        DiagLog(DiagLevel::Error, L"CRASH",
                                L"Minidump dosyasi acilamadi (" + g_dumpPath.wstring() +
                                L"), err=" + std::to_wstring(GetLastError()));
                    }
                }
                FreeLibrary(hDbgHelp);
            }
        }
    }

    if (g_prevFilter) {
        return g_prevFilter(exInfo);
    }
    return EXCEPTION_EXECUTE_HANDLER;
}

} // namespace

void InitDiagLogger(const std::filesystem::path& logDir, bool installCrashHandler) {
    std::lock_guard<std::mutex> lock(g_diagMutex);
    if (logDir.empty()) return;

    std::error_code ec;
    std::filesystem::create_directories(logDir, ec);

    g_logDir = logDir;
    g_logPath = logDir / L"autopatcher_syserr.txt";
    g_dumpPath = logDir / L"autopatcher_crash.dmp";

    // Log 2 MB uzerine ciktiysa .old.txt olarak dondur
    if (std::filesystem::exists(g_logPath, ec)) {
        const auto sz = std::filesystem::file_size(g_logPath, ec);
        if (!ec && sz > 2ULL * 1024ULL * 1024ULL) {
            const auto rotated = logDir / L"autopatcher_syserr.old.txt";
            MoveFileExW(g_logPath.c_str(), rotated.c_str(), MOVEFILE_REPLACE_EXISTING);
        }
    }

    g_initialized = true;
    WriteLineUnlocked(DiagLevel::Info, L"SESSION",
                      L"==================== OTURUM BASLADI (PID=" + std::to_wstring(GetCurrentProcessId()) + L") ====================");

    if (installCrashHandler && !g_crashHandlerInstalled) {
        g_prevFilter = SetUnhandledExceptionFilter(CrashExceptionFilter);
        g_crashHandlerInstalled = true;
    }
}

void ShutdownDiagLogger() {
    std::lock_guard<std::mutex> lock(g_diagMutex);
    if (g_initialized) {
        WriteLineUnlocked(DiagLevel::Info, L"SESSION", L"==================== OTURUM KAPANDI ====================");
    }
    if (g_crashHandlerInstalled) {
        SetUnhandledExceptionFilter(g_prevFilter);
        g_prevFilter = nullptr;
        g_crashHandlerInstalled = false;
    }
    g_initialized = false;
}

void DiagLog(DiagLevel level, const wchar_t* component, const std::wstring& message) {
    std::lock_guard<std::mutex> lock(g_diagMutex);
    if (!g_initialized) {
        return;
    }
    WriteLineUnlocked(level, component, message);
}

std::filesystem::path GetDiagLogPath() {
    std::lock_guard<std::mutex> lock(g_diagMutex);
    return g_logPath;
}

std::filesystem::path GetCrashDumpPath() {
    std::lock_guard<std::mutex> lock(g_diagMutex);
    return g_dumpPath;
}

} // namespace patcher
