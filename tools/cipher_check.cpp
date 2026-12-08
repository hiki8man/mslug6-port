// Standalone check: decrypt the EPR header with the port's board cipher and print it, so it can be
// compared with tools/awdec.py (the reference that produced the working decrypted images).
#include <cstdio>
#include <cstdint>
#include <vector>
#include <fstream>
#include <iterator>

#include "aw/aw_rom_board.h"

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: cipher_check CART_DIR\n");
        return 2;
    }
    std::ifstream f(std::string(argv[1]) + "/ax3001p01.fmem1", std::ios::binary);
    std::vector<std::uint8_t> raw{std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
    if (raw.size() < 0x1000) {
        std::fprintf(stderr, "cannot read the EPR\n");
        return 2;
    }
    for (int i = 0; i < 16; ++i) {
        const std::uint16_t w = static_cast<std::uint16_t>(raw[2 * i] | (raw[2 * i + 1] << 8));
        std::printf("%04x", dream::aw::BoardCipher::decrypt(w, static_cast<std::uint32_t>(i), 0x82));
    }
    std::printf("\n");
    // The MPR offset the board derives from the header, the value boot prints.
    const std::uint16_t lo = static_cast<std::uint16_t>(raw[0x58] | (raw[0x59] << 8));
    const std::uint16_t hi = static_cast<std::uint16_t>(raw[0x5A] | (raw[0x5B] << 8));
    const std::uint32_t mpr = dream::aw::BoardCipher::decrypt(lo, 0x2C, 0x82) |
                              (static_cast<std::uint32_t>(dream::aw::BoardCipher::decrypt(hi, 0x2D, 0x82)) << 16);
    std::printf("mpr=0x%08x\n", mpr);
    return 0;
}
