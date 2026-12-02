#include <cstdint>
#include <cstring>
#include <sys/syscall.h>
#include <sys/types.h>

#include "../import.h"

#if !defined(__aarch64__)
#error "Build this fixture for AArch64"
#endif

// A non-trivial result mirrors the SDK's indirect return even though it fits
// in two registers. The fixture definitions let the compiler set the ABI.
struct SdkResult {
    shared_ptr value;
    ~SdkResult() {}
};
static_assert(sizeof(SdkResult) == sizeof(shared_ptr), "SDK result storage");

namespace {
int object, control, session;
union std_string inputs[8];

// The fixture runs under a Linux kernel without libc or a runtime loader.
[[noreturn]] void finish(bool passed) {
    constexpr char success[] = "ARM64_SRET_ABI_PASSED\n";
    constexpr char failure[] = "ARM64_SRET_ABI_FAILED\n";
    register long arg0 __asm__("x0") = passed ? 1 : 2;
    register const char* arg1 __asm__("x1") = passed ? success : failure;
    register size_t arg2 __asm__("x2") = passed ? sizeof(success) - 1 : sizeof(failure) - 1;
    register long syscall_number __asm__("x8") = SYS_write;
    __asm__ volatile("svc #0" : "+r"(arg0) : "r"(arg1), "r"(arg2), "r"(syscall_number) : "memory");
    arg0 = passed ? 0 : 1;
    syscall_number = SYS_exit;
    __asm__ volatile("svc #0" : : "r"(arg0), "r"(syscall_number) : "memory");
    __builtin_unreachable();
}
}

SdkResult sdk_instance() __asm__("_ZN17storeservicescore10DeviceGUID8instanceEv");

SdkResult sdk_instance() {
    return {{&object, &control}};
}

SdkResult sdk_get_key(void*, union std_string*, union std_string*,
                     union std_string*, union std_string*, union std_string*,
                     union std_string*, union std_string*, union std_string*)
    __asm__("_ZN21SVFootHillSessionCtrl16getPersistentKeyERKNSt6__ndk112basic_stringIcNS0_11char_traitsIcEENS0_9allocatorIcEEEES8_S8_S8_S8_S8_S8_S8_");

SdkResult sdk_get_key(void* owner, union std_string* first, union std_string* second,
                     union std_string* third, union std_string* fourth, union std_string* fifth,
                     union std_string* sixth, union std_string* seventh, union std_string* eighth) {
    if (owner != &session) finish(false);
    union std_string* actual[] = {first, second, third, fourth, fifth, sixth, seventh, eighth};
    for (size_t i = 0; i < sizeof(actual) / sizeof(actual[0]); ++i) {
        if (actual[i] != &inputs[i]) finish(false);
    }
    return {{&control, &object}};
}

extern "C" [[noreturn]] void _start() {
    // Link with --gc-sections. This fixture provides only the two original
    // symbols it calls, so no SDK libraries or Bionic loader are needed.
    shared_ptr result{};
    _ZN17storeservicescore10DeviceGUID8instanceEv(&result);
    if (result.obj != &object || result.ctrl_blk != &control) finish(false);
    _ZN21SVFootHillSessionCtrl16getPersistentKeyERKNSt6__ndk112basic_stringIcNS0_11char_traitsIcEENS0_9allocatorIcEEEES8_S8_S8_S8_S8_S8_S8_(
        &result, &session, &inputs[0], &inputs[1], &inputs[2], &inputs[3],
        &inputs[4], &inputs[5], &inputs[6], &inputs[7]);
    finish(result.obj == &control && result.ctrl_blk == &object);
}
