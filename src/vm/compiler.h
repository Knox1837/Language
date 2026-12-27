// compiler.h: a single-pass Pratt parser that reads tokens (reusing the existing Lexer/Token from src/lexer/) and emits bytecode directly into a Chunk, with no separate AST step.
#pragma once
#include <vector>
#include <string>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include "../lexer/token.h"
#include "chunk.h"
#include "vm_function.h"

// One tracked local variable: its name (for resolving references to it) and the scope depth it was declared at (used to know which locals to discard when a block ends). 
struct LocalVar {
    Token name;
    int depth;
    bool isCaptured = false; // true once some NESTED function's closure captures this local as an upvalue — controls whether leaving its scope emits OP_CLOSE_UPVALUE (heap-preserve it) or a plain OP_POP (just discard it)
};

// Describes ONE upvalue a function captures, recorded at compile time.
struct UpvalueInfo {
    uint8_t index;
    bool isLocal;
};

// What kind of function body is being compiled. A METHOD or INITIALIZER has the receiver (`this`) in slot 0 instead of its own closure, and an INITIALIZER always returns it.
enum class FunctionType { SCRIPT, FUNCTION, METHOD, INITIALIZER };

// One loop that is currently being compiled, so `break` and `continue` inside its body know where to go.
struct LoopInfo {
    int scopeDepth;                    // scope depth of the loop itself; locals declared DEEPER than this belong to the body and must be discarded when a break/continue leaves it
    size_t continueTarget;             // where `continue` jumps back to: the condition for a while loop, the increment clause for a for loop that has one
    std::vector<size_t> breakJumps;    // forward jumps emitted by `break`, patched to land just after the loop
    int tryDepth = 0;                  // how many try bodies were open when the loop began: a break/continue inside the body unregisters the handlers of every try it leaves (those deeper than this)
    bool forwardContinue = false;      // a do-while loop: its condition comes AFTER the body, so `continue` can't jump back to a known place; it jumps forward (continueJumps), to the condition
    std::vector<size_t> continueJumps; // those forward jumps, patched to land on the condition check
    bool isSwitch = false;             // this entry is a switch, not a loop: `break` targets it, `continue` skips past it to the enclosing loop (continueTarget is unused)
};

// One try statement WITH a finally that is being compiled, so every way of leaving it (break, continue, return) knows to run the finally block on the way out. The finally block is compiled once, as a subroutine after the try and catch code, and each exit calls it with OP_CALL_FINALLY.
struct FinallyInfo {
    int tryDepthBefore;              // handlers registered outside this try: a jump that leaves it pops back down to this many
    size_t localCount;               // locals.size() once the three hidden slots are declared: locals at or above this index belong to the try or catch body and are discarded before the subroutine is called
    size_t retvalSlot;               // the first of the three hidden slots (" retval", " error", " errinfo"): where a `return` parks its value while the finally runs
    std::vector<size_t> callSites;   // the OP_CALL_FINALLY operands to patch to the subroutine's address
};

// Compile-time state for ONE function currently being compiled (the top-level script is FunctionState #0). 
// Kept on a stack in Compiler so entering a nested function declaration is just push-a-new-one, compile its body, pop back to the enclosing state.
struct FunctionState {
    std::shared_ptr<VMFunction> function;
    std::vector<LocalVar> locals;
    std::vector<UpvalueInfo> upvalues;
    int scopeDepth = 0;
    bool reportedConstantOverflow = false; // so a function that runs out of constants gets ONE error message, not one per extra constant
    FunctionType type = FunctionType::SCRIPT;
    int tryDepth = 0;                 // try BODIES currently open at this point of the code (a catch body is not inside its handler)
    std::vector<LoopInfo> loops = {}; // loops enclosing the current position in THIS function, innermost last (a loop outside a function does not make `break` legal inside it)
    std::vector<FinallyInfo> finallies = {}; // try statements with a finally whose try or catch body encloses the current position, innermost last
};

class Compiler {
public:
    // Compiles `source` into a top-level VMFunction (name "<script>", arity 0) and returns it, or nullptr on a syntax error (with messages already printed to stderr)  mirroring the tree-walker's parser reporting to stderr and continuing rather than throwing, so one bad line doesn't stop the whole compile.
    std::shared_ptr<VMFunction> compile(const std::string& source, bool internalNames = false); // internalNames: the source may use `$name` hidden builtins (only the prelude does)

private:
    std::vector<Token> tokens;
    size_t current = 0;
    bool hadError = false;

    std::vector<FunctionState> functionStack;

    // One entry per class declaration currently being compiled (innermost last); the flag says whether that class has a superclass.
    std::vector<bool> classStack;
    bool nextFunctionIsGetter = false; // set by getter() just before functionBody(); functionBody copies it into the new VMFunction and clears it at once, so a function nested in the getter is not flagged
    bool inStaticMethod = false; // compiling a `static` method body (or a function nested in one): `this` and `super` mean nothing there
    FunctionState& current_() { return functionStack.back(); } // the function currently being compiled into
    Chunk& currentChunk() { return current_().function->chunk; }

