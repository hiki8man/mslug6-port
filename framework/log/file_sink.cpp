#include "file_sink.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <string>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace dream::log::detail {
namespace {
namespace fs = std::filesystem;

bool owned_filename(std::u8string_view file) {
    // YYYYMMDD-HHMMSS-mmm-PID.log. Never prune other tools' logs or dumps.
    if (file.size() < 25 || file.size() > 34 || !file.ends_with(u8".log"))
        return false;
    for (std::size_t i = 0; i < file.size() - 4; ++i) {
        if (i == 8 || i == 15 || i == 19) {
            if (file[i] != '-')
                return false;
        } else if (file[i] < '0' || file[i] > '9') {
            return false;
        }
    }
    return true;
}

void prune(const fs::path& current) {
    std::vector<fs::path> old;
    for (const auto& entry : fs::directory_iterator(current.parent_path())) {
        std::error_code error;
        if (entry.path() != current && fs::is_regular_file(entry.symlink_status(error)) &&
            owned_filename(entry.path().filename().u8string()))
            old.push_back(entry.path());
    }
    std::sort(old.begin(), old.end());
    for (std::size_t i = 0; i + 9 < old.size(); ++i) {
#ifdef _WIN32
        // Live writers omit FILE_SHARE_DELETE, including in other instances.
        DeleteFileW(old[i].c_str());
#else
        const int fd = ::open(old[i].c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
        if (fd >= 0) {
            if (flock(fd, LOCK_EX | LOCK_NB) == 0)
                ::unlink(old[i].c_str());
            ::close(fd);
        }
#endif
    }
}
}  // namespace

FileSink::~FileSink() {
#ifdef _WIN32
    if (handle_)
        CloseHandle(handle_);
#else
    if (fd_ >= 0)
        ::close(fd_);
#endif
}

bool FileSink::open(const fs::path& directory) {
    fs::create_directories(directory);
    using namespace std::chrono;
    const auto now = system_clock::now();
    const auto seconds = system_clock::to_time_t(now);
    std::tm local{};
#ifdef _WIN32
    if (localtime_s(&local, &seconds))
        return false;
    const auto pid = static_cast<unsigned long>(GetCurrentProcessId());
#else
    if (!localtime_r(&seconds, &local))
        return false;
    const auto pid = static_cast<unsigned long>(getpid());
#endif
    char stamp[32];
    if (!std::strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", &local))
        return false;
    const auto ms = static_cast<unsigned>(duration_cast<milliseconds>(now.time_since_epoch()).count() % 1000);
    // Exclusive creation also protects against PID reuse or a wall-clock adjustment.
    for (unsigned n = 0; n < 1000; ++n) {
        char file[64];
        std::snprintf(file, sizeof file, "%s-%03u-%lu.log", stamp, (ms + n) % 1000, pid);
        path_ = directory / file;
#ifdef _WIN32
        const auto handle = CreateFileW(path_.c_str(), FILE_APPEND_DATA,
                                        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                        CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle == INVALID_HANDLE_VALUE) {
            if (GetLastError() == ERROR_FILE_EXISTS)
                continue;
            return false;
        }
        handle_ = handle;
#else
        fd_ = ::open(path_.c_str(), O_WRONLY | O_APPEND | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        if (fd_ < 0) {
            if (errno == EEXIST)
                continue;
            return false;
        }
        if (flock(fd_, LOCK_EX | LOCK_NB) != 0)
            return false;
#endif
        try {
            prune(path_);
        } catch (...) {
            // Retention failures must not prevent diagnostics.
        }
        return true;
    }
    return false;
}

bool FileSink::write_all(std::string_view text) noexcept {
    while (!text.empty()) {
#ifdef _WIN32
        DWORD written = 0;
        if (!WriteFile(handle_, text.data(), static_cast<DWORD>(text.size()), &written, nullptr) ||
            !written)
            return false;
#else
        const auto written = ::write(fd_, text.data(), text.size());
        if (written < 0 && errno == EINTR)
            continue;
        if (written <= 0)
            return false;
#endif
        text.remove_prefix(static_cast<std::size_t>(written));
    }
    return true;
}

bool FileSink::append(std::string_view text) noexcept {
    // Reserve room for the limit notice and the direct Windows exception record.
    constexpr std::size_t limit = 5 * 1024 * 1024 - 512;
    if (text.size() > limit - bytes_) {
        write_all("[WARN ] [core] log size limit reached\n");
        return false;
    }
    bytes_ += text.size();
    return write_all(text);
}
}  // namespace dream::log::detail
