#include "inferno/macho.h"

#include <algorithm>
#include <bit>
#include <cstring>

namespace inferno::macho {
namespace {

static_assert(std::endian::native == std::endian::little, "parser assumes a little-endian host");

inline uint32_t bswap32(uint32_t v) { return __builtin_bswap32(v); }
inline uint64_t bswap64(uint64_t v) { return __builtin_bswap64(v); }

constexpr uint32_t kMaxCommands = 4096;
constexpr uint32_t kMaxSections = 4096;

// Bounds-checked reader over a byte span.
class Reader {
public:
    explicit Reader(std::span<const uint8_t> d) : d_(d) {}
    size_t size() const { return d_.size(); }
    bool in_range(uint64_t off, uint64_t len) const {
        return off <= d_.size() && len <= d_.size() - off;
    }
    template <class T> bool le(uint64_t off, T &out) const {
        if (!in_range(off, sizeof(T))) return false;
        std::memcpy(&out, d_.data() + off, sizeof(T));
        return true;
    }
    bool be32(uint64_t off, uint32_t &out) const {
        uint32_t v;
        if (!le(off, v)) return false;
        out = bswap32(v);
        return true;
    }
    bool be64(uint64_t off, uint64_t &out) const {
        uint64_t v;
        if (!le(off, v)) return false;
        out = bswap64(v);
        return true;
    }
    // Fixed-size, possibly non-terminated name field (e.g. segname[16]).
    bool fixed_string(uint64_t off, size_t n, std::string &out) const {
        if (!in_range(off, n)) return false;
        const char *p = reinterpret_cast<const char *>(d_.data() + off);
        out.assign(p, strnlen(p, n));
        return true;
    }
    // NUL-terminated string within [off, limit).
    bool cstring(uint64_t off, uint64_t limit, std::string &out) const {
        if (off >= limit || limit > d_.size()) return false;
        const char *p = reinterpret_cast<const char *>(d_.data() + off);
        size_t n = strnlen(p, limit - off);
        if (n == limit - off) return false;  // unterminated
        out.assign(p, n);
        return true;
    }
    std::span<const uint8_t> sub(uint64_t off, uint64_t len) const { return d_.subspan(off, len); }

private:
    std::span<const uint8_t> d_;
};

ParseResult fail(std::string msg) { return {std::nullopt, std::move(msg)}; }

// Choose a slice out of a fat file. Returns false and sets err on failure.
bool pick_fat_slice(const Reader &r, bool is64, uint32_t want, uint64_t &off, uint64_t &len,
                    std::string &err) {
    uint32_t n;
    if (!r.be32(4, n)) { err = "truncated fat header"; return false; }
    if (n == 0 || n > 64) { err = "implausible fat arch count (not a fat Mach-O?)"; return false; }
    const uint64_t stride = is64 ? 32 : 20;
    for (uint32_t i = 0; i < n; i++) {
        uint64_t base = 8 + uint64_t(i) * stride;
        uint32_t cputype;
        if (!r.be32(base, cputype)) { err = "truncated fat arch table"; return false; }
        if (cputype != want) continue;
        if (is64) {
            if (!r.be64(base + 8, off) || !r.be64(base + 16, len)) { err = "truncated fat arch"; return false; }
        } else {
            uint32_t o, l;
            if (!r.be32(base + 8, o) || !r.be32(base + 12, l)) { err = "truncated fat arch"; return false; }
            off = o; len = l;
        }
        if (!r.in_range(off, len)) { err = "fat slice outside file"; return false; }
        return true;
    }
    err = std::string("fat file has no ") + cpu_type_name(want) + " slice";
    return false;
}

bool read_linkedit(const Reader &r, uint64_t cmd_off, LinkeditRange &out) {
    uint32_t off, size;
    if (!r.le(cmd_off + 8, off) || !r.le(cmd_off + 12, size)) return false;
    if (!r.in_range(off, size)) return false;
    out = {off, size};
    return true;
}

bool read_lc_str(const Reader &r, uint64_t cmd_off, uint32_t cmdsize, uint32_t str_field_off,
                 std::string &out) {
    uint32_t rel;
    if (!r.le(cmd_off + str_field_off, rel)) return false;
    if (rel < str_field_off || rel >= cmdsize) return false;
    return r.cstring(cmd_off + rel, cmd_off + cmdsize, out);
}

}  // namespace

ParseResult parse(std::span<const uint8_t> file, uint32_t preferred_cputype) {
    Reader whole(file);
    uint32_t magic_le;
    if (!whole.le(0, magic_le)) return fail("file too small");

    uint64_t slice_off = 0, slice_len = file.size();
    uint32_t magic_be = bswap32(magic_le);
    if (magic_be == FAT_MAGIC || magic_be == FAT_MAGIC_64) {
        std::string err;
        if (!pick_fat_slice(whole, magic_be == FAT_MAGIC_64, preferred_cputype, slice_off, slice_len, err))
            return fail(err);
    }
    Reader r(whole.sub(slice_off, slice_len));

    if (!r.le(0, magic_le)) return fail("slice too small");
    if (magic_le == MH_CIGAM_64) return fail("big-endian Mach-O is not supported");
    if (magic_le == MH_MAGIC_32 || magic_le == bswap32(MH_MAGIC_32))
        return fail("32-bit Mach-O is not supported");
    if (magic_le != MH_MAGIC_64) return fail("bad magic (not a 64-bit Mach-O)");

    Image img;
    img.slice_offset = slice_off;
    img.slice_size = slice_len;
    uint32_t reserved;
    if (!r.le(4, img.cputype) || !r.le(8, img.cpusubtype) || !r.le(12, img.filetype) ||
        !r.le(16, img.ncmds) || !r.le(20, img.sizeofcmds) || !r.le(24, img.flags) || !r.le(28, reserved))
        return fail("truncated mach header");

    constexpr uint64_t kHeader = 32;
    if (img.ncmds > kMaxCommands) return fail("too many load commands");
    if (!r.in_range(kHeader, img.sizeofcmds)) return fail("load commands extend past end of file");

    const uint64_t cmds_end = kHeader + img.sizeofcmds;
    uint64_t off = kHeader;

    for (uint32_t i = 0; i < img.ncmds; i++) {
        uint32_t cmd, cmdsize;
        if (off + 8 > cmds_end || !r.le(off, cmd) || !r.le(off + 4, cmdsize))
            return fail("load command header out of bounds (index " + std::to_string(i) + ")");
        if (cmdsize < 8 || cmdsize % 8 != 0) return fail("invalid load command size (index " + std::to_string(i) + ")");
        if (cmdsize > cmds_end - off) return fail("load command overruns command area (index " + std::to_string(i) + ")");
        img.commands.push_back({cmd, cmdsize, off});

        const std::string at = std::string(" in ") + load_command_name(cmd);
        switch (cmd) {
        case LC_SEGMENT_64: {
            if (cmdsize < 72) return fail("short segment command");
            Segment s;
            uint32_t nsects;
            if (!r.fixed_string(off + 8, 16, s.name) || !r.le(off + 24, s.vmaddr) || !r.le(off + 32, s.vmsize) ||
                !r.le(off + 40, s.fileoff) || !r.le(off + 48, s.filesize) || !r.le(off + 56, s.maxprot) ||
                !r.le(off + 60, s.initprot) || !r.le(off + 64, nsects) || !r.le(off + 68, s.flags))
                return fail("truncated segment command");
            if (nsects > kMaxSections || 72 + uint64_t(nsects) * 80 != cmdsize)
                return fail("segment " + s.name + ": section count does not match command size");
            if (s.vmaddr + s.vmsize < s.vmaddr) return fail("segment " + s.name + ": vm range overflows");
            if (s.filesize > s.vmsize) return fail("segment " + s.name + ": filesize exceeds vmsize");
            if (s.filesize != 0 && !r.in_range(s.fileoff, s.filesize))
                return fail("segment " + s.name + ": file range outside file");
            for (uint32_t k = 0; k < nsects; k++) {
                uint64_t so = off + 72 + uint64_t(k) * 80;
                Section sec;
                uint32_t reloff, nreloc, reserved3;
                if (!r.fixed_string(so, 16, sec.name) || !r.fixed_string(so + 16, 16, sec.segment) ||
                    !r.le(so + 32, sec.addr) || !r.le(so + 40, sec.size) || !r.le(so + 48, sec.offset) ||
                    !r.le(so + 52, sec.align) || !r.le(so + 56, reloff) || !r.le(so + 60, nreloc) ||
                    !r.le(so + 64, sec.flags) || !r.le(so + 68, sec.reserved1) || !r.le(so + 72, sec.reserved2) ||
                    !r.le(so + 76, reserved3))
                    return fail("truncated section");
                if (sec.addr + sec.size < sec.addr || sec.addr < s.vmaddr || sec.addr + sec.size > s.vmaddr + s.vmsize)
                    return fail("section " + sec.name + " lies outside segment " + s.name);
                if (!sec.zerofill() && sec.size != 0 && !r.in_range(sec.offset, sec.size))
                    return fail("section " + sec.name + ": file range outside file");
                s.sections.push_back(std::move(sec));
            }
            img.segments.push_back(std::move(s));
            break;
        }
        case LC_LOAD_DYLIB: case LC_LOAD_WEAK_DYLIB: case LC_REEXPORT_DYLIB:
        case LC_LOAD_UPWARD_DYLIB: case LC_LAZY_LOAD_DYLIB: case LC_ID_DYLIB: {
            Dylib d;
            d.cmd = cmd;
            if (cmdsize < 24 || !read_lc_str(r, off, cmdsize, 8, d.path) ||
                !r.le(off + 16, d.current_version) || !r.le(off + 20, d.compat_version))
                return fail("malformed dylib command" + at);
            if (cmd != LC_ID_DYLIB) img.dylibs.push_back(std::move(d));
            break;
        }
        case LC_LOAD_DYLINKER:
            if (!read_lc_str(r, off, cmdsize, 8, img.dylinker)) return fail("malformed dylinker command");
            break;
        case LC_RPATH: {
            std::string p;
            if (!read_lc_str(r, off, cmdsize, 8, p)) return fail("malformed rpath command");
            img.rpaths.push_back(std::move(p));
            break;
        }
        case LC_MAIN: {
            EntryPoint e;
            if (cmdsize < 24 || !r.le(off + 8, e.entryoff) || !r.le(off + 16, e.stacksize))
                return fail("malformed LC_MAIN");
            img.entry = e;
            break;
        }
        case LC_UUID: {
            if (cmdsize < 24 || !r.in_range(off + 8, 16)) return fail("malformed LC_UUID");
            std::array<uint8_t, 16> u;
            auto b = r.sub(off + 8, 16);
            std::copy(b.begin(), b.end(), u.begin());
            img.uuid = u;
            break;
        }
        case LC_BUILD_VERSION: {
            BuildVersion b;
            if (cmdsize < 24 || !r.le(off + 8, b.platform) || !r.le(off + 12, b.minos) || !r.le(off + 16, b.sdk))
                return fail("malformed LC_BUILD_VERSION");
            img.build_version = b;
            break;
        }
        case LC_ENCRYPTION_INFO_64: {
            uint32_t cid;
            if (cmdsize < 24 || !r.le(off + 16, cid)) return fail("malformed LC_ENCRYPTION_INFO_64");
            img.cryptid = cid;
            break;
        }
        case LC_DYLD_INFO: case LC_DYLD_INFO_ONLY: {
            DyldInfo di;
            LinkeditRange *fields[5] = {&di.rebase, &di.bind, &di.weak_bind, &di.lazy_bind, &di.exports};
            if (cmdsize < 48) return fail("malformed dyld info command");
            for (int f = 0; f < 5; f++) {
                uint32_t o, s;
                if (!r.le(off + 8 + f * 8, o) || !r.le(off + 12 + f * 8, s) || !r.in_range(o, s))
                    return fail("dyld info range outside file");
                *fields[f] = {o, s};
            }
            img.dyld_info = di;
            break;
        }
        case LC_SYMTAB: {
            Symtab st;
            if (cmdsize < 24 || !r.le(off + 8, st.symoff) || !r.le(off + 12, st.nsyms) ||
                !r.le(off + 16, st.stroff) || !r.le(off + 20, st.strsize))
                return fail("malformed LC_SYMTAB");
            if (!r.in_range(st.stroff, st.strsize) || !r.in_range(st.symoff, uint64_t(st.nsyms) * 16))
                return fail("symbol table outside file");
            img.symtab = st;
            break;
        }
        case LC_DYLD_CHAINED_FIXUPS:
            if (!read_linkedit(r, off, img.chained_fixups)) return fail("chained fixups outside file");
            break;
        case LC_DYLD_EXPORTS_TRIE:
            if (!read_linkedit(r, off, img.exports_trie)) return fail("exports trie outside file");
            break;
        case LC_FUNCTION_STARTS:
            if (!read_linkedit(r, off, img.function_starts)) return fail("function starts outside file");
            break;
        case LC_CODE_SIGNATURE:
            if (!read_linkedit(r, off, img.code_signature)) return fail("code signature outside file");
            break;
        default:
            break;  // unknown or irrelevant commands are skipped by cmdsize
        }
        off += cmdsize;
    }
    if (off != cmds_end) return fail("sizeofcmds does not match the commands present");
    return {std::move(img), {}};
}

const Segment *Image::find_segment(const std::string &name) const {
    for (const auto &s : segments)
        if (s.name == name) return &s;
    return nullptr;
}

std::pair<uint64_t, uint64_t> Image::vm_extent() const {
    uint64_t lo = UINT64_MAX, hi = 0;
    for (const auto &s : segments) {
        if (s.name == "__PAGEZERO") continue;
        lo = std::min(lo, s.vmaddr);
        hi = std::max(hi, s.vmaddr + s.vmsize);
    }
    return lo == UINT64_MAX ? std::pair<uint64_t, uint64_t>{0, 0} : std::pair{lo, hi};
}

std::string Image::loadability_error() const {
    if (encrypted()) return "binary is encrypted (cryptid != 0); InfernoBridge never loads encrypted binaries";
    if (cputype != CPU_TYPE_ARM64) return std::string("unsupported cpu type: ") + cpu_type_name(cputype);
    if (filetype != MH_EXECUTE) return std::string("not an executable: ") + file_type_name(filetype);
    if (!entry) return "no LC_MAIN entry point";
    if (!find_segment("__TEXT")) return "missing __TEXT segment";
    return {};
}

const char *load_command_name(uint32_t c) {
    switch (c) {
    case LC_SEGMENT_64: return "LC_SEGMENT_64";
    case LC_SYMTAB: return "LC_SYMTAB";
    case LC_UNIXTHREAD: return "LC_UNIXTHREAD";
    case LC_DYSYMTAB: return "LC_DYSYMTAB";
    case LC_LOAD_DYLIB: return "LC_LOAD_DYLIB";
    case LC_ID_DYLIB: return "LC_ID_DYLIB";
    case LC_LOAD_DYLINKER: return "LC_LOAD_DYLINKER";
    case LC_LAZY_LOAD_DYLIB: return "LC_LAZY_LOAD_DYLIB";
    case LC_DYLD_INFO: return "LC_DYLD_INFO";
    case LC_DYLD_INFO_ONLY: return "LC_DYLD_INFO_ONLY";
    case LC_VERSION_MIN_MACOSX: return "LC_VERSION_MIN_MACOSX";
    case LC_VERSION_MIN_IPHONEOS: return "LC_VERSION_MIN_IPHONEOS";
    case LC_FUNCTION_STARTS: return "LC_FUNCTION_STARTS";
    case LC_DATA_IN_CODE: return "LC_DATA_IN_CODE";
    case LC_SOURCE_VERSION: return "LC_SOURCE_VERSION";
    case LC_ENCRYPTION_INFO_64: return "LC_ENCRYPTION_INFO_64";
    case LC_BUILD_VERSION: return "LC_BUILD_VERSION";
    case LC_UUID: return "LC_UUID";
    case LC_CODE_SIGNATURE: return "LC_CODE_SIGNATURE";
    case LC_SEGMENT_SPLIT_INFO: return "LC_SEGMENT_SPLIT_INFO";
    case LC_LOAD_WEAK_DYLIB: return "LC_LOAD_WEAK_DYLIB";
    case LC_RPATH: return "LC_RPATH";
    case LC_REEXPORT_DYLIB: return "LC_REEXPORT_DYLIB";
    case LC_LOAD_UPWARD_DYLIB: return "LC_LOAD_UPWARD_DYLIB";
    case LC_MAIN: return "LC_MAIN";
    case LC_DYLD_EXPORTS_TRIE: return "LC_DYLD_EXPORTS_TRIE";
    case LC_DYLD_CHAINED_FIXUPS: return "LC_DYLD_CHAINED_FIXUPS";
    default: return "LC_(unknown)";
    }
}

const char *cpu_type_name(uint32_t t) {
    switch (t) {
    case CPU_TYPE_ARM64: return "arm64";
    case CPU_TYPE_X86_64: return "x86_64";
    default: return "unknown";
    }
}

const char *file_type_name(uint32_t t) {
    switch (t) {
    case MH_OBJECT: return "object";
    case MH_EXECUTE: return "execute";
    case MH_DYLIB: return "dylib";
    case MH_DYLINKER: return "dylinker";
    case MH_BUNDLE: return "bundle";
    default: return "other";
    }
}

const char *platform_name(uint32_t p) {
    switch (p) {
    case PLATFORM_MACOS: return "macos";
    case PLATFORM_IOS: return "ios";
    case PLATFORM_TVOS: return "tvos";
    case PLATFORM_WATCHOS: return "watchos";
    case PLATFORM_MACCATALYST: return "maccatalyst";
    case PLATFORM_IOSSIMULATOR: return "ios-simulator";
    default: return "unknown";
    }
}

}  // namespace inferno::macho
