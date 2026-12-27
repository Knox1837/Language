// opcode.h: the instruction set. 
// Each opcode is one byte with some followed by operands
#pragma once
#include <cstdint>

enum class OpCode : uint8_t {
    OP_CONSTANT,       // push chunk.constants[operand] onto the value stack
    OP_ADD,            // pop b, pop a, push (a + b)
    OP_SUBTRACT,       // pop b, pop a, push (a - b)
    OP_MULTIPLY,       // pop b, pop a, push (a * b)
    OP_DIVIDE,         // pop b, pop a, push (a / b)
    OP_MODULO,         // pop b, pop a, push fmod(a, b) - sign follows the dividend, like the tree-walker; b == 0 is an error
    OP_NEGATE,         // pop a, push (-a)
    OP_PRINT,          // pop a, print it
    OP_POP,            // pop and discard (used to clean up an expression-statement's unused result)
    OP_DEFINE_GLOBAL,  // pop value, bind it to the name at chunk.constants[operand] in the globals table
    OP_GET_GLOBAL,     // look up the name at chunk.constants[operand] in globals, push its value
    OP_SET_GLOBAL,     // peek (don't pop) the top of stack, store it into the EXISTING global named at chunk.constants[operand] - errors if that global was never defined
    OP_GET_LOCAL,      // push a COPY of stack[operand] (a local variable's slot on the value stack itself)
    OP_SET_LOCAL,      // peek (don't pop) the top of stack, store it into stack[operand]
    OP_TRUE,           // push the boolean true
    OP_FALSE,          // push the boolean false
    OP_NIL,            // push nil
    OP_NOT,            // pop a, push (!isVMTruthy(a)) -- always yields a real bool, unlike '!' in some languages
    OP_EQUAL,          // pop b, pop a, push (a == b) -- works across any two value types, like the tree-walker's isEqual
    OP_GREATER,        // pop b, pop a, push (a > b) -- two numbers or two strings
    OP_LESS,           // pop b, pop a, push (a < b) -- two numbers or two strings
    OP_JUMP,           // unconditional jump: ip += operand (a 2-byte offset, see chunk.h)
    OP_JUMP_IF_FALSE,  // PEEKS the top of stack (does not pop); if !isVMTruthy(peek), ip += operand. Peeking (not popping) is deliberate: if/while explicitly OP_POP the condition themselves afterward, and and_/or_ rely on the value surviving on the stack as their short-circuit result.
    OP_LOOP,           // unconditional BACKWARD jump: ip -= operand (used to jump back to a loop's condition)
    OP_CALL,           // call the callable value sitting `operand` slots below the top of the stack (i.e. below its `operand` arguments, which sit above it) - pushes a new CallFrame and transfers execution into the function's own bytecode
    OP_CLOSURE,        // reads a VMFunction constant (operand: its constant-pool index), then reads `function->upvalueCount` more (isLocal, index) byte-pairs describing how to capture each upvalue, builds a VMClosure, and pushes it
    OP_GET_UPVALUE,    // push a COPY of the value the current closure's upvalues[operand] refers to
    OP_SET_UPVALUE,    // peek (don't pop) the top of stack, store it into the current closure's upvalues[operand]
    OP_CLOSE_UPVALUE,  // "closes" the upvalue (if any) referring to the CURRENT top-of-stack slot - copies its value out of the stack into heap-owned storage so it survives after this slot is popped/reused — then pops that slot. Emitted instead of a plain OP_POP specifically for a local that some closure captured.
    OP_RETURN,         // pop the return value, close any of the current call's still-open upvalues, pop the current CallFrame, resume the caller with that return value pushed onto ITS stack. At the top level (no caller), this means the program is done.
    OP_ARRAY,          // operand: a 2-byte element count N. Pops the top N values (in the order they were pushed), builds an array from them, pushes it
    OP_GET_INDEX,      // pop index, pop object, push object[index]: an array (numeric index, must be in range) or a map (string key, must exist)
    OP_SET_INDEX,      // pop value, pop index, pop object, store object[index] = value, then push the VALUE back (assignment is an expression). On a map this also INSERTS a new key
    OP_DUP2,           // duplicate the top TWO values: [.. a b] becomes [.. a b a b]. Used by compound assignment to a[i] so that `a` and `i` are evaluated ONCE
    OP_GET_PROPERTY,   // operand: constant-pool index of a name. Pops an object, pushes its property of that name: an instance's field (else its method, bound to it; but a getter is called with the instance as `this` and its result is pushed instead), or an array's/map's method bound to it
    OP_CLASS,          // operand: constant-pool index of the class name. Pushes a new, empty class with that name
    OP_INHERIT,        // stack [.. superclass subclass]: errors unless the superclass really is a class, links subclass -> superclass, then pops the SUBCLASS (the superclass stays, as the hidden local `super`)
    OP_METHOD,         // operand: constant-pool index of the method name. Stack [.. class closure]: stores the closure as that method of the class and pops it
    OP_GET_SUPER,      // operand: constant-pool index of a method name. Stack [.. this superclass]: pops both, pushes the superclass's method of that name bound to `this` (a getter is called on `this` instead, and its result is pushed)
    OP_SET_PROPERTY,   // operand: constant-pool index of a field name. Stack [.. instance value]: sets (or creates) the field (an error if the class has a getter of that name), pops both, pushes the VALUE back (assignment is an expression)
    OP_CHECK_FIELDS,   // PEEKS the top of the stack and errors unless it is an instance. Emitted before the right side of `obj.x = v` / `obj.x += v`, so a bad target fails BEFORE the right side runs, like the tree-walker
    OP_DUP,            // duplicate the top value: [.. a] becomes [.. a a]. Used by `obj.x += v` so `obj` is evaluated ONCE
    OP_MAP,            // operand: a 2-byte entry count N. Pops 2N values laid out key, value, key, value, ... (keys are strings), builds a map from them (a repeated key keeps the LAST value), pushes it
    OP_WIDE,           // prefix: the NEXT instruction's constant-pool operand is 2 bytes (big-endian) instead of 1. Emitted only before an instruction that takes a constant index, and only when the index is above 255
    OP_IMPORT,         // operand: constant-pool index of the path string. Loads the file (or reuses the cached module) and leaves the module object on the stack. A first-time load pushes a call frame for the file's top-level code, and OP_RETURN from that frame supplies the module object instead of nil
    OP_ITER_PREP,      // pops-and-replaces the top value, the thing a for-in loop walks: an array or a string stays as it is, a map becomes a new array of its keys (a snapshot, in the map's sorted key order); anything else is an error
    OP_ITER_NEXT,      // operand: a 2-byte forward jump offset. Stack [.. iterable index], the iterable an array or a string. If index is past the end, jumps ahead by the offset (the loop is over, nothing pushed); otherwise pushes the element at index (for a string, that one byte as a 1-character string) and adds 1 to the index IN PLACE. An array's length is re-read each time, so it may change under the loop
    OP_ITER_PREP2,     // the two-variable for-in (`for (var k, v in x)`): pops-and-replaces the top value like OP_ITER_PREP AND pushes a "kind" number above it. An array or a string stays as it is with kind 0; a map becomes a new FLAT array [k0, v0, k1, v1, ..] of its keys and values (a snapshot, in the map's sorted key order) with kind 1; anything else is an error
    OP_ITER_NEXT2,     // operand: a 2-byte forward jump offset. Stack [.. iterable kind position]. Like OP_ITER_NEXT but pushes TWO values: for a kind-0 array the index then the element, for a string the index then that one byte as a 1-character string, for a kind-1 snapshot the key then the value (the position advances by 2 there). Past the end it jumps ahead by the offset and pushes nothing
    OP_TRY,            // operands: a 2-byte forward offset to the catch block, then one flag byte: 0 for a catch, 1 for a catch with a second variable (which receives the error's {"kind", "line", "trace"} map pushed after the error value), 2 for the catch-all handler of a try/finally (no catch variable: the error value and the info map are stored in two of the try's hidden stack slots instead of being pushed, and execution continues at the finally code). Registers a handler remembering the frame count, the stack height and the catch address: an error raised while it is registered unwinds back to exactly that state, pushes the error value (it becomes the catch variable) and continues at the catch address
    OP_POP_HANDLER,    // the try body ended without an error (or a break/continue is leaving it): unregister the innermost handler
    OP_CALL_FINALLY,   // operand: a 2-byte forward offset to a `finally` block, which is compiled ONCE as a subroutine. Pushes the address of the next instruction as a number (the return address) and jumps. Every way out of a try that has a finally (falling off the end, break, continue, return, and an error that was caught for it) calls the block this way
    OP_END_FINALLY,    // the last instruction of a `finally` subroutine: pops the return address OP_CALL_FINALLY pushed and jumps back to it
    OP_RETHROW,        // after a finally block that ran because of an error: raises that error again, with the line, kind and stack trace it had when it was first raised. The error was stored in two of the try's three hidden stack slots (its value and an info map), which are the top two values on the stack here
    OP_STATIC_METHOD,  // operand: constant-pool index of the method name. Stack [.. class closure]: stores the closure as that STATIC method of the class (read with Class.name, no `this`) and pops it. Like OP_METHOD, otherwise
    OP_SETTER,         // operand: constant-pool index of the property name. Stack [.. class closure]: stores the closure as the SETTER of that name (run by `obj.name = value`) and pops it
    OP_STATIC_FIELD,   // operand: constant-pool index of the field name. Stack [.. class value]: stores the value as that STATIC field of the class (read and assigned as Name.field) and pops the value (the class stays)
    OP_ARRAY_APPEND,   // stack [.. array value]: pops the value and appends it to the array below it (the array stays). Used to build the argument list of a call that has a spread argument
    OP_ARRAY_EXTEND,   // stack [.. array other]: pops `other`, which must be an array (else the error "Can only spread arrays."), and appends all its elements to the array below it (the array stays). Used for `...xs` in a call
    OP_MAP_PUT,        // stack [.. map key value]: pops the key and the value, checks the key (the same errors as OP_MAP) and sets it in the map below (the map stays). Used to build a map literal that has a spread entry, one entry at a time
    OP_MAP_EXTEND,     // stack [.. map other]: pops `other`, which must be a map (else the error "Can only spread maps."), and sets all its entries in the map below it (the map stays). Used for `...m` in a map literal
    OP_CALL_SPREAD,    // stack [.. callee argsArray]: pops the array, pushes its elements as the arguments, then calls the callee just like OP_CALL with that many arguments. Used instead of OP_CALL when the call has a spread argument, so the argument count is only known at run time
    OP_JUMP_IF_ARG,    // operands: one byte, a parameter index i (0 for the first), then a 2-byte forward offset. If the call passed an argument for parameter i, jumps ahead by the offset; otherwise falls through into the code that computes the parameter's default. Emitted only at the start of a function that has default parameters
    OP_THROW,          // stack [.. value]: pops the value and raises it as a runtime error, exactly like error(value) (kind "user"), with the line of the `throw`
    OP_POWER,          // pop b, pop a, push pow(a, b) - exactly the pow() function; both must be numbers
    OP_SLICE,          // one operand byte of flags: bit 0 = a start bound was pushed, bit 1 = an end bound was pushed (an omitted bound pushes nothing). Stack [.. object start? end?]: pops them, pushes a NEW array or string. Bounds are truncated, a negative one counts from the end, and both are clamped, so it never fails for being out of range; errors: not an array or string, a bound that is not a number
    OP_CATCH_MATCH,    // stack [.. error info class]: pops all three. `error` is what was caught and `info` its {"kind", "line", "trace"} map. If `class` is not a class: the error "A catch type must be a class.". Pushes the value a typed catch clause binds if the error is of that class (or a subclass), else nil. A thrown instance is of its own class; a language error is of the built-in class of its kind (a new instance of it is made, with `message` set); any other thrown value is of no class and never matches
};