// vm.cpp: the actual bytecode execution loop. 
#include "vm.h"
#include "compiler.h"
#include "gc.h"
#include "../util/error_kind.h"
#include "../util/error_classes.h"
#include "../util/indexing.h"
#include "vm_array.h"
#include "vm_array_lib.h"
#include "vm_class.h"
#include "vm_map.h"
#include "vm_map_lib.h"
#include "vm_native.h"
#include "vm_stdlib.h"
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include "../util/call_limit.h"
#include "../util/stack_guard.h"

VM::VM() {
    mainModule = std::make_shared<VMModule>();
    registerVMStdlib(mainModule->globals);
    installErrorClasses();
}

// Defines Error and its subclasses by running the prelude (mylang source, see util/error_classes.h) as a script in the main module, then remembers the classes by name.
void VM::installErrorClasses() {
    Compiler compiler;
    std::shared_ptr<VMFunction> script = compiler.compile(errorPreludeSource(), true);
    auto closure = std::make_shared<VMClosure>();
    closure->function = script;
    closure->module = mainModule.get();
    push(VMValue{closure});
    frames.push_back(CallFrame{closure, 0, 0, nullptr});
    run();
    frames.clear();
    stack.clear();
    for (const char* name : kPreludeClassNames) {
        errorClasses[name] = asVMClass(mainModule->globals.at(name));
    }
}

namespace {
VM* activeVM = nullptr;

// "Expected 2 arguments but got 1.", or for a native with optional arguments, "Expected 1 or 2 arguments but got 3."; "Expected 1 argument but got 0." for exactly one
constexpr int kUnlimitedArity = 1 << 30; // the maxArity of a function with a rest parameter

std::string arityMessage(int minArity, int maxArity, int got) {
    std::ostringstream msg;
    msg << "Expected ";
    if (maxArity >= kUnlimitedArity) msg << "at least " << minArity;
    else {
        msg << minArity;
        if (maxArity == minArity + 1) msg << " or " << maxArity;
        else if (maxArity > minArity + 1) msg << " to " << maxArity;
    }
    // exactly one (or at least one) is "argument", not "arguments"
    msg << (minArity == 1 && (maxArity == 1 || maxArity >= kUnlimitedArity) ? " argument" : " arguments") << " but got " << got << ".";
    return msg.str();
}
} // namespace

VM* VM::active() { return activeVM; }

VM::~VM() {
    // Let go of everything the VM itself holds. What is left is held only by other heap objects, and one collection frees all of it, cycles included.
    frames.clear();
    stack.clear();
    openUpvalues.clear();
    mainModule->globals.clear();
    moduleCache.clear();
    GC::collect();
}

void VM::setModuleBaseDir(const std::string& dir) {
    moduleBaseDir = dir;
    hasModuleBaseDir = true;
}

// Same rule as the tree-walker's ModuleLoader: a relative path resolves against the directory of the file the import is written in (the main script's directory for the main script, whose module has no path), and weakly_canonical normalizes "." and ".." so the cache key is the same however the path was written.
std::string VM::resolveModulePath(const std::string& path, const VMModule* importer) const {
    namespace fs = std::filesystem;
    fs::path p(path);
    fs::path fromDir = (importer && !importer->path.empty()) ? fs::path(importer->path).parent_path() : fs::path(moduleBaseDir);
    fs::path resolved = p.is_absolute() ? p : fromDir / p;
    std::error_code ec;
    fs::path canonical = fs::weakly_canonical(resolved, ec);
    return ec ? resolved.string() : canonical.string();
}

InterpretResult VM::interpret(const std::string& source) {
    stack.clear();
    frames.clear();
    openUpvalues.clear();
    currentlyLoading.clear(); // a runtime error inside an import on an earlier REPL line must not leave that file "still loading"
    errorPending = false;
    pendingValue = VMValue{};
    handlers.clear();

    // natives find the VM through VM::active(); put the previous value back on every way out of interpret()
    struct ActiveScope {
        VM* previous;
        explicit ActiveScope(VM* vm) : previous(activeVM) { activeVM = vm; }
        ~ActiveScope() { activeVM = previous; }
    } activeScope(this);

    Compiler compiler;
    std::shared_ptr<VMFunction> script = compiler.compile(source);
    if (!script) {
        return InterpretResult::COMPILE_ERROR;
    }

    // The top-level script is wrapped in a VMClosure too (with zero upvalues , nothing encloses it), built directly here rather than via OP_CLOSURE bytecode, since there's no OUTER chunk for such an instruction to live in. 
    // This keeps it on the same CallFrame footing as any real function from this point on.
    auto scriptClosure = std::make_shared<VMClosure>();
    scriptClosure->function = script;
    scriptClosure->module = mainModule.get();

    push(VMValue{scriptClosure}); // occupies slot 0, same convention every real call uses
    frames.push_back(CallFrame{scriptClosure, 0, 0, nullptr});

    return run();
}

uint8_t VM::readByte() {
    return currentFrame().closure->function->chunk.code[currentFrame().ip++];
}

uint16_t VM::readShort() {
    uint8_t high = readByte();
    uint8_t low = readByte();
    return (static_cast<uint16_t>(high) << 8) | low;
}

VMValue VM::readConstant() {
    size_t index = wideOperand ? readShort() : readByte();
    wideOperand = false;
    return currentFrame().closure->function->chunk.constants[index];
}

void VM::push(VMValue value) {
    stack.push_back(std::move(value));
}

VMValue VM::pop() {
    VMValue value = std::move(stack.back());
    stack.pop_back();
    return value;
}

const VMValue& VM::peekStack(int distanceFromTop) const {
    return stack[stack.size() - 1 - distanceFromTop];
}

bool VM::requireNumbers(const VMValue& a, const VMValue& b) {
    if (isVMNumber(a) && isVMNumber(b)) return true;
    runtimeError("Operands must be numbers.");
    return false;
}

// Comparison operators take two numbers or two strings (the string case is handled before this is called)
bool VM::requireOrdered(const VMValue& a, const VMValue& b) {
    if (isVMNumber(a) && isVMNumber(b)) return true;
    runtimeError("Operands must be two numbers or two strings.");
    return false;
}

bool VM::areVMEqual(const VMValue& a, const VMValue& b) {
    return a == b; // std::variant's operator== already returns false for differing alternatives rather than throwing, exactly the semantics the tree-walker's isEqual() wants
}

int VM::currentLine() const {
    if (!frames.empty()) {
        const auto& frame = frames.back();
        if (frame.ip > 0 && frame.ip - 1 < frame.closure->function->chunk.lines.size()) {
            return frame.closure->function->chunk.lines[frame.ip - 1];
        }
    }
    return -1;
}

// Raises a runtime error: records it and returns. Nothing is printed and nothing is unwound here; every caller goes on to leave runLoop() with RUNTIME_ERROR, and run() then decides, with the whole picture, whether a `try` catches it or it is printed.
void VM::runtimeError(const std::string& message) {
    pendingUser = false;
    hasPendingTrace = false;
    pendingValue = VMValue{message};
    pendingLine = currentLine();
    errorPending = true;
}

VMValue VM::makeErrorObject(const std::string& className, const VMValue& message) {
    auto found = errorClasses.find(className);
    if (found == errorClasses.end()) return message;
    auto object = std::make_shared<VMInstance>(found->second);
    object->fields["message"] = message;
    return VMValue{object};
}

