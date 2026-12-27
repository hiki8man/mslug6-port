#pragma once

#include <fstream>

#include "aw/atomic_file.h"

namespace dream::aw::detail {

enum class NvramRead { loaded, missing, failed };

inline NvramRead read_nvram(const std::filesystem::path& path, std::span<std::uint8_t> image) {
#ifdef _WIN32
    // A rename can still be completing when the new file becomes visible.
    // Share deletion so the read continues on its original image throughout.
    for (unsigned retry = 0;; ++retry) {
        HANDLE file = CreateFileW(path.c_str(), GENERIC_READ,
                                  FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                  nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file != INVALID_HANDLE_VALUE) {
            LARGE_INTEGER size{};
            DWORD read = 0;
            const bool complete = GetFileSizeEx(file, &size) &&
                size.QuadPart == static_cast<LONGLONG>(image.size()) &&
                ReadFile(file, image.data(), static_cast<DWORD>(image.size()), &read, nullptr) &&
                read == image.size();
            CloseHandle(file);
            return complete ? NvramRead::loaded : NvramRead::failed;
        }
        const DWORD reason = GetLastError();
        if (reason == ERROR_FILE_NOT_FOUND || reason == ERROR_PATH_NOT_FOUND)
            return NvramRead::missing;
        if (retry == 8 || (reason != ERROR_SHARING_VIOLATION && reason != ERROR_ACCESS_DENIED))
            return NvramRead::failed;
        Sleep(2);
    }
#else
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input)
        return errno == ENOENT ? NvramRead::missing : NvramRead::failed;
    if (input.tellg() != static_cast<std::streamoff>(image.size()))
        return NvramRead::failed;
    input.seekg(0);
    return input.read(reinterpret_cast<char*>(image.data()), static_cast<std::streamsize>(image.size()))
        ? NvramRead::loaded : NvramRead::failed;
#endif
}

}  // namespace dream::aw::detail
