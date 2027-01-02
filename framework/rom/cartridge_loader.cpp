#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <memory>
#include <string>
#include <utility>

#include "dream/runtime/i18n.h"

#include "aw/chip_storage.h"
#include "host/paths.h"
#include "rom/chip_data.h"
#include "rom/rom_setup.h"
#include "rom/seven_zip.h"
#include <miniz.h>
#ifdef _WIN32
#include <windows.h>
#endif

namespace dream::rom {
namespace {
namespace fs = std::filesystem;
using Result = std::shared_ptr<const PreparedCartridge>;

bool plain_file(const fs::path& path) {
    std::error_code ec;
    return fs::is_regular_file(fs::symlink_status(path, ec));
}

std::string lower(std::string_view text) {
    std::string result(text);
    for (auto& ch : result)
        if (ch >= 'A' && ch <= 'Z')
            ch = static_cast<char>(ch + 'a' - 'A');
    return result;
}

std::uint32_t crc32_of(const std::uint8_t* bytes, std::size_t size) {
    return static_cast<std::uint32_t>(mz_crc32(MZ_CRC32_INIT, bytes, size));
}

Result assemble(const Cartridge& cart, const std::vector<ChipData>& chips, std::string& error) {
    if (chips.size() != cart.chips.size())
        return {};
    const auto* epr = chips.front().data();
    auto word = [&](std::uint32_t pos) {
        const auto cipher = static_cast<std::uint16_t>(epr[pos] | (epr[pos + 1] << 8));
        return aw::BoardCipher::decrypt(cipher, pos >> 1, cart.key);
    };
    auto dword = [&](std::uint32_t pos) {
        return word(pos) | (static_cast<std::uint32_t>(word(pos + 2)) << 16);
    };
    constexpr std::string_view magic = "SYSTEM_X_APP";
    for (std::uint32_t at = 0; at < magic.size(); at += 2) {
        if (word(at) != (magic[at] | magic[at + 1] << 8)) {
            error = i18n::tr("rom.err_bad_header");
            return {};
        }
    }
    if (dword(0x60) != cart.payload_offset || dword(0x68) != cart.payload_size) {
        error = i18n::tr("rom.err_bad_prog_size");
        return {};
    }

    auto ready = std::make_shared<PreparedCartridge>();
    ready->program.resize(cart.payload_size);
    auto* out = reinterpret_cast<std::uint8_t*>(ready->program.data());
    const auto end = cart.payload_offset + cart.payload_size;
    for (auto pos = cart.payload_offset & ~1u; pos < end; pos += 2) {
        const auto value = word(pos);
        if (pos >= cart.payload_offset)
            *out++ = static_cast<std::uint8_t>(value);
        if (pos + 1 < end)
            *out++ = static_cast<std::uint8_t>(value >> 8);
    }
    ready->program_crc = crc32_of(reinterpret_cast<const std::uint8_t*>(ready->program.data()),
                                  ready->program.size());

    std::vector<aw::CartChip> layout;
    std::vector<std::shared_ptr<const std::uint8_t[]>> buffers;
    for (std::size_t i = 0; i < chips.size(); ++i) {
        layout.push_back(cart.chips[i]);
        buffers.emplace_back(chips[i].storage, chips[i].data());
    }
    auto image = std::make_shared<aw::CartImage>();
    if (!image->bind(layout, buffers, cart.region(), error))
        return {};
    ready->image = std::move(image);
    return ready;
}

// Do not split a valid dump on a full or read-only volume. Reserve the
// entire destination set before removing originals. Never replace a path.
void organize(const fs::path& data, const std::vector<fs::path>& sources) noexcept {
    try {
        std::error_code ec;
        if (fs::is_symlink(data, ec))
            return;
        fs::create_directories(data, ec);
        if (ec)
            return;
        std::vector<fs::path> dest;
        for (const auto& source : sources) {
            dest.push_back(data / source.filename());
            if (fs::exists(dest.back(), ec) || ec)
                return;
        }
#ifdef _WIN32
        // Keep single archives atomic, including on exFAT and portable drives.
        if (sources.size() == 1) {
            MoveFileW(sources.front().c_str(), dest.front().c_str());
            return;
        }
#endif
        std::size_t installed = 0;
        for (; installed < sources.size(); ++installed) {
            const auto& src = sources[installed];
            const auto& dst = dest[installed];
            fs::create_hard_link(src, dst, ec);
            if (ec && !fs::copy_file(src, dst, fs::copy_options::none, ec))
                break;
        }
        const bool success = installed == sources.size();
        for (std::size_t i = 0; i < installed; ++i) {
            // Only remove our copy if the other end still exists.
            if (plain_file(sources[i]) && plain_file(dest[i]))
                fs::remove(success ? sources[i] : dest[i], ec);
        }
    } catch (...) {
        // Moving a dump is optional once the verified bytes are resident.
    }
}

Result loose(const fs::path& dir, const Cartridge& cart, std::string& error,
             const fs::path* move_to = nullptr) {
    std::vector<fs::path> files;
    for (const auto& spec : cart.chips) {
        auto path = dir / spec.filename;
        if (!plain_file(path))
            return {};
        files.push_back(std::move(path));
    }
    std::vector<ChipData> chips;
    for (std::size_t i = 0; i < files.size(); ++i) {
        const auto& spec = cart.chips[i];
        // Root imports must remain movable after the whole set passes validation.
        if (!move_to) {
            mz_ulong crc = MZ_CRC32_INIT;
            auto mapped = aw::detail::map_chip(files[i], spec, [&](auto bytes) {
                crc = mz_crc32(crc, bytes.data(), bytes.size());
            });
            if (mapped) {
                if (crc != spec.expected_crc) {
                    error = i18n::format("rom.err_extract_fail", {spec.filename});
                    return {};
                }
                chips.push_back({std::move(mapped), 0});
                continue;
            }
        }
        std::ifstream in(files[i], std::ios::binary | std::ios::ate);
        if (!in || in.tellg() != spec.size) {
            error = i18n::format(
                "rom.err_bad_size",
                {spec.filename, std::to_string(static_cast<std::streamoff>(in.tellg()))});
            return {};
        }
        auto memory = std::make_shared_for_overwrite<std::uint8_t[]>(spec.size);
        in.seekg(0);
        if (!in.read(reinterpret_cast<char*>(memory.get()), spec.size) ||
            in.peek() != std::char_traits<char>::eof() || in.bad() ||
            crc32_of(memory.get(), spec.size) != spec.expected_crc) {
            error = i18n::format("rom.err_extract_fail", {spec.filename});
            return {};
        }
        chips.push_back({std::move(memory), 0});
    }
    auto ready = assemble(cart, chips, error);
    if (ready && move_to)
        organize(*move_to, files);
    return ready;
}

struct ZipReader {
    mz_zip_archive zip{};
    ~ZipReader() { mz_zip_reader_end(&zip); }
};

bool read_zip(const fs::path& path, const Cartridge& cart, std::vector<ChipData>& out,
              std::string& error) {
    struct FileCloser {
        void operator()(FILE* handle) const noexcept { std::fclose(handle); }
    };
#ifdef _WIN32
    std::unique_ptr<FILE, FileCloser> file(_wfopen(path.c_str(), L"rb"));
#else
    std::unique_ptr<FILE, FileCloser> file(std::fopen(path.c_str(), "rb"));
#endif
    ZipReader archive;
    auto* zip = &archive.zip;
    std::error_code ec;
    const auto bytes = fs::file_size(path, ec);
    if (!file || ec || !mz_zip_reader_init_cfile(zip, file.get(), bytes, 0)) {
        error = i18n::format("rom.err_bad_zip", {"ZIP"});
        return false;
    }
    const auto count = mz_zip_reader_get_num_files(zip);
    if (count > 4096) {
        error = i18n::format("rom.err_bad_zip", {"ZIP"});
        return false;
    }
    std::vector<mz_uint> index(cart.chips.size(), count);
    for (mz_uint i = 0; i < count; ++i) {
        mz_zip_archive_file_stat st{};
        if (!mz_zip_reader_file_stat(zip, i, &st) || st.m_is_directory ||
            mz_zip_reader_get_filename(zip, i, nullptr, 0) > sizeof(st.m_filename))
            continue;
        std::string_view name(st.m_filename);
        name.remove_prefix(name.find_last_of("/\\") + 1);
        for (std::size_t j = 0; j < cart.chips.size(); ++j) {
            const auto& spec = cart.chips[j];
            if (lower(name) != lower(spec.filename))
                continue;
            if (index[j] != count || st.m_uncomp_size != spec.size ||
                st.m_crc32 != spec.expected_crc || st.m_is_encrypted) {
                error = i18n::format("rom.err_extract_fail", {spec.filename});
                return false;
            }
            index[j] = i;
        }
    }
    // Reject incomplete archives before allocating any chip buffers.
    for (std::size_t j = 0; j < index.size(); ++j) {
        if (index[j] == count) {
            error = i18n::format("rom.err_zip_missing", {cart.chips[j].filename});
            return false;
        }
    }
    for (std::size_t j = 0; j < index.size(); ++j) {
        const auto& spec = cart.chips[j];
        auto memory = std::make_shared_for_overwrite<std::uint8_t[]>(spec.size);
        // miniz validates the uncompressed CRC against the checked directory entry.
        if (!mz_zip_reader_extract_to_mem(zip, index[j], memory.get(), spec.size, 0)) {
            error = i18n::format("rom.err_extract_fail", {spec.filename});
            return false;
        }
        out.push_back({std::move(memory), 0});
    }
    return true;
}

Result archives(const fs::path& dir, const Cartridge& cart, std::string& error,
                const fs::path* move_to = nullptr) {
    std::array<std::vector<fs::path>, 2> candidates;
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        const auto& path = it->path();
        if (!plain_file(path))
            continue;
        std::ifstream file(path, std::ios::binary);
        char head[6];
        if (!file.read(head, sizeof head))
            continue;
        if (!std::memcmp(head, "PK\x03\x04", 4))
            candidates[0].push_back(path);
        else if (!std::memcmp(head, "7z\xbc\xaf\x27\x1c", 6))
            candidates[1].push_back(path);
    }
    for (unsigned kind = 0; kind < candidates.size(); ++kind) {
        auto& list = candidates[kind];
        std::sort(list.begin(), list.end());
        for (const auto& path : list) {
            std::vector<ChipData> chips;
            if (!(kind ? read_seven_zip(path, cart, chips, error)
                       : read_zip(path, cart, chips, error)))
                continue;
            if (auto ready = assemble(cart, chips, error)) {
                if (move_to)
                    organize(*move_to, {path});
                return ready;
            }
        }
    }
    return {};
}
}  // namespace

std::shared_ptr<const PreparedCartridge> load_cartridge(const fs::path& root, const Cartridge& cart,
                                                        std::string& error) {
    error.clear();
    if (!valid_cartridge(cart)) {
        error = "invalid cartridge profile";
        return {};
    }
    const auto data = host::data_dir(root);
    try {
        std::error_code ec;
        const auto before = fs::last_write_time(data, ec);
        Result result = loose(data, cart, error);
        if (!result)
            result = archives(data, cart, error);
        if (!result)
            result = loose(data / "cart", cart, error);
        if (!result)
            result = loose(root, cart, error, &data);
        if (!result)
            result = archives(root, cart, error, &data);
        // Another instance can finish moving a verified root set after our
        // first data/ scan but before we open the last source. Retry once.
        if (!result && before != fs::last_write_time(data, ec)) {
            result = loose(data, cart, error);
            if (!result)
                result = archives(data, cart, error);
        }
        if (result)
            error.clear();
        return result;
    } catch (const std::bad_alloc&) {
        error = "Insufficient memory for cartridge";
    } catch (const fs::filesystem_error&) {
        error = "Could not read cartridge files";
    }
    return {};
}

}  // namespace dream::rom