void VM::describePendingErrorObject() {
    if (!pendingUser || !isVMInstance(pendingValue)) return;
    auto instance = asVMInstance(pendingValue);
    auto base = errorClasses.find("Error");
    if (base == errorClasses.end() || !instance->klass->isSubclassOf(base->second.get())) return;
    if (!instance->fields.count("line")) instance->fields["line"] = VMValue{static_cast<double>(pendingLine)};
    if (!instance->fields.count("trace")) {
        auto lines = std::make_shared<VMArray>();
        for (const std::string& text : hasPendingTrace ? pendingTraceLines : formatTrace(currentTrace())) lines->elements.push_back(text);
        instance->fields["trace"] = VMValue{lines};
    }
}

void VM::raiseError(const VMValue& value) {
    pendingUser = true;
    hasPendingTrace = false;
    pendingValue = value;
    pendingLine = currentLine();
    errorPending = true;
}

// The call stack as it stands, innermost frame first: each frame's current line comes from its own instruction pointer, except the innermost, which is where the error was raised. Frame 0 is the main script; a frame running an imported file's top-level code is labelled with the file's name; every other frame is a function call.
std::vector<TraceEntry> VM::currentTrace() const {
    std::vector<TraceEntry> entries;
    for (size_t i = frames.size(); i-- > 0;) {
        const CallFrame& frame = frames[i];
        int line = pendingLine;
        if (i + 1 != frames.size()) {
            const auto& lines = frame.closure->function->chunk.lines;
            line = (frame.ip > 0 && frame.ip - 1 < lines.size()) ? lines[frame.ip - 1] : -1;
        }
        std::string where;
        if (i == 0) where = "script";
        else if (frame.importedModule) where = traceModuleLabel(frame.importedModule->path);
        else where = traceFunctionLabel(frame.closure->function->name);
        entries.push_back(TraceEntry{line, where});
    }
    return entries;
}

VMValue VM::makeErrorInfo() const {
    auto info = std::make_shared<VMMap>();
    // A language error's value is its message string, which says what kind it is; a thrown value is "user" whatever it is.
    info->entries.emplace(MapKey(std::string("kind")), VMValue{pendingUser ? std::string("user") : classifyError(asVMString(pendingValue))});
    info->entries.emplace(MapKey(std::string("line")), VMValue{static_cast<double>(pendingLine)});
    auto lines = std::make_shared<VMArray>();
    // An error raised again after a finally block (OP_RETHROW) keeps the trace it first had: the frames it passed through are gone by now.
    for (const std::string& line : hasPendingTrace ? pendingTraceLines : formatTrace(currentTrace())) lines->elements.push_back(line);
    info->entries.emplace(MapKey(std::string("trace")), VMValue{lines});
    return VMValue{info};
}

// Delivers the pending error to the innermost handler, if this run() may use it. A handler belongs to frame (frameCount - 1); a run() that began with `baseFrames` frames on the stack is responsible for frames from index baseFrames up, so it may use a handler only if frameCount > baseFrames. A handler below that line belongs to an outer run(), which is waiting inside a native that called us: return false and let the error travel out through that native.
bool VM::unwindToHandler(size_t baseFrames) {
    if (handlers.empty() || handlers.back().frameCount <= baseFrames) return false;
    TryHandler handler = handlers.back();
    handlers.pop_back();

    describePendingErrorObject(); // before the frames the error passed through are popped below

    VMValue info; // built BEFORE the frames the error passed through are popped below
    if (handler.wantsInfo || handler.isFinally) info = makeErrorInfo();

    closeUpvalues(handler.stackHeight); // locals of the abandoned code that closures captured must be closed BEFORE their slots go

    while (frames.size() > handler.frameCount) {
        // An import being abandoned is no longer "loading", or a later import of that file would be reported as circular.
        if (frames.back().importedModule) currentlyLoading.erase(frames.back().importedModule->path);
        frames.pop_back();
    }
    stack.resize(handler.stackHeight);

    if (handler.isFinally) {
        // The catch-all handler of a try/finally: the try's hidden slots " error" and " errinfo" are the two just below the stack height it recorded.
        stack[handler.stackHeight - 2] = std::move(pendingValue);
        stack[handler.stackHeight - 1] = std::move(info);
    } else {
        push(std::move(pendingValue)); // the caught value becomes the catch variable's slot
        if (handler.wantsInfo) push(std::move(info)); // and the info map the second one's
    }
    pendingValue = VMValue{};
    errorPending = false;
    currentFrame().ip = handler.catchIp;
    return true;
}

void VM::reportUncaughtError() {
    // Everything the report needs is read first: describing a thrown instance may run its toString() method, which uses the frames and the pending-error fields.
    const int line = pendingLine;
    // The trace is printed only when the error happened inside a function or an import (frame 0 is the script): for one at the top level it would only repeat the line above.
    std::vector<std::string> traceLines;
    if (hasPendingTrace ? pendingTraceLines.size() > 1 : frames.size() > 1) {
        traceLines = hasPendingTrace ? pendingTraceLines : formatTrace(currentTrace());
    }
    const VMValue thrown = pendingValue;
    std::string text = isVMString(thrown) ? asVMString(thrown) : stringifyVMValue(thrown);
    if (isVMInstance(thrown)) {
        // A thrown instance prints through its toString(), if its class has one. That is user code running with the error set aside: if it fails as well, the plain text stands.
        errorPending = false;
        pendingValue = VMValue{};
        std::string described, problem;
        if (toStringVMValue(thrown, described, problem)) text = described;
        errorPending = false; // (an error of its own is dropped)
        pendingValue = VMValue{};
    }
    std::cerr << "[line " << line << "] Runtime error: " << text << "\n";
    for (const std::string& traceLine : traceLines) std::cerr << "  " << traceLine << "\n";

    // Abandon the whole program, so a subsequent REPL line (if any) starts clean rather than resuming mid-call; the same as the tree-walker's interpret() catching the error at the top level.
    pendingValue = VMValue{};
    frames.clear();
    stack.clear();
    openUpvalues.clear();
    handlers.clear();
    currentlyLoading.clear();
}

InterpretResult VM::run(size_t baseFrames) {
    while (true) {
        InterpretResult result = runLoop(baseFrames);
        if (result != InterpretResult::RUNTIME_ERROR) return result;
        if (!errorPending) runtimeError("Unknown error."); // defensive: a failure always raises first
        if (unwindToHandler(baseFrames)) continue;          // caught: carry on in the catch block
        if (baseFrames == 0) reportUncaughtError();         // nothing can catch it: print it and stop
        return InterpretResult::RUNTIME_ERROR;              // nested: the native that called us returns false and the error travels outward
    }
}

