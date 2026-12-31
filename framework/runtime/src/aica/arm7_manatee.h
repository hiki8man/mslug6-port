// Optional native transitions for the RAM-only portions of one Manatee driver.
// This is a decode cache, not a second driver state: every exit is an ordinary
// ARM instruction boundary, including a return to an unrecognised caller.
#pragma once

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "dream/runtime/aica/arm7.h"
#include "dream/runtime/sdk.h"

namespace dream::aica {

struct Manatee {
    struct Probe;  // Runtime tests compare transitions to single interpreter steps.
    using Byte = std::uint8_t;
    using Word = std::uint32_t;

    static bool requested(const char* name) {
        const char* value = std::getenv(name);
        return value && value[0] == '1' && !value[1];
    }

    static Manatee& cache() {
        thread_local Manatee driver;
        return driver;
    }

    // Fingerprint only executable regions. Keep the verified bytes on the host
    // to guard the exact section being used, even after guest writes or a load.
    template <Word Begin, Word End>
    struct Code {
        Byte saved[End - Begin]{};
        void scan(const Byte* ram, std::uint64_t& hash) {
            std::memcpy(saved, ram + Begin, sizeof(saved));
            for (auto b : saved) hash = (hash ^ b) * 0x100000001b3ull;
        }
        bool matches(const Byte* ram) const {
            return std::memcmp(saved, ram + Begin, sizeof(saved)) == 0;
        }
    };

    Code<0x194, 0x1e4> scheduler;
    Code<0x93c, 0xadc> monitor;
    Code<0xd60, 0xd68> dispatch;
    Code<0x1d10, 0x1d4c> queue;
    Code<0x2124, 0x2174> stream;
    Code<0x72ec, 0x736c> commands;
    Code<0x7374, 0x73e0> journal;
    const Byte* bound = nullptr;
    const bool trace = requested("DREAM_ARM7_MANATEE_TRACE");
    std::uint64_t hits = 0, covered = 0;

    bool identify(const Byte* ram) {
        std::uint64_t hash = 0xcbf29ce484222325ull;
        scheduler.scan(ram, hash);
        monitor.scan(ram, hash);
        dispatch.scan(ram, hash);
        queue.scan(ram, hash);
        stream.scan(ram, hash);
        commands.scan(ram, hash);
        journal.scan(ram, hash);
        bound = hash == 0xbe942f341b39ce0aull ? ram : nullptr;
        return bound != nullptr;
    }

    static bool finish(Arm7& cpu, Word next, unsigned count, int cost) {
        cpu.r_[R15_ARM_NEXT].I = next;
        cpu.r_[RN_PC].I = next + 4;
        cpu.ticks_ += cost;
        cpu.instructions += count;
        return true;
    }

    // All compared operands (other than equal queue cursors) fit in one byte.
    static void compare(Arm7& cpu, Word a, Word b) {
        cpu.n_flag_ = a < b;
        cpu.z_flag_ = a == b;
        cpu.c_flag_ = a >= b;
        cpu.v_flag_ = false;
    }

