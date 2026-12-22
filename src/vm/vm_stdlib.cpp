// vm_stdlib.cpp: native functions for the VM. Names, arities and error messages match the tree-walker's stdlib (src/stdlib/) so both engines behave the same.
#include "vm_stdlib.h"
#include "../util/number_format.h"
#include "../util/basics.h"
#include "../util/json.h"
#include "../util/map_key.h"
#include "vm.h"
#include "vm_array.h"
#include "vm_array_lib.h"
#include "vm_class.h"
#include "vm_map.h"
#include "vm_map_lib.h"
#include "vm_native.h"
#include "vm_closure.h"
#include "vm_function.h"
#include "../util/file_io.h"
#include "../util/process.h"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <ctime>
#include <iostream>
#include <random>
#include <stdexcept>

// How a function prints: "<fn name>", or just "<fn>" for an anonymous one (def(x) { ... }).
static std::string functionLabel(const std::string& name) {
    return name.empty() ? "<fn>" : "<fn " + name + ">";
}

// `visiting` holds the arrays and maps currently being printed, so one that (directly or indirectly) contains itself prints "[...]" / "{...}" at the repeat instead of recursing until the stack overflows.
// `runMethods`: call a class's toString() method for an instance (toStringVMValue); `failed` is set when one fails (then `error` says what, or is empty if the VM already has the error pending) and the text is abandoned.
struct StringifyState {
    std::vector<const void*> visiting;
    bool runMethods = false;
    bool failed = false;
    std::string error;
};

static std::string stringifyImpl(const VMValue& value, StringifyState& state) {
    std::vector<const void*>& visiting = state.visiting;
    if (isVMNil(value)) return "nil";
    if (isVMBool(value)) return asVMBool(value) ? "true" : "false";
    if (isVMNumber(value)) {
        return formatNumber(asVMNumber(value)); // same function as the tree-walker (util/number_format.h)
    }
    if (isVMString(value)) return asVMString(value);
    if (isVMClosure(value)) return functionLabel(asVMClosure(value)->function->name);
    if (isVMFunction(value)) return functionLabel(asVMFunction(value)->name);
    if (isVMNative(value)) return "<native fn " + asVMNative(value)->name + ">";
    if (isVMClass(value)) return "<class " + asVMClass(value)->name + ">";
    if (isVMInstance(value)) {
        auto instance = asVMInstance(value);
        // A method named toString on the class (or inherited) is the instance's text. A getter of that name is not (it is a property), and neither is a field that holds a function.
        VM* vm = VM::active();
        auto method = state.runMethods && vm ? instance->klass->findMethod("toString") : nullptr;
        if (method && !method->function->isGetter) {
            VMValue text;
            // (a method that needs arguments fails here with the usual "Expected 1 arguments but got 0.", on the line of the call being run)
            if (!vm->callFunction(VMValue{std::make_shared<VMBoundMethod>(value, method)}, {}, text)) {
                state.failed = true; // already reported
                return "";
            }
            if (!isVMString(text)) {
                state.failed = true;
                state.error = "toString() must return a string.";
                return "";
            }
            return asVMString(text);
        }
        if (instance->klass->isSetClass()) {
            // a Set prints its elements, in the order values() gives them, the way an array prints its own: Set{1, 2, 3}
            std::string out = instance->klass->name + "{";
            auto items = instance->fields.find("items");
            if (items != instance->fields.end() && isVMMap(items->second)) {
                bool first = true;
                for (const auto& entry : asVMMap(items->second)->entries) {
                    if (!first) out += ", ";
                    first = false;
                    out += stringifyImpl(keyToValue<VMValue>(entry.first), state);
                }
            }
            return out + "}";
        }
        if (instance->klass->isErrorClass()) {
            // an Error object prints as "Name: message" (just "Name" when the message is empty)
            auto message = instance->fields.find("message");
            std::string text = message == instance->fields.end() ? "" : stringifyImpl(message->second, state);
            if (state.failed) return "";
            return text.empty() ? instance->klass->name : instance->klass->name + ": " + text;
        }
        return "<instance of " + instance->klass->name + ">";
    }
    if (isVMModule(value)) return "<module>";
    if (isVMBoundMethod(value)) return functionLabel(asVMBoundMethod(value)->method->function->name); // a bound method prints like the plain function, as in the tree-walker
    if (isVMArray(value)) {
        auto array = asVMArray(value);
        if (std::find(visiting.begin(), visiting.end(), array.get()) != visiting.end()) return "[...]";
        visiting.push_back(array.get());
        // Elements print like top-level values (so strings appear WITHOUT quotes: [a, b]), matching the tree-walker.
        std::string out = "[";
        for (size_t i = 0; i < array->elements.size(); i++) {
            if (i > 0) out += ", ";
            const VMValue element = array->elements[i]; // (a copy: a toString() that runs for it may change the array)
            out += stringifyImpl(element, state);
            if (state.failed) return ""; // a toString() failed: stop, so no later element runs one more with an error pending
        }
        out += "]";
        visiting.pop_back();
        return out;
    }
    if (isVMMap(value)) {
        auto map = asVMMap(value);
        if (std::find(visiting.begin(), visiting.end(), map.get()) != visiting.end()) return "{...}";
        visiting.push_back(map.get());
        // Like the tree-walker: keys are quoted, values print like top-level values, and entries come out in key-sorted order.
        // (A snapshot: a toString() that runs for a value may change the map.)
        const std::vector<std::pair<MapKey, VMValue>> entries(map->entries.begin(), map->entries.end());
        std::string out = "{";
        bool first = true;
        for (const auto& entry : entries) {
            if (!first) out += ", ";
            first = false;
            // A string key is quoted, so {"1": x} and {1: x} look different; a number or boolean key prints bare.
            out += (std::holds_alternative<std::string>(entry.first.value) ? "\"" + std::get<std::string>(entry.first.value) + "\"" : stringifyImpl(keyToValue<VMValue>(entry.first), state)) + ": " + stringifyImpl(entry.second, state);
            if (state.failed) return "";
        }
        out += "}";
        visiting.pop_back();
        return out;
    }
    return "nil";
}