bool VM::callValue(const VMValue& callee, int argCount) {
    if (isVMClosure(callee)) {
        return call(asVMClosure(callee), argCount);
    }
    if (isVMNative(callee)) {
        auto native = asVMNative(callee); // copy the shared_ptr: `callee` refers into the stack, which is resized below
        int maxArity = native->maxArity < 0 ? native->arity : native->maxArity;
        if (argCount < native->arity || argCount > maxArity) {
            runtimeError(arityMessage(native->arity, maxArity, argCount));
            return false;
        }
        std::vector<VMValue> args(stack.end() - argCount, stack.end());
        VMValue result;
        std::string error;
        if (!native->fn(args, result, error)) {
            // A native that called a script function (map, sort, ...) and saw it fail returns false with no message of its own: the failure inside the callback was already reported, and reporting again would print a second, empty error.
            if (!errorPending) runtimeError(error);
            return false;
        }
        // Natives have no CallFrame: drop the arguments and the callee, then leave the result where the call expression's value belongs.
        stack.resize(stack.size() - argCount - 1);
        push(std::move(result));
        return true;
    }
    if (isVMBoundMethod(callee)) {
        auto bound = asVMBoundMethod(callee); // copy first: `callee` refers to the very stack slot overwritten on the next line
        // A method's slot 0 holds its receiver instead of the callee (the compiler names that slot `this`), so put the receiver there and call the plain closure.
        stack[stack.size() - argCount - 1] = bound->receiver;
        return call(bound->method, argCount);
    }
    if (isVMClass(callee)) {
        auto klass = asVMClass(callee); // copy first, as above
        auto instance = std::make_shared<VMInstance>(klass);
        // The new instance takes the class's place on the stack. If there is an init(), it runs as a normal method call with the instance as `this`, and its compiled return hands the instance back as the call's value. With no init() there is nothing to run: the instance already sits where the call's value belongs.
        stack[stack.size() - argCount - 1] = VMValue{instance};
        auto initializer = klass->findMethod("init");
        if (initializer) {
            return call(initializer, argCount);
        }
        if (argCount != 0) {
            std::ostringstream msg;
            msg << "Expected 0 arguments but got " << argCount << ".";
            runtimeError(msg.str());
            return false;
        }
        return true;
    }
    runtimeError("Can only call functions.");
    return false;
}

bool VM::callFunction(const VMValue& callee, const std::vector<VMValue>& args, VMValue& result) {
    // Every call from a native (sort, map, str() of an instance with a toString(), ...) nests another run() on the C++ stack. The language's call depth limit normally stops a runaway recursion first, but how many of these fit depends on the platform and the build, so check the stack itself, as the tree-walker does.
    if (nativeStackNearlyExhausted()) {
        runtimeError("Stack overflow: out of stack space after " + std::to_string(frames.size() - 1) + " nested calls.");
        return false;
    }
    const size_t baseFrames = frames.size();
    // Set the call up exactly as OP_CALL would find it: the callee, then its arguments, on top of the stack.
    push(callee);
    for (const VMValue& argument : args) push(argument);
    const int argCount = static_cast<int>(args.size());
    if (!callValue(peekStack(argCount), argCount)) return false; // already reported
    // A closure (or a method, or a class with an init()) pushed a CallFrame: run until it returns. A native, or a class without init(), has already left its result on the stack.
    if (frames.size() > baseFrames) {
        if (run(baseFrames) != InterpretResult::OK) return false; // already reported
    }
    result = pop();
    return true;
}

bool VM::call(std::shared_ptr<VMClosure> closure, int argCount) {
    const VMFunction& function = *closure->function;
    if (argCount < function.minArity || (!function.hasRest && argCount > function.arity)) {
        runtimeError(arityMessage(function.minArity, function.hasRest ? kUnlimitedArity : function.arity, argCount));
        return false;
    }

    if (frames.size() - 1 >= kMaxCallDepth) { // frame 0 is the main script, which doesn't count
        runtimeError(stackOverflowMessage());
        return false;
    }

    if (function.hasRest && argCount > function.arity) {
        // The extra arguments are the top (argCount - arity) values on the stack: move them into one array and drop their slots, so the stack holds exactly the fixed arguments.
        auto rest = std::make_shared<VMArray>();
        auto first = stack.end() - static_cast<std::ptrdiff_t>(argCount - function.arity);
        rest->elements.assign(std::make_move_iterator(first), std::make_move_iterator(stack.end()));
        stack.erase(first, stack.end());
        argCount = function.arity; // (the frame's argCount below only has to say how many FIXED parameters were passed)
        push(VMValue{rest});
    } else {
        // Arguments left out (they have defaults) get a nil placeholder so every parameter has its stack slot. The function's first instructions replace the placeholder with the default value (see OP_JUMP_IF_ARG), using `argCount` below to tell which ones were really passed.
        for (int missing = argCount; missing < function.arity; missing++) push(VMValue{});
        if (function.hasRest) push(VMValue{std::make_shared<VMArray>()}); // no extras: the rest parameter is an empty array
    }

    // stackBase points AT the callee value itself (slot 0), with arguments starting at slot 1. this matches the compiler reserving local slot 0 for the callee in EVERY function
    const size_t slots = static_cast<size_t>(function.arity) + (function.hasRest ? 1 : 0); // the fixed parameters, then the rest array
    CallFrame frame{closure, 0, stack.size() - slots - 1, nullptr};
    frame.argCount = argCount;
    frames.push_back(std::move(frame));
    return true;
}

std::shared_ptr<VMUpvalue> VM::captureUpvalue(size_t stackIndex) {
    // Reuse an existing OPEN upvalue for this exact slot if one exists
    for (auto& existing : openUpvalues) {
        if (!existing->isClosed && existing->stackIndex == stackIndex) {
            return existing;
        }
    }

    auto upvalue = std::make_shared<VMUpvalue>();
    upvalue->isClosed = false;
    upvalue->stackIndex = stackIndex;
    openUpvalues.push_back(upvalue);
    return upvalue;
}

void VM::closeUpvalues(size_t fromIndex) {
    for (auto it = openUpvalues.begin(); it != openUpvalues.end();) {
        if (!(*it)->isClosed && (*it)->stackIndex >= fromIndex) {
            (*it)->closedValue = stack[(*it)->stackIndex];
            (*it)->isClosed = true;
            it = openUpvalues.erase(it); // no longer needs tracking as "open"
        } else {
            ++it;
        }
    }
}

