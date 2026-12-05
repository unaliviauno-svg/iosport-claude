#include "inferno/fixups.h"

#include <cstring>

namespace inferno::macho {
namespace {

constexpr size_t kMaxFixups = 1u << 24;

class Stream {
public:
    explicit Stream(std::span<const uint8_t> d) : p_(d.data()), end_(d.data() + d.size()) {}
    bool done() const { return p_ >= end_; }
    bool byte(uint8_t &b) { if (p_ >= end_) return false; b = *p_++; return true; }
    bool uleb(uint64_t &out) {
        out = 0;
        for (unsigned shift = 0; shift < 70; shift += 7) {
            uint8_t b;
            if (!byte(b)) return false;
            if (shift < 64) out |= uint64_t(b & 0x7f) << shift;
            if (!(b & 0x80)) return true;
        }
        return false;
    }
    bool sleb(int64_t &out) {
        int64_t result = 0;
        unsigned shift = 0;
        uint8_t b;
        do {
            if (!byte(b)) return false;
            if (shift < 64) result |= int64_t(b & 0x7f) << shift;
            shift += 7;
        } while (b & 0x80 && shift < 70);
        if (b & 0x80) return false;
        if (shift < 64 && (b & 0x40)) result |= -(int64_t(1) << shift);
        out = result;
        return true;
    }
    bool cstr(std::string &out) {
        const uint8_t *s = p_;
        while (p_ < end_ && *p_) p_++;
        if (p_ >= end_) return false;
        out.assign(reinterpret_cast<const char *>(s), p_ - s);
        p_++;
        return true;
    }
private:
    const uint8_t *p_, *end_;
};

struct Ctx {
    const Image &img;
    std::span<const uint8_t> slice;
    FixupResult &out;