std::string stringifyVMValue(const VMValue& value) {
    StringifyState state; // runMethods is false: nothing a user wrote is called
    return stringifyImpl(value, state);
}

bool hasToStringMethod(const VMValue& value) {
    if (!isVMInstance(value)) return false;
    auto method = asVMInstance(value)->klass->findMethod("toString");
    return method && !method->function->isGetter;
}

bool toStringVMValue(const VMValue& value, std::string& out, std::string& error) {
    StringifyState state;
    state.runMethods = true;
    std::string text = stringifyImpl(value, state);
    if (state.failed) {
        error = state.error;
        return false;
    }
    out = std::move(text);
    return true;
}

// helpers

using Globals = std::unordered_map<std::string, VMValue>;

static bool needNumber(const VMValue& v, std::string& error) {
    if (isVMNumber(v)) return true;
    error = "Expected a number argument.";
    return false;
}

static bool needString(const VMValue& v, std::string& error) {
    if (isVMString(v)) return true;
    error = "Expected a string argument.";
    return false;
}

static void define(Globals& globals, const std::string& name, int arity, VMNative::Fn fn) {
    globals[name] = VMValue{std::make_shared<VMNative>(name, arity, std::move(fn))};
}

// One-argument function that takes a number and returns a number through a plain C math function (no domain check; the few that need one are written out below).
static void defineMath1(Globals& globals, const std::string& name, double (*f)(double)) {
    define(globals, name, 1, [f](std::vector<VMValue>& args, VMValue& result, std::string& error) {
        if (!needNumber(args[0], error)) return false;
        result = f(asVMNumber(args[0]));
        return true;
    });
}

// One RNG shared by random()/randomInt() for the whole program run, like the tree-walker's.
static std::mt19937& rng() {
    static std::mt19937 engine(std::random_device{}());
    return engine;
}

// math

