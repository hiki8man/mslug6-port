#include "native/texture_state.h"

#include "dream/runtime/mem/dc_memory.h"

#include "native/sdk.h"

namespace dream::native::ninja {
namespace {

bool words(const Memory& m, std::uint32_t address, unsigned bytes) noexcept {
    return !(address & 3u) && m.stable_poll_address(address, bytes);
}

}  // namespace

bool set_texture_num(sh4::Ctx& c, Memory& m, std::uint32_t context_ptr, const timing::Path& path,
                     Fallback* reason) noexcept {
    const auto finish = [reason](Fallback result) {
        if (reason)
            *reason = result;
        return sdk::record(sdk::Module::Ninja, result == Fallback::None);
    };
    if (!sdk::enabled(sdk::Module::Ninja))
        return finish(Fallback::Disabled);
    if (path.size() != 1 || !path.fits(c))
        return finish(Fallback::Budget);
    constexpr unsigned ram = mem::DcMemory::kRamSize;
    constexpr unsigned stride = 12;
    const auto index = c.r[4];
    if (index >= ram / stride)
        return finish(Fallback::Arguments);
    auto* dc = dynamic_cast<mem::DcMemory*>(&m);
    if (!dc || m.journaling || dc->tracing_writes())
        return finish(Fallback::Tracing);
    if (!words(m, context_ptr, 4))
        return finish(Fallback::Source);
    const auto context = m.read32(context_ptr);
    // The first store must leave the context pointer intact, including through mirrors.
    // This allows a single lookup for both destinations and the texture list.
    if (!words(m, context, 44) || ((context + 8) & (ram - 1)) == (context_ptr & (ram - 1)))
        return finish(Fallback::Destination);
    const auto list = m.read32(context + 40);
    if (!words(m, list, 4))
        return finish(Fallback::Source);
    const auto entries = m.read32(list);
    if (!words(m, entries, (index + 1) * stride))
        return finish(Fallback::Source);
    const auto texture = m.read32(entries + index * stride + 8);
    if (!words(m, texture, 8))
        return finish(Fallback::Source);

    constexpr std::uint32_t mask = 63;
    const auto old = m.read32(context + 8);
    const auto mode = m.read32(texture) & mask;
    c.t = index >> 31;
    c.r[6] = context_ptr;
    c.r[5] = texture;
    c.r[3] = ~mask;
    c.r[2] = context;
    c.r[0] = mode;
    c.r[4] = (old & ~mask) | mode;
    m.write32(context + 8, c.r[4]);
    // Keep this load after the first store. The descriptor may alias the context.
    c.r[1] = context;
    c.r[4] = m.read32(texture + 4);
    m.write32(context + 12, c.r[4]);
    c.cycles += path[0];
    c.r[0] = 1;
    return finish(Fallback::None);
}

}  // namespace dream::native::ninja