    // Precedence levels, lowest to highest. ASSIGNMENT sits below TERM so that e.g. parsing the right-hand side of "x = 1 + 2" correctly consumes the whole "1 + 2" rather than stopping after "1".
    enum class Precedence {
        NONE,
        ASSIGNMENT, // =
        CONDITIONAL, // ?:  (right-associative)
        OR,         // or
        AND,        // and
        EQUALITY,   // == !=
        COMPARISON, // < > <= >=
        TERM,       // + -
        FACTOR,     // * /
        UNARY,      // -x !x
        POWER,      // **  (right-associative, binds tighter than a unary minus on its left: -2 ** 2 is -(2 ** 2))
        CALL,       // . ()
        PRIMARY
    };

    // Prefix/infix rules take a `canAssign` flag: true only when the expression being parsed could legally be an assignment target
    using ParseFn = void (Compiler::*)(bool canAssign);
    struct ParseRule {
        ParseFn prefix;
        ParseFn infix;
        Precedence precedence;
    };
    static const ParseRule& getRule(TokenType type);

    void parsePrecedence(Precedence precedence);
    void expression();
    void statementExpression(TokenType terminator); // like expression(), but the one place a trailing "++" / "--" is allowed; `terminator` (";" or ")") is the token that ends the statement or the for-increment clause
    size_t findTrailingIncDec(TokenType terminator) const; // index of a "++" / "--" token that sits right before the terminator at nesting depth 0, or NO_INCDEC
    static constexpr size_t NO_INCDEC = static_cast<size_t>(-1);
    size_t incDecAt = NO_INCDEC; // the token index of the one "++" / "--" the statement being compiled may use; the target's accessor (variable, ".", "[") consumes it exactly like `+=`
    int parseDepth = 0;          // how many parsePrecedence() calls are active right now
    int incDecDepth = -1;        // the parseDepth of the statement's OUTERMOST parsePrecedence(): only an accessor running at exactly this depth is the whole statement's target. `x = y++` and `-x++` reach `y` / `x` one level deeper, so they are refused.
    bool atIncDec() const { return current == incDecAt && parseDepth == incDecDepth; }
    void declaration();
    void varDeclaration();
    void functionDeclaration();
    void classDeclaration();
    void importDeclaration(); // import "path" as name;  ->  OP_IMPORT, then the alias is defined like a `var`
    void staticField(std::unordered_set<std::string>& fieldNames, const std::unordered_set<std::string>& staticMethodNames); // `static` already consumed: name ["=" expression] ";", then OP_STATIC_FIELD
    void skipStaticField();   // pass 1 of a class body: steps over a static field (it is compiled in pass 2, after every method)
    void skipClassMember();   // pass 2: steps over a method, getter, setter or static method
    void doWhileStatement();  // `do` already consumed: statement "while" "(" expression ")" ";"
    void staticMethod(); // `static` already consumed: name "(" params ")" "{" body "}", then OP_STATIC_METHOD
    void method(bool getter, bool setter, std::unordered_map<std::string, bool>& instanceNames, std::unordered_set<std::string>& setterNames); // one method inside a class body (`get` already consumed when `getter`): name "(" params ")" "{" body "}", then OP_METHOD. `instanceNames` holds the method and getter names declared so far in this class (name -> is a getter): a name can't be both
    void functionBody(const std::string& name, FunctionType type = FunctionType::FUNCTION, const std::string& kind = "function", bool anonymous = false); // parses "(" params ")" "{" body "}" into a NEW FunctionState; `kind` only words the error messages, and `anonymous` (a function expression) words the missing-"(" message
    void emitReturn();  // the implicit return at the end of a body: `this` for an initializer, nil for everything else
    void statement();
    void printStatement();
    void returnStatement();
    void expressionStatement();
    void block();       // "{" declaration* "}"
    void beginScope();
    void endScope();
    void ifStatement();
    void switchStatement();
    void switchClauseBody();  // the statements of one case/default clause, in their own scope
    void whileStatement();
    void breakStatement();    // "break" ";"     -> discard the body's locals, jump past the loop
    void continueStatement(); // "continue" ";" -> discard the body's locals, jump to the next iteration
    void emitLoopLocalsCleanup(int loopScopeDepth); // emits the pops / upvalue-closes for every local deeper than loopScopeDepth WITHOUT forgetting them (code after the jump is still compiled in their scope)
    void throwStatement();    // "throw" expression ";"
    void catchClauses();      // all the catch clauses of a try that has several or a typed one: the error value and info map are two hidden locals; each typed clause tests them with OP_CATCH_MATCH; OP_RETHROW when none matched
    void tryStatement();      // "try" block ( "catch" "(" IDENTIFIER ( "," IDENTIFIER )? ")" block )? ( "finally" block )?
    // What follows the try block that starts at the current token, found by skipping braces, since `break` and `return` inside the try body are compiled before the catch and finally are reached.
    struct TryShape { bool hasCatch; bool hasFinally; bool multi; }; // multi: more than one catch clause, or a typed one (compiled by catchClauses())
    TryShape scanTryShape() const;
    // What a break/continue/return does to leave for a target: `mode` says which. Runs the finally of every try it leaves, innermost first.
    enum class ExitMode { JUMP, RETURN_VALUE, RETURN_THIS };
    void emitExit(int targetScopeDepth, int targetTryDepth, ExitMode mode);
    void emitHandlerPops(int downToTryDepth); // OP_POP_HANDLER for every try body open now that was not open at `downToTryDepth`: a break/continue is leaving them
    void forStatement();
    void forInStatement(); // the rest of "for (var x in xs) body" once the "(" is consumed
    bool checkAhead(int offset, TokenType type) const; // is the token `offset` places after the current one this type? (false past the end)

