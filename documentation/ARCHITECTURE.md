# InfernoBridge: Architecture and Research Plan

Feasibility tags used throughout:
- **[F1]** Technically feasible with well-understood techniques
- **[F2]** Feasible with substantial engineering
- **[F3]** Experimental, outcome uncertain
- **[F4]** Not realistically achievable without Apple platform components

Items marked **(verify)** are things I believe to be true but that must be confirmed on a real target before we depend on them.

---

## 1. Executive overview

InfernoBridge investigates running iOS applications on Android by **reimplementing the userspace contract an iOS app expects**, not by running iOS. An iOS app is an ARM64 Mach-O executable that expects dyld, libSystem (Darwin syscalls, Mach traps), the Objective-C runtime, and Apple frameworks. None of these exist on Android. The approach is the same family as Wine (Windows on Linux) and Darling (macOS userspace on Linux):

1. Load the Mach-O ourselves.
2. Provide replacement libraries for everything it links against.
3. Translate Darwin-specific behavior (syscalls, thread-local storage, Mach IPC) to Linux/Android.
4. Draw to an Android surface and feed input back.

**CPU is the easy part, the OS contract is the hard part.** ARM64 iOS code can execute natively on an ARM64 Android CPU. Everything else has to be rebuilt.

**Scope reality check.** UIKit, CoreAnimation, CoreText, Metal, and most of the system frameworks are closed source. Full compatibility with arbitrary App Store apps is **[F4]** for a small team. A credible goal is: run small apps we compile ourselves against a deliberately small framework subset.

**Legal boundaries (project policy).**
- Only run binaries we built from our own source.
- App Store binaries are FairPlay-encrypted; decrypting them is out of scope.
- No code-signing bypasses, no signing key extraction, no dyld shared cache extraction.
- Apple SDKs and headers are licensed under terms that restrict use (the Xcode license ties SDK use to Apple-branded hardware, **verify current text**). We do not put SDKs in CI or in the repo. We write our own minimal headers and use open-source headers (APSL objc4, Apache-2.0 swift-corelibs-foundation) where licenses allow.
- Naming: avoid implying Apple affiliation.

---

## 2. System architecture

```
 Android Application (Kotlin)
   Launcher, UI, permissions, SurfaceView host
        |  JNI
 InfernoBridge Runtime (C++20)
   App management, process coordination, libSystem shim, Mach/XPC emulation
        |
 Mach-O Loader (C++20)
   Parse, map, rebase/bind, initializers
        |
 Runtime Layer
   Objective-C runtime (objc4 port)    Swift runtime (later)
        |
 Framework Layer
   CoreFoundation -> Foundation -> CoreGraphics -> QuartzCore -> UIKit-lite
        |
 Translation Layer
   Graphics (software -> GLES/Vulkan), Audio (AAudio/OpenSL), Input (MotionEvent)
        |
 Android Linux environment
   bionic, SELinux, ANativeWindow, AHardwareBuffer, Vulkan
```

Host side (developer machine): the **ADB Management Service** drives devices and emulators.

### Two execution modes (important)

| Mode | How it runs | Use |
|---|---|---|
| **Dev mode** | Runtime is a native executable pushed to `/data/local/tmp`, launched with `adb shell` (shell SELinux domain) | Phases 2 to 6. Fast iteration, easy debugging |
| **App mode** | Runtime ships as a `.so` inside the launcher APK, loaded via JNI | Phases 7 and later |

Why two: since Android 10 (targetSdk 29+), apps cannot `execve` files from their writable data directories, and mapping app-writable files as executable is restricted by SELinux **(verify per API level)**. In App mode the loader therefore must **read Mach-O segments into anonymous memory and apply relocations there** (which it has to do anyway), then `mprotect` to RX. Dev mode avoids this problem entirely. Do not design around file-backed executable mappings.

---

## 3. ADB Management Service (`adb/`)

Host-side service, Python 3.11+ first (talks to the `adb` binary via subprocess; optionally the ADB server socket on tcp:5037 later).

