// io_lib.cpp: input() reads a full line from stdin; readFile, writeFile, appendFile, readLines, fileExists, deleteFile, isFile, isDir, listDir, makeDir, removeDir, renameFile and copyFile work on files and folders (the work itself is in util/file_io.h, shared with the VM). 
// Returns "" (not an error) on EOF/stream failure, so scripts reading input in a loop can just check for an empty string rather than handling an exception.

#include "io_lib.h"
#include "native_function.h"
#include "../interpreter/array_object.h"
#include "../interpreter/map_object.h"
#include "../util/basics.h"
#include "../util/file_io.h"
#include "../util/json.h"
#include "../util/map_key.h"
#include <iostream>

static const std::string& requireString(const std::string& fnName, const Value& v) {
    if (!std::holds_alternative<std::string>(v)) {
        throw nativeError(fnName, "Expected a string argument.");
    }
    return std::get<std::string>(v);
}

namespace {
// JSON <-> script values (the text handling itself is in util/json.h). null/true/false/numbers/strings are the obvious values, an array is an array, an object is a map; a repeated name in an object keeps its last value.
Value fromJson(const JsonValue& json) {
    switch (json.type) {
        case JsonValue::Type::Null: return std::monostate{};
        case JsonValue::Type::Bool: return json.boolean;
        case JsonValue::Type::Number: return json.number;
        case JsonValue::Type::String: return json.text;
        case JsonValue::Type::Array: {
            auto array = std::make_shared<ArrayObject>();
            array->elements.reserve(json.items.size());
            for (const JsonValue& item : json.items) array->elements.push_back(fromJson(item));
            return array;
        }
        case JsonValue::Type::Object: {
            auto map = std::make_shared<MapObject>();
            for (size_t i = 0; i < json.items.size(); i++) putKey(map->entries, Value{json.keys[i]}, fromJson(json.items[i]));
            return map;
        }
    }
    return std::monostate{};
}

// The text a map key becomes as a JSON member name: a string as it is, a number or boolean as it prints.
std::string keyText(const MapKey& key) {
    if (const bool* b = std::get_if<bool>(&key.value)) return *b ? "true" : "false";
    if (const double* d = std::get_if<double>(&key.value)) return formatNumber(*d);
    return std::get<std::string>(key.value);
}

// The reverse. Returns false and sets `error` for something JSON can't hold: a function, class, instance or module, NaN or infinity, a value that contains itself, or nesting deeper than the parser would accept. `path` holds the arrays and maps being converted right now (to spot a cycle).
bool toJson(const Value& value, JsonValue& out, std::vector<const void*>& path, std::string& error) {
    if (std::holds_alternative<std::monostate>(value)) {
        out.type = JsonValue::Type::Null;
    } else if (const bool* b = std::get_if<bool>(&value)) {
        out.type = JsonValue::Type::Bool;
        out.boolean = *b;
    } else if (const double* d = std::get_if<double>(&value)) {
        if (!std::isfinite(*d)) {
            error = "JSON can't hold NaN or infinity.";
            return false;
        }
        out.type = JsonValue::Type::Number;
        out.number = *d;
    } else if (const std::string* s = std::get_if<std::string>(&value)) {
        out.type = JsonValue::Type::String;
        out.text = *s;
    } else if (std::holds_alternative<std::shared_ptr<ArrayObject>>(value) || std::holds_alternative<std::shared_ptr<MapObject>>(value)) {
        const void* identity = std::holds_alternative<std::shared_ptr<ArrayObject>>(value)
            ? static_cast<const void*>(std::get<std::shared_ptr<ArrayObject>>(value).get())
            : static_cast<const void*>(std::get<std::shared_ptr<MapObject>>(value).get());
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
        if (auto* array = std::get_if<std::shared_ptr<ArrayObject>>(&value)) {
            out.type = JsonValue::Type::Array;
            for (const Value& element : (*array)->elements) {
                out.items.emplace_back();
                if (!toJson(element, out.items.back(), path, error)) return false;
            }
        } else {
            out.type = JsonValue::Type::Object;
            for (const auto& entry : std::get<std::shared_ptr<MapObject>>(value)->entries) {
                std::string name = keyText(entry.first);
                for (const std::string& seen : out.keys) {
                    if (seen == name) {
                        error = "JSON can't hold two map keys that become the same text: \"" + name + "\".";
                        return false;
                    }
                }
                out.keys.push_back(std::move(name));
                out.items.emplace_back();
                if (!toJson(entry.second, out.items.back(), path, error)) return false;
            }
        }
        path.pop_back();
    } else {
        const char* kind = std::holds_alternative<std::shared_ptr<Callable>>(value) ? "a function"
                         : std::holds_alternative<std::shared_ptr<LoxInstance>>(value) ? "an instance" : "a module";
        error = std::string("Can't convert ") + kind + " to JSON.";
        return false;
    }
    return true;
}
} // namespace

