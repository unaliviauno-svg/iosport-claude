// inferno-run: load and run a self-built arm64 iOS Mach-O executable.
//   inferno-run [--dry-run] <macho> [args...]
// Exit status is the program's return value. Loader errors exit with 3, usage errors with 2.
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "inferno/loader.h"
#include "libsystem_shim.h"

extern char **environ;

int main(int argc, char **argv) {
    bool dry_run = false;
    int i = 1;
    for (; i < argc && argv[i][0] == '-' && argv[i][1] == '-'; i++) {
        if (!std::strcmp(argv[i], "--dry-run")) dry_run = true;
        else { std::fprintf(stderr, "unknown option %s\n", argv[i]); return 2; }
    }
    if (i >= argc) { std::fprintf(stderr, "usage: inferno-run [--dry-run] <macho> [args...]\n"); return 2; }
    const char *path = argv[i];

    std::ifstream in(path, std::ios::binary);
    if (!in) { std::fprintf(stderr, "inferno: cannot open %s\n", path); return 2; }
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());

    auto parsed = inferno::macho::parse(bytes);
    if (!parsed) { std::fprintf(stderr, "inferno: parse error: %s\n", parsed.error.c_str()); return 3; }
    auto fixups = inferno::macho::decode_fixups(bytes, *parsed.image);
    if (!fixups.ok()) { std::fprintf(stderr, "inferno: fixup error: %s\n", fixups.error.c_str()); return 3; }

    inferno::loader::SymbolTable symbols;
    inferno::runtime::register_libsystem(symbols);

    auto loaded = inferno::loader::load(bytes, *parsed.image, fixups, symbols);
    if (!loaded) { std::fprintf(stderr, "inferno: load error: %s\n", loaded.error.c_str()); return 3; }
    const auto &img = *loaded.image;

    if (dry_run) {
        std::printf("loaded ok: base=%p slide=0x%llx extent=0x%zx entry=%p fixups=%zu\n", (void *)img.base,
                    (unsigned long long)img.slide, img.extent, (void *)img.entry, img.fixups_applied);
        return 0;
    }
    if (!inferno::loader::host_can_execute_arm64()) {
        std::fprintf(stderr, "inferno: this host cannot execute arm64 code; use --dry-run or an ARM64 target\n");
        return 3;
    }
    std::vector<char *> args(argv + i, argv + argc);
    args.push_back(nullptr);
    int rc = inferno::loader::call_main(img, int(args.size()) - 1, args.data(), environ);
    std::fflush(nullptr);
    return rc;
}
