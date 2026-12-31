#include "netplay/fingerprint.h"

#include <array>
#include <bit>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <new>
#include <system_error>
#include <thread>

#if (defined(__i386__) && defined(__SSE2__)) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#include <emmintrin.h>
#define DREAM_CHECK_SSE2
#endif

#include "netplay/history.h"

namespace dream::netplay {
namespace {
using Bytes = std::span<const std::uint8_t>;
using Words = std::array<std::uint64_t, 4>;
constexpr std::uint64_t prime = 1099511628211ull;
constexpr std::uint64_t seed = 14695981039346656037ull;

// Every bank and every device page starts four independent chains at zero.
// Only the final fold depends on the preceding bank or page.
Words scalar(Bytes bytes) noexcept {
    Words lanes{};
    while (bytes.size() >= sizeof(Words)) {
        Words block;
        std::memcpy(block.data(), bytes.data(), sizeof(block));
        for (unsigned i = 0; i < lanes.size(); ++i)
            lanes[i] = std::rotl((lanes[i] ^ block[i]) * prime, 27);
        bytes = bytes.subspan(sizeof(Words));
    }
    return lanes;
}

#ifdef DREAM_CHECK_SSE2
// 32-bit x86 otherwise splits every 64-bit multiply and rotate. PMULUDQ
// multiplies the low halves of two lanes. Only the low 32 bits of the high
// product survive the shift, which gives the same product modulo 2^64.
__m128i mix(__m128i x) noexcept {
    static_assert(prime == (1ull << 40) + 435);
    const auto factor = _mm_set1_epi32(435);
    const auto lo = _mm_mul_epu32(x, factor);
    const auto hi = _mm_mul_epu32(_mm_srli_epi64(x, 32), factor);
    const auto product =
        _mm_add_epi64(lo, _mm_add_epi64(_mm_slli_epi64(hi, 32), _mm_slli_epi64(x, 40)));
    return _mm_or_si128(_mm_slli_epi64(product, 27), _mm_srli_epi64(product, 37));
}

Words scan(Bytes bytes) noexcept {
    auto a = _mm_setzero_si128();
    auto b = _mm_setzero_si128();
    while (bytes.size() >= sizeof(Words)) {
        a = mix(_mm_xor_si128(a, _mm_loadu_si128(reinterpret_cast<const __m128i*>(bytes.data()))));
        b = mix(
            _mm_xor_si128(b, _mm_loadu_si128(reinterpret_cast<const __m128i*>(bytes.data() + 16))));
        bytes = bytes.subspan(sizeof(Words));
    }
    Words lanes;
    _mm_storeu_si128(reinterpret_cast<__m128i*>(lanes.data()), a);
    _mm_storeu_si128(reinterpret_cast<__m128i*>(lanes.data() + 2), b);
    return lanes;
}
#else
Words scan(Bytes bytes) noexcept {
    return scalar(bytes);
}
#endif

void fold(std::uint64_t& hash, Bytes bytes, const Words& lanes) noexcept {
    hash = (hash ^ bytes.size()) * prime;
    for (auto lane : lanes) hash = std::rotl((hash ^ lane) * prime, 27);
    for (auto byte : bytes.last(bytes.size() % sizeof(Words))) hash = (hash ^ byte) * prime;
}
}  // namespace

// One synchronous request at a time. No queued work can outlive its
// checkpoint, including when a correction replaces a predicted check.
struct StateFingerprint::Worker {
    std::mutex mutex;
    std::condition_variable changed;
    Bytes ram;
    Words result{};
    bool stopping = false;
    std::thread thread{&Worker::run, this};

    ~Worker() {
        {
            std::lock_guard lock(mutex);
            stopping = true;
        }
        changed.notify_one();
        thread.join();
    }

    void run() {
        std::unique_lock lock(mutex);
        for (;;) {
            changed.wait(lock, [&] { return stopping || !ram.empty(); });
            if (stopping)
                return;
            const auto input = ram;
            lock.unlock();
            const auto lanes = scan(input);
            lock.lock();
            result = lanes;
            ram = {};
            changed.notify_one();
        }
    }

    void start(Bytes bytes) {
        {
            std::lock_guard lock(mutex);
            ram = bytes;
        }
        changed.notify_one();
    }

    Words finish() {
        std::unique_lock lock(mutex);
        changed.wait(lock, [&] { return ram.empty(); });
        return result;
    }
};

StateFingerprint::StateFingerprint(FingerprintMode mode) {
    const auto* serial = std::getenv("DREAM_NETPLAY_SERIAL_CHECK");
    if (mode == FingerprintMode::Serial || (serial && *serial == '1') ||
        std::thread::hardware_concurrency() < 2)
        return;
    // Thread and synchronization resources are optional. Never skip a check
    // or retry allocation at every check on a constrained host.
    try {
        worker_ = std::make_unique<Worker>();
    } catch (const std::system_error&) {
    } catch (const std::bad_alloc&) {
    }
}

StateFingerprint::~StateFingerprint() = default;

std::uint64_t StateFingerprint::compute(std::span<const mem::WriteWatch::Range, 3> banks,
                                        std::span<const Checkpoint::Image> pages) const {
    std::uint64_t hash = seed;
    if (worker_ && banks.front().size != 0) {
        const Bytes ram{banks[0].base, banks[0].size};
        const Bytes vram{banks[1].base, banks[1].size};
        const Bytes aram{banks[2].base, banks[2].size};
        worker_->start(ram);
        const auto video = scan(vram);
        const auto audio = scan(aram);
        fold(hash, ram, worker_->finish());
        fold(hash, vram, video);
        fold(hash, aram, audio);
    } else {
        for (const auto& bank : banks) {
            const Bytes bytes{bank.base, bank.size};
            fold(hash, bytes, scalar(bytes));
        }
    }
    for (const auto& page : pages) fold(hash, *page, worker_ ? scan(*page) : scalar(*page));
    return hash;
}

}  // namespace dream::netplay
