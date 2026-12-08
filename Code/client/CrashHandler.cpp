#include <BranchInfo.h>
#include "CrashHandler.h"
#include <DbgHelp.h>
#include <Windows.h>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <strsafe.h>

using time_point = std::chrono::system_clock::time_point;

std::string SerializeTimePoint(const time_point& time, const std::string& format)
{
    std::time_t tt = std::chrono::system_clock::to_time_t(time);
    std::tm tm = *std::gmtime(&tt); // GMT (UTC)
    // std::tm tm = *std::localtime(&tt); //Locale time-zone, usually UTC by default.
    std::stringstream ss;
    ss << std::put_time(&tm, format.c_str());
    return ss.str();
}

namespace
{
// How long the faulting thread waits for the dump before letting the crash go on.
constexpr DWORD cDumpTimeoutMs = 15000;

// The dump is written by a thread created at startup. Writing it from the thread that faulted can deadlock, for
// example when that thread holds a heap or loader lock that dbghelp needs. A thread created while crashing would wait
// on the loader lock too. With the dump on its own thread, the faulting thread can give up after a while, so a dump
// that hangs ends in a normal crash instead of a frozen game.
HANDLE s_dumpRequested = nullptr;
HANDLE s_dumpDone = nullptr;
PEXCEPTION_POINTERS s_pDumpExceptionInfo = nullptr;
DWORD s_dumpFaultingThreadId = 0;

void WriteDump(PEXCEPTION_POINTERS pExceptionInfo, DWORD aFaultingThreadId) noexcept
{
    HANDLE hDumpFile = INVALID_HANDLE_VALUE;
    try
    {
        MINIDUMP_EXCEPTION_INFORMATION M;
        char dumpPath[MAX_PATH];

        M.ThreadId = aFaultingThreadId;
        M.ExceptionPointers = pExceptionInfo;
        M.ClientPointers = 0;

        std::ostringstream oss;
        oss << "crash_" << SerializeTimePoint(std::chrono::system_clock::now(), "UTC_%Y-%m-%d_%H-%M-%S") << ".dmp";

        GetModuleFileNameA(NULL, dumpPath, sizeof(dumpPath));
        std::filesystem::path modulePath(dumpPath);
        auto subPath = modulePath.parent_path();

        CrashHandler::RemovePreviousDump(subPath);

        subPath /= oss.str();

        hDumpFile = CreateFileA(subPath.string().c_str(), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);

        // baseline settings from https://stackoverflow.com/a/63123214/5273909
        auto dumpSettings = MiniDumpWithDataSegs | MiniDumpWithProcessThreadData | MiniDumpWithHandleData | MiniDumpWithThreadInfo |
                            /*
                            //MiniDumpWithPrivateReadWriteMemory | // this one gens bad dump
                            MiniDumpWithUnloadedModules |
                            MiniDumpWithFullMemoryInfo |
                            MiniDumpWithTokenInformation |
                            MiniDumpWithPrivateWriteCopyMemory |
                            */
                            0;

        if (hDumpFile != INVALID_HANDLE_VALUE)
            MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), hDumpFile, (MINIDUMP_TYPE)dumpSettings, (pExceptionInfo) ? &M : NULL, NULL, NULL);
    }
    catch (...) // Mini-dump is best effort only.
    {
    }

    if (hDumpFile == INVALID_HANDLE_VALUE)
        spdlog::critical("VectoredExceptionHandler: coredump may have failed.");
    else
    {
        CloseHandle(hDumpFile);
        spdlog::critical("VectoredExceptionHandler: coredump created -> flush logs.");
    }
}

DWORD WINAPI DumpThreadMain(LPVOID) noexcept
{
    if (WaitForSingleObject(s_dumpRequested, INFINITE) == WAIT_OBJECT_0)
    {
        WriteDump(s_pDumpExceptionInfo, s_dumpFaultingThreadId);
        SetEvent(s_dumpDone);
    }
    return 0;
}

void FlushLogs() noexcept
{
    if (auto pLogger = spdlog::default_logger())
        pLogger->flush();
}
} // namespace

