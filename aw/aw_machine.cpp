#include "aw/aw_machine.h"

#include <cstdio>

#include "dream/runtime/system.h"

namespace dream::aw {

std::unique_ptr<Machine> Machine::create(System& sys, const translator::AtomiswaveConfig& cfg,
                                         std::string& error) {
    std::unique_ptr<Machine> m(new Machine);
    m->sys_ = &sys;

    m->cart_ = std::make_unique<CartImage>();
    if (!m->cart_->load(cfg.cart_dir, error))
        return nullptr;

    m->rom_ = std::make_unique<RomBoard>(*m->cart_, cfg.key);
    m->g1_ = std::make_unique<G1Dma>(sys.sched, sys.holly, sys.memory, *m->rom_);
    m->board_ = std::make_unique<Board>();

    m->flash_ = std::make_unique<Flash>();
    if (cfg.flash_path) {
        if (!m->flash_->load(*cfg.flash_path, error))
            return nullptr;
        m->flash_path_ = cfg.flash_path;
    }

    // 0x00000000..0x0001FFFF is the BIOS flash (the BIOS ROM window); the uncached mirror at
    // 0xA0000000 resolves to the same physical range, so mapping the physical window covers both.
    sys.memory.map_mmio(RomBoard::kBase, RomBoard::kEnd, m->rom_.get());
    sys.memory.map_mmio(G1Dma::kBase, G1Dma::kEnd, m->g1_.get());
    sys.memory.map_mmio(Flash::kBase, Flash::kBase + Flash::kSize, m->flash_.get());
    sys.memory.map_mmio(Board::kBase, Board::kEnd, m->board_.get());
    m->g2ext_ = std::make_unique<mem::NullRegion>();
    sys.memory.map_mmio(0x01000000u, 0x02000000u, m->g2ext_.get());
    // The Atomiswave's battery-backed SRAM (MAME maps 0x00200000..0x0021ffff as RAM). Cart titles
    // keep task contexts and their file-system cache here; the runtime's default map would answer it
    // from the console-flash mirror instead.
    m->sram_ = std::make_unique<Sram>();  // byte-accurate RAM

    sys.memory.map_mmio(0x00200000u, 0x00220000u, m->sram_.get());

    std::printf("atomiswave: cart %s (EPR %u KB + 4 MPR banks), board key 0x%02x, MPR offset 0x%08x\n",
                cfg.cart_dir.string().c_str(), 8u * 1024u, cfg.key, m->rom_->mpr_offset());
    return m;
}

Machine::~Machine() {
    if (flash_ && flash_path_)
        flash_->save(*flash_path_);
}

void Machine::report() const {
    const G1Dma::Stats& d = g1_->stats();
    const Flash::Stats& f = flash_->stats();
    std::printf(
        "atomiswave: %llu cart DMAs (%llu bytes, %llu zero-filled), flash: %llu programs, "
        "%llu sector erases, %llu chip erases (%llu reads: %llu lo/%llu hi, %llu writes), %llu GDST reads (%llu busy)\n",
        static_cast<unsigned long long>(d.transfers), static_cast<unsigned long long>(d.bytes),
        static_cast<unsigned long long>(d.zero_filled),
        static_cast<unsigned long long>(f.programs),
        static_cast<unsigned long long>(f.sector_erases),
        static_cast<unsigned long long>(f.chip_erases),
        static_cast<unsigned long long>(f.reads), static_cast<unsigned long long>(f.reads_lo),
        static_cast<unsigned long long>(f.reads_hi), static_cast<unsigned long long>(f.writes),
        static_cast<unsigned long long>(d.gdst_reads),
        static_cast<unsigned long long>(d.gdst_busy));
    if (sram_) {
        unsigned n = 0;
        const Sram::Access* ring = sram_->recent(n);
        std::printf("atomiswave SRAM tail:");
        for (unsigned i = 0; i < n; ++i) {
            const Sram::Access& a = ring[(sram_->ring_next() + i) % n];
            std::printf(" %s%05x/%u=%08x", a.write ? "w" : "r", a.addr, a.size, a.value);
        }
        std::printf("\n");
        std::printf("atomiswave SRAM: %llu reads, %llu writes\n",
                    static_cast<unsigned long long>(sram_->reads()),
                    static_cast<unsigned long long>(sram_->writes()));
    }
}

}  // namespace dream::aw













