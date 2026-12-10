// lox_instance.cpp - property get/set on a runtime object.
#include "lox_instance.h"
#include "lox_class.h"
#include "environment.h" // for RuntimeError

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

std::string LoxInstance::toString() const {
    if (klass->isErrorClass()) {
        auto message = fields.find("message");
        std::string text = message == fields.end() ? "" : stringifyValue(message->second);
        return text.empty() ? klass->name : klass->name + ": " + text;
    }
    return "<instance of " + klass->name + ">";
}