#include "rom/seven_zip.h"

#include <algorithm>
#include <cstdlib>
#include <map>
#include <memory>
#include <string_view>
#include <utility>

#include "rom/rom_setup.h"
#include <7z.h>
#include <7zCrc.h>
#include <7zFile.h>

namespace dream::rom {
namespace {

// All 64-bit lengths are validated before narrowing. Bound the whole decoded
// solid folder, including any unused members, rather than just selected files.
constexpr UInt64 max_output = 256u << 20;
constexpr UInt32 max_entries = 4096;

// A cumulative budget also bounds the parser before it reveals the file count.
// Decoding a folder gets its own bounded scratch pool, separate from the ROM.
struct Budget : ISzAlloc {
    mutable std::size_t left = 16u << 20;

    Budget() : ISzAlloc{allocate, release} {}
    static void* allocate(ISzAllocPtr self, std::size_t n) {
        auto& remaining = static_cast<const Budget*>(self)->left;
        if (!n || n > remaining)
            return nullptr;
        remaining -= n;
        return std::malloc(n);
    }
    static void release(ISzAllocPtr, void* p) { std::free(p); }
};

struct Archive {
    CFileInStream file{};
    CLookToRead2 stream{};
    CSzArEx db{};
    Budget metadata;
    std::vector<Byte> buf = std::vector<Byte>(1u << 18);

    Archive() {
        File_Construct(&file.file);
        SzArEx_Init(&db);
    }
    ~Archive() {
        SzArEx_Free(&db, &metadata);
        File_Close(&file.file);
    }
    Archive(const Archive&) = delete;
    Archive& operator=(const Archive&) = delete;

    SRes open(const std::filesystem::path& path) {
#ifdef _WIN32
        if (InFile_OpenW(&file.file, path.c_str()))
#else
        if (InFile_Open(&file.file, path.c_str()))
#endif
            return SZ_ERROR_READ;
        FileInStream_CreateVTable(&file);
        LookToRead2_CreateVTable(&stream, False);
        stream.bufSize = buf.size();
        stream.buf = buf.data();
        stream.realStream = &file.vt;
        static const bool initialized = (CrcGenerateTable(), true);
        (void)initialized;
        return SzArEx_Open(&db, &stream.vt, &metadata, &metadata);
    }
};

// The manifest permits ASCII basenames only. Ignore arbitrary UTF-16 folders
// without translating them to host paths or using the current locale.
std::string basename(const CSzArEx& db, UInt32 i) {
    const auto len = SzArEx_GetFileNameUtf16(&db, i, nullptr);
    if (!len || len > 32768)
        return {};
    std::vector<UInt16> name(len);
    SzArEx_GetFileNameUtf16(&db, i, name.data());
    std::string result;
    for (std::size_t j = len - 1; j > 0; --j) {
        auto ch = name[j - 1];
        if (ch == '/' || ch == '\\')
            break;
        if (ch > 127 || !ch)
            return {};
        result.push_back(static_cast<char>(ch));
    }
    std::reverse(result.begin(), result.end());
    return result;
}

std::string lower(std::string name) {
    for (auto& ch : name)
        if (ch >= 'A' && ch <= 'Z')
            ch = static_cast<char>(ch + ('a' - 'A'));
    return name;
}

bool failure(std::string& error, SRes code) {
    switch (code) {
        case SZ_ERROR_MEM:
            error = "7z archive exceeds the memory limit";
            break;
        case SZ_ERROR_UNSUPPORTED:
            error = "Unsupported 7z compression or encryption";
            break;
        default:
            error = "Cannot read or verify 7z archive";
            break;
    }
    return false;
}
}  // namespace

bool read_seven_zip(const std::filesystem::path& path, const Cartridge& cart,
                    std::vector<ChipData>& out, std::string& error) try {
    Archive archive;
    if (auto rc = archive.open(path); rc != SZ_OK)
        return failure(error, rc);
    const auto& db = archive.db;
    if (db.NumFiles > max_entries || db.db.NumFolders > max_entries || cart.chips.empty() ||
        cart.chips.size() > db.NumFiles)
        return failure(error, SZ_ERROR_ARCHIVE);

    std::map<std::string, std::size_t> wanted;
    for (std::size_t c = 0; c < cart.chips.size(); ++c) {
        const auto& chip = cart.chips[c];
        if (!chip.filename || !chip.size || !wanted.emplace(lower(chip.filename), c).second)
            return failure(error, SZ_ERROR_ARCHIVE);
    }
    std::vector<UInt32> files(cart.chips.size(), db.NumFiles);
    std::map<UInt32, std::vector<std::size_t>> folders;
    for (UInt32 i = 0; i < db.NumFiles; ++i) {
        if (SzArEx_IsDir(&db, i))
            continue;
        auto it = wanted.find(lower(basename(db, i)));
        if (it == wanted.end())
            continue;
        const auto c = it->second;
        const auto& chip = cart.chips[c];
        if (files[c] != db.NumFiles || SzArEx_GetFileSize(&db, i) != chip.size ||
            (SzBitWithVals_Check(&db.CRCs, i) && db.CRCs.Vals[i] != chip.expected_crc) ||
            db.FileToFolder[i] >= db.db.NumFolders) {
            error = std::string("Duplicate or mismatched 7z chip: ") + chip.filename;
            return false;
        }
        files[c] = i;
        folders[db.FileToFolder[i]].push_back(c);
    }
    for (std::size_t c = 0; c < files.size(); ++c) {
        if (files[c] == db.NumFiles) {
            error = std::string("Missing 7z chip: ") + cart.chips[c].filename;
            return false;
        }
    }

    UInt64 remaining = max_output;
    for (const auto& group : folders) {
        const auto size = SzAr_GetFolderUnpackSize(&db.db, group.first);
        if (!size || size > remaining)
            return failure(error, SZ_ERROR_MEM);
        remaining -= size;
    }
    std::vector<ChipData> chips(files.size());
    for (const auto& [folder, members] : folders) {
        const auto size = static_cast<std::size_t>(SzAr_GetFolderUnpackSize(&db.db, folder));
        const auto first = db.FolderToFile[folder];
        if (first >= db.NumFiles)
            return failure(error, SZ_ERROR_ARCHIVE);
        std::shared_ptr<Byte[]> block(new Byte[size]);
        Budget scratch;
        const auto rc = SzAr_DecodeFolder(&db.db, folder, &archive.stream.vt, db.dataPos,
                                          block.get(), size, &scratch);
        if (rc != SZ_OK)
            return failure(error, rc);
        for (auto c : members) {
            const auto& chip = cart.chips[c];
            const auto offset = db.UnpackPositions[files[c]] - db.UnpackPositions[first];
            if (chip.size > size || offset > size - chip.size)
                return failure(error, SZ_ERROR_ARCHIVE);
            chips[c] = {block, static_cast<std::size_t>(offset)};
            if (CrcCalc(chips[c].data(), chip.size) != chip.expected_crc)
                return failure(error, SZ_ERROR_CRC);
        }
    }
    out = std::move(chips);
    error.clear();
    return true;
} catch (const std::bad_alloc&) {
    return failure(error, SZ_ERROR_MEM);
}
}  // namespace dream::rom
