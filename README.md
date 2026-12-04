# iosport-claude (InfernoBridge)

> **AI-generated project notice:** This repository's plan, documentation, and scaffolding were written by an AI (Claude, made by Anthropic) at the direction of the repository owner. Nothing here has been independently audited. Technical claims marked "(verify)" in the documentation are unconfirmed and must be tested before being relied on. Expect errors, and review all code before use.

An experimental compatibility environment for running **self-built** iOS (ARM64 Mach-O) applications on Android devices and ADB-compatible emulators.

**Status:** Phase 1 (research and architecture). Nothing runs yet.

## Documentation
- [Architecture and research plan](documentation/ARCHITECTURE.md): design, roadmap, MVP, risks, first 30 days.

## Repository layout
| Directory | Purpose |
|---|---|
| `runtime/` | Process coordination, libSystem shim, Mach/XPC emulation |
| `loader/` | Mach-O parser and loader |
| `objc/` | Objective-C runtime port |
| `swift/` | Swift runtime research |
| `frameworks/` | Foundation, CoreFoundation, CoreGraphics, UIKit-lite |
| `graphics/` | Rendering backends |
| `android/` | Kotlin launcher app and JNI bridge |
| `adb/` | Host-side ADB management service |
| `emulator/` | Emulator profiles and automation |
| `tests/` | Unit, runtime, framework, and benchmark tests |
| `tools/` | Mach-O inspector, fixture build scripts |
| `documentation/` | Plans and design decisions |

## Ground rules
- Only run binaries we compiled ourselves from source we wrote.
- No code-signing bypasses, no extracted signing keys, no App Store or FairPlay-encrypted binaries.
- No Apple SDKs, dyld caches, or proprietary framework binaries in this repo.

## License
Not yet chosen.
