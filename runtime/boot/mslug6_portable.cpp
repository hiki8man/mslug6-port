#include "runtime/boot/mslug6_portable.h"

#include <algorithm>
#include <array>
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

#include "aw/aw_rom_board.h"
#include <miniz.h>

namespace dream::boot {
namespace {

namespace fs = std::filesystem;

struct ChipSpec {
    const char* name;
    std::uint32_t expected_crc;
    std::uint32_t expected_size;  // 0 = check non-empty only
};

constexpr std::array<ChipSpec, 5> kChips = {{
    {"ax3001p01.fmem1", 0xAF67DBCEu, 0x800000u},
    {"ax3001m01.mrom1", 0xE56417EEu, 0x2000000u},
    {"ax3002m01.mrom2", 0x1BE3BBC1u, 0x2000000u},
    {"ax3003m01.mrom3", 0x4FE37370u, 0x2000000u},
    {"ax3004m01.mrom4", 0x2F4C4C6Fu, 0x2000000u},
}};

constexpr std::uint8_t kBoardKey = 0x82u;
constexpr std::uint32_t kPayloadOffset = 0x100u;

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

std::string basename_lower(std::string_view entry_name) {
    const auto slash = entry_name.find_last_of("/\\");
    const std::string_view base =
        (slash == std::string_view::npos) ? entry_name : entry_name.substr(slash + 1);
    return to_lower_ascii(base);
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
    return true;
}

bool is_already_prepared(const fs::path& data_dir) {
    std::error_code ec;
    const fs::path payload = data_dir / "mslug6_payload.bin";
    if (!fs::is_regular_file(payload, ec) || fs::file_size(payload, ec) < 0x10000u)
        return false;
    const fs::path cart_dir = data_dir / "cart";
    for (const auto& chip : kChips) {
        const fs::path p = cart_dir / chip.name;
        if (!fs::is_regular_file(p, ec))
            return false;
        if (chip.expected_size != 0 && fs::file_size(p, ec) != chip.expected_size)
            return false;
    }
    return true;
}

bool verify_cart_chips(const fs::path& cart_dir, std::string& error) {
    for (const auto& chip : kChips) {
        const fs::path p = cart_dir / chip.name;
        std::uint32_t crc = 0;
        std::uint64_t sz = 0;
        if (!compute_file_crc32(p, crc, sz)) {
            error = std::string("缺少文件：") + chip.name;
            return false;
        }
        if (chip.expected_size != 0 && sz != chip.expected_size) {
            char msg[160];
            std::snprintf(msg, sizeof msg, "%s 文件大小异常（%llu 字节）", chip.name,
                          static_cast<unsigned long long>(sz));
            error = msg;
            return false;
        }
        if (crc != chip.expected_crc) {
            char msg[160];
            std::snprintf(msg, sizeof msg, "%s CRC32 不匹配（实测 %08X，期望 %08X）", chip.name,
                          crc, chip.expected_crc);
            error = msg;
            return false;
        }
    }
    return true;
}

bool decrypt_payload_from_epr(const fs::path& epr_path, const fs::path& payload_path,
                              std::string& error) {
    std::ifstream in(epr_path, std::ios::binary);
    if (!in) {
        error = "无法读取 ax3001p01.fmem1";
        return false;
    }
    std::vector<std::uint8_t> raw(0x800000u);
    in.read(reinterpret_cast<char*>(raw.data()), static_cast<std::streamsize>(raw.size()));
    if (in.gcount() != static_cast<std::streamsize>(raw.size())) {
        error = "ax3001p01.fmem1 长度不完整";
        return false;
    }

    // Decrypt the 8 MiB EPR flash using the Atomiswave ROM board cipher (key 0x82).
    std::vector<std::uint8_t> dec(raw.size());
    for (std::uint32_t byte_off = 0; byte_off < raw.size(); byte_off += 2) {
        const std::uint16_t cipher = static_cast<std::uint16_t>(
            raw[byte_off] | (static_cast<std::uint16_t>(raw[byte_off + 1]) << 8));
        const std::uint16_t plain =
            dream::aw::BoardCipher::decrypt(cipher, byte_off >> 1, kBoardKey);
        dec[byte_off] = static_cast<std::uint8_t>(plain & 0xFFu);
        dec[byte_off + 1] = static_cast<std::uint8_t>((plain >> 8) & 0xFFu);
    }

    if (std::memcmp(dec.data(), "SYSTEM_X_APP", 12) != 0) {
        error = "解密后的引导头校验失败（非 Metal Slug 6 ROM）";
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
    if (load_offset != kPayloadOffset ||
        static_cast<std::uint64_t>(load_offset) + program_size > dec.size()) {
        error = "ROM 引导头程序尺寸异常";
        return false;
    }

    std::ofstream out(payload_path, std::ios::binary | std::ios::trunc);
    if (!out) {
        error = "无法写入 mslug6_payload.bin（请检查目录写权限）";
        return false;
    }
    out.write(reinterpret_cast<const char*>(dec.data() + load_offset),
              static_cast<std::streamsize>(program_size));
    if (!out) {
        error = "写入 mslug6_payload.bin 失败";
        return false;
    }
    return true;
}

bool try_prepare_from_loose_chips(const fs::path& data_dir, std::string& error) {
    const fs::path cart_dir = data_dir / "cart";
    std::error_code ec;

    bool all_in_cart = true;
    bool all_in_root = true;
    for (const auto& chip : kChips) {
        if (!fs::is_regular_file(cart_dir / chip.name, ec))
            all_in_cart = false;
        if (!fs::is_regular_file(data_dir / chip.name, ec))
            all_in_root = false;
    }
    if (!all_in_cart && !all_in_root)
        return false;

    if (!all_in_cart && all_in_root) {
        fs::create_directories(cart_dir, ec);
        for (const auto& chip : kChips) {
            const fs::path src = data_dir / chip.name;
            const fs::path dst = cart_dir / chip.name;
            fs::rename(src, dst, ec);
            if (ec) {
                ec.clear();
                fs::copy_file(src, dst, fs::copy_options::overwrite_existing, ec);
                if (!ec)
                    fs::remove(src, ec);
            }
        }
    }

    if (!verify_cart_chips(cart_dir, error))
        return false;
    return decrypt_payload_from_epr(cart_dir / kChips[0].name, data_dir / "mslug6_payload.bin",
                                    error);
}

bool extract_zip_chips(const fs::path& zip_path, const fs::path& cart_dir, std::string& error) {
#ifdef _WIN32
    FILE* fp = _wfopen(zip_path.c_str(), L"rb");
#else
    FILE* fp = std::fopen(zip_path.c_str(), "rb");
#endif
    if (!fp) {
        error = "无法打开压缩包：" + zip_path.filename().string();
        return false;
    }
    std::error_code ec;
    const std::uint64_t fsize = fs::file_size(zip_path, ec);

    mz_zip_archive zip{};
    if (!mz_zip_reader_init_cfile(&zip, fp, static_cast<mz_uint64>(fsize), 0)) {
        std::fclose(fp);
        error = "压缩包损坏或格式不支持：" + zip_path.filename().string();
        return false;
    }

    std::array<int, 5> indices = {-1, -1, -1, -1, -1};
    const mz_uint num_files = mz_zip_reader_get_num_files(&zip);
    for (mz_uint i = 0; i < num_files; ++i) {
        mz_zip_archive_file_stat st{};
        if (!mz_zip_reader_file_stat(&zip, i, &st) || st.m_is_directory)
            continue;
        const std::string base = basename_lower(st.m_filename);
        for (std::size_t c = 0; c < kChips.size(); ++c) {
            if (base == kChips[c].name)
                indices[c] = static_cast<int>(i);
        }
    }

    for (std::size_t c = 0; c < kChips.size(); ++c) {
        if (indices[c] < 0) {
            mz_zip_reader_end(&zip);
            std::fclose(fp);
            error = std::string("压缩包中缺少 ") + kChips[c].name;
            return false;
        }
    }

    fs::create_directories(cart_dir, ec);
    for (std::size_t c = 0; c < kChips.size(); ++c) {
        const fs::path dst = cart_dir / kChips[c].name;
        std::ofstream out(dst, std::ios::binary | std::ios::trunc);
        if (!out) {
            mz_zip_reader_end(&zip);
            std::fclose(fp);
            error = std::string("无法创建输出文件：") + kChips[c].name;
            return false;
        }
        auto write_cb = [](void* opaque, mz_uint64 /*file_ofs*/, const void* pBuf,
                           std::size_t n) -> std::size_t {
            auto* os = static_cast<std::ofstream*>(opaque);
            os->write(static_cast<const char*>(pBuf), static_cast<std::streamsize>(n));
            return (*os) ? n : 0;
        };
        if (!mz_zip_reader_extract_to_callback(&zip, static_cast<mz_uint>(indices[c]), write_cb,
                                               &out, 0)) {
            mz_zip_reader_end(&zip);
            std::fclose(fp);
            error = std::string("解压失败：") + kChips[c].name;
            return false;
        }
    }

    mz_zip_reader_end(&zip);
    std::fclose(fp);
    return true;
}

bool try_prepare_from_zip(const fs::path& data_dir, std::string& error) {
    std::vector<fs::path> candidates;
    std::error_code ec;
    const fs::path preferred = data_dir / "mslug6.zip";
    if (fs::is_regular_file(preferred, ec))
        candidates.push_back(preferred);

    for (const auto& entry : fs::directory_iterator(data_dir, ec)) {
        if (!entry.is_regular_file(ec))
            continue;
        const fs::path p = entry.path();
        if (to_lower_ascii(p.extension().string()) == ".zip" && p != preferred)
            candidates.push_back(p);
    }

    const fs::path cart_dir = data_dir / "cart";
    for (const fs::path& zip_path : candidates) {
        std::string zip_err;
        if (!extract_zip_chips(zip_path, cart_dir, zip_err)) {
            error = zip_err;
            continue;
        }
        if (!verify_cart_chips(cart_dir, zip_err)) {
            error = zip_err;
            continue;
        }
        if (!decrypt_payload_from_epr(cart_dir / kChips[0].name, data_dir / "mslug6_payload.bin",
                                      zip_err)) {
            error = zip_err;
            continue;
        }
        // Conversion & verification succeeded: delete source ROM archive as requested.
        fs::remove(zip_path, ec);
        return true;
    }
    return false;
}

bool prompt_user_for_rom(const fs::path& data_dir, const std::string& detail) {
    std::string msg = "未在 data 文件夹中找到有效的 Metal Slug 6 (mslug6) ROM。\n\n";
    if (!detail.empty())
        msg += "原因：" + detail + "\n\n";
    msg += "请将 mslug6.zip（或 5 个 ROM 芯片文件）放入以下目录后点击“确认”：\n";
#ifdef _WIN32
    auto u8 = data_dir.u8string();
    msg.append(reinterpret_cast<const char*>(u8.data()), u8.size());
#else
    msg += data_dir.string();
#endif
    msg += "\n\n转换完成后将自动清理原压缩包并启动游戏。";

#ifdef DREAM_WITH_RENDERER
    const SDL_MessageBoxButtonData buttons[] = {
        {SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, "退出"},
        {SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 1, "确认"},
    };
    SDL_MessageBoxData data{};
    data.flags = SDL_MESSAGEBOX_INFORMATION;
    data.window = nullptr;
    data.title = "Metal Slug 6 - 需要放入 ROM";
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

void populate_embedded_mslug6_config(const fs::path& data_dir, dream::translator::GameConfig& cfg) {
    cfg = {};
    cfg.dir = data_dir;
    cfg.id = "mslug6";
    cfg.title = "Metal Slug 6";
    cfg.region = "JP";
    cfg.binary_path = data_dir / "mslug6_payload.bin";
    cfg.load_address = 0x8C010000u;
    cfg.link_address = 0x8C010000u;
    cfg.entry = 0x8C010000u;
    cfg.extra_functions = {0x8C11FA04u};

    using dream::translator::Relocation;
    cfg.relocations = {
        Relocation{0x8C0350DCu, 0x34u, 0x8C00F400u, {0x8C00F400u}, true, true},
        Relocation{0x8C035048u, 0x34u, 0x8C00F500u, {0x8C00F500u}, true, true},
        Relocation{0x8C035048u, 0x34u, 0x8C00F800u, {0x8C00F800u}, true, true},
        Relocation{0x8C035080u, 0x50u, 0x8C00FA00u, {0x8C00FA00u}, true, true},
        Relocation{0x8C267E6Cu, 0x4Cu, 0x8C00F080u, {0x8C00F080u}, false, false},
        Relocation{0x8C25C7CCu, 0x40Cu, 0x8C00FBF4u, {0x8C00FBF4u}, false, false},
    };

    dream::translator::AtomiswaveConfig aw;
    aw.cart_dir = data_dir / "cart";
    aw.flash_path = data_dir / "save" / "aw_flash.bin";
    aw.key = kBoardKey;
    cfg.atomiswave = std::move(aw);
}

}  // namespace

bool prepare_portable_mslug6(const char* argv0, dream::translator::GameConfig& cfg,
                             std::string& virtual_config_path) {
    const fs::path data_dir = executable_dir(argv0) / "data";
    std::error_code ec;
    fs::create_directories(data_dir, ec);

    for (;;) {
        if (is_already_prepared(data_dir))
            break;

        std::string err;
        if (try_prepare_from_loose_chips(data_dir, err))
            break;
        if (try_prepare_from_zip(data_dir, err))
            break;

        if (!prompt_user_for_rom(data_dir, err))
            return false;
    }

    populate_embedded_mslug6_config(data_dir, cfg);
    virtual_config_path = (data_dir / "mslug6.toml").string();
    return true;
}

}  // namespace dream::boot