InterpretResult VM::runLoop(size_t baseFrames) {
    wideOperand = false;
    while (true) {
#ifdef MYLANG_GC_STRESS
        if (GC::shouldCollect()) GC::collect(); // test builds only: collect between ANY two instructions
#endif
        OpCode instruction = static_cast<OpCode>(readByte());

        switch (instruction) {
            case OpCode::OP_CONSTANT: {
                push(readConstant());
                break;
            }
            case OpCode::OP_WIDE: {
                // Only the compiler emits this, always directly before an instruction that reads a constant index. Check anyway so a stray prefix can't silently corrupt the next operand.
                auto next = static_cast<OpCode>(currentFrame().closure->function->chunk.code[currentFrame().ip]);
                switch (next) {
                    case OpCode::OP_CONSTANT: case OpCode::OP_DEFINE_GLOBAL: case OpCode::OP_GET_GLOBAL: case OpCode::OP_SET_GLOBAL:
                    case OpCode::OP_CLOSURE: case OpCode::OP_GET_PROPERTY: case OpCode::OP_SET_PROPERTY: case OpCode::OP_CLASS:
                    case OpCode::OP_METHOD: case OpCode::OP_STATIC_METHOD: case OpCode::OP_SETTER: case OpCode::OP_STATIC_FIELD: case OpCode::OP_GET_SUPER: case OpCode::OP_IMPORT:
                        wideOperand = true;
                        break;
                    default:
                        runtimeError("OP_WIDE before an instruction with no constant operand.");
                        return InterpretResult::RUNTIME_ERROR;
                }
                break;
            }
            case OpCode::OP_ADD: {
                // '+' overloads, matching the tree-walker: number+number adds, string+string concatenates, anything else is an error
                VMValue b = pop();
                VMValue a = pop();
                if (isVMNumber(a) && isVMNumber(b)) {
                    push(asVMNumber(a) + asVMNumber(b));
                } else if (isVMString(a) && isVMString(b)) {
                    push(asVMString(a) + asVMString(b));
                } else if ((isVMString(a) && hasToStringMethod(b)) || (hasToStringMethod(a) && isVMString(b))) {
                    // string + instance (or instance + string) joins the instance's toString() text, like the tree-walker
                    std::string left, right, problem;
                    if (!(isVMString(a) ? (left = asVMString(a), true) : toStringVMValue(a, left, problem)) ||
                        !(isVMString(b) ? (right = asVMString(b), true) : toStringVMValue(b, right, problem))) {
                        if (!errorPending) runtimeError(problem);
                        return InterpretResult::RUNTIME_ERROR;
                    }
                    push(left + right);
                } else {
                    runtimeError("Operands must be two numbers or two strings.");
                    return InterpretResult::RUNTIME_ERROR;
                }
                break;
            }
            case OpCode::OP_SUBTRACT: {
                VMValue b = pop();
                VMValue a = pop();
                if (!requireNumbers(a, b)) return InterpretResult::RUNTIME_ERROR;
                push(asVMNumber(a) - asVMNumber(b));
                break;
            }
            case OpCode::OP_MULTIPLY: {
                VMValue b = pop();
                VMValue a = pop();
                if (!requireNumbers(a, b)) return InterpretResult::RUNTIME_ERROR;
                push(asVMNumber(a) * asVMNumber(b));
                break;
            }
            case OpCode::OP_DIVIDE: {
                VMValue b = pop();
                VMValue a = pop();
                if (!requireNumbers(a, b)) return InterpretResult::RUNTIME_ERROR;
                if (asVMNumber(b) == 0.0) {
                    runtimeError("Division by zero.");
                    return InterpretResult::RUNTIME_ERROR;
                }
                push(asVMNumber(a) / asVMNumber(b));
                break;
            }
            case OpCode::OP_MODULO: {
                VMValue b = pop();
                VMValue a = pop();
                if (!requireNumbers(a, b)) return InterpretResult::RUNTIME_ERROR;
                if (asVMNumber(b) == 0.0) {
                    runtimeError("Modulo by zero.");
                    return InterpretResult::RUNTIME_ERROR;
                }
                // fmod, not integer %, since numbers are doubles; matches the tree-walker
                push(std::fmod(asVMNumber(a), asVMNumber(b)));
                break;
            }
            case OpCode::OP_POWER: {
                VMValue b = pop();
                VMValue a = pop();
                if (!requireNumbers(a, b)) return InterpretResult::RUNTIME_ERROR;
                push(std::pow(asVMNumber(a), asVMNumber(b))); // exactly pow(), as in the tree-walker
                break;
            }
            case OpCode::OP_SLICE: {
                const uint8_t flags = readByte();
                VMValue endValue, startValue;
                if (flags & 2) endValue = pop();
                if (flags & 1) startValue = pop();
                VMValue object = pop();
                const bool isArray = isVMArray(object);
                if (!isArray && !isVMString(object)) {
                    runtimeError("Only arrays and strings can be sliced.");
                    return InterpretResult::RUNTIME_ERROR;
                }
                const size_t size = isArray ? asVMArray(object)->elements.size() : asVMString(object).size();
                size_t from = 0, to = size;
                if ((flags & 1) && (!isVMNumber(startValue) || !resolveSliceBound(asVMNumber(startValue), size, from))) {
                    runtimeError("Slice bounds must be numbers.");
                    return InterpretResult::RUNTIME_ERROR;
                }
                if ((flags & 2) && (!isVMNumber(endValue) || !resolveSliceBound(asVMNumber(endValue), size, to))) {
                    runtimeError("Slice bounds must be numbers.");
                    return InterpretResult::RUNTIME_ERROR;
                }
                if (to < from) to = from; // an empty slice
                if (isArray) {
                    auto source = asVMArray(object);
                    auto sliced = std::make_shared<VMArray>();
                    sliced->elements.assign(source->elements.begin() + static_cast<std::ptrdiff_t>(from), source->elements.begin() + static_cast<std::ptrdiff_t>(to));
                    push(VMValue{sliced});
                } else {
                    push(VMValue{asVMString(object).substr(from, to - from)});
                }
                break;
            }
            case OpCode::OP_NEGATE: {
                VMValue a = pop();
                if (!isVMNumber(a)) {
                    runtimeError("Operand must be a number.");
                    return InterpretResult::RUNTIME_ERROR;
                }
                push(-asVMNumber(a));
                break;
            }
            case OpCode::OP_PRINT: {
                VMValue value = pop();
                std::string text, problem;
                if (!toStringVMValue(value, text, problem)) { // a toString() method failed
                    if (!errorPending) runtimeError(problem); // (its own error is pending already; "must return a string" is not yet raised)
                    return InterpretResult::RUNTIME_ERROR;
                }
                std::cout << text << "\n";
                break;
            }
            case OpCode::OP_POP: {
                pop();
                break;
            }
            case OpCode::OP_DEFINE_GLOBAL: {
                std::string name = asVMString(readConstant());
                currentGlobals()[name] = pop();
                break;
            }
            case OpCode::OP_GET_GLOBAL: {
                std::string name = asVMString(readConstant());
                auto& globals = currentGlobals();
                auto it = globals.find(name);
                if (it == globals.end()) {
                    runtimeError("Undefined variable '" + name + "'.");
                    return InterpretResult::RUNTIME_ERROR;
                }
                push(it->second);
                break;
            }
            case OpCode::OP_SET_GLOBAL: {
                std::string name = asVMString(readConstant());
                auto& globals = currentGlobals();
                if (globals.find(name) == globals.end()) {
                    runtimeError("Undefined variable '" + name + "'.");
                    return InterpretResult::RUNTIME_ERROR;
                }
                globals[name] = peekStack(0);
                break;
            }
            case OpCode::OP_GET_LOCAL: {
                uint8_t slot = readByte();
                push(stack[currentFrame().stackBase + slot]);
                break;
            }
            case OpCode::OP_SET_LOCAL: {
                uint8_t slot = readByte();
                stack[currentFrame().stackBase + slot] = peekStack(0);
                break;
            }
            case OpCode::OP_TRUE: {
                push(true);
                break;
            }
            case OpCode::OP_FALSE: {
                push(false);
                break;
            }
            case OpCode::OP_NIL: {
                push(std::monostate{});
                break;
            }
            case OpCode::OP_NOT: {
                push(!isVMTruthy(pop()));
                break;
            }
            case OpCode::OP_EQUAL: {
                VMValue b = pop();
                VMValue a = pop();
                push(areVMEqual(a, b));
                break;
            }
            case OpCode::OP_GREATER: {
                VMValue b = pop();
                VMValue a = pop();
                if (isVMString(a) && isVMString(b)) {
                    push(asVMString(a).compare(asVMString(b)) > 0); // bytewise
                    break;
                }
                if (!requireOrdered(a, b)) return InterpretResult::RUNTIME_ERROR;
                push(asVMNumber(a) > asVMNumber(b));
                break;
            }
            case OpCode::OP_LESS: {
                VMValue b = pop();
                VMValue a = pop();
                if (isVMString(a) && isVMString(b)) {
                    push(asVMString(a).compare(asVMString(b)) < 0); // bytewise
                    break;
                }
                if (!requireOrdered(a, b)) return InterpretResult::RUNTIME_ERROR;
                push(asVMNumber(a) < asVMNumber(b));
                break;
            }
            case OpCode::OP_JUMP: {
                uint16_t offset = readShort();
                currentFrame().ip += offset;
                break;
            }
            case OpCode::OP_JUMP_IF_ARG: {
                uint8_t parameter = readByte();
                uint16_t offset = readShort();
                if (currentFrame().argCount > parameter) {
                    currentFrame().ip += offset; // the caller passed this one: keep it
                }
                break;
            }
            case OpCode::OP_JUMP_IF_FALSE: {
                uint16_t offset = readShort();
                if (!isVMTruthy(peekStack(0))) {
                    currentFrame().ip += offset;
                }
                break;
            }
            case OpCode::OP_LOOP: {
                uint16_t offset = readShort();
                currentFrame().ip -= offset;
                // A loop is where a script can allocate without end, so a loop is where the collector gets its chance (calls are the other place, below).
                if (GC::shouldCollect()) GC::collect();
                break;
            }
            case OpCode::OP_CALL: {
                int argCount = readByte();
                if (GC::shouldCollect()) GC::collect(); // the callee and its arguments are on the stack, so they count as roots
                if (!callValue(peekStack(argCount), argCount)) {
                    return InterpretResult::RUNTIME_ERROR;
                }
                break;
            }
            case OpCode::OP_ARRAY_APPEND: {
                VMValue value = pop();
                asVMArray(peekStack(0))->elements.push_back(std::move(value));
                break;
            }
            case OpCode::OP_MAP_PUT: {
                VMValue value = pop();
                VMValue key = pop();
                KeyCheck check = checkKey(key);
                if (check != KeyCheck::OK) {
                    runtimeError(keyProblem(check));
                    return InterpretResult::RUNTIME_ERROR;
                }
                putKey(asVMMap(peekStack(0))->entries, key, std::move(value));
                break;
            }
            case OpCode::OP_MAP_EXTEND: {
                VMValue other = pop();
                if (!isVMMap(other)) {
                    runtimeError("Can only spread maps.");
                    return InterpretResult::RUNTIME_ERROR;
                }
                auto source = asVMMap(other);
                auto& target = asVMMap(peekStack(0))->entries;
                for (const auto& entry : source->entries) target[entry.first] = entry.second;
                break;
            }
            case OpCode::OP_ARRAY_EXTEND: {
                VMValue other = pop();
                if (!isVMArray(other)) {
                    runtimeError("Can only spread arrays.");
                    return InterpretResult::RUNTIME_ERROR;
                }
                auto source = asVMArray(other);
                auto& target = asVMArray(peekStack(0))->elements;
                target.insert(target.end(), source->elements.begin(), source->elements.end());
                break;
            }
            case OpCode::OP_CALL_SPREAD: {
                VMValue gathered = pop();
                auto arguments = asVMArray(gathered); // held here, so the array stays alive while its elements are copied below
                const int argCount = static_cast<int>(arguments->elements.size());
                for (const VMValue& argument : arguments->elements) push(argument);
                if (GC::shouldCollect()) GC::collect(); // the callee and its arguments are on the stack, so they count as roots
                if (!callValue(peekStack(argCount), argCount)) {
                    return InterpretResult::RUNTIME_ERROR;
                }
                break;
            }
            case OpCode::OP_CLOSURE: {
                auto function = asVMFunction(readConstant());
                auto closure = std::make_shared<VMClosure>();
                closure->function = function;
                closure->module = currentFrame().closure->module; // a closure belongs to the module whose code created it

                // Read exactly `function->upvalueCount` (isLocal, index) pairs
                for (int i = 0; i < function->upvalueCount; i++) {
                    uint8_t isLocal = readByte();
                    uint8_t index = readByte();
                    if (isLocal) {
                        // Captures a LIVE local slot from the CURRENT (enclosing) call
                        closure->upvalues.push_back(captureUpvalue(currentFrame().stackBase + index));
                    } else {
                        // Not a fresh capture: this closure just reuses an upvalue the ENCLOSING closure already has
                        closure->upvalues.push_back(currentFrame().closure->upvalues[index]);
                    }
                }

                push(VMValue{closure});
                break;
            }
            case OpCode::OP_GET_UPVALUE: {
                uint8_t slot = readByte();
                auto& upvalue = currentFrame().closure->upvalues[slot];
                push(upvalue->isClosed ? upvalue->closedValue : stack[upvalue->stackIndex]);
                break;
            }
            case OpCode::OP_SET_UPVALUE: {
                uint8_t slot = readByte();
                auto& upvalue = currentFrame().closure->upvalues[slot];
                if (upvalue->isClosed) {
                    upvalue->closedValue = peekStack(0);
                } else {
                    stack[upvalue->stackIndex] = peekStack(0);
                }
                break;
            }
            case OpCode::OP_CLOSE_UPVALUE: {
                // Close (if any open upvalue refers to it) the CURRENT op-of-stack slot, preserving its value independent of the stack, then discard the slot itsel
                closeUpvalues(stack.size() - 1);
                pop();
                break;
            }
            case OpCode::OP_ARRAY: {
                size_t count = readShort();
                auto array = std::make_shared<VMArray>();
                // The element values sit on top of the stack in source order; move them into the array and drop their slots.
                auto first = stack.end() - static_cast<std::ptrdiff_t>(count);
                array->elements.assign(std::make_move_iterator(first), std::make_move_iterator(stack.end()));
                stack.erase(first, stack.end());
                push(VMValue{array});
                break;
            }
            case OpCode::OP_GET_INDEX: {
                VMValue index = pop();
                VMValue object = pop();
                if (isVMArray(object)) {
                    if (!isVMNumber(index)) {
                        runtimeError("Array index must be a number.");
                        return InterpretResult::RUNTIME_ERROR;
                    }
                    auto array = asVMArray(object);
                    size_t i = 0;
                    if (!resolveIndex(asVMNumber(index), array->elements.size(), i)) {
                        runtimeError("Array index out of range.");
                        return InterpretResult::RUNTIME_ERROR;
                    }
                    push(array->elements[i]);
                    break;
                }
                if (isVMMap(object)) {
                    KeyCheck check = checkKey(index);
                    if (check != KeyCheck::OK) {
                        runtimeError(keyProblem(check));
                        return InterpretResult::RUNTIME_ERROR;
                    }
                    auto map = asVMMap(object);
                    auto found = findKey(map->entries, index);
                    if (found == map->entries.end()) {
                        runtimeError("Undefined map key '" + stringifyVMValue(index) + "'.");
                        return InterpretResult::RUNTIME_ERROR;
                    }
                    push(found->second);
                    break;
                }
                if (isVMString(object)) {
                    if (!isVMNumber(index)) {
                        runtimeError("String index must be a number.");
                        return InterpretResult::RUNTIME_ERROR;
                    }
                    const std::string& text = asVMString(object);
                    size_t i = 0;
                    if (!resolveIndex(asVMNumber(index), text.size(), i)) {
                        runtimeError("String index out of range.");
                        return InterpretResult::RUNTIME_ERROR;
                    }
                    push(VMValue{std::string(1, text[i])}); // one byte, like charAt
                    break;
                }
                runtimeError("Only arrays, maps and strings can be indexed.");
                return InterpretResult::RUNTIME_ERROR;
            }
            case OpCode::OP_SET_INDEX: {
                VMValue value = pop();
                VMValue index = pop();
                VMValue object = pop();
                if (isVMArray(object)) {
                    if (!isVMNumber(index)) {
                        runtimeError("Array index must be a number.");
                        return InterpretResult::RUNTIME_ERROR;
                    }
                    auto array = asVMArray(object);
                    size_t i = 0;
                    if (!resolveIndex(asVMNumber(index), array->elements.size(), i)) {
                        runtimeError("Array index out of range.");
                        return InterpretResult::RUNTIME_ERROR;
                    }
                    array->elements[i] = value;
                    push(value); // assignment is an expression: its value is the assigned value
                    break;
                }
                if (isVMMap(object)) {
                    KeyCheck check = checkKey(index);
                    if (check != KeyCheck::OK) {
                        runtimeError(keyProblem(check));
                        return InterpretResult::RUNTIME_ERROR;
                    }
                    // Unlike arrays (fixed positions), maps grow freely: assigning a new key inserts it.
                    putKey(asVMMap(object)->entries, index, value);
                    push(value);
                    break;
                }
                if (isVMString(object)) {
                    runtimeError("Strings are immutable: can't assign to a string index.");
                    return InterpretResult::RUNTIME_ERROR;
                }
                runtimeError("Only arrays and maps can be indexed.");
                return InterpretResult::RUNTIME_ERROR;
            }
            case OpCode::OP_MAP: {
                size_t count = readShort();
                auto map = std::make_shared<VMMap>();
                // The stack holds key, value, key, value, ... in source order. Assigning in that order means a repeated key keeps its LAST value, like the tree-walker.
                auto first = stack.end() - static_cast<std::ptrdiff_t>(count * 2);
                for (auto it = first; it != stack.end(); it += 2) {
                    KeyCheck check = checkKey(*it);
                    if (check != KeyCheck::OK) {
                        runtimeError(keyProblem(check)); // the tree-walker checks in the same order, after evaluating every key and value
                        return InterpretResult::RUNTIME_ERROR;
                    }
                    putKey(map->entries, *it, std::move(*(it + 1)));
                }
                stack.erase(first, stack.end());
                push(VMValue{map});
                break;
            }
            case OpCode::OP_TRY: {
                uint16_t offset = readShort();
                size_t catchIp = currentFrame().ip + offset; // computed BEFORE the flag byte is read: the jump offset counts from the end of its own two bytes
                uint8_t mode = readByte(); // 0: a catch, 1: a catch with a second variable, 2: the catch-all of a try/finally
                handlers.push_back(TryHandler{frames.size(), stack.size(), catchIp, mode == 1, mode == 2});
                break;
            }
            case OpCode::OP_POP_HANDLER: {
                handlers.pop_back();
                break;
            }
            case OpCode::OP_CALL_FINALLY: {
                uint16_t offset = readShort();
                push(VMValue{static_cast<double>(currentFrame().ip)}); // the return address: the instruction after this one
                currentFrame().ip += offset;
                break;
            }
            case OpCode::OP_END_FINALLY: {
                VMValue address = pop();
                currentFrame().ip = static_cast<size_t>(std::get<double>(address));
                break;
            }
            case OpCode::OP_RETHROW: {
                // [.. " error" " errinfo"]: the error that was caught for the finally block, and the map describing it.
                const auto& entries = asVMMap(peekStack(0))->entries;
                pendingValue = peekStack(1);
                pendingUser = std::get<std::string>(entries.at(MapKey(std::string("kind")))) == "user";
                pendingLine = static_cast<int>(std::get<double>(entries.at(MapKey(std::string("line")))));
                pendingTraceLines.clear();
                for (const VMValue& line : asVMArray(entries.at(MapKey(std::string("trace"))))->elements) pendingTraceLines.push_back(std::get<std::string>(line));
                hasPendingTrace = true;
                errorPending = true;
                return InterpretResult::RUNTIME_ERROR;
            }
            case OpCode::OP_THROW: {
                raiseError(pop());
                return InterpretResult::RUNTIME_ERROR;
            }
            case OpCode::OP_CATCH_MATCH: {
                VMValue type = pop();
                VMValue info = pop();
                VMValue value = pop();
                if (!isVMClass(type)) {
                    runtimeError("A catch type must be a class.");
                    return InterpretResult::RUNTIME_ERROR;
                }
                const std::string kind = std::get<std::string>(asVMMap(info)->entries.at(MapKey(std::string("kind"))));
                const bool thrownInstance = kind == "user" && isVMInstance(value);
                std::shared_ptr<VMClass> errorClass;
                if (thrownInstance) {
                    errorClass = asVMInstance(value)->klass;
                } else if (kind != "user") {
                    auto found = errorClasses.find(errorClassNameForKind(kind));
                    if (found != errorClasses.end()) errorClass = found->second;
                }
                if (!errorClass || !errorClass->isSubclassOf(asVMClass(type).get())) {
                    push(VMValue{});
                } else if (thrownInstance) {
                    push(value);
                } else {
                    auto object = std::make_shared<VMInstance>(errorClass);
                    object->fields["message"] = value;
                    // told where it came from, like a thrown error object (see describePendingErrorObject); `info` has the line and the trace
                    const auto& infoEntries = asVMMap(info)->entries;
                    object->fields["line"] = infoEntries.at(MapKey(std::string("line")));
                    auto traceCopy = std::make_shared<VMArray>(); // its own array: changing e.trace must not change info["trace"]
                    traceCopy->elements = asVMArray(infoEntries.at(MapKey(std::string("trace"))))->elements;
                    object->fields["trace"] = VMValue{traceCopy};
                    push(VMValue{object});
                }
                break;
            }
            case OpCode::OP_ITER_PREP: {
                if (isVMArray(peekStack(0))) break;  // an array is walked as it is
                if (isVMString(peekStack(0))) break; // so is a string: OP_ITER_NEXT hands out one byte at a time
                if (isVMMap(peekStack(0))) {
                    // A map is walked over a snapshot of its keys: inserting into a map mid-walk would invalidate the iteration.
                    auto keys = std::make_shared<VMArray>();
                    const auto& entries = asVMMap(peekStack(0))->entries;
                    keys->elements.reserve(entries.size());
                    for (const auto& entry : entries) keys->elements.push_back(keyToValue<VMValue>(entry.first));
                    stack.back() = VMValue{keys};
                    break;
                }
                runtimeError("Can only iterate over arrays, maps and strings.");
                return InterpretResult::RUNTIME_ERROR;
            }
            case OpCode::OP_ITER_NEXT: {
                uint16_t offset = readShort();
                // The stack is [.. iterable position], the iterable being an array or a string. Nothing below can reallocate the stack until the push at the end, so these references stay valid until then.
                VMValue& position = stack[stack.size() - 1];
                VMValue& iterable = stack[stack.size() - 2];
                size_t i = static_cast<size_t>(std::get<double>(position));
                if (const std::string* text = std::get_if<std::string>(&iterable)) {
                    if (i >= text->size()) {
                        currentFrame().ip += offset;
                        break;
                    }
                    std::get<double>(position) = static_cast<double>(i + 1);
                    VMValue element{std::string(1, (*text)[i])}; // one byte, like s[i]; built before push(), which may reallocate the stack
                    push(std::move(element));
                    break;
                }
                const auto& array = std::get<std::shared_ptr<VMArray>>(iterable);
                if (i >= array->elements.size()) { // re-read every time: the body may have appended to or shortened the array
                    currentFrame().ip += offset;
                    break;
                }
                std::get<double>(position) = static_cast<double>(i + 1);
                VMValue element = array->elements[i]; // copied before push(), which may reallocate the stack
                push(std::move(element));
                break;
            }
            case OpCode::OP_ITER_PREP2: {
                // Two-variable for-in. Leaves [.. iterable kind]; kind 0 means an array or a string is walked as it is, kind 1 means the iterable is now a flat [k0, v0, k1, v1, ..] snapshot of a map.
                if (isVMArray(peekStack(0)) || isVMString(peekStack(0))) {
                    push(VMValue{0.0});
                    break;
                }
                if (isVMMap(peekStack(0))) {
                    auto flat = std::make_shared<VMArray>();
                    const auto& entries = asVMMap(peekStack(0))->entries;
                    flat->elements.reserve(entries.size() * 2);
                    for (const auto& entry : entries) {
                        flat->elements.push_back(keyToValue<VMValue>(entry.first));
                        flat->elements.push_back(entry.second);
                    }
                    stack.back() = VMValue{flat};
                    push(VMValue{1.0});
                    break;
                }
                runtimeError("Can only iterate over arrays, maps and strings.");
                return InterpretResult::RUNTIME_ERROR;
            }
            case OpCode::OP_ITER_NEXT2: {
                uint16_t offset = readShort();
                // Stack [.. iterable kind position]. Nothing below can reallocate the stack until the pushes at the end, so these references stay valid until then.
                VMValue& position = stack[stack.size() - 1];
                bool flatMap = std::get<double>(stack[stack.size() - 2]) == 1.0;
                VMValue& iterable = stack[stack.size() - 3];
                size_t i = static_cast<size_t>(std::get<double>(position));
                VMValue first, second; // built before any push(), which may reallocate the stack
                if (flatMap) {
                    const auto& flat = std::get<std::shared_ptr<VMArray>>(iterable);
                    if (i >= flat->elements.size()) {
                        currentFrame().ip += offset;
                        break;
                    }
                    std::get<double>(position) = static_cast<double>(i + 2);
                    first = flat->elements[i];
                    second = flat->elements[i + 1];
                } else if (const std::string* text = std::get_if<std::string>(&iterable)) {
                    if (i >= text->size()) {
                        currentFrame().ip += offset;
                        break;
                    }
                    std::get<double>(position) = static_cast<double>(i + 1);
                    first = static_cast<double>(i);
                    second = std::string(1, (*text)[i]);
                } else {
                    const auto& array = std::get<std::shared_ptr<VMArray>>(iterable);
                    if (i >= array->elements.size()) { // re-read every time, like the one-variable form
                        currentFrame().ip += offset;
                        break;
                    }
                    std::get<double>(position) = static_cast<double>(i + 1);
                    first = static_cast<double>(i);
                    second = array->elements[i];
                }
                push(std::move(first));
                push(std::move(second));
                break;
            }
            case OpCode::OP_DUP2: {
                // Copy both first: push() may reallocate the stack, which would invalidate references into it.
                VMValue below = peekStack(1);
                VMValue top = peekStack(0);
                push(below);
                push(top);
                break;
            }
            case OpCode::OP_GET_PROPERTY: {
                std::string name = asVMString(readConstant()); // copy: readConstant() returns a temporary
                VMValue object = pop();
                if (isVMInstance(object)) {
                    auto instance = asVMInstance(object);
                    // A field shadows a method of the same name, like the tree-walker's LoxInstance::get.
                    auto field = instance->fields.find(name);
                    if (field != instance->fields.end()) {
                        push(field->second);
                        break;
                    }
                    auto method = instance->klass->findMethod(name);
                    if (!method) {
                        if (instance->klass->findStaticMethod(name)) {
                            runtimeError("Can't access static method '" + name + "' through an instance; use " + instance->klass->name + "." + name + ".");
                        } else if (instance->klass->findStaticFieldOwner(name)) {
                            runtimeError("Can't access static field '" + name + "' through an instance; use " + instance->klass->name + "." + name + ".");
                        } else {
                            runtimeError("Undefined property '" + name + "'.");
                        }
                        return InterpretResult::RUNTIME_ERROR;
                    }
                    if (method->function->isGetter) {
                        // The instance goes back on the stack as the callee slot, which is exactly where a method's `this` lives: the call's result then replaces it, so `obj.name` leaves the getter's value.
                        push(object);
                        if (!call(method, 0)) return InterpretResult::RUNTIME_ERROR;
                        break;
                    }
                    push(VMValue{std::make_shared<VMBoundMethod>(object, method)});
                    break;
                }
                if (isVMClass(object)) {
                    // Class.name reads a static field, or else a static method: the closure itself, called with no receiver.
                    if (VMClass* owner = asVMClass(object)->findStaticFieldOwner(name)) {
                        push(owner->staticFields.at(name));
                        break;
                    }
                    auto method = asVMClass(object)->findStaticMethod(name);
                    if (!method) {
                        runtimeError("Undefined static method '" + name + "'.");
                        return InterpretResult::RUNTIME_ERROR;
                    }
                    push(VMValue{method});
                    break;
                }
                if (isVMArray(object)) {
                    VMValue method;
                    if (!getVMArrayMethod(asVMArray(object), name, method)) {
                        runtimeError("Undefined array method '" + name + "'.");
                        return InterpretResult::RUNTIME_ERROR;
                    }
                    push(std::move(method));
                    break;
                }
                if (isVMMap(object)) {
                    VMValue method;
                    if (!getVMMapMethod(asVMMap(object), name, method)) {
                        runtimeError("Undefined map method '" + name + "'.");
                        return InterpretResult::RUNTIME_ERROR;
                    }
                    push(std::move(method));
                    break;
                }
                if (isVMModule(object)) {
                    // m.name reads a top-level binding of the imported file (live: it sees later changes the module makes to its own variables). Unlike an instance, there are no methods to bind.
                    auto module = asVMModule(object);
                    auto found = module->globals.find(name);
                    if (found == module->globals.end()) {
                        runtimeError("Undefined variable '" + name + "'.");
                        return InterpretResult::RUNTIME_ERROR;
                    }
                    push(found->second);
                    break;
                }
                runtimeError("Only instances, classes, arrays, maps, and modules have properties.");
                return InterpretResult::RUNTIME_ERROR;
            }
            case OpCode::OP_IMPORT: {
                std::string path = asVMString(readConstant()); // copy: readConstant() returns a temporary
                if (!hasModuleBaseDir) {
                    runtimeError("Imports are not available in this context (no base directory set).");
                    return InterpretResult::RUNTIME_ERROR;
                }
                std::string resolved = resolveModulePath(path, currentFrame().closure->module); // the module the running code belongs to, which stays right even inside a function called from another file

                auto cached = moduleCache.find(resolved);
                if (cached != moduleCache.end()) {
                    push(VMValue{cached->second}); // already imported somewhere: reuse the same module object, don't run the file again
                    break;
                }
                if (currentlyLoading.count(resolved)) {
                    runtimeError("Circular import detected for '" + path + "'.");
                    return InterpretResult::RUNTIME_ERROR;
                }

                std::ifstream file(resolved);
                if (!file) {
                    runtimeError("Could not open imported file '" + path + "'.");
                    return InterpretResult::RUNTIME_ERROR;
                }
                std::stringstream buffer;
                buffer << file.rdbuf();

                Compiler importCompiler; // syntax errors in the file are printed by the compiler, then the import fails
                std::shared_ptr<VMFunction> script = importCompiler.compile(buffer.str());
                if (!script) {
                    runtimeError("Could not compile imported file '" + path + "'.");
                    return InterpretResult::RUNTIME_ERROR;
                }

                auto module = std::make_shared<VMModule>();
                module->path = resolved;
                registerVMStdlib(module->globals); // each module has its own copy of the standard library, like the tree-walker's per-module Interpreter
                for (const auto& entry : errorClasses) module->globals[entry.first] = VMValue{entry.second}; // ...but shares the Error classes, so a typed catch recognises an error made in any file

                auto closure = std::make_shared<VMClosure>();
                closure->function = script;
                closure->module = module.get();

                // Run the file's top-level code as an ordinary call with no arguments. No recursion into run(): this is just one more frame, so a long chain of imports doesn't use C++ stack.
                // OP_RETURN from this frame caches the module and pushes it as the import's value.
                currentlyLoading.insert(resolved);
                push(VMValue{closure});
                frames.push_back(CallFrame{closure, 0, stack.size() - 1, module});
                break;
            }
            case OpCode::OP_CLASS: {
                std::string name = asVMString(readConstant());
                push(VMValue{std::make_shared<VMClass>(name)});
                break;
            }
            case OpCode::OP_INHERIT: {
                // [.. superclass subclass]
                if (!isVMClass(peekStack(1))) {
                    runtimeError("Superclass must be a class.");
                    return InterpretResult::RUNTIME_ERROR;
                }
                asVMClass(peekStack(0))->superclass = asVMClass(peekStack(1));
                pop(); // the subclass; the superclass stays on the stack as the hidden local `super`
                break;
            }
            case OpCode::OP_METHOD: {
                std::string name = asVMString(readConstant());
                // [.. class closure]
                asVMClass(peekStack(1))->methods[name] = asVMClosure(peekStack(0));
                pop();
                break;
            }
            case OpCode::OP_STATIC_METHOD: {
                std::string name = asVMString(readConstant());
                // [.. class closure]
                asVMClass(peekStack(1))->staticMethods[name] = asVMClosure(peekStack(0));
                pop();
                break;
            }
            case OpCode::OP_SETTER: {
                std::string name = asVMString(readConstant());
                // [.. class closure]
                asVMClass(peekStack(1))->setters[name] = asVMClosure(peekStack(0));
                pop();
                break;
            }
            case OpCode::OP_STATIC_FIELD: {
                std::string name = asVMString(readConstant());
                // [.. class value]
                asVMClass(peekStack(1))->staticFields[name] = peekStack(0);
                pop();
                break;
            }
            case OpCode::OP_GET_SUPER: {
                std::string name = asVMString(readConstant());
                VMValue superclass = pop();
                VMValue instance = pop();
                // `super` is only ever a class here: OP_INHERIT already rejected anything else when the class was declared.
                auto method = asVMClass(superclass)->findMethod(name);
                if (!method) {
                    runtimeError("Undefined property '" + name + "'.");
                    return InterpretResult::RUNTIME_ERROR;
                }
                if (method->function->isGetter) {
                    push(instance); // as in OP_GET_PROPERTY: the receiver becomes the getter's slot 0, and its result replaces it
                    if (!call(method, 0)) return InterpretResult::RUNTIME_ERROR;
                    break;
                }
                push(VMValue{std::make_shared<VMBoundMethod>(instance, method)});
                break;
            }
            case OpCode::OP_CHECK_FIELDS: {
                if (!isVMInstance(peekStack(0)) && !isVMClass(peekStack(0))) { // (a class has static fields)
                    runtimeError("Only instances have fields.");
                    return InterpretResult::RUNTIME_ERROR;
                }
                break;
            }
            case OpCode::OP_SET_PROPERTY: {
                std::string name = asVMString(readConstant());
                VMValue value = pop();
                VMValue object = pop();
                if (isVMClass(object)) {
                    // Name.field = value: assigns a static field the class (or a superclass) declared; a class can't get new ones by assignment
                    VMClass* owner = asVMClass(object)->findStaticFieldOwner(name);
                    if (!owner) {
                        runtimeError("Undefined static field '" + name + "'.");
                        return InterpretResult::RUNTIME_ERROR;
                    }
                    owner->staticFields[name] = value;
                    push(value);
                    break;
                }
                if (!isVMInstance(object)) { // the compiler already emitted OP_CHECK_FIELDS, but this keeps the opcode safe on its own
                    runtimeError("Only instances have fields.");
                    return InterpretResult::RUNTIME_ERROR;
                }
                auto instance = asVMInstance(object);
                if (auto setter = instance->klass->findSetter(name)) {
                    // obj.name = value runs `set name(value)`; the assignment itself still evaluates to the value (the setter's return value is dropped)
                    VMValue ignored;
                    if (!callFunction(VMValue{std::make_shared<VMBoundMethod>(object, setter)}, {value}, ignored)) return InterpretResult::RUNTIME_ERROR;
                    push(value);
                    break;
                }
                auto existing = instance->fields.find(name);
                if (existing != instance->fields.end()) {
                    existing->second = value; // an existing field: nothing to check (a getter's name can never have become a field)
                } else {
                    auto method = instance->klass->findMethod(name);
                    if (method && method->function->isGetter) {
                        runtimeError("Can't assign to getter '" + name + "'.");
                        return InterpretResult::RUNTIME_ERROR;
                    }
                    instance->fields[name] = value; // creates the field on first assignment
                }
                push(value);
                break;
            }
            case OpCode::OP_DUP: {
                VMValue top = peekStack(0); // copy first: push() may reallocate the stack
                push(top);
                break;
            }
            case OpCode::OP_RETURN: {
                VMValue result = pop();
                size_t returningFromStackBase = currentFrame().stackBase;
                // `return` from inside a try body leaves the handlers of this call registered: drop them.
                while (!handlers.empty() && handlers.back().frameCount >= frames.size()) handlers.pop_back();
                std::shared_ptr<VMModule> finishedImport = currentFrame().importedModule; // copy: the frame is popped below

                // Close any of THIS call's locals that some closure captured (must happen BEFORE the stack is truncated below, or open upvalues would dangle)
                closeUpvalues(returningFromStackBase);

                frames.pop_back();

                if (frames.empty()) {
                    // The top-level script itself returned i.e the whole program is done.
                    return InterpretResult::OK;
                }

                // Discard everything the just-finished call left behind its callee value (at stackBase), all its arguments and locals (stackBase+1 and up) then push the return value where the caller can use it as this whole call-expression's result.
                stack.resize(returningFromStackBase);
                if (finishedImport) {
                    // An imported file finished its top-level code: the import expression's value is the module, and from now on it is cached.
                    currentlyLoading.erase(finishedImport->path);
                    moduleCache[finishedImport->path] = finishedImport;
                    push(VMValue{finishedImport});
                } else {
                    push(result);
                }
                // A call made by a native (callFunction) ends here: its result is on top of the stack and the native takes it from there. For the whole program baseFrames is 0, and the frames.empty() check above has already returned.
                if (frames.size() == baseFrames) return InterpretResult::OK;
                break;
            }
            default: {
                // Only reachable through a VM/compiler bug (e.g. a new opcode with no case above), never from a user script.
                runtimeError("Unknown opcode " + std::to_string(static_cast<int>(instruction)) + ".");
                return InterpretResult::RUNTIME_ERROR;
            }
        }
    }
}