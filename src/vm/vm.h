// vm.h: the bytecode interpreter loop itself. Reads one instruction at a time from a Chunk and acts on it using a small value stack for intermediate results
// no tree-walking, no AST, no recursion, no call stack, no closures, no environments: just a flat array of bytes and a stack of values.
#pragma once
#include <vector>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <memory>
#include "chunk.h"
#include "vm_function.h"
#include "vm_closure.h"
#include "vm_upvalue.h"
#include "vm_module.h"
#include "../util/trace.h"

enum class InterpretResult {
    OK,
    COMPILE_ERROR,
    RUNTIME_ERROR,
};

struct CallFrame {
    std::shared_ptr<VMClosure> closure;
    size_t ip = 0;          // instruction pointer, an index into closure->function->chunk.code
    size_t stackBase = 0;   // index into VM::stack where THIS call's slot 0 begins
    std::shared_ptr<VMModule> importedModule; // set only on the frame that runs an imported file's top-level code: when it returns, the module (not nil) is the result, and it is cached
    int argCount = 0;       // how many arguments the call passed (the missing ones were padded with nil; OP_JUMP_IF_ARG uses this to tell which parameters need their default)
};

class VM {
public:
    VM(); // defines the native functions (see vm_stdlib.cpp) as globals
    ~VM(); // drops every root and runs a last collection, so even reference cycles are freed when the VM goes away
    // Compiles and runs `source` in one call: convenience entry point matching how main.cpp invokes the tree-walking interpreter.
    InterpretResult interpret(const std::string& source);

    // Calls a script value (closure, native, bound method or class) from inside a native function and waits for its result: this is how map/filter/reduce/sort call the function they were given. Returns false if the call failed; the error has then ALREADY been reported (see errorReported), so the native must just return false without setting its own error message.
    // Only valid while a native is running, i.e. while run() is on the C++ stack.
    bool callFunction(const VMValue& callee, const std::vector<VMValue>& args, VMValue& result);

    // Raises `value` as a runtime error from inside a native (error(value) is one): the native then returns false, and the error is delivered to the innermost `try`, or printed if there is none.
    void raiseError(const VMValue& value);

    // A new instance of the built-in error class `className` (AssertionError, ...) with `message` set: what assert() raises. If there is no such class, the message itself.
    VMValue makeErrorObject(const std::string& className, const VMValue& message);

    // The VM that is currently executing (set for the duration of interpret()). Natives are plain functions with no VM parameter, so they find the VM through this.
    static VM* active();

    // Relative import paths resolve against this directory (the top-level script's directory, or "." in the REPL). Without it, `import` is a runtime error, as in the tree-walker.
    void setModuleBaseDir(const std::string& dir);

private:
    std::vector<VMValue> stack;
    std::vector<CallFrame> frames;

    // Every upvalue currently referring to a stack slot that's still live 
    std::vector<std::shared_ptr<VMUpvalue>> openUpvalues;

    // The main script's module; its globals are the "global variables" of the top-level script (flat, keyed by name: globals never had real lexical scoping, only locals did).
    // It outlives every REPL line. Imported files get their own VMModule, found through moduleCache.
    std::shared_ptr<VMModule> mainModule;
    // The built-in error classes by name (see util/error_classes.h), found once after the prelude that defines them has run. A typed catch compares against these, not against the global variables of the same names, which a program may reassign. Held here by shared_ptr, which the collector counts as a root.
    std::unordered_map<std::string, std::shared_ptr<VMClass>> errorClasses;
    void installErrorClasses();

    std::string moduleBaseDir;
    bool hasModuleBaseDir = false;
    std::unordered_map<std::string, std::shared_ptr<VMModule>> moduleCache; // resolved path -> module, filled when a file finishes loading
    std::unordered_set<std::string> currentlyLoading;                        // resolved paths whose top-level code is running now (circular-import detection)
    std::string resolveModulePath(const std::string& path, const VMModule* importer) const;

    // The globals table of the code that is running right now: the module its closure was created in.
    std::unordered_map<std::string, VMValue>& currentGlobals() { return currentFrame().closure->module->globals; }

