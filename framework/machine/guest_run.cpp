#include "machine/guest_run.h"

#include <cstdio>
#include <exception>
#include <string_view>

#include "dream/log.h"
#include "dream/runtime/sh4/abi.h"
#ifdef DREAM_DEV_INTERPRETER
#include "dream/runtime/devinterp/interpreter.h"
#endif

#include "machine/control.h"
#include "machine/machine.h"

namespace dream::boot {

void GuestRun::run(BootMachine& machine, std::uint32_t entry, [[maybe_unused]] bool interpret_all) {
    try {
#ifdef DREAM_DEV_INTERPRETER
        if (interpret_all) {
            dream::devinterp::Options iopt;
            iopt.call_translated = false;
            iopt.native_lo = dream::hle::Bios::kHookSystem;
            iopt.native_hi = dream::hle::Bios::kHookGd2 + 2;
            machine.sys.interpret_all = true;
            machine.sys.ctx.pc = entry;
            for (;;) {
                try {
                    dream::devinterp::run(machine.sys.ctx, machine.sys.memory, 0, iopt, nullptr);
                    break;
                } catch (const dream::sh4::NonLocalReturn& n) {
                    if (n.pc == 0)
                        break;
                    machine.sys.ctx.pc = n.pc;
                }
            }
        } else
#endif
        {
            dream::sh4::run_with_dispatch(machine.sys.ctx, machine.sys.memory, entry, on_dispatch);
        }
    } catch (const SoftReset&) {
        soft_reset = true;
        stop = "Atomiswave system reset";
    } catch (const StopRun& s) {
        stop = s.why;
    } catch (const std::exception& e) {
        // Log known guest failures only. Arbitrary exceptions can contain
        // private filesystem paths. Keep the full message on stderr.
        const std::string_view reason = e.what();
        const bool known =
            reason == "no safe dispatch between VBlanks" || reason == "nested rollback dispatch";
        DREAM_LOG_ERROR(CPU, "Guest fault pc=0x%08x frame=%llu reason=%s", machine.sys.ctx.pc,
                        static_cast<unsigned long long>(machine.sys.spg.frames()),
                        known ? e.what() : "other guest exception");
        stop = "fault";
        std::fprintf(stderr, "fault: %s (hooks at fault: %p, system: %p)\n", e.what(),
                     static_cast<void*>(dream::sh4::hooks()), static_cast<void*>(&machine.sys));
        rc = 1;
    } catch (...) {
        DREAM_LOG_ERROR(CPU, "Unexpected guest exception pc=0x%08x", machine.sys.ctx.pc);
        stop = "unexpected guest exception";
        rc = 1;
    }

    end = std::chrono::steady_clock::now();
}

}  // namespace dream::boot
