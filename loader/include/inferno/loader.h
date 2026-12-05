// Maps a parsed Mach-O into memory, applies fixups against a symbol table, sets protections.
// Segments are copied into anonymous memory (never file-mapped executable), so this works under
// Android's restrictions on executing from app-writable files.
#pragma once
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>

#include "inferno/fixups.h"
#include "inferno/macho.h"

namespace inferno::loader {

class SymbolTable {
public:
    void add(std::string name, void *addr) { map_[std::move(name)] = addr; }
    void *find(const std::string &name) const {
        auto it = map_.find(name);
        return it == map_.end() ? nullptr : it->second;
    }
    size_t size() const { return map_.size(); }
private:
    std::unordered_map<std::string, void *> map_;
};

class LoadedImage {
public:
    LoadedImage() = default;
    LoadedImage(const LoadedImage &) = delete;
    LoadedImage &operator=(const LoadedImage &) = delete;
    LoadedImage(LoadedImage &&o) noexcept { *this = std::move(o); }
    LoadedImage &operator=(LoadedImage &&o) noexcept;
    ~LoadedImage();

    uint8_t *base = nullptr;        // runtime address corresponding to `preferred_low`
    uint64_t preferred_low = 0;     // lowest preferred vm address (excluding __PAGEZERO)
    uint64_t slide = 0;             // base - preferred_low (wraps modulo 2^64)
    size_t extent = 0;              // bytes mapped from base
    uintptr_t entry = 0;            // runtime address of main()
    size_t fixups_applied = 0;

    void *at(uint64_t preferred_vmaddr) const { return base + (preferred_vmaddr - preferred_low); }

private:
    void *alloc_base_ = nullptr;
    size_t alloc_size_ = 0;
    friend struct LoaderAccess;
};

struct LoadResult {
    std::optional<LoadedImage> image;
    std::string error;
    explicit operator bool() const { return image.has_value(); }
};

// `file` must be the same bytes that `img` and `fixups` were decoded from.
LoadResult load(std::span<const uint8_t> file, const macho::Image &img,
                const macho::FixupResult &fixups, const SymbolTable &symbols);

// True when this build can execute arm64 machine code directly.
constexpr bool host_can_execute_arm64() {
#if defined(__aarch64__)
    return true;
#else
    return false;
#endif
}

// Calls the image's main(argc, argv, envp, apple). Only valid when host_can_execute_arm64().
int call_main(const LoadedImage &img, int argc, char **argv, char **envp);

}  // namespace inferno::loader