    bool poll(Arm7& cpu, const Byte* ram, Word pc) const {
        auto* r = cpu.r_;
        if (pc == 0x1c0) {
            if (cpu.ticks_ > -50 || ram[0x22a] || ram[0x228] || !scheduler.matches(ram))
                return false;
            r[9].I = 0;
            cpu.n_flag_ = false;
            cpu.z_flag_ = true;
            return finish(cpu, 0x194, 6, 50);
        }

        const bool in_loop = pc < 0x1bc;
        if (in_loop && !scheduler.matches(ram))
            return false;
        Word next = r[RN_LR].I & ~3u;
        int cost;
        unsigned count;
        if (pc == 0x198 || pc == 0x2124) {
            cost = in_loop ? 76 : 67;
            count = in_loop ? 9 : 8;
            const Word cursor = Arm7::fetch(ram, 0x12428);
            if (cpu.ticks_ > -cost || cursor != Arm7::fetch(ram, 0x1242c) ||
                Arm7::fetch(ram, 0x2188) != 0x1242c || Arm7::fetch(ram, 0x218c) != 0x12428 ||
                !stream.matches(ram))
                return false;
            r[0].I = 0x15000;
            r[1].I = r[2].I = cursor;
            r[3].I = 0x12428;
            if (in_loop)
                next = r[RN_LR].I = 0x19c;
        } else {
            const Word cursor = Arm7::fetch(ram, 0x12000);
            if (cursor != Arm7::fetch(ram, 0x12004) || Arm7::fetch(ram, 0x1c58) != 0x12004 ||
                !queue.matches(ram))
                return false;
            cost = 69;
            count = 9;
            if (in_loop) {
                if (cpu.ticks_ > -99 || !dispatch.matches(ram))
                    return false;
                unsigned pairs = 1;
                cost = 99;
                while (pc + pairs * 8 < 0x1bc && cpu.ticks_ <= -cost - 99) {
                    ++pairs;
                    cost += 99;
                }
                count = pairs * 13;
                next = r[RN_LR].I = pc + pairs * 8;
            } else if (cpu.ticks_ > -cost) {
                return false;
            }
            r[0].I = 0xb000;
            r[1].I = 0;
            r[2].I = cursor;
            r[3].I = 0x12004;
        }
        compare(cpu, 0, 0);
        return finish(cpu, next, count, cost);
    }

    // Select the 64-byte voice record. The reads of the monitor and current
    // address registers stay in the interpreter (loop latch and bus timing).
    bool select(Arm7& cpu, const Byte* ram) const {
        const Word channel = ram[0xadc];
        const Word synth = ram[0x12060];
        const Word total = synth + ram[0x12061];
        if (channel >= 64 || total > 64 || Arm7::fetch(ram, 0xcb0) != 0x12060 ||
            Arm7::fetch(ram, 0xcfc) != 0x12061 || Arm7::fetch(ram, 0xd44) != 0x802810)
            return false;
        const bool music = channel < synth;
        const bool shot = !music && channel < total;
        const int cost = music ? 117 : shot ? 126 : 114;
        if (cpu.ticks_ > -cost || !monitor.matches(ram))
            return false;
        auto* r = cpu.r_;
        r[0].I = channel - (music ? 0 : shot ? synth : total);
        r[1].I = 64;
        r[2].I = music ? 0x10000 : shot ? 0x12800 : 0x13800;
        r[3].I = total;
        r[5].I = r[2].I + r[0].I * 64;
        r[8].I = 0x802810;
        compare(cpu, channel, channel < total ? synth : total);
        return finish(cpu, music ? 0x978 : shot ? 0x9e4 : 0xa5c, music ? 15 : shot ? 16 : 14, cost);
    }

    bool envelope(Arm7& cpu, Byte* ram) const {
        auto* r = cpu.r_;
        const Word channel = ram[0xadc];
        const Word voice = r[5].I;
        const Word status = r[0].I;
        if (channel >= 64 || voice != 0x10000 + 64 * channel || (status & 0x8000) ||
            Arm7::fetch(ram, 0xd48) != 0x12020)
            return false;
        const Word stage = ((status >> 13) & 3) ^ 3;
        const Word level = stage ? 255 : (status & 0x1f00) ? 0 : (~status & 255);
        const Word value = (Arm7::fetch(ram, voice) & 0xffffffu) | (level << 24);
        const int cost = value ? 94 : 129;
        if (cpu.ticks_ > -cost || !monitor.matches(ram))
            return false;
        cpu.write<Byte>(ram, voice + 3, static_cast<Byte>(level));
        r[0].I = value;
        r[3].I = stage;
        r[4].I = 0;
        cpu.n_flag_ = (value >> 31) != 0;
        cpu.z_flag_ = value == 0;
        cpu.c_flag_ = false;
        if (!value) {
            r[1].I = channel;
            r[5].I = 0x12020;
            cpu.write<Byte>(ram, 0x12020 + channel, 0);
        }
        return finish(cpu, r[RN_LR].I & ~3u, value ? 14 : 18, cost);
    }

