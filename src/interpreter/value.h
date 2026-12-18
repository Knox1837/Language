// value.h: the runtime Value type. Extends the AST's LiteralValue with two more alternatives: a callable (function/class) and an instance.
// A Value is always one of nil / number / bool / string / callable / instance.
#pragma once
#include <memory>
#include "../ast/expr.h"

class Callable;     // callable.h - functions AND classes (calling a class constructs an instance)
class LoxInstance;   // lox_instance.h - a runtime object with fields, created from a class
class ArrayObject;   // array_object.h - a runtime array, holding a vector<Value>
class MapObject;      // map_object.h - a runtime map/dictionary with string keys
class ModuleObject;   // module_object.h - a namespace object created by `import ... as name`

using Value = std::variant<std::monostate, double, bool, std::string,
                            std::shared_ptr<Callable>, std::shared_ptr<LoxInstance>,
                            std::shared_ptr<ArrayObject>, std::shared_ptr<MapObject>,
                            std::shared_ptr<ModuleObject>>;

// Converts a parse-time LiteralValue (nil/number/bool/string only) into a runtime Value (which has extra alternatives for functions/instances).
// Needed because the two variants have different alternative sets, so C++ won't convert between them implicitly.
inline Value fromLiteral(const LiteralValue& lit) {
    return std::visit([](auto&& v) -> Value { return v; }, lit);
}

// True if the value is "truthy" for if/while/and/or purposes.
// This language's rule: nil and false are falsey, everything else truthy (matches Lox/Ruby-style truthiness, not C's "0 is false").
inline bool isTruthy(const Value& value) {
    if (std::holds_alternative<std::monostate>(value)) return false;
    if (std::holds_alternative<bool>(value)) return std::get<bool>(value);
    return true;
}

// Converts a runtime value to its printable string form (used by `print`, str(), join(), string interpolation). An instance whose class has a toString() method (see the spec) is converted by calling it, wherever it is: on its own or inside an array or map; so this can run user code and raise a RuntimeError.
// Declared here, defined in value.cpp because it needs Callable::toString() and LoxInstance::toString(), which aren't fully defined until their own headers.
std::string stringifyValue(const Value& value);

// The same text, but never runs user code: an instance prints as its built-in form (Set{...}, Name: message, <instance of Name>) even if its class has a toString(). For places that must not fail or have side effects (the message stored with a thrown value).
std::string stringifyValuePlain(const Value& value);