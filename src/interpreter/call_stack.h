// call_stack.h: the tree-walker's record of which user functions are running, for stack traces. One stack for the whole process, shared by the main script's interpreter and the interpreters that run imported files.
// Each frame says WHERE it is (its label) and the line of the CALL that made it (in the caller). A frame is popped when its function returns normally; when a runtime error passes through, the frames stay, so whoever finally handles the error (a `try`, or interpret() at the top level) can read the whole stack as it was when the error was raised, and then cuts the stack back.
#pragma once
#include <exception>
#include <string>
#include <vector>

struct CallInfo {
    std::string where;
    int callLine;
};

inline std::vector<CallInfo>& callStack() {
    static std::vector<CallInfo> stack;
    return stack;
}

// The line of the call expression being dispatched right now: what a function entered through it records as its callLine (including a callback a built-in such as sort() calls, which has no call expression of its own).
inline int& currentCallLine() {
    static int line = 0;
    return line;
}

struct CallLineScope {
    int saved;
    explicit CallLineScope(int line) : saved(currentCallLine()) { currentCallLine() = line; }
    ~CallLineScope() { currentCallLine() = saved; }
};

// A frame is popped when its scope ends normally (or by `return`), and left on the stack when an exception (a runtime error) is passing through, for the handler to read. The scope tells the two apart by itself, with std::uncaught_exceptions(), rather than with a `catch (...) { keep(); throw; }` in every caller: on Windows (MSVC) a catch block runs on top of the stack that threw, so a catch-and-rethrow at each level of a deep recursion piles up handler frames while the error unwinds, and runs the stack out (an initializer recursing 1000 deep did). Destructors don't have that problem.
class CallFrameScope {
public:
    explicit CallFrameScope(std::string where, int callLine = -1) : depth(callStack().size()), exceptionsAtEntry(std::uncaught_exceptions()) {
        callStack().push_back(CallInfo{std::move(where), callLine < 0 ? currentCallLine() : callLine});
    }
    ~CallFrameScope() {
        bool errorPassingThrough = std::uncaught_exceptions() > exceptionsAtEntry;
        if (!errorPassingThrough && callStack().size() > depth) callStack().resize(depth);
    }
private:
    size_t depth;
    int exceptionsAtEntry;
};