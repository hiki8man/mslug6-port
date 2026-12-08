import io
import sys

path = sys.argv[1]
s = io.open(path, encoding="utf-8", errors="replace").read()

old1 = '''    // A missing file is the ordinary first run, not a fault: the defaults are the layout the
    // launcher always had, so nothing needs to exist for the keyboard to work.
    void load_bindings() {
        dream::render::Bindings b = dream::render::Bindings::defaults();
        std::ifstream in(bindings_path, std::ios::binary);
        if (!bindings_path.empty() && in) {
            const std::string text((std::istreambuf_iterator<char>(in)),
                                   std::istreambuf_iterator<char>());
            std::string warnings;
            b = dream::render::Bindings::from_text(text, &warnings);
            if (!warnings.empty())
                std::fprintf(stderr, "%s:\\n%s", bindings_path.c_str(), warnings.c_str());
            std::printf("bindings: %s\\n", bindings_path.c_str());
        }
        window.set_bindings(b);
    }'''

new1 = '''    // The layout is fixed for this port: the defaults are always what the game gets, and no file
    // is read. A bindings file left behind by an older build cannot change a single key.
    void load_bindings() {
        window.set_bindings(dream::render::Bindings::defaults());
        std::printf("bindings: fixed layout (WASD, J/K/L/U/I, Return, 5)\\n");
    }'''

if old1 not in s:
    raise SystemExit("load_bindings pattern missing")
s = s.replace(old1, new1, 1)

old2 = '''    bool save_bindings() const {
        std::ofstream out(bindings_path, std::ios::binary);
        if (!out)
            return false;
        const std::string text = menu.bindings().to_text();
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
        return static_cast<bool>(out);
    }'''

new2 = '''    // Nothing writes a bindings file: the layout is not meant to be changed.
    bool save_bindings() const { return false; }'''

if old2 not in s:
    raise SystemExit("save_bindings pattern missing")
s = s.replace(old2, new2, 1)

old3 = """        std::printf("F1 (or a pad's select button) opens the controller bindings\\n");"""
if old3 in s:
    s = s.replace(old3, "", 1)

old4 = '''        live->bindings_path =
            bindings_file_set ? bindings_file : dream::render::vk::default_bindings_path();'''
new4 = '''        live->bindings_path.clear();  // fixed layout: no file is read or written'''
if old4 not in s:
    raise SystemExit("bindings_path assignment missing")
s = s.replace(old4, new4, 1)

io.open(path, "w", encoding="utf-8", newline="\n").write(s)
print("bindings made fixed")
