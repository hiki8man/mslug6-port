#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace dream::aw::detail {

// Publish a complete file with one same-directory rename. Concurrent writers
// must never truncate a live file or remove a temporary file owned by a peer.
inline bool replace_file(const std::filesystem::path& path, std::span<const std::uint8_t> image) {
    namespace fs = std::filesystem;
    if (!path.has_filename())
        return false;
    std::error_code ec;
    if (path.has_parent_path())
        fs::create_directories(path.parent_path(), ec);
    if (ec)
        return false;
    const auto type = fs::symlink_status(path, ec).type();
    if (type != fs::file_type::not_found && type != fs::file_type::regular)
        return false;

#ifdef _WIN32
    const auto pid = GetCurrentProcessId();
#else
    const auto pid = ::getpid();
#endif
    static std::atomic<unsigned> sequence{0};
    for (unsigned attempt = 0; attempt < 32; ++attempt) {
        auto tmp = path;
        tmp += "." + std::to_string(pid) + "." +
               std::to_string(sequence.fetch_add(1, std::memory_order_relaxed)) + ".tmp";
#ifdef _WIN32
        HANDLE file = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                  FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) {
            if (GetLastError() == ERROR_FILE_EXISTS)
                continue;
            return false;
        }
        DWORD written = 0;
        const bool complete = WriteFile(file, image.data(), static_cast<DWORD>(image.size()),
                                        &written, nullptr) && written == image.size();
        if (CloseHandle(file) && complete) {
            // An XP-era reader can briefly hold the old image without FILE_SHARE_DELETE.
            for (unsigned retry = 0;; ++retry) {
                if (MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING))
                    return true;
                const DWORD reason = GetLastError();
                if (retry == 8 || (reason != ERROR_SHARING_VIOLATION && reason != ERROR_ACCESS_DENIED))
                    break;
                Sleep(2);
            }
        }
#else
        const int fd = ::open(tmp.c_str(), O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, 0600);
        if (fd < 0) {
            if (errno == EEXIST)
                continue;
            return false;
        }
        std::size_t written = 0;
        while (written < image.size()) {
            const auto count = ::write(fd, image.data() + written, image.size() - written);
            if (count < 0 && errno == EINTR)
                continue;
            if (count <= 0)
                break;
            written += static_cast<std::size_t>(count);
        }
        if (::close(fd) == 0 && written == image.size()) {
            fs::rename(tmp, path, ec);
            if (!ec)
                return true;
        }
#endif
        fs::remove(tmp, ec);
        return false;
    }
    return false;
}

}  // namespace dream::aw::detail
