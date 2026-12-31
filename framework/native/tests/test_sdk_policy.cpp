#include <memory>

#include "dream/runtime/mem/dc_memory.h"

#include "native/sdk.h"
#include "native/system/bulk.h"

int main() {
    using namespace dream;
    using namespace native;
    using sdk::Module;
    sdk::Session session(true, nullptr);
    if (sdk::enabled(Module::Manatee) || sdk::enabled(Module::System) ||
        sdk::enabled(Module::Manager) || !sdk::enabled(Module::Shc) || !sdk::enabled(Module::Timer))
        return 1;

    auto memory = std::make_unique<mem::DcMemory>();
    sh4::Ctx cpu{};
    cpu.r[4] = 12;
    cpu.r[5] = 27;
    cpu.next_event = 4;
    if (bulk::try_bulk(cpu, *memory, bulk::Op::DiffCount) || cpu.cycles != 0)
        return 2;
    cpu.next_event = 100;
    if (!bulk::try_bulk(cpu, *memory, bulk::Op::DiffCount) || cpu.cycles != 4 || cpu.r[0] != 15)
        return 3;

    const auto counts = sdk::totals(Module::Timer);
    if (counts.attempts != 2 || counts.hits != 1 || sdk::totals(Module::Shc).attempts)
        return 4;
    // -shc,+shc and DREAM_ARM7_MANATEE=1,-manatee cancel each other.
    constexpr auto expected = (1u << 4) | (1u << 8);  // manager, system
    if (sdk::module_overrides() != expected)
        return 5;
    sdk::set_counting(false);
    set_enabled(false);
    if (sdk::module_overrides() != expected)
        return 6;
    sdk::set_enabled(Module::Manatee, true);
    if (sdk::module_overrides() != (expected | (1u << 10)))
        return 7;
    return 0;
}