void registerIoLib(std::shared_ptr<Environment> globals) {
    // jsonParse(text): the value a JSON text holds (an object becomes a map, an array an array, null nil). A malformed text is a catchable ValueError that says where; see util/json.h for exactly what is accepted.
    globals->define("jsonParse", Value{std::make_shared<NativeFunction>(
        "jsonParse", 1,
        [](Interpreter&, std::vector<Value>& args) -> Value {
            const std::string& text = requireString("jsonParse", args[0]);
            JsonValue json;
            std::string error;
            if (!parseJson(text, json, error)) throw nativeError("jsonParse", error);
            return fromJson(json);
        }
    )});

    // jsonStringify(value) / jsonStringify(value, indent): the JSON text for a value. Compact by default; an indent of 1 to 10 spaces gives one member per line. Map members come out in the map's key order. nil, booleans, numbers, strings, arrays and maps only.
    globals->define("jsonStringify", Value{std::make_shared<NativeFunction>(
        "jsonStringify", 1,
        [](Interpreter&, std::vector<Value>& args) -> Value {
            int indent = 0;
            if (args.size() == 2) {
                if (!std::holds_alternative<double>(args[1])) throw nativeError("jsonStringify", "Expected a number argument.");
                const double requested = std::get<double>(args[1]);
                if (!(requested >= 0 && requested <= 10) || requested != std::floor(requested)) {
                    throw nativeError("jsonStringify", "jsonStringify() indent must be a whole number from 0 to 10.");
                }
                indent = static_cast<int>(requested);
            }
            JsonValue json;
            std::vector<const void*> path;
            std::string error;
            if (!toJson(args[0], json, path, error)) throw nativeError("jsonStringify", error);
            return jsonToText(json, indent);
        },
        2
    )});

    // getenv(name): the value of an environment variable as a string, or nil if it is not set.
    globals->define("getenv", Value{std::make_shared<NativeFunction>(
        "getenv", 1,
        [](Interpreter&, std::vector<Value>& args) -> Value {
            std::string value;
            if (!readEnvironmentVariable(requireString("getenv", args[0]), value)) return std::monostate{};
            return value;
        }
    )});

    globals->define("input", Value{std::make_shared<NativeFunction>(
        "input", 0,
        [](Interpreter&, std::vector<Value>&) -> Value {
            std::string line;
            if (!std::getline(std::cin, line)) {
                return std::string(""); // EOF or read failure
            }
            return line;
        }
    )});

    // File functions: a relative path is relative to the folder the program was started from (not to the script). Failures are ordinary runtime errors, so a script can catch them with try/catch.
    globals->define("readFile", Value{std::make_shared<NativeFunction>(
        "readFile", 1,
        [](Interpreter&, std::vector<Value>& args) -> Value {
            const std::string& path = requireString("readFile", args[0]);
            std::string text, error;
            if (!fileio::readAll(path, text, error)) throw nativeError("readFile", error);
            return text;
        }
    )});

    globals->define("writeFile", Value{std::make_shared<NativeFunction>(
        "writeFile", 2,
        [](Interpreter&, std::vector<Value>& args) -> Value {
            const std::string& path = requireString("writeFile", args[0]);
            const std::string& text = requireString("writeFile", args[1]);
            std::string error;
            if (!fileio::writeAll(path, text, false, error)) throw nativeError("writeFile", error);
            return std::monostate{};
        }
    )});

    globals->define("appendFile", Value{std::make_shared<NativeFunction>(
        "appendFile", 2,
        [](Interpreter&, std::vector<Value>& args) -> Value {
            const std::string& path = requireString("appendFile", args[0]);
            const std::string& text = requireString("appendFile", args[1]);
            std::string error;
            if (!fileio::writeAll(path, text, true, error)) throw nativeError("appendFile", error);
            return std::monostate{};
        }
    )});

    globals->define("readLines", Value{std::make_shared<NativeFunction>(
        "readLines", 1,
        [](Interpreter&, std::vector<Value>& args) -> Value {
            const std::string& path = requireString("readLines", args[0]);
            std::string text, error;
            if (!fileio::readAll(path, text, error)) throw nativeError("readLines", error);
            auto lines = std::make_shared<ArrayObject>();
            for (std::string& line : fileio::splitLines(text)) lines->elements.push_back(Value{std::move(line)});
            return Value{lines};
        }
    )});

    globals->define("fileExists", Value{std::make_shared<NativeFunction>(
        "fileExists", 1,
        [](Interpreter&, std::vector<Value>& args) -> Value {
            return fileio::exists(requireString("fileExists", args[0]));
        }
    )});

    globals->define("deleteFile", Value{std::make_shared<NativeFunction>(
        "deleteFile", 1,
        [](Interpreter&, std::vector<Value>& args) -> Value {
            const std::string& path = requireString("deleteFile", args[0]);
            bool removed = false;
            std::string error;
            if (!fileio::removeFile(path, removed, error)) throw nativeError("deleteFile", error);
            return removed;
        }
    )});

    globals->define("isFile", Value{std::make_shared<NativeFunction>(
        "isFile", 1,
        [](Interpreter&, std::vector<Value>& args) -> Value {
            return fileio::isFile(requireString("isFile", args[0]));
        }
    )});

    globals->define("isDir", Value{std::make_shared<NativeFunction>(
        "isDir", 1,
        [](Interpreter&, std::vector<Value>& args) -> Value {
            return fileio::isDir(requireString("isDir", args[0]));
        }
    )});

    globals->define("listDir", Value{std::make_shared<NativeFunction>(
        "listDir", 1,
        [](Interpreter&, std::vector<Value>& args) -> Value {
            const std::string& path = requireString("listDir", args[0]);
            std::vector<std::string> names;
            std::string error;
            if (!fileio::listDir(path, names, error)) throw nativeError("listDir", error);
            auto result = std::make_shared<ArrayObject>();
            for (std::string& name : names) result->elements.push_back(std::move(name));
            return result;
        }
    )});

    globals->define("makeDir", Value{std::make_shared<NativeFunction>(
        "makeDir", 1,
        [](Interpreter&, std::vector<Value>& args) -> Value {
            const std::string& path = requireString("makeDir", args[0]);
            bool created = false;
            std::string error;
            if (!fileio::makeDir(path, created, error)) throw nativeError("makeDir", error);
            return created;
        }
    )});

    globals->define("removeDir", Value{std::make_shared<NativeFunction>(
        "removeDir", 1,
        [](Interpreter&, std::vector<Value>& args) -> Value {
            const std::string& path = requireString("removeDir", args[0]);
            bool removed = false;
            std::string error;
            if (!fileio::removeDir(path, removed, error)) throw nativeError("removeDir", error);
            return removed;
        }
    )});

    globals->define("renameFile", Value{std::make_shared<NativeFunction>(
        "renameFile", 2,
        [](Interpreter&, std::vector<Value>& args) -> Value {
            const std::string& from = requireString("renameFile", args[0]);
            const std::string& to = requireString("renameFile", args[1]);
            std::string error;
            if (!fileio::renameEntry(from, to, error)) throw nativeError("renameFile", error);
            return std::monostate{};
        }
    )});

    globals->define("copyFile", Value{std::make_shared<NativeFunction>(
        "copyFile", 2,
        [](Interpreter&, std::vector<Value>& args) -> Value {
            const std::string& from = requireString("copyFile", args[0]);
            const std::string& to = requireString("copyFile", args[1]);
            std::string error;
            if (!fileio::copyFile(from, to, error)) throw nativeError("copyFile", error);
            return std::monostate{};
        }
    )});
}