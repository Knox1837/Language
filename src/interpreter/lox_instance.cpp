// lox_instance.cpp - property get/set on a runtime object.
#include "lox_instance.h"
#include "lox_class.h"
#include "environment.h" // for RuntimeError
#include "interpreter.h" // Interpreter::active(), to call a toString() method
#include "map_object.h"
#include "../util/map_key.h"

LoxInstance::LoxInstance(std::shared_ptr<LoxClass> klass) : klass(std::move(klass)) {}

Value LoxInstance::get(const Token& name, Interpreter& interpreter) {
    auto it = fields.find(name.lexeme);
    if (it != fields.end()) {
        return it->second;
    }

    auto method = klass->findMethod(name.lexeme);
    if (method) {
        auto bound = method->bind(shared_from_this());
        if (method->isGetter()) {
            std::vector<Value> noArguments;
            return bound->call(interpreter, noArguments); // obj.name IS the getter's result
        }
        return bound;
    }

    if (klass->findStaticMethod(name.lexeme)) {
        throw RuntimeError(name, "Can't access static method '" + name.lexeme + "' through an instance; use " + klass->name + "." + name.lexeme + ".");
    }
    throw RuntimeError(name, "Undefined property '" + name.lexeme + "'.");
}

void LoxInstance::set(const Token& name, const Value& value) {
    auto it = fields.find(name.lexeme);
    if (it != fields.end()) {
        it->second = value; // an existing field: nothing to check (a getter's name can never have become a field)
        return;
    }
    auto method = klass->findMethod(name.lexeme);
    if (method && method->isGetter()) {
        throw RuntimeError(name, "Can't assign to getter '" + name.lexeme + "'.");
    }
    fields[name.lexeme] = value; // fields are created on first assignment — no fixed field list
}

std::string LoxInstance::toString() {
    // A method named toString on the class (or inherited) is the instance's text. A getter of that name is not (it is a property, not a method to call), and neither is a field that holds a function.
    auto method = klass->findMethod("toString");
    Interpreter* interpreter = Interpreter::active();
    if (method && !method->isGetter() && interpreter) {
        const Token where(TokenType::IDENTIFIER, "toString", 0); // line 0: the call site (str, join, print) fills in its own line
        if (method->arity() > 0) throw RuntimeError(where, arityMessage(method->arity(), method->maxArity(), 0));
        std::vector<Value> noArguments;
        Value text = method->bind(shared_from_this())->call(*interpreter, noArguments);
        if (!std::holds_alternative<std::string>(text)) throw RuntimeError(where, "toString() must return a string.");
        return std::get<std::string>(text);
    }
    return defaultString(true);
}

bool LoxInstance::hasToString() const {
    auto method = klass->findMethod("toString");
    return method && !method->isGetter();
}

std::string LoxInstance::defaultString(bool runMethods) const {
    if (klass->isSetClass()) {
        // a Set prints its elements, in the order values() gives them, the way an array prints its own: Set{1, 2, 3}
        std::string out = klass->name + "{";
        auto items = fields.find("items");
        if (items != fields.end() && std::holds_alternative<std::shared_ptr<MapObject>>(items->second)) {
            bool first = true;
            for (const auto& entry : std::get<std::shared_ptr<MapObject>>(items->second)->entries) {
                if (!first) out += ", ";
                first = false;
                out += runMethods ? stringifyValue(keyToValue<Value>(entry.first)) : stringifyValuePlain(keyToValue<Value>(entry.first));
            }
        }
        return out + "}";
    }
    if (klass->isErrorClass()) {
        auto message = fields.find("message");
        std::string text = message == fields.end() ? "" : runMethods ? stringifyValue(message->second) : stringifyValuePlain(message->second);
        return text.empty() ? klass->name : klass->name + ": " + text;
    }
    return "<instance of " + klass->name + ">";
}