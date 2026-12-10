// error_classes.h: the built-in error classes, shared by both engines.
//
// `Error` and one subclass per kind of language error (see error_kind.h) are ordinary mylang classes, defined by a small prelude in mylang itself that each engine runs when it starts. That keeps them identical in both engines and means a program can subclass them like any other class. The engines then look the classes up once (by the names below) and keep them: a typed catch (`catch (e: TypeError)`) compares against those, not against whatever the program has since put in the global variable of the same name.
#pragma once
#include <string>

// The classes the prelude defines, base class first.
inline const char* const kErrorClassNames[] = {
    "Error", "TypeError", "ValueError", "RangeError", "KeyError", "NameError", "ArityError", "IOError", "LimitError", "ImportError",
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
)";
}