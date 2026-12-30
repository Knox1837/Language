// error_classes.h: the built-in error classes, shared by both engines.
//
// `Error` and one subclass per kind of language error (see error_kind.h) are ordinary mylang classes, defined by a small prelude in mylang itself that each engine runs when it starts. That keeps them identical in both engines and means a program can subclass them like any other class. The engines then look the classes up once (by the names below) and keep them: a typed catch (`catch (e: TypeError)`) compares against those, not against whatever the program has since put in the global variable of the same name.
#pragma once
#include <string>

// The classes the prelude defines, base class first.
inline const char* const kErrorClassNames[] = {
    "Error", "TypeError", "ValueError", "RangeError", "KeyError", "NameError", "ArityError", "IOError", "LimitError", "ImportError",
};

// Every class the prelude defines: the error classes above, `AssertionError` (what a failed assert() raises; it is not the kind of any language error), then `Set`. Each engine looks all of these up after running the prelude, and an imported file shares them with the importing file.
inline const char* const kPreludeClassNames[] = {
    "Error", "TypeError", "ValueError", "RangeError", "KeyError", "NameError", "ArityError", "IOError", "LimitError", "ImportError", "AssertionError", "Set",
};

// Which class a typed catch sees a language error as, from its kind (info["kind"]). A thrown value (kind "user") has no class of its own unless it is an instance.
inline const char* errorClassNameForKind(const std::string& kind) {
    if (kind == "type") return "TypeError";
    if (kind == "value") return "ValueError";
    if (kind == "range") return "RangeError";
    if (kind == "key") return "KeyError";
    if (kind == "name") return "NameError";
    if (kind == "arity") return "ArityError";
    if (kind == "io") return "IOError";
    if (kind == "limit") return "LimitError";
    if (kind == "import") return "ImportError";
    return "Error"; // "other" (internal errors), and anything unknown
}

inline const char* errorPreludeSource() {
    return R"(
class Error {
    init(message = "") { this.message = message; }
    // "Name: message", or just "Name" when the message is empty (or the object has no message: a subclass whose init never set one). It uses only the hidden $className and string interpolation, which a program can't shadow.
    toString() {
        var text = "";
        try { text = "${this.message}"; } catch (e: NameError) { }
        var name = $className(this);
        return text == "" ? name : name + ": " + text;
    }
}
class TypeError < Error {}
class ValueError < Error {}
class RangeError < Error {}
class KeyError < Error {}
class NameError < Error {}
class ArityError < Error {}
class IOError < Error {}
class LimitError < Error {}
class ImportError < Error {}
class AssertionError < Error {}

// Set: a collection of distinct strings, numbers and booleans (the things a map can be keyed by), kept in a map. It only uses the methods of maps and arrays, never a global function, so a program's own variable called `keys` or `remove` cannot break it. It prints as Set{1, 2} (the subclass's name for a subclass) through its toString().
class Set {
    init(items = nil) {
        this.items = {};
        if (items != nil) {
            for (var x in items) { this.items[x] = true; }
        }
    }
    get size() { return this.items.length(); }
    isEmpty() { return this.items.length() == 0; }
    has(x) { return this.items.hasKey(x); }
    add(x) {
        if (this.items.hasKey(x)) { return false; }
        this.items[x] = true;
        return true;
    }
    remove(x) {
        if (!this.items.hasKey(x)) { return false; }
        this.items.remove(x);
        return true;
    }
    clear() { this.items = {}; }
    values() { return this.items.keys(); }
    copy() { return Set(this.items.keys()); }
    union(other) {
        var result = Set(this.items.keys());
        for (var x in other.values()) { result.add(x); }
        return result;
    }
    intersection(other) {
        var result = Set();
        for (var x in this.items.keys()) {
            if (other.has(x)) { result.add(x); }
        }
        return result;
    }
    difference(other) {
        var result = Set();
        for (var x in this.items.keys()) {
            if (!other.has(x)) { result.add(x); }
        }
        return result;
    }
    isSubsetOf(other) {
        for (var x in this.items.keys()) {
            if (!other.has(x)) { return false; }
        }
        return true;
    }
    equals(other) { return this.size == other.size and this.isSubsetOf(other); }
    toString() {
        var out = $className(this) + "{";
        var first = true;
        for (var x in this.items.keys()) {
            if (!first) { out += ", "; }
            first = false;
            out += "${x}";
        }
        return out + "}";
    }
}
)";
}