    // Variable-declaration helpers, split out so varDeclaration() can stay agnostic about whether it's declaring a global or a local the split happens here based on scopeDepth.
    void declareVariable(const Token& name);       // records a LOCAL in the current FunctionState (no-op at global scope)
    void markInitialized();                         // marks the most recently declared local as ready to reference
    void defineVariable(size_t globalConstant);    // emits the actual OP_DEFINE_GLOBAL, or (for a local) just calls markInitialized()
    int resolveLocal(FunctionState& state, const Token& name); // returns a local's stack slot, or -1 if not a local

    // Recursively walks OUTWARD through enclosing functions to see if any of them have a local with the given name, returning its upvalue index if so, or -1 if not.
    int resolveUpvalue(int functionIndex, const Token& name);

    // Registers (or reuses, if already registered) an upvalue capture for the function at `functionIndex`, returning its index in that function's own upvalues list.
    int addUpvalue(int functionIndex, uint8_t index, bool isLocal);

    // Prefix/infix parse rules — each assumes the relevant token was just consumed (`previous()`), and emits bytecode for it.
    void number(bool canAssign);
    void stringLiteral(bool canAssign);
    void literal(bool canAssign);    // true / false / nil
    void grouping(bool canAssign);
    void unary(bool canAssign);
    void binary(bool canAssign);
    void power(bool canAssign);        // the infix "**"
    void variable(bool canAssign);
    void namedVariable(const Token& name, bool canAssign); // variable() for an explicit token, so `this` and `super` can reuse the local/upvalue/global resolution
    void thisExpr(bool canAssign);   // the prefix `this`
    void superExpr(bool canAssign);  // the prefix `super`, which must be followed by ".method"
    void functionExpression(bool canAssign); // the prefix `def`: an anonymous function, def(params) { body }
    void and_(bool canAssign);
    void conditional(bool canAssign); // infix "?": condition ? thenExpr : elseExpr
    void or_(bool canAssign);
    void call(bool canAssign);       // the infix "(" that turns a primary expression into a function call
    void arrayLiteral(bool canAssign);
    bool literalHasSpread() const; // after a literal's opening "[" or "{": is there a `...` directly inside it (not in a nested bracket)? // the prefix "[":  [a, b, c]
    void mapLiteral(bool canAssign);   // the prefix "{":  {"a": 1, "b": 2}  (a "{" at the START of a statement is a block, handled in statement())
    void index(bool canAssign);        // the infix "[":   a[i], a[i] = v, a[i] += v
    void dot(bool canAssign);          // the infix ".":   property access (a.push)

    uint8_t argumentList(bool& hasSpread); // "(" (["..."] expression ("," ["..."] expression)*)? ")" -- returns the argument count; sets hasSpread when some argument is `...expr` (the count is then not meaningful: the arguments were gathered into one array instead)

    // Reads a variable name from `name`, adds it to the constant pool as a string, and returns its constant index
    size_t identifierConstant(const Token& name);

    // Adds `value` to the current function's constant pool (reusing an equal number or string already there) and returns its index.
    // If the pool (65536 entries) is full, reports "Too many constants in one function." (once per function) and returns 0; the compile has failed by then, so that bytecode never runs.
    size_t makeConstant(VMValue value);

    // token-stream helpers (same shape as the tree-walker's Parser)
    const Token& peek() const;
    const Token& previous() const;
    bool isAtEnd() const;
    Token advance();
    bool check(TokenType type) const;
    bool match(TokenType type);
    void consume(TokenType type, const std::string& message);
    void errorAt(const Token& token, const std::string& message);

    // bytecode emission helpers
    void emitByte(uint8_t byte);
    void emitByte(OpCode op);
    void emitConstant(VMValue value);
    // Emits `op` followed by a constant-pool index: one operand byte, or OP_WIDE before the op and a 2-byte operand when the index is above 255.
    void emitConstantOp(OpCode op, size_t constantIndex);
    int currentLine() const;

    // Emits a jump instruction with a 2-byte PLACEHOLDER offset, and returns the byte position of that placeholder so it can be fixed up later via patchJump() once the real distance is known.
    size_t emitJump(OpCode jumpOp);

    // Backpatches the jump at `jumpPlaceholderOffset` to land at the CURRENT position in the bytecode (i.e. "jump to right here").
    void patchJump(size_t jumpPlaceholderOffset);

    // Emits OP_LOOP with the (already known, since it's backward) distance back to `loopStartOffset`.
    void emitLoop(size_t loopStartOffset);
};