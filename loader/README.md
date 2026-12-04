# loader/
Mach-O parser and loader. Parses headers and load commands, maps segments, applies rebases/binds (dyld info / chained fixups), resolves dylib dependencies against our own shims, runs initializers. Language: C++20. Fuzz every parser entry point.
