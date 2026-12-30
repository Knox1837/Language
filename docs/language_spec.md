# mylang - Language Specification

Status: living document. Update this whenever a language feature changes.
Currently covers: lexer, parser, functions & closures, classes,
inheritance, standard library, arrays, maps, imports. Everything here is
implemented by both execution engines (the tree-walking interpreter and the
bytecode VM, `--vm`); the few places where the VM differs are listed in
`docs/vm_notes.md`.

## Overview

mylang is a dynamically-typed, interpreted scripting language with
C-style syntax (braces + semicolons) and Python-inspired function
declarations (`def`, no return-type annotations).

## Comments

`//` starts a comment that runs to the end of the line. `/* ... */` is a block
comment: it may span several lines, or sit in the middle of one.

```
// a line comment
var a = 1;   // another, after code

/* a block comment
   over two lines */
var b = /* or in the middle of a line */ 2;
```

- **Block comments do not nest,** as in C: the first `*/` ends the comment, so
  `/* a /* b */ c */` ends after `b` and leaves `c */` to be read as code (a syntax
  error). To disable a stretch of code that already contains block comments, put
  `//` in front of each line.
- Neither kind of comment starts inside a string: `"a // b"` and `"/* x */"` are
  just strings.
- A `/*` with no closing `*/` is a syntax error that names the line where the
  comment began: `[line N] Unterminated block comment.` The VM refuses to run the
  program. The tree-walker, which carries on after syntax errors, runs whatever came
  before the comment (the comment swallowed everything after it).
- Line numbers in later error messages are unaffected: newlines inside a block
  comment are counted.

## Keywords

```
and       else      false     for       if        nil
or        print     return    true      var       while     def
class     this      super     import    as        break     continue
in        try       catch     switch    case      default
static    do
```

`in`, `try`, `catch`, `finally`, `throw`, `switch`, `case`, `default`, `static` and `do` are reserved, so they
can no longer be used as variable or function names. (`get` and `set` are only special in front of a
name inside a class body: `get(key)` and `set(key, value)` are still ordinary method names.)

## Data types

| Type   | Example        | Notes |
|--------|----------------|-------|
| number | `10`, `3.14`, `1e-7` | always stored as double-precision float internally; an exponent (`e` or `E`, optional sign, digits) is allowed (see "Number printing") |
| string | `"hello"`      | double-quoted only; a backslash starts an escape sequence (see "String escapes" below); may span several lines |
| bool   | `true`, `false`| |
| nil    | `nil`          | absence of a value; also the default for `var x;` with no initializer, and for a function with no `return` |
| function | `def f() {}` | first-class: can be assigned, passed, and returned |
| class  | `class C {}`   | first-class: calling a class constructs an instance |
| instance | (result of calling a class) | holds fields, created dynamically on first assignment |
| array  | `[1, 2, 3]`    | reference type — assigning or passing an array shares the same underlying data, like instances |
| map    | `{"key": val}` | reference type; keys are strings, numbers or booleans (see Maps) |
| module | (result of `import ... as name`) | a namespace exposing the imported file's top-level `def`/`class`/`var` bindings via `.` |

## Number printing

Wherever a number becomes text (`print`, `str()`, inside arrays and maps, in
error messages), it is shown as the **shortest text that reads back as exactly
the same number**:

```
print 3.14;          // 3.14
print 1 / 3;         // 0.3333333333333333
print 0.1 + 0.2;     // 0.30000000000000004  (the true value of the double)
print 100;           // 100   (a whole number has no decimal point)
```

The layout follows JavaScript: plain decimals for magnitudes from `0.000001` up
to just below `1e21`, scientific notation outside that range (`1e-7`,
`2.5e-8`, `1e+21`). `-0` prints as `0`; infinity prints as `inf` / `-inf` and
NaN as `nan`. Both engines use one shared function, so they always agree.

A number literal can use the same exponent form: `1e5`, `2.5E-3`, `1e+21`. The
`e` needs at least one digit after it (and after an optional `+` or `-`);
otherwise it is not part of the number, so `2e` is the number `2` followed by
the name `e`. A literal too large or too small for a double (`1e999`, `1e-999`)
is a lexer error: `Number literal is out of range.`

## String escapes

Inside a string literal a backslash starts an escape sequence, which stands for
one character:

| Written | Character |
|---------|-----------|
| `\n`    | newline |
| `\t`    | tab |
| `\r`    | carriage return |
| `\\`    | a single backslash |
| `\"`    | a double quote (so it does not end the string) |
| `\$`    | a dollar sign (`\${` is a literal `${`, see "String interpolation") |

```
print "name:\tKnox\nsaid \"hi\"";   // two lines, a tab, and quotes
print len("a\nb");                  // 3: each escape is one character
print "C:\\temp";                   // C:\temp
print "\\n";                        // \n -- a backslash and an n, not a newline
```

- **Any other backslash sequence is an error:** `"bad \q"` reports
  `Unknown escape sequence '\q' in string.` The VM refuses to run the program;
  the tree-walking interpreter reports the error, keeps the two characters as
  written, and carries on (as it does for every syntax error).
- A string that ends in a backslash must write it as `\\` (`"dir\\"`), because
  `\"` is an escaped quote and would leave the string unterminated.
- A string literal may also contain real line breaks; they are part of the value.
- There are no `\0`, `\xNN`, or Unicode escapes. Strings are byte strings, so
  UTF-8 text typed directly in a string is stored and printed as it is, and
  `len` counts bytes (`len("é")` is 2).
- Windows paths: write `\\` or use `/`, which Windows accepts too. On Windows
  `"sub/lib.mylang"` and `"sub\\lib.mylang"` both name the same file, while
  `"sub\lib.mylang"` is an unknown-escape error.

## String interpolation

`${expression}` inside a string literal is replaced by the value of the expression,
written the way `print` and `str()` show it:

```
var n = 7;
print "n = ${n}";                      // n = 7
print "${n} doubled is ${n * 2}";      // 7 doubled is 14
print "items: ${[1, 2]} ${nil}";       // items: [1, 2] nil
print "big: ${n > 5 ? "yes" : "no"}";  // big: yes
```

- **Any expression** may go between the braces: calls, method calls, `?:`, map and
  array literals, and strings (which can interpolate in turn, up to 50 levels deep).
  A `}` inside a nested string or a map literal does not end the interpolation; the
  matching `}` does. The expression may span lines.
- **The result is a string.** `"${n}"` is `"7"`, and the pieces join like `+`, so
  `len("${n}${n}")` is 2. A string with no `${` is exactly the same plain literal as before.
- **A literal `${`** is written `\${` (`"cost: \${5}"` is `cost: ${5}`). A `$` that is not
  followed by `{` is just a dollar sign (`"$5"`).
- **Errors:** an error in the expression is an ordinary runtime error at the line where
  it sits. `"a ${"` with no closing brace is `Unterminated '${' in string.` and `"${}"`
  is `Empty '${}' in string.` Both are syntax errors, so the VM refuses to run the program.
- **Existing programs:** a string that already contained `${` now interpolates; escape it
  as `\${` to keep the old meaning.
- Interpolation works by rewriting the string at lex time into `("a " + str(x) + " b")`.
  It always uses the built-in `str`, even if the program has a variable named `str`.

## Truthiness

Only `nil` and `false` are falsey. Everything else — including the
number `0` and the empty string `""` — is truthy. (This differs from C,
where `0` is falsey.)

## Operators

| Category   | Operators | Notes |
|------------|-----------|-------|
| Arithmetic | `+ - * / % **` | `**` is exponentiation, see "Power" below; `/` always produces a float result; division/modulo by zero is a runtime error; `%` uses `fmod` semantics (result takes the sign of the dividend: `-7 % 3` is `-1`, not `2`) |
| `+` overload | `number + number`, `string + string` | mixing types throws a runtime error |
| Comparison | `> >= < <=` | two numbers or two strings (strings compare bytewise, the same order `sort()` and map keys use: `"Z" < "a"`, `"app" < "apple"`); any other mix is a runtime error: `Operands must be two numbers or two strings.` |
| Equality   | `== !=` | works across any two values; different types are never equal |
| Logical    | `and or !` | `and`/`or` short-circuit and return one of their operand values (not necessarily a bool) |
| Assignment | `=` | itself an expression: `a = b = 5` works |
| Compound assignment | `+= -= *= /= %= **=` | works on variables, fields (`obj.f += 1`), and indices (`arr[i] += 1`, `map["k"] += 1`); the target is evaluated exactly once even if it has side effects (see design note below) |
| Increment / decrement | `x++;` `x--;` | a **statement**, not an expression: sugar for `x += 1;` / `x -= 1;` on a variable, field or index (see below) |
| Conditional | `cond ? a : b` | an expression; only the chosen branch is evaluated (see below) |
| Indexing   | `arr[i]`, `arr[i] = x`, `s[i]` | both array forms are expressions; index-assignment returns the assigned value; also used for map access: `map["key"]`. `s[i]` reads one byte of a string as a 1-character string (same as `charAt(s, i)`); strings are immutable, so `s[i] = x` is a runtime error. A negative index counts from the end: `arr[-1]` is the last element (see "Arrays") |
| Slicing    | `arr[a:b]`, `s[a:b]` | a new array or string from position `a` up to (not including) `b`; either bound may be left out; negative bounds count from the end; never an error for being out of range (see "Arrays") |

**Power.** `a ** b` is `a` to the power `b`, exactly what `pow(a, b)` computes
(`2 ** 10` is 1024, `2 ** -1` is 0.5, `4 ** 0.5` is 2). Both operands must be
numbers. It binds tighter than `*` `/` `%` and tighter than a unary minus on its
**left**, so `-2 ** 2` is `-(2 ** 2)`, which is -4 (write `(-2) ** 2` for 4), and
`2 * 3 ** 2` is 18. The exponent may itself have a unary minus (`2 ** -2`), and the
operator is **right-associative**: `2 ** 3 ** 2` is `2 ** (3 ** 2)`, which is 512.
Calls, indexing and `.` bind tighter still (`square(3) ** 2`, `xs[0] ** 2`), while
`!` is looser, so `!x ** 2` is `!(x ** 2)`. `x **= n` works like the other
compound assignments, on variables, fields and indices.

There is no `//` operator: `//` starts a comment. Floor division is `floor(a / b)`.