LONG WINAPI VectoredExceptionHandler(PEXCEPTION_POINTERS pExceptionInfo)
{
    static std::atomic_bool s_alreadyCrashed = false;
    auto retval = EXCEPTION_CONTINUE_SEARCH;

    // Handle only the first access violation. Later or nested ones pass through instead of blocking.
    if (pExceptionInfo->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION &&
        !s_alreadyCrashed.exchange(true))
    {
        spdlog::critical (__FUNCTION__ ": crash occurred!"); 
        
        spdlog::error(__FUNCTION__ ": exception code is {:x}, at address {}, flags {:x} ",
                      pExceptionInfo->ExceptionRecord->ExceptionCode,
                      pExceptionInfo->ExceptionRecord->ExceptionAddress,
                      pExceptionInfo->ExceptionRecord->ExceptionFlags);

        // The log is only flushed once a second, and the dump suspends every other thread. Write the crash to the
        // file now, so it's there even if the game never gets past the dump.
        FlushLogs();

#if (IS_MASTER)
        volatile static bool bMiniDump = false;
#else
        volatile static bool bMiniDump = true;
#endif
        if (bMiniDump)
        {
            if (s_dumpRequested && s_dumpDone)
            {
                s_pDumpExceptionInfo = pExceptionInfo;
                s_dumpFaultingThreadId = GetCurrentThreadId();
                SetEvent(s_dumpRequested);

                if (WaitForSingleObject(s_dumpDone, cDumpTimeoutMs) != WAIT_OBJECT_0)
                    spdlog::critical(__FUNCTION__ ": coredump didn't finish in {} ms, continuing without it.", cDumpTimeoutMs);
            }
            else
            {
                WriteDump(pExceptionInfo, GetCurrentThreadId());
            }

            FlushLogs();
        }

        // Something in STR breaks top-level unhandled exception filters.
        // The Win API for them is pretty clunky (non-atomic, not chainable), 
        // but they can do some important things. If someone actually set one
        // they probably meant it; make sure it actually runs.
        // This will make more CrashLogger mods work with STR.

        // Get the current unhandled exception filter. If it has changed
        // from when STR started up, invoke it here.
        LPTOP_LEVEL_EXCEPTION_FILTER pCurrentUnhandledExceptionFilter = SetUnhandledExceptionFilter(CrashHandler::GetOriginalUnhandledExceptionFilter());
        SetUnhandledExceptionFilter(pCurrentUnhandledExceptionFilter);
        if (pCurrentUnhandledExceptionFilter != CrashHandler::GetOriginalUnhandledExceptionFilter())
        {
            spdlog::critical(__FUNCTION__ ": UnhandledExceptionFilter() workaround triggered.");

            if ((*pCurrentUnhandledExceptionFilter)(pExceptionInfo) == EXCEPTION_CONTINUE_EXECUTION)
                retval = EXCEPTION_CONTINUE_EXECUTION;
        }

        // The exception may still be handled, and logging after spdlog::shutdown() crashes
        FlushLogs();
    }
    return retval;
}

LPTOP_LEVEL_EXCEPTION_FILTER CrashHandler::m_pUnhandled;
CrashHandler::CrashHandler()
{
    // Record the original (or as close as we can get) top-level unhandled exception handler.
    // We grab this so we can see if it is changed, presumably by a mod or even graphics drivers.
    // Something in STR breaks unhandled exception handling, so we'll fake it if necessary.
    // This is the only way to get the current setting, but the race is small.
    m_pUnhandled = SetUnhandledExceptionFilter(NULL);
    SetUnhandledExceptionFilter(m_pUnhandled);

    s_dumpRequested = CreateEventA(NULL, TRUE, FALSE, NULL);
    s_dumpDone = CreateEventA(NULL, TRUE, FALSE, NULL);
    if (s_dumpRequested && s_dumpDone)
    {
        if (HANDLE hThread = CreateThread(NULL, 0, &DumpThreadMain, NULL, 0, NULL))
            CloseHandle(hThread);
        else
            s_dumpDone = nullptr; // Without the thread, the faulting thread writes the dump itself.
    }

    m_handler = AddVectoredExceptionHandler(1, &VectoredExceptionHandler);
}

CrashHandler::~CrashHandler()
{
}

void CrashHandler::RemovePreviousDump(std::filesystem::path path)
{
    for (auto& entry : std::filesystem::directory_iterator(path))
    {
        if (entry.path().string().find("crash") != std::string::npos)
        {
            DeleteFileA(entry.path().string().c_str());
        }
    }
}
