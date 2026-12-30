# mylang - Bytecode VM Notes

Status: the VM covers the whole language (closures, classes, arrays, maps,
imports, the standard library) and has a cycle collector. This documents the
VM's internal design, separate from `language_spec.md` (which documents the
LANGUAGE — the VM is purely an alternate execution engine for the same
language, invisible to anyone writing `.mylang` scripts apart from the
differences listed under "Known differences from the tree-walker").

## Why a second execution engine

The tree-walking interpreter (`src/interpreter/`) works by directly
walking the AST every time a script runs — each node dispatches through
a virtual function call, and the same node gets re-interpreted from
scratch every time it executes (e.g. every loop iteration). This is
simple to build and reason about, which is why it came first, but it's
slower than it could be: virtual dispatch overhead, poor cache locality
from a pointer-heavy tree structure, and no reuse of work across repeated
executions of the same code.

A bytecode VM (`src/vm/`) fixes this by splitting execution into two
phases: **compile** (walk the source once, ahead of time, into a flat
array of simple instructions) and **run** (a tight loop that reads those
instructions and acts on them using a value stack — no tree, no
recursion into node objects, just array indexing and a switch
statement). This is how CPython, Lua, and the JVM all work internally.

## Current status

Implemented: number/string/boolean/nil literals, unary `-`/`!`, binary
`+ - * / %` with correct precedence and left-associativity (`+` also
concatenates two strings; any other mix of operand types is a runtime
error, exactly as in the tree-walker), comparisons
(`== != > >= < <=`), logical `and`/`or` (short-circuiting, returning an
actual operand value like the tree-walker — not necessarily a bool),
parenthesized grouping, `print`, global and local variables with real
lexical scoping, control flow (`if`/`else`, `while`, `for`), functions
with full recursion (including mutual recursion), and now **closures**:
a nested function can capture a variable from an enclosing function and
keep working correctly even after the enclosing call has returned
(`var c = makeCounter(); c(); c();`), multiple closures capturing the
SAME variable observe each other's mutations to it (not independent
copies), and capturing chains correctly through more than one level of
nesting (a function capturing a variable from its grandparent). Every
callable value at runtime is now a closure (`VMClosure`) — even a plain
non-capturing function is just a closure with zero captured upvalues —
and the top-level script itself is wrapped in one too, for uniform
call-frame handling.

The VM also has **native functions** (C++ code callable from a script,
see "Design note: native functions" below): the tree-walker's whole
standard library. Math: `clock abs sqrt pow floor ceil round min max sin
cos tan log log10 random randomInt setSeed`, plus the constants `PI` and
`E`. String: `len str upper lower substring charAt find startsWith
endsWith trim replace toNumber split join`. Type: `isNumber isString
isBool isNil isArray isMap isFunction`. Array: `push pop length contains
indexOf sort reverse slice binarySearch`. Map: `keys values hasKey
remove` (and `length` accepts maps too). I/O: `input`. `print` and
`str()` share one value formatter that matches the tree-walker's output.

Compound assignment (`+= -= *= /= %=`) works on any variable — local,
captured (upvalue) or global; see "Design note: `%` and compound
assignment" below.

**Arrays** work end to end: literals (`[1, "two", [3]]`), indexing
(`a[i]`), element assignment (`a[i] = v`), compound assignment on
elements (`a[i] += v`, with the target evaluated once), method syntax
(`a.push(x)`, `a.sort().reverse()`, and bound methods like `var p =
a.push; p(1)`), and every array operation also available as a plain
function (`push(a, x)`). See "Design note: arrays" below.

**Maps** work the same way: literals (`{"a": 1, "b": [2]}`,
string-literal keys only), lookup and insertion by key (`m["a"]`,
`m["c"] = 3`), compound assignment on entries (`m["a"] += 1`), method
syntax (`m.keys()`, `m.hasKey("a")`), and the same operations as plain
functions (`keys(m)`). Entries print and iterate in sorted key order.
See "Design note: maps" below.

**Classes** work too: `class Name < Super { ... }`, instances created by
calling the class (running `init` if there is one), fields created on
assignment (`obj.x = 1`, `obj.x += 1`), methods that use `this`, bound
methods that remember their instance (`var f = obj.method`), single
inheritance, and `super.method()`. See "Design note: classes" below.

**Imports** work: `import "file.mylang" as name;` runs the file once in
its own global scope and binds `name` to a module object, `name.thing`
reads the file's top-level `def`/`class`/`var` bindings, the same file
imported twice (under any spelling of its path) is the same cached
module, and circular imports are an error. See "Design note: imports
and modules" below.

**Garbage collection** works: memory is still freed by `shared_ptr`
reference counting, and a cycle collector (`gc.h`/`gc.cpp`) finds and
frees what counting cannot, namely reference cycles (a closure that
captures a variable holding itself, `push(a, a)`, `m["self"] = m`,
`obj.me = obj`, an instance holding one of its own bound methods). It
runs by itself during loops and calls, once more when the VM is
destroyed, and on demand through the VM-only natives `gc()` and
`heapSize()`. See "Design note: garbage collection" below.

## Architecture

- **`opcode.h`** — the instruction set. One enum value per instruction;
  some are followed by an operand byte (e.g. `OP_CONSTANT`'s index into
  the constant pool). `OP_WIDE` is a prefix that widens the next
  instruction's constant index to two bytes; see "Design note: wide
  constant operands".
- **`vm_value.h`** — the VM's own value type, deliberately SEPARATE from
  the tree-walker's `Value` (`src/interpreter/value.h`). A
  `std::variant` of nil / number / bool / string / `VMFunction` /
  `VMClosure` / `VMNative` / `VMArray` / `VMMap` / `VMClass` /
  `VMInstance` / `VMBoundMethod` / `VMModule`. Strings back both
  variable-name constants and real string literals. `VMFunction` only
  ever appears in a chunk's constant pool (compiled code); the runtime
  callable is the closure. The type grew one case at a time as the VM
  needed it, rather than adopting the tree-walker's `Value` wholesale
  (which would have dragged in `Callable`/`LoxInstance`/etc. before the
  VM had any use for them). Nothing uses `std::visit` on it: values
  are inspected through the `isVM*`/`asVM*` helpers, so adding an
  alternative does not break existing code.
- **`vm_function.h`** — a compiled function: its own `Chunk`, `arity`,
  `upvalueCount`, `name`.
- **`vm_closure.h`/`vm_upvalue.h`** — a function plus the variables it
  captured; see "Design note: closures and upvalues".
- **`vm_native.h`** — `VMNative`, a C++ function callable from a script.
- **`vm_array.h`** — `VMArray`, a `std::vector<VMValue>` shared by
  reference.
- **`vm_array_lib.h`/`.cpp`** — the array operations, written once and
  exposed both as free functions and as bound methods.
- **`vm_map.h`** — `VMMap`, a sorted `std::map<std::string, VMValue>`
  shared by reference.
- **`vm_map_lib.h`/`.cpp`** — the map operations, written once and
  exposed both as free functions and as bound methods.
- **`vm_class.h`** — `VMClass` (name, superclass, method table),
  `VMInstance` (class + field table) and `VMBoundMethod` (a method plus
  the instance it was read from).
- **`gc.h`/`gc.cpp`** — `GCObject`, the base class of every heap object
  that can be part of a cycle, the list of all of them, and the
  collector; see "Design note: garbage collection".
- **`vm_module.h`** — `VMModule`, one file's global namespace (a table
  of globals plus the resolved path); see "Design note: imports and
  modules".
- **`vm_stdlib.h`/`.cpp`** — the native functions themselves, grouped
  like the tree-walker's libs (math, string, type, io), plus
  `stringifyVMValue()`, the formatter shared by `print` and `str()`.
- **`chunk.h`/`.cpp`** — one compiled unit: a flat byte array (`code`), a
  constant pool (`constants`, which reuses equal numbers and strings,
  found through hash maps, up to 65536 entries — see "Known limits"), and a parallel line-number array (`lines`) for
  error reporting.
- **`compiler.h`/`.cpp`** — a single-pass Pratt parser: reads tokens
  (reusing the existing `Lexer`/`Token` from `src/lexer/`) and emits
  bytecode directly, with no separate AST step. Precedence is handled
  via a per-token-type table (`getRule()`) rather than the tree-walker's
  ladder of `equality()`/`comparison()`/`term()`/`factor()` functions —
  this is the standard technique for a bytecode compiler's front end
  (same approach as `clox` in *Crafting Interpreters*).
- **`vm.h`/`.cpp`** — the execution loop itself: reads one instruction at
  a time via an instruction pointer (`ip`) into `chunk.code`, acting on
  a `std::vector<VMValue>` stack.

## Design decision: separate compiler, not reusing the tree-walker's AST

The tree-walker's `ExprVisitor`/`StmtVisitor` interfaces now have
~15 pure virtual methods each (covering functions, classes, arrays,
maps, imports, ...). Building the VM's compiler as a partial
implementation of those interfaces would mean writing "not yet
supported" stub overrides for everything the VM doesn't handle yet —
significant boilerplate that provides no value until the VM actually
catches up feature-for-feature. A direct token-to-bytecode compiler
avoids this entirely and is free to grow at its own pace, one language
construct at a time, independent of how big the tree-walker's AST has
grown.

## Design note: how assignment targets are validated (`canAssign`)

Unlike the tree-walker's parser — which parses a full expression tree
first and only *afterward* checks whether the parsed node happens to be
a `Variable` (making it a valid assignment target) — the VM's Pratt
parser threads a `canAssign` boolean through every prefix/infix parse
function. `canAssign` is only true when `parsePrecedence` was entered at
`ASSIGNMENT` precedence or lower. This is what makes `a + b = c`
correctly fail to parse: by the time `b` is parsed (as the right operand
of `+`, at `TERM + 1` precedence), `canAssign` is false, so `variable()`
won't treat a trailing `=` as an assignment — it's simply a leftover
token, caught by `parsePrecedence`'s trailing "stray `=`" check and
reported as `Invalid assignment target.`

## Bug caught during testing: dangling reference from a temporary

The first version of `OP_DEFINE_GLOBAL`/`OP_GET_GLOBAL`/`OP_SET_GLOBAL`
wrote:
```cpp
const std::string& name = asVMString(readConstant());
```
`readConstant()` returns a `VMValue` **by value** — a temporary.
`asVMString()` returns a `const std::string&` *into* that temporary.
The temporary is destroyed at the end of the statement, leaving `name`
a dangling reference — undefined behavior that manifested as an
immediate segfault on the simplest possible test (`var x = 10;`). Fixed
by copying the string (`std::string name = asVMString(readConstant());`)
instead of binding a reference to it. Worth remembering as a general
pattern: never bind a `const&` to the result of a function that returns
a reference into a temporary you don't otherwise keep alive.

## Design note: how local variables are resolved (compile-time stack slots)

A local variable's "address" is simply its position in the `Compiler`'s
`locals` vector at compile time — which is engineered to always mirror
exactly what's sitting on the VM's runtime value stack at that point in
execution. So `OP_GET_LOCAL <slot>` / `OP_SET_LOCAL <slot>` are just a
direct array index (`stack[slot]`) at runtime — no name, no hash-map
lookup, unlike globals. This is the actual performance payoff of
"proper" local variables in a bytecode VM, and it's why the compiler
needs to track scope depth and a locals list at all: getting this
compile-time bookkeeping right is what makes the runtime access trivial.

Two subtle correctness cases handled deliberately:
- **`var a = a;`** — `declareVariable()` records the local with a
  sentinel depth of `-1` ("declared but not yet initialized") before
  its initializer expression is compiled. If that initializer tries to
  reference the same name, `resolveLocal()` sees the sentinel and
  reports a compile error, rather than silently reading whatever
  garbage happens to be in that stack slot.
- **Shadowing vs. duplicate declaration** — redeclaring the same name
  in the exact same block is a compile error (`declareVariable()` scans
  backward through `locals` but only within the current scope depth);
  redeclaring it in a *nested, deeper* block is normal shadowing and
  is allowed, matching how the tree-walker's `Environment` chaining
  already behaves.

## Design note: how jumps and backpatching work

