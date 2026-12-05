// Decodes dyld fixups (rebases and binds) from a parsed Mach-O into a neutral list.
// Supports classic dyld-info opcodes and chained fixups (pointer formats 2 and 6, import formats 1-3).
// Pure decoding: nothing is applied to memory here.
#pragma once
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "inferno/macho.h"

namespace inferno::macho {

struct Fixup {
    enum class Kind { Rebase, Bind };
    Kind kind = Kind::Rebase;
    uint64_t slot = 0;          // preferred (unslid) vm address of the 8-byte pointer slot
    // Rebase from chained fixups: the full pointer value to store (top byte kept, rest slid).
    bool has_value = false;
    uint64_t value = 0;
    // Bind:
    std::string symbol;         // Mach-O name, including leading underscore for C symbols
    int32_t ordinal = 0;        // >0 dylib (1-based), 0 self, -1 main executable, -2 flat, -3 weak
    int64_t addend = 0;
    bool lazy = false;
    bool weak_import = false;
};

struct FixupResult {
    std::vector<Fixup> fixups;
    std::string error;
    bool ok() const { return error.empty(); }
};

FixupResult decode_fixups(std::span<const uint8_t> file, const Image &img);

}  // namespace inferno::macho
