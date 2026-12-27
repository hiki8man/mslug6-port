#pragma once

#include <filesystem>

namespace dream::host {

// The application chooses the portable layout once, before starting workers.
// A developer profile still resolves its own cart, Flash and user directories.
struct Paths {
    std::filesystem::path root, data, settings, logs, nvram, states;

    static Paths portable(const std::filesystem::path& root) {
        return {root,          root / "data",  root / "config.toml",
                root / "logs", root / "nvram", root / "states"};
    }
};

inline std::filesystem::path development_profile(const std::filesystem::path& dir) {
    std::error_code ec;
    if (dir.filename() == "game") {
        const auto source = dir.parent_path().parent_path() / "game" / "game.toml";
        if (std::filesystem::is_regular_file(source, ec))
            return source;
    }
    return {};
}

// Non-owning, installed for a synchronous DLL run only. Static builds and
// legacy launchers keep their normal executable-directory discovery.
inline const Paths* launcher = nullptr;

inline std::filesystem::path data_dir(const std::filesystem::path& root) {
    return launcher && launcher->root == root ? launcher->data : root / "data";
}

}  // namespace dream::host