**Design note — how compound assignment avoids double evaluation:** `obj.field += 1` and `arr[i] += 1` don't desugar into two separate Get/Set (or Index/IndexSet) nodes — doing so would evaluate `obj`/`arr` (and `i`) *twice*, which would be wrong if that expression has side effects (e.g. `getObject().field += 1` calling `getObject()` twice). Instead, dedicated `CompoundSet`/`CompoundIndexSet` AST nodes evaluate the target exactly once and reuse that single result for both the read and the write. Plain variables (`x += 1`) still desugar directly to `x = x + 1`, since re-reading a variable by name has no side effects to duplicate.

**Conditional expression.** `cond ? a : b` evaluates `cond`; if it is truthy the
result is `a`, otherwise `b`, and the branch not chosen never runs
(`n != 0 ? 10 / n : 0` is safe). It binds looser than `or`/`and` and every
arithmetic or comparison operator, and tighter than assignment, so
`x = a or b ? c : d` means `x = ((a or b) ? c : d)`. It is right-associative:
`a ? b : c ? d : e` is `a ? b : (c ? d : e)`, which gives the usual chain of
tests. The middle part may be any expression, including an assignment
(`ok ? x = 1 : 0`); a bare assignment in the last part needs parentheses.

```
var grade = score >= 90 ? "A" : score >= 80 ? "B" : "C";
```

**Increment and decrement are statements.** `x++;` is exactly `x += 1;` and
`x--;` is exactly `x -= 1;`, for a variable, a field (`obj.count++;`) or an index
(`arr[i]++;`, `m["hits"]++;`). The target is evaluated once, and the errors are
`+= 1`'s (`s++` on a string is a runtime error). They are also allowed as the
increment clause of a classic `for`: `for (var i = 0; i < n; i++) { ... }`.
There is no prefix form (`++x`) and they cannot be used inside an expression:
`print i++;`, `a[i++]` and `x = y++;` are syntax errors
(`'++' and '--' can only be used as statements, not inside an expression.`).
C's postfix form has two plausible meanings inside an expression (the old value
or the new one), and silently picking the wrong one is worse than refusing.
Because `--` is now one token, `x--1` no longer means `x - -1`; put a space
(`x - -1`) if you want the subtraction.

## Grammar (EBNF-ish)

```
program     -> declaration* EOF
declaration -> importDecl | classDecl | funDecl | varDecl | statement
importDecl  -> "import" STRING "as" IDENTIFIER ";"
classDecl   -> "class" IDENTIFIER ( "<" IDENTIFIER )? "{" member* "}"
member      -> "static"? method | getter | setter | staticField
method      -> IDENTIFIER "(" parameters? ")" block
getter      -> "get" IDENTIFIER "(" ")" block
setter      -> "set" IDENTIFIER "(" IDENTIFIER ")" block
staticField -> "static" IDENTIFIER ( "=" expression )? ";"
funDecl     -> "def" IDENTIFIER "(" parameters? ")" block
funExpr     -> "def" "(" parameters? ")" block
parameters  -> parameter ( "," parameter )*
parameter   -> IDENTIFIER ( "=" expression )? | "..." IDENTIFIER
varDecl     -> "var" IDENTIFIER ( "=" expression )? ";"
statement   -> exprStmt | printStmt | ifStmt | switchStmt | whileStmt | doWhileStmt | forStmt | returnStmt
             | breakStmt | continueStmt | tryStmt | block
ifStmt      -> "if" "(" expression ")" statement ( "else" statement )?
switchStmt  -> "switch" "(" expression ")" "{" clause* "}"
clause      -> ( "case" expression ( "," expression )* | "default" ) ":" declaration*
whileStmt   -> "while" "(" expression ")" statement
doWhileStmt -> "do" statement "while" "(" expression ")" ";"
forStmt     -> "for" "(" ( varDecl | exprStmt | ";" ) expression? ";" incrementClause? ")" statement
             | "for" "(" "var" IDENTIFIER "in" expression ")" statement
incrementClause -> expression | target ( "++" | "--" )
returnStmt  -> "return" expression? ";"
breakStmt   -> "break" ";"
continueStmt -> "continue" ";"
tryStmt     -> "try" block ( "catch" "(" IDENTIFIER ( "," IDENTIFIER )? ")" block )? ( "finally" block )?   (at least one of catch and finally)
block       -> "{" declaration* "}"
exprStmt    -> expression ";"
             | target ( "++" | "--" ) ";"       (target: IDENTIFIER, call "." IDENTIFIER or call "[" expression "]")
printStmt   -> "print" expression ";"

expression  -> assignment
assignment  -> ( call "." IDENTIFIER | call "[" expression "]" | IDENTIFIER ) "=" assignment
             | ( call "." IDENTIFIER | call "[" expression "]" | IDENTIFIER ) ( "+=" | "-=" | "*=" | "/=" | "%=" | "**=" ) assignment
             | conditional
conditional -> logicOr ( "?" expression ":" conditional )?
logicOr     -> logicAnd ( "or" logicAnd )*
logicAnd    -> equality ( "and" equality )*
equality    -> comparison ( ( "!=" | "==" ) comparison )*
comparison  -> term ( ( ">" | ">=" | "<" | "<=" ) term )*
term        -> factor ( ( "-" | "+" ) factor )*
factor      -> unary ( ( "/" | "*" | "%" ) unary )*
unary       -> ( "!" | "-" ) unary | power
power       -> call ( "**" unary )?
call        -> primary ( "(" arguments? ")" | "." IDENTIFIER | "[" expression "]" | "[" expression? ":" expression? "]" )*
arguments   -> expression ( "," expression )*
primary     -> NUMBER | STRING | "true" | "false" | "nil" | "this"
             | "(" expression ")" | IDENTIFIER | "super" "." IDENTIFIER | funExpr
             | "[" ( element ( "," element )* )? "]"
             | "{" ( entry ( "," entry )* )? "}"
element     -> "..." expression | expression
entry       -> "..." expression | expression ":" expression
```

## Scoping

- Block scope: every `{ }` introduces a new scope; variables declared
  inside don't leak outside.
- Lexical (closure) scope for functions: a function captures the
  environment active at its **definition** site, not its call site.
  This means nested functions correctly retain access to outer
  variables even after the outer function has returned (see example
  below).

## Do-while loops

`do { ... } while (condition);` runs the body first and checks the condition after
it, so the body always runs at least once:

```
var tries = 0;
do {
    tries += 1;
    print "try ${tries}";
} while (tries < 3);        // try 1, try 2, try 3

var n = 10;
do { print "once"; } while (n < 5);   // prints once: the condition is false from the start
```

- The body is any statement (usually a block). The condition is in parentheses and the
  statement ends with `;`.
- `break;` leaves the loop. `continue;` skips the rest of the body and goes on to the
  condition check (not straight back to the body).
- Variables declared in the body are not visible in the condition.
- Both engines treat `do` as a reserved word.

## For loops

C-style three-clause `for`, treated as a `while` loop with an increment clause (the parser builds the same loop node for both, so the interpreter has no separate `for` support):

```
for (var i = 0; i < 5; i = i + 1) {
    print i;
}
```

- All three clauses are optional: `for (;;) { ... }` is an infinite loop.
- The initializer clause may be a `var` declaration (scoped to the loop,
  including its body) or any expression statement (e.g. reusing an
  existing variable: `for (i = 0; ...; ...)`), or omitted entirely.
- The condition, if omitted, defaults to `true`.
- The increment runs after each iteration of the body, including an
  iteration the body ended with `continue` (see "Break and continue"
  below). A loop can be left early with `break`, with a `return`, or
  by its condition becoming false.
- Because `for` is a `while` loop underneath, the loop variable is a single
  mutable binding shared across iterations (not a fresh binding per
  iteration): a closure created inside the loop body and called after
  the loop sees the loop variable's *final* value, e.g.:
  ```
  var fns = [];
  for (var i = 0; i < 3; i = i + 1) {
      def make() { return i; }
      push(fns, make);
  }
  print fns[0](); // 3, not 0 -- all three closures share the same `i`
  ```

## For-in loops

`for (var x in collection) body` runs the body once per element:

```
for (var n in [10, 20, 30]) {
    print n;                        // 10 20 30
}

var vowels = 0;
for (var c in "education") {
    if (c == "a" or c == "e" or c == "i" or c == "o" or c == "u") vowels++;
}
print vowels;                       // 5

var ages = {"zed": 30, "amy": 25};
for (var name in ages) {
    print name + "=" + str(ages[name]);   // amy=25, then zed=30
}
```

- The collection must be an **array** (the loop variable takes each element in
  turn) or a **map** (it takes each *key*, in the map's sorted key order; look
  the value up with `m[key]`) or a **string** (it takes one character at a time,
  as a 1-character string, exactly what `s[i]` gives, so it walks **bytes**, not
  UTF-8 characters). Anything else is a runtime error:
  `Can only iterate over arrays, maps and strings.`
- The `var` is required: `for (x in xs)` is a syntax error (`Expect 'var' before
  the loop variable in a for-in loop.`).
- The collection expression is evaluated **once**, before the loop starts.
- Every iteration gets its **own** loop variable, unlike the three-clause `for`
  (see above): closures created in the body each keep that iteration's value.
  ```
  var fns = [];
  for (var v in [10, 20, 30]) { push(fns, def() { return v; }); }
  print fns[0]();   // 10, not 30
  ```
- The variable is a copy of the element. Assigning to it does not change the
  array.
- An array is walked by position, and its length is checked again on every
  iteration. Elements the body appends are visited, elements it removes are not,
  and the loop can never run past the end. A map is walked over a snapshot of its
  keys, so adding or removing entries in the body does not disturb the loop (keys
  added during the loop are not visited; a key removed during the loop is still
  visited, and `m[key]` on it then fails as it would anywhere else).
- `break`, `continue` and `return` work as in any other loop. The loop variable's
  scope is the loop: it is not visible afterwards, and it may shadow an outer
  variable of the same name.

### Two loop variables

`for (var k, v in collection) body` gives the body two variables per iteration:

```
var ages = {"zed": 30, "amy": 25};
for (var name, age in ages) {
    print name + "=" + str(age);          // amy=25, then zed=30
}

for (var i, x in ["a", "b"]) print str(i) + ":" + x;      // 0:a, then 1:b
for (var i, c in "hi") print str(i) + ":" + c;            // 0:h, then 1:i
```

- **Map:** the first variable is the *key*, the second the *value*, in the map's
  sorted key order. The loop walks a snapshot of both the keys and the values
  taken before it starts: a key the body removes is still visited, with the
  value it had at the start, and a value the body overwrites is not seen (a
  value that is itself an array or map is a reference, so changes to its
  contents are).
- **Array:** the first variable is the **index** (a number, from 0) and the
  second the element. The array is walked exactly as in the one-variable form
  (its length is re-read each time).
- **String:** the first variable is the byte's index and the second that byte as
  a 1-character string.