    bool playback(Arm7& cpu, Byte* ram, Word pc) const {
        auto* r = cpu.r_;
        const Word voice = r[5].I;
        const bool shot = pc < 0xa60;
        if ((voice & 63) || voice < (shot ? 0x12800u : 0x13800u) ||
            voice >= (shot ? 0x13800u : 0x14800u) || !monitor.matches(ram))
            return false;
        const Word loops = Arm7::fetch(ram, voice + 24);
        const Word pos = r[0].I;
        if (pc == 0x9e8 || pc == 0xa60) {
            const Word wrap = pos & 0x8000;
            const int cost = wrap ? 41 : 38;
            if (cpu.ticks_ > -cost || Arm7::fetch(ram, 0xd4c) != 0x802814)
                return false;
            r[0].I = wrap;
            r[shot ? 2 : 1].I = loops + (wrap != 0);
            if (wrap)
                cpu.write<Word>(ram, voice + 24, loops + 1);
            cpu.n_flag_ = cpu.c_flag_ = false;
            cpu.z_flag_ = !wrap;
            r[8].I = 0x802814;
            return finish(cpu, pc + 20, 5, cost);
        }
        const Word next = r[RN_LR].I & ~3u;
        const Word flags = ram[voice];
        if (!(flags & 1)) {
            r[1].I = flags;
            cpu.n_flag_ = false;
            cpu.z_flag_ = true;
            return finish(cpu, next, 3, 22);
        }
        // Format controls the byte-address shift. The ARM7 multiplier latency
        // depends on the number of significant bytes of the loop length.
        const Word format = ram[voice + 61];
        if (format & ~12u)
            return false;
        const Word length = Arm7::fetch(ram, voice + (shot ? 44 : 36));
        const Word magnitude = (length >> 31) ? ~length : length;
        const int multiply = 9 + (magnitude > 255) + (magnitude > 65535) + (magnitude > 16777215);
        constexpr int shift_cost[] = {15, 9, 12, 6};
        const int cost = 22 + 37 + shift_cost[format >> 2] + 44 + multiply;
        if (cpu.ticks_ > -cost)
            return false;
        cpu.n_flag_ = cpu.z_flag_ = false;
        r[4].I = format == 0 ? pos * 2 : format == 4 ? pos : pos / 2;
        r[1].I = loops;
        r[2].I = length;
        r[0].I = pos + loops * length;
        cpu.write<Word>(ram, voice + 28, pos);
        cpu.write<Word>(ram, voice + 52, r[4].I);
        cpu.write<Word>(ram, voice + 32, r[0].I);
        return finish(cpu, next, format & 4 ? 15 : 16, cost);
    }

    // The command journal belongs to the guest. It records three payload
    // words and a timer, advances by one entry and poisons the next record.
    // Keep the original dispatcher and all opcode-specific handlers.
    bool record(Arm7& cpu, Byte* ram) const {
        const Word src = cpu.r_[10].I;
        const Word index = Arm7::fetch(ram, 0x1240c);
        constexpr int cost = 8 * 6 + 8 * 10 + 11 * 9;
        if (cpu.ticks_ > -cost || src < 0x12200 || src >= 0x12400 || (src & 15) ||
            (index & ~0x7f0u) || Arm7::fetch(ram, 0x75bc) != 0x1240c ||
            Arm7::fetch(ram, 0x75c0) != 0x12410 || Arm7::fetch(ram, 0x75a0) != 0x7ff ||
            !journal.matches(ram))
            return false;
        const Word dst = 0x14800 + index;
        const Word next = (index + 16) & 0x7ff;
        cpu.write<Word>(ram, 0x7370, dst);
        for (Word offset = 0; offset < 12; offset += 4)
            cpu.write<Word>(ram, dst + offset, Arm7::fetch(ram, src + offset));
        cpu.write<Word>(ram, dst + 12, Arm7::fetch(ram, 0x12410));
        cpu.write<Word>(ram, 0x12410, 0);
        cpu.write<Word>(ram, 0x1240c, next);
        for (Word offset = 0; offset < 16; offset += 4)
            cpu.write<Word>(ram, 0x14800 + next + offset, ~0u);
        cpu.r_[3].I = 0x14800 + next;
        cpu.r_[4].I = 0x1240c;
        cpu.r_[5].I = ~0u;
        cpu.r_[6].I = 0x12410;
        cpu.r_[7].I = next;
        return finish(cpu, 0x73e0, 27, cost);
    }