    // Runs instructions until the call frame that was on top when run() was entered has returned: `baseFrames` is the number of frames at that moment, 0 for the whole program. A nested call from a native (callFunction) uses a larger value and gets its result left on the stack.
    InterpretResult run(size_t baseFrames = 0);
    InterpretResult runLoop(size_t baseFrames); // the instruction loop; returns RUNTIME_ERROR with an error pending

    // One active `try`: what to restore when an error is raised inside it.
    struct TryHandler {
        size_t frameCount;  // frames.size() when the try began: the handler belongs to frame frameCount - 1
        size_t stackHeight; // stack.size() then: everything above it is discarded, and the error value is pushed in its place
        size_t catchIp;     // where the catch block starts, in the frame that ran the try
        bool wantsInfo;     // the catch has a second variable: push the error's {"kind", "line", "trace"} map after the error value
        bool isFinally;     // the catch-all handler of a try/finally: store the error in the try's two hidden slots instead of pushing it
    };
    std::vector<TryHandler> handlers; // innermost last. Entries die with their try body (OP_POP_HANDLER), with their frame (OP_RETURN) or when an error is caught

    bool unwindToHandler(size_t baseFrames); // delivers the pending error to the innermost handler this run() may use; false if there is none
    std::vector<TraceEntry> currentTrace() const; // the call stack as it stands, innermost first; the innermost frame's line is the pending error's line
    // The first time a try receives a thrown error object (an instance of Error), it is told where the error came from: `line` (a number) and `trace` (an array of strings, like info["trace"]), unless it already has a field of that name (set by an earlier catch, or by the class itself). Reads the pending error; called before its frames are popped.
    void describePendingErrorObject();
    VMValue makeErrorInfo() const;                 // the map {"line": ..., "trace": [...]} handed to a two-variable catch
    void reportUncaughtError();              // prints the pending error and abandons the program, as runtimeError() always used to

    // True from the moment an error is raised until it is caught or reported. A native that called back into the VM and saw it fail returns false with no message of its own: the error is already pending, and raising a second one would replace it with an empty message.
    bool errorPending = false;
    VMValue pendingValue; // what was thrown: a message string for a language error, any value for error(value)
    int pendingLine = -1; // the source line the error was raised on, for the message of an uncaught one
    bool pendingUser = false; // raised by error(value) or assert, not by the language itself: its kind is "user"
    bool hasPendingTrace = false;                // set by OP_RETHROW: the error is an old one, raised again after a finally block, and keeps the trace it first had
    std::vector<std::string> pendingTraceLines;  // that trace, already formatted
    int currentLine() const;

    CallFrame& currentFrame() { return frames.back(); }

    uint8_t readByte();
    uint16_t readShort(); // reads a 2-byte big-endian operand (jump offsets)
    VMValue readConstant(); // reads a 1-byte constant index, or a 2-byte one if the previous instruction was OP_WIDE
    bool wideOperand = false; // set by OP_WIDE, consumed by the next readConstant()

    void push(VMValue value);
    VMValue pop();
    const VMValue& peekStack(int distanceFromTop) const;

    // Attempts to call `callee` with `argCount` arguments already sittingon top of the stack (with `callee` itself just below them).
    // pushes a new CallFrame on success; returns false (and reports a runtime error) if `callee` isn't callable or the argument count is wrong.
    bool callValue(const VMValue& callee, int argCount);
    bool call(std::shared_ptr<VMClosure> closure, int argCount);

    // Returns the (possibly newly-created) VMUpvalue for the given ABSOLUTE stack index. If one already exists for that exact slot (because another closure already captured it), the SAME object is returned
    std::shared_ptr<VMUpvalue> captureUpvalue(size_t stackIndex);

    // Closes every still-open upvalue whose stackIndex is >= `fromIndex`. Called whenever the stack slots at or above that point are aboutto be reused
    void closeUpvalues(size_t fromIndex);

    // Type-checked arithmetic helper shared by OP_ADD/SUBTRACT/etc.
    // returns false (and reports the error) if either operand isn't a number, so run() can bail out with RUNTIME_ERROR cleanly. The message is the tree-walker's, word for word: "Operands must be numbers."
    bool requireNumbers(const VMValue& a, const VMValue& b);
    bool requireOrdered(const VMValue& a, const VMValue& b);

    // Equality across any two VMValues, including different alternative types
    bool areVMEqual(const VMValue& a, const VMValue& b);

    void runtimeError(const std::string& message);
};