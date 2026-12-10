// stack_guard.h: a safety net for the tree-walker, which recurses on the C++ stack. The language's call depth limit (call_limit.h) normally stops runaway recursion first, but how many calls fit in the stack depends on the platform, the build type and the stack size the program was given, so this checks the stack itself: when less than a fixed reserve is left, a call fails with the same catchable "Stack overflow" error instead of crashing the whole process.
// The check is one address comparison; the stack's limit is looked up once (in stack_guard.cpp, which is the only file that includes the operating system's headers, so their macros can't leak into the rest of the program).
#pragma once
#include <cstddef>
#include <cstdint>
#if defined(_MSC_VER)
#include <intrin.h>
#endif

// The address of the current function's frame (not of a local variable: under AddressSanitizer locals can live on a separate heap-allocated "fake stack", which says nothing about how much real stack is left).
#if defined(_MSC_VER)
inline std::uintptr_t currentFrameAddress() { return reinterpret_cast<std::uintptr_t>(_AddressOfReturnAddress()); }
#else
inline __attribute__((always_inline)) std::uintptr_t currentFrameAddress() { return reinterpret_cast<std::uintptr_t>(__builtin_frame_address(0)); }
#endif

// Stack left unused when the guard fires: room for the unwinding and for the frames of the call that is being refused.
constexpr std::uintptr_t kStackReserve = 256 * 1024;

// The lowest address the current thread's stack may grow down to, or 0 if that can't be found (then the guard never fires). Defined in stack_guard.cpp; called once.
std::uintptr_t nativeStackLowLimit();

inline bool nativeStackNearlyExhausted() {
    static const std::uintptr_t low = nativeStackLowLimit();
    const std::uintptr_t here = currentFrameAddress();
    return low != 0 && here < low + kStackReserve;
}