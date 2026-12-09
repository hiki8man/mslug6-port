#include "runtime/boot/boot_diagnostics.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <utility>
#if defined(__APPLE__) || defined(__linux__)
#include <execinfo.h>
#endif

#include "runtime/boot/boot_cli.h"

namespace dream::boot {

void print_guest_backtrace() {
#if defined(__APPLE__) || defined(__linux__)
    void* frames[64];
    const int n = ::backtrace(frames, 64);
    char** names = ::backtrace_symbols(frames, n);
    if (!names)
        return;
    std::fprintf(stderr, "  guest call chain (innermost first):\n");
    unsigned shown = 0;
    for (int i = 0; i < n && shown < 12; ++i) {
        const char* fn = std::strstr(names[i], "fn_0c");
        if (!fn)
            fn = std::strstr(names[i], "fn_8c");
        if (!fn)
            continue;
        char addr[16] = {};
        std::snprintf(addr, sizeof addr, "%.11s", fn);
        std::fprintf(stderr, "    %s\n", addr);
        ++shown;
    }
    if (shown == 0)
        std::fprintf(stderr,
                     "    (no emitted frames on the stack; the fault is in the runtime "
                     "or in interpreted code)\n");
    std::free(names);
#else
    std::fprintf(stderr, "  guest call chain: not available on this platform\n");
#endif
}

std::string report_text(dream::System& sys, dream::hle::Bios& bios, const dream::pvr::Core& pvr,
                        const char* stop, double host_seconds, const std::vector<char>& image,
                        std::uint32_t image_base, const dream::maple::Bus& maple,
                        const dream::aw::Pad* pad_ptr, const dream::maple::MemoryCard* card_ptr,
                        const dream::aica::Aica& aica, const dream::holly::G2Dma& g2,
                        const dream::holly::SysBlock& sb, const dream::sh4::Dmac& dmac) {
    std::string s;
    char buf[512];
    const double guest_s = static_cast<double>(sys.ctx.cycles) / 200e6;
    std::snprintf(buf, sizeof buf,
                  "stop: %s\nguest: %.3f s (%llu cycles), %llu frames, pc 0x%08x\nhost: %.2f s "
                  "(%.1fx real time)\n",
                  stop, guest_s, static_cast<unsigned long long>(sys.ctx.cycles),
                  static_cast<unsigned long long>(sys.spg.frames()), sys.ctx.pc, host_seconds,
                  host_seconds > 0 ? guest_s / host_seconds : 0.0);
    s += buf;
    std::snprintf(buf, sizeof buf, "interrupts delivered: %llu (max nesting %u), traps: %llu\n",
                  static_cast<unsigned long long>(sys.interrupts_delivered), sys.max_nesting,
                  static_cast<unsigned long long>(sys.traps_taken));
    s += buf;
    std::snprintf(buf, sizeof buf, "task-switching RTEs: %llu\n",
                  static_cast<unsigned long long>(sys.task_switch_rtes));
    s += buf;
    for (const auto& sw : sys.first_switches) {
        std::snprintf(buf, sizeof buf, "  rte from pc 0x%08x sp 0x%08x -> pc 0x%08x sp 0x%08x\n",
                      sw[0], sw[1], sw[2], sw[3]);
        s += buf;
    }
    s += "syscalls:";
    for (const auto& [k, v] : bios.counts) {
        std::snprintf(buf, sizeof buf, " %s=%llu", k.c_str(), static_cast<unsigned long long>(v));
        s += buf;
    }
    std::snprintf(buf, sizeof buf, "\nGD-ROM sectors read: %llu\n",
                  static_cast<unsigned long long>(bios.sectors_read));
    s += buf;
    std::snprintf(
        buf, sizeof buf,
        "PVR: %llu TA chunks, %llu list inits, %llu renders (%llu done), %llu frame swaps, "
        "%llu texture words, %llu yuv words\n",
        static_cast<unsigned long long>(pvr.ta.chunks),
        static_cast<unsigned long long>(pvr.list_inits),
        static_cast<unsigned long long>(pvr.renders),
        static_cast<unsigned long long>(pvr.renders_done),
        static_cast<unsigned long long>(pvr.frame_swaps),
        static_cast<unsigned long long>(pvr.texture_words),
        static_cast<unsigned long long>(pvr.yuv_words));
    s += buf;
    static const char* names[5] = {"opaque", "opaque-mod", "translucent", "translucent-mod",
                                   "punch-through"};
    for (unsigned i = 0; i < 5; ++i) {
        const auto& l = pvr.ta.lists[i];
        if (l.chunks == 0 && l.ends == 0)
            continue;
        std::snprintf(buf, sizeof buf,
                      "  %s: %u polygons, %u sprites, %u modvols, %u vertices, %u ends\n", names[i],
                      l.polygons, l.sprites, l.modvols, l.vertices, l.ends);
        s += buf;
    }
    if (card_ptr) {
        std::snprintf(buf, sizeof buf,
                      "memory card: %llu block reads, %llu block writes, %llu media-info reads, "
                      "%llu screen writes\n",
                      static_cast<unsigned long long>(card_ptr->block_reads),
                      static_cast<unsigned long long>(card_ptr->block_writes),
                      static_cast<unsigned long long>(card_ptr->media_info_reads),
                      static_cast<unsigned long long>(card_ptr->screen_writes));
        s += buf;
    }
    {
        s += "maple frames by recipient:";
        for (unsigned i = 0; i < 256; ++i)
            if (maple.frames_by_recipient[i]) {
                std::snprintf(buf, sizeof buf, " %02x:%llu", i,
                              static_cast<unsigned long long>(maple.frames_by_recipient[i]));
                s += buf;
            }
        s += "\nmaple frames by command:";
        for (unsigned i = 0; i < 256; ++i)
            if (maple.frames_by_command[i]) {
                std::snprintf(buf, sizeof buf, " %02x:%llu", i,
                              static_cast<unsigned long long>(maple.frames_by_command[i]));
                s += buf;
            }
        s += "\n";
    }
    std::snprintf(buf, sizeof buf,
                  "maple: %llu transfers, %llu frames, %llu to empty ports, %llu pad polls\n",
                  static_cast<unsigned long long>(maple.transfers),
                  static_cast<unsigned long long>(maple.frames),
                  static_cast<unsigned long long>(maple.no_device),
                  static_cast<unsigned long long>(pad_ptr->condition_reads));
    s += buf;
    std::snprintf(buf, sizeof buf,
                  "ch2 DMA: %llu transfers (%llu TA bytes, %llu texture bytes, %llu refused), "
                  "%llu sort-DMA starts, %llu manual DMAC transfers\n",
                  static_cast<unsigned long long>(sb.ch2_transfers),
                  static_cast<unsigned long long>(sb.ch2_ta_bytes),
                  static_cast<unsigned long long>(sb.ch2_texture_bytes),
                  static_cast<unsigned long long>(sb.ch2_errors),
                  static_cast<unsigned long long>(sb.sort_dma_starts),
                  static_cast<unsigned long long>(dmac.manual_transfers));
    s += buf;
    if (sys.memory.sq_tlb_flushes || sys.memory.sq_tlb_misses ||
        sys.memory.utlb().associative_writes) {
        std::snprintf(buf, sizeof buf,
                      "store queues through the UTLB: %llu bursts, %llu misses (QACR used), "
                      "%llu associative UTLB writes ignored\n",
                      static_cast<unsigned long long>(sys.memory.sq_tlb_flushes),
                      static_cast<unsigned long long>(sys.memory.sq_tlb_misses),
                      static_cast<unsigned long long>(sys.memory.utlb().associative_writes));
        s += buf;
    }
    if (sb.ch2_errors) {
        for (const auto* r : {&sb.first_refused, &sb.last_refused}) {
            std::snprintf(buf, sizeof buf,
                          "  %s refused: DMAOR 0x%08x SAR2 0x%08x C2DSTAT 0x%08x C2DLEN 0x%x\n",
                          r == &sb.first_refused ? "first" : "last", r->dmaor, r->src, r->dst,
                          r->len);
            s += buf;
        }
    }
    {
        const std::uint8_t* ram = sys.memory.ram();
        const std::uint32_t off = image_base & (dream::mem::DcMemory::kRamSize - 1);
        std::vector<std::pair<std::uint32_t, std::uint32_t>> ranges;
        for (std::size_t i = 0; i < image.size(); ++i) {
            if (ram[off + i] == static_cast<std::uint8_t>(image[i]))
                continue;
            if (!ranges.empty() && ranges.back().second + 8 >= i)
                ranges.back().second = static_cast<std::uint32_t>(i);
            else
                ranges.push_back({static_cast<std::uint32_t>(i), static_cast<std::uint32_t>(i)});
        }
        std::snprintf(buf, sizeof buf, "image bytes changed in RAM: %zu range(s)\n", ranges.size());
        s += buf;
        for (std::size_t k = 0; k < ranges.size() && k < 24; ++k) {
            std::snprintf(buf, sizeof buf, "  0x%08x..0x%08x (%u bytes)\n",
                          image_base + ranges[k].first, image_base + ranges[k].second + 1,
                          ranges[k].second - ranges[k].first + 1);
            s += buf;
        }
    }
    std::snprintf(
        buf, sizeof buf, "G2 DMA: %llu transfers (%llu bytes, %llu to sound RAM), %llu refused\n",
        static_cast<unsigned long long>(g2.transfers), static_cast<unsigned long long>(g2.bytes),
        static_cast<unsigned long long>(g2.to_aica_ram),
        static_cast<unsigned long long>(g2.refused));
    s += buf;
    std::snprintf(
        buf, sizeof buf,
        "AICA: arm7 %s at pc 0x%08x, %llu samples, %llu ARM instructions, %llu FIQs, "
        "%llu SWIs, %llu undefined, %llu timer irqs, %llu SH-4 irq raises, %llu channel "
        "writes, %llu dsp writes; mixer: %llu key-ons, %u channels active, %llu of %llu "
        "samples non-zero, dsp %s; SCPU sh4->arm %llu, arm->sh4 %llu; reg writes sh4 %llu "
        "arm %llu\n",
        aica.arm.enabled() ? "running" : "held", aica.arm.next_pc(),
        static_cast<unsigned long long>(aica.samples),
        static_cast<unsigned long long>(aica.arm.instructions),
        static_cast<unsigned long long>(aica.arm.fiqs),
        static_cast<unsigned long long>(aica.arm.swis),
        static_cast<unsigned long long>(aica.arm.undefined_ops),
        static_cast<unsigned long long>(aica.timer_irqs),
        static_cast<unsigned long long>(aica.sh4_irq_raises),
        static_cast<unsigned long long>(aica.channel_writes),
        static_cast<unsigned long long>(aica.dsp_writes),
        static_cast<unsigned long long>(aica.mixer.key_ons), aica.mixer.active_channels(),
        static_cast<unsigned long long>(aica.mixer.nonzero_samples),
        static_cast<unsigned long long>(aica.mixer.samples),
        aica.mixer.dsp_running() ? "running" : "stopped",
        static_cast<unsigned long long>(aica.scpu_to_arm),
        static_cast<unsigned long long>(aica.scpu_to_sh4),
        static_cast<unsigned long long>(aica.sh4_side_reg_writes),
        static_cast<unsigned long long>(aica.arm_side_reg_writes));
    s += buf;
    std::snprintf(
        buf, sizeof buf,
        "holly: ISTNRM %08x ISTEXT %08x IML2NRM %08x IML4NRM %08x IML6NRM %08x IML2EXT %08x "
        "IML4EXT %08x IML6EXT %08x; GD-ROM DMA irq %s\n",
        sys.memory.read32(0xA05F6900u), sys.memory.read32(0xA05F6904u),
        sys.memory.read32(0xA05F6910u), sys.memory.read32(0xA05F6920u),
        sys.memory.read32(0xA05F6930u), sys.memory.read32(0xA05F6914u),
        sys.memory.read32(0xA05F6924u), sys.memory.read32(0xA05F6934u),
        sys.holly.raised(dream::holly::Irq::GdromDma) ? "raised" : "clear");
    s += buf;
    std::snprintf(buf, sizeof buf, "untranslated call targets: %llu\n",
                  static_cast<unsigned long long>(sys.untranslated.total()));
    s += buf;
    s += sys.untranslated.format();
    for (const auto& [target, from] : sys.untranslated_sites) {
        std::snprintf(buf, sizeof buf, "  0x%08x called from 0x%08x\n", target, from);
        s += buf;
    }
    for (const auto& rec : sys.untranslated.records()) {
        const std::uint32_t phys = rec.addr & 0x1FFFFFFFu;
        if ((phys & 0x1C000000u) != 0x0C000000u)
            continue;
        const std::uint8_t* ram = sys.memory.ram() + (phys & (dream::mem::DcMemory::kRamSize - 1));
        std::size_t best_len = 0, best_off = 0;
        for (std::size_t off = 0; off + 32 <= image.size(); off += 2) {
            if (std::memcmp(image.data() + off, ram, 32) != 0)
                continue;
            std::size_t len = 32;
            while (off + len < image.size() &&
                   ram + len < sys.memory.ram() + dream::mem::DcMemory::kRamSize &&
                   image[off + len] == static_cast<char>(ram[len]))
                ++len;
            if (len > best_len) {
                best_len = len;
                best_off = off;
            }
        }
        if (best_len) {
            const auto found_at = static_cast<std::uint32_t>(image_base + best_off);
            if (found_at == rec.addr)
                std::snprintf(buf, sizeof buf,
                              "  0x%08x: in the image, %zu bytes of it, but discovery never "
                              "reached it (add to [functions] extra)\n",
                              rec.addr, best_len);
            else
                std::snprintf(buf, sizeof buf,
                              "  0x%08x: bytes match the image at 0x%08x for %zu bytes (relocation "
                              "source = 0x%08x, dest = 0x%08x)\n",
                              rec.addr, found_at, best_len, found_at, rec.addr);
            s += buf;
        }
    }
    std::snprintf(buf, sizeof buf, "unmapped memory accesses: %llu\n",
                  static_cast<unsigned long long>(sys.memory.faults().total()));
    s += buf;
    s += sys.memory.faults().format();
    return s;
}

std::string suggest_entries(dream::System& sys, std::uint32_t image_base, std::size_t image_size,
                            const std::vector<std::uint32_t>& known) {
    std::vector<std::pair<std::uint32_t, std::uint64_t>> misses;
    for (const auto& rec : sys.untranslated.records()) {
        const std::uint32_t link = (rec.addr & 0x1FFFFFFFu) | 0x0C000000u;
        if (link < image_base || link >= image_base + image_size)
            continue;
        bool already = false;
        for (std::uint32_t e : known)
            already = already || ((e & 0x1FFFFFFFu) | 0x0C000000u) == link;
        if (!already)
            misses.push_back({link, rec.count});
    }
    if (misses.empty())
        return {};
    std::sort(misses.begin(), misses.end());
    std::string s =
        "# Call targets this run reached that the translator had not found. Paste into the game's\n"
        "# TOML, rebuild, and run again: each one seeds discovery, which usually finds more than\n"
        "# the one function. Addresses are in link space, which is what [functions] expects.\n"
        "[functions]\n";
    char buf[160];
    for (std::size_t i = 0; i < misses.size(); ++i) {
        const char* lead = i == 0 ? "extra = [" : "         ";
        const char* tail = i + 1 == misses.size() ? "]" : ",";
        std::snprintf(buf, sizeof buf, "%s0x%08X%s  # called %llu time%s\n", lead, misses[i].first,
                      tail, static_cast<unsigned long long>(misses[i].second),
                      misses[i].second == 1 ? "" : "s");
        s += buf;
    }
    return s;
}

std::string suggest_relocations(dream::System& sys, const std::vector<char>& image,
                                std::uint32_t image_base, std::uint32_t load_address,
                                const std::vector<std::uint8_t>& ipbin,
                                const std::vector<dream::translator::Relocation>& known) {
    std::string s;
    const std::uint8_t* ram = sys.memory.ram();
    std::unordered_map<std::uint64_t, std::vector<std::uint32_t>> index;
    auto key = [](const void* p) {
        std::uint64_t a, b;
        std::memcpy(&a, p, 8);
        std::memcpy(&b, static_cast<const char*>(p) + 8, 8);
        return a * 0x9E3779B97F4A7C15ull ^ (b + 0x632BE59BD9B4E019ull);
    };
    for (std::size_t off = 0; off + 16 <= image.size(); off += 4) {
        bool uniform = true;
        for (std::size_t k = 4; k < 16 && uniform; k += 4)
            uniform = std::memcmp(image.data() + off, image.data() + off + k, 4) == 0;
        if (uniform)
            continue;
        index[key(image.data() + off)].push_back(static_cast<std::uint32_t>(off));
    }
    const std::uint32_t lo = 0, hi = std::min<std::uint32_t>(load_address & 0xFFFFFFu, 0x10000u);
    std::uint32_t a = lo;
    char buf[512];
    while (a + 16 <= hi) {
        auto it = index.find(key(ram + a));
        std::size_t best_len = 0, best_off = 0;
        if (it != index.end()) {
            for (std::uint32_t off : it->second) {
                std::size_t len = 0;
                while (a + len < hi && off + len < image.size() &&
                       ram[a + len] == static_cast<std::uint8_t>(image[off + len]))
                    ++len;
                if (len > best_len) {
                    best_len = len;
                    best_off = off;
                }
            }
        }
        const bool still_ipbin = a >= 0x8000 && a + best_len <= 0x8000 + ipbin.size() && best_len &&
                                 std::memcmp(ram + a, ipbin.data() + (a - 0x8000), best_len) == 0;
        const std::uint32_t dest_addr = 0x8C000000u + a;
        bool described = false;
        for (const auto& k : known)
            described = described || (dest_addr >= k.dest && dest_addr < k.dest + k.size);
        if (best_len >= 48 && !still_ipbin && !described) {
            std::snprintf(buf, sizeof buf,
                          "  [[relocations]]  # RAM 0x%08x reproduces image 0x%08x for %zu bytes\n "
                          " source = 0x%08X\n  size = 0x%zX\n  dest = 0x%08X\n",
                          0x8C000000u + a, static_cast<std::uint32_t>(image_base + best_off),
                          best_len, static_cast<std::uint32_t>(image_base + best_off),
                          (best_len + 3) & ~std::size_t{3}, 0x8C000000u + a);
            s += buf;
            a += static_cast<std::uint32_t>(best_len & ~std::size_t{3});
        } else {
            a += 4;
        }
    }
    return s;
}

void write_wav_file(const std::string& path, const std::vector<std::int16_t>& pcm) {
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f)
        return;
    const std::uint32_t data_bytes = static_cast<std::uint32_t>(pcm.size() * 2);
    auto put32 = [&](std::uint32_t v) {
        const unsigned char b[4] = {
            static_cast<unsigned char>(v), static_cast<unsigned char>(v >> 8),
            static_cast<unsigned char>(v >> 16), static_cast<unsigned char>(v >> 24)};
        std::fwrite(b, 1, 4, f);
    };
    auto put16 = [&](std::uint32_t v) {
        const unsigned char b[2] = {static_cast<unsigned char>(v),
                                    static_cast<unsigned char>(v >> 8)};
        std::fwrite(b, 1, 2, f);
    };
    std::fwrite("RIFF", 1, 4, f);
    put32(36 + data_bytes);
    std::fwrite("WAVEfmt ", 1, 8, f);
    put32(16);
    put16(1);      // PCM
    put16(2);      // stereo
    put32(44100);  // rate
    put32(44100 * 4);
    put16(4);
    put16(16);
    std::fwrite("data", 1, 4, f);
    put32(data_bytes);
    for (std::int16_t v : pcm) put16(static_cast<std::uint16_t>(v));
    std::fclose(f);
    std::printf("wrote %s: %zu frames (%.1f s)\n", path.c_str(), pcm.size() / 2,
                static_cast<double>(pcm.size() / 2) / 44100.0);
}

