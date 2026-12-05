// Dependency-free tests for the Mach-O parser. Usage: loader_tests <fixture-dir>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "inferno/fixups.h"
#include "inferno/loader.h"
#include "inferno/macho.h"

using namespace inferno::macho;
using Bytes = std::vector<uint8_t>;

static int g_fail = 0, g_checks = 0;
#define CHECK(cond)                                                                    \
    do {                                                                               \
        g_checks++;                                                                    \
        if (!(cond)) { g_fail++; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } \
    } while (0)

static Bytes read_file(const std::string &p) {
    std::ifstream in(p, std::ios::binary);
    return Bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}
static void put_be32(Bytes &b, size_t off, uint32_t v) {
    for (int i = 0; i < 4; i++) b[off + i] = uint8_t(v >> (24 - 8 * i));
}
static bool error_has(const ParseResult &r, const char *needle) {
    return !r && r.error.find(needle) != std::string::npos;
}

static void test_fixture_basics(const Bytes &f, uint32_t expected_minos) {
    auto r = parse(f);
    CHECK(r);
    if (!r) { std::printf("  error: %s\n", r.error.c_str()); return; }
    const Image &m = *r.image;
    CHECK(m.cputype == CPU_TYPE_ARM64);
    CHECK(m.filetype == MH_EXECUTE);
    CHECK(m.commands.size() == m.ncmds);
    CHECK(m.find_segment("__PAGEZERO") && m.find_segment("__TEXT") && m.find_segment("__LINKEDIT"));
    CHECK(m.entry.has_value());
    CHECK(m.build_version && m.build_version->platform == PLATFORM_IOS && m.build_version->minos == expected_minos);
    CHECK(m.uuid.has_value());
    CHECK(!m.encrypted());
    CHECK(m.dylinker == "/usr/lib/dyld");
    CHECK(m.loadability_error().empty());
    auto [lo, hi] = m.vm_extent();
    CHECK(lo == 0x100000000ULL && hi > lo);
    const Segment *text = m.find_segment("__TEXT");
    CHECK(text && m.entry && m.entry->entryoff % 4 == 0 && m.entry->entryoff < text->vmsize);
}

static void test_hello_sys(const Bytes &f) {
    auto r = parse(f);
    CHECK(r);
    if (!r) return;
    const Image &m = *r.image;
    CHECK(m.dylibs.size() == 1 && m.dylibs[0].path == "/usr/lib/libSystem.B.dylib");
    CHECK(m.dylibs.size() == 1 && m.dylibs[0].cmd == LC_LOAD_DYLIB);
    CHECK(m.dyld_info.has_value() && !m.uses_chained_fixups());
    CHECK(m.dyld_info && (m.dyld_info->rebase.present() || m.dyld_info->bind.present() || m.dyld_info->lazy_bind.present()));
    CHECK(m.symtab.has_value());
}

static inferno::loader::SymbolTable dummy_symbols() {
    static int slots[6];
    inferno::loader::SymbolTable t;
    const char *names[] = {"_puts", "_exit", "_write", "_malloc", "_free", "dyld_stub_binder"};
    for (int i = 0; i < 6; i++) t.add(names[i], &slots[i]);
    return t;
}