static void registerMath(Globals& globals) {
    define(globals, "clock", 0, [](std::vector<VMValue>&, VMValue& result, std::string&) {
        result = static_cast<double>(std::clock()) / CLOCKS_PER_SEC;
        return true;
    });

    define(globals, "time", 0, [](std::vector<VMValue>&, VMValue& result, std::string&) {
        result = wallClockSeconds(); // wall clock, fractional (clock() is CPU time)
        return true;
    });

    defineMath1(globals, "abs",   [](double x) { return std::fabs(x); });
    defineMath1(globals, "floor", [](double x) { return std::floor(x); });
    defineMath1(globals, "ceil",  [](double x) { return std::ceil(x); });
    defineMath1(globals, "round", [](double x) { return std::round(x); });
    defineMath1(globals, "sin",   [](double x) { return std::sin(x); });
    defineMath1(globals, "cos",   [](double x) { return std::cos(x); });
    defineMath1(globals, "tan",   [](double x) { return std::tan(x); });

    define(globals, "sqrt", 1, [](std::vector<VMValue>& args, VMValue& result, std::string& error) {
        if (!needNumber(args[0], error)) return false;
        double n = asVMNumber(args[0]);
        if (n < 0) {
            error = "Cannot take the square root of a negative number.";
            return false;
        }
        result = std::sqrt(n);
        return true;
    });

    define(globals, "pow", 2, [](std::vector<VMValue>& args, VMValue& result, std::string& error) {
        if (!needNumber(args[0], error) || !needNumber(args[1], error)) return false;
        result = std::pow(asVMNumber(args[0]), asVMNumber(args[1]));
        return true;
    });

    define(globals, "min", 2, [](std::vector<VMValue>& args, VMValue& result, std::string& error) {
        if (!needNumber(args[0], error) || !needNumber(args[1], error)) return false;
        result = std::min(asVMNumber(args[0]), asVMNumber(args[1]));
        return true;
    });

    define(globals, "max", 2, [](std::vector<VMValue>& args, VMValue& result, std::string& error) {
        if (!needNumber(args[0], error) || !needNumber(args[1], error)) return false;
        result = std::max(asVMNumber(args[0]), asVMNumber(args[1]));
        return true;
    });

    define(globals, "log", 1, [](std::vector<VMValue>& args, VMValue& result, std::string& error) {
        if (!needNumber(args[0], error)) return false;
        double n = asVMNumber(args[0]);
        if (n <= 0) {
            error = "Argument must be positive.";
            return false;
        }
        result = std::log(n);
        return true;
    });

    define(globals, "log10", 1, [](std::vector<VMValue>& args, VMValue& result, std::string& error) {
        if (!needNumber(args[0], error)) return false;
        double n = asVMNumber(args[0]);
        if (n <= 0) {
            error = "Argument must be positive.";
            return false;
        }
        result = std::log10(n);
        return true;
    });

    // Constants: plain global values, not functions, so they're used as `PI` rather than `PI()`.
    globals["PI"] = VMValue{3.14159265358979323846};
    globals["E"] = VMValue{2.71828182845904523536};

    // random(): a float in [0, 1)
    define(globals, "random", 0, [](std::vector<VMValue>&, VMValue& result, std::string&) {
        std::uniform_real_distribution<double> dist(0.0, 1.0);
        result = dist(rng());
        return true;
    });

    // randomInt(min, max): inclusive integer range
    define(globals, "randomInt", 2, [](std::vector<VMValue>& args, VMValue& result, std::string& error) {
        if (!needNumber(args[0], error) || !needNumber(args[1], error)) return false;
        int lo = static_cast<int>(asVMNumber(args[0]));
        int hi = static_cast<int>(asVMNumber(args[1]));
        if (lo > hi) {
            error = "min must not be greater than max.";
            return false;
        }
        std::uniform_int_distribution<int> dist(lo, hi);
        result = static_cast<double>(dist(rng()));
        return true;
    });

    // setSeed(n): reseeds the shared RNG so random()/randomInt() become reproducible
    define(globals, "setSeed", 1, [](std::vector<VMValue>& args, VMValue& result, std::string& error) {
        if (!needNumber(args[0], error)) return false;
        rng().seed(static_cast<unsigned int>(asVMNumber(args[0])));
        result = std::monostate{};
        return true;
    });
}

// string

