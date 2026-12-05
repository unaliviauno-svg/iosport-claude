#include "inferno/loader.h"

#include <sys/mman.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>

namespace inferno::loader {

namespace {
constexpr uint64_t kAlign = 16384;  // iOS arm64 page size; Mach-O segments are aligned to it
uint64_t align_up(uint64_t v, uint64_t a) { return (v + a - 1) & ~(a - 1); }
LoadResult fail(std::string m) { return {std::nullopt, std::move(m)}; }
}  // namespace

struct LoaderAccess {
    static void set_alloc(LoadedImage &i, void *p, size_t n) { i.alloc_base_ = p; i.alloc_size_ = n; }
};

LoadedImage &LoadedImage::operator=(LoadedImage &&o) noexcept {
    if (this != &o) {
        if (alloc_base_) munmap(alloc_base_, alloc_size_);
        base = std::exchange(o.base, nullptr);
        preferred_low = o.preferred_low; slide = o.slide; extent = o.extent;
        entry = o.entry; fixups_applied = o.fixups_applied;
        alloc_base_ = std::exchange(o.alloc_base_, nullptr);
        alloc_size_ = o.alloc_size_;
    }
    return *this;
}
LoadedImage::~LoadedImage() { if (alloc_base_) munmap(alloc_base_, alloc_size_); }

LoadResult load(std::span<const uint8_t> file, const macho::Image &img,
                const macho::FixupResult &fx, const SymbolTable &syms) {
    if (std::string why = img.loadability_error(); !why.empty()) return fail(why);
    if (!fx.ok()) return fail("fixup decoding failed: " + fx.error);
    if (img.slice_offset + img.slice_size > file.size()) return fail("slice outside file");
    auto slice = file.subspan(img.slice_offset, img.slice_size);

    auto [lo, hi] = img.vm_extent();
    if (hi <= lo) return fail("image has no loadable segments");
    lo &= ~(kAlign - 1);
    const uint64_t extent = align_up(hi - lo, kAlign);
    if (extent > (uint64_t(1) << 32)) return fail("image too large");

    // Over-allocate so the base can be aligned to 16 KB even on 4 KB-page systems.
    const size_t alloc = extent + kAlign;
    void *raw = mmap(nullptr, alloc, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (raw == MAP_FAILED) return fail(std::string("mmap failed: ") + strerror(errno));

    LoadedImage out;
    LoaderAccess::set_alloc(out, raw, alloc);
    out.base = reinterpret_cast<uint8_t *>(align_up(reinterpret_cast<uintptr_t>(raw), kAlign));
    out.preferred_low = lo;
    out.slide = reinterpret_cast<uintptr_t>(out.base) - lo;
    out.extent = extent;

    // 1. Copy segment contents. Anonymous memory is already zero-filled (bss, zerofill).
    for (const auto &s : img.segments) {
        if (s.name == "__PAGEZERO" || s.vmsize == 0) continue;
        if (s.vmaddr < lo || s.vmaddr + s.vmsize > lo + extent) return fail("segment " + s.name + " outside image extent");
        if (s.filesize) std::memcpy(out.base + (s.vmaddr - lo), slice.data() + s.fileoff, s.filesize);
    }

    // 2. Rebases first, then binds (a lazy pointer may be both rebased and bound; bind wins).
    // memcpy-based access: hostile binaries may name misaligned slots, which must not be UB.
    auto load64 = [&](uint64_t vm) { uint64_t v; std::memcpy(&v, out.base + (vm - lo), 8); return v; };
    auto store64 = [&](uint64_t vm, uint64_t v) { std::memcpy(out.base + (vm - lo), &v, 8); };
    for (const auto &f : fx.fixups) {
        if (f.kind != macho::Fixup::Kind::Rebase) continue;
        if (f.slot < lo || f.slot + 8 > lo + extent) return fail("rebase slot outside image");
        if (f.has_value) {
            const uint64_t high = f.value & (uint64_t(0xff) << 56);
            store64(f.slot, ((f.value & ~(uint64_t(0xff) << 56)) + out.slide) | high);
        } else {
            store64(f.slot, load64(f.slot) + out.slide);
        }
        out.fixups_applied++;
    }
    for (const auto &f : fx.fixups) {
        if (f.kind != macho::Fixup::Kind::Bind) continue;
        if (f.slot < lo || f.slot + 8 > lo + extent) return fail("bind slot outside image");
        void *target = syms.find(f.symbol);
        if (!target && !f.weak_import) return fail("undefined symbol: " + f.symbol);
        store64(f.slot, reinterpret_cast<uint64_t>(target) + uint64_t(f.addend));
        out.fixups_applied++;
    }

    // 3. Entry point (LC_MAIN's entryoff is relative to the start of __TEXT).
    const macho::Segment *text = img.find_segment("__TEXT");
    if (img.entry->entryoff >= text->vmsize) return fail("entry point outside __TEXT");
    out.entry = reinterpret_cast<uintptr_t>(out.base) + (text->vmaddr - lo) + img.entry->entryoff;

    // 4. Final protections, then flush the instruction cache for executable segments.
    for (const auto &s : img.segments) {
        if (s.name == "__PAGEZERO" || s.vmsize == 0) continue;
        int prot = (s.initprot & 1 ? PROT_READ : 0) | (s.initprot & 2 ? PROT_WRITE : 0) | (s.initprot & 4 ? PROT_EXEC : 0);
        uint8_t *start = out.base + (s.vmaddr - lo);
        size_t len = align_up(s.vmsize, kAlign);
        if (mprotect(start, len, prot) != 0)
            return fail("mprotect failed for " + s.name + ": " + strerror(errno) +
                        (prot & PROT_EXEC ? " (executable mappings may be blocked by SELinux/W^X on this device)" : ""));
        if (prot & PROT_EXEC) __builtin___clear_cache(reinterpret_cast<char *>(start), reinterpret_cast<char *>(start + len));
    }
    return {std::move(out), {}};
}

int call_main(const LoadedImage &img, int argc, char **argv, char **envp) {
#if defined(__aarch64__)
    using MainFn = int (*)(int, char **, char **, char **);
    char *apple[] = {nullptr};
    return reinterpret_cast<MainFn>(img.entry)(argc, argv, envp, apple);
#else
    (void)img; (void)argc; (void)argv; (void)envp;
    return -1;
#endif
}

}  // namespace inferno::loader
