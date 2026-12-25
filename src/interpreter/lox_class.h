// lox_class.h - the runtime representation of a `class Name { ... }` declaration.
// A LoxClass IS a Callable: calling it (Counter()) is what constructs a new instance and runs init() if one is defined.
#pragma once
#include <string>
#include <unordered_map>
#include <memory>
#include "callable.h"
#include "user_function.h"

class LoxClass : public Callable, public std::enable_shared_from_this<LoxClass> {
public:
    std::string name;

    LoxClass(std::string name, std::shared_ptr<LoxClass> superclass,
             std::unordered_map<std::string, std::shared_ptr<UserFunction>> methods,
             std::unordered_map<std::string, std::shared_ptr<UserFunction>> staticMethods = {});

    // Looks up a method by name, checking this class first, then walking up the superclass chain if not found locally.
    std::shared_ptr<UserFunction> findMethod(const std::string& methodName);

    // Same walk up the superclass chain, for the `static` methods (called on the class, never bound to an instance).
    std::shared_ptr<UserFunction> findStaticMethod(const std::string& methodName);

    // Same walk, for `set name(value)` setters (instance methods that run on `obj.name = value`).
    std::shared_ptr<UserFunction> findSetter(const std::string& setterName);
    std::unordered_map<std::string, std::shared_ptr<UserFunction>> setters; // filled by Interpreter::visitClassStmt, after construction

    // `static name = ...;` variables, which belong to the class: Name.name reads them and assigns them. A subclass shares its parent's (Sub.name is Parent's variable), so a write goes to the class that declared it.
    std::unordered_map<std::string, Value> staticFields;
    LoxClass* findStaticFieldOwner(const std::string& fieldName); // the class in this one's chain that declares it, or nullptr

    // Is `ancestor` this class or one of its superclasses? (Identity, not name.) Used by typed catch clauses.
    bool isSubclassOf(const LoxClass* ancestor) const;

    int arity() const override;   // arity of init() if defined, else 0
    int maxArity() const override; // most init() accepts, else 0
    Value call(Interpreter& interpreter, std::vector<Value>& arguments) override; // constructs an instance
    std::string toString() const override;

private:
    std::shared_ptr<LoxClass> superclass; // nullptr if this class has no "< Superclass" clause
    std::unordered_map<std::string, std::shared_ptr<UserFunction>> methods;
    std::unordered_map<std::string, std::shared_ptr<UserFunction>> staticMethods;
};