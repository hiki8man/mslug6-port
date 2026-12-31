#pragma once

#include <filesystem>

#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace dream::boot {

// A lock on the file itself stops protecting writers when a rename replaces it.
// Windows uses a named mutex, POSIX locks the containing directory.
class WriterLock {
#ifdef _WIN32
    HANDLE mutex_;
#else
    int fd_;
#endif
public:
    bool locked = false;
    WriterLock(const WriterLock&) = delete;
    WriterLock& operator=(const WriterLock&) = delete;
    WriterLock([[maybe_unused]] const std::filesystem::path& dir,
               [[maybe_unused]] const wchar_t* name, bool wait) {
#ifdef _WIN32
        mutex_ = CreateMutexW(nullptr, FALSE, name);
        if (mutex_) {
            auto result = WaitForSingleObject(mutex_, wait ? 2000 : 0);
            locked = result == WAIT_OBJECT_0 || result == WAIT_ABANDONED;
        }
#else
        fd_ = open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        locked = fd_ >= 0 && flock(fd_, LOCK_EX | (wait ? 0 : LOCK_NB)) == 0;
#endif
    }
    ~WriterLock() {
#ifdef _WIN32
        if (locked)
            ReleaseMutex(mutex_);
        if (mutex_)
            CloseHandle(mutex_);
#else
        if (fd_ >= 0)
            close(fd_);
#endif
    }
};

}  // namespace dream::boot