- The two names must differ (`The two loop variables must have different
  names.`); `var` is still required, and everything else above (a fresh pair of
  variables per iteration, `break`/`continue`/`return`, the error for anything
  that is not an array, map or string) is the same.
- Only two variables are supported; `for (var a, b, c in x)` is a syntax error.

## Break and continue

`break;` leaves the innermost enclosing `while`, `do`-`while`, `for` or for-in loop (or `switch`,
see "Switch") immediately.
`continue;` skips the rest of the current iteration of the innermost enclosing
loop and starts the next one:

```
var i = 0;
while (true) {
    i = i + 1;
    if (i == 3) { continue; }   // skip printing 3
    if (i > 5) { break; }       // stop after 5
    print i;                    // 1 2 4 5
}
```

- They apply to the **innermost** loop only. There are no labels, so leaving
  two loops at once takes a flag variable or a function with `return`.
- In a `for` loop, `continue` still runs the **increment** clause before the
  condition is checked again, so `for (var i = 0; i < 10; i = i + 1)` with a
  `continue` in its body cannot get stuck. (`break` does not run the increment.)
  With no increment clause, `continue` goes straight to the condition.
- They work from any depth inside the loop body: through nested blocks and
  `if`/`else` branches. Variables declared in the body go out of scope as the
  loop is left, and a closure that captured one of them keeps its own copy of
  it, exactly as when the body ends normally.
- A loop does not extend into a function declared inside it: `break` or
  `continue` inside a `def` (or a method) that is itself inside a loop, but not
  inside a loop of its own, is an error.
- Using `continue` outside a loop is a syntax error: `Can't use 'continue'
  outside of a loop.` For `break` the error is `Can't use 'break' outside of a
  loop or switch.` The VM refuses to run the program; the tree-walking
  interpreter reports the error and runs the rest, as it does for any syntax
  error.

## Switch

```
switch (command) {
    case "start":
        print "starting";
    case "stop", "halt":          // several values share one clause
        print "stopping";
    default:
        print "unknown command";
}
```

- **The subject is evaluated once.** The `case` values are then compared to it
  with `==`, in order, and each one is evaluated only when it is reached, so
  `case 5, 1, f():` never calls `f()` when the subject is `1`. A case value can
  be any expression. There is no conversion between types: `1` does not match
  `"1"`, and `true` does not match `1`.
- **There is no fall-through.** Only the first matching clause runs, and then
  the switch ends. To give two values the same code, list both after one
  `case`. A clause may have no statements at all.
- **`default` runs when nothing matched** and must be the last clause. If there
  is no `default` and nothing matches, the switch does nothing.
- **Each clause is its own scope.** A variable declared in a clause is not
  visible in the next one or after the switch, and a closure can capture it
  like any other local.
- **`break` leaves the switch,** and the code after the switch runs next. In a
  clause it is optional, since the clause ends anyway, but it lets you leave
  early. **`continue` is not about the switch:** it goes on to the next
  iteration of the enclosing loop, and it is a syntax error when there is no
  loop around the switch.
- **`return`, errors and `try`/`finally`** inside a clause behave as anywhere
  else: `break` out of a `try` inside a clause still runs its `finally`.
- **Syntax errors:** a stray statement before the first `case` is
  `Expect 'case' or 'default' in switch body.`, a second `default` or a clause
  after `default` is `'default' must be the last clause in a switch.`, and a
  missing colon is `Expect ':' after case value.` (or `after 'default'`).

## Functions

```
def add(a, b) {
    return a + b;
}
print add(2, 3);   // 5
```

- No return type annotation — return type is whatever the returned
  value's runtime type is (or `nil` if no `return` is hit).
- `return` is only allowed inside a function or method. At the top level of a
  file it is a syntax error: `Can't return from top-level code.` (The VM
  refuses to run the program; the tree-walking interpreter reports the error
  and runs the rest, as for any syntax error.) To stop a script early, use
  `exit()`.
- Recursion works normally.
- Functions are values: they can be stored in variables, passed as
  arguments, and returned from other functions.

**Closures:**
```
def makeCounter() {
    var count = 0;
    def increment() {
        count = count + 1;
        return count;
    }
    return increment;
}
var counter = makeCounter();
print counter(); // 1
print counter(); // 2
```

## Default parameters

A parameter can have a default value, written `name = expression`. The caller
may leave that argument out, and the default is used instead:

```
def greet(name, greeting = "Hello") {
    return greeting + ", " + name;
}
print greet("Ada");            // Hello, Ada
print greet("Ada", "Hi");      // Hi, Ada
```

- **Required parameters come first.** Once a parameter has a default, every
  parameter after it needs one too: `def f(a = 1, b)` is the syntax error
  `A parameter without a default can't follow one with a default.`
- **The default is evaluated at each call that needs it,** not once when the
  function is defined. So `def f(items = [])` gives every call its own new array
  (no value is shared between calls), and a default that reads a variable sees
  that variable's value at the time of the call.
- **A default can use the parameters before it:** `def box(w, h = w)` makes a
  square when `h` is left out. It cannot use itself or a parameter after it
  (the name then means whatever it means outside the function, if anything).
- **Only an argument that is left out triggers the default.** Passing `nil`
  passes `nil`.
- **Argument counts become a range.** `def f(a, b = 2, c = 3)` accepts 1 to 3
  arguments; any other count is `Expected 1 to 3 arguments but got 4.` (with
  exactly one optional parameter the message reads `Expected 1 or 2 arguments
  but got 3.`). The same holds for methods and `init()`, so a class whose
  `init(x, y = 0)` is called as `P(5)` works. Function expressions
  (`def(x, y = 1) { ... }`) take defaults too.
- **Callbacks:** `map`, `filter`, `reduce` and `sort` still pass the same
  number of arguments, so a callback with defaults works as long as that number
  is within its range: `map(xs, def(v, scale = 10) { return v * scale; })`.

## Variable-length parameters

A function can take any number of extra arguments with a **rest parameter**:
the last parameter, written `...name`. It receives an array of every argument
beyond the ones before it.

```
def log(label, ...parts) {
    print label + ": " + str(length(parts));
}
log("none");            // none: 0
log("two", 1, 2);       // two: 2

def sum(...nums) {
    var total = 0;
    for (var n in nums) total = total + n;
    return total;
}
print sum();            // 0
print sum(1, 2, 3, 4);  // 10
```

- **The rest parameter is always an array,** empty when there are no extra
  arguments. It is a normal array (you can `push` to it, index it, loop over
  it), and each call gets a new one.
- **It must be the last parameter and has no default:** `def f(...a, b)` is the
  syntax error `A rest parameter must be the last parameter.` Only one is
  allowed. Parameters with defaults may come before it:
  `def f(a, b = 2, ...rest)`.
- **Argument counts have no upper limit.** The minimum is the number of
  required parameters, so `def f(a, ...rest)` called with no arguments is
  `Expected at least 1 argument but got 0.` A function with only a rest
  parameter accepts any number of arguments, including none.
- **It works everywhere a function does:** methods, `init()` and function
  expressions (`def(a, ...r) { ... }`), and as a callback: `map`, `filter`,
  `reduce` and `sort` pass their usual number of arguments, so extra
  parameters of the callback are simply empty.
- **To pass an array on as separate arguments, use a spread call** (next
  section): `f(...rest)`.

## Spread calls

In a call, `...expr` passes the elements of an array as separate arguments.
It is the other half of a rest parameter: `...` in a parameter list collects
arguments into an array, and `...` in a call spreads an array back out.

```
def add3(a, b, c) { return a + b + c; }
var xs = [1, 2, 3];
print add3(...xs);              // 6

def show(...all) { return all; }
print show(0, ...xs, 4);        // [0, 1, 2, 3, 4]
print show(...xs, ...xs);       // [1, 2, 3, 1, 2, 3]

def apply(f, ...args) { return f(...args); }   // forwards any call
print apply(add3, 1, 2, 3);     // 6
```

- **Anywhere in the argument list, any number of times,** mixed with ordinary
  arguments. An empty array adds no arguments.
- **Only arrays can be spread.** Anything else (a string, a map, `nil`, a
  number) is the runtime error `Can only spread arrays.`, which a `try` can
  catch like any other. Strings and maps are not spread (a map could mean its
  keys or its values), so turn them into an array first, for example with
  `split` or `keys`.
- **It works with every kind of callee:** functions, function expressions,
  methods (`obj.m(...xs)`), class construction (`Box(...xs)`, which calls
  `init`), static methods and built-in functions.
- **The count is checked after spreading.** `add3(...[1, 2])` is
  `Expected 3 arguments but got 2.` Default and rest parameters see the spread
  values exactly as if they had been written out.
- **Evaluation order is left to right.** Each spread expression is evaluated
  once, at its place in the list, and its elements are copied when it is
  evaluated, so the callee changing the array does not affect the arguments it
  already received.
- **A spread argument counts as one of the 255 allowed argument
  expressions;** the array itself can be any length. A spread also works inside
  array and map literals (next section).

## Spread in array and map literals

`...` also works inside `[ ]` and `{ }` literals, to copy the elements of an array
or the entries of a map into the new one, in place:

```
var a = [1, 2];
var b = [3, 4];
print [0, ...a, 99, ...b];          // [0, 1, 2, 99, 3, 4]
print [...a, ...a];                 // [1, 2, 1, 2]

var defaults = {"color": "red", "size": 1};
var custom = {...defaults, "size": 3, "bold": true};   // size is overridden
print custom;                       // {"bold": true, "color": red, "size": 3}
```

- **Arrays are spread into arrays, maps into maps.** Anything else is the runtime error
  `Can only spread arrays.` (in `[...]` and calls) or `Can only spread maps.` (in `{...}`), kind
  `"type"`, which a `try` can catch. A string is not spread into an array, and an array is not
  spread into a map.
- **The result is a new array or map;** the elements themselves are shared, not copied
  (`[...nested]` has the same inner arrays as `nested`).
- **Later entries win:** in a map, a key that appears more than once keeps its last value, whether
  it came from a spread or a plain entry, so `{...defaults, "size": 3}` overrides and
  `{"size": 3, ...defaults}` is overridden.
- **Evaluation order is left to right,** each element or entry once. A spread copies what the
  array or map holds at that moment.
- **A literal with a spread checks each map key as it goes:** a bad key (`Map keys must be
  strings, numbers or booleans.`) is reported when its entry is reached. An ordinary literal checks
  after all its entries are evaluated, as before.
- **Not allowed:** a spread elsewhere (`x = ...a;`) is still a syntax error; `...` only starts an
  element, an entry or a call argument. The spread belongs to the innermost literal around it.