```python
class AdbService(Protocol):
    def list_devices(self) -> list[Device]: ...           # adb devices -l
    def probe(self, serial: str) -> DeviceInfo: ...       # getprop ro.build.version.sdk, ro.product.cpu.abilist, ro.kernel.qemu, uname -m, getconf PAGESIZE
    def install_runtime(self, serial, build_dir) -> None: # adb push to /data/local/tmp/inferno, chmod +x
    def push_app(self, serial, local_path, app_id) -> str:
    def launch(self, serial, app_id, env, args) -> ProcessHandle:  # adb shell with process group tracking
    def stream_logs(self, serial, filters) -> Iterator[LogLine]:   # adb logcat -v threadtime
    def collect_crash(self, serial, handle) -> CrashReport:        # tombstones, logcat -b crash
    def sample_stats(self, serial, pid) -> Stats:         # /proc/<pid>/status, /proc/<pid>/stat, dumpsys meminfo
    def forward(self, serial, local, remote) -> None:     # adb forward / adb reverse (debug server, gdbserver/lldb-server)
    def set_config(self, serial, key, value) -> None:     # writes runtime config file on device
```

Data classes: `Device(serial, kind: physical|emulator, state)`, `DeviceInfo(api_level, abis, kernel_arch, page_size, is_emulator)`.

Design notes:
- Always target by serial (`adb -s`), never rely on the single-device default.
- Detect emulators via `ro.kernel.qemu` or serial prefix `emulator-`.
- Page size matters: iOS ARM64 uses 16 KB pages; Android is 4 KB on most devices and 16 KB on newer ones. Mach-O segments are 16 KB aligned, so mapping on 4 KB pages works. Record page size in `DeviceInfo` anyway.
- Debugging: `lldb-server` or `gdbserver` pushed to device and reached with `adb forward`. Start with logging plus tombstones before debugger integration.

Feasibility: **[F1]**.

---

## 4. Module specifications

### A. Mach-O loader (`loader/`) [F1 parsing, F2 loading]
- **Parse:** fat/universal headers, `mach_header_64`, load commands (`LC_SEGMENT_64`, `LC_MAIN`, `LC_LOAD_DYLIB`, `LC_DYLD_INFO_ONLY`, `LC_DYLD_CHAINED_FIXUPS`, `LC_SYMTAB`, `LC_DYSYMTAB`, `LC_BUILD_VERSION`, `LC_CODE_SIGNATURE`, `LC_ENCRYPTION_INFO_64`).
- **Refuse** binaries with `cryptid != 0` (encrypted). This is both a legal line and a correctness line.
- **Load:** reserve a contiguous VA range, copy segments (do not file-mmap executable), apply slide, process rebases and binds (classic opcodes first, chained fixups second), resolve imports against our shim table, run `__mod_init_func` / `__init_offsets`, then jump to `LC_MAIN` entry with a Darwin-shaped stack (`argc, argv, envp, apple[]`).
- **Dependencies:** dylibs in `LC_LOAD_DYLIB` map to our own shim libraries by install-name (`/usr/lib/libSystem.B.dylib`, `/usr/lib/libobjc.A.dylib`, ...). Unknown dylibs fail loudly with the name.
- **Code signature:** parsed for diagnostics only, never enforced or forged.
- **Language:** C++20, libFuzzer harness on the parser. Parsing untrusted binary formats is the classic memory-safety hazard.

### B. Objective-C runtime (`objc/`) [F2]
- Preferred path: port Apple's open-source `objc4` (APSL 2.0 **verify license fit**). It depends on dyld notification hooks, pthread key assumptions, `libdispatch`, os_unfair_lock, etc., which must be shimmed. Darling has done this port; study it for guidance.
- Fallback: minimal own runtime handling `__objc_classlist`, `__objc_catlist`, `__objc_protolist`, `__objc_selrefs`, `__objc_classrefs`, `__objc_superrefs`, `__objc_const`. This is realistic only for the MVP.
- Do **not** use GNUstep `libobjc2` as a drop-in: its class/metadata layout and message-send ABI differ from what Apple-compiled Mach-O objects reference.
- `objc_msgSend` family in arm64 assembly. Tagged pointers and non-pointer `isa` can be disabled initially via environment flags equivalent where the runtime allows.
- ARC: compiler-emitted calls (`objc_retain`, `objc_release`, `objc_autoreleaseReturnValue`, `objc_storeStrong`, ...) are runtime functions, so supporting them is part of the runtime, not a compiler feature.

### C. Swift runtime (`swift/`) [F3 for this project, F1 as a standalone Swift-on-Android fact]
- Swift runtime is open source (Apache 2.0) and Swift on Android is under active development by the Swift Android workgroup **(verify current status)**. But running *Apple-compiled* Swift in a Mach-O needs Darwin ABI specifics: Objective-C interop metadata, `libswiftCore.dylib` install names, and stdlib symbol resolution. Defer to Phase 9; research only until then.

