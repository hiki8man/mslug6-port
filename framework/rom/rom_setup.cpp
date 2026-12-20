#include "rom/rom_setup.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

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
namespace {

namespace fs = std::filesystem;

fs::path executable_dir(const char* argv0) {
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

std::string basename_lower(std::string_view entry_name) {
    const auto slash = entry_name.find_last_of("/\\");
    const std::string_view base =
        (slash == std::string_view::npos) ? entry_name : entry_name.substr(slash + 1);
    return to_lower_ascii(base);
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

    if (!try_read_lang(data_dir / "config.toml"))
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

bool is_already_prepared(const fs::path& data_dir, const Cartridge& cart) {
    std::error_code ec;
    const fs::path payload = data_dir / cart.payload_filename;
    if (!fs::is_regular_file(payload, ec) || fs::file_size(payload, ec) != cart.payload_size)
        return false;
    const fs::path cart_dir = data_dir / "cart";
    for (const auto& chip : cart.chips) {
        const fs::path p = cart_dir / chip.filename;
        if (!fs::is_regular_file(p, ec))
            return false;
        if (fs::file_size(p, ec) != chip.size)
            return false;
    }
    return true;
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

bool decrypt_payload_from_epr(const fs::path& epr_path, const fs::path& payload_path,
                              const Cartridge& cart, std::string& error) {
    std::ifstream in(epr_path, std::ios::binary);
    if (!in) {
        error = i18n::format("rom.err_read_epr", {cart.chips.front().filename});
        return false;
    }
    // The caller validated this interval against the chip size. Round up to whole words.
    const auto end = cart.payload_offset + cart.payload_size;
    std::vector<std::uint8_t> dec(end + end % 2);
    in.read(reinterpret_cast<char*>(dec.data()), static_cast<std::streamsize>(dec.size()));
    if (in.gcount() != static_cast<std::streamsize>(dec.size())) {
        error = i18n::format("rom.err_short_epr", {cart.chips.front().filename});
        return false;
    }

    // Only the boot header and translated program need to be available at startup.
    for (std::uint32_t byte_off = 0; byte_off < end; byte_off += 2) {
        const std::uint16_t cipher = static_cast<std::uint16_t>(
            dec[byte_off] | (static_cast<std::uint16_t>(dec[byte_off + 1]) << 8));
        const std::uint16_t plain =
            dream::aw::BoardCipher::decrypt(cipher, byte_off >> 1, cart.key);
        dec[byte_off] = static_cast<std::uint8_t>(plain & 0xFFu);
        dec[byte_off + 1] = static_cast<std::uint8_t>((plain >> 8) & 0xFFu);
    }

    if (std::memcmp(dec.data(), "SYSTEM_X_APP", 12) != 0) {
        error = i18n::tr("rom.err_bad_header");
        return false;
    }
    auto u32 = [&](std::size_t off) -> std::uint32_t {
        return static_cast<std::uint32_t>(dec[off]) |
               (static_cast<std::uint32_t>(dec[off + 1]) << 8) |
               (static_cast<std::uint32_t>(dec[off + 2]) << 16) |
               (static_cast<std::uint32_t>(dec[off + 3]) << 24);
    };
    const std::uint32_t load_offset = u32(0x60);
    const std::uint32_t program_size = u32(0x68);
    if (load_offset != cart.payload_offset || program_size != cart.payload_size) {
        error = i18n::tr("rom.err_bad_prog_size");
        return false;
    }

    std::ofstream out(payload_path, std::ios::binary | std::ios::trunc);
    if (!out) {
        error = i18n::format("rom.err_open_payload", {cart.payload_filename});
        return false;
    }
    out.write(reinterpret_cast<const char*>(dec.data() + load_offset),
              static_cast<std::streamsize>(program_size));
    out.close();
    if (!out) {
        error = i18n::format("rom.err_write_payload", {cart.payload_filename});
        return false;
    }
    return true;
}

// Validate the complete candidate in a directory we own. In particular a bad archive
// never overwrites a usable chip or a previously extracted program.
struct Staging {
    const Cartridge& cart;
    fs::path dir;

    ~Staging() {
        if (dir.empty())
            return;
        std::error_code ec;
        for (const auto& chip : cart.chips) fs::remove(dir / chip.filename, ec);
        fs::remove(dir / cart.payload_filename, ec);
        fs::remove(dir, ec);
    }

    bool create(const fs::path& data_dir) {
        std::error_code ec;
        for (unsigned i = 0; i < 64; ++i) {
            const auto candidate = data_dir / (".prepare-" + std::to_string(i));
            if (fs::create_directory(candidate, ec)) {
                dir = candidate;
                return true;
            }
            if (ec)
                break;
        }
        return false;
    }
};

bool prepare_chips(const fs::path& source, const fs::path& data_dir, const Staging& staging,
                   std::string& error) {
    const auto& cart = staging.cart;
    const auto cart_dir = data_dir / "cart";
    const auto payload = staging.dir / cart.payload_filename;
    if (!verify_cart_chips(source, cart, error) ||
        !decrypt_payload_from_epr(source / cart.chips.front().filename, payload, cart, error))
        return false;

    std::error_code ec;
    if (source != cart_dir) {
        fs::create_directories(cart_dir, ec);
        if (ec) {
            error = i18n::format("rom.err_create_out", {"cart"});
            return false;
        }
        for (const auto& chip : cart.chips) {
            const auto dst = cart_dir / chip.filename;
            const auto staged = staging.dir / chip.filename;
            // Keep the original loose dump available until the entire preparation succeeds.
            if (source != staging.dir)
                fs::copy_file(source / chip.filename, staged, fs::copy_options::overwrite_existing,
                              ec);
            if (!ec)
                fs::rename(staged, dst, ec);
            if (ec) {
                error = i18n::format("rom.err_create_out", {chip.filename});
                return false;
            }
        }
    }
    fs::rename(payload, data_dir / cart.payload_filename, ec);
    if (ec) {
        error = i18n::format("rom.err_write_payload", {cart.payload_filename});
        return false;
    }
    if (source == data_dir)
        for (const auto& chip : cart.chips) fs::remove(source / chip.filename, ec);
    return true;
}

bool extract_zip_chips(const fs::path& zip_path, const Staging& staging, std::string& error) {
#ifdef _WIN32
    FILE* fp = _wfopen(zip_path.c_str(), L"rb");
#else
    FILE* fp = std::fopen(zip_path.c_str(), "rb");
#endif
    const auto& cart = staging.cart;
    const auto name = zip_path.filename().u8string();
    const std::string fname(reinterpret_cast<const char*>(name.data()), name.size());
    if (!fp) {
        error = i18n::format("rom.err_open_zip", {fname});
        return false;
    }
    std::error_code ec;
    const std::uint64_t fsize = fs::file_size(zip_path, ec);

    mz_zip_archive zip{};
    if (ec || !mz_zip_reader_init_cfile(&zip, fp, static_cast<mz_uint64>(fsize), 0)) {
        std::fclose(fp);
        error = i18n::format("rom.err_bad_zip", {fname});
        return false;
    }

    const mz_uint num_files = mz_zip_reader_get_num_files(&zip);
    std::vector<mz_uint> indices(cart.chips.size(), num_files);
    for (mz_uint i = 0; i < num_files; ++i) {
        mz_zip_archive_file_stat st{};
        if (!mz_zip_reader_file_stat(&zip, i, &st) || st.m_is_directory)
            continue;
        const std::string base = basename_lower(st.m_filename);
        for (std::size_t c = 0; c < cart.chips.size(); ++c) {
            const auto& chip = cart.chips[c];
            if (base == to_lower_ascii(chip.filename) && st.m_uncomp_size == chip.size &&
                st.m_crc32 == chip.expected_crc)
                indices[c] = i;
        }
    }

    for (std::size_t c = 0; c < cart.chips.size(); ++c) {
        if (indices[c] == num_files) {
            mz_zip_reader_end(&zip);
            std::fclose(fp);
            error = i18n::format("rom.err_zip_missing", {cart.chips[c].filename});
            return false;
        }
    }

    for (std::size_t c = 0; c < cart.chips.size(); ++c) {
        const fs::path dst = staging.dir / cart.chips[c].filename;
        std::ofstream out(dst, std::ios::binary | std::ios::trunc);
        if (!out) {
            mz_zip_reader_end(&zip);
            std::fclose(fp);
            error = i18n::format("rom.err_create_out", {cart.chips[c].filename});
            return false;
        }
        auto write_cb = [](void* opaque, mz_uint64 /*file_ofs*/, const void* pBuf,
                           std::size_t n) -> std::size_t {
            auto* os = static_cast<std::ofstream*>(opaque);
            os->write(static_cast<const char*>(pBuf), static_cast<std::streamsize>(n));
            return (*os) ? n : 0;
        };
        const bool ok = mz_zip_reader_extract_to_callback(&zip, indices[c], write_cb, &out, 0) != 0;
        out.close();
        if (!ok || !out) {
            mz_zip_reader_end(&zip);
            std::fclose(fp);
            error = i18n::format("rom.err_extract_fail", {cart.chips[c].filename});
            return false;
        }
    }

    mz_zip_reader_end(&zip);
    std::fclose(fp);
    return true;
}

bool prepare_data(const fs::path& data_dir, const Cartridge& cart, std::string& error) {
    if (is_already_prepared(data_dir, cart))
        return true;
    Staging staging{cart, {}};
    if (!staging.create(data_dir)) {
        error = i18n::format("rom.err_create_out", {"data"});
        return false;
    }

    std::error_code ec;
    const auto cart_dir = data_dir / "cart";
    for (const auto& source : {cart_dir, data_dir}) {
        const bool complete = std::ranges::all_of(cart.chips, [&](const ChipSpec& chip) {
            return fs::is_regular_file(source / chip.filename, ec);
        });
        if (complete && prepare_chips(source, data_dir, staging, error))
            return true;
    }

    std::vector<fs::path> candidates;
    for (fs::directory_iterator it(data_dir, ec), end; !ec && it != end; it.increment(ec)) {
        const auto& path = it->path();
        if (it->is_regular_file(ec) && to_lower_ascii(path.extension().string()) == ".zip")
            candidates.push_back(path);
    }
    std::sort(candidates.begin(), candidates.end());
    for (const auto& zip_path : candidates) {
        if (extract_zip_chips(zip_path, staging, error) &&
            prepare_chips(staging.dir, data_dir, staging, error)) {
            fs::remove(zip_path, ec);
            return true;
        }
    }
    return false;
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

bool valid_cartridge(const Cartridge& cart) {
    auto basename = [](std::string_view name) {
        return !name.empty() && name != "." && name != ".." &&
               name.find_first_of("/\\:") == std::string_view::npos;
    };
    if (cart.chips.empty() || cart.chips.front().offset != 0 || cart.chips.front().size % 2 != 0 ||
        cart.payload_offset < 0x6C || !cart.payload_size ||
        static_cast<std::uint64_t>(cart.payload_offset) + cart.payload_size >
            cart.chips.front().size ||
        !basename(cart.payload_filename))
        return false;
    return std::ranges::all_of(cart.chips, [&](const ChipSpec& chip) {
        return chip.size && chip.filename && basename(chip.filename) &&
               to_lower_ascii(chip.filename) != to_lower_ascii(cart.payload_filename);
    });
}

}  // namespace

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

bool prepare(const char* argv0, const Cartridge& cart, std::filesystem::path& data_dir) {
    if (!valid_cartridge(cart)) {
        std::fprintf(stderr, "invalid cartridge description\n");
        return false;
    }
    const auto exe_dir = executable_dir(argv0);
    data_dir = exe_dir / "data";
    std::error_code ec;
    fs::create_directories(data_dir, ec);
    load_saved_language(exe_dir, data_dir);
    for (;;) {
        std::string error;
        if (prepare_data(data_dir, cart, error))
            return true;
        if (!prompt_user_for_rom(data_dir, error))
            return false;
    }
}

}  // namespace dream::rom