## Recursion limit

At most **1000** user-function calls can be active at once: functions, methods,
getters, initializers and callbacks all count, and so does the top-level code of
an imported file; the main script does not. A call that would be the 1001st is
the runtime error `Stack overflow: more than 1000 nested calls.` It is an
ordinary error: `try` catches it (kind `"limit"`), `finally` blocks run as it
unwinds, and when it is uncaught the script stops with the usual message, trace
and exit code 70. Both engines have the same limit.

```
def forever(n) { return forever(n + 1); }
try { forever(0); } catch (e) { print e; }   // Stack overflow: more than 1000 nested calls.

def depth(n) { if (n == 0) { return 0; } return 1 + depth(n - 1); }
print depth(999);                            // 999: 1000 nested calls is allowed
```

- **It is a limit on nesting, not on work:** a loop calling a function a million
  times is fine; only calls waiting for each other count.
- **Use a loop for deep iteration.** A recursion that needs more than 1000 levels
  (summing a long list recursively, say) has to be written as a loop.
- The limit is the constant `MYLANG_MAX_CALL_DEPTH` in `src/util/call_limit.h`.
- **A small stack can stop the tree-walker sooner.** It checks its real C++ stack as
  well, and if that is nearly used up before 1000 calls (a build or platform with a
  small stack) the call fails the same way with `Stack overflow: out of stack space
  after N nested calls.` The VM has no such case.

## Function expressions

`def` with no name, followed straight away by a parameter list, is an
*expression*: an anonymous function that is a value like any other.

```
var double = def(x) { return x * 2; };
print double(21);                         // 42
print def(a, b) { return a + b; }(3, 4);  // 7 -- called right where it is written
print double;                             // <fn>   (a named function prints as <fn name>)
```

- It is a closure, exactly like a named function: it captures the variables
  of the scopes around it, and each call of the function that creates it gets
  its own copy of them.
- Being a value, it can be stored in a variable, an array, a map or an
  instance field, passed to a function, and returned from one.
  `makeAdder(5)(10)` and `table["neg"](5)` call the function they produce.
- It cannot be a statement on its own: a statement that starts with `def` is
  a function *declaration* and needs a name, so `def(x) { ... };` is the error
  `Expect function name.` Store it in a variable or pass it somewhere.
- It has no name to call itself by. Recurse through the variable it is stored
  in: `var fact = def(n) { if (n <= 1) { return 1; } return n * fact(n - 1); };`
  works at the top level and inside a function.
- `break` and `continue` inside one belong to the loops inside it, never to a
  loop that surrounds the function expression.
- `map`, `filter`, `reduce` and `sort` with a comparator take functions like
  this; see the Arrays section.

## Classes

```
class Counter {
    init() {
        this.count = 0;
    }
    increment() {
        this.count = this.count + 1;
        return this.count;
    }
}
var c = Counter();
print c.increment(); // 1
print c.increment(); // 2
```