### D. Frameworks (`frameworks/`)
| Framework | Strategy | Tag |
|---|---|---|
| CoreFoundation | Build from open-source CF in swift-corelibs-foundation (Apache 2.0) | F2 |
| Foundation | Reuse swift-corelibs-foundation where possible, but it is Swift-based; an Objective-C-callable surface needs a bridge or a minimal own NSString/NSArray/NSDictionary/NSNumber/NSData/NSLog first | F2 |
| CoreGraphics | Own implementation over Skia or Cairo-class backend; evaluate licenses | F2 |
| CoreAnimation (QuartzCore) | Own layer tree + compositor | F2 |
| CoreText | Own layer over FreeType + HarfBuzz | F2 to F3 |
| UIKit | **Closed source.** Write "UIKit-lite": UIApplication, UIWindow, UIView, UILabel, UIButton, UIViewController. Chameleon (BSD-licensed UIKit for macOS, archived) is a reference for scope | F2 for tiny subset, F4 for full parity |
| AVFoundation | Map small subset to AAudio/MediaCodec | F3 |
| CoreLocation | Map to Android Location via JNI | F2 |
| CoreData | Large; consider SQLite-backed subset or skip | F3 |
| Metal | Translation to Vulkan (MoltenVK in reverse) is a research project of its own | F4 for this team |

### E. Graphics (`graphics/`)
Order: (1) CPU software rasterizer writing into an `ANativeWindow` buffer, (2) GLES compositor, (3) Vulkan, (4) `AHardwareBuffer` zero-copy. Metal translation is explicitly out of MVP scope. SurfaceFlinger is not an API we call; we get a surface via `SurfaceView` and `ANativeWindow`.

### F. OS compatibility (`runtime/`)
| Area | Reality | Tag |
|---|---|---|
| POSIX file/socket/pthread calls | Map libSystem entry points to bionic. Struct layouts and constants differ (errno values, `stat`, `O_*` flags, `sigaction`), needs translation tables | F1 |
| Darwin syscalls | Apps call libSystem, but libSystem itself uses `svc #0x80` with Darwin numbers. Since we replace libSystem, the *app* rarely issues raw syscalls; code that does needs trap handling | F2 |
| Thread-local storage | **Measured (Week 3):** clang for arm64 iOS emits no `TPIDRRO_EL0` access in app code. A `__thread` variable is reached through a descriptor in `__thread_vars` (`ldr x8,[x0]; blr x8`), a function pointer the runtime supplies. `TPIDRRO_EL0` is only read inside Apple's own libSystem/libobjc, which we replace. Remaining work: implement the TLV thunk plus `__thread_data`/`__thread_bss` initial images | F2 (was F3) |
| Mach traps and ports | Kernel feature. On stock Android we cannot load a kernel module. Emulate Mach ports in userspace (a daemon over Unix sockets) | F3 |
| XPC / launchd | Userspace emulation of the small subset the frameworks use | F3 |
| Sandboxing, entitlements | Not enforced by us; entitlements are metadata we read and ignore. Android's own sandbox applies | F1 (as "ignore") |
| Code signing | Not enforced and not forged | n/a |
| Full XNU semantics (Mach VM, kqueue edge cases, etc.) | Would require a VM running a real Darwin kernel, which is not possible legally or technically here | F4 |

**What can be a compat layer:** libc, pthreads, files, sockets, dispatch (libdispatch is open source and portable), run loops. **What needs isolation or is out of reach:** anything depending on real XNU kernel behavior or Apple daemons.

### G. Application interface (`android/`)
Kotlin launcher: scans an app directory for `*.ibapp` bundles (our own packaging: Mach-O + `Info.plist` + resources), shows a list, launches the runtime with a `Surface`. Input: `MotionEvent` to touch events; `KeyEvent` to key events; display scaling by logical points (iOS points x scale). Audio via AAudio. Files confined to the app's sandbox directory mapped as the iOS home directory (`Documents/`, `Library/`, `tmp/`).

---

## 5. CPU architecture matrix

| Host Android | iOS binary | Native? | What is needed |
|---|---|---|---|
| ARM64 physical | ARM64 | Yes (CPU) | Loader + OS compat only |
| ARM64 emulator (Apple Silicon Mac host, or ARM64 image) | ARM64 | Yes (CPU) | Same. **Start here** |
| x86-64 emulator | ARM64 | No | Need ARM64 instruction translation: embed a user-mode emulator (QEMU user-mode, or Unicorn/dynarmic-class engines, **license and performance evaluation required**), or build fixtures for x86-64 for runtime-only testing |
| Android's built-in ARM translation (Houdini/libndk_translation) on x86 images | ARM64 Android code | Only for Android ARM libs inside APKs, not for our loader's Darwin-specific tricks | Not a plan; do not depend on it |

