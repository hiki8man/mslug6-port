#include <filesystem>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <bit>
#include <string>

#include <windows.h>
// dbghelp.h requires the Win32 type declarations above.
#include <dbghelp.h>

namespace dream::log::detail {
namespace {

// Install and uninstall run on the logging owner's thread. Never wait for that
// thread, the file writer or the CRT inside the unhandled exception filter.
struct CrashHandler {
    HANDLE log = INVALID_HANDLE_VALUE;
    LPTOP_LEVEL_EXCEPTION_FILTER previous = nullptr;
    HMODULE dbghelp = nullptr;
    decltype(&MiniDumpWriteDump) write_dump = nullptr;
    std::filesystem::path dump_path;
    bool dump_enabled = false;
};

CrashHandler handler;
enum : LONG { inactive, armed, handling };
volatile LONG state = inactive;

template <std::size_t N>
void append(const char (&line)[N]) noexcept {
    if (handler.log == INVALID_HANDLE_VALUE)
        return;
    DWORD written = 0;
    WriteFile(handler.log, line, static_cast<DWORD>(N - 1), &written, nullptr);
}

bool save_dump(EXCEPTION_POINTERS* exception) noexcept {
    if (!handler.write_dump)
        return false;
    const auto file = CreateFileW(handler.dump_path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                  FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return false;
    MINIDUMP_EXCEPTION_INFORMATION info{GetCurrentThreadId(), exception, FALSE};
    const auto ok = handler.write_dump(GetCurrentProcess(), GetCurrentProcessId(), file,
                                       MiniDumpNormal, &info, nullptr, nullptr);
    CloseHandle(file);
    return ok != FALSE;
}

LONG WINAPI on_exception(EXCEPTION_POINTERS* exception) noexcept {
    if (InterlockedCompareExchange(&state, handling, armed) != armed)
        return EXCEPTION_CONTINUE_SEARCH;

    // Write the exception code before attempting an optional best-effort dump.
    // No addresses, register values or paths in the text log.
    char message[] = "[ERROR] [core] unhandled exception code=0x00000000\r\n";
    DWORD code =
        exception && exception->ExceptionRecord ? exception->ExceptionRecord->ExceptionCode : 0;
    for (std::size_t i = 0; i < 8; ++i) {
        message[sizeof(message) - 4 - i] = "0123456789ABCDEF"[code & 15u];
        code >>= 4;
    }
    append(message);
    if (handler.dump_enabled) {
        if (exception && save_dump(exception))
            append("[INFO ] [core] minidump saved\r\n");
        else
            append("[WARN ] [core] minidump unavailable or failed\r\n");
    }

    const auto previous = handler.previous;
    InterlockedExchange(&state, armed);
    return previous && previous != on_exception ? previous(exception) : EXCEPTION_CONTINUE_SEARCH;
}

}  // namespace

void install_crash_handler(const std::filesystem::path& log_path, bool dump) noexcept {
    if (InterlockedCompareExchange(&state, inactive, inactive) != inactive)
        return;
    handler.log =
        CreateFileW(log_path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    handler.dump_enabled = dump;
    if (dump) {
        // Resolve up front from the Windows system directory. No DbgHelp import
        // or dependency on LoadLibraryEx flags unavailable on XP.
        try {
            handler.dump_path = log_path;
            handler.dump_path.replace_extension(L".dmp");
            wchar_t system[MAX_PATH];
            const auto length = GetSystemDirectoryW(system, MAX_PATH);
            if (length && length < MAX_PATH) {
                const auto dll = std::wstring(system, length) + L"\\dbghelp.dll";
                handler.dbghelp = LoadLibraryW(dll.c_str());
                if (handler.dbghelp)
                    handler.write_dump = std::bit_cast<decltype(handler.write_dump)>(
                        GetProcAddress(handler.dbghelp, "MiniDumpWriteDump"));
            }
        } catch (...) {
            // A dump is optional even when enabled. Keep the text handler.
        }
    }
    handler.previous = SetUnhandledExceptionFilter(on_exception);
    InterlockedExchange(&state, armed);
}

void uninstall_crash_handler() noexcept {
    if (InterlockedCompareExchange(&state, inactive, armed) != armed)
        return;
    const auto current = SetUnhandledExceptionFilter(handler.previous);
    if (current != on_exception)
        SetUnhandledExceptionFilter(current);
    if (handler.log != INVALID_HANDLE_VALUE)
        CloseHandle(handler.log);
    if (handler.dbghelp)
        FreeLibrary(handler.dbghelp);
    handler = {};
}

}  // namespace dream::log::detail

#else

namespace dream::log::detail {
void install_crash_handler(const std::filesystem::path&, bool) noexcept {}
void uninstall_crash_handler() noexcept {}
}  // namespace dream::log::detail

#endif