static void registerString(Globals& globals) {
    define(globals, "len", 1, [](std::vector<VMValue>& args, VMValue& result, std::string& error) {
        if (!needString(args[0], error)) return false;
        result = static_cast<double>(asVMString(args[0]).size());
        return true;
    });

    define(globals, "str", 1, [](std::vector<VMValue>& args, VMValue& result, std::string& error) {
        std::string text;
        if (!toStringVMValue(args[0], text, error)) return false; // (a toString() that failed: the error is pending, or `error` says it)
        result = std::move(text);
        return true;
    });
    globals["$str"] = globals["str"]; // what "${...}" in a string calls (see Lexer::string_): a name no program can type, so it cannot be shadowed

    define(globals, "upper", 1, [](std::vector<VMValue>& args, VMValue& result, std::string& error) {
        if (!needString(args[0], error)) return false;
        std::string s = asVMString(args[0]);
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::toupper(c); });
        result = std::move(s);
        return true;
    });

    define(globals, "lower", 1, [](std::vector<VMValue>& args, VMValue& result, std::string& error) {
        if (!needString(args[0], error)) return false;
        std::string s = asVMString(args[0]);
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::tolower(c); });
        result = std::move(s);
        return true;
    });

    // substring(s, start, end): end-exclusive, like Python's s[start:end]
    define(globals, "substring", 3, [](std::vector<VMValue>& args, VMValue& result, std::string& error) {
        if (!needString(args[0], error)) return false;
        if (!isVMNumber(args[1]) || !isVMNumber(args[2])) {
            error = "start/end must be numbers.";
            return false;
        }
        const std::string& s = asVMString(args[0]);
        int start = static_cast<int>(asVMNumber(args[1]));
        int end = static_cast<int>(asVMNumber(args[2]));
        int len = static_cast<int>(s.size());
        if (start < 0 || end > len || start > end) {
            error = "Index out of range.";
            return false;
        }
        result = s.substr(start, end - start);
        return true;
    });

    // charAt(s, i): a single character as a 1-length string
    define(globals, "charAt", 2, [](std::vector<VMValue>& args, VMValue& result, std::string& error) {
        if (!needString(args[0], error)) return false;
        if (!isVMNumber(args[1])) {
            error = "Index must be a number.";
            return false;
        }
        const std::string& s = asVMString(args[0]);
        int i = static_cast<int>(asVMNumber(args[1]));
        if (i < 0 || i >= static_cast<int>(s.size())) {
            error = "Index out of range.";
            return false;
        }
        result = std::string(1, s[i]);
        return true;
    });

    // find(s, sub): index of the first occurrence, or -1 if not found
    define(globals, "find", 2, [](std::vector<VMValue>& args, VMValue& result, std::string& error) {
        if (!needString(args[0], error) || !needString(args[1], error)) return false;
        size_t pos = asVMString(args[0]).find(asVMString(args[1]));
        result = pos == std::string::npos ? -1.0 : static_cast<double>(pos);
        return true;
    });

    define(globals, "startsWith", 2, [](std::vector<VMValue>& args, VMValue& result, std::string& error) {
        if (!needString(args[0], error) || !needString(args[1], error)) return false;
        const std::string& s = asVMString(args[0]);
        const std::string& prefix = asVMString(args[1]);
        result = s.size() >= prefix.size() && s.compare(0, prefix.size(), prefix) == 0;
        return true;
    });

    define(globals, "endsWith", 2, [](std::vector<VMValue>& args, VMValue& result, std::string& error) {
        if (!needString(args[0], error) || !needString(args[1], error)) return false;
        const std::string& s = asVMString(args[0]);
        const std::string& suffix = asVMString(args[1]);
        result = s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
        return true;
    });

    // trim(s): strips leading/trailing whitespace (spaces, tabs, carriage returns, newlines)
    define(globals, "trim", 1, [](std::vector<VMValue>& args, VMValue& result, std::string& error) {
        if (!needString(args[0], error)) return false;
        const std::string& s = asVMString(args[0]);
        size_t start = s.find_first_not_of(" \t\r\n");
        if (start == std::string::npos) {
            result = std::string(""); // all whitespace
            return true;
        }
        size_t end = s.find_last_not_of(" \t\r\n");
        result = s.substr(start, end - start + 1);
        return true;
    });

    // replace(s, old, new): replaces ALL occurrences of old with new
    define(globals, "replace", 3, [](std::vector<VMValue>& args, VMValue& result, std::string& error) {
        if (!needString(args[0], error) || !needString(args[1], error) || !needString(args[2], error)) return false;
        const std::string& s = asVMString(args[0]);
        const std::string& oldStr = asVMString(args[1]);
        const std::string& newStr = asVMString(args[2]);
        if (oldStr.empty()) {
            error = "old string must not be empty.";
            return false;
        }
        std::string out;
        size_t pos = 0, prev = 0;
        while ((pos = s.find(oldStr, prev)) != std::string::npos) {
            out += s.substr(prev, pos - prev);
            out += newStr;
            prev = pos + oldStr.size();
        }
        out += s.substr(prev);
        result = std::move(out);
        return true;
    });

    // split(s, delimiter): an array of the pieces. A delimiter that never occurs still gives a 1-element array (Python-style); an empty delimiter is an error.
    define(globals, "split", 2, [](std::vector<VMValue>& args, VMValue& result, std::string& error) {
        if (!needString(args[0], error) || !needString(args[1], error)) return false;
        const std::string& s = asVMString(args[0]);
        const std::string& delim = asVMString(args[1]);
        if (delim.empty()) {
            error = "delimiter must not be empty.";
            return false;
        }
        auto out = std::make_shared<VMArray>();
        size_t start = 0, pos;
        while ((pos = s.find(delim, start)) != std::string::npos) {
            out->elements.push_back(s.substr(start, pos - start));
            start = pos + delim.size();
        }
        out->elements.push_back(s.substr(start)); // the final piece after the last delimiter
        result = out;
        return true;
    });

    // ord(s) / chr(n): code point <-> one-character string; see util/basics.h
    define(globals, "ord", 1, [](std::vector<VMValue>& args, VMValue& result, std::string& error) {
        if (!needString(args[0], error)) return false;
        uint32_t codePoint = 0;
        if (!decodeOneCodePoint(asVMString(args[0]), codePoint)) {
            error = ordError();
            return false;
        }
        result = static_cast<double>(codePoint);
        return true;
    });
    define(globals, "chr", 1, [](std::vector<VMValue>& args, VMValue& result, std::string& error) {
        if (!needNumber(args[0], error)) return false;
        uint32_t codePoint = 0;
        if (!codePointFromNumber(asVMNumber(args[0]), codePoint)) {
            error = chrError();
            return false;
        }
        result = encodeCodePoint(codePoint);
        return true;
    });

    // join(arr, delimiter): the inverse of split(); elements are stringified exactly like str()/print
    define(globals, "join", 2, [](std::vector<VMValue>& args, VMValue& result, std::string& error) {
        if (!isVMArray(args[0])) {
            error = "First argument must be an array.";
            return false;
        }
        if (!needString(args[1], error)) return false;
        const std::string& delim = asVMString(args[1]);
        auto array = asVMArray(args[0]);
        std::string out;
        for (size_t i = 0; i < array->elements.size(); i++) {
            if (i > 0) out += delim;
            std::string text;
            const VMValue element = array->elements[i]; // (a copy: a toString() that runs for it may change the array)
            if (!toStringVMValue(element, text, error)) return false;
            out += text;
        }
        result = std::move(out);
        return true;
    });

    // toNumber(s): parses a string into a number; an error on invalid input
    define(globals, "toNumber", 1, [](std::vector<VMValue>& args, VMValue& result, std::string& error) {
        if (!needString(args[0], error)) return false;
        const std::string& s = asVMString(args[0]);
        try {
            size_t consumed;
            double n = std::stod(s, &consumed);
            if (consumed != s.size()) {
                error = "Invalid number: '" + s + "'.";
                return false;
            }
            result = n;
            return true;
        } catch (const std::invalid_argument&) {
            error = "Invalid number: '" + s + "'.";
            return false;
        } catch (const std::out_of_range&) {
            error = "Number out of range: '" + s + "'.";
            return false;
        }
    });
}