Note: an x86-64 build of the loader can run *x86-64 Mach-O* fixtures (compile with `-target x86_64-apple-ios-simulator`-style triple). That is useful for testing loader logic on x86 hosts but proves nothing about arm64 behavior.

---

## 6. Technology selection

| Subsystem | Language | Reason |
|---|---|---|
| Loader, parser | C++20 | Inline asm, mmap/mprotect, tight control; fuzzable |
| objc runtime | C/C++ + arm64 asm | Matches upstream objc4 |
| Frameworks (CF/Foundation/CG/UIKit-lite) | C/Objective-C/C++ | Must expose Objective-C-visible classes |
| Mach/XPC emulation daemon | Rust (later) | Concurrency + memory safety in IPC code |
| Android launcher | Kotlin | Standard |
| Native bridge | JNI + C++ | Standard |
| ADB service, test automation | Python 3.11 | Fast iteration |
| Build | CMake (+ Gradle externalNativeBuild) | NDK-native, one tool for both modes |
| Fixture compilation | clang + `ld64.lld` | LLD has a Mach-O backend, so no Apple linker/SDK required |

---

## 7. Test binaries without an Apple SDK

Fixtures are compiled on Linux/macOS with upstream LLVM:

```bash
clang -target arm64-apple-ios14.0 -fobjc-runtime=ios-14.0 -fobjc-arc -ffreestanding \
      -nostdlib -I tests/fixtures/include -c hello.m -o hello.o
ld64.lld -arch arm64 -platform_version ios 14.0 14.0 -undefined dynamic_lookup \
         -o hello hello.o   # flags to be validated against current LLD
```

Fixtures include only our own minimal headers (`NSObject`, `NSLog` prototype) so no Apple SDK is involved. Exact flags are **(verify)** in Phase 3.

---

## 8. Repository structure

```
iosport-claude/
  runtime/        Process coordination, libSystem shim, Mach/XPC emulation
  loader/         Mach-O parser + loader (C++20)
  objc/           Objective-C runtime port
  swift/          Swift runtime research (Phase 9)
  frameworks/     CoreFoundation, Foundation, CoreGraphics, QuartzCore, UIKit-lite
  graphics/       Software rasterizer, GLES/Vulkan backends
  android/        Kotlin launcher app + JNI bridge
  adb/            Host ADB management service (Python)
  emulator/       AVD profiles, boot/snapshot scripts
  tests/          unit/, runtime/, frameworks/, bench/, fixtures/ (sources only)
  tools/          macho-dump, fixture build scripts, coverage reports
  documentation/  This plan, ADRs
```

---

## 9. Dependency graph

```
adb ───────────────► (deploys) runtime, android
android ──JNI──► runtime ──► loader ──► objc ──► frameworks/CoreFoundation
                      │                              └► frameworks/Foundation
                      └► libSystem shim                      └► CoreGraphics ► QuartzCore ► UIKit-lite
                                                                     └──────────► graphics/
tests ──► everything (fixtures built by tools/)
swift ──► objc, frameworks (late)
```

Build order: loader → libSystem shim → objc → CoreFoundation → Foundation → (graphics) → UIKit-lite.

---

## 10. Roadmap

### Phase 1: Research and architecture
- **Objectives:** this document; ADRs on objc4 vs own runtime, TLS strategy, x86-64 policy.
- **Implementation:** read Darling's arm64 notes, objc4 source, dyld source (Mach-O fixups), LLD Mach-O docs.
- **Tools:** git, clang/lld, Android Studio, NDK.
- **Difficulties:** sparse documentation of Darwin arm64 ABI corners; use public Mach-O headers and open-source dyld as the spec.
- **Testing:** n/a. **Done when:** ADRs written; TLS question has a chosen experiment.

### Phase 2: Android integration and ADB management
- **Objectives:** `AdbService` above + "hello from native" running in both modes.
- **Modules:** `adb/inferno_adb/`, `android/app/`, `runtime/main.cpp` (prints arch, page size).
- **Dependencies:** Android SDK platform-tools, NDK r26+ **(verify)**, Python 3.11.
- **Difficulties:** device authorization prompts, emulator boot waits, SELinux denials (check `adb logcat | grep avc`).
- **Testing:** pytest with a mocked `adb` plus a real-emulator integration test.
- **Done when:** one command builds, pushes, runs, and returns stdout on ARM64 emulator and one physical device.

