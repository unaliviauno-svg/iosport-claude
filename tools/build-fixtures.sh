#!/usr/bin/env bash
# Build test Mach-O binaries from tests/fixtures/*.c with upstream LLVM. No Apple SDK involved.
# macOS: brew install llvm lld     Linux: apt install clang lld llvm
set -euo pipefail
cd "$(dirname "$0")/.."

find_tool() {  # name, env override
  local name="$1" override="${2:-}"
  if [ -n "$override" ]; then echo "$override"; return; fi
  if command -v "$name" >/dev/null 2>&1; then command -v "$name"; return; fi
  for d in "$(brew --prefix llvm 2>/dev/null)/bin" "$(brew --prefix lld 2>/dev/null)/bin" /usr/lib/llvm-*/bin; do
    [ -x "$d/$name" ] && { echo "$d/$name"; return; }
  done
  echo "error: $name not found (set it via env, e.g. LD64=/path/to/ld64.lld)" >&2; exit 1
}
CLANG=$(find_tool clang "${CLANG:-}")
LD64=$(find_tool ld64.lld "${LD64:-}")
OUT=build/fixtures; mkdir -p "$OUT"

for src in tests/fixtures/*.c; do
  name=$(basename "$src" .c)
  "$CLANG" -target arm64-apple-ios14.0 -ffreestanding -fno-stack-protector -O1 -c "$src" -o "$OUT/$name.o"
  libs=()
  case "$name" in
    hello_sys) libs=(-L tests/fixtures/stubs -lSystem) ;;
    *)         libs=(-undefined dynamic_lookup) ;;
  esac
  "$LD64" -arch arm64 -platform_version ios 14.0 14.0 -no_fixup_chains -e _main "${libs[@]}" -o "$OUT/$name" "$OUT/$name.o"
  echo "built $OUT/$name"
done

# Same program linked with chained fixups (the format modern iOS toolchains emit).
"$LD64" -arch arm64 -platform_version ios 16.0 16.0 -fixup_chains -e _main \
  -L tests/fixtures/stubs -lSystem -o "$OUT/hello_sys_chained" "$OUT/hello_sys.o"
echo "built $OUT/hello_sys_chained"
