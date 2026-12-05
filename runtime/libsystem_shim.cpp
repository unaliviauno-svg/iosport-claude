// Minimal libSystem replacement. Names are Mach-O symbol names (C symbols get a leading underscore).
// Calling convention note: Darwin arm64 matches AAPCS64 for non-variadic calls with integer/pointer
// arguments. Variadic functions (printf family) differ and need dedicated shims later.
#include "libsystem_shim.h"

#include <unistd.h>

#include <cstdio>
#include <cstdlib>

namespace inferno::runtime {
namespace {

int shim_puts(const char *s) { return std::puts(s); }
void shim_exit(int code) { std::fflush(nullptr); std::exit(code); }
long shim_write(int fd, const void *buf, unsigned long n) { return ::write(fd, buf, n); }
void *shim_malloc(unsigned long n) { return std::malloc(n); }
void shim_free(void *p) { std::free(p); }

// We bind lazy pointers eagerly at load time, so the lazy binder must never run.
[[noreturn]] void shim_stub_binder() {
    std::fputs("inferno: dyld_stub_binder called; lazy binding is not supported\n", stderr);
    std::abort();
}

}  // namespace

void register_libsystem(loader::SymbolTable &t) {
    t.add("_puts", reinterpret_cast<void *>(&shim_puts));
    t.add("_exit", reinterpret_cast<void *>(&shim_exit));
    t.add("_write", reinterpret_cast<void *>(&shim_write));
    t.add("_malloc", reinterpret_cast<void *>(&shim_malloc));
    t.add("_free", reinterpret_cast<void *>(&shim_free));
    t.add("dyld_stub_binder", reinterpret_cast<void *>(&shim_stub_binder));
}

}  // namespace inferno::runtime
