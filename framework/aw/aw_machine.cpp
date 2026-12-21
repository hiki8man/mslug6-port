#include "aw/aw_machine.h"

#include <chrono>
#include <cstdio>
#include <fstream>

#include "dream/runtime/system.h"

namespace dream::aw {

namespace {
std::filesystem::path sram_path(std::filesystem::path flash_path) {
    flash_path += ".sram.bin";
    return flash_path;
}

std::filesystem::path nvram_input_path(const std::filesystem::path& path) {
    const auto dir = path.parent_path();
    if (dir.filename() != "nvram")
        return path;

    std::error_code ec;
    if (std::filesystem::exists(path, ec) || ec)
        return path;

    // Import older images at boot and persist them to the configured path.
    return dir.parent_path() / "save" / path.filename();
}

std::string path_for_log(const std::filesystem::path& path) {
    const auto utf8 = path.u8string();
    return {utf8.begin(), utf8.end()};
}
}  // namespace

bool Sram::load(const std::filesystem::path& path, std::string& error) {
    std::error_code ec;
    if (!std::filesystem::exists(path, ec) && !ec)
        return true;  // first boot uses zero-filled SRAM

    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file || file.tellg() != kSize) {
        error = "SRAM: cannot open " + path_for_log(path) + " as a " + std::to_string(kSize) +
                "-byte image";
        return false;
    }
    file.seekg(0);
    if (!file.read(reinterpret_cast<char*>(bytes_.boot_image().data()), kSize)) {
        error = "SRAM: could not read " + path_for_log(path);
        return false;
    }
    return true;
}

bool Sram::save(const std::filesystem::path& path) const {
    std::error_code ec;
    if (path.has_parent_path())
        std::filesystem::create_directories(path.parent_path(), ec);
    if (ec)
        return false;

    auto temporary = path;
    temporary += "." +
                 std::to_string(std::chrono::system_clock::now().time_since_epoch().count()) +
                 ".tmp";
    std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
    file.write(reinterpret_cast<const char*>(bytes_.persistent().data()), kSize);
    file.close();
    if (file) {
        std::filesystem::rename(temporary, path, ec);
        if (!ec)
            return true;
    }
    std::filesystem::remove(temporary, ec);
    return false;
}

std::unique_ptr<Machine> Machine::create(System& sys, const std::filesystem::path& cart_dir,
                                         const std::optional<std::filesystem::path>& flash_path,
                                         std::uint8_t key, std::span<const CartChip> chips,
                                         std::string& error, CartRegion region) {
    std::unique_ptr<Machine> m(new Machine);
    m->key_ = key;

    m->cart_ = std::make_unique<CartImage>();
    if (!m->cart_->load(cart_dir, chips, error, region))
        return nullptr;

    m->flash_ = std::make_unique<Flash>();
    m->sram_ = std::make_unique<Sram>();
    if (flash_path) {
        if (!m->flash_->load(nvram_input_path(*flash_path), error) ||
            !m->sram_->load(nvram_input_path(sram_path(*flash_path)), error))
            return nullptr;
        m->flash_path_ = flash_path;
    }

    m->attach(sys);
    std::printf("atomiswave: cart %s (%zu ROM chips), board key 0x%02x, MPR offset 0x%08x\n",
                path_for_log(cart_dir).c_str(), chips.size(), key, m->rom_->mpr_offset());
    return m;
}

void Machine::attach(System& sys) {
    g1_.reset();
    rom_ = std::make_unique<RomBoard>(*cart_, key_);
    g1_ = std::make_unique<G1Dma>(sys.sched, sys.holly, sys.memory, *rom_);
    board_ = std::make_unique<Board>();
    g2ext_ = std::make_unique<mem::NullRegion>();
    flash_->begin_boot();
    sram_->begin_boot();

    // 0x00000000..0x0001FFFF is the BIOS flash (the BIOS ROM window); the uncached mirror at
    // 0xA0000000 resolves to the same physical range, so mapping the physical window covers both.
    sys.memory.map_mmio(RomBoard::kBase, RomBoard::kEnd, rom_.get());
    sys.memory.map_mmio(G1Dma::kBase, G1Dma::kEnd, g1_.get());
    sys.memory.map_mmio(Flash::kBase, Flash::kBase + Flash::kSize, flash_.get());
    sys.memory.map_mmio(Board::kBase, Board::kEnd, board_.get());
    sys.memory.map_mmio(0x01000000u, 0x02000000u, g2ext_.get());
    // The Atomiswave's battery-backed SRAM (MAME maps 0x00200000..0x0021ffff as RAM). Cart titles
    // keep task contexts and their file-system cache here; the runtime's default map would answer it
    // from the console-flash mirror instead.
    sys.memory.map_mmio(Sram::kBase, Sram::kBase + Sram::kSize, sram_.get());
}

void Machine::capture(Checkpoint& slot) {
    rom_->capture(slot);
    g1_->capture(slot);
    board_->capture(slot);
    flash_->capture(slot);
    sram_->capture(slot);
}

bool Machine::seed_session(std::span<const std::uint8_t> image) {
    if (flash_path_ || image.size() != Flash::kSize + Sram::kSize)
        return false;
    std::copy_n(image.begin(), Flash::kSize, flash_->data_.boot_image().begin());
    std::copy_n(image.begin() + Flash::kSize, Sram::kSize, sram_->bytes_.boot_image().begin());
    return true;
}

bool Machine::save_sram() const {
    if (!flash_path_)
        return true;
    const auto path = sram_path(*flash_path_);
    if (sram_->save(path))
        return true;
    std::fprintf(stderr, "SRAM: could not save %s\n", path_for_log(path).c_str());
    return false;
}

Machine::~Machine() {
    if (flash_path_) {
        if (!flash_->save(*flash_path_))
            std::fprintf(stderr, "flash: could not save %s\n", path_for_log(*flash_path_).c_str());
        save_sram();
    }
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
