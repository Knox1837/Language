// value.cpp: stringifyValue is defined here (not in value.h) because it
// needs Callable::toString(), and callable.h can't be included from value.h without a circular include (callable.h includes value.h)
#include "value.h"
#include <algorithm>
#include <vector>
#include "../util/number_format.h"
#include "callable.h"
#include "lox_instance.h"
#include "array_object.h"
#include "map_object.h"
#include "module_object.h"

namespace {
// `visiting` holds the arrays and maps currently being printed, so one that (directly or indirectly) contains itself prints "[...]" / "{...}" at the repeat instead of recursing until the stack overflows (same as the VM).
std::string stringifyImpl(const Value& value, bool runMethods, std::vector<const void*>& visiting);

std::string stringifyInstance(const std::shared_ptr<LoxInstance>& instance, bool runMethods) {
    return runMethods ? instance->toString() : instance->defaultString(false);
}
}

std::string stringifyValue(const Value& value) {
    std::vector<const void*> visiting;
    return stringifyImpl(value, true, visiting);
}
std::string stringifyValuePlain(const Value& value) {
    std::vector<const void*> visiting;
    return stringifyImpl(value, false, visiting);
}

namespace {
std::string stringifyImpl(const Value& value, bool runMethods, std::vector<const void*>& visiting) {
    if (std::holds_alternative<std::monostate>(value)) return "nil";
    if (std::holds_alternative<bool>(value)) return std::get<bool>(value) ? "true" : "false";
    if (std::holds_alternative<double>(value)) {
        return formatNumber(std::get<double>(value)); // shortest text that reads back the same: "10", "3.14" (shared with the VM, see util/number_format.h)
    }
    if (std::holds_alternative<std::shared_ptr<Callable>>(value)) {
        return std::get<std::shared_ptr<Callable>>(value)->toString();
    }
    if (std::holds_alternative<std::shared_ptr<LoxInstance>>(value)) {
        return stringifyInstance(std::get<std::shared_ptr<LoxInstance>>(value), runMethods);
    }
    if (std::holds_alternative<std::shared_ptr<ArrayObject>>(value)) {
        auto array = std::get<std::shared_ptr<ArrayObject>>(value); // (kept: a toString() that runs for an element may change the array, even drop the last reference to it)
        if (std::find(visiting.begin(), visiting.end(), array.get()) != visiting.end()) return "[...]";
        visiting.push_back(array.get());
        auto& elements = array->elements;
        std::string out = "[";
        for (size_t i = 0; i < elements.size(); i++) {
            if (i > 0) out += ", ";
            const Value element = elements[i];
            out += stringifyImpl(element, runMethods, visiting);
        }
        out += "]";
        visiting.pop_back();
        return out;
    }
    if (std::holds_alternative<std::shared_ptr<MapObject>>(value)) {
        auto map = std::get<std::shared_ptr<MapObject>>(value);
        if (std::find(visiting.begin(), visiting.end(), map.get()) != visiting.end()) return "{...}";
        visiting.push_back(map.get());
        // A snapshot: a toString() that runs for a value may change the map.
        const auto& liveEntries = map->entries;
        const std::vector<std::pair<MapKey, Value>> entries(liveEntries.begin(), liveEntries.end());
        std::string out = "{";
        bool first = true;
        for (const auto& [key, val] : entries) {
            if (!first) out += ", ";
            first = false;
            // A string key is quoted, so {"1": x} and {1: x} look different; a number or boolean key prints bare.
            out += (std::holds_alternative<std::string>(key.value) ? "\"" + std::get<std::string>(key.value) + "\"" : stringifyImpl(keyToValue<Value>(key), runMethods, visiting)) + ": " + stringifyImpl(val, runMethods, visiting);
        }
        out += "}";
        visiting.pop_back();
        return out;
    }
    if (std::holds_alternative<std::shared_ptr<ModuleObject>>(value)) {
        return "<module>";
    }
    return std::get<std::string>(value);
}
}