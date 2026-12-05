// libFuzzer harness. Build: clang++ -std=c++20 -g -O1 -fsanitize=fuzzer,address,undefined \
//   -Iloader/include loader/fuzz/fuzz_macho.cpp loader/src/*.cpp -o build/fuzz_macho
// Run:   build/fuzz_macho build/fixtures -max_total_time=60
#include <cstddef>
#include <cstdint>
#include <span>

#include "inferno/fixups.h"
#include "inferno/loader.h"
#include "inferno/macho.h"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    std::span<const uint8_t> file(data, size);
    auto r = inferno::macho::parse(file);
    if (!r) return 0;
    (void)r.image->loadability_error();
    (void)r.image->vm_extent();
    auto fx = inferno::macho::decode_fixups(file, *r.image);
    if (!fx.ok()) return 0;
    static int dummy[6];
    inferno::loader::SymbolTable t;
    for (const char *n : {"_puts", "_exit", "_write", "_malloc", "_free", "dyld_stub_binder"}) t.add(n, &dummy);
    (void)inferno::loader::load(file, *r.image, fx, t);  // maps and relocates; never executes
    return 0;
}
