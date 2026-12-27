#include "rom/rom_setup.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "host/paths.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

#ifdef DREAM_WITH_RENDERER
#include <SDL3/SDL.h>
#endif

#include "dream/runtime/i18n.h"

#include <miniz.h>

namespace dream::rom {

namespace fs = std::filesystem;

fs::path executable_dir(const char* argv0) {
    if (host::launcher)
        return host::launcher->root;
#ifdef _WIN32
    wchar_t buf[32768];
    const DWORD n = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
    if (n > 0 && n < std::size(buf))
        return fs::path(buf).parent_path();
#endif
    std::error_code ec;
    if (argv0 && *argv0) {
        fs::path p = fs::absolute(fs::path(argv0), ec);
        if (!ec && p.has_parent_path())
            return p.parent_path();
    }
    return fs::current_path(ec);
}

namespace {

std::string to_lower_ascii(std::string_view s) {
    std::string out(s);
    for (char& ch : out) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return out;
}

std::string_view trim_sv(std::string_view s) noexcept {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
    return s;
}

void load_saved_language(const fs::path& exe_dir, const fs::path& data_dir) {
    auto& cat = i18n::global();
    cat.load_directory(exe_dir / "locales");
    cat.load_directory(data_dir / "locales");
    cat.set_language("en");

    auto try_read_lang = [&](const fs::path& path) -> bool {
        std::ifstream in(path, std::ios::binary);
        if (!in)
            return false;
        std::string line;
        while (std::getline(in, line)) {
            const auto hash = line.find('#');
            if (hash != std::string::npos)
                line.resize(hash);
            const auto eq = line.find('=');
            if (eq == std::string::npos)
                continue;
            const std::string_view k = trim_sv(std::string_view(line).substr(0, eq));
            if (k != "language")
                continue;
            std::string_view v = trim_sv(std::string_view(line).substr(eq + 1));
            if (v.size() >= 2 && v.front() == '"' && v.back() == '"')
                v = v.substr(1, v.size() - 2);
            if (!v.empty()) {
                cat.set_language(v);
                return true;
            }
        }
        return false;
    };

    const auto settings = host::launcher ? host::launcher->settings : exe_dir / "config.toml";
    if (!try_read_lang(settings) && !try_read_lang(data_dir / "config.toml"))
        try_read_lang(data_dir / "bindings.txt");
}

bool compute_file_crc32(const fs::path& p, std::uint32_t& crc_out, std::uint64_t& size_out) {
    std::ifstream in(p, std::ios::binary);
    if (!in)
        return false;
    std::vector<char> buf(1024 * 1024);
    mz_ulong crc = MZ_CRC32_INIT;
    size_out = 0;
    while (in) {
        in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
        const std::streamsize got = in.gcount();
        if (got > 0) {
            crc = mz_crc32(crc, reinterpret_cast<const unsigned char*>(buf.data()),
                           static_cast<std::size_t>(got));
            size_out += static_cast<std::uint64_t>(got);
        }
    }
    crc_out = static_cast<std::uint32_t>(crc);
    return in.eof() && !in.bad();
}

bool verify_cart_chips(const fs::path& cart_dir, const Cartridge& cart, std::string& error) {
    for (const auto& chip : cart.chips) {
        const fs::path p = cart_dir / chip.filename;
        std::uint32_t crc = 0;
        std::uint64_t sz = 0;
        if (!compute_file_crc32(p, crc, sz)) {
            error = i18n::format("rom.err_missing_file", {chip.filename});
            return false;
        }
        if (sz != chip.size) {
            error = i18n::format("rom.err_bad_size", {chip.filename, std::to_string(sz)});
            return false;
        }
        if (crc != chip.expected_crc) {
            char got_buf[16], exp_buf[16];
            std::snprintf(got_buf, sizeof got_buf, "%08X", crc);
            std::snprintf(exp_buf, sizeof exp_buf, "%08X", chip.expected_crc);
            error = i18n::format("rom.err_bad_crc", {chip.filename, got_buf, exp_buf});
            return false;
        }
    }
    return true;
}

bool prompt_user_for_rom(const fs::path& data_dir, const std::string& detail) {
    std::string msg = i18n::tr("rom.dialog_missing");
    msg += "\n\n";
    if (!detail.empty()) {
        msg += i18n::format("rom.dialog_reason", {detail});
        msg += "\n\n";
    }
    msg += i18n::tr("rom.dialog_instruction");
    msg += "\n";
#ifdef _WIN32
    auto u8 = data_dir.u8string();
    msg.append(reinterpret_cast<const char*>(u8.data()), u8.size());
#else
    msg += data_dir.string();
#endif
    msg += "\n\n";
    msg += i18n::tr("rom.dialog_cleanup");

#ifdef DREAM_WITH_RENDERER
    const SDL_MessageBoxButtonData buttons[] = {
        {SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, i18n::tr("rom.btn_exit")},
        {SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 1, i18n::tr("rom.btn_confirm")},
    };
    SDL_MessageBoxData data{};
    data.flags = SDL_MESSAGEBOX_INFORMATION;
    data.window = nullptr;
    data.title = i18n::tr("rom.dialog_title");
    data.message = msg.c_str();
    data.numbuttons = 2;
    data.buttons = buttons;
    int button_id = 0;
    if (SDL_ShowMessageBox(&data, &button_id))
        return button_id == 1;
#endif
    std::fprintf(stderr, "%s\n", msg.c_str());
    return false;
}

}  // namespace

bool valid_cartridge(const Cartridge& cart) {
    auto basename = [](std::string_view name) {
        return !name.empty() && name != "." && name != ".." &&
               name.find_first_of("/\\:") == std::string_view::npos;
    };
    if (!cart.region().checked_extent(cart.chips) || cart.payload_offset < 0x6C ||
        !cart.payload_size ||
        static_cast<std::uint64_t>(cart.payload_offset) + cart.payload_size >
            cart.chips.front().visible_size() ||
        !basename(cart.payload_filename))
        return false;
    return std::ranges::all_of(cart.chips, [&](const ChipSpec& chip) {
        return basename(chip.filename) &&
               to_lower_ascii(chip.filename) != to_lower_ascii(cart.payload_filename);
    });
}

bool verify_prepared(const fs::path& cart_dir, const Cartridge& cart, const fs::path& payload,
                     std::uint32_t payload_crc, std::string& error) {
    std::uint32_t crc = 0;
    std::uint64_t size = 0;
    if (!valid_cartridge(cart) || !compute_file_crc32(payload, crc, size) ||
        size != cart.payload_size || crc != payload_crc) {
        error = "prepared program does not match the translated cartridge";
        return false;
    }
    return verify_cart_chips(cart_dir, cart, error);
}

std::shared_ptr<const PreparedCartridge> prepare(const char* argv0, const Cartridge& cart,
                                                 fs::path& data_dir) {
    // Each executable has one immutable, statically linked cartridge. Keep it
    // alive between offline boards, the lobby, matches and renderer restarts.
    static std::mutex mutex;
    static std::shared_ptr<const PreparedCartridge> resident;
    static const Cartridge* linked = nullptr;
    const auto root = executable_dir(argv0);
    data_dir = host::data_dir(root);
    const std::lock_guard lock(mutex);
    if (resident && linked == &cart)
        return resident;
    load_saved_language(root, data_dir);
    for (;;) {
        std::string error;
        auto loaded = load_cartridge(root, cart, error);
        if (loaded) {
            linked = &cart;
            resident = std::move(loaded);
            return resident;
        }
        if (!prompt_user_for_rom(data_dir, error))
            return {};
    }
}

}  // namespace dream::rom
