#include "dream/translator/config/game_config.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <locale>
#include <sstream>
#include <toml.hpp>
#include <utility>

#include "dream/translator/config/candidates.h"

namespace dream::translator {
namespace {

bool get_u32(const toml::node_view<const toml::node>& n, const char* field, std::uint32_t& out,
             std::string& error, bool required) {
    if (!n) {
        if (required)
            error = std::string(field) + " is required";
        return !required;
    }
    const auto v = n.value<std::int64_t>();
    if (!v || *v < 0 || *v > 0xFFFFFFFFll) {
        error = std::string(field) + " must be an unsigned 32-bit integer";
        return false;
    }
    out = static_cast<std::uint32_t>(*v);
    return true;
}

bool get_str(const toml::node_view<const toml::node>& n, const char* field, std::string& out,
             std::string& error, bool required) {
    if (!n) {
        if (required)
            error = std::string(field) + " is required";
        return !required;
    }
    const auto v = n.value<std::string>();
    if (!v) {
        error = std::string(field) + " must be a string";
        return false;
    }
    out = *v;
    return true;
}

bool get_u32_list(const toml::node_view<const toml::node>& n, const char* field,
                  std::vector<std::uint32_t>& out, std::string& error) {
    if (!n)
        return true;
    const auto* arr = n.as_array();
    if (!arr) {
        error = std::string(field) + " must be an array of addresses";
        return false;
    }
    for (const auto& e : *arr) {
        const auto v = e.value<std::int64_t>();
        if (!v || *v < 0 || *v > 0xFFFFFFFFll) {
            error = std::string(field) + " entries must be unsigned 32-bit integers";
            return false;
        }
        out.push_back(static_cast<std::uint32_t>(*v));
    }
    return true;
}

bool get_addr_map(const toml::node_view<const toml::node>& n, const char* field,
                  std::map<std::uint32_t, std::string>& out, std::string& error) {
    if (!n)
        return true;
    const auto* tbl = n.as_table();
    if (!tbl) {
        error = std::string(field) + " must be a table of \"0xADDRESS\" = \"name\"";
        return false;
    }
    for (const auto& [k, v] : *tbl) {
        const std::string key(k.str());
        char* end = nullptr;
        const unsigned long a = std::strtoul(key.c_str(), &end, 0);
        const auto name = v.value<std::string>();
        if (!end || *end != '\0' || key.empty() || !name) {
            error =
                std::string(field) + ": key " + key + " must be an address and the value a name";
            return false;
        }
        out[static_cast<std::uint32_t>(a)] = *name;
    }
    return true;
}

// The generated manifest supplies [boot] beside the source profile. The embedded
// profile contains a copy of just that table so a package never needs the checkout.
bool apply_boot_defaults(toml::table& config, const toml::table& metadata, std::string& error) {
    const auto boot = metadata["boot"];
    if (!boot)
        return true;
    if (!boot.is_table()) {
        error = "boot must be a table";
        return false;
    }
    const auto id = config["game"]["id"].value<std::string>();
    if (!id || id->empty()) {
        error = "game.id must be a nonempty string";
        return false;
    }
    const auto title = boot["title"].value<std::string>();
    if (!title || title->empty()) {
        error = "boot.title must be a nonempty string";
        return false;
    }
    const auto entry = boot["entry"].value_exact<std::int64_t>();
    if (!entry || *entry < 0 || *entry > 0xFFFFFFFFll || (*entry & 1)) {
        error = "boot.entry must be an even unsigned 32-bit integer";
        return false;
    }
    // insert() never replaces an explicit value. Reject malformed sections and
    // numeric conversions here rather than letting them look like omissions.
    for (const auto* section : {"binary", "atomiswave"}) {
        config.insert(section, toml::table{});
        if (!config[section].is_table()) {
            error = std::string(section) + " must be a table";
            return false;
        }
    }
    auto& game = *config["game"].as_table();
    game.insert("title", *title);
    game.insert("region", "JP");
    auto& binary = *config["binary"].as_table();
    binary.insert("entry", *entry);
    if (binary["entry"].value_exact<std::int64_t>() != entry) {
        error = "binary.entry must match boot.entry";
        return false;
    }
    binary.insert("load_address", *entry);
    for (const auto* name : {"load_address", "link_address"}) {
        if (binary.contains(name) && !binary[name].is_integer()) {
            error = std::string("binary.") + name + " must be an integer";
            return false;
        }
    }
    binary.insert("path", "../local/extracted/" + *id + "_payload.bin");
    auto& board = *config["atomiswave"].as_table();
    board.insert("cart", "../local/rom");
    board.insert("flash", "../local/nvram/aw_flash.bin");
    return true;
}

bool finish(const toml::table& t, const std::filesystem::path& dir, GameConfig& c,
            std::string& error) {
    c = GameConfig{};
    c.dir = dir;
    if (!get_str(t["game"]["id"], "game.id", c.id, error, true) ||
        !get_str(t["game"]["title"], "game.title", c.title, error, true) ||
        !get_str(t["game"]["region"], "game.region", c.region, error, false) ||
        !get_str(t["game"]["product"], "game.product", c.product, error, false) ||
        !get_str(t["disc"]["sha1_1st_read"], "disc.sha1_1st_read", c.sha1_1st_read, error, false) ||
        !get_str(t["disc"]["chd_sha1"], "disc.chd_sha1", c.chd_sha1, error, false))
        return false;
    std::string disc_image;
    if (!get_str(t["disc"]["image"], "disc.image", disc_image, error, false))
        return false;
    if (!disc_image.empty())
        c.disc_image = dir / disc_image;
    for (char ch : c.id)
        if (!(std::isalnum(static_cast<unsigned char>(ch)) || ch == '_' || ch == '-')) {
            error = "game.id must be [A-Za-z0-9_-]+";
            return false;
        }
    std::string bin;
    if (!get_str(t["binary"]["path"], "binary.path", bin, error, true) ||
        !get_u32(t["binary"]["load_address"], "binary.load_address", c.load_address, error, true) ||
        !get_u32(t["binary"]["link_address"], "binary.link_address", c.link_address, error,
                 false) ||
        !get_u32(t["binary"]["entry"], "binary.entry", c.entry, error, true))
        return false;
    c.binary_path = dir / bin;
    if (!t["binary"]["link_address"])
        c.link_address = c.load_address;
    if ((c.load_address & 0x1FFFFFFFu) != (c.link_address & 0x1FFFFFFFu)) {
        error = "binary.load_address and binary.link_address must alias the same RAM";
        return false;
    }
    if (c.load_address & 1 || c.entry & 1) {
        error = "binary addresses must be even";
        return false;
    }
    if (const auto* relocs = t["relocations"].as_array()) {
        for (const auto& e : *relocs) {
            const auto* rt = e.as_table();
            if (!rt) {
                error = "relocations entries must be tables";
                return false;
            }
            Relocation r;
            const toml::table& rv = *rt;  // GCC finds node_view(const table&) ambiguous
            if (!get_u32(rv["source"], "relocations.source", r.source, error, true) ||
                !get_u32(rv["size"], "relocations.size", r.size, error, true) ||
                !get_u32(rv["dest"], "relocations.dest", r.dest, error, true))
                return false;
            std::uint32_t en = 0;
            if (rv["entry"]) {
                if (!get_u32(rv["entry"], "relocations.entry", en, error, true))
                    return false;
                r.entries.push_back(en);
            }
            if (!get_u32_list(rv["entries"], "relocations.entries", r.entries, error))
                return false;
            r.no_fold = rv["no_fold"].value_or(false);
            r.overlay = rv["overlay"].value_or(false);
            c.relocations.push_back(r);
        }
    }
    if (!get_u32_list(t["functions"]["extra"], "functions.extra", c.extra_functions, error) ||
        !get_u32_list(t["functions"]["exclude"], "functions.exclude", c.exclude, error))
        return false;
    std::string sym;
    if (!get_str(t["functions"]["symbols"], "functions.symbols", sym, error, false))
        return false;
    if (!sym.empty())
        c.symbols = dir / sym;
    c.pointers = t["functions"]["pointers"].value_or(true);
    c.sweep = t["functions"]["sweep"].value_or(true);
    if (!get_addr_map(t["hle"], "hle", c.hle, error) ||
        !get_addr_map(t["hooks"], "hooks", c.hooks, error))
        return false;
    if (const auto aw = t["atomiswave"]; aw) {
        AtomiswaveConfig cfg;
        std::string cart, flash;
        if (!get_str(aw["cart"], "atomiswave.cart", cart, error, true))
            return false;
        cfg.cart_dir = dir / cart;
        if (!get_str(aw["flash"], "atomiswave.flash", flash, error, false))
            return false;
        if (!flash.empty())
            cfg.flash_path = dir / flash;
        std::uint32_t key = 0;
        if (!get_u32(aw["key"], "atomiswave.key", key, error, false))
            return false;
        cfg.key = static_cast<std::uint8_t>(key & 0xFFu);
        c.atomiswave = cfg;
    }
    return true;
}

bool parsed(const toml::parse_result& r, std::string& error) {
    if (!r) {
        std::ostringstream o;
        o << "TOML parse error: " << r.error().description() << " at line "
          << r.error().source().begin.line;
        error = o.str();
        return false;
    }
    return true;
}

bool read_table(const std::filesystem::path& path, toml::table& table, std::string& error) {
    std::ifstream in(path);
    if (!in) {
        error = "cannot open " + path.string();
        return false;
    }
    auto result = toml::parse(in);
    if (!parsed(result, error)) {
        error = path.string() + ": " + error;
        return false;
    }
    table = std::move(result).table();
    return true;
}

}  // namespace

bool parse_game_config(const std::string& text, const std::filesystem::path& dir, GameConfig& out,
                       std::string& error) {
    auto result = toml::parse(text);
    return parsed(result, error) && apply_boot_defaults(result.table(), result.table(), error) &&
           finish(result.table(), dir, out, error);
}

bool load_game_config(const std::filesystem::path& path, GameConfig& out, std::string& error) {
    toml::table config;
    if (!read_table(path, config, error))
        return false;
    if (path.filename() == "game.toml" && !config.contains("disc")) {
        const auto manifest = path.parent_path() / "cartridge.toml";
        std::error_code ec;
        if (std::filesystem::exists(manifest, ec) || ec) {
            toml::table cartridge;
            if (!read_table(manifest, cartridge, error))
                return false;
            if (!apply_boot_defaults(config, cartridge, error)) {
                error = path.string() + ": " + error;
                return false;
            }
        }
    }
    if (!finish(config, path.parent_path(), out, error)) {
        error = path.string() + ": " + error;
        return false;
    }
    return true;
}

namespace diagnostics {

std::string candidate_header(const GameConfig& cfg, std::size_t size, std::uint64_t hash) {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << "# aw-fallback-v1 " << cfg.id << " 0x" << std::hex << cfg.link_address << " 0x" << size
        << " 0x" << hash;
    return out.str();
}

bool candidate_allowed(const GameConfig& cfg, std::size_t size, std::uint32_t link) {
    if ((link & 1u) || link < cfg.link_address || size < 2 || link - cfg.link_address > size - 2)
        return false;
    const auto phys = link & 0x1FFFFFFFu;
    const auto same = [phys](std::uint32_t addr) { return (addr & 0x1FFFFFFFu) == phys; };
    if (same(cfg.entry) ||
        std::any_of(cfg.extra_functions.begin(), cfg.extra_functions.end(), same) ||
        std::any_of(cfg.exclude.begin(), cfg.exclude.end(), same))
        return false;
    // Overlay and relocation destinations have their own views and entry lists.
    for (const auto& rel : cfg.relocations) {
        const auto begin = rel.dest & 0x1FFFFFFFu;
        if (phys >= begin && phys - begin < rel.size)
            return false;
    }
    return true;
}

bool append_candidates(const std::filesystem::path& path, const GameConfig& cfg,
                       const std::vector<std::uint8_t>& image, std::vector<std::uint32_t>& seeds,
                       std::string& error) {
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    if (ec || !size || size > 256 * 1024 || !std::filesystem::is_regular_file(path, ec)) {
        error = "missing or oversized fallback candidate file";
        return false;
    }
    // Parse the entire bounded file, including its comment header. A text-mode
    // stream positioned after getline cannot reliably seek over CRLF on MinGW.
    std::ifstream input(path, std::ios::binary);
    std::string text(static_cast<std::size_t>(size), '\0');
    if (!input.read(text.data(), static_cast<std::streamsize>(size)) ||
        input.peek() != std::char_traits<char>::eof()) {
        error = "could not read fallback candidate file";
        return false;
    }
    const auto hash = fingerprint(image.data(), image.size());
    if (text.substr(0, text.find_first_of("\r\n")) != candidate_header(cfg, image.size(), hash)) {
        error = "fallback candidate header does not match the game and linked image";
        return false;
    }
    auto result = toml::parse(text);
    if (!parsed(result, error))
        return false;
    const auto& root = result.table();
    const auto* functions = root["functions"].as_table();
    const auto* extra = root["functions"]["extra"].as_array();
    if (root.size() != 1 || !functions || functions->size() != 1 || !extra || extra->empty() ||
        extra->size() > max_records) {
        error = "expected only a nonempty [functions].extra candidate list";
        return false;
    }
    std::vector<std::uint32_t> added;
    for (const auto& item : *extra) {
        const auto addr = item.value<std::uint32_t>();
        if (!item.is_integer() || !addr || !candidate_allowed(cfg, image.size(), *addr)) {
            error = "invalid, excluded or already configured fallback candidate";
            return false;
        }
        added.push_back(*addr);
    }
    std::sort(added.begin(), added.end());
    added.erase(std::unique(added.begin(), added.end()), added.end());
    seeds.insert(seeds.end(), added.begin(), added.end());
    return true;
}
}  // namespace diagnostics

}  // namespace dream::translator