static void test_fixups_and_load(const Bytes &f) {
    auto p = parse(f);
    if (!p) { CHECK(false); return; }
    auto fx = decode_fixups(f, *p.image);
    CHECK(fx.ok());
    if (!fx.ok()) { std::printf("  fixup error: %s\n", fx.error.c_str()); return; }
    auto [lo, hi] = p.image->vm_extent();
    size_t binds = 0;
    for (const auto &x : fx.fixups) {
        CHECK(x.slot >= lo && x.slot + 8 <= hi);
        if (x.kind == Fixup::Kind::Bind) binds++;
    }
    CHECK(binds >= 1);

    auto syms = dummy_symbols();
    auto l = inferno::loader::load(f, *p.image, fx, syms);
    CHECK(l);
    if (!l) { std::printf("  load error: %s\n", l.error.c_str()); return; }
    const auto &img = *l.image;
    CHECK(img.base != nullptr && reinterpret_cast<uintptr_t>(img.base) % 16384 == 0);
    CHECK(img.entry >= reinterpret_cast<uintptr_t>(img.base) && img.entry < reinterpret_cast<uintptr_t>(img.base) + img.extent);
    std::vector<uint64_t> bound;
    for (const auto &x : fx.fixups) if (x.kind == Fixup::Kind::Bind) bound.push_back(x.slot);
    for (const auto &x : fx.fixups) {
        uint64_t v;
        std::memcpy(&v, img.at(x.slot), 8);
        bool is_bound = std::find(bound.begin(), bound.end(), x.slot) != bound.end();
        if (x.kind == Fixup::Kind::Rebase && is_bound) continue;  // lazy pointers: rebased, then bound
        if (x.kind == Fixup::Kind::Bind)
            CHECK(v == reinterpret_cast<uint64_t>(syms.find(x.symbol)) + x.addend);
        else
            CHECK(v >= reinterpret_cast<uint64_t>(img.base) && v < reinterpret_cast<uint64_t>(img.base) + img.extent);
    }
    // Missing symbol must be a clean error, not a crash.
    inferno::loader::SymbolTable empty;
    auto bad = inferno::loader::load(f, *p.image, fx, empty);
    CHECK(!bad && bad.error.find("undefined symbol") != std::string::npos);
}

static void test_load_refuses_encrypted(const Bytes &f) {
    auto p = parse(f);
    if (!p) { CHECK(false); return; }
    for (const auto &c : p.image->commands) {
        if (c.cmd != LC_ENCRYPTION_INFO_64) continue;
        Bytes b = f; b[c.offset + 16] = 1;
        auto q = parse(b);
        auto fx = decode_fixups(b, *q.image);
        auto syms = dummy_symbols();
        auto l = inferno::loader::load(b, *q.image, fx, syms);
        CHECK(!l && l.error.find("encrypted") != std::string::npos);
    }
}

static void test_chained(const Bytes &f) {
    auto r = parse(f);
    CHECK(r);
    if (!r) return;
    const Image &m = *r.image;
    CHECK(m.uses_chained_fixups() && !m.dyld_info.has_value());
    CHECK(m.exports_trie.present());
    CHECK(m.dylibs.size() == 1 && m.dylibs[0].path == "/usr/lib/libSystem.B.dylib");
}

static void test_rejects_garbage(const Bytes &f) {
    CHECK(error_has(parse(Bytes{}), "too small"));
    CHECK(!parse(Bytes{1, 2, 3}));
    Bytes junk(256, 0x41);
    CHECK(error_has(parse(junk), "bad magic"));
    Bytes be = f; be[0] = 0xfe; be[1] = 0xed; be[2] = 0xfa; be[3] = 0xcf;  // big-endian magic on disk
    CHECK(error_has(parse(be), "big-endian"));
    Bytes m32 = f; m32[0] = 0xce; m32[1] = 0xfa; m32[2] = 0xed; m32[3] = 0xfe;
    CHECK(error_has(parse(m32), "32-bit"));
}

static void test_every_truncation_fails(const Bytes &f) {
    // Any proper prefix of a valid image must be rejected, never crash.
    int accepted = 0;
    for (size_t n = 0; n < f.size(); n++)
        if (parse(std::span<const uint8_t>(f.data(), n))) accepted++;
    CHECK(accepted == 0);
}

static void test_corrupt_load_commands(const Bytes &f) {
    auto r = parse(f);
    if (!r) { CHECK(false); return; }
    const Image &m = *r.image;

    Bytes b = f;                                   // cmdsize = 0
    std::memset(&b[m.commands[1].offset + 4], 0, 4);
    CHECK(error_has(parse(b), "invalid load command size"));

    b = f;                                         // cmdsize not multiple of 8
    b[m.commands[1].offset + 4] = 0x0c;
    CHECK(!parse(b));

    b = f;                                         // huge ncmds
    b[16] = 0xff; b[17] = 0xff; b[18] = 0xff; b[19] = 0x7f;
    CHECK(error_has(parse(b), "too many load commands"));

    b = f;                                         // sizeofcmds past EOF
    b[20] = 0xff; b[21] = 0xff; b[22] = 0xff; b[23] = 0x7f;
    CHECK(error_has(parse(b), "extend past end"));

    b = f;                                         // ncmds one too few: sizeofcmds mismatch
    b[16] = uint8_t(m.ncmds - 1);
    CHECK(error_has(parse(b), "sizeofcmds does not match"));
}

