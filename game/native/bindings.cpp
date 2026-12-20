#include "game/native/native.h"

namespace dream::mslug6::native {

// Keep the translator's entry points in the game namespace. The framework
// implements the matching ABIs without knowing any guest addresses.
bool sdivsi3(sh4::Ctx& c, Memory& m) noexcept {
    return ::dream::native::sdivsi3(c, m);
}

bool udivsi3(sh4::Ctx& c, Memory& m) noexcept {
    return ::dream::native::udivsi3(c, m);
}

bool smodsi3(sh4::Ctx& c, Memory& m) noexcept {
    return ::dream::native::smodsi3(c, m);
}

bool umodsi3(sh4::Ctx& c, Memory& m) noexcept {
    return ::dream::native::umodsi3(c, m);
}

bool movstr_si_even(sh4::Ctx& c, Memory& m) noexcept {
    return ::dream::native::movstr_si_even(c, m);
}

bool movstr_si_odd(sh4::Ctx& c, Memory& m) noexcept {
    return ::dream::native::movstr_si_odd(c, m);
}

bool set_imask(sh4::Ctx& c, Memory& m) noexcept {
    return ::dream::native::set_imask(c, m);
}

bool deref_u32(sh4::Ctx& c, Memory& m) noexcept {
    return ::dream::native::deref_u32(c, m);
}

bool aw_crc32(sh4::Ctx& c, Memory& m) noexcept {
    constexpr std::uint32_t kCrcTableAddr = 0x8ceb9f08u;
    return ::dream::native::aw_crc32(c, m, kCrcTableAddr);
}

}  // namespace dream::mslug6::native
