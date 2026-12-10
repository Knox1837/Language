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
    void set(const Token& name, const Value& value);

    // Sets a field directly, with no getter check: used to build the error objects for language errors.
    void setField(const std::string& name, Value value) { fields[name] = std::move(value); }
    std::shared_ptr<LoxClass> getClass() const { return klass; }

    // "<instance of Name>", or for an instance of a class that descends from Error: "Name: message" (just "Name" when the message is empty).
    std::string toString() const;

private:
    std::shared_ptr<LoxClass> klass;
    std::unordered_map<std::string, Value> fields;
};