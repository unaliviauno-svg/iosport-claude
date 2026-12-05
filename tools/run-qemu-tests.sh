#!/usr/bin/env bash
# Linux only: cross-compile inferno-run for aarch64 and run all fixtures under qemu-user.
# apt install qemu-user g++-aarch64-linux-gnu clang lld llvm
set -euo pipefail
cd "$(dirname "$0")/.."
bash tools/build-fixtures.sh
mkdir -p build/qemu-aarch64
aarch64-linux-gnu-g++ -std=c++20 -O1 -Wall -Wextra -static -Iloader/include \
  loader/src/macho.cpp loader/src/fixups.cpp loader/src/loader.cpp \
  runtime/inferno_run.cpp runtime/libsystem_shim.cpp -o build/qemu-aarch64/inferno-run
chmod +x build/qemu-aarch64/inferno-run
python3 -m pytest -q tests/runtime