static void test_encrypted_flagged(const Bytes &f) {
    auto r = parse(f);
    if (!r) { CHECK(false); return; }
    for (const auto &c : r.image->commands) {
        if (c.cmd != LC_ENCRYPTION_INFO_64) continue;
        Bytes b = f;
        b[c.offset + 16] = 1;  // cryptid = 1
        auto e = parse(b);
        CHECK(e && e.image->encrypted());
        CHECK(e && e.image->loadability_error().find("encrypted") != std::string::npos);
        return;
    }
    CHECK(false);  // fixture must contain LC_ENCRYPTION_INFO_64
}

static Bytes make_fat(const Bytes &slice, uint32_t cputype, uint32_t offset, uint32_t claimed_size) {
    Bytes b(offset + slice.size(), 0);
    put_be32(b, 0, FAT_MAGIC);
    put_be32(b, 4, 1);
    put_be32(b, 8, cputype);
    put_be32(b, 12, 0);
    put_be32(b, 16, offset);
    put_be32(b, 20, claimed_size);
    put_be32(b, 24, 14);
    std::memcpy(&b[offset], slice.data(), slice.size());
    return b;
}

static void test_fat(const Bytes &f) {
    Bytes fat = make_fat(f, CPU_TYPE_ARM64, 16384, uint32_t(f.size()));
    auto r = parse(fat);
    CHECK(r && r.image->slice_offset == 16384 && r.image->slice_size == f.size());
    CHECK(r && r.image->find_segment("__TEXT"));

    CHECK(error_has(parse(make_fat(f, CPU_TYPE_X86_64, 16384, uint32_t(f.size()))), "no arm64 slice"));
    CHECK(error_has(parse(make_fat(f, CPU_TYPE_ARM64, 16384, uint32_t(f.size()) + 100000)), "outside file"));

    Bytes bad = fat; put_be32(bad, 4, 100000);     // implausible arch count
    CHECK(!parse(bad));
}

static void test_byte_mutations_never_crash(const Bytes &f) {
    // Cheap in-process fuzzing of the header and load command area.
    const uint8_t vals[] = {0x00, 0x01, 0x7f, 0x80, 0xff};
    size_t limit = std::min<size_t>(f.size(), 1600);
    int accepted = 0;
    for (size_t i = 0; i < limit; i++) {
        for (uint8_t v : vals) {
            Bytes b = f;
            b[i] = v;
            auto r = parse(b);
            if (!r) continue;
            accepted++;
            auto fx = decode_fixups(b, *r.image);
            if (fx.ok()) { auto syms = dummy_symbols(); (void)inferno::loader::load(b, *r.image, fx, syms); }
            // Invariant: anything we accept has segment file ranges inside the file.
            for (const auto &s : r.image->segments)
                if (s.filesize != 0) CHECK(s.fileoff + s.filesize <= b.size());
        }
    }
    CHECK(accepted > 0);  // harmless mutations (e.g. flags) must still parse
}

int main(int argc, char **argv) {
    if (argc != 2) { std::fprintf(stderr, "usage: loader_tests <fixture-dir>\n"); return 2; }
    std::string dir = argv[1];
    Bytes hello_c = read_file(dir + "/hello_c"), hello_sys = read_file(dir + "/hello_sys"),
          hello_chained = read_file(dir + "/hello_sys_chained");
    if (hello_c.empty() || hello_sys.empty() || hello_chained.empty()) {
        std::fprintf(stderr, "fixtures missing in %s (run tools/build-fixtures.sh)\n", dir.c_str());
        return 2;
    }
    for (const Bytes *f : {&hello_c, &hello_sys, &hello_chained}) {
        test_fixture_basics(*f, f == &hello_chained ? 0x00100000 : 0x000e0000);
        test_rejects_garbage(*f);
        test_every_truncation_fails(*f);
        test_corrupt_load_commands(*f);
        test_encrypted_flagged(*f);
        test_fat(*f);
        test_fixups_and_load(*f);
        test_load_refuses_encrypted(*f);
        test_byte_mutations_never_crash(*f);
    }
    test_hello_sys(hello_sys);
    test_chained(hello_chained);
    std::printf("%d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
