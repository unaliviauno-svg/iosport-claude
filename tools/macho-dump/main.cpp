// macho-dump: print what InfernoBridge's parser sees in a Mach-O file.
// Output lines are stable and regular so scripts can compare them with llvm-objdump.
#include <cinttypes>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "inferno/fixups.h"
#include "inferno/macho.h"

using namespace inferno::macho;

static std::string version_str(uint32_t v) {
    return std::to_string(v >> 16) + "." + std::to_string((v >> 8) & 0xff) + "." + std::to_string(v & 0xff);
}
static std::string prot_str(int32_t p) {
    return std::string(p & 1 ? "r" : "-") + (p & 2 ? "w" : "-") + (p & 4 ? "x" : "-");
}

int main(int argc, char **argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: macho-dump <file>\n");
        return 2;
    }
    std::ifstream in(argv[1], std::ios::binary);
    if (!in) {
        std::fprintf(stderr, "error: cannot open %s\n", argv[1]);
        return 2;
    }
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());

    ParseResult r = parse(bytes);
    if (!r) {
        std::fprintf(stderr, "error: %s\n", r.error.c_str());
        return 1;
    }
    const Image &m = *r.image;

    std::printf("file %s\n", argv[1]);
    std::printf("slice offset=%" PRIu64 " size=%" PRIu64 "\n", m.slice_offset, m.slice_size);
    std::printf("header cpu=%s filetype=%s ncmds=%u sizeofcmds=%u flags=0x%x\n", cpu_type_name(m.cputype),
                file_type_name(m.filetype), m.ncmds, m.sizeofcmds, m.flags);
    if (m.build_version)
        std::printf("build platform=%s minos=%s sdk=%s\n", platform_name(m.build_version->platform),
                    version_str(m.build_version->minos).c_str(), version_str(m.build_version->sdk).c_str());
    if (m.uuid) {
        std::printf("uuid ");
        for (uint8_t b : *m.uuid) std::printf("%02X", b);
        std::printf("\n");
    }
    if (m.entry)
        std::printf("entry entryoff=%" PRIu64 " stacksize=%" PRIu64 "\n", m.entry->entryoff, m.entry->stacksize);
    std::printf("encrypted %s\n", m.encrypted() ? "yes" : "no");
    std::printf("fixups %s\n", m.uses_chained_fixups() ? "chained" : (m.dyld_info ? "dyld_info" : "none"));
    if (!m.dylinker.empty()) std::printf("dylinker %s\n", m.dylinker.c_str());

    for (size_t i = 0; i < m.commands.size(); i++)
        std::printf("cmd[%zu] %s size=%u offset=%" PRIu64 "\n", i, load_command_name(m.commands[i].cmd),
                    m.commands[i].size, m.commands[i].offset);
    for (const auto &s : m.segments) {
        std::printf("segment %s vmaddr=0x%" PRIx64 " vmsize=0x%" PRIx64 " fileoff=%" PRIu64 " filesize=%" PRIu64
                    " maxprot=%s initprot=%s\n",
                    s.name.c_str(), s.vmaddr, s.vmsize, s.fileoff, s.filesize, prot_str(s.maxprot).c_str(),
                    prot_str(s.initprot).c_str());
        for (const auto &sec : s.sections)
            std::printf("  section %s,%s addr=0x%" PRIx64 " size=0x%" PRIx64 " offset=%u\n", sec.segment.c_str(),
                        sec.name.c_str(), sec.addr, sec.size, sec.offset);
    }
    for (const auto &d : m.dylibs)
        std::printf("dylib %s %s current=%s compat=%s\n", load_command_name(d.cmd), d.path.c_str(),
                    version_str(d.current_version).c_str(), version_str(d.compat_version).c_str());
    for (const auto &p : m.rpaths) std::printf("rpath %s\n", p.c_str());

    FixupResult fx = decode_fixups(bytes, m);
    if (!fx.ok()) {
        std::printf("fixups-error %s\n", fx.error.c_str());
    } else {
        for (const auto &f : fx.fixups) {
            if (f.kind == Fixup::Kind::Rebase)
                std::printf("rebase 0x%" PRIx64 "%s\n", f.slot, f.has_value ? " chained" : "");
            else
                std::printf("bind 0x%" PRIx64 " %s ordinal=%d addend=%" PRId64 " lazy=%d\n", f.slot, f.symbol.c_str(),
                            f.ordinal, f.addend, f.lazy ? 1 : 0);
        }
    }

    std::string why = m.loadability_error();
    std::printf("loadable %s\n", why.empty() ? "yes" : ("no: " + why).c_str());
    return 0;
}
