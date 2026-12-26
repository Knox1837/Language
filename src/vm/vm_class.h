// vm_class.h: the runtime objects behind classes 
// VM-side counterparts of the tree-walker's LoxClass, LoxInstance and (bound) UserFunction. Kept together because they only make sense as a set: a class makes instances, an instance finds methods on its class, and reading a method off an instance yields a bound method.
#pragma once
#include <memory>
#include <string>
#include <unordered_map>
#include "gc.h"
#include "vm_closure.h"
#include "vm_value.h"

class VMClass : public GCObject {
public:
    std::string name;
    std::shared_ptr<VMClass> superclass; // nullptr when declared without "< Superclass"
    std::unordered_map<std::string, std::shared_ptr<VMClosure>> methods;
    std::unordered_map<std::string, std::shared_ptr<VMClosure>> staticMethods; // `static` methods: read off the class itself (Name.method), never bound to an instance

    explicit VMClass(std::string name) : name(std::move(name)) {}

    // Checks this class first, then walks up the superclass chain, exactly like the tree-walker's LoxClass::findMethod.
    // (Methods are fixed once the class declaration has run, so looking them up through the chain is equivalent to copying them down at inheritance time.)
    std::shared_ptr<VMClosure> findMethod(const std::string& methodName) const {
        for (const VMClass* klass = this; klass != nullptr; klass = klass->superclass.get()) {
            auto found = klass->methods.find(methodName);
            if (found != klass->methods.end()) return found->second;
        }
        return nullptr;
    }

    // Is `ancestor` this class or one of its superclasses? (Identity, not name.) Used by typed catch clauses.
    bool isSubclassOf(const VMClass* ancestor) const {
        for (const VMClass* klass = this; klass != nullptr; klass = klass->superclass.get()) {
            if (klass == ancestor) return true;
        }
        return false;
    }
    // `set name(value)` setters: instance methods that run on `obj.name = value`. Same walk up the chain as methods.
    std::unordered_map<std::string, std::shared_ptr<VMClosure>> setters;
    std::shared_ptr<VMClosure> findSetter(const std::string& setterName) const {
        for (const VMClass* klass = this; klass != nullptr; klass = klass->superclass.get()) {
            auto found = klass->setters.find(setterName);
            if (found != klass->setters.end()) return found->second;
        }
        return nullptr;
    }

    // `static name = ...;` variables that belong to the class. A subclass shares its parent's, so a write goes to the class that declared the field (findStaticFieldOwner).
    std::unordered_map<std::string, VMValue> staticFields;
    VMClass* findStaticFieldOwner(const std::string& fieldName) {
        for (VMClass* klass = this; klass != nullptr; klass = klass->superclass.get()) {
            if (klass->staticFields.count(fieldName)) return klass;
        }
        return nullptr;
    }

    // Same walk up the chain, for the static methods (a subclass inherits its parent's).
    std::shared_ptr<VMClosure> findStaticMethod(const std::string& methodName) const {
        for (const VMClass* klass = this; klass != nullptr; klass = klass->superclass.get()) {
            auto found = klass->staticMethods.find(methodName);
            if (found != klass->staticMethods.end()) return found->second;
        }
        return nullptr;
    }

    void traceChildren(const GCVisitor& visit) const override {
        if (superclass) visit(superclass.get());
        for (const auto& method : methods) visit(method.second.get());
        for (const auto& method : staticMethods) visit(method.second.get());
        for (const auto& setter : setters) visit(setter.second.get());
        for (const auto& field : staticFields) gcVisitValue(field.second, visit);
    }
    void dropChildren() override {
        superclass.reset();
        methods.clear();
        staticMethods.clear();
        setters.clear();
        staticFields.clear();
    }
};

class VMInstance : public GCObject {
public:
    std::shared_ptr<VMClass> klass;
    std::unordered_map<std::string, VMValue> fields; // created on first assignment; there is no declared field list

    explicit VMInstance(std::shared_ptr<VMClass> klass) : klass(std::move(klass)) {}

    void traceChildren(const GCVisitor& visit) const override {
        if (klass) visit(klass.get());
        for (const auto& field : fields) gcVisitValue(field.second, visit);
    }
    void dropChildren() override {
        fields.clear();
        klass.reset();
    }
};

// A method read off an instance (`obj.method`, `super.method`): the method's closure plus the instance it was read from, so calling it later still has the right `this`.
class VMBoundMethod : public GCObject {
public:
    VMValue receiver;
    std::shared_ptr<VMClosure> method;

    VMBoundMethod(VMValue receiver, std::shared_ptr<VMClosure> method) : receiver(std::move(receiver)), method(std::move(method)) {}

    void traceChildren(const GCVisitor& visit) const override {
        gcVisitValue(receiver, visit);
        if (method) visit(method.get());
    }
    void dropChildren() override {
        receiver = VMValue{};
        method.reset();
    }
};