    bool slot(uint32_t seg, uint64_t off, uint64_t &addr) const {
        if (seg >= img.segments.size()) return false;
        const Segment &s = img.segments[seg];
        if (off > s.vmsize || s.vmsize - off < 8) return false;
        addr = s.vmaddr + off;
        return true;
    }
    bool room() const { return out.fixups.size() < kMaxFixups; }
    // Translate a vm address to a file offset inside the slice (8 readable bytes), if possible.
    bool file_offset(uint64_t vm, uint64_t &fo) const {
        for (const Segment &s : img.segments) {
            if (vm >= s.vmaddr && vm - s.vmaddr + 8 <= s.filesize) {
                fo = s.fileoff + (vm - s.vmaddr);
                return fo + 8 <= slice.size();
            }
        }
        return false;
    }
};

bool err(FixupResult &r, std::string m) { r.error = std::move(m); return false; }

bool decode_rebases(const Ctx &c, std::span<const uint8_t> data) {
    Stream s(data);
    uint32_t seg = 0;
    uint64_t off = 0;
    uint8_t type = 0, op;
    auto emit = [&]() -> bool {
        uint64_t a;
        if (type != 1) return err(c.out, "unsupported rebase type");
        if (!c.room() || !c.slot(seg, off, a)) return err(c.out, "rebase slot outside segment");
        Fixup f; f.kind = Fixup::Kind::Rebase; f.slot = a;
        c.out.fixups.push_back(std::move(f));
        return true;
    };
    while (s.byte(op)) {
        uint8_t opc = op & 0xF0, imm = op & 0x0F;
        uint64_t u, skip;
        switch (opc) {
        case 0x00: return true;
        case 0x10: type = imm; break;
        case 0x20: seg = imm; if (!s.uleb(off)) return err(c.out, "bad rebase uleb"); break;
        case 0x30: if (!s.uleb(u)) return err(c.out, "bad rebase uleb"); off += u; break;
        case 0x40: off += uint64_t(imm) * 8; break;
        case 0x50: for (unsigned i = 0; i < imm; i++) { if (!emit()) return false; off += 8; } break;
        case 0x60:
            if (!s.uleb(u)) return err(c.out, "bad rebase uleb");
            for (uint64_t i = 0; i < u; i++) { if (!emit()) return false; off += 8; }
            break;
        case 0x70: if (!emit()) return false; if (!s.uleb(u)) return err(c.out, "bad rebase uleb"); off += u + 8; break;
        case 0x80:
            if (!s.uleb(u) || !s.uleb(skip)) return err(c.out, "bad rebase uleb");
            for (uint64_t i = 0; i < u; i++) { if (!emit()) return false; off += skip + 8; }
            break;
        default: return err(c.out, "unknown rebase opcode");
        }
    }
    return true;
}

bool decode_binds(const Ctx &c, std::span<const uint8_t> data, bool lazy) {
    Stream s(data);
    uint32_t seg = 0;
    uint64_t off = 0;
    int32_t ordinal = 0;
    int64_t addend = 0;
    uint8_t type = 1 /* pointer: lazy streams never set it */, flags = 0, op;
    std::string sym;
    auto emit = [&]() -> bool {
        uint64_t a;
        if (type != 1) return err(c.out, "unsupported bind type");
        if (sym.empty()) return err(c.out, "bind without symbol");
        if (!c.room() || !c.slot(seg, off, a)) return err(c.out, "bind slot outside segment");
        Fixup f; f.kind = Fixup::Kind::Bind; f.slot = a; f.symbol = sym; f.ordinal = ordinal;
        f.addend = addend; f.lazy = lazy; f.weak_import = flags & 1;
        c.out.fixups.push_back(std::move(f));
        return true;
    };
    while (s.byte(op)) {
        uint8_t opc = op & 0xF0, imm = op & 0x0F;
        uint64_t u, skip;
        int64_t sv;
        switch (opc) {
        case 0x00: if (!lazy) return true; break;  // lazy streams use DONE as a separator
        case 0x10: ordinal = imm; break;
        case 0x20: if (!s.uleb(u)) return err(c.out, "bad bind uleb"); ordinal = int32_t(u); break;
        case 0x30: ordinal = imm == 0 ? 0 : int32_t(int8_t(0xF0 | imm)); break;
        case 0x40: flags = imm; if (!s.cstr(sym)) return err(c.out, "bad bind symbol"); break;
        case 0x50: type = imm; break;
        case 0x60: if (!s.sleb(sv)) return err(c.out, "bad bind sleb"); addend = sv; break;
        case 0x70: seg = imm; if (!s.uleb(off)) return err(c.out, "bad bind uleb"); break;
        case 0x80: if (!s.uleb(u)) return err(c.out, "bad bind uleb"); off += u; break;
        case 0x90: if (!emit()) return false; off += 8; break;
        case 0xA0: if (!emit()) return false; if (!s.uleb(u)) return err(c.out, "bad bind uleb"); off += u + 8; break;
        case 0xB0: if (!emit()) return false; off += uint64_t(imm) * 8 + 8; break;
        case 0xC0:
            if (!s.uleb(u) || !s.uleb(skip)) return err(c.out, "bad bind uleb");
            for (uint64_t i = 0; i < u; i++) { if (!emit()) return false; off += skip + 8; }
            break;
        default: return err(c.out, "unsupported bind opcode (threaded binds are arm64e-only)");
        }
    }
    return true;
}

// ---- chained fixups -----------------------------------------------------
struct Cf {
    std::span<const uint8_t> d;
    bool in(uint64_t off, uint64_t n) const { return off <= d.size() && n <= d.size() - off; }
    template <class T> bool rd(uint64_t off, T &v) const {
        if (!in(off, sizeof(T))) return false;
        std::memcpy(&v, d.data() + off, sizeof(T));
        return true;
    }
    bool str(uint64_t off, std::string &out) const {
        if (off >= d.size()) return false;
        const char *p = reinterpret_cast<const char *>(d.data() + off);
        size_t n = strnlen(p, d.size() - off);
        if (n == d.size() - off) return false;
        out.assign(p, n);
        return true;
    }
};

struct Import { std::string name; int32_t ordinal; bool weak; int64_t addend; };

bool decode_chained(const Ctx &c) {
    const LinkeditRange &r = c.img.chained_fixups;
    if (!r.present() || uint64_t(r.offset) + r.size > c.slice.size()) return err(c.out, "chained fixups outside file");
    Cf cf{c.slice.subspan(r.offset, r.size)};
    uint32_t version, starts_off, imports_off, syms_off, nimports, ifmt, sfmt;
    if (!cf.rd(0, version) || !cf.rd(4, starts_off) || !cf.rd(8, imports_off) || !cf.rd(12, syms_off) ||
        !cf.rd(16, nimports) || !cf.rd(20, ifmt) || !cf.rd(24, sfmt))
        return err(c.out, "truncated chained fixups header");
    if (version != 0) return err(c.out, "unsupported chained fixups version");
    if (sfmt != 0) return err(c.out, "compressed chained symbol names are not supported");
    if (nimports > (1u << 20)) return err(c.out, "too many chained imports");

    const uint32_t stride = ifmt == 1 ? 4 : ifmt == 2 ? 8 : ifmt == 3 ? 16 : 0;
    if (!stride) return err(c.out, "unsupported chained import format");
    std::vector<Import> imports;
    for (uint32_t i = 0; i < nimports; i++) {
        uint64_t o = uint64_t(imports_off) + uint64_t(i) * stride;
        Import im{};
        uint64_t name_off;
        if (ifmt == 3) {
            uint64_t v; int64_t add;
            if (!cf.rd(o, v) || !cf.rd(o + 8, add)) return err(c.out, "truncated chained imports");
            im.ordinal = int16_t(v & 0xffff); im.weak = (v >> 16) & 1; name_off = v >> 32; im.addend = add;
        } else {
            uint32_t v;
            if (!cf.rd(o, v)) return err(c.out, "truncated chained imports");
            uint8_t lo = v & 0xff;
            im.ordinal = lo > 0xf0 ? int32_t(int8_t(lo)) : lo;
            im.weak = (v >> 8) & 1; name_off = v >> 9;
            if (ifmt == 2) { int32_t add; if (!cf.rd(o + 4, add)) return err(c.out, "truncated chained imports"); im.addend = add; }
        }
        if (!cf.str(uint64_t(syms_off) + name_off, im.name)) return err(c.out, "bad chained import name");
        imports.push_back(std::move(im));
    }

    const Segment *text = c.img.find_segment("__TEXT");
    if (!text) return err(c.out, "chained fixups require __TEXT");
    uint32_t seg_count;
    if (!cf.rd(starts_off, seg_count) || seg_count > c.img.segments.size() + 1)
        return err(c.out, "bad chained starts_in_image");
    for (uint32_t i = 0; i < seg_count; i++) {
        uint32_t so;
        if (!cf.rd(starts_off + 4 + uint64_t(i) * 4, so)) return err(c.out, "truncated chained starts");
        if (so == 0) continue;
        uint64_t b = uint64_t(starts_off) + so;
        uint16_t page_size, pfmt, page_count;
        uint64_t seg_off;
        if (!cf.rd(b + 4, page_size) || !cf.rd(b + 6, pfmt) || !cf.rd(b + 8, seg_off) || !cf.rd(b + 20, page_count))
            return err(c.out, "truncated chained segment starts");
        if (pfmt != 2 && pfmt != 6) return err(c.out, "unsupported chained pointer format (arm64e?)");
        if (page_size == 0 || page_size % 4) return err(c.out, "bad chained page size");
        for (uint16_t p = 0; p < page_count; p++) {
            uint16_t ps;
            if (!cf.rd(b + 22 + uint64_t(p) * 2, ps)) return err(c.out, "truncated chained page starts");
            if (ps == 0xFFFF) continue;
            if (ps & 0x8000) return err(c.out, "multi-start chained pages are not supported");
            uint64_t slot = text->vmaddr + seg_off + uint64_t(p) * page_size + ps;
            for (uint32_t guard = 0; guard <= page_size / 4; guard++) {
                uint64_t fo, v;
                if (!c.room() || !c.file_offset(slot, fo)) return err(c.out, "chained fixup slot outside segment data");
                std::memcpy(&v, c.slice.data() + fo, 8);
                uint32_t next = (v >> 51) & 0xfff;
                Fixup f; f.slot = slot;
                if (v >> 63) {
                    uint32_t ord = v & 0xffffff;
                    if (ord >= imports.size()) return err(c.out, "chained bind ordinal out of range");
                    const Import &im = imports[ord];
                    f.kind = Fixup::Kind::Bind; f.symbol = im.name; f.ordinal = im.ordinal;
                    f.weak_import = im.weak; f.addend = im.addend + int64_t((v >> 24) & 0xff);
                } else {
                    uint64_t target = v & 0xfffffffffULL, high8 = (v >> 36) & 0xff;
                    if (pfmt == 6) target += text->vmaddr;
                    f.kind = Fixup::Kind::Rebase; f.has_value = true; f.value = (high8 << 56) | target;
                }
                c.out.fixups.push_back(std::move(f));
                if (next == 0) goto chain_done;
                slot += uint64_t(next) * 4;
            }
            return err(c.out, "chained fixup chain does not terminate within its page");
        chain_done:;
        }
    }
    return true;
}

}  // namespace

FixupResult decode_fixups(std::span<const uint8_t> file, const Image &img) {
    FixupResult out;
    if (img.slice_offset + img.slice_size > file.size()) { out.error = "slice outside file"; return out; }
    Ctx c{img, file.subspan(img.slice_offset, img.slice_size), out};
    auto range = [&](const LinkeditRange &r) { return c.slice.subspan(r.offset, r.size); };

    if (img.uses_chained_fixups()) {
        decode_chained(c);
    } else if (img.dyld_info) {
        const DyldInfo &d = *img.dyld_info;
        if (d.weak_bind.present()) { out.error = "weak binds are not supported yet"; return out; }
        if (d.rebase.present() && !decode_rebases(c, range(d.rebase))) return out;
        if (d.bind.present() && !decode_binds(c, range(d.bind), false)) return out;
        if (d.lazy_bind.present()) decode_binds(c, range(d.lazy_bind), true);
    }
    return out;
}

}  // namespace inferno::macho
