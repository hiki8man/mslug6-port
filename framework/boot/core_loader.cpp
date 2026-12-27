// Load the SH-4 partitions from the module that owns their linker tables.
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <limits>
#include <span>
#include <stdexcept>
#include <vector>

#include <windows.h>
// bcrypt.h requires the Win32 type declarations above.
#include <bcrypt.h>
#include <zstd.h>

#ifndef AW_CORE_ZSTD
#error "Compressed framework cores require the Zstd decoder"
#endif

namespace {
using Clock = std::chrono::steady_clock;
using Byte = unsigned char;
struct Unit {
    const std::uintptr_t* table;  // registrar, partition base, linker-resolved references
    std::size_t length, sites, refs, packed;
};
#include "aw_cache.inc"

void check(bool ok, const char* message) {
    if (!ok)
        throw std::runtime_error(message);
}

std::uint32_t word(const Byte* p) {
    std::uint32_t value;
    std::memcpy(&value, p, sizeof value);
    return value;
}

void verify(std::span<const Byte> bytes) {
    static_assert(sizeof expected == 32 && cache_size <= std::numeric_limits<ULONG>::max());
    struct Handles {
        BCRYPT_ALG_HANDLE alg{};
        BCRYPT_HASH_HANDLE hash{};
        ~Handles() {
            if (hash)
                BCryptDestroyHash(hash);
            if (alg)
                BCryptCloseAlgorithmProvider(alg, 0);
        }
    } h;
    Byte digest[32]{};
    check(BCryptOpenAlgorithmProvider(&h.alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) >= 0 &&
              BCryptCreateHash(h.alg, &h.hash, nullptr, 0, nullptr, 0, 0) >= 0 &&
              // BCryptHashData declares its read-only input as PUCHAR.
              BCryptHashData(h.hash, const_cast<Byte*>(bytes.data()),
                             static_cast<ULONG>(bytes.size()), 0) >= 0 &&
              BCryptFinishHash(h.hash, digest, sizeof digest, 0) >= 0,
          "SHA-256 unavailable");
    check(std::memcmp(digest, expected, sizeof digest) == 0, "wrong or damaged embedded core");
}

// Use a DLL address to find the module, regardless of the launcher or CWD.
// The read-only resource stays mapped for the lifetime of that module.
std::span<const Byte> embedded_core() {
    HMODULE module{};
    constexpr DWORD flags =
        GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT;
    check(GetModuleHandleExW(flags, reinterpret_cast<LPCWSTR>(expected), &module) != 0,
          "cannot locate framework module");
    const auto info = FindResourceW(module, MAKEINTRESOURCEW(AW_CORE_RESOURCE_ID),
                                    MAKEINTRESOURCEW(10));  // RT_RCDATA
    check(info && SizeofResource(module, info) == cache_size,
          "missing or damaged embedded core resource");
    const auto resource = LoadResource(module, info);
    check(resource != nullptr, "cannot load embedded core");
    const auto bytes = static_cast<const Byte*>(LockResource(resource));
    check(bytes != nullptr, "cannot map embedded core");
    return {bytes, cache_size};
}

// The host fixes the codec, every length and the SHA-256 digest. The encoder
// emits one independent frame per partition. Keep at most one raw frame.
void inflate_unit(const Unit& u, const Byte* member, std::vector<Byte>& scratch) {
    check(u.sites <= (std::numeric_limits<std::size_t>::max() - u.length) / 8,
          "invalid SH-4 partition size");
    const auto size = u.length + 8 * u.sites;
    // Require the content checksum bit. The normal decoder verifies the
    // checksum on the decompressed bytes before we install the partition.
    check(u.packed >= 9 && word(member) == 0xfd2fb528u && (member[4] & 4) &&
              ZSTD_getFrameContentSize(member, u.packed) == size,
          "invalid Zstd frame, size or checksum flag");
    scratch.resize(size);
    const auto n = ZSTD_decompress(scratch.data(), size, member, u.packed);
    check(!ZSTD_isError(n) && n == size, "SH-4 Zstd partition decompression failed");
}

void install(const Unit& u, const Byte* bytes) {
    const auto base = u.table[1];
    check(base && !(base & 4095) && u.table[0] >= base && u.table[0] - base < u.length,
          "invalid SH-4 linker layout");
    auto* code = reinterpret_cast<Byte*>(base);
    std::memcpy(code, bytes, u.length);
    std::uint32_t at = 0;
    for (std::size_t n = 0; n < u.sites; ++n) {
        const auto* site = bytes + u.length + 8 * n;
        const auto delta = word(site);
        check(delta <= u.length - 4 - at, "invalid SH-4 reference offset");
        at += delta;
        const auto key = word(site + 4);
        check(at <= u.length - 4 && (key >> 1) < u.refs && (!(key & 1) || sizeof(void*) == 4),
              "bad SH-4 reference");
        const auto target = u.table[2 + (key >> 1)];
        const auto distance = (key & 1) ? target : target - (base + at + 4);
        if constexpr (sizeof(void*) == 8)
            check(distance + 0x80000000ull <= 0xffffffffull, "reference outside host");
        const std::uint32_t value = word(code + at) + static_cast<std::uint32_t>(distance);
        std::memcpy(code + at, &value, sizeof value);
    }
    DWORD old{};
    check(VirtualProtect(code, u.length, PAGE_EXECUTE_READ, &old) &&
              FlushInstructionCache(GetCurrentProcess(), code, u.length),
          "cannot finalize SH-4 partition");
}

double elapsed(Clock::time_point from) {
    return std::chrono::duration<double, std::milli>(Clock::now() - from).count();
}

void prepare(bool report) {
    const auto start = Clock::now();
    const auto bytes = embedded_core();
    const auto read_ms = elapsed(start);
    verify(bytes);
    const auto verify_ms = elapsed(start) - read_ms;
    std::vector<Byte> scratch;
    std::size_t offset = 0;
    double decode = 0, bind = 0;
    for (const auto& u : units) {
        check(u.packed <= bytes.size() - offset && u.length >= 4, "bad SH-4 manifest");
        const auto t = Clock::now();
        inflate_unit(u, bytes.data() + offset, scratch);
        decode += elapsed(t);
        const auto t2 = Clock::now();
        install(u, scratch.data());
        bind += elapsed(t2);
        offset += u.packed;
    }
    check(offset == bytes.size(), "trailing SH-4 data");
    const auto reg = Clock::now();
    // MinGW .ctors run in reverse link order. No guest callback is visible
    // until all partitions are ready.
    for (auto it = std::rbegin(units); it != std::rend(units); ++it)
        reinterpret_cast<void (*)()>(it->table[0])();
    if (report)
        std::fprintf(stderr,
                     "AOT read=%.3f sha=%.3f inflate=%.3f bind=%.3f register=%.3f total=%.3f ms\n",
                     read_ms, verify_ms, decode, bind, elapsed(reg), elapsed(start));
}
}  // namespace

const unsigned char* aw_core_digest() noexcept {
    return expected;
}

void aw_prepare_core(bool report) {
    prepare(report);
}