- Methods are declared **without** the `def` keyword inside a class body.
- `init()` is the constructor convention: called automatically when the
  class is invoked (`Counter()`), and always returns `this` regardless
  of what it explicitly returns (matches Lox/Python's `__init__`).
- Fields are dynamic — not declared up front, just created on first
  assignment (`this.count = 0`), same as Python's `self.x = ...`.
- Each instance has independent state; separate `Counter()` calls don't
  share fields.

## Getters

A getter is a method that is read like a field. Write `get` in front of a method
name, with an empty parameter list; reading `obj.name` then runs the body, with
`this` bound, and gives its return value. Nothing is stored: the body runs again
on every read.

```
class Circle {
    init(r) { this.r = r; }
    get diameter() { return this.r * 2; }
    get area() { return 3 * this.r * this.r; }
}

var c = Circle(5);
print c.diameter;     // 10
c.r = 10;
print c.diameter;     // 20: computed again
```

- **No parentheses at the use site.** `c.diameter` is the value; `c.diameter()` calls
  that value, so it is `Can only call functions.` unless the getter returns a function.
- **No parameters.** `get x(a) { }` is a syntax error: `A getter can't have parameters.`
  A getter with no `return` gives `nil`.
- **It can use `this`, other getters and methods,** and an error raised inside it
  comes out of the read (a `try` around `c.diameter` can catch it).
- **A getter cannot be assigned.** `c.diameter = 3` and `c.diameter += 3` are the
  runtime error `Can't assign to getter 'diameter'.` (Otherwise a field of that name
  would silently hide it.) To keep a value, use a field and a differently named getter.
- **Inherited and overridable.** A subclass inherits its parent's getters and can
  define a getter of the same name to override one. `super.name` runs the parent's
  getter on the current instance. A subclass may also replace a getter with an
  ordinary method of the same name, or the other way round: the nearest one wins.
- **A getter and a method of the same name in one class** is a syntax error: `A class
  can't have both a getter and a method named 'x'.`
- **Not static, not `init`.** `static get x() { }` is `A getter can't be static.`,
  and `get init() { }` is `A getter can't be named 'init'.` `Name.x` on the class for
  an instance getter is still `Undefined static method 'x'.`
- **`get` is not a reserved word.** It only means "getter" inside a class body when a
  name follows it, so a method called `get(key) { }` and a variable called `get` keep
  working.

## Setters

A setter is a method that runs when a property is assigned. Write `set` in front of a
method name, with exactly one parameter; `obj.name = value` then runs the body, with `this`
bound and the parameter holding the value. Together with a getter of the same name it makes
a property that checks what is stored:

```
class Temperature {
    init(celsius) { this.celsius = celsius; }      // goes through the setter
    get celsius() { return this.degrees; }
    set celsius(value) {
        if (type(value) != "number") { error("celsius must be a number"); }
        this.degrees = value;
    }
}
var t = Temperature(20);
t.celsius = 25;             // runs the setter
t.celsius += 5;             // reads the getter, then runs the setter with 30
```

- **The assignment still evaluates to the value assigned,** whatever the setter returns:
  `var r = (t.celsius = 5);` makes `r` 5.
- **A setter wins over a field of the same name,** so `this.celsius = ...` in `init` runs it.
  Inside the setter, store the value under a *different* name (`this.degrees` above): assigning
  `this.celsius` inside `set celsius` calls the setter again, until `Stack overflow` (a `LimitError`).
- **A getter, a setter, or both.** A setter alone makes a property that can be written but not read
  (reading it is `Undefined property 'x'.`). A getter alone can't be assigned to
  (`Can't assign to getter 'x'.`).
- **Inherited and overridable,** like methods.
- **Rules (syntax errors):** exactly one parameter, with no default and not a rest parameter
  (`A setter must have exactly one parameter.`); not named `init`; not `static`; and a class can't
  have a setter and an ordinary method of the same name.
- **Only in the class body.** A setter is not a property of the instance: `obj.set` is nothing.

## toString

A class can say how its instances print by defining a method named `toString`:

```
class Point {
    init(x, y) { this.x = x; this.y = y; }
    toString() { return "(${this.x}, ${this.y})"; }
}
var p = Point(1, 2);
print p;                    // (1, 2)
print "p = ${p}";           // p = (1, 2)
print [p, Point(3, 4)];     // [(1, 2), (3, 4)]
```

- **Where it is used:** `print`, `str(x)`, `"${x}"`, `join`, and an instance inside an array or
  a map. It is also what an uncaught `throw instance;` prints after `Runtime error: `.
- **It is an ordinary method:** no parameters (one that needs arguments is
  `Expected 1 argument but got 0.`), inherited by subclasses, overridable, and
  `super.toString()` works when a parent class defines one. `p.toString()` calls it directly.
- **It must return a string:** anything else is the runtime error `toString() must return a
  string.` (kind `"type"`, a `TypeError`), reported on the line of the `print` or call that
  needed the text. An error raised inside it comes out of that `print`/`str` and can be caught.
- **Not a protocol:** a getter named `toString`, a field holding a function, and a static method
  named `toString` are ignored.
- **`+`:** a string plus an instance that has a `toString` (either order) joins its text:
  `"p = " + p`, `p + "!"`, `s += p`. Two instances, a number plus an instance, or an instance
  without a `toString` is still `Operands must be two numbers or two strings.`
- **Default text:** a class without `toString` prints `<instance of Name>`.
- **`Error` and `Set` have one too** (written in mylang, in the prelude): an error object prints
  `Name: message` (just `Name` when the message is empty), and a set `Name{1, 2}`, with the name of
  the actual class, so `class Tags < Set {}` prints `Tags{...}`. A subclass can override it and still
  use theirs: `toString() { return "[404] " + super.toString(); }`.
- **Uncaught:** if `toString` itself fails while an uncaught thrown instance is being
  reported, `<instance of Name>` is printed instead.

## Static methods

A method marked `static` belongs to the class itself: you call it on the class,
with no instance.

```
class MathUtil {
    static square(x) { return x * x; }
    static sum(...nums) { /* ... */ }
}
print MathUtil.square(7);     // 49
var sq = MathUtil.square;     // an ordinary function value
print sq(5);                  // 25
```

- **No `this`, no `super`.** A static method has no instance, so using `this`
  or `super` in its body (or in a function nested in it) is a syntax error:
  `Can't use 'this' in a static method.` A static method can call the class by
  name (`Counter(n)`, `MathUtil.square(x)`), like any other code.
- **It takes everything a function takes:** default parameters, a rest
  parameter, closures.
- **Static and instance methods are separate.** A class can have both
  `static created()` and `created()`: `Counter.created()` finds the static one,
  `Counter(1).created()` the instance one. `Counter.get` (an instance method) is
  `Undefined static method 'get'.`
- **Not through an instance.** `Counter(1).make(1)` for a static `make` is the
  error `Can't access static method 'make' through an instance; use
  Counter.make.`
- **Inherited and overridable.** A subclass inherits its parent's static methods
  (`Derived.hello()` finds `Base.hello`) and can define one with the same name
  to override it. `super` cannot be used to reach the parent's static version;
  call it by the class name (`Base.hello()`).
- **A static method cannot be named `init`:** `A static method can't be named
  'init'.`

## Static fields

A `static` declaration with a name and `=` (or just a name) is a variable that belongs to
the class itself, not to its instances. It is read and assigned as `ClassName.name`:

```
class Counter {
    static count = 0;
    static label;                       // no initializer: starts as nil
    init() { Counter.count += 1; }
    static reset() { Counter.count = 0; }
}
Counter(); Counter();
print Counter.count;                    // 2
Counter.count++;                        // works like any assignment target
```

- **The initializer runs once, when the class is declared,** in the scope around the class, after
  every method of the class exists. It may call a static method, build an instance
  (`static DEFAULT = Config("x");`, even if `init` is written further down), name the class, and
  read the static fields above it as `Name.field`. It has no `this` or `super`
  (`Can't use 'this' in a static method.`). An error in it comes out of the class declaration.
- **Fields are initialized in source order,** each seeing the ones above it.
- **A subclass shares its parent's fields:** `Kid.n` is `Parent.n`, and assigning it changes the
  one variable.
- **A class can't get a new field by assignment:** `Counter.nothing = 1` is
  `Undefined static field 'nothing'.` Reading one that isn't declared is
  `Undefined static method 'nothing'.` (a name can be a static method or a static field).
- **Not through an instance:** `Counter().count` is `Can't access static field 'count' through an
  instance; use Counter.count.`
- **Rules (syntax errors):** a name can't be declared twice as a static field (`Duplicate static
  field 'x'.`), and can't also be a static method of the class.

## Inheritance

```
class Animal {
    init(name) {
        this.name = name;
    }
    speak() {
        print this.name + " makes a sound.";
    }
}

class Dog < Animal {
    speak() {
        print this.name + " barks.";
    }
    describe() {
        super.speak();   // calls Animal's speak()
        this.speak();    // calls Dog's own (overridden) speak()
    }
}

var d = Dog("Rex");
d.describe();
```

- `class Dog < Animal` declares `Dog` as a subclass of `Animal`.
- A subclass inherits all methods (including `init()`) it doesn't
  override.
- `super.method()` calls the named method from the superclass,
  bypassing any override in the current class.
- Multi-level inheritance works (`class Puppy < Dog` inherits from `Dog`,
  which inherits from `Animal`).
- The `< Superclass` expression must evaluate to an actual class;
  attempting to inherit from a non-class value is a runtime error
  ("Superclass must be a class.").

## Arrays

```
var arr = [1, 2, 3];
print arr[0];        // 1
arr[1] = 99;
print arr;           // [1, 99, 3]

var grid = [[1, 2], [3, 4]];
print grid[0][1];    // 2
```

- Array literals: `[expr, expr, ...]`, any mix of value types allowed.
- Indexing (`arr[i]`) and index-assignment (`arr[i] = x`) are both
  expressions; index-assignment returns the assigned value.
- Index must be a number; out-of-range or non-array indexing are
  runtime errors.
- **Negative indices count from the end:** `arr[-1]` is the last element and
  `arr[-len]` the first. The index is truncated toward zero first (`arr[-1.9]` is
  `arr[-1]`). It works the same for reading, `arr[-1] = x`, `arr[-2] += 1` and
  `arr[-1]++`, and for strings (`"hello"[-1]` is `"o"`). Past either end
  (`arr[-len - 1]`, `arr[len]`) is still `Array index out of range.`
- **Slices:** `arr[start:end]` is a **new** array with the elements from `start` up
  to, not including, `end`. Either bound may be left out: `arr[:2]` (from the
  start), `arr[2:]` (to the end), `arr[:]` (a shallow copy). Bounds are truncated
  toward zero and a negative one counts from the end (`arr[-2:]` is the last two,
  `arr[:-1]` is all but the last). Unlike an index, a bound is **clamped**, never an
  error: `arr[2:100]` is just the tail and an inverted range (`arr[3:1]`) is `[]`.
  Slicing a string gives a new string of those bytes. The elements of a sliced array
  are shared with the original, not copied (`arr[:]` of nested arrays shares the inner
  arrays), and a slice cannot be assigned to (`arr[1:2] = x` is a syntax error).
  `a[c ? 1 : 2]` still means an index with a conditional: the `:` of a slice is
  only recognised outside one. Errors: slicing anything but an array or string is
  `Only arrays and strings can be sliced.`; a bound that is not a number (or is NaN)
  is `Slice bounds must be numbers.` The functions `slice(arr, a, b)` and
  `substring(s, a, b)` are unchanged and remain strict about their ranges.
- **Reference semantics**: an array is a `shared_ptr` under the hood,
  same as class instances. Assigning an array to another variable, or
  passing it to a function, shares the same underlying data:
  ```
  var a = [1, 2, 3];
  var b = a;
  push(b, 4);
  print a; // [1, 2, 3, 4] -- a sees b's mutation
  ```
- Both **method-call syntax** (`arr.push(x)`) and the equivalent **free
  function** (`push(arr, x)`) work and are fully interchangeable — method
  syntax is just a more convenient way to call the same underlying
  operation. See the Standard Library section below for the full list.

## Maps

```
var person = {"name": "Knox", "age": 21};
print person["name"];    // Knox
person["age"] = 22;      // update existing key
person["city"] = "Kathmandu"; // insert new key
print person;            // {"age": 22, "city": Kathmandu, "name": Knox}
```

- Map literals: `{key: expr, key2: expr2, ...}`. Each key is an **expression**,
  evaluated like any other: usually a string literal (`"name"`), but a number, a
  boolean, a variable or a computation works too. A bare word is a variable, not
  a string: `{name: 1}` uses the *value* of `name` as the key (an error if there
  is no such variable), where JavaScript would use the text `"name"`.
- **Keys** may be **strings, numbers or booleans**:

  ```
  var squares = {1: "one", 2: "four", 3: "nine"};
  print squares[2];                  // four
  var seen = {};
  seen[10 * 4] = true;               // computed number keys
  var flags = {true: "on", false: "off"};
  print flags[3 > 2];                // on
  ```

  - Anything else (`nil`, an array, a map, a function, an instance, a module)
    is a runtime error: `Map keys must be strings, numbers or booleans.` `nil` is
    refused on purpose: an undefined result used as a key should fail loudly, not
    quietly create an entry. Arrays and the other reference types are refused
    because they would be compared by identity, which would make the iteration
    order depend on memory addresses.
  - A `NaN` key is refused too (`Map key can't be NaN.`): `NaN != NaN` would make
    the entry impossible to find again.
  - **Numbers are keys by value:** `m[1]` and `m[1.0]` are the same entry, and so
    are `m[0]` and `m[-0]`. A number and a string never match: `m[1]` and
    `m["1"]` are different entries, and `print` shows the difference by quoting
    only string keys: `{1: a, "1": b}`.
- Reading a key that does not exist is a runtime error (`Undefined map key '...'`,
  with the key as `print` would show it: `'7'`, `'2.500000'`, `'true'`, `'nope'`).
- Reuses the same `[]` syntax as arrays: `map["key"]` reads, `map["key"]
  = x` writes. Unlike array indexing (fixed positions, out-of-range is
  an error), map index-assignment **always succeeds** — it inserts a new
  key if one doesn't exist yet, or overwrites an existing one.
- **Reference semantics**, same as arrays and instances — assigning or
  passing a map shares the underlying data.
- Iteration order (when printing, via `keys()`/`values()`, or in a for-in loop)
  is always by key, never insertion order, so it is deterministic and easy to
  test: **booleans first** (`false`, then `true`), then **numbers ascending**,
  then **strings bytewise**. A map with only string keys is therefore sorted
  alphabetically, as it always was. `keys()` of a map with mixed key types gives
  an array with mixed types, which `sort()` will refuse (it needs all numbers or
  all strings).
- Both **method-call syntax** (`map.hasKey(k)`) and the equivalent
  **free function** (`hasKey(map, k)`) work and are fully interchangeable.
- **Important distinction**: `.name` is only for calling a *method*
  (`map.hasKey(...)`) — it is NOT a way to read a stored value by key.
  `map.name` does not read the `"name"` entry; use `map["name"]` for that.
  This mirrors the same rule for arrays (`.push()` is a method call,
  `arr[0]` is how you read a value).

## Imports

```
// math_utils.mylang
def square(x) { return x * x; }
var PI_APPROX = 3.14;

// main.mylang
import "math_utils.mylang" as math;
print math.square(5);      // 25
print math.PI_APPROX;      // 3.14
```

- The path is an ordinary string literal, so backslashes in it are escape
  sequences: write `/` (works on every platform) or `\\`, never a single `\`.
- `import "path" as name` runs the imported file's top-level code once
  and binds `name` to a **module object** — accessing anything the file
  defined at its top level (`def`, `class`, `var`) goes through `.`,
  exactly like a class instance's fields/methods.
- **Caching**: importing the same resolved file path twice (from
  anywhere in the program, including from within another imported file)
  returns the **same** module object rather than re-running the file. A
  file's top-level code — including any `print` statements or other
  side effects it contains — only ever executes once per program run.
- **Isolation**: each imported file runs in its own fresh global scope.
  It cannot see or accidentally modify the importing script's variables,
  and the importing script can't see the imported file's variables
  except through the module object's namespace.
- **Circular imports** (file A imports B, which imports A) are detected
  and reported as a runtime error rather than infinite-looping.
- **Errors inside an imported file** are ordinary runtime errors: the
  error is reported with the line it happened on (inside the imported
  file) and the whole program stops, exactly as if it had happened in
  the importing script. A file that fails part-way is not cached, so
  importing it again (for example on a later REPL line) runs it again.
- **Path resolution**: a relative import path resolves against the
  directory of the **file the `import` is written in**. In the main script
  that is the script's own folder (not the folder the program was started
  from); in an imported file it is that file's folder, so a library can
  import its neighbours with `import "helper.mylang" as helper;` or reach
  up with `"../shared.mylang"` wherever the project is used from. This
  holds for an `import` inside a function too, even when the function is
  called from another file. `.` and `..` segments are normalized, so
  different spellings of one path are one cache entry (and one module).
  An absolute path is used as it is.
- In the REPL (no script file), imports resolve relative to the current
  working directory.
- Before this rule, every import, including those written in imported files,
  resolved against the main script's folder; a project that relied on that
  must now write its paths relative to the file they are in.

## Standard library

A set of native (C++-implemented) built-in functions are available
globally in every script — no import needed.

**Math**

| Function | Signature | Notes |
|---|---|---|
| `clock()` | () → number | CPU time in seconds since program start |
| `time()` | () → number | wall-clock time: seconds since 1970-01-01 00:00 UTC, with the fraction of a second (`clock()` is CPU time, so use `time()` for dates and for timing waits) |
| `abs(x)` | number → number | |
| `sqrt(x)` | number → number | error if `x < 0` |
| `pow(x, y)` | number, number → number | |
| `floor(x)` / `ceil(x)` / `round(x)` | number → number | |
| `min(a, b)` / `max(a, b)` | number, number → number | |
| `sin(x)` / `cos(x)` / `tan(x)` | number → number | radians |
| `log(x)` | number → number | natural log; error if `x <= 0` |
| `log10(x)` | number → number | base-10 log; error if `x <= 0` |
| `PI`, `E` | constants, not functions | used as `PI`, not `PI()` |
| `random()` | () → number | returns a float in `[0, 1)` |
| `randomInt(min, max)` | number, number → number | inclusive integer range |
| `setSeed(n)` | number → nil | reseeds the shared RNG for reproducible `random()`/`randomInt()` sequences |

**Strings**

| Function | Signature | Notes |
|---|---|---|
| `len(s)` | string → number | string length |
| `upper(s)` / `lower(s)` | string → string | |
| `substring(s, start, end)` | string, number, number → string | end-exclusive, like Python's `s[start:end]` |
| `charAt(s, i)` | string, number → string | single character as a 1-length string |
| `ord(s)` | string → number | the Unicode code point of a one-character string: `ord("A")` is 65, `ord("€")` is 8364. Error unless `s` is exactly one character |
| `chr(n)` | number → string | the one-character string for a code point, the inverse of `ord`: `chr(65)` is `"A"`, `chr(8364)` is `"€"`. `n` must be an integer from 0 to 1114111 and not a surrogate (55296 to 57343) |
| `find(s, sub)` | string, string → number | index of first occurrence, or `-1`; named `find` (not `indexOf`) to avoid colliding with the array function of the same concept |
| `startsWith(s, prefix)` / `endsWith(s, suffix)` | string, string → bool | |
| `trim(s)` | string → string | strips leading/trailing whitespace |
| `replace(s, old, new)` | string, string, string → string | replaces **all** occurrences |
| `split(s, delimiter)` | string, string → array | delimiter must be non-empty |
| `join(arr, delimiter)` | array, string → string | inverse of `split`; elements stringified with the same rules as `str()` |
| `toNumber(s)` | string → number | parses a string to a number; error on invalid input — currently the only string→number conversion path |
| `str(x)` | any → string | converts any value to its string form |

**Arrays**

| Function | Signature | Notes |
|---|---|---|
| `push(arr, x)` | array, any → number | appends in place, returns new length |
| `pop(arr)` | array → any | removes & returns the last element; error if empty |
| `length(arr)` | array → number | number of elements (separate from `len`, which is string-only); also accepts maps — see Maps section below |
| `range(stop)` / `range(start, stop)` / `range(start, stop, step)` | numbers → array | a new array of numbers from `start` (default 0) up to but not including `stop`, going up by `step` (default 1); a negative step counts down; empty if there is nothing to count. See below |
| `contains(arr, x)` | array, any → bool | true if `x` appears anywhere in the array |
| `indexOf(arr, x)` | array, any → number | first matching index, or `-1` |
| `sort(arr)` | array → array | ascending, **in place**, stable (Timsort); numbers-only or strings-only (mixed types error, and nothing is moved); a NaN sorts after every other number; an array of fewer than two elements is accepted whatever it holds |
| `sort(arr, cmp)` | array, function → array | sorts **in place** by a comparator (also Timsort, stable). See "Functions that take a function" below |
| `reverse(arr)` | array → array | in place |
| `slice(arr, start, end)` | array, number, number → array | returns a **new** array, end-exclusive; does not mutate the original |
| `binarySearch(arr, x)` | array, any → number | O(log n); **assumes `arr` is already sorted ascending** — call `sort()` first |
| `map(arr, f)` | array, function → array | a **new** array of `f(element)` for every element |
| `filter(arr, f)` | array, function → array | a **new** array of the elements for which `f(element)` is truthy |
| `reduce(arr, f, initial)` | array, function, any → any | `acc = initial`, then `acc = f(acc, element)` for each element, left to right; returns `acc` (an empty array gives `initial`) |

**Functions that take a function** (`map`, `filter`, `reduce`, `sort` with a
comparator). Each also works as a method: `arr.map(f)`, `arr.filter(f)`,
`arr.reduce(f, initial)`, `arr.sort(cmp)`, so calls chain:
`nums.filter(def(x) { return x > 2; }).map(def(x) { return x * 10; })`.

- `f` can be any callable value: a `def` function, a function expression, a
  built-in such as `str` or `len`, a class (its constructor is called), or a
  bound method (`map(xs, obj.scale)`).
- `map` and `filter` call it with one argument (the element); `reduce` with two
  (the accumulator, then the element); a `sort` comparator with two elements.
  A function whose range of accepted argument counts (see Default parameters)
  does not include that number is the usual error:
  `Expected 2 arguments but got 1.`
- `filter` uses the language's truthiness (see Truthiness): only `false` and
  `nil` drop an element, so a callback that returns `0` keeps it.
- A **comparator** `cmp(a, b)` returns a number: negative if `a` belongs before
  `b`, positive if `a` belongs after `b`, zero if they are equal. Equal elements
  keep their original order (the sort is stable). Returning anything but a
  number is the error `Comparator must return a number.` A comparator that
  makes no sense (always `1`, say) gives some order, never a crash.
- They work on a **snapshot** of the array taken when they start, so a
  callback that pushes to or pops from the array being processed does not
  disturb the loop. A sort replaces the array's contents only when it
  finishes, so a comparator that fails leaves the array as it was.
- An error inside a callback stops the program and is reported once, with the
  line of the callback.
- Both forms of `sort` use Timsort: it is stable, it needs only about `n` comparisons for an array that is already sorted or reversed, and at most about `n log n` for any array. Calling `cmp` fewer times matters when `cmp` is a script function.

**`range`, `ord`/`chr` and `time` in detail**

```
print range(5);                // [0, 1, 2, 3, 4]
print range(2, 6);             // [2, 3, 4, 5]
print range(5, 0, -2);         // [5, 3, 1]
print range(0, 1, 0.25);       // [0, 0.25, 0.5, 0.75]
for (var i in range(3)) print i;
```

- `range` builds the whole array at once (there are no lazy sequences), so it is
  refused above 10000000 elements: `range() would create more than 10000000
  elements.` (kind `"limit"`). For a longer count use a `for` loop.
- Each element is `start + i * step`, not a running sum, so a fractional step does
  not drift (`range(0, 1, 0.1)` has 10 elements). The arguments must be numbers
  and finite; a step of 0 is `range() step must not be zero.`
- Strings hold UTF-8 text, so a "character" for `ord` and `chr` is a code point,
  which may be several bytes: `len(chr(233))` is 2 (the same string as the
  literal `"é"`). `ord` accepts exactly one well-formed character: `ord("ab")`,
  `ord("")` and `ord("é"[0])` (half a character) are errors, and so are
  `chr(-1)`, `chr(1.5)` and `chr(55296)`. `ord(chr(n)) == n` always holds when
  `chr(n)` succeeds. To walk the bytes of a string, index it (`s[i]`) as before.
- `time()` is the only function that reads the date, so a script that prints it
  is not repeatable; to measure how long something takes, subtract two `time()`
  values.

**Maps**

| Function | Signature | Notes |
|---|---|---|
| `keys(map)` | map → array | all keys, in key order (booleans, numbers ascending, strings bytewise); returns a new array (a snapshot, not a live view) |
| `values(map)` | map → array | all values, in the same order as `keys()` |
| `hasKey(map, k)` | map, string/number/bool → bool | a key of any other type is an error (see Maps) |
| `remove(map, k)` | map, string/number/bool → bool | deletes the entry in place; returns whether it existed |
| `length(map)` | map → number | shared with arrays — see above |

**I/O**

| Function | Signature | Notes |
|---|---|---|
| `input()` | () → string | reads one line from stdin; returns `""` on EOF (no prompt argument — print your own prompt first) |
| `readFile(path)` | string → string | the whole file as one string |
| `readLines(path)` | string → array | the file's lines as an array of strings; see below |
| `writeFile(path, text)` | string, string → nil | creates the file, or replaces its contents |
| `appendFile(path, text)` | string, string → nil | adds `text` to the end; creates the file if it is missing |
| `fileExists(path)` | string → bool | true if a file **or folder** exists at `path` |
| `deleteFile(path)` | string → bool | deletes a file; returns whether there was one (a missing file is not an error). Never deletes a folder |
| `isFile(path)` | string → bool | true only for a regular file (`fileExists` is true for a file or a folder) |
| `isDir(path)` | string → bool | true only for a folder |
| `listDir(path)` | string → array | the names (not paths) of everything in the folder, files and folders alike, without `.` and `..`, sorted bytewise (so `B.txt` comes before `a.txt`); an error if `path` is not a folder |
| `makeDir(path)` | string → bool | creates the folder **and any missing folders above it**; returns `true` if it had to, `false` if the folder was already there. A file in the way is an error |
| `removeDir(path)` | string → bool | removes an **empty** folder; returns whether there was one (a missing folder is not an error). A file, or a folder with anything in it, is an error: there is no recursive delete |
| `renameFile(from, to)` | string, string → nil | renames or moves a file **or folder**; it never replaces what is already at `to` |
| `copyFile(from, to)` | string, string → nil | copies one file (not a folder); it never replaces what is already at `to` |

```
writeFile("scores.txt", "ada 90\nbob 72\n");
appendFile("scores.txt", "cy 85\n");

for (var line in readLines("scores.txt")) {
    var parts = split(line, " ");
    print parts[0] + " scored " + parts[1];
}

try {
    var settings = readFile("settings.txt");
} catch (e) {
    print "using defaults (" + e + ")";   // Could not open file 'settings.txt' for reading.
}
```

- **Paths.** A relative path is relative to the folder the program was **started
  from**, not to the script file (unlike `import`, which resolves against the
  script's folder). Forward slashes work on Windows too. The functions do not
  create folders: `writeFile("no/such/dir/x.txt", ...)` is an error.
- **Bytes, not translation.** Files are read and written as raw bytes, the same as a
  script string. On Windows a `"\n"` is written as one byte, not `"\r\n"`, and a
  `"\r\n"` in a file comes back as two characters from `readFile`.
- **`readLines`** splits on `"\n"` and drops a `"\r"` just before it, so Unix and
  Windows files read the same. A last line with no newline still counts, and a
  trailing newline does not add an empty one: `"a\nb\n"` and `"a\nb"` both give
  `[a, b]`, `""` gives `[]`, `"\n"` gives `[""]`, and `"a\n\nb"` gives `[a, "", b]`.
- **Failures are ordinary runtime errors,** so `try`/`catch` catches them. The
  messages are `Could not open file 'p' for reading.` (a missing file, or a folder),
  `... for writing.` and `... for appending.` (a missing folder, no permission),
  `Could not write to file 'p'.`, `Could not delete file 'p'.`, `Could not delete
  'p': it is a folder.`, and `Expected a string argument.` for a non-string
  argument. Use `str()` to write a number. All of them (including the folder
  messages below) have the error kind `"io"`.
- **Folders.** `listDir`, `makeDir`, `removeDir`, `renameFile` and `copyFile` fail
  with `Could not list folder 'p'.`, `Could not create folder 'p'.` (also `: a file
  is in the way.`), `Could not remove folder 'p': it is a file.` or `: it is not
  empty.`, `Could not rename 'a' to 'b': 'a' does not exist.` or `: 'b' already
  exists.`, and `Could not copy 'a' to 'b': 'a' is not a file.` or `: 'b' already
  exists.` A rename or copy that fails any other way (a missing folder above the
  new path, moving across drives on some systems) says just `Could not rename 'a'
  to 'b'.` or `Could not copy 'a' to 'b'.`.
- **Nothing is replaced.** `renameFile` and `copyFile` refuse when something is
  already at the new path: the platforms disagree about replacing, and a script
  that means to replace can `deleteFile` first. To delete a folder with things in
  it, empty it first: `listDir`, then `deleteFile` or `removeDir` on each name.
- Errors are reported at the line of the call, like every native function (see
  below).

**JSON and environment**

| Function | Signature | Notes |
|---|---|---|
| `jsonParse(text)` | string → value | the value a JSON text holds: an object becomes a **map**, an array an array, `null` becomes `nil`, and strings, numbers and `true`/`false` are themselves. A malformed text is a catchable `ValueError` (`Invalid JSON at line 3, column 8: unexpected character 'o'.`) |
| `jsonStringify(value)` / `jsonStringify(value, indent)` | any, optional number → string | the JSON text for a value: compact (`{"a":1,"b":[1,2]}`) or, with an indent of 1 to 10, one member per line with that many spaces per level |
| `getenv(name)` | string → string or nil | the value of an environment variable, or `nil` if it is not set (a variable set to nothing gives `""`) |

- **`jsonParse` is strict JSON** (RFC 8259): no comments, no trailing commas, no single
  quotes, no unquoted keys, no leading zeros (`01`), no `NaN` or `Infinity`, and a number
  too large for a double (`1e999`) is refused. Any value may be the whole text (`"5"`,
  `"null"`). `\uXXXX` escapes become UTF-8, and a surrogate pair gives one character;
  an unpaired surrogate, a raw control character inside a string, and anything after
  the value are errors. A repeated member name keeps the **last** value. Nesting more
  than **200** levels deep is refused (`nested deeper than 200 levels`), so hostile input
  can't crash the program. A non-string argument is `Expected a string argument.`
- **`jsonStringify` writes** `nil`, booleans, numbers, strings, arrays and maps. Numbers
  print the way `print` shows them (`-0` is written `0`), and a string is escaped
  (`"` `\` and the control characters; other characters, including non-ASCII text, are
  written as they are). A map's members come out in the map's own key order
  (booleans, then numbers ascending, then strings), and a number or boolean key becomes
  its text (`{1: "a"}` gives `{"1":"a"}`). **Errors** (kind `"type"` or `"value"`):
  `Can't convert a function to JSON.` (functions, built-ins and classes),
  `Can't convert an instance to JSON.` (an instance, a module likewise),
  `JSON can't hold NaN or infinity.`, `JSON can't hold a value that contains itself.`
  (an array or map that holds itself, however deep; the same array in two places is
  fine), `JSON can't hold two map keys that become the same text: "1".` (`{1: x, "1": y}`),
  `JSON can't nest deeper than 200 levels.`, and
  `jsonStringify() indent must be a whole number from 0 to 10.`