### Phase 3: Mach-O inspection and analysis
- **Objectives:** `macho-dump` and loader library parsing.
- **Modules:** `loader/macho/{header,load_commands,fixups,symbols}.cpp`, `tools/macho-dump`.
- **Difficulties:** chained fixups format; fat binaries; endianness checks.
- **Testing:** golden output versus `llvm-objdump --macho` / `llvm-readobj`; libFuzzer corpus.
- **Done when:** matches llvm tools on all fixtures; fuzz run clean for a set duration.

### Phase 4: Objective-C runtime
- **Objectives:** register classes/selectors/categories from a loaded image; `objc_msgSend` works.
- **Modules:** `objc/runtime/*`, `objc/arch/arm64/msgSend.S`.
- **Difficulties:** dyld notification hook shimming; method caches; tagged pointers off.
- **Testing:** fixture classes with inheritance, categories, protocols, KVC-free; compare behavior with expected output.
- **Done when:** fixture calls methods, subclass overrides, `super` works.

### Phase 5: Minimal Foundation
- **Objectives:** `NSObject`, `NSString`, `NSArray`, `NSDictionary`, `NSNumber`, `NSData`, `NSLog` → logcat.
- **Modules:** `frameworks/CoreFoundation`, `frameworks/Foundation`.
- **Difficulties:** toll-free bridging; CF's dependency on ICU/other libs; string encodings.
- **Testing:** unit tests per class; run-loop deferred.
- **Done when:** fixtures using these classes produce expected logcat lines.

### Phase 6: Basic application execution
- **Objectives:** `main()` of a self-built app runs end-to-end under the loader (**the MVP**, see section 12).
- **Modules:** `runtime/libsystem/*`, `runtime/launcher/*`.
- **Difficulties:** TLS, `dyld`-style APIs apps call (`_dyld_get_image_*`), `atexit`, `__stack_chk`, `os_log`.
- **Testing:** ADB-driven automation on emulator + device.
- **Done when:** automated test passes in CI against an emulator image.

### Phase 7: UIKit compatibility and rendering
- **Objectives:** `UIApplicationMain`, a window, views, a label, drawn via software rasterizer into a `Surface`.
- **Modules:** `frameworks/{CoreGraphics,QuartzCore,UIKit}`, `graphics/software`.
- **Difficulties:** run loop and display link; text rendering; layout semantics.
- **Testing:** screenshot diffs (`adb exec-out screencap`) against references.
- **Done when:** a view hierarchy with a colored view and a label renders.

### Phase 8: Graphics, audio, input
- **Objectives:** touch events → `UIEvent`; GLES/Vulkan compositor; AAudio output.
- **Difficulties:** coordinate scaling, multi-touch, latency, lifecycle (pause/resume).
- **Testing:** scripted `adb shell input tap/swipe`; frame time benchmarks.
- **Done when:** a tappable button changes state; audio tone plays.

### Phase 9: Swift
- **Objectives:** research then a self-built Swift hello-world. Possibly Swift apps compiled against our own stdlib build.
- **Difficulties:** metadata layout, Objective-C interop, stdlib linking. **[F3]**.
- **Done when:** Swift fixture with a class and a protocol runs.

### Phase 10: Breadth and optimization
- **Objectives:** coverage report driven expansion; performance (msgSend caches, compositor).
- **Done when:** documented supported-API list and benchmark baselines.

---

## 11. Testing strategy

- **Environments:** AVD arm64-v8a (primary), x86-64 AVD (loader logic only), one physical ARM64 phone.
- **Layers:** unit (parser, fixups, tables), runtime (fixture binaries under the loader), framework (per-class behavioral tests), performance (startup time, msgSend throughput, frame time), crash reporting (tombstone + logcat capture by `AdbService.collect_crash`).
- **Orchestration:** pytest drives `AdbService`; each test builds fixture → pushes → runs → asserts on stdout/logcat/exit code.
- **Sanitizers:** ASan/UBSan builds of loader on host; HWASan on Android where supported.
- **Rule:** every fixture has source in `tests/fixtures/` and is built from it.

---

## 12. Major risks