// type

static void registerType(Globals& globals) {
    define(globals, "isNumber", 1, [](std::vector<VMValue>& args, VMValue& result, std::string&) {
        result = isVMNumber(args[0]);
        return true;
    });

    define(globals, "isString", 1, [](std::vector<VMValue>& args, VMValue& result, std::string&) {
        result = isVMString(args[0]);
        return true;
    });

    define(globals, "isBool", 1, [](std::vector<VMValue>& args, VMValue& result, std::string&) {
        result = isVMBool(args[0]);
        return true;
    });

    define(globals, "isArray", 1, [](std::vector<VMValue>& args, VMValue& result, std::string&) {
        result = isVMArray(args[0]);
        return true;
    });

    define(globals, "isMap", 1, [](std::vector<VMValue>& args, VMValue& result, std::string&) {
        result = isVMMap(args[0]);
        return true;
    });

    // type(x): the type's name as a string. Closures, natives, classes and bound methods are all "function" (the same set isFunction() accepts).
    define(globals, "type", 1, [](std::vector<VMValue>& args, VMValue& result, std::string&) {
        const VMValue& v = args[0];
        const char* name = "module";
        if (isVMNil(v)) name = "nil";
        else if (isVMNumber(v)) name = "number";
        else if (isVMBool(v)) name = "bool";
        else if (isVMString(v)) name = "string";
        else if (isVMClosure(v) || isVMFunction(v) || isVMNative(v) || isVMClass(v) || isVMBoundMethod(v)) name = "function";
        else if (isVMArray(v)) name = "array";
        else if (isVMMap(v)) name = "map";
        else if (isVMInstance(v)) name = "instance";
        result = std::string(name);
        return true;
    });

    define(globals, "isNil", 1, [](std::vector<VMValue>& args, VMValue& result, std::string&) {
        result = isVMNil(args[0]);
        return true;
    });

    // Covers both user functions (closures) and native functions, like the tree-walker's isFunction (which accepts any Callable).
    define(globals, "isFunction", 1, [](std::vector<VMValue>& args, VMValue& result, std::string&) {
        result = isVMClosure(args[0]) || isVMNative(args[0]) || isVMClass(args[0]) || isVMBoundMethod(args[0]);
        return true;
    });
}

