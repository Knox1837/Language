// lox_instance.h - a runtime object created by calling a class
#pragma once
#include <string>
#include <unordered_map>
#include <memory>
#include "value.h"
#include "../lexer/token.h"

class LoxClass; // forward declared to avoid a circular include with lox_class.h
class Interpreter; // likewise (interpreter.h includes this file)

class LoxInstance : public std::enable_shared_from_this<LoxInstance> {
public:
    explicit LoxInstance(std::shared_ptr<LoxClass> klass);

    // obj.name- checks fields first, then falls back to a method on the class (bound to this instance so `this` works inside it). 
    // A getter (`get name() { }`) found that way is called right here, with no arguments, and its return value is the result; that is why the Interpreter is needed.
    // Throws RuntimeError if neither a field nor a method with that name exists.
    Value get(const Token& name, Interpreter& interpreter);

    // obj.name = value - always writes/creates a field on the instance
    // itself (this language has no fixed field list - fields are created on first assignment, same as Python's self.x = ... in __init__).
    // Throws RuntimeError if the class has a getter of that name (a getter can't be assigned).
    // Assigns a property: through the class's setter of that name if it has one (which runs user code, so it needs the interpreter), else the field.
    void set(const Token& name, const Value& value, Interpreter& interpreter);

    // Sets a field directly, with no getter check: used to build the error objects for language errors.
    void setField(const std::string& name, Value value) { fields[name] = std::move(value); }
    bool hasField(const std::string& name) const { return fields.count(name) != 0; }
    std::shared_ptr<LoxClass> getClass() const { return klass; }

    // The text of this instance (print, str(), interpolation, join, and inside arrays and maps): what its class's toString() method returns, called with no arguments; or, for a class without one, defaultString().
    // Throws a RuntimeError with line 0 (the call site gives it a line, like a native's) if toString() needs arguments or does not return a string; an error raised inside it travels on as usual. Without an active Interpreter (nothing is running) the method is not called.
    std::string toString();

    // True if the class has a toString() method that toString() would call (not a getter). `string + instance` uses this to decide whether the instance can be joined to a string.
    bool hasToString() const;

    // The text of an instance whose class has no toString(): "<instance of Name>". (Error and Set have a toString() of their own, written in the prelude.)
    std::string defaultString() const;

private:
    std::shared_ptr<LoxClass> klass;
    std::unordered_map<std::string, Value> fields;
};