// Week-1 probe: confirms we can run native code on the target and records
// the facts the loader design depends on (arch, page size, API level).
#include <cstdio>
#include <sys/utsname.h>
#include <unistd.h>

int main() {
    utsname u{};
    uname(&u);
    std::printf("InfernoBridge hello\n");
    std::printf("sysname=%s\n", u.sysname);
    std::printf("machine=%s\n", u.machine);
    std::printf("pagesize=%ld\n", sysconf(_SC_PAGESIZE));
    std::printf("pointer_bits=%zu\n", sizeof(void *) * 8);
#ifdef __ANDROID__
    std::printf("android_api_built_for=%d\n", __ANDROID_API__);
#endif
#if defined(__aarch64__)
    std::printf("compiled_arch=arm64\n");
#elif defined(__x86_64__)
    std::printf("compiled_arch=x86_64\n");
#endif
    return 0;
}