- A round trip is stable: `jsonStringify(jsonParse(text))` is the compact form of `text`
  (with members in key order), and parsing that gives back an equal structure.
- `getenv("")` and a name containing `=` are never set, so they give `nil`. On
  Windows the lookup ignores case, as the system does.

**Errors**

| Function | Signature | Notes |
|---|---|---|
| `error(value)` | any → (never returns) | raises `value` as a runtime error: see "Error handling" |
| `assert(cond)` / `assert(cond, message)` | any, optional any → nil | does nothing if `cond` is truthy (not `nil`/`false`); otherwise raises an **`AssertionError`** (a subclass of `Error`) whose `message` is `message` (any value) or the string `Assertion failed.` if none was given. It prints as `AssertionError: message`, `catch (e: AssertionError)` and `catch (e: Error)` take it, and it has `line` and `trace` like any error object. Raised like `error(value)`: its kind is `"user"` |

**Program**

| Function | Signature | Notes |
|---|---|---|
| `exit()` / `exit(code)` | optional number → (never returns) | ends the program at once with that exit code (default 0; a fractional code truncates toward zero). Output is flushed first. A `try`/`catch` cannot intercept it. A non-number is `Expected a number argument.`; a value outside the range of an int is `Exit code is out of range.` |
| `args()` | () → array | the command-line arguments after the script's path, as an array of strings (empty if none, and in the REPL). `mylang script.mylang a b` gives `["a", "b"]`; the script's own path is not included. Options such as `--vm` are only recognised BEFORE the script's path |

