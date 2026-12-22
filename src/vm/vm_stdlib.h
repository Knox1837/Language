// vm_stdlib.h: the VM's native standard library, plus the value-to-string formatter shared by print and str().
#pragma once
#include <string>
#include <unordered_map>
#include "vm_value.h"

// Formats a value exactly like the tree-walker's stringifyValue(): numbers through formatNumber() in util/number_format.h (the shortest text that reads back the same: "10", "3.14").
// This one never runs user code: an instance prints as its built-in form (Set{...}, Name: message, <instance of Name>) even if its class has a toString() method.
std::string stringifyVMValue(const VMValue& value);

// True if `value` is an instance whose class has a toString() method that toStringVMValue would call (not a getter). `string + instance` uses it.
bool hasToStringMethod(const VMValue& value);

// The conversion print, str(), join() and string interpolation use: like stringifyVMValue(), but an instance whose class has a toString() method (on its own or inside an array or map) is converted by calling it, which runs user code.
// Returns false if that failed. Then `error` is either empty (the failure inside the method was already reported: the VM has an error pending, the caller just fails too) or a message the caller must still raise ("toString() must return a string.").
// Only valid while the VM runs (a native, or an instruction of the loop).
bool toStringVMValue(const VMValue& value, std::string& out, std::string& error);

// Defines every native function as a global. Called once when the VM is constructed.
void registerVMStdlib(std::unordered_map<std::string, VMValue>& globals);