1. **Apple-built system code touching `TPIDRRO_EL0`**, downgraded after the Week 3 experiment: it affects only Apple's own binaries, which we never load. App code uses TLV descriptors we can implement. Re-check when objc4 is ported.
2. **Closed-source UIKit/CoreAnimation/CoreText**, caps compatibility; scope is UIKit-lite.
3. **objc4 port complexity**, dyld coupling.
4. **Android execution restrictions**, SELinux, W^X, per-API behavior.
5. **Mach IPC without a kernel**, userspace emulation limits fidelity.
6. **Licensing**, APSL, Apple SDK terms, trademark use.
7. **x86-64 emulators**, require ISA translation.
8. **Swift ABI**, deep coupling to Apple platforms.

---

## 13. MVP definition

> On an ARM64 Android emulator, `adb`-driven: build a ~40-line Objective-C command-line app (our source, no SDK), run it through InfernoBridge so that it defines a class hierarchy, sends messages, creates `NSString`/`NSArray` objects, calls `NSLog`, and exits 0, with output visible in `adb logcat` and test assertions passing automatically.

Explicitly **not** in the MVP: UIKit, graphics, Swift, audio, x86-64 emulators, App Store apps.

---

## 14. First 30 days

**Week 1: Foundation and ADB**
- Create repo, CI skeleton, CMake toplevel; Android SDK/NDK/emulator (ARM64 image) installed.
- `adb/` service: `list_devices`, `probe`, `push`, `launch`, `stream_logs` with tests.
- "Hello" native binary pushed and run in Dev mode; record API level, ABI, page size.

**Week 2: Mach-O**
- Fixture build script with clang + `ld64.lld`; first fixture compiled.
- Mach-O header/load-command parser; `macho-dump`; compare to `llvm-objdump`.
- ADR: objc4 vs own runtime.

**Week 3: Loader**
- Segment mapping into anonymous memory; rebases; binds against a stub symbol table.
- Run a freestanding fixture (no ObjC) that calls one imported `_puts`-like symbol and returns.
- **TLS experiment:** compile a fixture that uses thread-locals; inspect emitted `mrs` instructions; decide strategy.

**Week 4: Objective-C**
- Register classes/selectors from `__objc_*` sections; minimal `objc_msgSend`.
- Fixture with `@interface/@implementation`, one subclass, one `super` call.
- Documentation of gaps; decide go/no-go for objc4 port in Phase 4.

---

## 15. Implementation plan for the first prototype

1. `tools/build-fixtures.sh` produces `hello_c` (no ObjC), then `hello_objc`.
2. `loader/` library: `MachOImage::parse(bytes)` → `LoadPlan`; `Loader::map(plan)`; `Loader::bind(symbols)`; `Loader::run()`.
3. `runtime/main.cpp`: `inferno-run <file> [args]`, wires loader to a symbol table containing libSystem shims (`puts`, `write`, `malloc`, `free`, `exit`, `__stack_chk_*`).
4. `objc/`: minimal runtime registered into the symbol table (`objc_msgSend`, `objc_alloc`, `objc_release`, ...).
5. `frameworks/Foundation`: `NSLog` → `__android_log_print`.
6. `adb/` + pytest runs steps above on an ARM64 emulator and asserts logcat content.

Each step ends with: design note, interface header, complete buildable code, build command, ADB command, expected output, troubleshooting. I'll produce those per step, starting with `AdbService` and the Mach-O parser.


---

## 16. Findings log

**Week 2**
- ld64.lld (LLVM 18) produces classic dyld-info opcodes when targeting iOS 14 and chained fixups (pointer format 2, import format 1) when linked with `-fixup_chains` at iOS 16. Both decoders are implemented and fixture-tested.
- Lazy-bind streams never emit `SET_TYPE`; the type is implicitly "pointer".
- Fixture binaries need `dyld_stub_binder` from the libSystem stub when lazy binding is used.

**Week 3**
- The loader maps segments into anonymous memory, applies rebases then binds, then sets final protections. Lazy pointers are bound eagerly, so `dyld_stub_binder` is a shim that aborts if ever called.
- A lazy pointer slot is both rebased and bound; binds must be applied last.
- All three fixtures execute through the loader on an emulated arm64 CPU (QEMU user mode) with correct output and exit codes. This validates the loading logic, not Android specifics: execution under Android's SELinux and real hardware is verified separately (see README).
- Thread-locals: see the TLS row in section 4F. Not yet implemented in the runtime.
- Variadic functions (printf family) use a different argument convention on Darwin arm64 than AAPCS64, so they need dedicated shims.
- Robustness: UBSan found a misaligned-store bug reachable from hostile input; fixed with memcpy-based access. Fuzzing covers parse, fixup decoding and the loader's mapping code.
