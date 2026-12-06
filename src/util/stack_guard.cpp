// stack_guard.cpp: where the current thread's stack ends, per platform. See stack_guard.h.
#include "stack_guard.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

std::uintptr_t nativeStackLowLimit() {
    ULONG_PTR lowLimit = 0, highLimit = 0;
    GetCurrentThreadStackLimits(&lowLimit, &highLimit); // the reserved range of this thread's stack; it grows down towards lowLimit
    return static_cast<std::uintptr_t>(lowLimit);
}
#else
#include <sys/resource.h>

std::uintptr_t nativeStackLowLimit() {
    // The stack's top is taken to be where this is first called (the few frames above it are covered by the reserve), and its size is the soft limit.
    char marker;
    const std::uintptr_t top = reinterpret_cast<std::uintptr_t>(&marker);
    rlimit limit;
    if (getrlimit(RLIMIT_STACK, &limit) != 0 || limit.rlim_cur == RLIM_INFINITY) return 0; // unknown or unlimited: never fire
    const std::uintptr_t size = static_cast<std::uintptr_t>(limit.rlim_cur);
    return size < top ? top - size : 0;
}
#endif