// lox_class.cpp: implements calling a class
#include "lox_class.h"
#include "lox_instance.h"

LoxClass::LoxClass(std::string name, std::shared_ptr<LoxClass> superclass,
                    std::unordered_map<std::string, std::shared_ptr<UserFunction>> methods,
                    std::unordered_map<std::string, std::shared_ptr<UserFunction>> staticMethods)
    : name(std::move(name)), superclass(std::move(superclass)), methods(std::move(methods)), staticMethods(std::move(staticMethods)) {}

std::shared_ptr<UserFunction> LoxClass::findStaticMethod(const std::string& methodName) {
    auto it = staticMethods.find(methodName);
    if (it != staticMethods.end()) return it->second;
    if (superclass) return superclass->findStaticMethod(methodName); // a subclass inherits its parent's static methods
    return nullptr;
}

std::shared_ptr<UserFunction> LoxClass::findSetter(const std::string& setterName) {
    auto it = setters.find(setterName);
    if (it != setters.end()) return it->second;
    if (superclass) return superclass->findSetter(setterName);
    return nullptr;
}

LoxClass* LoxClass::findStaticFieldOwner(const std::string& fieldName) {
    for (LoxClass* klass = this; klass != nullptr; klass = klass->superclass.get()) {
        if (klass->staticFields.count(fieldName)) return klass;
    }
    return nullptr;
}

std::shared_ptr<UserFunction> LoxClass::findMethod(const std::string& methodName) {
    auto it = methods.find(methodName);
    if (it != methods.end()) return it->second;

    if (superclass) {
        return superclass->findMethod(methodName); // not found locally — try the parent class
    }

    return nullptr;
}

bool LoxClass::isSubclassOf(const LoxClass* ancestor) const {
    for (const LoxClass* klass = this; klass != nullptr; klass = klass->superclass.get()) {
        if (klass == ancestor) return true;
    }
    return false;
}

int LoxClass::arity() const {
    // const_cast is safe here: findMethod only reads the methods map.
    auto* self = const_cast<LoxClass*>(this);
    auto initializer = self->findMethod("init");
    return initializer ? initializer->arity() : 0;
}

int LoxClass::maxArity() const {
    auto* self = const_cast<LoxClass*>(this);
    auto initializer = self->findMethod("init");
    return initializer ? initializer->maxArity() : 0;
}

Value LoxClass::call(Interpreter& interpreter, std::vector<Value>& arguments) {
    auto instance = std::make_shared<LoxInstance>(shared_from_this());

    auto initializer = findMethod("init");
    if (initializer) {
        initializer->bind(instance)->call(interpreter, arguments);
    }

    return instance;
}

std::string LoxClass::toString() const {
    return "<class " + name + ">";
}