Exit codes: `0` normal end, `70` an uncaught runtime error (both engines), `65` a compile error (VM), `74` the script file could not be opened, or whatever `exit(code)` was given.

**Type checks**

| Function | Signature | Notes |
|---|---|---|
| `isNumber(x)` / `isString(x)` / `isBool(x)` / `isArray(x)` / `isMap(x)` / `isNil(x)` | any → bool | |
| `isFunction(x)` | any → bool | true for both user-defined functions AND classes (a class is callable — calling it constructs an instance) |
| `className(x)` | instance or class → string | the name of an instance's class, or of a class itself: `className(Point(1, 2))` and `className(Point)` are both `"Point"`. Anything else is `Expected an instance or a class argument.` |
| `type(x)` | any → string | `"number"`, `"string"`, `"bool"`, `"nil"`, `"array"`, `"map"`, `"function"`, `"instance"` or `"module"`. `"function"` covers everything `isFunction` accepts: functions, built-ins, classes and bound methods |

An error raised by a built-in (`len(5)`, `sqrt("x")`, `assert(...)`, `error(...)`)
is reported at the line of the call, in both engines.

**VM-only functions:** `gc()` runs the garbage collector and returns how many
objects it freed, and `heapSize()` returns how many heap objects exist. They
exist so scripts and tests can observe the collector; the tree-walking
interpreter does not define them.

## Error handling

- **Parse errors** (e.g. `Expect ';' after value.`) are reported with
  a line number; the parser attempts to recover (`synchronize()`) and
  continue reporting further errors instead of stopping at the first one.
- **Runtime errors** (undefined variable, type mismatch, division by
  zero, wrong argument count, calling a non-function, accessing a
  property on a non-instance, undefined property, invalid superclass,
  array index out of range/wrong type, anything raised with `error`) are
  reported with a line number and halt execution of that script/REPL line,
  unless a `try` catches them.

### Raising and catching errors

`error(value)` raises `value` as a runtime error. It may be any value: a string,
a number, a map, an array. `try { ... } catch (name) { ... }` runs the first
block; if an error is raised anywhere inside it, including inside functions it
calls, the rest of the block is abandoned and the second block runs with `name`
bound to the error.

```
def withdraw(balance, amount) {
    if (amount > balance) error("insufficient funds");
    return balance - amount;
}

try {
    print withdraw(50, 80);
} catch (e) {
    print "failed: " + e;          // failed: insufficient funds
}
```

- **What `name` holds.** For `error(value)` it is `value` itself, unchanged
  (`error({"code": 7})` is caught as the map). For an error the language or a
  built-in raises (undefined variable, `10 / 0`, an array index out of range,
  `len(5)`, calling a non-function, ...) it is the message as a string, without
  the `[line N] Runtime error:` prefix: `Undefined variable 'x'.`,
  `Division by zero.`. The message has no line number; ask for it with the
  second catch variable (below).
- **Where it unwinds to.** The innermost enclosing `try` wins. Errors travel out
  through any number of function calls, method calls, constructors, imports and
  callbacks that `map`, `filter`, `reduce` and `sort` run; locals the abandoned
  code had are discarded (a closure that captured one keeps its value).
- **No error, no catch.** If the first block finishes normally the second block
  is skipped.
- **Errors inside the catch block** are not caught by the same `try`; they
  travel outward. To rethrow, raise the caught value again: `catch (e) { error(e); }`.
- **`return`, `break` and `continue`** work from inside either block: `return`
  leaves the function, and `break`/`continue` leave the `try` and act on the
  enclosing loop.
- **Scope.** `name` exists only inside the catch block, and may shadow an outer
  variable of the same name. Variables declared in the first block do not exist
  in the second.
- **Uncaught.** An error that no `try` catches stops the program and prints
  `[line N] Runtime error: ` followed by the message, or by the printed form of
  the thrown value (`error([1, 2])` prints `[1, 2]`). `N` is the line where the
  error was raised. If it was raised inside a function (or an imported file), a
  stack trace follows, innermost call first; see "Line and stack trace" below.
- **Not catchable:** syntax errors (the program never starts).
- **`finally`** (below) runs cleanup code however the `try` ends.

### throw and error classes

`throw value;` raises `value` as an error, exactly like `error(value)` (its kind is
`"user"`, and an uncaught one reports the line of the `throw`). It is a statement, and
`throw` is a reserved word.

`Error` is a built-in class: `Error(message)` makes an object whose `message` field is the
text (default `""`). It prints as `Error: message`, or just `Error` when the message is
empty. These subclasses exist too, all of them `< Error`: `TypeError`, `ValueError`,
`RangeError`, `KeyError`, `NameError`, `ArityError`, `IOError`, `LimitError`, `ImportError`,
and `AssertionError`, which is what a failed `assert` raises (see Built-in functions).
You can subclass any of them like any class (`class ParseError < Error {}`); an uncaught
`throw ParseError("x")` prints `[line N] Runtime error: ParseError: x`.

A catch can name a class: `catch (e: ValueError) { ... }` or `catch (e: ValueError, info) { ... }`.
Any number of catch clauses may follow one `try`; the first one that matches runs.

- A typed clause matches an error of that class **or a subclass** (`catch (e: Error)` takes
  every error made from an `Error` object and every language error).
- A thrown instance belongs to its own class. A language error belongs to the built-in
  class of its kind (`"type"` is `TypeError`, `"value"` is `ValueError`, `"range"`,
  `"key"`, `"name"`, `"arity"`, `"io"`, `"limit"` and `"import"` likewise; kind `"other"`
  is plain `Error`). Any other thrown value (`throw 42;`, `error("text")`) belongs to no
  class: only an untyped catch takes it.