// range(stop) / range(start, stop) / range(start, stop, step): a new array of numbers, stop excluded; see buildRange() in util/basics.h
static void registerRange(Globals& globals) {
    auto native = std::make_shared<VMNative>("range", 1, [](std::vector<VMValue>& args, VMValue& result, std::string& error) {
        double numbers[3] = {0, 0, 1}; // start, stop, step
        for (const VMValue& arg : args) {
            if (!needNumber(arg, error)) return false;
        }
        if (args.size() == 1) {
            numbers[1] = asVMNumber(args[0]);
        } else {
            for (size_t i = 0; i < args.size(); i++) numbers[i] = asVMNumber(args[i]);
        }
        std::vector<double> values;
        if (!buildRange(numbers[0], numbers[1], numbers[2], values, error)) return false;
        auto out = std::make_shared<VMArray>();
        out->elements.reserve(values.size());
        for (double v : values) out->elements.push_back(v);
        result = out;
        return true;
    });
    native->maxArity = 3;
    globals["range"] = VMValue{native};
}

// io

// JSON <-> VM values (the text handling itself is in util/json.h, shared with the tree-walker, whose io_lib.cpp has the same conversions).
static VMValue vmFromJson(const JsonValue& json) {
    switch (json.type) {
        case JsonValue::Type::Null: return VMValue{};
        case JsonValue::Type::Bool: return VMValue{json.boolean};
        case JsonValue::Type::Number: return VMValue{json.number};
        case JsonValue::Type::String: return VMValue{json.text};
        case JsonValue::Type::Array: {
            auto array = std::make_shared<VMArray>();
            array->elements.reserve(json.items.size());
            for (const JsonValue& item : json.items) array->elements.push_back(vmFromJson(item));
            return VMValue{array};
        }
        case JsonValue::Type::Object: {
            auto map = std::make_shared<VMMap>();
            for (size_t i = 0; i < json.items.size(); i++) putKey(map->entries, VMValue{json.keys[i]}, vmFromJson(json.items[i]));
            return VMValue{map};
        }
    }
    return VMValue{};
}

static std::string vmKeyText(const MapKey& key) {
    if (const bool* b = std::get_if<bool>(&key.value)) return *b ? "true" : "false";
    if (const double* d = std::get_if<double>(&key.value)) return formatNumber(*d);
    return std::get<std::string>(key.value);
}

static bool vmToJson(const VMValue& value, JsonValue& out, std::vector<const void*>& path, std::string& error) {
    if (isVMNil(value)) {
        out.type = JsonValue::Type::Null;
    } else if (isVMBool(value)) {
        out.type = JsonValue::Type::Bool;
        out.boolean = asVMBool(value);
    } else if (isVMNumber(value)) {
        if (!std::isfinite(asVMNumber(value))) {
            error = "JSON can't hold NaN or infinity.";
            return false;
        }
        out.type = JsonValue::Type::Number;
        out.number = asVMNumber(value);
    } else if (isVMString(value)) {
        out.type = JsonValue::Type::String;
        out.text = asVMString(value);
    } else if (isVMArray(value) || isVMMap(value)) {
        const void* identity = isVMArray(value) ? static_cast<const void*>(asVMArray(value).get()) : static_cast<const void*>(asVMMap(value).get());
        for (const void* open : path) {
            if (open == identity) {
                error = "JSON can't hold a value that contains itself.";
                return false;
            }
        }
        if (static_cast<int>(path.size()) >= kMaxJsonDepth) {
            error = "JSON can't nest deeper than " + std::to_string(kMaxJsonDepth) + " levels.";
            return false;
        }
        path.push_back(identity);
        if (isVMArray(value)) {
            out.type = JsonValue::Type::Array;
            for (const VMValue& element : asVMArray(value)->elements) {
                out.items.emplace_back();
                if (!vmToJson(element, out.items.back(), path, error)) return false;
            }
        } else {
            out.type = JsonValue::Type::Object;
            for (const auto& entry : asVMMap(value)->entries) {
                std::string name = vmKeyText(entry.first);
                for (const std::string& seen : out.keys) {
                    if (seen == name) {
                        error = "JSON can't hold two map keys that become the same text: \"" + name + "\".";
                        return false;
                    }
                }
                out.keys.push_back(std::move(name));
                out.items.emplace_back();
                if (!vmToJson(entry.second, out.items.back(), path, error)) return false;
            }
        }
        path.pop_back();
    } else {
        const char* kind = isVMInstance(value) ? "an instance"
                         : (isVMClosure(value) || isVMFunction(value) || isVMNative(value) || isVMClass(value) || isVMBoundMethod(value)) ? "a function" : "a module";
        error = std::string("Can't convert ") + kind + " to JSON.";
        return false;
    }
    return true;
}