    bool command(Arm7& cpu, Byte* ram, Word pc) const {
        auto* r = cpu.r_;
        const bool begin = pc == 0x72f4;
        const Word stack = r[13].I - (begin ? 12 : 0);
        if (stack != 0xaff4 || !commands.matches(ram))
            return false;
        const Word addr = begin ? r[10].I : Arm7::fetch(ram, stack);
        const Word remaining = begin ? r[11].I : Arm7::fetch(ram, stack + 4);
        if (remaining < 1 || remaining > 32 || addr != 0x12400 - remaining * 16)
            return false;
        if (begin) {
            const Word opcode = ram[addr];
            const int cost = opcode ? 39 : 36;
            if (cpu.ticks_ > -cost)
                return false;
            cpu.write<Word>(ram, stack, addr);
            cpu.write<Word>(ram, stack + 4, remaining);
            cpu.write<Word>(ram, stack + 8, r[RN_LR].I);
            r[13].I = stack;
            r[0].I = opcode;
            compare(cpu, opcode, 0);
            if (opcode)
                r[RN_LR].I = 0x7304;
            return finish(cpu, opcode ? 0x7374 : 0x7304, 4, cost);
        }
        const Word dst = Arm7::fetch(ram, 0x7370);
        const int cost = remaining > 1 ? 69 : 66;
        if (cpu.ticks_ > -cost || dst < 0x14800 || dst >= 0x15000 || (dst & 15))
            return false;
        r[RN_LR].I = Arm7::fetch(ram, stack + 8);
        r[13].I = stack + 12;
        cpu.write<Byte>(ram, dst + 1, static_cast<Byte>(r[0].I));
        cpu.write<Byte>(ram, addr, 0);
        r[0].I = 0;
        r[1].I = dst;
        r[10].I = addr + 16;
        r[11].I = remaining - 1;
        compare(cpu, remaining, 1);
        return finish(cpu, remaining > 1 ? 0x72f4 : 0x7324, 8, cost);
    }

    bool step(Arm7& cpu, Byte* ram, Word pc) {
        if (bound != ram) {
            if (pc == 0x194)
                identify(ram);
            return false;
        }
        switch (pc) {
            case 0x198:
            case 0x19c:
            case 0x1a4:
            case 0x1ac:
            case 0x1b4:
            case 0x1c0:
            case 0x1d10:
            case 0x2124:
                return native::sdk::record(native::sdk::Module::Manatee, poll(cpu, ram, pc));
            case 0x93c:
                return native::sdk::record(native::sdk::Module::Manatee, select(cpu, ram));
            case 0x97c:
                return native::sdk::record(native::sdk::Module::Manatee, envelope(cpu, ram));
            case 0x9e8:
            case 0xa00:
            case 0xa60:
            case 0xa78:
                return native::sdk::record(native::sdk::Module::Manatee, playback(cpu, ram, pc));
            case 0x72f4:
            case 0x7304:
                return native::sdk::record(native::sdk::Module::Manatee, command(cpu, ram, pc));
            case 0x7374:
                return native::sdk::record(native::sdk::Module::Manatee, record(cpu, ram));
            default:
                return false;
        }
    }

    bool advance(Arm7& cpu, Byte* ram, Word pc) {
        if (cpu.ticks_ > -22 || cpu.r_[INTR_PEND].I)
            return false;
        if (!trace)
            return step(cpu, ram, pc);
        const auto start = cpu.instructions;
        if (!step(cpu, ram, pc))
            return false;
        covered += cpu.instructions - start;
        ++hits;
        if (!(hits & (hits - 1)))
            std::fprintf(stderr, "manatee transitions=%llu instructions=%llu\n",
                         static_cast<unsigned long long>(hits),
                         static_cast<unsigned long long>(covered));
        return true;
    }
};

}  // namespace dream::aica