void write_end_of_run_outputs(
    const char* argv0, const BootOptions& opt, const dream::translator::GameConfig& cfg,
    dream::System& sys, dream::hle::Bios& bios, const dream::pvr::Core& pvr, const char* stop,
    double host_s, const std::vector<char>& bytes, const std::vector<std::uint8_t>& ipbin,
    const dream::maple::Bus& maple, const dream::aw::Pad* pad_ptr,
    const dream::maple::MemoryCard* card_ptr, const dream::aica::Aica& aica,
    const dream::holly::G2Dma& g2, const dream::holly::SysBlock& sysblock,
    const dream::sh4::Dmac& dmac, const SerialCapture& scif,
    const std::unordered_map<std::uint32_t, std::uint64_t>& arm_pcs,
    const std::vector<std::int16_t>& pcm, const std::vector<CpuSample>& samples) {
    if (!opt.dump_vram.empty()) {
        if (FILE* f = std::fopen(opt.dump_vram.c_str(), "wb")) {
            std::fwrite(sys.memory.vram(), 1, dream::mem::DcMemory::kVramSize, f);
            std::fclose(f);
            std::printf("wrote %s: %u bytes of video memory\n", opt.dump_vram.c_str(),
                        dream::mem::DcMemory::kVramSize);
        }
        const std::string regs_path = opt.dump_vram + ".regs";
        if (FILE* f = std::fopen(regs_path.c_str(), "wb")) {
            for (std::uint32_t off = 0; off < 0x2000; off += 4) {
                const std::uint32_t w = pvr.reg(off);
                std::fwrite(&w, 4, 1, f);
            }
            std::fclose(f);
        }
    }
    if (!opt.dump_aram.empty()) {
        if (FILE* f = std::fopen(opt.dump_aram.c_str(), "wb")) {
            std::fwrite(sys.memory.aram(), 1, dream::mem::DcMemory::kAramSize, f);
            std::fclose(f);
        }
    }
    {
        std::vector<std::pair<std::uint64_t, std::uint32_t>> top;
        for (const auto& [pc, n] : arm_pcs) top.push_back({n, pc});
        std::sort(top.rbegin(), top.rend());
        std::printf("ARM7 pc histogram (per sample tick):");
        for (std::size_t i = 0; i < top.size() && i < 12; ++i)
            std::printf(" %08x:%llu", top[i].second, static_cast<unsigned long long>(top[i].first));
        std::printf("\n");
    }
    if (!opt.wav.empty())
        write_wav_file(opt.wav, pcm);

    const std::string text = report_text(sys, bios, pvr, stop, host_s, bytes, cfg.link_address,
                                         maple, pad_ptr, card_ptr, aica, g2, sysblock, dmac);
    std::fputs(text.c_str(), stdout);
    {
        const std::string rel = suggest_relocations(sys, bytes, cfg.link_address, cfg.load_address,
                                                    ipbin, cfg.relocations);
        if (!rel.empty())
            std::printf(
                "run-time copies of image code below the load address (candidate relocations):\n%s",
                rel.c_str());
        const std::string entries =
            suggest_entries(sys, cfg.link_address, bytes.size(), cfg.extra_functions);
        if (!opt.suggest_config.empty()) {
            if (FILE* f = std::fopen(opt.suggest_config.c_str(), "wb")) {
                std::fprintf(f, "# Suggested by %s from a run that stopped: %s.\n", argv0, stop);
                if (entries.empty() && rel.empty())
                    std::fprintf(f,
                                 "# Nothing to add: every call target this run reached was "
                                 "already translated.\n");
                if (!entries.empty())
                    std::fputs(entries.c_str(), f);
                if (!rel.empty()) {
                    std::fprintf(f,
                                 "\n# Regions the program copied out of the image and ran from "
                                 "somewhere else.\n");
                    std::fputs(rel.c_str(), f);
                }
                std::fclose(f);
                std::printf("wrote %s: %s\n", opt.suggest_config.c_str(),
                            entries.empty() && rel.empty()
                                ? "nothing to add"
                                : "config to paste into the game's TOML, then rebuild");
            } else {
                std::fprintf(stderr, "cannot write %s\n", opt.suggest_config.c_str());
            }
        } else if (!entries.empty()) {
            std::printf(
                "call targets discovery never reached (--suggest-config FILE writes this "
                "as TOML):\n%s",
                entries.c_str());
        }
    }
    if (!opt.flash_dump.empty()) {
        std::ofstream o(opt.flash_dump, std::ios::binary);
        o.write(reinterpret_cast<const char*>(sys.memory.flash()), dream::hle::Flash::kSize);
    }
    if (!opt.dump.empty()) {
        const auto colon = opt.dump.find(':');
        const std::uint32_t da =
            static_cast<std::uint32_t>(std::strtoul(opt.dump.substr(0, colon).c_str(), nullptr, 0));
        const std::uint32_t dl = static_cast<std::uint32_t>(
            std::strtoul(opt.dump.substr(colon + 1).c_str(), nullptr, 0));
        for (std::uint32_t i = 0; i < dl; i += 16) {
            std::printf("%08x:", da + i);
            for (std::uint32_t j = 0; j < 16 && i + j < dl; j += 4)
                std::printf(" %08x", sys.memory.read32(da + i + j));
            std::printf("\n");
        }
    }
    if (!scif.transmitted.empty())
        std::printf("serial output (%zu bytes):\n%s\n", scif.transmitted.size(),
                    scif.transmitted.c_str());
    if (!opt.sample_file.empty()) {
        std::ofstream o(opt.sample_file);
        for (const auto& smp : samples) {
            char line[128];
            std::snprintf(line, sizeof line, "%llu %08x %08x %08x %08x %08x\n",
                          static_cast<unsigned long long>(smp.cycles), smp.pc, smp.r15, smp.r10,
                          smp.sr, smp.pr);
            o << line;
        }
    }
    if (!samples.empty() && opt.sample_file.empty()) {
        std::printf("samples (first 40):\n");
        for (std::size_t i = 0; i < std::min<std::size_t>(samples.size(), 40); ++i)
            std::printf("  %12llu pc %08x r15 %08x r10 %08x sr %08x pr %08x\n",
                        static_cast<unsigned long long>(samples[i].cycles), samples[i].pc,
                        samples[i].r15, samples[i].r10, samples[i].sr, samples[i].pr);
        std::printf("samples (last %zu):\n", std::min<std::size_t>(samples.size(), 24));
        for (std::size_t i = samples.size() > 24 ? samples.size() - 24 : 0; i < samples.size(); ++i)
            std::printf("  %12llu pc %08x r15 %08x r10 %08x sr %08x pr %08x\n",
                        static_cast<unsigned long long>(samples[i].cycles), samples[i].pc,
                        samples[i].r15, samples[i].r10, samples[i].sr, samples[i].pr);
    }
    if (!opt.report.empty()) {
        std::ofstream o(opt.report);
        o << text;
    }
}

}  // namespace dream::boot