static void registerIo(Globals& globals) {
    // jsonParse(text) / jsonStringify(value, indent?) / getenv(name): see util/json.h and util/basics.h; the tree-walker's io_lib.cpp has the same three.
    define(globals, "jsonParse", 1, [](std::vector<VMValue>& args, VMValue& result, std::string& error) {
        if (!needString(args[0], error)) return false;
        JsonValue json;
        if (!parseJson(asVMString(args[0]), json, error)) return false;
        result = vmFromJson(json);
        return true;
    });
    {
        auto stringify = std::make_shared<VMNative>("jsonStringify", 1, [](std::vector<VMValue>& args, VMValue& result, std::string& error) {
            int indent = 0;
            if (args.size() == 2) {
                if (!needNumber(args[1], error)) return false;
                const double requested = asVMNumber(args[1]);
                if (!(requested >= 0 && requested <= 10) || requested != std::floor(requested)) {
                    error = "jsonStringify() indent must be a whole number from 0 to 10.";
                    return false;
                }
                indent = static_cast<int>(requested);
            }
            JsonValue json;
            std::vector<const void*> path;
            if (!vmToJson(args[0], json, path, error)) return false;
            result = jsonToText(json, indent);
            return true;
        });
        stringify->maxArity = 2;
        globals["jsonStringify"] = VMValue{stringify};
    }
    define(globals, "getenv", 1, [](std::vector<VMValue>& args, VMValue& result, std::string& error) {
        if (!needString(args[0], error)) return false;
        std::string value;
        if (readEnvironmentVariable(asVMString(args[0]), value)) result = std::move(value);
        else result = VMValue{};
        return true;
    });

    // input(): reads a full line from stdin. Returns "" (not an error) on EOF or stream failure, so a script can loop until it sees an empty string.
    define(globals, "input", 0, [](std::vector<VMValue>&, VMValue& result, std::string&) {
        std::string line;
        if (!std::getline(std::cin, line)) {
            result = std::string("");
            return true;
        }
        result = std::move(line);
        return true;
    });

    // File functions: a relative path is relative to the folder the program was started from (not to the script). Failures are ordinary runtime errors, so a script can catch them with try/catch. The work is in util/file_io.h, shared with the tree-walker.
    define(globals, "readFile", 1, [](std::vector<VMValue>& args, VMValue& result, std::string& error) {
        if (!needString(args[0], error)) return false;
        std::string text;
        if (!fileio::readAll(asVMString(args[0]), text, error)) return false;
        result = std::move(text);
        return true;
    });

    define(globals, "writeFile", 2, [](std::vector<VMValue>& args, VMValue& result, std::string& error) {
        if (!needString(args[0], error) || !needString(args[1], error)) return false;
        if (!fileio::writeAll(asVMString(args[0]), asVMString(args[1]), false, error)) return false;
        result = std::monostate{};
        return true;
    });

    define(globals, "appendFile", 2, [](std::vector<VMValue>& args, VMValue& result, std::string& error) {
        if (!needString(args[0], error) || !needString(args[1], error)) return false;
        if (!fileio::writeAll(asVMString(args[0]), asVMString(args[1]), true, error)) return false;
        result = std::monostate{};
        return true;
    });

    define(globals, "readLines", 1, [](std::vector<VMValue>& args, VMValue& result, std::string& error) {
        if (!needString(args[0], error)) return false;
        std::string text;
        if (!fileio::readAll(asVMString(args[0]), text, error)) return false;
        auto lines = std::make_shared<VMArray>();
        for (std::string& line : fileio::splitLines(text)) lines->elements.push_back(VMValue{std::move(line)});
        result = VMValue{lines};
        return true;
    });

    define(globals, "fileExists", 1, [](std::vector<VMValue>& args, VMValue& result, std::string& error) {
        if (!needString(args[0], error)) return false;
        result = fileio::exists(asVMString(args[0]));
        return true;
    });

    define(globals, "deleteFile", 1, [](std::vector<VMValue>& args, VMValue& result, std::string& error) {
        if (!needString(args[0], error)) return false;
        bool removed = false;
        if (!fileio::removeFile(asVMString(args[0]), removed, error)) return false;
        result = removed;
        return true;
    });

    define(globals, "isFile", 1, [](std::vector<VMValue>& args, VMValue& result, std::string& error) {
        if (!needString(args[0], error)) return false;
        result = fileio::isFile(asVMString(args[0]));
        return true;
    });

    define(globals, "isDir", 1, [](std::vector<VMValue>& args, VMValue& result, std::string& error) {
        if (!needString(args[0], error)) return false;
        result = fileio::isDir(asVMString(args[0]));
        return true;
    });

    define(globals, "listDir", 1, [](std::vector<VMValue>& args, VMValue& result, std::string& error) {
        if (!needString(args[0], error)) return false;
        std::vector<std::string> names;
        if (!fileio::listDir(asVMString(args[0]), names, error)) return false;
        auto out = std::make_shared<VMArray>();
        for (std::string& name : names) out->elements.push_back(VMValue{std::move(name)});
        result = VMValue{out};
        return true;
    });

    define(globals, "makeDir", 1, [](std::vector<VMValue>& args, VMValue& result, std::string& error) {
        if (!needString(args[0], error)) return false;
        bool created = false;
        if (!fileio::makeDir(asVMString(args[0]), created, error)) return false;
        result = created;
        return true;
    });

    define(globals, "removeDir", 1, [](std::vector<VMValue>& args, VMValue& result, std::string& error) {
        if (!needString(args[0], error)) return false;
        bool removed = false;
        if (!fileio::removeDir(asVMString(args[0]), removed, error)) return false;
        result = removed;
        return true;
    });

    define(globals, "renameFile", 2, [](std::vector<VMValue>& args, VMValue& result, std::string& error) {
        if (!needString(args[0], error) || !needString(args[1], error)) return false;
        if (!fileio::renameEntry(asVMString(args[0]), asVMString(args[1]), error)) return false;
        result = VMValue{};
        return true;
    });

    define(globals, "copyFile", 2, [](std::vector<VMValue>& args, VMValue& result, std::string& error) {
        if (!needString(args[0], error) || !needString(args[1], error)) return false;
        if (!fileio::copyFile(asVMString(args[0]), asVMString(args[1]), error)) return false;
        result = VMValue{};
        return true;
    });
}