Unlike everything compiled before this increment (which just emits bytes
in a straight line as parsing proceeds), a jump's DESTINATION often
isn't known until after its body has been compiled — e.g. an `if`
doesn't know how many bytes its then-branch will occupy until that
branch has actually been emitted. The standard fix (`emitJump`/
`patchJump` in `compiler.cpp`): emit the jump opcode with a 2-byte
PLACEHOLDER offset, remember that byte position, keep compiling, then
go back and overwrite the placeholder with the real, now-known distance
(`Chunk::patchJumpAt`). Backward jumps (`OP_LOOP`, used to return to a
loop's condition) don't need this trick — the loop's start position is
already known by the time the jump is emitted, so the distance is
computed immediately.

## Bug caught during testing: OP_JUMP_IF_FALSE peek vs. pop

The first version of `OP_JUMP_IF_FALSE` popped the condition value
unconditionally before deciding whether to jump. This is wrong: `if`
and `while` both already emit their OWN explicit `OP_POP` for the
condition (once for the then-branch, once for the else-branch) —
if `OP_JUMP_IF_FALSE` also popped, that's a double-pop, silently
corrupting the stack. Worse, `and`/`or`'s short-circuit behavior
specifically depends on the falsey/truthy operand SURVIVING on the
stack as the expression's result when short-circuiting — popping it
inside the jump instruction would throw that value away instead of
returning it. Fixed by making `OP_JUMP_IF_FALSE` only PEEK the
condition; every caller (`if`, `while`, `for`, `and_`, `or_`) is
responsible for popping it explicitly wherever that's actually correct
for that construct — caught during code review before ever running it,
by tracing through what `if`/`and_`/`or_` each assumed about the
opcode's contract.

## Design note: call frames and stack-slot 0

Before functions existed, the VM had ONE flat `chunk`+`ip` pair for the
entire program. Functions need each call to have its OWN instruction
pointer (into that function's own compiled `Chunk`) and its own "window"
into the single shared value stack — that's a `CallFrame`
(`stackBase` + `ip` + which function it's running). `VM::run()` now
always operates on `frames.back()`.

A subtlety worth calling out: slot 0 of EVERY function's locals —
including the top-level script, which is itself compiled as a
zero-argument "function" so it can be pushed onto the same call-frame
stack uniformly — is RESERVED for the callable value itself, not
available for a user's first real local/parameter. This has to be
consistent between the compiler (which assigns compile-time slot
numbers to locals) and the VM (which lays out the runtime stack) or
they silently disagree about what's in slot 0 — see the bug below,
which is exactly that disagreement. (Classes later reuse the same
reserved slot: in a METHOD it holds the receiver, `this`, instead of the
closure. See "Design note: classes".)

Recursion works with no special-casing: a global function's name is
resolved by NAME at CALL time (`OP_GET_GLOBAL`), and by the time a
recursive call inside a function's body actually executes, that
function's `OP_DEFINE_GLOBAL` has long since run (the whole `def`
statement completes — including binding its own name — before the
function is ever invoked). Mutual recursion between two functions works
for the same reason.

## Bug caught during testing: stack slot 0 collision

Symptom: `{ var y = "inner"; print y; }` printed `<fn <script>>`
instead of `"inner"`, and every statement after that block silently
misbehaved. Root cause: the top-level script's `CallFrame` was created
with `stackBase = 0`, and the script's own function VALUE was pushed
onto the stack at slot 0 (`VM::interpret()`) — but the COMPILER didn't
know slot 0 was taken, so it happily assigned slot 0 to the block's
first declared local (`y`), and `OP_GET_LOCAL 0` read the script
function value instead. Worse, real function CALLS used a different,
inconsistent convention (`stackBase` pointing at the first ARGUMENT,
not the callee) — so top-level code and function bodies disagreed
about what "slot 0" even meant.

Fixed by making both sides agree on one rule, uniformly: slot 0 is
always reserved for the callable value itself (the compiler reserves it
with a placeholder `LocalVar` no real identifier can match; the VM's
`call()` points `stackBase` at the callee, not the first argument).
Caught via a regression test that re-ran every earlier increment's
tests together — the isolated function tests alone hadn't exercised a
BLOCK-scoped local sitting at the very first available slot, which is
exactly the case that exposed the mismatch.

## Design note: closures and upvalues

A `VMFunction` alone is just compiled code with no captured state. A
`VMClosure` wraps one plus the SPECIFIC variables it captured at the
moment it was created (`vm_closure.h`) — every callable value at
runtime is a closure now, even a plain non-capturing function (zero
upvalues) and the top-level script itself (built directly in
`VM::interpret()` rather than via bytecode, since nothing encloses it).

An upvalue (`vm_upvalue.h`) has two states:
- **Open** — the enclosing call is still running, so the captured
  variable still lives on the shared VM stack. The upvalue just
  remembers WHICH stack slot to read/write.
- **Closed** — the enclosing call has returned (or the block containing
  the captured local has ended). The value has been copied out into the
  upvalue's own storage, independent of the stack from that point on.

**Why stack INDEX, not a raw pointer, for the open case:** the VM's
stack is a `std::vector<VMValue>`, which can reallocate — move every
element to a new memory block — whenever it grows. A raw `VMValue*`
taken into it would dangle the moment that happens. An index into the
vector stays valid across any such reallocation, since it's resolved
fresh through `stack[index]` every time it's read or written, rather
than dereferencing a stored address. (clox avoids this differently — its
VM stack is a fixed-size C array that never reallocates — but since this
VM already uses index-based access everywhere else, indices are the
more consistent fix here too.)

**Why closures sharing a captured variable actually share it:**
`VM::captureUpvalue()` first checks whether an OPEN upvalue already
exists for the exact stack slot being captured, and returns that SAME
object if so, rather than creating a new one. Two nested functions
(`inc` and `show` in the test below) that both capture the same
enclosing `x` therefore end up holding the exact same `VMUpvalue`
object — a write through one is visible through the other, because
there's only one underlying object, not two independent copies.

**Multi-level capturing** (a function capturing a variable from its
*grandparent*, not its immediate parent) works via `isLocal = false`
upvalue entries: `Compiler::resolveUpvalue()` recurses outward through
`functionStack` by INDEX (never by stored pointer — `push_back` can
reallocate that vector too, same reasoning as the runtime stack above),
and each function in the chain registers its own upvalue entry pointing
either at a direct local (`isLocal = true`) or at an upvalue its own
immediately-enclosing function already resolved (`isLocal = false`,
chaining through).

**Tested explicitly** (not just the classic single-counter example):
two independent closures from separate calls to the same outer function
have independent state; two DIFFERENT closures from the SAME call share
a mutation to their commonly-captured variable; capturing works through
a block's scope-exit (`OP_CLOSE_UPVALUE`), not just a function's
`OP_RETURN`; and a 3-level-deep capture chain (`outer` → `middle` →
`inner`) resolves correctly; and a closure over a function PARAMETER
that outlives its call (`adder(5)` returning a function that adds 5) —
the case that exposed the return-time bug described below.

## Bug caught during testing: captured variables never closed on return

Symptom: on MSVC Debug, running the basic closure test
(`makeCounter`) aborted with "vector subscript out of range". On
unchecked builds the same bug gave silently WRONG output instead:
`adder(5)(1)` and `adder(10)(1)` printed `2` and `2` instead of `6` and
`11`.

Root cause: a block-scoped local that gets captured is closed by
`OP_CLOSE_UPVALUE` when the block ends. But a function BODY has no
`endScope()` (its locals are released all at once when `OP_RETURN`
truncates the stack), so nothing ever closed the upvalues pointing into
the returning call's stack slots. `OP_RETURN` carried a comment saying
it should, but the `closeUpvalues(...)` call itself was missing. After
`stack.resize(...)`, a still-open upvalue held an index past the end of
the stack: a checked `std::vector::operator[]` aborts, while an
unchecked one reads whatever stale value is still sitting in the
vector's spare capacity — which often happens to look right, so simple
tests can pass by luck.

Fix: `OP_RETURN` calls `closeUpvalues(returningFromStackBase)` BEFORE
popping the frame and truncating the stack, so each captured variable
is copied into its upvalue while it still exists.

Why it was missed: AddressSanitizer and `_GLIBCXX_ASSERTIONS` both ran
clean, because the stale read stayed inside the vector's capacity.
`-D_GLIBCXX_DEBUG` (fully checked containers) reproduced the abort
immediately. Lesson: run VM tests with checked containers as well as
the sanitizers, and include a test that captures a PARAMETER, not just
a local declared inside the function.

## Design note: native functions

A native function is C++ code a script can call. `VMNative`
(`vm_native.h`) holds a `name`, an `arity`, and an `fn` with the
signature `bool(args, result, error)`: on success it writes the return
value to `result` and returns true; on failure it fills `error` and
returns false. Natives do not throw and do not know the current line —
`VM::callValue` turns a failure into `runtimeError(error)`, which
attaches the line of the CALL. (The tree-walker used to print `[line 0]`
for errors raised inside natives; it now re-raises them with the line of the
call too, so the engines agree.)

Calling a native uses no `CallFrame`: `callValue` checks the arity
(same "Expected N arguments but got M." message as for user functions),
copies the arguments into a vector, runs `fn`, then drops the arguments
and the callee from the stack and pushes the result. It copies the
`shared_ptr<VMNative>` first, because the `callee` reference points
into the stack that is resized afterwards.

Registration happens in the `VM` CONSTRUCTOR (`registerVMStdlib`), not
in `interpret()`, so a REPL user who redefines `len` is not overwritten
on the next line. Names, arities and error messages mirror
`src/stdlib/` so both engines fail the same way. Adding a native is one
`define(...)` call in `vm_stdlib.cpp` (or `defineMath1(...)` for a plain
number-to-number function).

`PI` and `E` are ordinary globals holding numbers, not functions, so a
script writes `PI`, not `PI()` — and, as in the tree-walker, they are
not protected from reassignment. The random functions share one
`std::mt19937` for the whole program, and `setSeed(n)` makes
`random()`/`randomInt()` reproducible. The generated numbers are the
same as the tree-walker's when both are built with the same C++
standard library, but `std::uniform_real_distribution` is not specified
to the bit, so MSVC and libstdc++ produce different sequences for the
same seed. Tests therefore check properties (same seed gives the same
value, results stay in range) instead of exact numbers.

Behaviors inherited from the tree-walker that can surprise: `len` and
`charAt` count BYTES, so a multi-byte UTF-8 character counts as several
and `upper`/`lower` only change ASCII letters; `toNumber` accepts
whatever `std::stod` does (`"0x1A"` is `26`, `"inf"` and `"nan"` parse,
leading whitespace is skipped) but rejects trailing characters, so
`" 5 "` is an error; and index arguments such as the ones to `substring`
and `charAt` are truncated toward zero, so `charAt("hello", 1.9)` is
`"e"`.

**Shared value formatting.** `stringifyVMValue()` is used by both
`print` and `str()`, and reproduces the tree-walker's `stringifyValue`:
numbers go through `formatNumber()` in `src/util/number_format.h`
(shortest round-trip text, `3.14`; see "Design note: number printing").
Earlier the VM and the tree-walker each had their own number code, so
they could disagree on non-integer output.

## Design note: `+` and unknown opcodes

`OP_ADD` accepts number+number (adds) and string+string (concatenates);
anything else reports "Operands must be two numbers or two strings.",
the tree-walker's exact message. The other arithmetic and comparison
operators remain number-only through `requireNumbers`.

`run()`'s `switch` ends with a `default:` case that reports
`Unknown opcode N` as a runtime error. It is only reachable through a VM
or compiler bug (such as a new opcode with no `case`), never from a user
script. Side effect: with a `default:` present, the C++ compiler no
longer warns about unhandled enum values (GCC `-Wswitch`, MSVC C4062),
so when adding an opcode, check that it has a `case` in `run()`.

## Design note: `%` and compound assignment

`%` is its own opcode (`OP_MODULO`) built on `fmod`, not an integer
`%`, because the only numeric type is a double: the result takes the
sign of the dividend (`-7 % 3` is `-1`, `5.5 % 2` is `1.5`), and a zero
divisor is the runtime error "Modulo by zero.". It shares `*` and `/`'s
precedence through the same parse rule, so `2 + 7 % 4 * 2` groups the
way it does in the tree-walker.

Compound assignment (`+= -= *= /= %=`) adds no new opcodes.
`Compiler::variable()` compiles `x op= value` as: read `x`, compile
`value`, apply the operator's opcode, store back — the same bytes
`x = x op value` produces. It therefore works identically for locals,
upvalues and globals, `+=` concatenates strings, and every operator
inherits the type and zero checks of its plain form. Behavior matches
the tree-walker: `x` is read BEFORE the right side runs, the right side
is a full expression (`x *= 2 + 3` multiplies by 5), chains are
right-associative (`a += b += 3`), and the expression's value is the
stored result (the `OP_SET_*` opcodes peek rather than pop, so
`print x += 1;` prints the new value).

A leftover compound operator after something that isn't a plain
variable (`1 += 2`, `a + b += c`, `f() += 1`) is reported as "Invalid
compound assignment target.", mirroring the stray-`=` check at the end
of `parsePrecedence`. As with `=`, the VM compiler has no panic mode,
so the same mistake also prints a follow-on "Expect ';'" error.

For a plain variable, naming the target twice (once to read it, once to
write it) is harmless. Array elements, map entries and instance fields
are different: `a[i] += v` must evaluate `a` and `i` ONCE (`a[next()] +=
1` must call `next()` once), which is why the tree-walker has dedicated
`CompoundIndexSet`/`CompoundSet` nodes. The VM solves it with a stack
trick instead of new nodes: `OP_DUP2` for elements and entries (see
"Design note: arrays") and `OP_DUP` for fields (see "Design note:
classes").

## Design note: arrays

**Representation.** `VMArray` (`vm_array.h`) is a `std::vector<VMValue>`
held through a `shared_ptr` inside the value variant, so arrays have
REFERENCE semantics like the tree-walker's: `var b = a;` makes `b`
another name for the same array, and `==` compares identity (`[1] ==
[1]` is `false`, `a == a` is `true`). A literal builds a fresh array
every time it runs. Arrays are truthy, including empty ones.

**Literals.** `[a, b, c]` compiles each element in order, then
`OP_ARRAY n`. The count is a 2-byte operand (like jump offsets), so a
literal can hold up to 65535 elements; more is a compile error. The
elements are simply left on the value stack and gathered from there,
so a literal's size never touches the constant pool (only the distinct
numbers and strings inside it do).

**Indexing.** `a[i]` is `OP_GET_INDEX`; `a[i] = v` is `OP_SET_INDEX`,
which pushes the assigned value back so assignment stays an expression
(`a[0] = a[1] = 9` works). Error messages are the tree-walker's:
"Only arrays, maps and strings can be indexed.", "Array index must be a
number.", "Array index out of range.".
A string can be indexed for reading: `s[i]` is a one-byte string, like
`charAt` (so it indexes BYTES, not UTF-8 characters), with the same
truncation rule and the errors "String index must be a number." and
"String index out of range.". Writing to one, `s[i] = x` or `s[i] += x`, is the
runtime error "Strings are immutable: can't assign to a string index."; for
`+=` both engines still run the read, the right side and the operator first,
and refuse only at the write. The tree-walker converts a string index with a
check on the double before any cast, so NaN and huge values are out of range
there too. An index
is truncated toward zero, so `a[1.9]` is `a[1]` and `a[-0.5]` is
`a[0]`; NaN, infinity and absurdly large values are simply out of range
(the tree-walker casts them to `int`, which is undefined behavior).

**Compound assignment on elements.** `a[i] += v` must evaluate `a` and
`i` exactly once. The compiler emits `OP_DUP2` (which turns
`[a i]` into `[a i a i]`), then `OP_GET_INDEX` through the copy
(leaving `[a i current]`), the right side, the arithmetic opcode, and
finally `OP_SET_INDEX` through the original pair. The type and range
checks happen in that first `OP_GET_INDEX`, so a bad target fails BEFORE
the right side runs, exactly like the tree-walker (`a[3] += f()` never
calls `f`).

**Methods.** `.` is an infix rule at the same precedence as a call and
compiles to `OP_GET_PROPERTY name`. On an array it produces a native
function already BOUND to that array (what the tree-walker's
`getArrayMethod` does), which the ordinary `OP_CALL` then invokes:
`a.push(1)`. Because the binding is captured, `var p = a.push; p(1);`
also appends to `a`. Every property access creates a new bound native,
so `a.push == a.push` is `false`; an `OP_INVOKE` that fuses the lookup
and the call would avoid the allocation, and is deferred until it
matters. A missing method is an error at the access ("Undefined array
method 'x'."), before any call. Assigning through a dot (`a.x = 1`,
`a.x += 1`) is the runtime error "Only instances have fields.", as in
the tree-walker (it was a compile error before classes existed).

**One implementation, two forms.** `vm_array_lib.cpp` holds each
operation once, taking the array plus the arguments after it. The free
function (`push(a, x)`, 2 arguments) checks "Expected an array
argument." and calls it; the method (`a.push(x)`, 1 argument) is the
same function with the array captured. `length` is the one free function
shared with maps: it accepts either, and its error says "Expected an
array or map argument.". `split`, `join` and `isArray` live in
`vm_stdlib.cpp` with the other string and type functions.

**`sort` and `binarySearch`.** Elements must be all numbers or all
strings, else "Can only sort arrays of all-numbers or all-strings."
(with fewer than two elements nothing is compared, so any type is
accepted). `sort` checks the whole array BEFORE sorting, because natives
report errors by return value rather than by throwing from inside
`std::sort`; the tree-walker throws mid-sort and can leave the array
partly shuffled, while here a failed sort leaves it untouched. NaN sorts
after every other number, which keeps the ordering valid for
`std::sort`.

**Printing.** `[1, 2, 3]`, with strings WITHOUT quotes (`[a, b]`),
matching the tree-walker. An array that contains itself prints `[...]`
at the repeat instead of recursing forever (the tree-walker does the same).

## Design note: maps

**Representation.** `VMMap` (`vm_map.h`) is a
`std::map<std::string, VMValue>` behind a `shared_ptr`. Like arrays,
maps have REFERENCE semantics (`var b = a;` aliases the same map, `==`
compares identity, `{} == {}` is `false`) and are always truthy. Keys
are strings only. Because the container is a sorted `std::map`,
`keys()`, `values()` and printing come out in byte-wise key order, NOT
insertion order (`"B"` sorts before `"a"`), exactly like the
tree-walker.

**Literals.** `{"a": 1, "b": 2}` compiles each entry as its key expression
followed by its value expression, then `OP_MAP n` with a 2-byte entry
count. Keys are ordinary expressions (see "Map keys" below), so `{1: 2}`,
`{n * 2: x}` and `{flag: 1}` all compile; a bare word is a variable, not a
string. `OP_MAP` checks every key once all the pairs are on the stack, and
the tree-walker evaluates every key and value before checking any, so the
two engines do the same things in the same order, and report a bad key on
the line of the closing `}`. Keys and values are evaluated in source order,
and a repeated key keeps its LAST value (`{"a": 1, "a": 2}` is `{"a": 2}`). A `{` at the start of a statement
is always a block, in both engines, so a map literal needs an
expression context (`var m = {};`, `print {...};`).

**Indexing.** Maps share `OP_GET_INDEX`/`OP_SET_INDEX` with arrays,
dispatching on the object. Reading requires a valid key ("Map keys must
be strings, numbers or booleans.") that exists ("Undefined map key 'k'.",
the key shown as `print` shows it); writing INSERTS
a new key or replaces an existing one, because maps grow freely where
arrays have fixed positions. `m["k"] += v` goes through the same
`OP_DUP2` sequence as arrays, so the lookup and its missing-key error
happen BEFORE the right side runs and `m[nextKey()] += 1` calls
`nextKey()` once. As in the tree-walker that makes `m["new"] += 1` an
error ("Undefined map key") rather than a way to create the key.

**Methods, never entries.** `.name` on a map always means a method
(`keys values hasKey remove length`), never an entry: `m.a` is
"Undefined map method 'a'." even when the key `"a"` exists. Entries are
reached with `m["a"]`. Method access builds a bound native exactly like
arrays do (`var k = m.keys; k()`), and `m.x = 1` is the runtime error
"Only instances have fields.", the same as on arrays.

**One implementation, two forms.** `vm_map_lib.cpp` mirrors
`vm_array_lib.cpp`: `keys(m)`/`m.keys()`, `values`,
`hasKey(m, k)`/`m.hasKey(k)`, and `remove(m, k)`/`m.remove(k)` (true if
the key existed). `length` exists as a method in each library, while
the free `length(x)` is a single function in `vm_array_lib.cpp` that
accepts an array or a map. `keys()` and `values()` return NEW arrays
(snapshots): later changes to the map don't show up in an array already
returned. Errors: "Expected a map argument." from the free functions,
the key errors above from `hasKey`/`remove` (they accept any valid key),
and "Undefined map method 'x'." on a bad method name.

**Printing.** `{"a": 1, "b": text}`: string keys quoted, number and
boolean keys bare (`{1: x, "1": y}`), values printed like top-level values
(so strings appear without quotes), entries in key order. A map that contains itself prints `{...}` at the repeat, using
the same guard as the array `[...]`, so arrays and maps nested in each
other in a cycle terminate too.

## Design note: classes

**Objects.** `vm_class.h` holds three small types, each behind a
`shared_ptr` in the value variant: `VMClass` (name, optional
superclass, a table of method closures), `VMInstance` (its class plus a
table of fields) and `VMBoundMethod` (a method closure plus the
instance it was read from). As with arrays and maps they have
REFERENCE semantics: `==` compares identity, and they are always
truthy. They print as `<class Name>`, `<instance of Name>` and, for a
bound method, like the plain function it came from (`<fn name>`).
`isFunction` is true for classes and bound methods as well as for
functions, because the tree-walker treats every Callable alike.

**Declaring a class.** `class A < B { ... }` compiles to `OP_CLASS "A"`
(a new, empty class) and the usual variable definition, then, if there
is a superclass, a push of `B` and `OP_INHERIT`; then the class is
pushed again and each method is an `OP_CLOSURE` followed by `OP_METHOD
"name"`, and a final pop. The class name is defined BEFORE the body is
compiled, so methods can mention their own class. Methods are compiled
by the same code as functions (same upvalue machinery), as a METHOD or,
when named `init`, an INITIALIZER.

**Slot 0 holds the receiver.** The compiler reserves slot 0 of every
function for the callee (see "call frames and stack-slot 0"). Methods
reuse that reservation: for a METHOD or INITIALIZER the slot is NAMED
`this`, and the call puts the instance there instead of the closure. So
`this` is just a local variable, and a function nested inside a method
captures it through the existing upvalue mechanism. That is how
`getter() { def inner() { return this.v; } return inner; }` keeps
working after `getter` has returned, and why closing captured variables
on `OP_RETURN` (see the bug note above) matters for classes too.

**Calling.** `OP_CALL` on a class replaces the class in its stack slot
with a fresh instance. If the class or an ancestor has an `init`, it
runs as an ordinary call whose slot 0 is that instance; with none there
is nothing to run, and the instance already sits where the call's value
belongs (a non-zero argument count is then "Expected 0 arguments but
got N."). Calling a bound method puts its receiver in the slot and runs
the plain closure. A class's arity is its `init`'s, found through the
inheritance chain, and arity errors use the usual "Expected N arguments
but got M." wording.

**Initializers.** In an `init`, falling off the end, `return;` and
`return expr;` all return `this` (slot 0). Like the tree-walker, a
returned expression is still EVALUATED, for its side effects, and then
discarded; some languages reject it. Calling `obj.init(...)` again is
allowed and returns the instance.

**Properties.** `OP_GET_PROPERTY` on an instance checks its fields
first and then the class chain; a method found there is bound to the
instance on the spot. So a field shadows a method of the same name
(`this.get = ...` hides `get()`), and `var f = obj.method; f()` keeps
its `this`. A missing name is "Undefined property 'x'.". Assignment is
`OP_SET_PROPERTY`, which creates the field on first assignment (there is
no declared field list). The tree-walker checks the target BEFORE
evaluating the right side, so the compiler emits `OP_CHECK_FIELDS`
first: `n.x = f()` on a non-instance fails with "Only instances have
fields." without calling `f`. `obj.x += v` uses `OP_DUP` so that `obj`
is evaluated once (`get().n += 1` calls `get()` once), the same idea as
`OP_DUP2` for `a[i] += v`. Each property read allocates a new bound
method, so `a.m == a.m` is `false`; an `OP_INVOKE` that fuses lookup and
call would avoid the allocation, and is deferred until it matters.

**Inheritance and `super`.** `OP_INHERIT` checks that the superclass
really is a class ("Superclass must be a class.") and links the two.
Method lookup then walks the chain at run time, like the tree-walker's
`findMethod`, so nothing is copied down. For `super`, the superclass
value left on the stack by the class declaration becomes a hidden LOCAL
named `super` that lives for the whole class body, and methods that
mention `super` capture it as an upvalue like any other variable. That
is what makes `super` mean "the superclass of the class this method was
WRITTEN in", not "of the receiver's class": with `class B < A` and
`class C < B`, calling `C().test()` where `test` is defined in `B` and
does `super.name()` reaches `A`'s `name`, although the receiver is a
`C`. `super.name` compiles to: push `this`, push `super`,
`OP_GET_SUPER`, which looks the method up starting at the superclass
and binds it to `this`.

**Checks made at compile time.** `this` is legal only lexically inside
a class body (functions nested in its methods count), and `super` also
needs a superclass: "Can't use 'this' outside of a class.", "Can't use
'super' outside of a class.", "Can't use 'super' in a class with no
superclass.", and "A class can't inherit from itself.". The tree-walker
has no such checks; it finds out at run time ("Undefined variable
'this'."). See "Known differences from the tree-walker".

## Design note: function expressions and calling script code from natives

**Function expressions** (`def(x) { ... }` in expression position) are one new
prefix rule in each engine. The VM compiles the body with the same
`functionBody()` as a named function (a flag only changes the error message for
a missing `(`) and leaves the closure on the stack, which is the value of the
expression. The tree-walker has a `FunctionExpr` node that owns a `FunctionStmt`
with an empty name and builds a `UserFunction` from it, minus defining a name.
An empty name prints as `<fn>` in both. A statement starting with `def` is still
a declaration, so an anonymous function cannot be a statement by itself.

**Recursion through a local variable.** `var g = def(n) { ... g(n - 1) ... };`
inside a function used to be a VM compile error ("Cannot read a local variable
in its own initializer") while the tree-walker, which looks names up at call
time, accepted it. A named local function avoids the error because its name is
marked initialized before its body is compiled. `varDeclaration` now does the
same when the initializer starts with `def` (and only then: any other
initializer that mentions its own variable is still the error). It is safe
because the slot is only read once the closure exists and sits in it.

**Natives that call back into script code** (`map`, `filter`, `reduce`, `sort`
with a comparator). The tree-walker's natives already receive the `Interpreter`,
so they simply call `callable->call(interpreter, args)`, and an error inside the
callback is a C++ exception passing through the native. The VM needed a real
mechanism:
- `VM::callFunction(callee, args, result)` pushes the callee and arguments like
  `OP_CALL` would, calls `callValue`, and, if that pushed a `CallFrame`, runs
  `run(baseFrames)` until that frame has returned. `run` takes the number of
  frames at entry: `OP_RETURN` returns from `run` when the frame count drops back
  to it, leaving the result on the stack. For the whole program the value is 0
  and the existing `frames.empty()` check does the job. Callees that are natives,
  or classes without `init()`, push no frame and are already finished.
- Natives are plain functions with no VM parameter, so they reach the VM through
  `VM::active()`, set (and restored) for the duration of `interpret()`.
- **Errors are raised once.** `runtimeError` records the error and sets
  `errorPending` (see "error(), try and catch"). A callback that fails returns
  `false` from `callFunction`; the native returns `false` with an EMPTY message,
  and `callValue` skips its own `runtimeError` when the flag is set (it would
  replace the real error with an empty one). The error then travels outward
  through the native to whichever `run()` can deliver it. `interpret()` clears
  the flag.
- **Snapshots.** Every operation iterates over a copy of the elements, because a
  callback is arbitrary script code and may push to the array being processed.
  `sort` sorts a copy and assigns it back only on success.
- **The collector needs nothing special.** The native's locals (the snapshot, the
  result array, the accumulator) are `shared_ptr`s, so they count as references
  from outside the heap, and collection may happen inside a nested `run`. This was
  checked with the stress build, which collects between almost every pair of
  instructions.
- **The sort** is Timsort (`util/tim_sort.h`, one header shared by both engines, used
  for `sort(arr)` and `sort(arr, cmp)`), not `std::sort`. `std::sort` assumes a
  strict weak ordering and can read out of bounds when a user comparator is
  inconsistent. See "Design note: Timsort" below.
- **Optional arguments.** `sort(arr)` and `sort(arr, cmp)` needed natives with a
  range of argument counts: `Callable::maxArity()` in the tree-walker and
  `VMNative::maxArity` in the VM (-1 means exactly `arity`). The error reads
  "Expected 1 or 2 arguments but got 3." Only `sort` uses it so far.
- A callback may itself call `map` or `sort`: the C++ stack grows by one nested
  `run` per level, so (as with deep recursion) very deep nesting can overflow it.

## Design note: Timsort

`util/tim_sort.h` is a port of CPython's `listsort` (Tim Peters's Timsort), used
for BOTH forms of `sort` in BOTH engines, so they always produce the same order.
It replaced `std::sort` for the plain `sort(arr)` and a stable merge sort that
was briefly used for comparators.

**The algorithm.**
1. Scan for natural runs: a non-descending run, or a strictly descending one,
   which is reversed in place (strictness is what keeps the sort stable).
2. A run shorter than the "minrun" (32 to 64, chosen from `n` so the final merges
   balance) is extended to that length with a binary insertion sort.
3. Runs go on a stack and are merged to keep their lengths balanced, using the
   corrected invariants of CPython 3.x and Java (the original ones were proved
   wrong in 2015).
4. A merge first trims what is already in place (`gallopRight` for where B's first
   element lands in A, `gallopLeft` for where A's last lands in B), copies the
   SHORTER run to a buffer, and merges towards it (`mergeLow` / `mergeHigh`).
   When one side wins several times in a row it switches to galloping
   (exponential search) and skips many elements per comparison; the threshold
   adapts as the sort goes.

Only `less(a, b)` ("a is strictly before b") is ever called. A comparator
`cmp(a, b)` becomes `cmp(a, b) < 0`; zero and positive both mean "not before",
which is what makes equal elements keep their order.

**Cost, measured** (optimized build, VM, the sort call alone, against what it
replaced): 400,000 random numbers 9% faster than `std::sort`; a comparator sort
of 60,000 elements 27% faster than the merge sort it replaced; 400,000
already-sorted numbers about 10x faster than `std::sort` (25 ms to 2.6 ms),
because the whole array is one run. On random data Timsort used 1.53 million
comparisons for 100,000 elements, below the n·log2(n) of about 1.66 million that a
textbook merge sort needs, which matters most when the comparator is a script
function.

**Safe with any comparator.** The comparator is user code and can be nonsense
(always true, random, cyclic). Every count and index in the merges is bounded by
the lengths involved and checked before use, as CPython does, so a bad
comparator can only give a bad ORDER: no out-of-range access, and the result is
always a permutation of the input.

**Errors.** A comparator written in the language can fail, which in the
tree-walker is a C++ exception passing through the sort and in the VM a
`failed` flag. Either way `sort(arr, cmp)` sorts a COPY and puts it in the array
only when it finishes, so the array is untouched if the comparator fails.

**The plain sort** (`sortNatural` in `array_callbacks.h`, and `opSort` in
`vm_array_lib.cpp`) first checks that the array is all numbers or all strings
(fewer than two elements are accepted whatever they are) and fails BEFORE moving
anything, then sorts in place; the ordering is total (NaN after every other
number) so it cannot fail afterwards. Before this the tree-walker used `<` for
numbers, which is not a valid ordering when a NaN is present (undefined behavior
in `std::sort`), checked types from inside the comparator, and rejected
`sort([nil])` while the VM accepted it. Both engines now share these rules.

**Testing it.** `tools/tim_sort_fuzz.cpp` is a stand-alone program (not part of
the interpreter build; the build line is in its header). It compares the sort
with `std::stable_sort` on fourteen shapes of data at sizes from 0 to 300,000
(3,052 cases), checks the comparison counts (n - 1 for sorted, reversed and
all-equal input), runs 4,000 cases with deliberately broken comparators and
checks each result is a permutation, and runs 3,000 cases where the comparator
throws part-way. Run it under AddressSanitizer and `_GLIBCXX_DEBUG` after any
change to `tim_sort.h`.

## Design note: break and continue

Both engines implement them with the same rules (see "Break and continue" in
`language_spec.md`): they target the innermost loop of the CURRENT function,
and using one outside a loop is the compile/parse error "Can't use 'break'
outside of a loop or switch." (a function declared inside a loop starts with no
enclosing loop or switch).

**Compiler (VM).** Each `FunctionState` has a stack of `LoopInfo`
(`compiler.h`), pushed for the body of every `while` and `for`:
- `scopeDepth`: the scope depth of the loop itself. Locals declared deeper
  than this belong to the loop body. For a `for` loop it is the depth of the
  for-scope that holds `var i`, so `break` and `continue` never touch `i`.
- `continueTarget`: where `continue` goes. For a `while` loop it is the
  condition. For a `for` loop it is the increment clause when there is one
  (the compiler already reassigns `loopStart` to the increment before it
  compiles the body, so the value is simply read at that moment), otherwise
  the condition. `continue` is therefore an ordinary `OP_LOOP` backwards.
- `breakJumps`: the forward `OP_JUMP`s emitted by `break`, patched once the
  loop is finished.

`break` and `continue` first call `emitLoopLocalsCleanup`: one `OP_POP` per
local deeper than the loop (innermost first), or `OP_CLOSE_UPVALUE` for a local
a closure has captured, the same choice `endScope()` makes. The locals are NOT
removed from the compiler's list, because the rest of the block after the jump
is still compiled in their scope, and its own `endScope()` emits the same pops
for the path that does not jump.

**Where `break` lands.** In `while`, after the final `OP_POP` that discards the
falsey condition: a `break` runs inside the body, where the condition was
already popped, so it must skip that pop. In `for`, at the same point but
BEFORE `endScope()`, because the break path still has the loop variable on the
stack and `endScope()` must pop it (and close it, if a closure captured it).

**Why compile-time `isCaptured` is enough.** A jump emitted before a closure is
compiled might not close an upvalue that closure later captures, but then the
closure is created after the jump in the same scope instance, so it cannot have
captured anything when the jump runs. A loop inside that scope that ran the
capture before the break would be the innermost loop, and the break would
target it, leaving the captured local out of its cleanup. The same reasoning
covers `continue`.

**Tree-walker.** A `for` loop used to be rewritten as `while (cond) { body;
increment; }`, which would make `continue` skip the increment. `WhileStmt`
now has a separate optional `increment` that runs after the body on every
iteration, including after `continue`, and not after `break`. `break` and
`continue` do not throw (unlike `return`): they set `Interpreter::loopSignal`,
`executeBlock` stops as soon as it sees it set, and the nearest `visitWhileStmt`
reads and resets it. They never leave their function, so a flag is enough and
costs nothing when unused. A side effect of the new `for` shape: the parser no
longer wraps body and increment in an extra block, so there is one fewer
environment allocation per iteration, and `for` loops are noticeably faster
(`bench_loop` went from 0.81s to 0.64s).

**Parse error handling.** The tree-walker's parser tracks `loopDepth` with a
small RAII guard (so an error unwinding through a loop body cannot leave it
raised). The out-of-loop error is reported but not thrown: throwing would make
`synchronize()` skip the enclosing block's closing brace and add a second,
misleading error. An empty block stands in for the statement, so a surrounding
`if` or loop body is never null.

## Design note: `?:` and `++` / `--`

**Conditional.** `cond ? a : b` has its own node in the tree-walker
(`Conditional`, evaluating only the chosen branch) and no new opcode in the VM.
`?` is an infix rule at a new precedence level, `CONDITIONAL`, between
`ASSIGNMENT` and `OR`. The code is the shape of an if/else whose branches each
leave a value:

```
<cond>  OP_JUMP_IF_FALSE else   (the condition stays on the stack)
        OP_POP
        <then>                  expression(): assignment allowed
        OP_JUMP end
else:   OP_POP
        <else>                  parsePrecedence(CONDITIONAL): right-associative
end:
```

The tree-walker's rule is `conditional -> logicOr ( "?" expression ":" conditional )?`,
called from `assignment` where `logicOr` used to be, so the two engines agree on
precedence and associativity.

**`++` / `--` are statements** (`x++;`, `a[i]--;`, `obj.n++;`, and the increment
clause of a classic `for`), shorthand for `+= 1` / `-= 1`.

- *Tree-walker.* `Parser::statementExpression` parses an expression and, if a
  `++`/`--` follows, builds exactly the nodes `+= 1` builds (`Assign` over a
  `Binary` for a variable, `CompoundSet`, `CompoundIndexSet`), so the target is
  evaluated once and the errors are the same. Anything else in front of it is
  `Invalid increment/decrement target.`
- *VM.* The compiler is single-pass, and a target's accessor has already
  emitted its read by the time it could see a following `++`. So the statement
  first works out WHICH token may be the `++`/`--`: `findTrailingIncDec` scans
  to the end of the statement (the `;`, or the `)` ending a `for` header) at
  bracket depth 0 and records the index of a `++`/`--` right before it in
  `incDecAt`. The accessors (`namedVariable`, `index`, `dot`) test
  `canAssign && atIncDec()` next to their `+=` branch and emit the same
  code with an implicit `1` (`OP_GET`, `OP_CONSTANT 1`, `OP_ADD`/`OP_SUBTRACT`,
  `OP_SET`; `OP_DUP2` / `OP_DUP` for index and property targets).
  `atIncDec()` also requires that the accessor runs at the same
  `parsePrecedence` depth as the statement's outermost call, so that `x = y++`
  (where `y` is parsed one level down, as the right side of the `=`) is not
  mistaken for `y += 1`. A `++` that nothing consumed is
  `Invalid increment/decrement target.`
- *Why not expressions.* Inside an expression `x++` would have to yield the old
  value, which needs the old value kept below the new one on the stack
  (rotate opcodes) and a decision for every target kind. Making `a[i++]` an
  error instead of silently giving the new value is the safer default, and
  both engines say the same thing: `'++' and '--' can only be used as
  statements, not inside an expression.`
- *Lexer.* `++` and `--` are tokens now, so `x--1` lexes as `x -- 1`; it used to
  mean `x - -1`.

## Design note: for-in loops

`for (var x in xs) body` (see "For-in loops" in `language_spec.md`) has its own
node in the tree-walker (`ForInStmt`) and two opcodes in the VM. The VM
compiler has no AST, so `forStatement` looks ahead after the `(`: `var`,
identifier, `in` means a for-in loop, and `forInStatement` takes over. (An
identifier followed by `in` is routed there too, so a forgotten `var` gets one
clear message instead of a cascade.)

**Bytecode.**

```
<iterable>  OP_ITER_PREP          slot A: the array to walk (hidden local " iterable")
OP_CONSTANT 0                     slot B: the position       (hidden local " position")
loopStart:  OP_ITER_NEXT -> done  pushes the next element: it is the loop variable x
            <body>
            pop x (OP_CLOSE_UPVALUE if captured)
            OP_LOOP loopStart
done:       pop position, pop array
```

- `OP_ITER_PREP` leaves an array or a string alone and replaces a map with a new array of
  its keys (a snapshot, so inserting into the map in the body cannot invalidate
  the walk; `std::map` order is the sorted order the tree-walker uses too).
  Anything else is the runtime error `Can only iterate over arrays, maps and strings.`,
  reported with the line of the closing `)`, like the tree-walker.
- `OP_ITER_NEXT` takes a forward jump offset like `OP_JUMP_IF_FALSE`. For an
  array it reads the length on every execution, so an array that grows or shrinks
  under the loop is safe. For a string it pushes the byte at the position as a
  1-character string, the same value `s[i]` gives (a string cannot change under
  the loop, so there is nothing to re-check, and no copy is made). The position is bumped in place in its stack slot.
- The two hidden locals have names containing a space, so no script can name
  them, and they are ordinary locals: the collector finds the array through the
  stack, with no new root to register.
- `x` lives in a scope of its own, one level deeper than the hidden locals,
  entered and left on every iteration. That gives each iteration a fresh stack
  slot (and a fresh upvalue if a closure captures it), which is what makes
  closures keep their own value.
- `LoopInfo.scopeDepth` is the depth of the hidden locals, so `break` and
  `continue` (which discard everything deeper) pop `x` and the body's locals and
  leave `[array position]` on the stack. `continue` jumps back to
  `OP_ITER_NEXT`. `break` and the normal exit land on the same instruction, so
  one `endScope()` after them pops the two hidden locals on both paths.

**Two variables.** `for (var k, v in xs) body` uses two more opcodes and leaves the
one-variable ones alone. `OP_ITER_PREP2` leaves an array or a string alone and
pushes the number 0 above it, or replaces a map with a new FLAT array
`[k0, v0, k1, v1, ..]` (a snapshot of keys and values, in key order) and pushes 1.
The compiler makes three hidden locals, `" iterable"`, `" kind"` and `" position"`, in
that order. `OP_ITER_NEXT2` (same forward jump offset) reads the kind, then pushes TWO
values, which become `k` and `v` in the per-iteration scope: the index and the element
for an array, the index and a 1-character string for a string, the key and the value
for a flat snapshot (where the position advances by 2). `break`, `continue` and the exit
work as before, because they only depend on the hidden locals' scope depth.

**Tree-walker.** `visitForInStmt` evaluates the iterable once. An array is
walked by index with `elements.size()` re-read each time; a map is copied into a
temporary array of keys first. Each iteration builds a new `Environment` holding
`x`, chained to the current scope, and runs the body in it with the same
save/restore-on-exception pattern `executeBlock` uses, then reads `loopSignal`
like `visitWhileStmt`.

**`in` is now a keyword**, so `var in = 1;` is a syntax error in both engines.
It is a real keyword rather than a word treated specially after `var x`, which
keeps the lexer context-free.

## Design note: map keys

A map is a `std::map` in both engines (`MapObject` and `VMMap`), keyed by a
`MapKey`: a `std::variant<bool, double, std::string>` defined once in
`src/util/map_key.h` and shared, so the engines accept the same keys, order them
the same way and word their errors the same way.

**Which keys, and why.** Strings, numbers, booleans. `nil` is refused because an
undefined value used as a key is nearly always a bug, and silently creating an
entry for it hides the bug (the same reason Lua refuses it). Arrays, maps,
functions, instances and modules are refused because the only sensible equality
for them is identity, which would make iteration order depend on memory
addresses and (in the VM) put heap objects in a key, which the collector would
then have to trace. `NaN` is refused because `NaN != NaN` makes an entry
unfindable. So keys are never heap objects, and `VMMap::traceChildren` still
visits only the values.

**Order.** `MapKeyLess` orders by the variant's index first (so booleans, then
numbers, then strings), then by value within a type. A map with only string keys
orders exactly as `std::map<std::string, ...>` did, so every existing listing is
unchanged. Two numbers are one key if they compare equal, so `1` and `1.0` are
one entry and `0` and `-0` are one entry (the first spelling stays as the key
that is printed).

**Lookup without copying.** `MapKeyLess` is a transparent comparator
(`is_transparent`, C++14) with overloads against a bare `bool`, `double` and
`std::string`. `findKey` dispatches on the script value's type and calls
`map.find(bareValue)`, so reading `m["name"]` does not build a `MapKey` (which
would copy the string) first; `putKey` looks up the same way and builds a key
only to insert a new entry. String-keyed maps cost what they did before. The
header's helpers (`checkKey`, `makeKey`, `keyToValue`, `findKey`, `putKey`,
`hasKey`, `eraseKey`) are templates over the value type, because `Value` and
`VMValue` are different variants that both hold `bool`, `double` and
`std::string`.

**The literal.** Keys are expressions (`MapLiteral` holds key/value expression
pairs, and the compiler calls `expression()` for the key), where the old grammar
required a string literal token. Every program that parsed before still means
the same thing. A bare identifier used to be a syntax error and is now a
variable reference.

**One fix on the way.** The tree-walker's `m[k] += v` held an iterator into the
map across the evaluation of `v`; if `v` removed that key, the iterator dangled.
It now copies the current value first (as the VM already did, via `OP_DUP2` and
`OP_GET_INDEX`) and looks the key up again to write. `test_map_keys` and
`test_vm_map_keys_gc` cover the keys, the order and the errors, the latter under
the stress build.

## Design note: file I/O

`readFile`, `readLines`, `writeFile`, `appendFile`, `fileExists`, `deleteFile` and
(added later) `isFile`, `isDir`, `listDir`, `makeDir`, `removeDir`, `renameFile` and
`copyFile` (see "I/O" in `language_spec.md`) are ordinary natives in both engines. The
work is in one header-only file, `src/util/file_io.h` (namespace `fileio`),
called by `src/stdlib/io_lib.cpp` in the tree-walker and by `registerIo` in
`vm_stdlib.cpp`, so the two cannot drift apart: the same bytes are written, the
same lines come back, and the error messages are the same words. Each function
returns `false` and fills a message instead of throwing, which is exactly the
VM native convention, and the tree-walker wraps the message in `nativeError`.

Decisions worth knowing:

- **Binary mode, no translation.** A script string is a sequence of bytes, so a
  file is too. Text mode would turn `"\n"` into `"\r\n"` on Windows and back, and
  the same program would write different bytes on different systems.
  `readLines` is the one place line endings are interpreted, and it accepts both.
- **A folder is never a readable file.** An `ifstream` may open a folder without
  complaint on some systems, so `readAll` checks `is_directory` first and
  reports the same "Could not open file" error everywhere. `deleteFile` refuses
  folders for the same reason (`std::filesystem::remove` would delete an empty
  one).
- **A missing file is not an error for `deleteFile`;** it returns `false`, the
  way `remove(map, key)` reports whether the key existed. Errors are for things
  that went wrong, not for the answer "no".
- **Paths are relative to the process's working directory,** not to the script,
  because that is what every other language does with `open()`. `import` stays
  script-relative. Paths go through the narrow-character OS API unchanged, so a
  non-ASCII path on Windows is only as good as the system code page.
- **The folder functions share the same helpers** (`listDir`, `makeDir`,
  `removeDir`, `renameEntry`, `copyFile` in `fileio`) and follow the same
  rules: failure is `false` plus a message, a path that is not there is an
  answer ("no") and not an error where that makes sense (`removeDir`), and the
  result does not depend on the platform. `listDir` sorts with `std::sort` on
  `std::string`, which is bytewise, because `directory_iterator` order is
  whatever the file system happens to give. `makeDir` strips trailing
  separators first and decides `created` from whether the folder was there
  beforehand, since `create_directories`'s return value is unreliable for
  `"a/b/"` on some standard libraries. `renameFile` and `copyFile` check the
  destination themselves and refuse, because `std::filesystem::rename` replaces
  an existing file on some platforms and fails on others, and replacing data
  silently is the worse default; `removeDir` refuses a non-empty folder rather
  than calling `remove_all`, so there is no recursive delete to get wrong. Their
  messages all start with a prefix `classifyError` maps to `"io"`.
- **No new `.cpp` file,** so `CMakeLists.txt` needs no edit.

The GC needs nothing special: `readLines` builds its `VMArray` as the native's
result, like `split`. `test_file_io` passes under the stress build.

## Design note: error(), try and catch

`error(value)` raises any value; `try { } catch (e) { }` catches it (see "Raising
and catching errors" in `language_spec.md`). An error the language or a native
raises is caught as its message string; `error(value)` is caught as `value`.

**Tree-walker.** Runtime errors were already C++ exceptions, so `try` is a C++
`try`. `RuntimeError` gained an optional `thrown` value, set by `error(value)`
through `makeThrownError` (a named function, because a second constructor taking
a `Value` would make every `RuntimeError(token, "text")` ambiguous: a string
literal converts to `Value` as a `bool` as readily as to `std::string`).
`visitTryStmt` catches `RuntimeError` only, so a `return` (a `ReturnException`)
and `break`/`continue` (`loopSignal`) pass through untouched. It restores the
environment, binds the caught value in a fresh scope and runs the handler there,
restoring again if the handler itself throws. Nothing else needed to change: the
blocks the error unwinds through already restore their scope, and the module
loader already forgets a half-loaded file. `error` is a native with no source
token, so it throws at line 0 and `visitCallExpr` re-raises it with the line of
the call (so does every other native's error, since the stack-trace work).

**VM: raising and delivering are separate.** Before, `runtimeError` printed and
wiped the stack on the spot. Now it only records the error (`pendingValue`,
`pendingLine`, `errorPending`) and returns, and the roughly fifty places that call
it already went on to leave the instruction loop with `RUNTIME_ERROR`, so none of
them changed. The loop itself was renamed `runLoop`, and `run` is a small loop
around it: when `runLoop` stops on an error, `unwindToHandler` looks for a handler
and, if it finds one, execution resumes in the catch block; if not, the outermost
`run` prints the error (`reportUncaughtError`, the old behavior) and a nested one
returns failure.

**Handlers.** `OP_TRY` (operand: forward offset to the catch block) pushes a
`TryHandler { frameCount, stackHeight, catchIp }`; `OP_POP_HANDLER` removes the
innermost one.

```
OP_TRY -> catch          stack height here = frame base + the locals alive now
<body>                   its own scope
OP_POP_HANDLER           the body finished without an error
OP_JUMP -> end
catch:                   the unwinder has pushed the error value: that slot is `e`
<handler>                `e` in a scope of its own, the block one level inside
pop e
end:
```

Unwinding to a handler: close the upvalues at or above `stackHeight` (before the
slots are reused, as on return), pop the frames above `frameCount` (forgetting
any import they were running, or a later import of that file would be reported
as circular), cut the stack back to `stackHeight`, push the error value, set the
frame's `ip` to `catchIp`. Because a statement starts with no temporaries on the
stack, the stack height equals the number of locals, so the pushed value lands in
exactly the slot the compiler gave the catch variable.

**Which handler a `run()` may use.** A handler belongs to frame `frameCount - 1`.
A `run(baseFrames)` is responsible for frames from index `baseFrames` up, so it
may use a handler only if `frameCount > baseFrames`. A nested `run` (a callback
a native is running) therefore cannot jump past the native's C++ frame; with no
handler of its own it returns failure, `callFunction` returns false, the native
returns false, and the outer `run` looks again with the error still pending,
using a handler in an outer frame if there is one. The abandoned frames and
stack are cut back by that outer unwind.

**Keeping the handler stack exact.** It must contain exactly the try bodies that
are executing, innermost last, or an error would jump to a stale `catchIp`.
Normal exit pops (`OP_POP_HANDLER`); `OP_RETURN` drops every handler of the frame
it leaves (so `return` inside a `try` needs no compiled code); an error pops the
handler it uses. `break` and `continue` are the compile-time part:
`FunctionState::tryDepth` counts the try bodies open at the current point (a
catch body is not inside its handler), each `LoopInfo` remembers the depth when
the loop began, and a jump out emits one `OP_POP_HANDLER` per try it leaves.

**The collector.** `pendingValue` is an ordinary `VMValue` member, so it counts as
a reference from outside the heap and keeps a thrown array alive while the error
travels, with no special root. It is cleared when the error is caught or
reported. `test_vm_try_gc` checks this under the stress build (a collection
between nearly every pair of instructions), including thrown cycles and
callbacks that fail.

**`error` itself** is a native that calls `VM::raiseError(value)` and returns
false with no message, the same convention a failed callback uses.

## Design note: garbage collection

**The problem.** Everything is reference counted (`shared_ptr`), which
frees almost every object the instant the last reference goes. It cannot
free a cycle: each member of `a = []; push(a, a);` keeps the others'
counts above zero for ever. The old limitation list was exactly the
cycles reachable from scripts: a closure that captures itself,
containers that contain themselves, an instance holding itself or one of
its own bound methods, and a local class whose methods name it.

**The approach: trial deletion over the existing counts** (the technique
of CPython's cycle collector), not a tracing collector with its own
root set. Every array, map, class, instance, bound method, closure,
upvalue, module and bound native derives from `GCObject`, which links it
into one intrusive list of all such objects. `GC::collect()` then:

1. starts each object at its `shared_ptr` use count
   (`weak_from_this().use_count()`, which reads the count without
   creating a reference);
2. calls each object's `traceChildren()` and subtracts one from every
   object it references, so what remains of an object's count is the
   number of references from OUTSIDE the heap (the VM stack, call
   frames, open upvalues, `mainModule`, `moduleCache`, and any C++ local
   holding a `shared_ptr` at that moment);
3. marks every object with a nonzero remainder as alive, and everything
   reachable from it;
4. takes a strong reference to every unmarked object, calls its
   `dropChildren()` (which clears its arrays, fields, upvalues and so
   on), and releases them all together; ordinary reference counting
   frees the pieces.

**Why this design.** The collector never has to be told what the roots
are, so a root cannot be forgotten: anything that holds a `shared_ptr`
is automatically a root, including the temporaries inside half-built
array literals, arguments of a native that is running, and values held
by C++ code in the middle of an instruction. That makes it safe to run
at ANY moment, with no "safe point" discipline, and it needed no change
to how values are stored or passed around.

**The one rule: `traceChildren()` must report exactly the `shared_ptr`s
the object holds, once each.** Missing one is harmless (the object just
looks externally referenced, so it survives and may leak). Reporting
one that does not exist could free a live object, so `collect()` checks
that no remainder went negative and, if one did, frees nothing. Raw
pointers and weak pointers are never reported, because they add nothing
to a use count: `VMClosure::module` is raw, which is also why a module
and its closures do not form a cycle.

**Bound natives.** `a.push` and `m.keys` used to capture the array or
map inside the native's `std::function`, which the collector cannot
see, so `a[0] = a.push` was an unfindable cycle. The native now holds
the receiver in its `boundReceiver` field (reported by `traceChildren`),
and its function holds only a raw pointer that it turns back into a
`shared_ptr` with `shared_from_this()` when called; the field keeps the
receiver alive for exactly as long as the native.

**Not collected objects:** numbers, strings and `VMFunction` (compiled
code holds only constants, never a closure or container) cannot be part
of a cycle and are ordinary reference-counted values.

**When it runs.** `GC::shouldCollect()` is one inlined comparison: true
once enough `GCObject`s were created since the last collection. It is
checked at `OP_LOOP` (a loop can allocate without end) and at `OP_CALL`
(so can recursion). The threshold is the larger of 10,000 allocations and
the number of objects that survived the last collection, so the total
collection work stays proportional to the allocation rate however large
the heap grows. The VM destructor drops the stack, frames, open
upvalues, the main module's globals and the module cache, then collects
once more, so even cycles that were still reachable when the program
ended are freed (a sanitizer build reports no leaks).

**Scripts can see it.** `gc()` collects now and returns how many objects
it freed; `heapSize()` returns how many `GCObject`s exist. Both are
VM-only (the tree-walker has neither), and are mainly there for tests:
see `test_vm_gc_cycles`, `test_vm_gc_alive` and `test_vm_gc_auto`.

**Stress build.** Compiling with `-DMYLANG_GC_STRESS` sets the threshold
to 1 and also checks between EVERY pair of instructions, so a collection
happens at almost every opportunity. Running the whole test suite
under that define plus `-fsanitize=address,undefined -D_GLIBCXX_DEBUG`
is the way to catch a premature free; the output of every test must be
identical to a normal build's (apart from what `gc()` itself returns,
since garbage may already be gone).

**Cost.** Each heap object grew by a vtable pointer, two list pointers,
two scratch fields and the `weak_ptr` inside `enable_shared_from_this`.
Measured against the VM before the collector (optimized build, best of
several runs): about 4% slower on a call-heavy benchmark (`fib(30)`) and
about 10% on an allocation-heavy one (2 million iterations, each making
an array and an instance). A collection is linear in the number of heap
objects.

**Adding a new heap object type:** derive from `GCObject`; implement
`traceChildren()` (every `shared_ptr` member, either with `visit(p.get())`
or `gcVisitValue(v, visit)` for a `VMValue`) and `dropChildren()`; add
it to `gcVisitValue()` in `gc.cpp` and to the `VMValue` variant; create
it with `std::make_shared`, which `collect()` relies on.

## Design note: imports and modules

`import "path" as name;` is a declaration like `var`: it works at the top
level, inside a block, and inside a function, and `name` is a global or
a local accordingly. The compiler emits `OP_IMPORT <path constant>` and
then defines `name` exactly as it would for `var name = <expr>;`, so the
module object the instruction leaves on the stack simply becomes the
variable's value.

**Every file has its own globals.** Globals used to be one table in the
`VM`. They now live in a `VMModule` (`vm_module.h`): the main script has
one (`VM::mainModule`, which survives from one REPL line to the next),
and each imported file gets its own, pre-filled with its own copy of the
standard library. That is what gives the isolation the language spec
promises: an imported file cannot see or change the importer's
variables, and `m.sqrt` works because `sqrt` is a global of `m`, exactly
as in the tree-walker, whose per-module `Interpreter` also registers the
whole standard library.

**A closure remembers its module.** `OP_GET_GLOBAL`, `OP_SET_GLOBAL` and
`OP_DEFINE_GLOBAL` use `currentFrame().closure->module->globals`, and
`OP_CLOSURE` copies the module from the enclosing closure. So a function
imported from `lib.mylang` keeps resolving names in `lib.mylang` when it
is called from anywhere, and a method of an imported class, called on an
instance made elsewhere, does too. The pointer is a raw `VMModule*`: every
module lives as long as the VM (the VM owns the main one, `moduleCache`
owns the rest), and a `shared_ptr` would form a cycle (module, its
globals, a closure, back to the module) that is never freed.

**Loading is a call, not a recursion.** The first time a path is imported,
`OP_IMPORT` resolves it, reads and compiles the file, builds a closure
for the file's top-level code and pushes an ordinary zero-argument call
frame for it. The `CallFrame` carries `importedModule`; when that frame
reaches `OP_RETURN`, the VM caches the module and pushes it (rather than
the nil the top-level code returns) as the value of the import. Nothing
calls `run()` recursively, so a long chain of imports does not use C++
stack (a chain of 300 files was tested).

**Resolution, caching, cycles:**
- A relative path resolves against the directory of the file the `import`
  is written in: the top-level script's directory (the current directory in
  the REPL) for the main file, passed in by `main.cpp` through
  `VM::setModuleBaseDir()`, or the folder of the imported file, taken from
  the `path` of the `VMModule` the running closure belongs to
  (`currentFrame().closure->module`). Going through the closure's module,
  not the module "being loaded", keeps this right for an `import` inside a
  function that another file calls. The tree-walker gets the same answer
  differently: the parser is given the file's directory and stamps it on
  every `ImportStmt` (`sourceDir`; empty for the main script, which uses the
  loader's base directory), because a module's functions run in the CALLER's
  interpreter and so cannot ask "which file am I in" at run time.
  `weakly_canonical` normalizes `.` and `..`,
  so `"lib.mylang"`, `"./lib.mylang"` and `"sub/../lib.mylang"` are one
  cache entry. Without a base directory `import` is a runtime error, as
  in the tree-walker.
- The cache (`moduleCache`) is filled when a file FINISHES loading, so a
  file that fails half way is not cached and is run again by a later
  import. A runtime error inside an imported file stops the program, in
  both engines (the tree-walker used to print it and carry on, with the
  half-run module cached; it now behaves like the VM, which is also what
  a circular import does).
- `currentlyLoading` holds the files whose top-level code is running; an
  import of one of them is "Circular import detected for 'path'.".
  `interpret()` clears the set, because a runtime error unwinds every
  frame and a REPL line after it must not see a file as still loading.

**Module values:** `m.name` is a lookup in the module's globals and is
live (it sees later changes the module makes to its own variables); a
missing name is "Undefined variable 'name'.", the tree-walker's message
for the same thing. Assigning through a module (`m.x = 1`, `m.x += 1`)
is "Only instances have fields.". A module prints as `<module>`, is
truthy, and is equal only to itself. `OP_IMPORT` takes a constant index,
so it is one of the instructions `OP_WIDE` can widen.

## Design note: wide constant operands (`OP_WIDE`)

A constant index used to be one operand byte, so a function could hold
256 distinct constants. Every instruction that names a pool entry
(`OP_CONSTANT`, `OP_DEFINE_GLOBAL`, `OP_GET_GLOBAL`, `OP_SET_GLOBAL`,
`OP_CLOSURE`, `OP_GET_PROPERTY`, `OP_SET_PROPERTY`, `OP_CLASS`,
`OP_METHOD`, `OP_GET_SUPER`) shares that one pool, so a separate "long"
opcode for each would have meant ten new opcodes. Instead there is one
prefix, `OP_WIDE`, that says "the NEXT instruction's constant index is
two bytes (big-endian), not one":

```
index <= 255:   OP_GET_GLOBAL  idx
index  > 255:   OP_WIDE  OP_GET_GLOBAL  hi lo
```

- **Compiler:** `emitConstantOp(op, index)` is the only place that
  emits a constant-taking instruction, and it picks the form. Small
  indexes (the common case) cost exactly what they did before.
  `makeConstant()` and `identifierConstant()` now return `size_t`.
- **VM:** `OP_WIDE` sets a flag, and `readConstant()` reads one or two
  bytes depending on it and clears it. The `OP_WIDE` case first checks
  that the next opcode is one of the ten above, so a stray prefix is a
  runtime error ("OP_WIDE before an instruction with no constant
  operand.") rather than a silently misread operand. `run()` clears
  the flag on entry.
- **OP_CLOSURE:** only its constant index is widened; the following
  (isLocal, index) byte-pairs are unchanged, because they are stack
  slots and upvalue indexes, not pool indexes.
- **Pool lookup:** with room for 65536 entries, the old linear scan in
  `Chunk::addConstant` would be quadratic, so equal strings and numbers
  are found through two hash maps (numbers by bit pattern, which keeps
  `0.0` and `-0.0` apart as before).

## Known limits

- **65536 distinct constants per function.** Numbers, strings and names
  live in the enclosing function's constant pool, and an equal number
  or string is stored ONCE and reused (`Chunk::addConstant`), so 300
  copies of `x = x + 1;` need three slots; only DISTINCT values count,
  and each function has its own pool. Going over the limit is an
  ordinary compile error, "Too many constants in one function."
  (reported once per function, with the line of the first constant that
  did not fit). The limit used to be 256 (one operand byte); see
  "Design note: wide constant operands". Array and map literals have
  their own, smaller limit of 65535 elements or entries, so a map
  literal is now bounded by that, or by the pool when its keys and
  values are all distinct (two slots per entry).
- **Jumps are 16-bit** (65535 bytes), as are array and map literal
  sizes.
- **Garbage is collected in batches, not instantly.** Reference
  counting frees ordinary garbage at once, but a cycle stays in memory
  until the next collection: at least 10,000 object allocations later,
  or more for a big heap (see "Design note: garbage collection"). A
  collection pauses the script for time linear in the number of heap
  objects.
- **A reference the collector cannot see survives.** Anything that
  holds a `shared_ptr` without reporting it from `traceChildren()` makes
  its target look externally referenced, so a cycle through it is never
  freed. No such reference exists today (bound natives used to be the
  one case, and report their receiver now); a new heap type or a native
  that stores a value must follow the rule in the design note.
- **Imported modules are never freed before the VM itself** (the cache
  keeps them), and each one carries its own copy of the standard
  library, a few dozen natives, which is a small fixed cost per
  imported file.
- **Very deep nesting overflows the C++ stack.** Printing, and
  eventually freeing, a nested array or map recurses once per level.
  Measured for arrays on an optimized build with an 8 MB stack: printing
  worked at 10,000 levels and crashed at 50,000; building and freeing
  worked at 100,000 and crashed at 400,000. Windows' default 1 MB stack
  allows roughly an eighth as much. The tree-walker has the same limit.

## Known differences from the tree-walker

For valid, deterministic programs the two engines print the same output;
the tests compare them line by line. What still differs:

- **Errors found at compile time instead of run time:** misuse of
  `this` or `super`, `class A < A`, and reading a local in its own
  initializer. The last is the one place the VM rejects a program the
  tree-walker accepts: in `{ var a = a; }` the tree-walker reads the
  OUTER `a`, while the VM reports "Cannot read a local variable in its
  own initializer.".
- **Compile-error reporting:** the VM prints "Compile error at ..."
  where the tree-walker prints "Error at ...", and the VM compiler has
  no panic mode, so one syntax error can be followed by several
  follow-on errors.
- **Errors the lexer reports** (an unknown escape sequence in a string, an
  unterminated string, a stray character, a number literal out of range such
  as `1e999`) stop the VM from running the
  program: `Lexer::hadError()` is checked by `Compiler::compile`, which then
  returns no function. The tree-walker prints the same message and runs the
  rest of the file anyway, as it does for any syntax error. (Before this, the
  VM ran programs that only had a stray character, such as `print 1;@`.)
- **A failed `class A < x {}` in the REPL** leaves `A` defined as an
  empty class in the VM (the class is defined before the superclass is
  checked); the tree-walker leaves it undefined.
- **Where the tree-walker crashes or has undefined behavior,** the VM
  behaves: NaN, infinite or enormous array indexes and slice bounds are range
  errors; `sort` checks the whole array first, so a failed sort leaves
  it untouched, and puts NaN last.
- **A syntax error in an imported file** is reported by the compiler (the
  same "Compile error at ..." lines) and then fails the import with
  "Could not compile imported file 'path'.", a runtime error at the
  `import` line.
- **`gc()` and `heapSize()` exist only in the VM.** A script that calls
  them fails in the tree-walker with "Undefined variable".
- **Limits the tree-walker does not have:** see "Known limits".

## How to run it

```bash
./mylang --vm script.mylang     # run a file through the VM
./mylang script.mylang a b      # arguments after the script go to args(); --vm must come first
./mylang --vm                    # VM REPL
./mylang script.mylang           # tree-walking interpreter (full language, default)
```

The two engines are completely independent. The VM now covers the whole
language, including imports; the only differences are the ones listed
under "Known differences from the tree-walker".

## Design note: line and stack trace of an error

`catch (e, info)` and the trace printed after an uncaught error (see "Line and
stack trace" in `language_spec.md`) are built from the same list of entries,
`TraceEntry {line, where}` innermost first, and formatted by one function,
`formatTrace` in `src/util/trace.h`, so the two engines cannot drift apart
(including the shortening of a long trace). The frame labels (`name()`, `<fn>`,
`module file`, `script`) come from the same header.

**VM.** Nothing new is recorded while the program runs. A frame's current line
is read from its own instruction pointer (`chunk.lines[ip - 1]`), except the
innermost frame, whose line is `pendingLine`, where the error was raised.
`runtimeError` only records an error and leaves the frames alone, so at the two
places that decide what happens to it the whole stack is still there:
`unwindToHandler` builds the info map BEFORE it pops the frames, and
`reportUncaughtError` prints the trace before it clears them. Frame 0 is the
script, a frame with `importedModule` set is an import, anything else is a
function call (natives have no frame). `OP_TRY` gained a flag byte after its
jump offset, 1 when the catch has a second variable, so `unwindToHandler` builds
the map only when it will be used; the compiler writes the flag after it has
parsed the catch clause (the clause comes after the try body, which is already
compiled). The VM reads the offset and works out the catch address before it
reads the flag byte, because the offset counts from the end of its own two
bytes and the flag byte lies inside what it jumps over.

**Tree-walker.** C++ unwinding would normally throw the frames away, so the
interpreter keeps its own stack (`src/interpreter/call_stack.h`): one process-wide
vector of `{label, callLine}`, shared by the main interpreter and the ones that
run imported files. `UserFunction::call` pushes a frame (`CallFrameScope`) and
pops it when the call ends normally or by `return`; when a `RuntimeError` passes
through, it calls `keep()` and the frame stays. Whoever finally handles the error
reads the whole stack (`currentTrace`) and then cuts it back: `visitTryStmt` to
the depth the `try` started at, `interpret` to empty. `callLine`, the line of the
call that made a frame, is the line of the call expression being dispatched
(`currentCallLine`, set around each call in `visitCallExpr` and restored after),
which also covers a callback that a native such as `sort` calls, since the
native's own call expression is still the current one. A frame's current line is
the `callLine` its callee recorded, so the list is built from the top down.
`ModuleLoader::load` pushes a frame for the imported file's top-level code, with
the line of the `import`. `visitCallExpr` now re-raises EVERY error that arrives
with line 0 (a native's) at the line of the call, not just `error(value)`, which
is what removed the old `[line 0]` difference between the engines.

## Design note: error kinds

`info["kind"]` (see "Error kinds" in `language_spec.md`) is a string chosen by
one function, `classifyError(message)` in `src/util/error_kind.h`, shared by both
engines. It looks only at the START of the message, through a table of prefixes
(an `Expected ` followed by a digit is `arity`, `Expected a...` is `type`, and so
on); the unknown is `"other"`. Errors raised by `error(value)` and `assert` are
never classified: both engines remember that the value was thrown (the
tree-walker's `RuntimeError::thrown`, the VM's `pendingUser`, set by `raiseError`
and cleared by `runtimeError`) and report `"user"`.

The alternative is to tag every error where it is raised, which is more exact
but means about 160 call sites in the two engines (92 in the tree-walker, 68 in
the VM), each of which could then give the two engines different kinds. A table
is one place to read and one place to keep in step. Its weakness is that a NEW
message with an unfamiliar start comes out as `"other"` until someone adds it,
which `test_error_kinds` is there to notice. When adding an error message, add
its beginning to the table. The classifier also never runs unless a handler
asked for the info map, so ordinary errors and `catch (e)` pay nothing.

## Design note: finally

`try { } catch (e) { } finally { }` has four ways to end (normally, by an error, by
`return`, by `break`/`continue`) and the `finally` block must run after each, then
let the original ending carry on. The two engines do it very differently.

**Tree-walker.** C++ already has the four endings: normal completion, a
`RuntimeError`, a `ReturnException` and the `loopSignal` flag. `visitTryStmt` runs
`runTryCatch` (the old body) and captures whichever happened: the error (with the
call-stack frames it passed through, saved and put back so its trace survives), the
return, or the flag, which is set aside so it cannot stop the finally block's own
statements. It then runs the finally block, and if that block ended normally
re-raises the saved ending. An error, `return` or `break` inside the finally
block simply escapes first, which is the "a finally can override" rule for free.

**VM.** The finally block is compiled ONCE, as a subroutine after the try and
catch code, entered with `OP_CALL_FINALLY` (push the return address as a number,
jump) and left with `OP_END_FINALLY` (pop it, jump back), like the JVM's old
`jsr`/`ret`. Every way out of the try calls it: falling off the end, and each
`break`, `continue` and `return` (via `Compiler::emitExit`, which for each try it
leaves discards that try's body locals, unregisters its handlers and emits the
call, innermost first, before the usual cleanup). Because the finally code runs
with the stack at one fixed height at every call site, its locals have ordinary
fixed slots, and a `finally` body never needs compiling twice. A try that has a
finally gets a scope of its own with three hidden locals, `" retval"`, `" error"`
and `" errinfo"`, declared before anything else:

- `return` parks its value in `" retval"` (the value is on top of the stack, where
  the cleanup would pop it); with two nested tries the value is handed from the
  inner one's slot to the outer one's after each finally.
- The catch-all handler (`OP_TRY` flag 2) is registered first, so it is the OUTER
  handler: a `catch` inside it gets the first chance, and an error from the catch
  body reaches it. When it catches an error, `unwindToHandler` builds the usual info
  map before popping frames and stores the error value and the map in the two hidden
  slots just below the handler's recorded stack height (no push), and execution
  continues at the finally call. After the block, `OP_RETHROW` reads the two slots
  and raises the error again: its message (so its kind), its line, its trace
  (`hasPendingTrace` makes `makeErrorInfo` and `reportUncaughtError` use the saved
  lines, since the frames are gone by now).
- `tryDepth` now counts every registered handler, the catch-all included, so a
  `break` pops exactly the handlers it leaves.

Code is only emitted differently for a `try` that has a `finally`. Since `break` and
`return` inside the try body are compiled before the compiler reaches the `catch` or
`finally` (it is single-pass over tokens), `scanTryShape` skips the try block's braces
first to see what follows. A `return` inside the finally block does not run the same
finally again: the entry is removed from `FunctionState::finallies` before the block is
compiled. A `break`, `return` or error inside the block abandons the return address
and the hidden slots, which are just locals the function's end discards.

## Design note: number printing

Both engines turn a number into text with ONE function,
`formatNumber(double)` in `src/util/number_format.h`; `stringifyValue`
(tree-walker, `value.cpp`) and `stringifyVMValue` (VM, `vm_stdlib.cpp`)
just call it. Everything that stringifies a value (print, `str()`, array
and map contents, "Undefined map key" messages) therefore agrees.

- **Digits.** `std::to_chars(..., std::chars_format::scientific)` with no
  precision gives the shortest digit string that parses back to the same
  double (MSVC 2019 16.4+, GCC 11+). The code splits that into the digits
  and a decimal exponent, then lays them out itself.
- **Layout (JavaScript's rule).** With `k` digits and the decimal point
  after the first `n`: `k <= n <= 21` is a whole number padded with zeros
  (`100`, 1e20 as `100000000000000000000`); `0 < n <= 21` puts the point
  inside the digits (`3.14`); `-6 < n <= 0` is `0.` plus zeros
  (`0.000001`); anything else is scientific with a signed exponent and no
  padding (`1e-7`, `2.5e-8`, `1e+21`).
- **Special values.** `-0` prints `0`, infinity `inf` / `-inf`, NaN `nan`
  (the same words as before).
- **Why not a fixed precision.** `%.15g` would print `0.1 + 0.2` as `0.3`
  but hide real differences between doubles, and `%.17g` prints `0.1` as
  `0.10000000000000001`. Shortest round-trip is exact and still prints the
  numbers people type as typed. The known surprise is `0.1 + 0.2`, which
  prints `0.30000000000000004` because that is the stored value.
- **Changed output.** Integers are unchanged. Non-integers lose the
  trailing zeros and gain their real digits; whole numbers of 9e18 and up
  used to print through `%f` (VM) or an out-of-range cast (tree-walker) and
  now print as above.

## Design note: default parameters

Both engines evaluate a default at call time, in the callee, and both give
the same arity range (`Callable::arity()` / `maxArity()` in the tree-walker,
`VMFunction::minArity` / `arity` in the VM). The parser stores one optional
expression per parameter (`FunctionStmt::defaults`, `nullptr` for a required
one); required parameters must come first.

- **Tree-walker.** `UserFunction::arity()` is the required count and
  `maxArity()` the parameter count, so the existing range check in the call
  expression and in `array_callbacks.h` needs no change (`LoxClass` forwards
  both from `init()`). `UserFunction::run` binds the passed arguments, and for
  each missing one evaluates its default with the new `Interpreter::evaluateIn`
  in the call's own scope, which already holds the parameters bound so far.
- **VM.** `VM::call` accepts `minArity..arity` arguments and pads the missing
  ones with `nil` so every parameter has its stack slot, and it records how many
  were really passed in `CallFrame::argCount`. For each parameter with a default
  the compiler emits, at the start of the function body:
  `OP_JUMP_IF_ARG i, skip` / default expression / `OP_SET_LOCAL i+1` /
  `OP_POP` / `skip:`. A passed argument jumps over the code; a missing one
  runs it and overwrites the placeholder. Nothing is added to the value type,
  so there is no "missing" value that could leak out of a function, and the
  collector needs no change.
- **Scope of a default.** It is compiled (VM) or evaluated (tree-walker)
  before its own parameter exists, so it sees the parameters before it and
  nothing at or after it; `def f(a = a)` reads an outer `a`. The two engines
  resolve this the same way.
- **Cost.** A function with no defaults compiles to exactly the same code as
  before, and its call does one extra comparison (`argCount < minArity`) and
  no padding. Only a call that leaves arguments out pays for the prologue.
- **Why not a `nil` sentinel.** Desugaring `b = 2` into `if (b == nil) b = 2`
  in the parser would be simpler but would make an explicit `nil` argument
  trigger the default, and it would still need a separate arity range.

## Design note: switch

`switch (x) { case a, b: ... default: ... }` has no fall-through, so a
clause is "match, run its body, leave", and `break` is only an early exit.

- **Parser / tree-walker.** `SwitchStmt` holds the subject and a list of
  `SwitchClause` (values, body, `isDefault`). `Interpreter::visitSwitchStmt`
  evaluates the subject once, walks the clauses in order comparing with
  `isEqual` (each value evaluated only when reached), falls back to the
  `default` clause, and runs the chosen body with `executeBlock` in a fresh
  scope. `break` reuses the loop signal: the switch clears `BREAK` after its
  body and leaves `CONTINUE` set for the enclosing loop. The parser keeps a
  `switchDepth` next to `loopDepth` (both reset at a function boundary):
  `break` is legal when either is nonzero, `continue` only with a loop.
- **VM.** The subject stays on the stack as a hidden local (`" subject"`, a
  name no program can write) in its own scope. Per value the compiler emits
  `OP_GET_LOCAL subject`, the value, `OP_EQUAL`, `OP_JUMP_IF_FALSE`; a match
  pops the result and jumps to the clause body, a miss pops it and tries the
  next value, and when every value missed the body is jumped over. Each body
  ends with a jump to the end of the switch. No new opcode was needed.
- **`break` and `continue` in the VM.** The switch pushes a `LoopInfo` with
  `isSwitch = true` and the scope depth of its subject. `break` takes the
  innermost entry, so it pops the clause's locals (and leaves any `try`,
  running a `finally`) and jumps to the end of the switch, where the subject
  is popped. `continue` skips switch entries and targets the innermost real
  loop, which pops the subject too.
- **Why `default` must be last.** The VM emits the clause bodies in source
  order, with each failed clause skipping to the next; a `default` in the
  middle would need a second pass or a jump table. Last is also how nearly
  everyone writes it.
- **New reserved words.** `switch`, `case` and `default` are keywords now, so
  a program that used one of them as a variable or function name no longer
  parses.

## Design note: `return` outside a function

A top-level `return` is a syntax error in both frontends:
`Can't return from top-level code.` The parser keeps a `functionDepth`
(raised in `functionRest`, so functions, methods and function expressions all
count) and the compiler checks `FunctionType::SCRIPT`.

- **Why it matters.** The tree-walker implements `return` by throwing
  `ReturnException`, which only `UserFunction::run` catches. A `return`
  executed outside any function escaped to `main` and aborted the process
  (exit 134). The VM instead treated it as the end of the script, so the two
  engines disagreed. A syntax error inside a class body could also leave a
  `return` outside its method (error recovery skips to the next statement), and
  because the tree-walker runs the rest of a file after a syntax error, that
  crashed too.
- **Recovery.** The parser reports the error without throwing and returns an
  empty block in place of the statement, as it does for a stray `break`, so a
  surrounding `if` or loop body is never null and the rest of the file is not
  skipped. The compiler still compiles the returned expression (and pops it) so
  one mistake gives one error.
- **Scripts that ended early with `return`** now need `exit()`.

## Design note: rest parameters

`def f(a, b = 2, ...rest)`: the last parameter, marked with the new `...`
token (`ELLIPSIS`, lexed as three dots; a single `.` is still `DOT`), receives
an array of the extra arguments. It has no default and must come last.

- **Parser / tree-walker.** `FunctionStmt` gets `hasRest`; the rest parameter
  is the last entry of `params` (with a `nullptr` default). `fixedCount()` is
  every parameter but the rest one, and `requiredCount()` counts only the fixed
  ones, so `arity()` is the required count and `maxArity()` is the new
  `kUnlimitedArity` (`1 << 30`, in `callable.h`) when there is a rest parameter.
  The existing range checks in the call expression and `array_callbacks.h`
  needed no change. `UserFunction::run` binds the fixed parameters (defaults
  as before), then builds a new `ArrayObject` from `arguments[fixed..]`.
- **Error message.** With no upper limit, `arityMessage` says
  `Expected at least N arguments but got M.` (both engines; the VM has its own
  copy in `vm.cpp`).
- **VM.** `VMFunction::hasRest` is set by the compiler; `arity` still counts
  only the fixed parameters, and the rest array is one more local declared right
  after them (slot `arity + 1`). `VM::call` moves the top `argCount - arity`
  stack values into a new `VMArray` and erases their slots (the same move
  `OP_ARRAY` does), then pushes the array, so the callee sees exactly
  `arity + 1` argument slots; with no extras it pushes an empty array, after the
  usual nil padding for omitted default parameters. `CallFrame::argCount` is
  clamped to `arity` in that case, so `OP_JUMP_IF_ARG` for the defaults is
  unaffected. No new opcode.
- **Not done (here).** A spread call `f(...items)` was added afterwards; see
  "Design note: spread calls".

## Design note: static methods

`static name(params) { ... }` inside a class body defines a method that is read
off the CLASS (`Name.method`), not off an instance. `static` is a new reserved
word (`STATIC`).

- **Parser / tree-walker.** `ClassStmt::staticMethods` is a second list next to
  `methods`. `LoxClass` keeps a second map and `findStaticMethod`, which walks
  the superclass chain like `findMethod`, so subclasses inherit and can
  override. `visitClassStmt` wraps each one in a `UserFunction` with the same
  closure the instance methods get but no `bind`, so there is never a `this`.
  `visitGetExpr` now accepts a class on the left of `.`: it returns the static
  method as a plain callable value, or `Undefined static method 'x'.`
  `LoxInstance::get` says `Can't access static method 'x' through an
  instance; use Name.x.` when the name exists only as a static method.
- **`this` / `super` in a static method.** The parser keeps `staticDepth`
  (1 while parsing a static body, including nested functions; reset to 0 for a
  class declared inside one) and reports `Can't use 'this' in a static
  method.` / `... 'super' ...`; the compiler does the same with an
  `inStaticMethod` flag. Without that check `this` would be a late "Undefined
  variable" at run time in the tree-walker, and in the VM a stray global lookup.
- **VM.** `VMClass::staticMethods` and `findStaticMethod`, traced and dropped by
  the cycle collector next to `methods`. The compiler compiles a static method
  as an ordinary `FunctionType::FUNCTION` (slot 0 is the callee, not `this`)
  and emits the new `OP_STATIC_METHOD` (stack `[.. class closure]`, like
  `OP_METHOD`; it is also in `OP_WIDE`'s list of constant-operand instructions).
  `OP_GET_PROPERTY` on a class pushes the closure itself, so `OP_CALL` runs it
  with no receiver, and a stored `var f = Name.method` works.
- **Changed message.** `Only instances, arrays, maps, and modules have
  properties.` now reads `Only instances, classes, arrays, maps, and modules
  have properties.` in both engines.
- **Not done.** `super.method()` reaching a parent's static method. (Static fields and setters came later; see
  "Do-while, setters, static fields".)

## Design note: spread calls

`f(a, ...xs, b)` passes the elements of the array `xs` as separate arguments.
The `ELLIPSIS` token from rest parameters is reused, so there is no lexer
change. Only arrays can be spread; anything else is the runtime error `Can only
spread arrays.` in both engines.

- **Parser / tree-walker.** `Call` keeps `arguments` as before and gains two
  parallel vectors, `isSpread` and `spreadEnd`, which are filled only when some
  argument is a spread (an ordinary call leaves both empty, so nothing else
  about it changes). `spreadEnd[i]` is the last token of the i-th spread
  expression and gives the error its line. `visitCallExpr` evaluates the
  callee, then the arguments in order; a spread argument must evaluate to an
  `ArrayObject`, whose elements are copied into the argument vector right then.
  The arity check and the call run on that final vector, exactly as before.
  `ASTPrinter` prints a spread argument as `...expr`.
- **VM compiler.** `argumentList(bool& hasSpread)`: plain arguments compile as
  before until the first `...`. At that point the arguments already on the
  stack are gathered with `OP_ARRAY` (a count of 0 is fine), and from then on
  every argument is added to that array: `OP_ARRAY_APPEND` after a plain one,
  `OP_ARRAY_EXTEND` after a spread one. `Compiler::call` then emits
  `OP_CALL_SPREAD` instead of `OP_CALL`. A call without a spread compiles
  byte for byte as before, so there is no cost for ordinary calls.
- **VM.** `OP_ARRAY_APPEND` / `OP_ARRAY_EXTEND` work on the array just below the
  top of the stack and leave it there (`OP_ARRAY_EXTEND` raises `Can only
  spread arrays.`, and is emitted right after the spread expression, so the
  error is reported on that expression's last line, as the tree-walker does).
  `OP_CALL_SPREAD` pops the gathered array, pushes its elements as the
  arguments and goes on exactly as `OP_CALL` does (collect check, then
  `callValue`), with the real count as `argCount`, which is an `int` all the
  way down, so more than 255 arguments at run time are fine. The elements are
  pushed before the collector may run, so the temporary array (referenced only
  from a local `shared_ptr` by then) is never needed afterwards.
- **Limits.** The 255 limit stays a limit on argument *expressions* (the parser
  and the compiler both count a spread as one), so it is a syntax error with or
  without a spread; the number of values an array contributes is unlimited.
- **Order of errors.** Callee first, then each argument and spread in order
  (a non-array spread fails right there, before later arguments run), then
  `Can only call functions.`, then the arity check. Both engines agree.
- **Not done.** Spread in array literals (`[...a, ...b]`) and map literals,
  and spreading strings or maps.

## Design note: getters

`get name() { body }` inside a class makes `obj.name` run the body with `this` bound and
evaluate to its result. `get` is a contextual word: it starts a getter only when it is
directly followed by an identifier, so a method called `get(...)` and a variable called
`get` are unchanged (no new reserved word, no lexer change).

- **Representation.** A getter is stored in the same method table as the methods, so the
  superclass-chain lookup (`findMethod`) already gives "nearest wins", including a getter
  replaced by a method and vice versa, with no second table. What marks it is a flag on
  the function: `FunctionStmt::isGetter` (set by the parser) for the tree-walker,
  `VMFunction::isGetter` for the VM. The VM needs no new opcode: the compiler sets
  `nextFunctionIsGetter` just before `functionBody`, which copies it into the new
  `VMFunction` and clears it at once, so a function nested inside the getter is not
  flagged. The getter is then attached with the ordinary `OP_METHOD`.
- **Reading, tree-walker.** `LoxInstance::get` now takes the `Interpreter`. After the field
  lookup it finds the method, binds it, and if `isGetter()` calls the bound function with
  no arguments and returns the result instead of the bound function. `visitSuperExpr` does
  the same for `super.name`. The compound-assignment path goes through `get`, so it reads
  the getter and then fails on the write.
- **Reading, VM.** In `OP_GET_PROPERTY` (and `OP_GET_SUPER`), when the method found is a
  getter, the instance is pushed back and `call(method, 0)` is made. The instance is then
  exactly where a method's `this` lives (the callee slot), and `OP_RETURN` replaces that
  slot with the result, so the instruction's net effect is the same as for a field: one
  object popped, one value pushed. Fields are still looked up first, as before.
- **Writing.** Both engines refuse to create a field whose name is a getter on the class
  chain: `Can't assign to getter 'x'.` The check runs only when the field does not exist yet
  (an existing field is overwritten with no class lookup), so ordinary field assignment pays
  nothing. A getter's name can never become a field, so this is enough.
- **Parser / compiler checks, same messages and tokens in both:** a getter with a parameter
  (reported at the name), a static getter (at `get`), a getter named `init` (at the name),
  and a getter and a method of one name in one class (at the second name; repeating a
  getter, or a method, is still allowed and the later one wins). Both engines recover and
  keep going, as for the other class errors. On a malformed getter the VM may print more
  follow-on errors than the tree-walker, as it does elsewhere.
- **Static access.** `Name.x` for an instance getter is `Undefined static method 'x'.`
  (getters are instance-only), and an instance read of a static method is unchanged.
- **Unbounded recursion** (a getter that reads itself, or any function that calls itself
  forever) used to crash the tree-walker and exhaust the VM's memory; see "Design note:
  call depth limit".
- **Not done.** Setters (`set x(v) { }`), static getters, and getters on arrays/maps/modules.

## Design note: call depth limit

Runaway recursion is now the catchable runtime error `Stack overflow: more than 1000 nested
calls.` in both engines (before: a segfault of the tree-walker's C++ stack, and the VM
growing its stack until the OS killed it).

- **One constant, one message.** `src/util/call_limit.h` has `kMaxCallDepth` (1000, from
  `MYLANG_MAX_CALL_DEPTH`, which a build can override with `-D` for testing) and
  `stackOverflowMessage()`. Both engines use them, so the limit and the text can't drift.
- **What is counted, the same in both.** The user-function calls and imported-file top-level
  frames that are active, not the main script: the tree-walker's `callStack().size()` and the
  VM's `frames.size() - 1` are that same number. Natives are not frames, so a callback
  from `sort`/`map` adds one for the callback only.
- **Tree-walker.** `UserFunction::call` checks `callStack().size() >= kMaxCallDepth` first,
  before its `CallFrameScope` pushes a frame, and throws a `RuntimeError` on the line of
  the call being dispatched (`currentCallLine()`; for a getter that is the line of the
  last call expression, as for its trace frame). Every user-function call goes through
  `call`, including methods, getters, `init` and callbacks. Nothing needs undoing:
  the error is thrown before any state changes, and the existing trace/`try` code
  already cuts `callStack()` back.
- **VM.** `VM::call` checks `frames.size() - 1 >= kMaxCallDepth` after the arity check (so a
  wrong argument count is still reported first, as in the tree-walker) and before it
  touches the stack, via `runtimeError`, which an enclosing `try` handles as usual.
- **Why 1000, and the stack.** The limit has to be reached before the real C++ stack runs
  out in the tree-walker. Measured with an unoptimized g++ build (the worst case for frame
  size) and no limit: about 1.6 KB of stack per nested call, so a 1 MB stack failed at
  roughly 650 calls (and about 220 when every level also evaluates a deeply nested
  expression), while 8 MB reached about 5300 (1800 with the nested expressions; about 2000
  levels, i.e. 4000 calls, through a `sort` callback; the VM about the same through
  callbacks, since a callback re-enters `run()`). So 1000 is comfortable on the 8 MB that
  Linux and macOS give, but not on Windows' default 1 MB. `CMakeLists.txt` therefore asks for
  a 32 MB stack when building with MSVC (`/STACK`) or MinGW (`--stack`): address space is
  reserved, not committed. If the limit is ever raised, measure again.
- **Unwinding on Windows (found by running it there).** The first version of the limit passed everywhere
  except Windows, where an initializer recursing to the limit died with the stack-overflow exit code
  (-1073741571) after the descent had succeeded. The cause is how MSVC runs `catch` blocks: on
  top of the stack that threw, which is only popped when the block ends. The tree-walker had a
  `catch ... throw;` at every call level (`visitCallExpr`, `UserFunction::call`, and `executeBlock`
  for every block), so the error's unwinding nested one handler per level and used far more stack
  than the descent did (an initializer has the most blocks per level, so it failed first). g++ and
  clang unwind first and then run the handler, so nothing of this shows there. The fix is to have
  no catch-and-rethrow per level:
  - `CallFrameScope` decides in its destructor whether to pop its frame, by comparing
    `std::uncaught_exceptions()` with the count at its construction (an exception passing
    through means keep the frame for the trace). That replaces `keep()` and the catch in
    `UserFunction::call` and the module loader.
  - `executeBlock` and `evaluateIn` restore the scope with an `EnvironmentRestorer` destructor.
  - `visitCallExpr` keeps its catch (which gives a built-in's line-0 error the line of the call) only
    for built-ins, via the new `Callable::isNative()`; user code's errors always have a real line.
    A built-in that calls back into the language still adds one handler per level of that
    recursion, which is far rarer than plain recursion.
  The `try` statement's own handlers are fine: they only copy the error and rethrow it from
  ordinary code after the catch block has ended.
- **Getter read lines.** Found in passing: the tree-walker recorded no call line for a getter
  read (`obj.name` is not a call expression), so its trace showed `[line 0] in script`. The three
  places that run a getter now set a `CallLineScope` with the line of the property, as the VM
  already reported; traces for getters, `super` getters and getter overflows now match.
- **Safety net.** The count alone can't promise the C++ stack lasts, because that depends on the
  platform, the build type (a Debug build has far bigger frames) and the stack size the
  program got. So `UserFunction::call` also asks `nativeStackNearlyExhausted()`
  (`src/util/stack_guard.h`, with `stack_guard.cpp`, the first `.cpp` added since the project began, so it is in `CMakeLists.txt`; it is the only file that includes `<windows.h>`, whose macros such as `TRUE`, `IN` and `ERROR` collide with the token names): one address comparison against the thread's stack limits (Windows:
  `GetCurrentThreadStackLimits`; POSIX: `getrlimit(RLIMIT_STACK)`, with the top taken as the
  address at the first call; unknown or unlimited: never fires). With less than 256 KB left
  it throws the same error with the text `Stack overflow: out of stack space after N nested
  calls.` Checked here by running under `ulimit -s 1024` and `256`: clean catchable errors
  instead of a segfault, and with 8 MB the output is unchanged. The VM has no equivalent
  (its call frames are on the heap), so this message can only come from the tree-walker.
- **Error kind.** `Stack overflow` is classified `"limit"` in `error_kind.h` (a new kind). The
  same edit classifies `Can only spread arrays.` as `"type"`, which spread calls had left
  as `"other"`.
- **Not covered.** Only user-function calls are counted. Other recursion on the C++ stack is
  still unbounded: a very deeply nested expression or block in the source (the parser and
  the evaluator recurse), and printing, comparing or hashing a structure that contains
  itself.

## Design note: range, ord, chr, time

Four small built-ins. `type()` already gives a value's type name, so no `typeof` was added.

- **One implementation.** The logic is in `src/util/basics.h` (`buildRange`, `decodeOneCodePoint`,
  `codePointFromNumber`, `encodeCodePoint`, `wallClockSeconds`, and the two error texts), and each
  engine's built-in is a wrapper that checks argument types and calls it: `range` in `array_lib.cpp`
  / `registerRange` in `vm_stdlib.cpp`, `ord`/`chr` next to `split`/`join` in the string libraries,
  `time` next to `clock`. The messages and results are therefore identical by construction, and the
  one test runs on both.
- **`range` takes 1 to 3 arguments** (`arity` 1, `maxArity` 3 in both engines, so a wrong count is the
  usual `Expected 1 to 3 arguments but got N.`). It returns a real array, eagerly. Each element is
  `start + i * step` (so `range(0, 1, 0.1)` has 10 elements; summing would overshoot to 11 because
  the sum reaches 0.9999999999999999). It stops at the first element that reaches `stop`, in the
  direction of the step. It is capped at `kMaxRangeLength` (10,000,000) with a check against
  `(stop - start) / step` before anything is allocated, so a typo like `range(1e9)` is a clean
  error rather than the process running out of memory. The cap is an error of kind `"limit"`.
- **`ord` / `chr` work on code points, not bytes.** Strings are byte strings that hold UTF-8, so
  `chr(233)` is the same two-byte string as the literal `"é"`, and `ord("€")` is 8364. The decoder
  is strict (rejects overlong forms, surrogates, values above U+10FFFF, truncated or extra bytes), which
  makes `ord(chr(n)) == n` hold for every `n` that `chr` accepts and `chr(ord(s)) == s` for every `s`
  that `ord` accepts. Choosing bytes instead (`chr(233)` a lone 0xE9) would have kept `ord(s[i])` working on
  non-ASCII text but produced invalid UTF-8 on output; `s[i]` still reads single bytes as before.
- **`time()`** is the wall clock (`std::chrono::system_clock`) in seconds since the Unix epoch, as a
  double (sub-microsecond digits are beyond a double's precision at that size, which is fine).
  `clock()` stays CPU time. It is the first built-in whose result can't be pinned in a test, so the test
  only checks properties (a number, after 2020, not going backwards, and unlike `clock()`).
- **Error kinds.** The new messages are classified in `error_kind.h`: `ord() argument`, `chr() argument`,
  `range() arguments` and `range() step` are `"value"`, `range() would create` is `"limit"`. A
  non-number or non-string argument keeps the existing `Expected a number argument.` /
  `Expected a string argument.` (`"type"`).
- **Not done.** `typeof` (use `type`), a lazy `range` for for-in loops (it would need an iterator
  protocol), `sleep`, date formatting, and an `ord`/`chr` for single bytes.

## throw and error classes

- **`throw value;`** is `ThrowStmt` in the tree-walker (`makeThrownError`, the same path as `error(value)`) and `OP_THROW`
  in the VM (`raiseError(pop())`). Both use the line of the `throw` keyword.
- **The classes are mylang source.** `util/error_classes.h` holds a prelude (`Error` with `init(message = "")`, and nine
  subclasses) that each engine runs when it starts (about 2 ms), then looks the classes up once by name
  (`Interpreter::errorClasses`, `VM::errorClasses`). Error objects print as `Name: message` through the prelude's `Error.toString()` (see "toString protocol"). A typed catch compares against the
  remembered classes, not the global variables of the same name, which a program may reassign. An imported file's
  interpreter (`Interpreter(const Interpreter*)`) / module globals (VM) share the importer's classes.
- **Tree-walker.** `TryStmt` holds a `std::vector<CatchClause>`. `runTryCatch` only copies the error inside its `catch`
  block (the MSVC rule: no work and no rethrow there) and does everything after it: cut the call stack (keeping the frames),
  find the first matching clause, run its body under an `EnvironmentRestorer`. With no match the frames are put back and
  the copy is thrown again, trace intact.
- **VM.** A try with one untyped catch compiles as before. With several clauses or a typed one (`scanTryShape` counts the
  `catch` tokens and looks for a `:` before each `{`), `OP_TRY`'s flag is 1 (the handler pushes the error value and the info
  map) and `Compiler::catchClauses()` keeps those two as hidden locals. A typed clause pushes copies of both and the class
  expression, runs `OP_CATCH_MATCH` (pops all three, pushes the value to bind, or nil) and `OP_JUMP_IF_FALSE`; a matched
  clause's value becomes its catch variable. After the last clause, `OP_RETHROW` (only when it was typed) raises the error
  again from the hidden locals, with its first trace. `OP_CATCH_MATCH` is emitted with the line of the `catch` keyword so
  `A catch type must be a class.` has the tree-walker's line.
- **Kinds.** `A catch type must be` is `"type"` in `error_kind.h`.
- **Not done.** Several classes in one clause, `line`/`trace` fields on error objects, `assert` failures as `Error` objects (still `"user"` strings).


## String interpolation

- **It is done entirely in the lexer** (`Lexer::string_`, `Lexer::scanInterpolation`), so the parser, the compiler, the tree-walker
  and the VM did not change: `"a ${x} b"` becomes the tokens of `("a " + $str(x) + " b")`. A string without `${` is still one
  `STRING` token. The tokens of the expression keep their own lines, so errors in it point at the right line in both engines.
- **`$str`** is a second global name for the built-in `str` (defined next to it in `string_lib.cpp` and `vm_stdlib.cpp`). The
  lexer never produces `$` in an identifier from user text, so a program cannot shadow or reassign it: `var str = 5;` does not
  break interpolation. Every module gets its own copy with the rest of the stdlib.
- **Finding the end.** `scanInterpolation` runs the ordinary `scanToken()` until a `}` at brace depth 0. A string inside is scanned
  by `string_` itself (recursively), so a `}` in it is invisible here; braces of map literals and function bodies are counted.
  The closing brace token is dropped. Nesting is limited to 50 (`interpolationDepth`) so hostile input cannot exhaust the C++ stack.
- **Edge cases.** Empty literal pieces are left out; a `"${}"` is reported and dropped; if every piece is dropped the result is
  `("")`. `\$` is a new escape for a literal `$`, which makes `\${` a literal `${`.
- **Known rough edges.** An unterminated `${` makes the lexer read on through the rest of the file (any later `"` opens a nested
  string), so the follow-on errors can be noisy; the test pins only the clean case. Syntax errors that fall inside the expression
  mention the generated tokens (`'('`) rather than the original text.
- **Not done.** Format specifiers (`${x:.2f}`), and a non-allocating concatenation for long interpolations.


## Negative indices, slices and `**`

- **Shared position rules.** `util/indexing.h` holds `resolveIndex` (a position for `a[i]` and `s[i]`: truncate toward zero, a
  negative one counts from the end, NaN/infinity/out of range are false) and `resolveSliceBound` (the same, then clamped into
  `0..size`, false only for NaN). Both engines call them; they replace the tree-walker's `toStringIndex` and the VM's
  `toArrayIndex`, and the tree-walker's old `static_cast<int>(double)` for arrays, which was undefined for NaN and huge values.
  Existing behavior is kept (`-0.5` is position 0); the only change is that `-size .. -1` are now valid.
- **`Slice`** is a new expression node (`object`, `bracket`, optional `start`/`end`), parsed in `Parser::call()` where `[` is
  handled: no expression when the bracket starts with `:`, and a `:` after the first expression makes it a slice. A ternary
  inside the brackets is consumed whole by `expression()`, so a `:` seen afterwards is the slice's. It is not an assignment
  target; the existing "Invalid assignment target." / "Invalid compound assignment target." errors fire.
- **`OP_SLICE flags`** (one operand byte: bit 0 start pushed, bit 1 end pushed; an omitted bound pushes nothing) pops the bounds
  and the object and pushes a new `VMArray`/string. The tree-walker evaluates object, start, end, then checks the object's
  type, then the start, then the end, and the VM checks in the same order after the same evaluation order. The error line is
  the line of `]` in the VM (like `OP_GET_INDEX`) and of `[` in the tree-walker, the same small difference the index errors
  already have for expressions that span lines.
- **`**`** is two tokens (`STAR_STAR`, `STAR_STAR_EQUAL`), `Parser::power()` between `unary()` and `call()`, and in the VM
  `Precedence::POWER` between `UNARY` and `CALL` with `Compiler::power` compiling the exponent at `UNARY` level (a unary minus
  allowed there, and right-associativity because `**` outranks `UNARY`). `OP_POWER` and `applyArithmeticOp` both call `std::pow`,
  so `a ** b` and `pow(a, b)` agree, including `0 ** -1` (infinity: unlike `/`, there is no zero check, as for `pow`).
- **`//` is not an operator** because it starts a line comment in this language; floor division is `floor(a / b)`.
- **Not done.** Slice steps (`a[::2]`), assigning to a slice, bitwise operators, slices of maps.


## JSON, getenv and Set

- **JSON is written once** in `util/json.h`, as a parser and a writer over a plain tree (`JsonValue`: null, bool, number, string,
  array, object with its member names in a parallel vector). `jsonParse` / `jsonStringify` in each engine (`io_lib.cpp`,
  `vm_stdlib.cpp`) are thin: parse into the tree and convert it to that engine's arrays/maps/strings (`fromJson` /
  `vmFromJson`), or convert the engine's value into the tree (`toJson` / `vmToJson`) and write it. So both engines accept exactly
  the same texts and give the same messages. No `.cpp` was added, so `CMakeLists.txt` did not change.
- **Strictness.** RFC 8259 and nothing more. Errors carry the line and column of the byte where parsing stopped, and the message
  starts `Invalid JSON` (kind `"value"`, see `error_kind.h`). The parser recurses once per level of nesting and refuses more than
  `kMaxJsonDepth` (200); both converters use the same limit, so a deep value can't overflow the C++ stack on either side. A cycle is
  found with the list of arrays/maps currently being converted (`path`), so a shared but acyclic array is fine.
- **Output choices.** Compact by default, `indent` 1..10 spaces for pretty output. Members come out in the map's own key order
  (deterministic). A number or boolean map key becomes its text, and two keys that become the same text are an error rather than
  a silently duplicated member. `-0` is written `0`. Strings are escaped minimally; non-ASCII bytes are written as they are, and
  invalid UTF-8 in a script string is not checked (strings are byte strings everywhere in the language).
- **`getenv`** is `readEnvironmentVariable` in `util/basics.h` (`_dupenv_s` on MSVC, `std::getenv` elsewhere), returning nil when
  the variable is not set.
- **`Set` is a class in the prelude** (`util/error_classes.h`, which now lists `kPreludeClassNames`: the error classes, then `Set`),
  not a new value type. It keeps its elements as the keys of a map in the field `items`, so key rules, ordering and errors come
  from maps for free, and nothing in either engine's value representation, GC or equality changed. Its methods only use
  *method-call syntax* on that map and on arrays (`this.items.hasKey(x)`), never a global function, so a program that has its own
  variable called `keys` or `remove` cannot break it. Printing is the prelude's `Set.toString()` (`Name{a, b}` from `items`), with nothing special-cased in the engines.
  Imports share the importer's classes exactly as they share the error classes (the loop over `kPreludeClassNames`).
- **Known limits.** A set is not iterable (`for (x in set.values())`), `==` compares identity (`equals()` compares contents),
  there is no `toString` method on `Set` itself (see "toString protocol" for user classes), and the error for an unusable element is the map's
  (`Map keys must be strings, numbers or booleans.`). Startup grew by well under a millisecond for the extra prelude class.


## toString protocol

- **Rule.** An instance prints as what its class's `toString()` method returns (found with `findMethod`, so inherited; getters and
  fields are ignored). A class without one prints `<instance of Name>`. `Error` and `Set` have a `toString()` of their own in the prelude (`error_classes.h`),
  so the `isErrorBase` / `isSetBase` special cases are gone; `Error.toString` uses only `$className`, interpolation and a typed
  `catch (e: NameError)` (a subclass whose `init` never set `message` prints just its name), so a program's own `className`, `str`
  or `NameError` variable can't break it. `$className` is a hidden alias of the `className` builtin, like `$str`: the prelude is
  lexed with `Lexer::allowInternalNames()` (and `Compiler::compile(source, true)`), which lets `$name` be an identifier; programs never are.
- **Tree-walker.** `stringifyValue` is a free function, so it finds an interpreter through `Interpreter::active()` (set by RAII in
  `run()` and `interpret()`; any interpreter will do, a function runs in its own closure's scope). `LoxInstance::toString()` binds
  and calls the method; `defaultString(runMethods)` is the old built-in text. `stringifyValuePlain` never runs user code: it builds
  the message stored in a `RuntimeError` by `makeThrownError`, which call sites re-make on the way out (a user call there would run
  once per level). `Interpreter::interpret` prints a thrown instance through the full conversion after copying the error out of its
  `catch` (the MSVC rule), falling back to the plain text if that fails. `PrintStmt` now has the `print` token: errors raised by
  the protocol have line 0 (like a native's) and the call site gives them its line; `print` does it itself, and sets `CallLineScope`
  so a trace line for `toString` names the `print`. Header change: rebuild everything.
- **VM.** `toStringVMValue(value, out, error)` runs the method with `VM::callFunction` on a `VMBoundMethod`; false means an error is
  pending (`error` empty) or `error` holds a message for the caller to raise. `OP_PRINT`, `str`/`$str` and `join` use it;
  `stringifyVMValue` stays plain. `reportUncaughtError` reads the line, trace and value first, sets the error aside, runs
  `toString`, drops any error of its own. Arrays and maps are copied/snapshotted while printing, since the method may change them.
- **Stack.** Each `toString` called from a native nests another `run()` on the C++ stack, so `callFunction` now checks
  `nativeStackNearlyExhausted()` (the tree-walker's guard) and fails with `Stack overflow: out of stack space ...`. The call depth
  limit still normally fires first (both engines: `LimitError`).
- Tests: `tostring`, `tostring_errors`, `err_tostring_not_string`, `err_tostring_in_function`, `err_throw_tostring`.
- **`+`.** `string + instance` (either order, also `+=`) joins the instance's `toString()` text when the class has one
  (`LoxInstance::hasToString` / `hasToStringMethod`); the tree-walker's `applyArithmeticOp` and the VM's `OP_ADD` both do it, and
  an error from the method gets the operator's line. Everything else keeps the old error. Test: `tostring_plus`.


## Do-while, setters, static fields, argument grammar

- **do-while.** Token `DO`. The parser reuses `WhileStmt` with `runBodyFirst` (the tree-walker's `visitWhileStmt` has a `do { } while`
  branch; `continue` falls through to the condition). The compiler's `doWhileStatement` emits the body, then the condition and an
  `OP_JUMP_IF_FALSE` / `OP_LOOP` back to the body start. `continue` can't jump back to a known place, so `LoopInfo` has
  `forwardContinue` / `continueJumps`: those forward jumps are patched to land on the condition. `break` is patched after the loop
  exactly as for `while`.
- **Setters.** `set name(v) { }` (soft keyword, like `get`). `FunctionStmt::isSetter`; `ClassStmt::setters`; `LoxClass::setters` /
  `findSetter`, `VMClass::setters` / `findSetter` (new opcode `OP_SETTER`, the setter table is traced by the GC). `obj.name = v` (and
  `+=`, `++`) checks for a setter before looking at fields: `LoxInstance::set(name, value, interpreter)` calls it; the VM's
  `OP_SET_PROPERTY` runs it with `callFunction` and pushes the assigned value (the setter's return value is dropped). A setter lives
  in its own table so it can share a name with a getter; sharing one with a method is a syntax error.
- **Static fields.** `static name = expr;` / `static name;`. `ClassStmt::staticFields`, `LoxClass::staticFields` /
  `findStaticFieldOwner`, `VMClass::staticFields` (new opcode `OP_STATIC_FIELD`, values traced by the GC). Reads and writes go to
  the class in the chain that declared the field. `Name.x` reads a field before a static method; the not-found message is still
  `Undefined static method 'x'.`. `OP_CHECK_FIELDS` now accepts a class, and `OP_SET_PROPERTY` on a class assigns a declared field or
  is `Undefined static field 'x'.`. The VM compiler's single pass would run an initializer before methods written later in the body, so
  the class body is compiled in **two passes** over the same tokens: pass 1 compiles methods, getters, setters and static methods and
  steps over fields (`skipStaticField`); pass 2 rewinds and compiles only the fields, stepping over the rest (`skipClassMember`). The
  tree-walker evaluates the initializers after building the class, in source order, so both engines give the same results.
- **Argument grammar.** `arityMessage` (tree-walker `callable.h`, VM `vm.cpp`) says `argument` when exactly one (or at least one) is
  expected: `Expected 1 argument but got 0.`, `Expected at least 1 argument but got 0.`; every other count stays `arguments`.
- **className.** A builtin in both engines (`type_lib.cpp`, `vm_stdlib.cpp`), also defined as `$className`.
- Tests: `do_while`, `err_do_without_while`, `err_do_while_semicolon`, `setters`, `err_setter_params`, `err_setter_conflicts`,
  `static_fields`, `err_static_field_conflicts`, `err_static_field_semicolon`, `err_static_field_this`, `classname_error_set`,
  `err_throw_error_tostring`.


## Spread in array and map literals

- **AST.** `ArrayLiteral` has `isSpread` / `spreadEnd`, `MapLiteral` has `isSpread` / `entryEnd`, parallel to the elements/entries and
  filled only when some element is a spread (an ordinary literal leaves them empty, so nothing else about it changes). A spread map
  entry is the pair `(nullptr, expression)`. `entryEnd` is the last token of each entry: the line of a bad key or of "Can only spread
  maps.". `ASTPrinter` prints `...expr`.
- **Tree-walker.** `visitArrayLiteralExpr` appends or extends element by element. `visitMapLiteralExpr` has a separate branch for a
  literal with a spread: entries are evaluated, checked (`checkKey`) and added one at a time, so a later entry wins. The ordinary
  literal keeps its old order of events (evaluate everything, then check keys).
- **VM.** `Compiler::literalHasSpread()` looks ahead from the opening bracket to its closing one for a `...` at depth 0. If there is one
  the literal is built one element at a time instead of by `OP_ARRAY n` / `OP_MAP n`: an empty `OP_ARRAY 0` / `OP_MAP 0`, then per
  element `OP_ARRAY_APPEND` or `OP_ARRAY_EXTEND` (already there for spread calls) and per map entry the new `OP_MAP_PUT` (key and value on
  the stack, key checked like `OP_MAP`) or `OP_MAP_EXTEND` (`Can only spread maps.`). The operand-free opcodes are emitted right after the
  expression, so errors are reported on the same line as in the tree-walker. Looking ahead (rather than gathering at the first `...`, as a
  spread call does) means the plain entries before a spread are also added one at a time, so both engines check keys in the same order.
- Tests: `spread_literals`, `err_spread_array_literal`, `err_spread_map_literal`.


## assert as AssertionError, line and trace on error objects

- **AssertionError.** A prelude class `AssertionError < Error` (in `kPreludeClassNames`, so each engine finds it after the prelude runs and an
  imported file shares it). `assert(cond, message)` now builds an instance with `message` set (`Interpreter::makeErrorObject` /
  `VM::makeErrorObject`; the natives reach them through their `Interpreter&` / `VM::active()`) and raises that like `error(value)`,
  so its kind is still `"user"`. An uncaught one prints through `Error.toString()`: `AssertionError: message`.
- **line and trace.** `describeErrorObject` (tree-walker, in `runTryCatch` at the point the clause's value is bound) and
  `describePendingErrorObject` (VM, in `unwindToHandler` before the frames are popped, so it also happens for the catch-all
  handler of a try/finally) add `line` and `trace` fields to an instance of `Error`, each only if the object does not have one of that
  name yet (`LoxInstance::hasField`; the VM looks in `fields`). First catch wins, which is what keeps a rethrown error's origin. For a
  language error caught by class, the new instance gets them in the same place it gets `message` (the VM copies them out of
  `info`, the trace into a fresh array). The tree-walker now always computes the trace in `runTryCatch` (it used to do so only for a
  catch with an info variable), because a typed clause may bind an object that needs it.
- Tests: `assert_error`, `error_line_trace`, `err_assert_uncaught`, `err_assert_uncaught_default`.