- A typed clause binds an **error object**: for a language error, a new instance of the
  built-in class whose `message` is the error message. An **untyped** `catch (e)` still
  binds the thrown value, or the message string of a language error, as before.
- **Error objects know where they came from.** The first time a `try` catches an error object
  (an instance of `Error` or a subclass, whether thrown by the program or made for a language
  error), it gets two fields: `line`, the line the error was raised on (a number), and `trace`,
  an array of strings, innermost first, exactly like `info["trace"]`:

  ```
  def inner() { throw ValueError("bad value"); }
  def outer() { inner(); }
  try { outer(); } catch (e: ValueError) {
      print e.line;       // 1
      print e.trace;      // [[line 1] in inner(), [line 2] in outer(), [line 3] in script]
  }
  ```

  - They are filled in **once**: an object that already has a field called `line` or `trace` (an
    earlier catch set it, or the class does, as in a `ParseError` with its own `line`) keeps it.
    So `throw e;` from a catch keeps where the error started, and so does an error that passed
    through a `finally`. Throwing the *same object* again later keeps its first line too.
  - `e.trace` is its own array, not the one in `info`. A value that is not an `Error` object
    (`throw 42;`, a plain class instance, the message string an untyped catch gets for a language
    error) is left alone.
  - An error that nothing catches reports the same line and trace on stderr as before.
- A catch without a type catches every error, so it must be the last clause
  (`A catch without a type catches every error, so it must be the last catch.`).
- If no clause matches, the error carries on outward unchanged, with its stack trace,
  and a `finally` still runs.
- The class after `:` is an ordinary expression, evaluated when an error is being handled.
  If it is not a class: `A catch type must be a class.` (kind `"type"`).
- Imported files share the importer's error classes, so a typed catch recognises an error
  made anywhere.

### Finally

```
try {
    // ...
} catch (e) {
    // ...
} finally {
    // runs last, whatever happened above
}
```

`finally` may follow a `catch`, or replace it: `try { ... } finally { ... }`
has no catch, so an error still travels outward, after the `finally` block has
run. A `try` needs at least one of the two.

- **It always runs**, after the `try` block (and the `catch` block, if it ran),
  however they ended: normally, by an error, or by `return`, `break` or
  `continue`.
- **Order.** An error in the `try` goes to the `catch` first, then the `finally`
  runs. An error in the `catch` block runs the `finally` and then travels on.
- **What happens next is whatever was happening.** After the `finally` block, a
  pending error is raised again with its original line, kind and stack trace (a
  `catch (e, info)` further out sees them as if the `finally` had not been
  there), a pending `return` returns, and a pending `break` or `continue` does
  its job. A `return` value is worked out *before* the `finally` runs, so the
  block cannot change it, though it can change variables the value came from.
- **A `finally` can override.** An error, a `return`, a `break` or a `continue`
  inside a `finally` block replaces whatever was pending: `return` in a
  `finally` swallows an error, and an error in a `finally` replaces the
  original one. This is rarely what you want; it is also how Java and
  JavaScript behave.
- **Several levels.** With `try` blocks nested, a `return` or `break` runs each
  `finally` it leaves, innermost first. A loop *inside* a `try` can `break`
  without running that `try`'s `finally`.
- **Scope.** The `finally` block is its own scope: it cannot see variables
  declared in the `try` or `catch` block.
- `finally` is a reserved word.

```
def readConfig(path) {
    var text = nil;
    try {
        text = readFile(path);
        return toNumber(text);
    } catch (e) {
        print "could not use " + path + ": " + e;
        return nil;
    } finally {
        print "done with " + path;
    }
}
```

### Line and stack trace

`catch (e, info) { ... }` gives the handler a second variable describing the
error. It is a map with three entries:

- `info["kind"]`: what sort of error it is, a string (see "Error kinds" below).
- `info["line"]`: the line the error was raised on (for `error(value)` and for
  errors from built-ins, the line of the call).
- `info["trace"]`: an array of strings, innermost frame first, one per function
  call still running when the error was raised, ending with `script`.

```
def inner(x) { return len(x); }
def outer(x) { return inner(x); }

try {
    outer(5);
} catch (e, info) {
    print e;                      // Expected a string argument.
    print info["line"];           // 1
    for (var entry in info["trace"]) print entry;
    // [line 1] in inner()
    // [line 2] in outer()
    // [line 5] in script
}
```

- Each entry reads `[line N] in WHERE`, where `N` is the line that frame was
  executing and `WHERE` is `name()` for a function or method (a constructor is
  `init()`), `<fn>` for an anonymous function, `module file.mylang` for the
  top-level code of an imported file, and `script` for the main file. A
  built-in that calls back into your code (`map`, `sort`, ...) is not a frame of
  its own: the callback's frame sits directly above the one that called the
  built-in.
- The trace is the whole stack when the error was raised, including the
  functions *above* the `try` that caught it.
- A trace of more than 21 frames (deep recursion) keeps the innermost 10 and the
  outermost 10, with one entry `... N more frames ...` between them.
- The two names must differ (`The two catch variables must have different
  names.`). `catch (e)` works as before and costs nothing extra.
- A trace names no files: a line number belongs to the file of the frame it is
  in, which is the one named by the nearest `module ...` entry below it (or the
  main script).

### Sets

`Set` is a built-in class (defined, like `Error`, by a prelude in mylang itself, so both
engines behave the same and a program can subclass it). A set holds **distinct** values;
the elements must be strings, numbers or booleans, the same things a map can be keyed by
(anything else is `Map keys must be strings, numbers or booleans.`).

```
var s = Set([3, 1, 2, 3]);       // from an array (a string gives its characters, a map its keys)
print s;                          // Set{1, 2, 3}
print s.size;                     // 3   (a property, not a call)
s.add(4);                         // true: it was new
s.add(4);                         // false: it was already there
s.remove(1);                      // true
print s.has(2);                   // true
print s.union(Set([9]));          // Set{2, 3, 4, 9}
```

| Member | Result |
|---|---|
| `Set()` / `Set(items)` | a new set, empty or holding the elements of an array, the characters of a string or the keys of a map |
| `s.size` | the number of elements |
| `s.isEmpty()` | whether there are none |
| `s.has(x)` | whether `x` is in the set |
| `s.add(x)` / `s.remove(x)` | change the set in place; each returns whether anything changed |
| `s.clear()` | removes everything |
| `s.values()` | the elements as a new array, in a fixed order: booleans (`false` first), numbers ascending, then strings bytewise |
| `s.copy()` | a new set with the same elements |
| `a.union(b)` / `a.intersection(b)` / `a.difference(b)` | a **new** set; neither operand changes. `b` must be a set |
| `a.isSubsetOf(b)` / `a.equals(b)` | whether every element of `a` is in `b` / whether both hold exactly the same elements |

- A set prints as `Set{1, 2, 3}` (a subclass prints with its own name) with its elements
  in the `values()` order, **not** the order they were added. It works inside arrays,
  maps and `"${...}"`.
- `==` on sets compares **identity**, like any two instances: use `a.equals(b)`.
- A set is not iterable itself: write `for (var x in s.values()) { ... }`.
- `type(s)` is `"instance"`. The elements live in a map in the field `items`; use the
  methods rather than that field.
- The class is defined in every file, and an imported file shares the importer's `Set`.
  A program may define its own `class Set` (or a variable of that name): it simply
  hides the built-in one in that file.

### Error kinds

`info["kind"]` lets a handler tell errors apart without comparing message text:

| Kind | What went wrong | Examples |
|---|---|---|
| `"type"` | a value of the wrong type | `jsonStringify(print)`, `Set([[1]])`, `1 + "a"`, `-"a"`, spreading a non-array (`f(...5)`, `[...5]`) or a non-map (`{...[1]}`), `len(5)`, calling a number, `[1]["a"]`, `for (var x in 42)`, `nil[0]`, `s[0] = "x"` on a string |
| `"value"` | the right type, but a value the operation can't accept | `jsonParse("[1,")`, `jsonStringify(1, 99)`, `1 / 0`, `1 % 0`, `sqrt(-1)`, `randomInt(5, 1)`, `split(s, "")`, `replace(s, "", x)`, a NaN map key, `range(0, 5, 0)`, `chr(-1)`, `ord("ab")` |
| `"range"` | a position that does not exist | `[1, 2][5]`, `"abc"[9]`, `pop([])`, `exit(3000000000)` |
| `"key"` | a map key that is not there | `{"a": 1}["b"]` |
| `"name"` | a name that is not defined | an undefined variable, property or method |
| `"arity"` | the wrong number of arguments | `len()`, calling a two-parameter function with one argument |
| `"io"` | a file or folder operation failed | `readFile("missing.txt")`, writing into a missing folder, `listDir` of a file, `removeDir` of a full folder |
| `"limit"` | an internal limit was reached | calls nested more than 1000 deep (`def f() { return f(); }`), `range(0, 1e9)` |
| `"import"` | an import failed | a file that cannot be opened or compiled, a circular import |
| `"user"` | raised by `error(value)`, `throw` or `assert`, with any value (an `assert` raises an `AssertionError` object) | `error("boom")`, `error(42)`, `assert(false)` |
| `"other"` | anything else (internal errors) | |

- A `"user"` error stays `"user"` whatever its message says: `error("Division by
  zero.")` is not a `"value"` error. A handler that catches a language error and
  rethrows its message with `error(e)` makes it a `"user"` error.
- The kind is worked out from the beginning of the error's message, by one
  table shared by both engines (`src/util/error_kind.h`), so a message has the
  same kind in either. The messages themselves are not part of this promise,
  but their kinds are.

An **uncaught** error prints the same entries after its first line, indented, but
only when it was raised inside a function or an imported file (at the top level
of the script the first line already says everything):

```
[line 3] Runtime error: uncaught
  [line 3] in c()
  [line 2] in b()
  [line 1] in a()
  [line 4] in script
```

## Not yet implemented

Each of these was checked against both engines. A script that uses one gets
a parse error, or "Undefined variable" for the names that are not keywords.

- **Beyond whole-file I/O:** no reading a file a piece at a time, no binary
  mode or seeking, no recursive folder delete or copy, no file sizes or dates.
  `readFile` holds the whole file in memory.
- **Map keys that are `nil`, arrays, maps, functions or instances.** Only strings,
  numbers and booleans can be keys.
- **Operators and syntax:** no prefix `++x` and no `x++` inside an expression
  (only as a statement); no bitwise operators; no floor-division operator (`//`
  starts a comment: use `floor(a / b)`); no slice steps (`a[::2]`) and no
  assigning to a slice.