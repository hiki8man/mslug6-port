#include "boot/guest_run.h"

#include <cstdio>
#include <cstdlib>
#include <exception>
#include <string_view>
#include <utility>

#include "dream/log.h"
#include "dream/runtime/sh4/abi.h"
#ifdef DREAM_DEV_INTERPRETER
#include "dream/runtime/devinterp/interpreter.h"
#endif

#include "boot/boot.h"
#include "boot/boot_cli.h"
#include "boot/boot_debug.h"
#include "boot/boot_machine.h"

namespace dream::boot {

void install_capture_tags(BootMachine& machine, const GameProfile& game, const BootOptions& opt) {
    // Keep the optional host annotations alongside a selected TA capture for renderer diagnostics.
    if (game.capture_sprite_tags && game.enable_sprite_tags && !opt.dump_ta.empty() &&
        opt.dump_ta_at_frame && std::getenv("DREAM_DUMP_SPRITE_TAGS")) {
        game.enable_sprite_tags(true);
        auto dump = std::move(machine.pvr.on_render);
        machine.pvr.on_render = [&, dump = std::move(dump),
                                 captured = false](const auto& stream) mutable {
            if (dump)
                dump(stream);
            if (captured || machine.sys.spg.frames() < opt.dump_ta_at_frame)
                return;
            captured = true;
            const auto tags = game.capture_sprite_tags(stream);
            const auto path = opt.dump_ta + ".sprites";
            if (auto* file = std::fopen(path.c_str(), "wb")) {
                if (!tags.empty())
                    std::fwrite(tags.data(), sizeof(std::uint32_t), tags.size(), file);
                std::fclose(file);
            }
        };
    }
}

void GuestRun::execute(BootMachine& machine, [[maybe_unused]] const BootOptions& opt,
                       std::uint32_t entry) {
    try {
#ifdef DREAM_DEV_INTERPRETER
        if (opt.interpret_all) {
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
        const bool known = reason == "no safe dispatch between VBlanks" ||
                           reason == "nested rollback dispatch";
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
