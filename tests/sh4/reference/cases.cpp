// The portable reference and the live AW helpers receive identical input bits.
#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string_view>
#include <vector>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

#include "dream/runtime/fenv.h"
#include "dream/runtime/sh4/math/sqrt.h"
#include "dream/runtime/sh4/math/vector.h"

#include <sh4_fpu_approx.h>

namespace {
namespace fp = dream::sh4::fp;
using U = std::uint32_t;
using Words = std::vector<U>;
enum Op { Dot, Matrix, Angle, Root };
template <Op op>
constexpr int inputs = op == Dot      ? 8
                       : op == Matrix ? 20
                                      : 1;
template <Op op>
constexpr int outputs = op == Matrix  ? 4
                        : op == Angle ? 2
                                      : 1;

// One independent instruction per iteration. Neither generation nor validation is timed.
template <Op op, bool ref>
void batch(const U* src, U* dst, int n, int rz) {
    dream::sh4::Ctx c{};
    c.fpscr = dream::fenv::kFpscrDnBit | static_cast<U>(rz);
    for (int i = 0; i < n; ++i, src += inputs<op>, dst += outputs<op>) {
        if constexpr (op == Dot) {
            if constexpr (ref)
                *dst = sh4_fipr(src, src + 4, rz);
            else {
                std::memcpy(c.fr, src, 32);
                fp::fipr(c, 0, 4);
                *dst = std::bit_cast<U>(c.fr[7]);
            }
        } else if constexpr (op == Matrix) {
            if constexpr (ref) {
                std::memcpy(dst, src + 16, 16);
                sh4_ftrv(src, dst, rz);
            } else {
                std::memcpy(c.xf, src, 64);
                std::memcpy(c.fr, src + 16, 16);
                fp::ftrv(c, 0);
                std::memcpy(dst, c.fr, 16);
            }
        } else if constexpr (op == Angle) {
            if constexpr (ref)
                sh4_fsca(*src, rz, dst, dst + 1);
            else {
                c.fpul = *src;
                fp::fsca(c, 0);
                std::memcpy(dst, c.fr, 8);
            }
        } else {
            if constexpr (ref)
                *dst = sh4_fsrra(*src, rz);
            else
                *dst = std::bit_cast<U>(fp::rsqrt(std::bit_cast<float>(*src)));
        }
    }
}

static U next(U& seed) {
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return seed;
}

static U operand(U& seed) {
    const U x = next(seed);
    U mant = x & 0x7fffffu;
    if (!((x >> 29) & 3))
        mant &= 0x7ff000u;
    return (x & 0x80000000u) | ((112 + ((x >> 24) & 31)) << 23) | mant;
}

template <Op op>
void compare(const char* name, const Words& src, bool benchmark) {
    const int n = static_cast<int>(src.size()) / inputs<op>;
    Words result(n * outputs<op>);
    using Kernel = void (*)(const U*, U*, int, int);
    const Kernel kernels[] = {batch<op, false>, batch<op, true>};
    for (unsigned rz : {1u, 0u}) {
        const auto mode = dream::fenv::from_fpscr(dream::fenv::kFpscrDnBit | rz);
        dream::fenv::apply(mode);
        if (dream::fenv::current() != mode) {
            std::fprintf(stderr, "Cannot apply the requested rounding and denormal mode\n");
            std::exit(2);
        }
        for (const auto kernel : kernels) {
            kernel(src.data(), result.data(), n, static_cast<int>(rz));
            if (std::fwrite(result.data(), sizeof(U), result.size(), stdout) != result.size())
                std::exit(3);
        }
    }
    if (!benchmark)
        return;

    // RN only. Keep the same batch size for the shuffled FSCA angles as for the other inputs.
    constexpr int count = 4096;
    using Clock = std::chrono::steady_clock;
    double times[2][7]{};
    for (int i = 0; i < 7; ++i) {
        for (int order : {0, 1}) {
            const int k = order ^ (i & 1);
            const auto begin = Clock::now();
            int reps = 0;
            Clock::duration elapsed;
            do {
                kernels[k](src.data(), result.data(), count, 0);
                std::atomic_signal_fence(std::memory_order_seq_cst);
                ++reps;
                elapsed = Clock::now() - begin;
            } while (elapsed < std::chrono::milliseconds(4));
            times[k][i] = std::chrono::duration<double, std::nano>(elapsed).count() / count / reps;
        }
    }
    for (auto& row : times) std::sort(row, row + 7);
    std::fprintf(stderr, "%s RN median ns/op   AW %.3f   REF %.3f\n", name, times[0][3],
                 times[1][3]);
}
}  // namespace

int main(int argc, char** argv) {
    static_assert(std::endian::native == std::endian::little);
    const bool bench = argc == 3 && std::string_view(argv[2]) == "--bench";
    if ((argc != 2 && !bench) || std::string_view(argv[1]) != "--raw") {
        std::fprintf(stderr, "Run compare.py with the path to this executable.\n");
        return 1;
    }
#ifdef _WIN32
    if (_setmode(_fileno(stdout), _O_BINARY) == -1)
        return 3;
#endif
    std::putchar(static_cast<int>(sizeof(void*)));
    Words dot(4096 * 8), matrix(4096 * 20), angle(65536), root(4096);
    U seed = 0x1234abcd;
    for (auto& v : dot) v = operand(seed);
    seed = 0x5eed1234;
    for (auto& v : matrix) v = operand(seed);
    seed = 0x6fb0235a;
    for (U i = 0; i < angle.size(); ++i) angle[i] = i;
    for (int i = 65535; i > 0; --i) std::swap(angle[i], angle[next(seed) % (i + 1)]);
    seed = 0x4d39c1a3;
    for (auto& v : root) v = 0x3f800000u + (next(seed) & 0xffffffu);  // [1,4)
    root[0] = 0x3f800000;
    root[1] = 0x3fffffff;
    root[2] = 0x40000000;
    root[3] = 0x407fffff;

    compare<Dot>("FIPR", dot, bench);
    compare<Matrix>("FTRV", matrix, bench);
    for (int i = 0; i < 4096; ++i) {
        U* p = matrix.data() + i * 20;
        for (int j : {2, 3, 6, 7, 8, 9, 11, 14, 18}) p[j] = 0;
        for (int j : {10, 15, 19}) p[j] = 0x3f800000u;
    }
    compare<Matrix>("FTRV_2D", matrix, bench);
    compare<Angle>("FSCA", angle, bench);
    compare<Root>("FSRRA", root, bench);
    dream::fenv::reset_host();
    return std::fflush(stdout) == 0 ? 0 : 3;
}
