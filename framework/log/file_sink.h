#pragma once

#include <filesystem>
#include <string_view>

namespace dream::log::detail {

void install_crash_handler(const std::filesystem::path& path, bool dump) noexcept;
void uninstall_crash_handler() noexcept;

class FileSink {
public:
    FileSink() = default;
    FileSink(const FileSink&) = delete;
    FileSink& operator=(const FileSink&) = delete;
    ~FileSink();
    bool open(const std::filesystem::path& directory);
    bool append(std::string_view text) noexcept;
    const std::filesystem::path& path() const { return path_; }

private:
    bool write_all(std::string_view text) noexcept;
    std::filesystem::path path_;
    std::size_t bytes_ = 0;
#ifdef _WIN32
    void* handle_ = nullptr;
#else
    int fd_ = -1;
#endif
};
}  // namespace dream::log::detail
