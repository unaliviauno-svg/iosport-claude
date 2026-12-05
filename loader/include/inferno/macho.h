// Mach-O parser. Pure parsing: no mapping, no execution, no file I/O.
// All reads are bounds-checked; malformed input yields an error string, never UB.
// Constants below are our own definitions of the public file-format values.
#pragma once
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace inferno::macho {

// ---- format constants -------------------------------------------------
inline constexpr uint32_t MH_MAGIC_64 = 0xfeedfacf;
inline constexpr uint32_t MH_CIGAM_64 = 0xcffaedfe;   // big-endian 64-bit (unsupported)
inline constexpr uint32_t MH_MAGIC_32 = 0xfeedface;   // 32-bit (unsupported)
inline constexpr uint32_t FAT_MAGIC = 0xcafebabe;     // stored big-endian on disk
inline constexpr uint32_t FAT_MAGIC_64 = 0xcafebabf;

inline constexpr uint32_t CPU_ARCH_ABI64 = 0x01000000;
inline constexpr uint32_t CPU_TYPE_X86_64 = 7 | CPU_ARCH_ABI64;
inline constexpr uint32_t CPU_TYPE_ARM64 = 12 | CPU_ARCH_ABI64;

inline constexpr uint32_t MH_OBJECT = 1, MH_EXECUTE = 2, MH_DYLIB = 6, MH_DYLINKER = 7, MH_BUNDLE = 8;

inline constexpr uint32_t LC_REQ_DYLD = 0x80000000;
inline constexpr uint32_t LC_SEGMENT_64 = 0x19;
inline constexpr uint32_t LC_SYMTAB = 0x2;
inline constexpr uint32_t LC_UNIXTHREAD = 0x5;
inline constexpr uint32_t LC_DYSYMTAB = 0xb;
inline constexpr uint32_t LC_LOAD_DYLIB = 0xc;
inline constexpr uint32_t LC_ID_DYLIB = 0xd;
inline constexpr uint32_t LC_LOAD_DYLINKER = 0xe;
inline constexpr uint32_t LC_LAZY_LOAD_DYLIB = 0x20;
inline constexpr uint32_t LC_DYLD_INFO = 0x22;
inline constexpr uint32_t LC_VERSION_MIN_MACOSX = 0x24;
inline constexpr uint32_t LC_VERSION_MIN_IPHONEOS = 0x25;
inline constexpr uint32_t LC_FUNCTION_STARTS = 0x26;
inline constexpr uint32_t LC_DATA_IN_CODE = 0x29;
inline constexpr uint32_t LC_SOURCE_VERSION = 0x2a;
inline constexpr uint32_t LC_ENCRYPTION_INFO_64 = 0x2c;
inline constexpr uint32_t LC_BUILD_VERSION = 0x32;
inline constexpr uint32_t LC_UUID = 0x1b;
inline constexpr uint32_t LC_CODE_SIGNATURE = 0x1d;
inline constexpr uint32_t LC_SEGMENT_SPLIT_INFO = 0x1e;
inline constexpr uint32_t LC_LOAD_WEAK_DYLIB = 0x18 | LC_REQ_DYLD;
inline constexpr uint32_t LC_RPATH = 0x1c | LC_REQ_DYLD;
inline constexpr uint32_t LC_REEXPORT_DYLIB = 0x1f | LC_REQ_DYLD;
inline constexpr uint32_t LC_DYLD_INFO_ONLY = 0x22 | LC_REQ_DYLD;
inline constexpr uint32_t LC_LOAD_UPWARD_DYLIB = 0x23 | LC_REQ_DYLD;
inline constexpr uint32_t LC_MAIN = 0x28 | LC_REQ_DYLD;
inline constexpr uint32_t LC_DYLD_EXPORTS_TRIE = 0x33 | LC_REQ_DYLD;
inline constexpr uint32_t LC_DYLD_CHAINED_FIXUPS = 0x34 | LC_REQ_DYLD;

inline constexpr uint32_t S_ZEROFILL = 0x1, S_GB_ZEROFILL = 0xc, S_THREAD_LOCAL_ZEROFILL = 0x12;

inline constexpr uint32_t PLATFORM_MACOS = 1, PLATFORM_IOS = 2, PLATFORM_TVOS = 3,
                          PLATFORM_WATCHOS = 4, PLATFORM_MACCATALYST = 6, PLATFORM_IOSSIMULATOR = 7;

// ---- parsed structures -------------------------------------------------
struct LoadCommandInfo {
    uint32_t cmd = 0;
    uint32_t size = 0;
    uint64_t offset = 0;  // offset within the slice
};

struct Section {
    std::string name, segment;
    uint64_t addr = 0, size = 0;
    uint32_t offset = 0, align = 0, flags = 0, reserved1 = 0, reserved2 = 0;
    uint32_t type() const { return flags & 0xff; }
    bool zerofill() const {
        return type() == S_ZEROFILL || type() == S_GB_ZEROFILL || type() == S_THREAD_LOCAL_ZEROFILL;
    }
};

struct Segment {
    std::string name;
    uint64_t vmaddr = 0, vmsize = 0, fileoff = 0, filesize = 0;
    int32_t maxprot = 0, initprot = 0;
    uint32_t flags = 0;
    std::vector<Section> sections;
};

struct Dylib {
    uint32_t cmd = 0;       // LC_LOAD_DYLIB, LC_LOAD_WEAK_DYLIB, ...
    std::string path;       // install name
    uint32_t current_version = 0, compat_version = 0;
};

struct LinkeditRange {
    uint32_t offset = 0, size = 0;
    bool present() const { return size != 0; }
};

struct DyldInfo {
    LinkeditRange rebase, bind, weak_bind, lazy_bind, exports;
};

struct Symtab {
    uint32_t symoff = 0, nsyms = 0, stroff = 0, strsize = 0;
};

struct BuildVersion {
    uint32_t platform = 0, minos = 0, sdk = 0;  // versions encoded xxxx.yy.zz
};

struct EntryPoint {
    uint64_t entryoff = 0;   // offset of main() from the start of __TEXT
    uint64_t stacksize = 0;
};

struct Image {
    // Slice location within the input file (non-zero offset for fat files).
    uint64_t slice_offset = 0, slice_size = 0;

    uint32_t cputype = 0, cpusubtype = 0, filetype = 0, ncmds = 0, sizeofcmds = 0, flags = 0;
    std::vector<LoadCommandInfo> commands;
    std::vector<Segment> segments;
    std::vector<Dylib> dylibs;
    std::vector<std::string> rpaths;
    std::string dylinker;
    std::optional<EntryPoint> entry;
    std::optional<std::array<uint8_t, 16>> uuid;
    std::optional<BuildVersion> build_version;
    std::optional<uint32_t> cryptid;          // LC_ENCRYPTION_INFO_64
    std::optional<DyldInfo> dyld_info;        // classic opcode-based fixups
    std::optional<Symtab> symtab;
    LinkeditRange chained_fixups, exports_trie, function_starts, code_signature;

    bool encrypted() const { return cryptid.has_value() && *cryptid != 0; }
    bool uses_chained_fixups() const { return chained_fixups.present(); }
    const Segment *find_segment(const std::string &name) const;
    // Lowest and highest vm address of all segments except __PAGEZERO. {0,0} if none.
    std::pair<uint64_t, uint64_t> vm_extent() const;
    // Reasons this image must not be loaded by InfernoBridge; empty string means OK.
    std::string loadability_error() const;
};

struct ParseResult {
    std::optional<Image> image;
    std::string error;
    explicit operator bool() const { return image.has_value(); }
};

// Parse a Mach-O file image. For fat files the slice matching `preferred_cputype` is chosen.
ParseResult parse(std::span<const uint8_t> file, uint32_t preferred_cputype = CPU_TYPE_ARM64);

const char *load_command_name(uint32_t cmd);
const char *cpu_type_name(uint32_t cputype);
const char *file_type_name(uint32_t filetype);
const char *platform_name(uint32_t platform);

}  // namespace inferno::macho
