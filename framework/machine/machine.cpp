#include "machine/machine.h"

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iterator>
#include <string>

#ifdef _WIN32
#include <windows.h>
#endif

#include "dream/log.h"

#include "machine/control.h"

namespace dream::boot {
namespace {

std::optional<std::uint32_t> local_rtc_seconds() noexcept {
    using namespace std::chrono;
    // The guest treats the RTC count as a calendar without a timezone.
#ifdef _WIN32
    SYSTEMTIME local{};
    GetLocalTime(&local);
    const auto day = sys_days{year{local.wYear} / local.wMonth / local.wDay};
    const auto calendar =
        day + hours{local.wHour} + minutes{local.wMinute} + seconds{local.wSecond};
#else
    const auto now = std::time(nullptr);
    std::tm local{};
    if (!localtime_r(&now, &local))
        return std::nullopt;
    const auto day = sys_days{year{local.tm_year + 1900} / (local.tm_mon + 1) / local.tm_mday};
    const auto calendar =
        day + hours{local.tm_hour} + minutes{local.tm_min} + seconds{local.tm_sec};
#endif
    return static_cast<std::uint32_t>(calendar.time_since_epoch().count() +
                                      aica::Rtc::kUnixEpochOffset);
}

}  // namespace

BootMachine::BootMachine()
    : bios(sys),
      pvr(sys.sched, sys.holly, sys.spg, sys.memory),
      dmac(sys.memory),
      sysblock(dmac, sys.holly, sys.memory, pvr),
      g2(sys.sched, sys.holly, sys.memory),
      maple(sys.sched, sys.holly, sys.memory),
      aica(sys.sched, sys.holly, sys.memory) {}

BootMachine::~BootMachine() = default;

bool BootMachine::init(const MachineConfig& cfg, Patches& patches,
                       std::unique_ptr<aw::Machine>& atomiswave,
                       std::optional<std::uint32_t> rtc_seconds, std::uint64_t prior_frames) {
    std::string err;
    if (cfg.disc_image) {
        disc = dream::gdrom::open_disc(*cfg.disc_image, err);
        if (!disc) {
            std::fprintf(stderr, "disc: %s\n", err.c_str());
            return false;
        }
    }
    // Keep the load in one contiguous RAM mirror. Check the remaining capacity by
    // subtraction so a bad length cannot wrap on a 32-bit host.
    constexpr auto ram_size = mem::DcMemory::kRamSize;
    const auto offset = cfg.load_address & (ram_size - 1);
    const auto size = cfg.payload_size;
    if (!Memory::is_fast_ram(cfg.load_address) || !Memory::is_fast_ram(cfg.link_address) ||
        size < 2 || size > ram_size - offset) {
        std::fprintf(stderr, "atomiswave: program does not fit in main RAM at 0x%08x\n",
                     cfg.load_address);
        return false;
    }
    // Entry may use another SH-4 segment alias but must name a full instruction
    // inside the same image, as in the translator's link-space conversion.
    constexpr std::uint32_t physical_mask = 0x1FFFFFFFu;
    const auto image_start = cfg.load_address & physical_mask;
    const auto entry = cfg.entry & physical_mask;
    if (!Memory::is_fast_ram(cfg.entry) || entry < image_start || entry - image_start > size - 2) {
        std::fprintf(stderr, "atomiswave: entry 0x%08x is outside the program image\n", cfg.entry);
        return false;
    }

    if (cfg.program) {
        bytes = *cfg.program;
        if (bytes.size() != size)
            return false;
    } else {
        std::ifstream in(cfg.binary_path, std::ios::binary);
        if (!in) {
            std::fprintf(stderr, "cannot read %s\n", cfg.binary_path.string().c_str());
            return false;
        }
        developer_program.resize(size);
        if (!in.read(developer_program.data(),
                     static_cast<std::streamsize>(developer_program.size())) ||
            in.peek() != std::char_traits<char>::eof() || in.bad()) {
            std::fprintf(stderr, "atomiswave: expected a %u-byte payload at %s\n", size,
                         cfg.binary_path.string().c_str());
            return false;
        }
        bytes = developer_program;
    }

    bios.attach_disc(disc.get());
    const auto region = dream::hle::region_from_name(cfg.region);
    bios.set_locale(dream::hle::Language::English, region, dream::hle::broadcast_for(region));
    if (cfg.atomiswave)
        bios.use_atomiswave();
    if (!cfg.bios_image.empty()) {
        std::ifstream f(cfg.bios_image, std::ios::binary);
        std::vector<char> raw((std::istreambuf_iterator<char>(f)),
                              std::istreambuf_iterator<char>());
        if (raw.size() != dream::mem::DcMemory::kBiosSize) {
            std::fprintf(stderr, "--bios %s: expected %u bytes, got %zu\n", cfg.bios_image.c_str(),
                         dream::mem::DcMemory::kBiosSize, raw.size());
            return false;
        }
        std::memcpy(sys.memory.bios(), raw.data(), raw.size());
        std::printf("bios: loaded %s (its data only; the BIOS calls stay native)\n",
                    cfg.bios_image.c_str());
    }
    if (!cfg.flash_image.empty()) {
        std::ifstream f(cfg.flash_image, std::ios::binary);
        std::vector<char> raw((std::istreambuf_iterator<char>(f)),
                              std::istreambuf_iterator<char>());
        if (raw.size() != dream::hle::Flash::kSize) {
            std::fprintf(stderr, "--flash %s: expected %u bytes, got %zu\n",
                         cfg.flash_image.c_str(), dream::hle::Flash::kSize, raw.size());
            return false;
        }
        std::memcpy(sys.memory.flash(), raw.data(), raw.size());
        std::printf("flash: loaded %s\n", cfg.flash_image.c_str());
    }

    sys.install();
    bios.setup_boot(cfg.entry);
    ipbin.assign(sys.memory.ram() + 0x8000, sys.memory.ram() + 0x10000);
    std::memcpy(sys.memory.ram() + offset, bytes.data(), bytes.size());

    if (cfg.atomiswave) {
        if (atomiswave) {
            atomiswave->attach(sys);
        } else {
            std::string aw_error;
            const auto& assets = *cfg.atomiswave;
            atomiswave = aw::Machine::create(sys, assets.cart_dir, assets.flash_path, assets.key,
                                             assets.chips, aw_error, assets.region, assets.image);
            if (!atomiswave) {
                std::fprintf(stderr, "%s\n", aw_error.c_str());
                return false;
            }
        }
    }
    patches.on_machine_ready(sys, atomiswave.get());
    // The user's timing override also applies to adapters that opt in unconditionally.
    if (atomiswave && cfg.accurate_load)
        atomiswave->set_fast_load(false);

    // PowerVR core & TA FIFO hooks.
    sys.memory.map_mmio(dream::pvr::Core::kRegBase, dream::pvr::Core::kRegEnd, &pvr);
    sys.memory.map_mmio(dream::pvr::Core::kFifoBase, dream::pvr::Core::kFifoEnd, &pvr);
    patches.on_pvr_ready(pvr);
    if (cfg.stop_on_ta) {
        pvr.on_first_ta_data = [this] {
            reached_ta = true;
            throw StopRun{"first TA FIFO data"};
        };
    }
    if (!cfg.dump_ta.empty() || cfg.dump_ta_at_frame) {
        std::uint64_t seen = 0;
        bool vram_written = false;
        bool one_shot_done = false;
        const std::string dump_ta = cfg.dump_ta;
        const std::string dump_vram = cfg.dump_vram;
        const std::uint64_t dump_ta_frame = cfg.dump_ta_frame;
        const std::uint64_t dump_ta_at_frame = cfg.dump_ta_at_frame;
        pvr.on_render = [this, dump_ta, dump_vram, dump_ta_frame, dump_ta_at_frame, seen,
                         vram_written,
                         one_shot_done](const std::vector<std::uint32_t>& stream) mutable {
            if (one_shot_done)
                return;
            ++seen;
            const bool substantial = stream.size() > 8 * 64;
            if (!substantial && !dump_ta_frame && !dump_ta_at_frame)
                return;
            if (dump_ta_at_frame && sys.spg.frames() < dump_ta_at_frame)
                return;
            char name[512];
            if (dump_ta_at_frame) {
                std::snprintf(name, sizeof name, "%s", dump_ta.c_str());
            } else if (dump_ta_frame) {
                if (seen != dump_ta_frame)
                    return;
                std::snprintf(name, sizeof name, "%s", dump_ta.c_str());
            } else {
                static unsigned written = 0;
                if (written >= 64)
                    return;
                std::snprintf(name, sizeof name, "%s.%03u", dump_ta.c_str(), written++);
            }
            if (FILE* f = std::fopen(name, "wb")) {
                std::fwrite(stream.data(), 4, stream.size(), f);
                std::fclose(f);
                std::printf(
                    "wrote %s: render %llu at frame %llu, %zu parameter words (%zu chunks)\n", name,
                    static_cast<unsigned long long>(seen),
                    static_cast<unsigned long long>(sys.spg.frames()), stream.size(),
                    stream.size() / 8);
            }
            if (!dump_vram.empty() && !vram_written) {
                vram_written = true;
                const std::string vpath = std::string(name) + ".vram";
                if (FILE* f = std::fopen(vpath.c_str(), "wb")) {
                    std::fwrite(sys.memory.vram(), 1, dream::mem::DcMemory::kVramSize, f);
                    std::fclose(f);
                }
                if (FILE* f = std::fopen((vpath + ".regs").c_str(), "wb")) {
                    for (std::uint32_t off = 0; off < 0x2000; off += 4) {
                        const std::uint32_t word = pvr.reg(off);
                        std::fwrite(&word, 4, 1, f);
                    }
                    std::fclose(f);
                }
                std::printf("wrote %s: video memory as it was for that render\n", vpath.c_str());
            }
            if (dump_ta_frame || dump_ta_at_frame)
                one_shot_done = true;
        };
    }

    // SH-4 DMAC, Holly system block, G2 DMA, and on-chip peripheral stubs.
    if (atomiswave)
        sysblock.on_soft_reset = [] { throw SoftReset{}; };
    sys.memory.map_p4(dream::sh4::Dmac::kBase, dream::sh4::Dmac::kEnd, &dmac);
    sys.memory.map_mmio(dream::holly::SysBlock::kBase, dream::holly::SysBlock::kEnd, &sysblock);
    sys.memory.map_mmio(0x005F6940u, 0x005F6960u, &dma_triggers);
    if (!atomiswave && !std::getenv("DREAM_NO_G1_STUB"))
        sys.memory.map_mmio(0x005F7400u, 0x005F7500u, &g1);
    sys.memory.map_mmio(dream::holly::G2Dma::kBase, dream::holly::G2Dma::kEnd, &g2);
    sys.memory.map_mmio(0x005F7C00u, 0x005F7D00u, &pvrdma);
    sys.memory.map_p4(0xF0000000u, 0xF6000000u, &cache_arrays);
    sys.memory.map_p4(0xFF800000u, 0xFF800050u, &bsc);
    sys.memory.map_p4(0xFF200000u, 0xFF200024u, &ubc);
    sys.memory.map_p4(0xFFC00000u, 0xFFC00010u, &cpg);
    sys.memory.map_p4(0xFFC80000u, 0xFFC80040u, &rtc);
    sys.memory.map_p4(0xFFE80000u, 0xFFE80028u, &scif);

    // Maple bus + Atomiswave 1P/2P pads + optional VMU.
    auto pad = std::make_unique<dream::aw::Pad>();
    pad_ptr = pad.get();
    auto pad_b = std::make_unique<dream::aw::Pad>();
    pad_b_ptr = pad_b.get();
    if (!cfg.vmu.empty()) {
        auto card = std::make_unique<dream::maple::MemoryCard>();
        switch (card->load(cfg.vmu)) {
            case dream::maple::CardStatus::Ok:
                std::printf("memory card %s: %s\n", cfg.vmu.c_str(),
                            card->formatted() ? "formatted" : "present but not formatted");
                break;
            case dream::maple::CardStatus::Missing:
                if (cfg.no_create_vmu) {
                    std::fprintf(stderr,
                                 "no memory card at %s (drop --no-create-vmu to make one)\n",
                                 cfg.vmu.c_str());
                    return false;
                }
                card->format();
                if (!card->save_as(cfg.vmu)) {
                    std::fprintf(stderr, "cannot create a memory card at %s\n", cfg.vmu.c_str());
                    return false;
                }
                std::printf("memory card %s: created, formatted and empty\n", cfg.vmu.c_str());
                break;
            case dream::maple::CardStatus::WrongSize:
                std::fprintf(stderr,
                             "%s is not a memory card image: a card is exactly %zu bytes.\n"
                             "Refusing to touch it. Point --vmu at a card, or at a path that does "
                             "not exist yet and one will be made.\n",
                             cfg.vmu.c_str(), dream::maple::MemoryCard::kImageSize);
                return false;
            case dream::maple::CardStatus::Unreadable:
                std::fprintf(stderr, "cannot read the memory card image %s\n", cfg.vmu.c_str());
                return false;
        }
        card_ptr = card.get();
        maple.attach_expansion(0, 0, std::move(card));
    }
    maple.attach(0, std::move(pad));
    maple.attach(1, std::move(pad_b));
    sys.memory.map_mmio(dream::maple::Bus::kBase, dream::maple::Bus::kEnd, &maple);

    // Scripted presses (--press).
    {
        static const struct {
            const char* name;
            std::uint16_t bit;
        } kNames[] = {{"c", dream::maple::kC},       {"b", dream::maple::kB},
                      {"a", dream::maple::kA},       {"start", dream::maple::kStart},
                      {"up", dream::maple::kUp},     {"down", dream::maple::kDown},
                      {"left", dream::maple::kLeft}, {"right", dream::maple::kRight},
                      {"z", dream::maple::kZ},       {"y", dream::maple::kY},
                      {"coin", dream::maple::kD},    {"x", dream::maple::kX}};
        std::string rest = cfg.presses;
        while (!rest.empty()) {
            const std::size_t comma = rest.find(',');
            std::string one = rest.substr(0, comma);
            rest = comma == std::string::npos ? std::string() : rest.substr(comma + 1);
            const std::size_t at = one.find('@');
            if (at == std::string::npos)
                continue;
            const std::string name = one.substr(0, at);
            const std::uint64_t frame = std::strtoull(one.c_str() + at + 1, nullptr, 0);
            for (const auto& n : kNames)
                if (name == n.name)
                    scripted.push_back({frame, n.bit});
        }
    }

    // Recorded/replayed controller input.
    if (!cfg.replay_input.empty()) {
        std::ifstream rec(cfg.replay_input);
        if (!rec) {
            std::fprintf(stderr, "--replay-input %s: cannot read it\n", cfg.replay_input.c_str());
            return false;
        }
        std::string line;
        while (std::getline(rec, line)) {
            unsigned long long f = 0;
            unsigned b = 0, rt = 0, lt = 0, x = 0, y = 0, x2 = 0, y2 = 0;
            char event = 0;
            if (line.empty() || line[0] == '#' ||
                std::sscanf(line.c_str(), "%llu %x %u %u %u %u %u %u %c", &f, &b, &rt, &lt, &x, &y,
                            &x2, &y2, &event) < 8)
                continue;
            Pad p;
            p.buttons = static_cast<std::uint16_t>(b);
            p.rtrigger = static_cast<std::uint8_t>(rt);
            p.ltrigger = static_cast<std::uint8_t>(lt);
            p.joy_x = static_cast<std::uint8_t>(x);
            p.joy_y = static_cast<std::uint8_t>(y);
            p.joy2_x = static_cast<std::uint8_t>(x2);
            p.joy2_y = static_cast<std::uint8_t>(y2);
            replayed.push_back({f, p});
            tape->at_read.push_back(event == 'M');
        }
        std::printf("input: replaying %zu controller rows from %s\n", replayed.size(),
                    cfg.replay_input.c_str());
    }
    if (!cfg.record_input.empty()) {
        tape->output = std::fopen(cfg.record_input.c_str(), rtc_seconds ? "a" : "w");
        if (!tape->output) {
            std::fprintf(stderr, "--record-input %s: cannot write it\n", cfg.record_input.c_str());
            return false;
        }
        if (!rtc_seconds)
            std::fprintf(
                tape->output,
                "# frame buttons rtrigger ltrigger joy_x joy_y joy2_x joy2_y [M=Maple list]\n");
    }

    tape->frame = prior_frames;
    if (!cfg.replay_input.empty()) {
        maple.before_condition_read = [this] {
            tape->read(replayed, replay_next, pad_ptr->state, !scripted.empty());
            // The window records after applying live SOCD, not before.
            if (tape->output)
                record_input(true);
        };
    }

    const bool sync_rtc = atomiswave && cfg.window_mode && !cfg.rtc_seed;
    sys.spg.on_vblank_out = [this, &patches, prior_frames, sync_rtc, board = atomiswave.get(),
                             windowed = cfg.window_mode] {
        if (sync_rtc) {
            if (const auto seconds = local_rtc_seconds())
                aica_rtc->synchronize_host_time(*seconds);
        }
        patches.on_guest_vblank(sys);
        const std::uint64_t f = prior_frames + sys.spg.frames();
        tape->begin(f, replayed, replay_next, pad_ptr->state);
        if (!scripted.empty()) {
            std::uint16_t held = 0;
            for (const auto& [start, bit] : scripted)
                if (f >= start && f < start + 8)
                    held |= bit;
            tape->scripted = held != 0;
            pad_ptr->state.buttons = static_cast<std::uint16_t>(0xFFFFu & ~held);
        }
        // WindowRun supplies both coin switches before any hardware trigger.
        if (!windowed) {
            finish_input_frame(f, board);
            maple.vblank();
        }
    };

    // AICA + audio sink + RTC.
    sys.memory.map_mmio(dream::aica::Aica::kRegBase, dream::aica::Aica::kRegEnd, &aica);
#ifdef DREAM_WITH_AUDIO
    const bool want_audio = !cfg.no_audio && (cfg.audio || cfg.window_mode);
    if (want_audio) {
        if (sink.open()) {
            DREAM_LOG_INFO(Audio, "Offline output opened rate=44100 channels=2");
            std::printf("audio: playing through the default device\n");
        } else {
            DREAM_LOG_WARN(Audio, "Offline audio device unavailable");
            std::fprintf(stderr, "audio: %s\n", sink.error().c_str());
        }
    }
#else
    if (cfg.audio && !cfg.no_audio)
        std::fprintf(stderr,
                     "audio: this build has no playback (SDL3 was not found); --wav still records "
                     "the mixer's output\n");
#endif
    const bool record_wav = cfg.record_wav;
    const bool profile_arm = std::getenv("DREAM_ARM_PROFILE") != nullptr;
    aica.on_sample = [this, record_wav, profile_arm](std::int16_t l, std::int16_t r) {
        if (profile_arm)
            ++arm_pcs[aica.arm.next_pc()];
#ifdef DREAM_WITH_AUDIO
        sink.push(l, r);
#endif
        if (record_wav && pcm.size() < 44100u * 2u * 600u) {
            pcm.push_back(l);
            pcm.push_back(r);
        }
    };

    const auto unix_seconds = cfg.rtc_seed.value_or(static_cast<std::uint64_t>(std::time(nullptr)));
    const auto initial_rtc =
        static_cast<std::uint32_t>(unix_seconds) + dream::aica::Rtc::kUnixEpochOffset;
    aica_rtc = std::make_unique<dream::aica::Rtc>(rtc_seconds.value_or(initial_rtc));
    sys.memory.map_mmio(dream::aica::Rtc::kBase, dream::aica::Rtc::kEnd, aica_rtc.get());
    if (sync_rtc) {
        if (const auto seconds = local_rtc_seconds())
            aica_rtc->synchronize_host_time(*seconds);
    } else {
        rtc_tick = sys.sched.add("rtc", [this](std::uint64_t, std::uint64_t) {
            aica_rtc->tick();
            sys.sched.request(rtc_tick, 200'000'000ull);
        });
        sys.sched.request(rtc_tick, 200'000'000ull);
    }

    return true;
}

void BootMachine::finish_input_frame(std::uint64_t frame, aw::Machine* board, bool coin1,
                                     bool coin2) {
    if (board) {
        board->set_coin(0, coin1 || (pad_ptr->state.buttons & maple::kD) == 0);
        board->set_coin(1, coin2);
    }
    if (tape->output) {
        tape->frame = frame;
        tape->coin = coin1;
        record_input(false);
    }
}

void BootMachine::restore_input_frame(std::uint64_t prior_frames) {
    // SPG increments its counter at the end of line zero. A slot can be
    // restored in that short interval before the following Out.
    const auto& spg = sys.spg;
    const auto out = (spg.spg_vblank_int >> 16) & 0x3FFu;
    auto frame = spg.frames();
    if (frame && (out == 0 || spg.scanline() < out))
        --frame;
    tape->frame = prior_frames + frame;
    tape->unchanged = 0;
    tape->scripted = false;
    for (const auto& [start, bit] : scripted)
        if (bit && tape->frame >= start && tape->frame - start < 8)
            tape->scripted = true;
}

void BootMachine::record_input(bool list) {
    tape->record(pad_ptr->state, list, last_recorded, recorded,
                 [this](std::uint64_t frame, const Pad& p, bool read) {
                     std::fprintf(tape->output, "%llu %04x %u %u %u %u %u %u%s\n",
                                  static_cast<unsigned long long>(frame), p.buttons, p.rtrigger,
                                  p.ltrigger, p.joy_x, p.joy_y, p.joy2_x, p.joy2_y,
                                  read ? " M" : "");
                 });
}

void BootMachine::finish_recording(const std::string& recording_path) {
#ifdef DREAM_WITH_AUDIO
    if (sink.is_open()) {
        sink.flush();
        DREAM_LOG_INFO(Audio, "Offline samples=%llu dropped=%llu underflows=%llu",
                       static_cast<unsigned long long>(sink.pushed),
                       static_cast<unsigned long long>(sink.dropped),
                       static_cast<unsigned long long>(sink.underflow_requests()));
        std::printf("audio: %llu samples played in %llu blocks, %llu dropped, %u still queued\n",
                    static_cast<unsigned long long>(sink.pushed),
                    static_cast<unsigned long long>(sink.blocks),
                    static_cast<unsigned long long>(sink.dropped), sink.queued_samples());
    }
#endif
    if (tape->output) {
        tape->close();
        std::printf("input: recorded %llu controller rows over %llu frames to %s\n",
                    static_cast<unsigned long long>(recorded),
                    static_cast<unsigned long long>(sys.spg.frames()), recording_path.c_str());
    }
}

}  // namespace dream::boot