// gc() and heapSize() exist mainly so scripts (and tests) can observe the garbage collector. They are VM-only: the tree-walker has no such functions.
static void registerGc(Globals& globals) {
    // gc(): run a collection now; returns how many heap objects it freed.
    define(globals, "gc", 0, [](std::vector<VMValue>&, VMValue& result, std::string&) {
        result = static_cast<double>(GC::collect());
        return true;
    });
    // heapSize(): how many heap objects (arrays, maps, instances, classes, closures, upvalues, modules, natives) exist right now.
    define(globals, "heapSize", 0, [](std::vector<VMValue>&, VMValue& result, std::string&) {
        result = static_cast<double>(GC::liveCount());
        return true;
    });
}

// error(value): raises `value` as a runtime error. The VM delivers it to the innermost `try`, or prints "[line N] Runtime error: " and the value's printed form.
static void registerError(Globals& globals) {
    define(globals, "error", 1, [](std::vector<VMValue>& args, VMValue&, std::string&) {
        VM::active()->raiseError(args[0]);
        return false; // the error is now pending; a native that fails with one returns false and sets no message of its own
    });
}

// assert, exit, args: see the tree-walker's stdlib.cpp for the behavior; the two engines match.
static void registerProcess(Globals& globals) {
    // assert(cond) / assert(cond, message): raises `message` (any value) or "Assertion failed." when `cond` is falsy, exactly like error(value).
    auto assertFn = std::make_shared<VMNative>("assert", 1, [](std::vector<VMValue>& args, VMValue&, std::string&) {
        if (isVMTruthy(args[0])) return true;
        VM::active()->raiseError(args.size() > 1 ? args[1] : VMValue{std::string("Assertion failed.")});
        return false;
    });
    assertFn->maxArity = 2;
    globals["assert"] = VMValue{assertFn};

    // exit() / exit(code): ends the program at once with that exit code (default 0).
    auto exitFn = std::make_shared<VMNative>("exit", 0, [](std::vector<VMValue>& args, VMValue&, std::string& error) {
        int code = 0;
        if (!args.empty()) {
            if (!needNumber(args[0], error)) return false;
            if (!toExitCode(asVMNumber(args[0]), code)) {
                error = "Exit code is out of range.";
                return false;
            }
        }
        exitProcess(code);
    });
    exitFn->maxArity = 1;
    globals["exit"] = VMValue{exitFn};

    // args(): the command-line arguments after the script's path, as an array of strings.
    define(globals, "args", 0, [](std::vector<VMValue>&, VMValue& result, std::string&) {
        auto out = std::make_shared<VMArray>();
        for (const std::string& a : scriptArgs()) out->elements.push_back(a);
        result = out;
        return true;
    });
}

void registerVMStdlib(std::unordered_map<std::string, VMValue>& globals) {
    registerMath(globals);
    registerString(globals);
    registerType(globals);
    registerIo(globals);
    registerRange(globals);
    registerVMArrayLib(globals); // push, pop, length, ... (the array functions live in their own file)
    registerVMMapLib(globals);   // keys, values, hasKey, remove
    registerGc(globals);         // gc, heapSize
    registerError(globals);      // error
    registerProcess(globals);    // assert, exit, args
}