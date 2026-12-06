// call_limit.h: how deeply user functions may call each other. Both engines enforce the same limit, so a runaway recursion is an ordinary, catchable runtime error ("Stack overflow") in each, instead of a crash of the tree-walker's C++ stack or the VM running out of memory.
// What is counted: the user-function calls (functions, methods, getters, initializers, callbacks) and imported files' top-level code that are running at once, not the main script itself. The tree-walker's callStack() size and the VM's frames.size() - 1 are exactly that number.
#pragma once
#include <cstddef>
#include <string>

#ifndef MYLANG_MAX_CALL_DEPTH
#define MYLANG_MAX_CALL_DEPTH 1000 // (a build can override it with -DMYLANG_MAX_CALL_DEPTH=N, for testing)
#endif

constexpr size_t kMaxCallDepth = MYLANG_MAX_CALL_DEPTH;

inline std::string stackOverflowMessage() {
    return "Stack overflow: more than " + std::to_string(kMaxCallDepth) + " nested calls.";
}