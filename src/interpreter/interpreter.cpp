// interpreter.cpp: walks the AST and actually executes it. 
// Expressions are evaluated to a Value; statements are executed for their side effects (printing, defining variables, branching, looping).
#include "interpreter.h"
#include "user_function.h"
#include "return_exception.h"
#include "lox_class.h"
#include "lox_instance.h"
#include "array_object.h"
#include "map_object.h"
#include "array_methods.h"
#include "map_methods.h"
#include "module_loader.h"
#include "module_object.h"
#include "call_stack.h"
#include "../util/trace.h"
#include "../util/error_kind.h"
#include "../util/error_classes.h"
#include "../util/indexing.h"
#include "../lexer/lexer.h"
#include "../parser/parser.h"
#include "../stdlib/stdlib.h"
#include <iostream>
#include <cmath>

Interpreter::Interpreter(const Interpreter* errorClassesFrom) {
    environment = std::make_shared<Environment>(); // the global scope
    registerStdlib(environment); // clock, abs, sqrt, len, upper, input, etc.

    if (errorClassesFrom) {
        // An imported file's interpreter shares the importer's error classes, so an error object made in either is of the one `Error` and a typed catch recognises it.
        errorClasses = errorClassesFrom->errorClasses;
        for (const char* name : kPreludeClassNames) {
            environment->define(name, Value{std::static_pointer_cast<Callable>(errorClasses.at(name))});
        }
    } else {
        installErrorClasses();
    }
}

Value Interpreter::makeErrorObject(const std::string& className, Value message) {
    auto found = errorClasses.find(className);
    if (found == errorClasses.end()) return message;
    auto object = std::make_shared<LoxInstance>(found->second);
    object->setField("message", std::move(message));
    return Value{object};
}

void Interpreter::describeErrorObject(const Value& value, int line, const std::vector<TraceEntry>& trace) {
    auto* instance = std::get_if<std::shared_ptr<LoxInstance>>(&value);
    auto base = errorClasses.find("Error");
    if (!instance || base == errorClasses.end() || !(*instance)->getClass()->isSubclassOf(base->second.get())) return;
    if (!(*instance)->hasField("line")) (*instance)->setField("line", Value{static_cast<double>(line)});
    if (!(*instance)->hasField("trace")) {
        auto lines = std::make_shared<ArrayObject>();
        for (const std::string& text : formatTrace(trace)) lines->elements.push_back(text);
        (*instance)->setField("trace", Value{lines});
    }
}

// Defines Error and its subclasses by running the prelude (mylang source, see util/error_classes.h), then remembers the classes by name.
void Interpreter::installErrorClasses() {
    Lexer lexer(errorPreludeSource());
    lexer.allowInternalNames();
    Parser parser(lexer.scanTokens());
    preludeStatements = parser.parse();
    run(preludeStatements);
    for (const char* name : kPreludeClassNames) {
        Value value = environment->get(Token(TokenType::IDENTIFIER, name, 0));
        errorClasses[name] = std::dynamic_pointer_cast<LoxClass>(std::get<std::shared_ptr<Callable>>(value));
    }
}

Interpreter::~Interpreter() = default; // must live here, not the header — see interpreter.h's comment

void Interpreter::setModuleBaseDir(const std::string& dir) {
    moduleLoader = std::make_shared<ModuleLoader>(dir);
}

void Interpreter::setSharedModuleLoader(std::shared_ptr<ModuleLoader> loader) {
    moduleLoader = std::move(loader);
}

namespace {
Interpreter* activeInterpreter = nullptr; // constant-initialized, so safe however static initialization is ordered

// Makes an interpreter the active one for as long as it lives, and puts the previous one back (also when an error passes through): an import runs its file in its own interpreter, nested in the importer's.
struct ActiveInterpreterScope {
    Interpreter* saved;
    explicit ActiveInterpreterScope(Interpreter* interpreter) : saved(activeInterpreter) { activeInterpreter = interpreter; }
    ~ActiveInterpreterScope() { activeInterpreter = saved; }
};
}

Interpreter* Interpreter::active() { return activeInterpreter; }

void Interpreter::run(const std::vector<StmtPtr>& statements) {
    ActiveInterpreterScope activeScope(this);
    for (const auto& stmt : statements) {
        if (!stmt) continue; // a failed declaration() during parsing leaves a null entry
        execute(*stmt);
    }
}

// The stack as it stands when an error is raised on `errorLine`: innermost frame first, ending with the main script. Each frame's current line is the line of the call made from it, which the frame ABOVE it recorded.
static std::vector<TraceEntry> currentTrace(int errorLine) {
    const std::vector<CallInfo>& stack = callStack();
    std::vector<TraceEntry> entries;
    int line = errorLine;
    for (size_t i = stack.size(); i-- > 0;) {
        entries.push_back(TraceEntry{line, stack[i].where});
        line = stack[i].callLine;
    }
    entries.push_back(TraceEntry{line, "script"});
    return entries;
}

bool Interpreter::interpret(const std::vector<StmtPtr>& statements) {
    ActiveInterpreterScope activeScope(this); // still active while the error below is described: a toString() may run then
    std::optional<RuntimeError> failure; // the catch block only copies the error; everything else happens after it (see runTryCatch)
    try {
        run(statements);
    } catch (const RuntimeError& error) {
        failure = error;
    }
    if (!failure) return true;

    const RuntimeError& error = *failure;
    // The trace is printed only when the error happened inside a function or an import: for one at the top level of the script it would only repeat the line above. It is read now, before any toString() below runs.
    std::vector<std::string> traceLines;
    if (!callStack().empty()) traceLines = formatTrace(currentTrace(error.token.line));

    std::string text = error.what();
    if (error.thrown && std::holds_alternative<std::shared_ptr<LoxInstance>>(*error.thrown)) {
        // A thrown instance prints through its toString(), if its class has one. That is user code running with the error already set aside: if it fails as well, the plain text stands.
        std::optional<std::string> described;
        try {
            described = stringifyValue(*error.thrown);
        } catch (const RuntimeError&) {
        }
        if (described) text = *described;
    }

    std::cerr << "[line " << error.token.line << "] Runtime error: " << text << "\n";
    for (const std::string& line : traceLines) std::cerr << "  " << line << "\n";
    callStack().clear(); // nothing is running any more; a later REPL line starts clean
    return false;
}

Value Interpreter::evaluate(Expr& expr) {
    expr.accept(*this);
    return result;
}

void Interpreter::execute(Stmt& stmt) {
    stmt.accept(*this);
}

namespace {
// Puts the interpreter's current scope back when it goes out of scope, however that happens (normally, a runtime error, a `return`). A destructor rather than `catch (...) { restore; throw; }`: a catch-and-rethrow in every block of a deep recursion piles up on the stack on Windows while an error unwinds (see CallFrameScope in call_stack.h).
struct EnvironmentRestorer {
    std::shared_ptr<Environment>& slot;
    std::shared_ptr<Environment> saved;
    ~EnvironmentRestorer() { slot = std::move(saved); }
};
}

void Interpreter::executeBlock(const std::vector<StmtPtr>& statements, std::shared_ptr<Environment> newEnv) {
    EnvironmentRestorer restore{environment, environment}; // (the scope to put back, even if a runtime error/return propagates)
    environment = std::move(newEnv);
    for (const auto& stmt : statements) {
        if (!stmt) continue;
        execute(*stmt);
        if (loopSignal != LoopSignal::NONE) break; // a `break`/`continue` ran: skip the rest of this block, leave the loop to the caller
    }
}

Value Interpreter::evaluateIn(Expr& expr, std::shared_ptr<Environment> env) {
    EnvironmentRestorer restore{environment, environment};
    environment = std::move(env);
    return evaluate(expr);
}

// expressions

void Interpreter::visitLiteralExpr(Literal& expr) {
    result = fromLiteral(expr.value);
}

void Interpreter::visitGroupingExpr(Grouping& expr) {
    result = evaluate(*expr.expression);
}

void Interpreter::visitUnaryExpr(Unary& expr) {
    Value right = evaluate(*expr.right);

    switch (expr.op.type) {
        case TokenType::MINUS:
            checkNumberOperand(expr.op, right);
            result = -std::get<double>(right);
            return;
        case TokenType::BANG:
            result = !isTruthy(right);
            return;
        default:
            break; // unreachable if the parser only ever builds valid unary ops
    }
}

// Shared arithmetic logic for +, -, *, **, /, % - used by both plain binary expressions (a + b) and compound assignment (a += b), so the two stay perfectly consistent and this logic isn't duplicated.
Value Interpreter::applyArithmeticOp(TokenType op, const Token& opToken, const Value& left, const Value& right) {
    switch (op) {
        case TokenType::MINUS:
            checkNumberOperands(opToken, left, right);
            return std::get<double>(left) - std::get<double>(right);
        case TokenType::SLASH:
            checkNumberOperands(opToken, left, right);
            if (std::get<double>(right) == 0.0) {
                throw RuntimeError(opToken, "Division by zero.");
            }
            return std::get<double>(left) / std::get<double>(right);
        case TokenType::STAR:
            checkNumberOperands(opToken, left, right);
            return std::get<double>(left) * std::get<double>(right);
        case TokenType::STAR_STAR:
            checkNumberOperands(opToken, left, right);
            return std::pow(std::get<double>(left), std::get<double>(right)); // exactly pow()
        case TokenType::PERCENT:
            checkNumberOperands(opToken, left, right);
            if (std::get<double>(right) == 0.0) {
                throw RuntimeError(opToken, "Modulo by zero.");
            }
            // fmod (not integer %) since the language's only numeric type is double matches how JS's % works, including taking the sign of the dividend for negative operands
            return std::fmod(std::get<double>(left), std::get<double>(right));
        case TokenType::PLUS:
            // '+' overloads: number+number adds, string+string concatenates
            if (std::holds_alternative<double>(left) && std::holds_alternative<double>(right)) {
                return std::get<double>(left) + std::get<double>(right);
            }
            if (std::holds_alternative<std::string>(left) && std::holds_alternative<std::string>(right)) {
                return std::get<std::string>(left) + std::get<std::string>(right);
            }
            // string + instance (or instance + string) joins the instance's toString() text; an instance without one, or two instances, is still an error
            if (std::holds_alternative<std::string>(left) && hasToStringInstance(right)) {
                return std::get<std::string>(left) + instanceText(opToken, right);
            }
            if (hasToStringInstance(left) && std::holds_alternative<std::string>(right)) {
                return instanceText(opToken, left) + std::get<std::string>(right);
            }
            throw RuntimeError(opToken, "Operands must be two numbers or two strings.");
        default:
            throw RuntimeError(opToken, "Not a valid arithmetic operator."); // unreachable in practice
    }
}

void Interpreter::visitBinaryExpr(Binary& expr) {
    Value left = evaluate(*expr.left);
    Value right = evaluate(*expr.right);

    switch (expr.op.type) {
        case TokenType::MINUS:
        case TokenType::SLASH:
        case TokenType::STAR:
        case TokenType::STAR_STAR:
        case TokenType::PERCENT:
        case TokenType::PLUS:
            result = applyArithmeticOp(expr.op.type, expr.op, left, right);
            return;
        case TokenType::GREATER:
            checkOrderedOperands(expr.op, left, right);
            if (std::holds_alternative<std::string>(left)) {
                // bytewise, like sort() and map key order
                result = std::get<std::string>(left).compare(std::get<std::string>(right)) > 0;
            } else {
                result = std::get<double>(left) > std::get<double>(right);
            }
            return;
        case TokenType::GREATER_EQUAL:
            checkOrderedOperands(expr.op, left, right);
            if (std::holds_alternative<std::string>(left)) {
                // bytewise, like sort() and map key order
                result = std::get<std::string>(left).compare(std::get<std::string>(right)) >= 0;
            } else {
                result = std::get<double>(left) >= std::get<double>(right);
            }
            return;
        case TokenType::LESS:
            checkOrderedOperands(expr.op, left, right);
            if (std::holds_alternative<std::string>(left)) {
                // bytewise, like sort() and map key order
                result = std::get<std::string>(left).compare(std::get<std::string>(right)) < 0;
            } else {
                result = std::get<double>(left) < std::get<double>(right);
            }
            return;
        case TokenType::LESS_EQUAL:
            checkOrderedOperands(expr.op, left, right);
            if (std::holds_alternative<std::string>(left)) {
                // bytewise, like sort() and map key order
                result = std::get<std::string>(left).compare(std::get<std::string>(right)) <= 0;
            } else {
                result = std::get<double>(left) <= std::get<double>(right);
            }
            return;
        case TokenType::EQUAL_EQUAL:
            result = isEqual(left, right);
            return;
        case TokenType::BANG_EQUAL:
            result = !isEqual(left, right);
            return;
        default:
            break; // unreachable if the parser only ever builds valid binary ops
    }
}

void Interpreter::visitVariableExpr(Variable& expr) {
    result = environment->get(expr.name);
}

void Interpreter::visitAssignExpr(Assign& expr) {
    Value value = evaluate(*expr.value);
    environment->assign(expr.name, value);
    result = value; // assignment is itself an expression: x = (y = 5) works
}

void Interpreter::visitLogicalExpr(Logical& expr) {
    Value left = evaluate(*expr.left);

    // Short-circuit: only evaluate the right side if actually needed
    if (expr.op.type == TokenType::OR) {
        if (isTruthy(left)) { result = left; return; }
    } else { // AND
        if (!isTruthy(left)) { result = left; return; }
    }

    result = evaluate(*expr.right);
}

void Interpreter::visitConditionalExpr(Conditional& expr) {
    // Only the chosen branch runs, so `n != 0 ? 10 / n : 0` never divides by zero.
    if (isTruthy(evaluate(*expr.condition))) {
        result = evaluate(*expr.thenBranch);
    } else {
        result = evaluate(*expr.elseBranch);
    }
}

void Interpreter::visitCallExpr(Call& expr) {
    Value callee = evaluate(*expr.callee);

    std::vector<Value> arguments;
    arguments.reserve(expr.arguments.size());
    for (size_t i = 0; i < expr.arguments.size(); i++) {
        Value argument = evaluate(*expr.arguments[i]);
        if (expr.isSpread.empty() || !expr.isSpread[i]) {
            arguments.push_back(std::move(argument));
            continue;
        }
        // `...xs`: the elements of the array, in place. They are copied out now, so the call can't see a later change to the array.
        if (!std::holds_alternative<std::shared_ptr<ArrayObject>>(argument)) {
            throw RuntimeError(expr.spreadEnd[i], "Can only spread arrays.");
        }
        const auto& elements = std::get<std::shared_ptr<ArrayObject>>(argument)->elements;
        arguments.insert(arguments.end(), elements.begin(), elements.end());
    }

    if (!std::holds_alternative<std::shared_ptr<Callable>>(callee)) {
        throw RuntimeError(expr.paren, "Can only call functions.");
    }

    auto function = std::get<std::shared_ptr<Callable>>(callee);
    if (static_cast<int>(arguments.size()) < function->arity() || static_cast<int>(arguments.size()) > function->maxArity()) {
        throw RuntimeError(expr.paren, arityMessage(function->arity(), function->maxArity(), arguments.size()));
    }

    CallLineScope callLine(expr.paren.line); // what a function entered by this call records as the line it was called from
    if (!function->isNative()) {
        // Errors from user code always carry a real line, so there is nothing to fix up, and no handler here: a catch-and-rethrow in every call of a deep recursion piles up on the stack on Windows while an error unwinds (see CallFrameScope in call_stack.h).
        result = function->call(*this, arguments);
        return;
    }
    try {
        result = function->call(*this, arguments);
    } catch (const RuntimeError& error) {
        // A native has no source token, so it raises its errors with line 0 (error(value) too); give the error the line of THIS call, which is what the VM reports.
        if (error.token.line == 0) {
            if (error.thrown) throw makeThrownError(expr.paren, *error.thrown);
            throw RuntimeError(expr.paren, error.what());
        }
        throw;
    }
}

void Interpreter::visitGetExpr(Get& expr) {
    Value object = evaluate(*expr.object);

    if (std::holds_alternative<std::shared_ptr<LoxInstance>>(object)) {
        CallLineScope callLine(expr.name.line); // a getter runs from here: it records this line as where it was called from
        result = std::get<std::shared_ptr<LoxInstance>>(object)->get(expr.name, *this);
        return;
    }
    if (std::holds_alternative<std::shared_ptr<ArrayObject>>(object)) {
        result = getArrayMethod(std::get<std::shared_ptr<ArrayObject>>(object), expr.name);
        return;
    }
    if (std::holds_alternative<std::shared_ptr<MapObject>>(object)) {
        result = getMapMethod(std::get<std::shared_ptr<MapObject>>(object), expr.name);
        return;
    }
    if (std::holds_alternative<std::shared_ptr<ModuleObject>>(object)) {
        result = std::get<std::shared_ptr<ModuleObject>>(object)->get(expr.name);
        return;
    }
    if (std::holds_alternative<std::shared_ptr<Callable>>(object)) {
        // Class.name reads a static field, or else a static method (a plain function value; an instance's own methods are not reachable this way).
        if (auto klass = std::dynamic_pointer_cast<LoxClass>(std::get<std::shared_ptr<Callable>>(object))) {
            result = getClassProperty(*klass, expr.name);
            return;
        }
    }

    throw RuntimeError(expr.name, "Only instances, classes, arrays, maps, and modules have properties.");
}

Value Interpreter::getClassProperty(LoxClass& klass, const Token& name) {
    if (LoxClass* owner = klass.findStaticFieldOwner(name.lexeme)) return owner->staticFields.at(name.lexeme);
    auto method = klass.findStaticMethod(name.lexeme);
    if (!method) throw RuntimeError(name, "Undefined static method '" + name.lexeme + "'.");
    return Value{std::static_pointer_cast<Callable>(method)};
}

// The class a value is, if it is one (what `Name.x = v` assigns a static field of).
static std::shared_ptr<LoxClass> asClass(const Value& value) {
    if (auto* callable = std::get_if<std::shared_ptr<Callable>>(&value)) return std::dynamic_pointer_cast<LoxClass>(*callable);
    return nullptr;
}

void Interpreter::setClassField(LoxClass& klass, const Token& name, const Value& value) {
    LoxClass* owner = klass.findStaticFieldOwner(name.lexeme);
    if (!owner) throw RuntimeError(name, "Undefined static field '" + name.lexeme + "'."); // a class can't get new fields by assignment, only declare them
    owner->staticFields[name.lexeme] = value;
}

void Interpreter::visitSetExpr(Set& expr) {
    Value object = evaluate(*expr.object);
    if (auto klass = asClass(object)) {
        Value value = evaluate(*expr.value);
        setClassField(*klass, expr.name, value);
        result = value;
        return;
    }
    if (!std::holds_alternative<std::shared_ptr<LoxInstance>>(object)) {
        throw RuntimeError(expr.name, "Only instances have fields.");
    }
    Value value = evaluate(*expr.value);
    {
        CallLineScope callLine(expr.name.line); // a setter runs from here: it records this line as where it was called from
        std::get<std::shared_ptr<LoxInstance>>(object)->set(expr.name, value, *this);
    }
    result = value; // "a.b = c" is itself an expression, same as plain assignment
}

void Interpreter::visitCompoundSetExpr(CompoundSet& expr) {
    // `object` is evaluated exactly ONCE here and reused for both the read (via LoxInstance::get) and the write (via ->set)
    Value object = evaluate(*expr.object);
    if (auto klass = asClass(object)) {
        // Name.count += 1 on a static field
        Value currentValue = getClassProperty(*klass, expr.name);
        Value rhs = evaluate(*expr.value);
        Value newValue = applyArithmeticOp(expr.op.type, expr.op, currentValue, rhs);
        setClassField(*klass, expr.name, newValue);
        result = newValue;
        return;
    }
    if (!std::holds_alternative<std::shared_ptr<LoxInstance>>(object)) {
        throw RuntimeError(expr.name, "Only instances have fields.");
    }
    auto instance = std::get<std::shared_ptr<LoxInstance>>(object);

    CallLineScope callLine(expr.name.line); // (for a getter, as in visitGetExpr)
    Value currentValue = instance->get(expr.name, *this);
    Value rhs = evaluate(*expr.value);
    Value newValue = applyArithmeticOp(expr.op.type, expr.op, currentValue, rhs);

    instance->set(expr.name, newValue, *this);
    result = newValue;
}

void Interpreter::visitThisExpr(This& expr) {
    result = environment->get(expr.keyword);
}

// statements

void Interpreter::visitExpressionStmt(ExpressionStmt& stmt) {
    evaluate(*stmt.expression);
}

void Interpreter::visitPrintStmt(PrintStmt& stmt) {
    Value value = evaluate(*stmt.expression);
    CallLineScope callLine(stmt.keyword.line); // a toString() that runs from here records this line as where it was called from
    std::string text;
    std::optional<RuntimeError> failure; // the catch block only copies the error (a rethrow per level of a toString() that prints `this` would pile up on the stack on Windows, see runTryCatch)
    try {
        text = stringifyValue(value);
    } catch (const RuntimeError& error) {
        failure = error;
    }
    if (failure) {
        // toString() needing arguments or not returning a string is raised with line 0, like a native's error: it gets the line of this print.
        if (failure->token.line == 0) throw RuntimeError(stmt.keyword, failure->what());
        throw *failure;
    }
    std::cout << text << "\n";
}

void Interpreter::visitVarStmt(VarStmt& stmt) {
    Value value = std::monostate{}; // "var x;" with no initializer defaults to nil
    if (stmt.initializer) {
        value = evaluate(*stmt.initializer);
    }
    environment->define(stmt.name.lexeme, value);
}

void Interpreter::visitBlockStmt(BlockStmt& stmt) {
    executeBlock(stmt.statements, std::make_shared<Environment>(environment));
}

void Interpreter::visitIfStmt(IfStmt& stmt) {
    if (isTruthy(evaluate(*stmt.condition))) {
        execute(*stmt.thenBranch);
    } else if (stmt.elseBranch) {
        execute(*stmt.elseBranch);
    }
}

void Interpreter::visitWhileStmt(WhileStmt& stmt) {
    if (stmt.runBodyFirst) {
        // do { body } while (condition);  `continue` goes on to the condition check
        do {
            execute(*stmt.body);
            if (loopSignal == LoopSignal::BREAK) {
                loopSignal = LoopSignal::NONE;
                return;
            }
            loopSignal = LoopSignal::NONE;
        } while (isTruthy(evaluate(*stmt.condition)));
        return;
    }
    while (isTruthy(evaluate(*stmt.condition))) {
        execute(*stmt.body);
        if (loopSignal == LoopSignal::BREAK) {
            loopSignal = LoopSignal::NONE;
            break; // leave the loop without running the increment
        }
        loopSignal = LoopSignal::NONE; // CONTINUE (or nothing): carry on with the next iteration
        if (stmt.increment) evaluate(*stmt.increment); // a for-loop's increment runs after every iteration, including one ended by `continue`
    }
}
void Interpreter::visitSwitchStmt(SwitchStmt& stmt) {
    Value subject = evaluate(*stmt.subject); // once
    const SwitchClause* chosen = nullptr;
    for (const SwitchClause& clause : stmt.clauses) {
        if (clause.isDefault) continue;
        for (const ExprPtr& value : clause.values) {
            if (isEqual(subject, evaluate(*value))) { chosen = &clause; break; } // case values are evaluated in order, and only until one matches
        }
        if (chosen) break;
    }
    if (!chosen) {
        for (const SwitchClause& clause : stmt.clauses) {
            if (clause.isDefault) { chosen = &clause; break; }
        }
    }
    if (!chosen) return;
    executeBlock(chosen->body, std::make_shared<Environment>(environment)); // each clause has its own scope
    if (loopSignal == LoopSignal::BREAK) loopSignal = LoopSignal::NONE; // `break` leaves the switch; a `continue` stays set for the enclosing loop
}
void Interpreter::visitBreakStmt(BreakStmt&) {
    loopSignal = LoopSignal::BREAK;
}
void Interpreter::visitContinueStmt(ContinueStmt&) {
    loopSignal = LoopSignal::CONTINUE;
}

void Interpreter::visitTryStmt(TryStmt& stmt) {
    if (!stmt.finallyBody) {
        runTryCatch(stmt);
        return;
    }

    // try/finally: run the try (and its catch), whatever way it ends, then the finally block, then carry on ending that way. There are four ways a try can end: normally, by a runtime error, by `return` (a ReturnException), and by `break`/`continue` (the loopSignal flag).
    std::shared_ptr<Environment> savedEnvironment = environment;
    const size_t stackDepth = callStack().size();
    std::optional<RuntimeError> pendingError;
    std::optional<ReturnException> pendingReturn;
    std::vector<CallInfo> pendingFrames; // the frames the error passed through, kept so the error's stack trace survives the finally block
    try {
        runTryCatch(stmt);
    } catch (const RuntimeError& error) {
        pendingError = error;
        pendingFrames.assign(callStack().begin() + stackDepth, callStack().end());
        callStack().resize(stackDepth); // the finally block runs in THIS frame
    } catch (const ReturnException& returned) {
        pendingReturn = returned;
    }
    environment = savedEnvironment;

    // A pending break/continue must not stop the finally block's own statements, so it is set aside while that runs.
    LoopSignal pendingSignal = loopSignal;
    loopSignal = LoopSignal::NONE;
    execute(*stmt.finallyBody); // an error or a `return` in here escapes and REPLACES whatever was pending
    if (loopSignal != LoopSignal::NONE) return; // so does a break/continue in here

    loopSignal = pendingSignal;
    if (pendingError) {
        callStack().insert(callStack().end(), pendingFrames.begin(), pendingFrames.end());
        throw *pendingError;
    }
    if (pendingReturn) throw *pendingReturn;
}

void Interpreter::visitThrowStmt(ThrowStmt& stmt) {
    Value value = evaluate(*stmt.value);
    throw makeThrownError(stmt.keyword, value); // exactly error(value), with the line of the `throw`
}

// The try body and the catch clauses, without the finally. Nothing but copying the error happens inside the `catch` block below: on MSVC a catch block runs on top of the stack that threw, so work done there (and a rethrow from there) would pile up on a deep recursion.
void Interpreter::runTryCatch(TryStmt& stmt) {
    if (stmt.catches.empty()) {
        execute(*stmt.tryBody); // try/finally: errors are not caught here
        return;
    }
    std::shared_ptr<Environment> savedEnvironment = environment;
    const size_t stackDepth = callStack().size(); // the frames below this are still running when the handler does
    std::optional<RuntimeError> caught;
    try {
        execute(*stmt.tryBody);
    } catch (const RuntimeError& error) {
        caught = error; // (a `return`, which travels as a ReturnException, and `break`/`continue`, which set loopSignal, pass straight through)
    }
    if (!caught) return;
    environment = savedEnvironment; // normally already restored by the blocks the error unwound through; be certain
    const RuntimeError& error = *caught;
    const int errorLine = error.token.line;

    // The trace as it stands now, while the frames the error passed through are still on the call stack; they are cut away next, and put back if no clause takes the error.
    // (Always taken: an error object it catches is given its `line` and `trace` from it.)
    std::vector<TraceEntry> trace = currentTrace(errorLine);
    std::vector<CallInfo> pendingFrames(callStack().begin() + stackDepth, callStack().end());
    callStack().resize(stackDepth);

    // What class the error is, for a typed clause: a thrown instance, its own class; a language error, the built-in class of its kind; any other thrown value has none.
    std::shared_ptr<LoxClass> errorClass;
    const std::string kind = error.thrown ? "user" : classifyError(error.what());
    if (error.thrown) {
        if (auto* instance = std::get_if<std::shared_ptr<LoxInstance>>(&*error.thrown)) errorClass = (*instance)->getClass();
    } else {
        auto found = errorClasses.find(errorClassNameForKind(kind));
        if (found != errorClasses.end()) errorClass = found->second;
    }

    for (CatchClause& clause : stmt.catches) {
        Value bound = error.thrown ? *error.thrown : Value{std::string(error.what())}; // an untyped catch gets the thrown value, or the message string
        if (clause.type) {
            Value typeValue = evaluate(*clause.type);
            std::shared_ptr<LoxClass> typeClass;
            if (auto* callable = std::get_if<std::shared_ptr<Callable>>(&typeValue)) typeClass = std::dynamic_pointer_cast<LoxClass>(*callable);
            if (!typeClass) throw RuntimeError(clause.keyword, "A catch type must be a class.");
            if (!errorClass || !errorClass->isSubclassOf(typeClass.get())) continue;
            if (error.thrown) {
                bound = *error.thrown;
            } else {
                auto object = std::make_shared<LoxInstance>(errorClass);
                object->setField("message", Value{std::string(error.what())});
                bound = Value{object};
            }
        }
        describeErrorObject(bound, errorLine, trace); // (only an instance of Error is touched)

        std::optional<Value> info;
        if (clause.infoName) {
            // {"kind": what sort of error, "line": where it was raised, "trace": [...]}
            auto map = std::make_shared<MapObject>();
            map->entries.emplace(MapKey(std::string("kind")), Value{kind});
            map->entries.emplace(MapKey(std::string("line")), Value{static_cast<double>(errorLine)});
            auto lines = std::make_shared<ArrayObject>();
            for (const std::string& line : formatTrace(trace)) lines->elements.push_back(line);
            map->entries.emplace(MapKey(std::string("trace")), Value{lines});
            info = Value{map};
        }

        // The handler runs in a scope holding just the caught value, with its block one level inside, like the VM's scopes.
        auto catchEnvironment = std::make_shared<Environment>(savedEnvironment);
        catchEnvironment->define(clause.name.lexeme, bound);
        if (info) catchEnvironment->define(clause.infoName->lexeme, *info);
        EnvironmentRestorer restore{environment, savedEnvironment};
        environment = std::move(catchEnvironment);
        execute(*clause.body);
        return;
    }

    // No clause took it: the error carries on exactly as it was, with its trace (the frames go back), and any finally runs.
    callStack().insert(callStack().end(), pendingFrames.begin(), pendingFrames.end());
    throw error;
}

void Interpreter::visitForInStmt(ForInStmt& stmt) {
    Value iterable = evaluate(*stmt.iterable); // evaluated once, before the loop

    // An array is walked by position and its length is re-read every time round, so elements the body appends are visited and elements it removes are not (and the loop can never run off the end). A map is walked over a snapshot of its keys, because inserting into a map mid-walk would invalidate the iteration. A string is walked one BYTE at a time, each a 1-character string, exactly what s[i] gives (a string cannot change under the loop, so no snapshot is needed).
    // The two-variable form `for (var k, v in map)` also snapshots the map's VALUES, in the same order, so a key the body removes still comes with the value it had when the loop started.
    std::shared_ptr<ArrayObject> array;
    std::vector<Value> mapValues;
    bool overMap = false;
    const std::string* text = nullptr;
    if (auto* arrayValue = std::get_if<std::shared_ptr<ArrayObject>>(&iterable)) {
        array = *arrayValue;
    } else if (auto* mapValue = std::get_if<std::shared_ptr<MapObject>>(&iterable)) {
        overMap = true;
        array = std::make_shared<ArrayObject>();
        for (const auto& entry : (*mapValue)->entries) {
            array->elements.push_back(keyToValue<Value>(entry.first));
            if (stmt.valueName) mapValues.push_back(entry.second);
        }
    } else if (auto* stringValue = std::get_if<std::string>(&iterable)) {
        text = stringValue; // `iterable` keeps the string alive for the whole loop
    } else {
        throw RuntimeError(stmt.paren, "Can only iterate over arrays, maps and strings.");
    }

    for (size_t i = 0; i < (text ? text->size() : array->elements.size()); i++) {
        // A fresh scope per iteration, so a closure made in the body captures THIS iteration's variable (the VM gives every iteration its own stack slot the same way).
        auto iterationEnv = std::make_shared<Environment>(environment);
        Value element = text ? Value{std::string(1, (*text)[i])} : array->elements[i]; // for a map, the key
        if (stmt.valueName) {
            // two variables: (key, value) for a map, (index, element) for an array or a string
            iterationEnv->define(stmt.name.lexeme, overMap ? element : Value{static_cast<double>(i)});
            iterationEnv->define(stmt.valueName->lexeme, overMap ? mapValues[i] : element);
        } else {
            iterationEnv->define(stmt.name.lexeme, element);
        }

        std::shared_ptr<Environment> previous = environment;
        environment = std::move(iterationEnv);
        try {
            execute(*stmt.body);
        } catch (...) {
            environment = previous; // restore scope even if a runtime error/return propagates
            throw;
        }
        environment = previous;

        if (loopSignal == LoopSignal::BREAK) {
            loopSignal = LoopSignal::NONE;
            break;
        }
        loopSignal = LoopSignal::NONE; // CONTINUE (or nothing): on to the next element
    }
}

void Interpreter::visitFunctionExpr(FunctionExpr& expr) {
    // Same as a named function, minus binding a name: the value is just the result of the expression.
    result = std::make_shared<UserFunction>(expr.declaration.get(), environment);
}
void Interpreter::visitFunctionStmt(FunctionStmt& stmt) {
    // Capture the CURRENT environment as the closure - this is what lets the function later see variables from its defining scope even if called from somewhere else entirely.
    auto function = std::make_shared<UserFunction>(&stmt, environment);
    environment->define(stmt.name.lexeme, function);
}

void Interpreter::visitReturnStmt(ReturnStmt& stmt) {
    Value value = std::monostate{};
    if (stmt.value) {
        value = evaluate(*stmt.value);
    }
    throw ReturnException(value); // unwinds back to UserFunction::call()
}

void Interpreter::visitClassStmt(ClassStmt& stmt) {
    // Evaluate the superclass expression (if any) and check it's actually a class.
    std::shared_ptr<LoxClass> superclass = nullptr;
    if (stmt.superclass) {
        Value superclassValue = evaluate(*stmt.superclass);
        if (std::holds_alternative<std::shared_ptr<Callable>>(superclassValue)) {
            superclass = std::dynamic_pointer_cast<LoxClass>(std::get<std::shared_ptr<Callable>>(superclassValue));
        }
        if (!superclass) {
            auto* superVar = dynamic_cast<Variable*>(stmt.superclass.get());
            throw RuntimeError(superVar->name, "Superclass must be a class.");
        }
    }

    // Two-step define/assign (like Lox) so a method body could in principle reference the class's own name.
    environment->define(stmt.name.lexeme, std::monostate{});

    // If there's a superclass, methods are defined in a scope one level above their normal closure, with "super" bound in it this is the same trick UserFunction::bind() uses for "this", just for the class as a whole rather than per-instance.
    std::shared_ptr<Environment> methodEnv = environment;
    if (superclass) {
        methodEnv = std::make_shared<Environment>(environment);
        methodEnv->define("super", Value{std::static_pointer_cast<Callable>(superclass)});
    }

    std::unordered_map<std::string, std::shared_ptr<UserFunction>> methods;
    for (auto& methodDecl : stmt.methods) {
        bool isInitializer = (methodDecl->name.lexeme == "init");
        auto function = std::make_shared<UserFunction>(methodDecl.get(), methodEnv, isInitializer);
        methods[methodDecl->name.lexeme] = function;
    }

    // Static methods are plain functions: no `this` is ever bound for them (and the parser rejects `this`/`super` in their bodies).
    std::unordered_map<std::string, std::shared_ptr<UserFunction>> staticMethods;
    for (auto& methodDecl : stmt.staticMethods) {
        staticMethods[methodDecl->name.lexeme] = std::make_shared<UserFunction>(methodDecl.get(), methodEnv, false);
    }

    auto klass = std::make_shared<LoxClass>(stmt.name.lexeme, superclass, std::move(methods), std::move(staticMethods));
    for (auto& setterDecl : stmt.setters) {
        klass->setters[setterDecl->name.lexeme] = std::make_shared<UserFunction>(setterDecl.get(), methodEnv, false);
    }
    environment->assign(stmt.name, Value{klass});

    // Static fields start now, in source order, once every method exists and the class is reachable by its name (an initializer may call a static method or build an instance, and read the fields above it as Name.field). They run in the scope the class is declared in.
    for (auto& field : stmt.staticFields) {
        Value initial = field.initializer ? evaluate(*field.initializer) : Value{};
        klass->staticFields[field.name.lexeme] = std::move(initial);
    }
}

void Interpreter::visitImportStmt(ImportStmt& stmt) {
    if (!moduleLoader) {
        throw RuntimeError(stmt.path, "Imports are not available in this context (no base directory set).");
    }
    Value moduleValue = moduleLoader->load(stmt.path.lexeme, stmt.path, *this, stmt.sourceDir);
    environment->define(stmt.alias.lexeme, moduleValue);
}

void Interpreter::visitSuperExpr(Super& expr) {
    // "super" and "this" were bound at different points in the scope chain (super one level above the method's own closure, this one level below it via bind()) both are just found by walking upward, since neither name is ever shadowed by user code
    Value superclassValue = environment->get(expr.keyword);
    auto superclass = std::dynamic_pointer_cast<LoxClass>(std::get<std::shared_ptr<Callable>>(superclassValue));

    Token thisToken(TokenType::THIS, "this", expr.keyword.line);
    Value instanceValue = environment->get(thisToken);
    auto instance = std::get<std::shared_ptr<LoxInstance>>(instanceValue);

    auto method = superclass->findMethod(expr.method.lexeme);
    if (!method) {
        throw RuntimeError(expr.method, "Undefined property '" + expr.method.lexeme + "'.");
    }

    auto bound = method->bind(instance);
    if (method->isGetter()) {
        CallLineScope callLine(expr.method.line); // (as in visitGetExpr)
        std::vector<Value> noArguments;
        result = bound->call(*this, noArguments); // super.name on a getter runs the superclass's getter on this instance
        return;
    }
    result = bound;
}

void Interpreter::visitArrayLiteralExpr(ArrayLiteral& expr) {
    auto array = std::make_shared<ArrayObject>();
    array->elements.reserve(expr.elements.size());
    for (size_t i = 0; i < expr.elements.size(); i++) {
        Value element = evaluate(*expr.elements[i]);
        if (expr.isSpread.empty() || !expr.isSpread[i]) {
            array->elements.push_back(std::move(element));
            continue;
        }
        // `...xs` adds the elements of the array xs (as they are now), in place
        auto* source = std::get_if<std::shared_ptr<ArrayObject>>(&element);
        if (!source) throw RuntimeError(expr.spreadEnd[i], "Can only spread arrays.");
        array->elements.insert(array->elements.end(), (*source)->elements.begin(), (*source)->elements.end());
    }
    result = array;
}

void Interpreter::visitMapLiteralExpr(MapLiteral& expr) {
    if (!expr.isSpread.empty()) {
        // A literal with a spread is built one entry at a time, left to right: a plain entry is checked and added once its value is evaluated, `...m` adds every entry of the map m (as it is now). A later entry wins over an earlier one with the same key. (The VM does the same with OP_MAP_PUT / OP_MAP_EXTEND.)
        auto map = std::make_shared<MapObject>();
        for (size_t i = 0; i < expr.entries.size(); i++) {
            auto& [keyExpr, valueExpr] = expr.entries[i];
            if (expr.isSpread[i]) {
                Value other = evaluate(*valueExpr);
                auto* source = std::get_if<std::shared_ptr<MapObject>>(&other);
                if (!source) throw RuntimeError(expr.entryEnd[i], "Can only spread maps.");
                for (const auto& entry : (*source)->entries) map->entries[entry.first] = entry.second;
                continue;
            }
            Value key = evaluate(*keyExpr);
            Value value = evaluate(*valueExpr);
            KeyCheck check = checkKey(key);
            if (check != KeyCheck::OK) throw RuntimeError(expr.entryEnd[i], keyProblem(check));
            putKey(map->entries, key, std::move(value));
        }
        result = map;
        return;
    }

    // Evaluate every key and value first, in source order, and only then check the keys and insert: the same order of events as the VM, whose OP_MAP runs after all of them are on the stack. A repeated key keeps its LAST value.
    std::vector<std::pair<Value, Value>> evaluated;
    for (auto& [keyExpr, valueExpr] : expr.entries) {
        Value key = evaluate(*keyExpr);
        Value value = evaluate(*valueExpr);
        evaluated.emplace_back(std::move(key), std::move(value));
    }
    auto map = std::make_shared<MapObject>();
    for (auto& [key, value] : evaluated) {
        KeyCheck check = checkKey(key);
        if (check != KeyCheck::OK) throw RuntimeError(expr.closeBrace, keyProblem(check));
        putKey(map->entries, key, std::move(value));
    }
    result = map;
}

// Slicing: a[start:end] on an array or a string. Either bound may be omitted; a negative bound counts from the end; bounds are clamped, so a slice never fails for being out of range. The result is a new array (the elements themselves are shared, not copied) or a new string.
void Interpreter::visitSliceExpr(Slice& expr) {
    Value objectValue = evaluate(*expr.object);
    std::optional<Value> startValue, endValue;
    if (expr.start) startValue = evaluate(*expr.start);
    if (expr.end) endValue = evaluate(*expr.end);

    const bool isArray = std::holds_alternative<std::shared_ptr<ArrayObject>>(objectValue);
    const bool isString = std::holds_alternative<std::string>(objectValue);
    if (!isArray && !isString) throw RuntimeError(expr.bracket, "Only arrays and strings can be sliced.");
    const size_t size = isArray ? std::get<std::shared_ptr<ArrayObject>>(objectValue)->elements.size()
                                : std::get<std::string>(objectValue).size();

    size_t from = 0, to = size;
    if (startValue) {
        if (!std::holds_alternative<double>(*startValue) || !resolveSliceBound(std::get<double>(*startValue), size, from)) {
            throw RuntimeError(expr.bracket, "Slice bounds must be numbers.");
        }
    }
    if (endValue) {
        if (!std::holds_alternative<double>(*endValue) || !resolveSliceBound(std::get<double>(*endValue), size, to)) {
            throw RuntimeError(expr.bracket, "Slice bounds must be numbers.");
        }
    }
    if (to < from) to = from; // an empty slice

    if (isArray) {
        auto source = std::get<std::shared_ptr<ArrayObject>>(objectValue);
        auto sliced = std::make_shared<ArrayObject>();
        sliced->elements.assign(source->elements.begin() + static_cast<std::ptrdiff_t>(from), source->elements.begin() + static_cast<std::ptrdiff_t>(to));
        result = sliced;
    } else {
        result = std::get<std::string>(objectValue).substr(from, to - from);
    }
}

void Interpreter::visitIndexExpr(Index& expr) {
    Value objectValue = evaluate(*expr.object);
    Value indexValue = evaluate(*expr.indexExpr);

    if (std::holds_alternative<std::shared_ptr<ArrayObject>>(objectValue)) {
        if (!std::holds_alternative<double>(indexValue)) {
            throw RuntimeError(expr.bracket, "Array index must be a number.");
        }
        auto array = std::get<std::shared_ptr<ArrayObject>>(objectValue);
        size_t index = 0;
        if (!resolveIndex(std::get<double>(indexValue), array->elements.size(), index)) {
            throw RuntimeError(expr.bracket, "Array index out of range.");
        }
        result = array->elements[index];
        return;
    }

    if (std::holds_alternative<std::shared_ptr<MapObject>>(objectValue)) {
        KeyCheck check = checkKey(indexValue);
        if (check != KeyCheck::OK) throw RuntimeError(expr.bracket, keyProblem(check));
        auto map = std::get<std::shared_ptr<MapObject>>(objectValue);
        auto it = findKey(map->entries, indexValue);
        if (it == map->entries.end()) {
            throw RuntimeError(expr.bracket, "Undefined map key '" + stringifyValue(indexValue) + "'.");
        }
        result = it->second;
        return;
    }

    if (std::holds_alternative<std::string>(objectValue)) {
        if (!std::holds_alternative<double>(indexValue)) {
            throw RuntimeError(expr.bracket, "String index must be a number.");
        }
        const std::string& text = std::get<std::string>(objectValue);
        size_t i = 0;
        if (!resolveIndex(std::get<double>(indexValue), text.size(), i)) {
            throw RuntimeError(expr.bracket, "String index out of range.");
        }
        result = std::string(1, text[i]); // one byte, like charAt
        return;
    }

    throw RuntimeError(expr.bracket, "Only arrays, maps and strings can be indexed.");
}

void Interpreter::visitIndexSetExpr(IndexSet& expr) {
    Value objectValue = evaluate(*expr.object);
    Value indexValue = evaluate(*expr.indexExpr);
    Value newValue = evaluate(*expr.value);

    if (std::holds_alternative<std::shared_ptr<ArrayObject>>(objectValue)) {
        if (!std::holds_alternative<double>(indexValue)) {
            throw RuntimeError(expr.bracket, "Array index must be a number.");
        }
        auto array = std::get<std::shared_ptr<ArrayObject>>(objectValue);
        size_t index = 0;
        if (!resolveIndex(std::get<double>(indexValue), array->elements.size(), index)) {
            throw RuntimeError(expr.bracket, "Array index out of range.");
        }
        array->elements[index] = newValue;
        result = newValue;
        return;
    }

    if (std::holds_alternative<std::shared_ptr<MapObject>>(objectValue)) {
        KeyCheck check = checkKey(indexValue);
        if (check != KeyCheck::OK) throw RuntimeError(expr.bracket, keyProblem(check));
        auto map = std::get<std::shared_ptr<MapObject>>(objectValue);
        // Unlike arrays (fixed positions, out-of-range is an error), maps grow freely assigning a new key inserts it, same as most scripting languages' dict/map assignment.
        putKey(map->entries, indexValue, newValue);
        result = newValue;
        return;
    }

    if (std::holds_alternative<std::string>(objectValue)) {
        throw RuntimeError(expr.bracket, "Strings are immutable: can't assign to a string index.");
    }

    throw RuntimeError(expr.bracket, "Only arrays and maps can be indexed.");
}

void Interpreter::visitCompoundIndexSetExpr(CompoundIndexSet& expr) {
    // `object` and `indexExpr` are each evaluated exactly once here and reused for both the read and the write below.
    Value objectValue = evaluate(*expr.object);
    Value indexValue = evaluate(*expr.indexExpr);

    if (std::holds_alternative<std::shared_ptr<ArrayObject>>(objectValue)) {
        if (!std::holds_alternative<double>(indexValue)) {
            throw RuntimeError(expr.bracket, "Array index must be a number.");
        }
        auto array = std::get<std::shared_ptr<ArrayObject>>(objectValue);
        size_t index = 0;
        if (!resolveIndex(std::get<double>(indexValue), array->elements.size(), index)) {
            throw RuntimeError(expr.bracket, "Array index out of range.");
        }
        Value rhs = evaluate(*expr.value);
        Value newValue = applyArithmeticOp(expr.op.type, expr.op, array->elements[index], rhs);
        array->elements[index] = newValue;
        result = newValue;
        return;
    }

    if (std::holds_alternative<std::shared_ptr<MapObject>>(objectValue)) {
        KeyCheck check = checkKey(indexValue);
        if (check != KeyCheck::OK) throw RuntimeError(expr.bracket, keyProblem(check));
        auto map = std::get<std::shared_ptr<MapObject>>(objectValue);
        auto it = findKey(map->entries, indexValue);
        if (it == map->entries.end()) {
            throw RuntimeError(expr.bracket, "Undefined map key '" + stringifyValue(indexValue) + "'.");
        }
        // The current value is read BEFORE the right side runs, as in the VM: the right side may change the map (even remove this key), and an iterator held across it would dangle. The write then looks the key up afresh.
        Value current = it->second;
        Value rhs = evaluate(*expr.value);
        Value newValue = applyArithmeticOp(expr.op.type, expr.op, current, rhs);
        putKey(map->entries, indexValue, newValue);
        result = newValue;
        return;
    }

    if (std::holds_alternative<std::string>(objectValue)) {
        // The same order of events as in the VM: the read (with its index checks), then the right side, then the operator, and only then the refusal to write.
        if (!std::holds_alternative<double>(indexValue)) {
            throw RuntimeError(expr.bracket, "String index must be a number.");
        }
        const std::string& text = std::get<std::string>(objectValue);
        size_t i = 0;
        if (!resolveIndex(std::get<double>(indexValue), text.size(), i)) {
            throw RuntimeError(expr.bracket, "String index out of range.");
        }
        Value rhs = evaluate(*expr.value);
        applyArithmeticOp(expr.op.type, expr.op, Value{std::string(1, text[i])}, rhs);
        throw RuntimeError(expr.bracket, "Strings are immutable: can't assign to a string index.");
    }

    throw RuntimeError(expr.bracket, "Only arrays and maps can be indexed.");
}

// helpers

bool Interpreter::hasToStringInstance(const Value& value) {
    return std::holds_alternative<std::shared_ptr<LoxInstance>>(value) && std::get<std::shared_ptr<LoxInstance>>(value)->hasToString();
}

// The text of an instance for `+`. An error the protocol raises with line 0 (toString() needing arguments or not returning a string) gets the line of the operator.
std::string Interpreter::instanceText(const Token& op, const Value& instance) {
    CallLineScope callLine(op.line);
    std::string text;
    std::optional<RuntimeError> failure; // the catch block only copies the error, see visitPrintStmt
    try {
        text = stringifyValue(instance);
    } catch (const RuntimeError& error) {
        failure = error;
    }
    if (failure) {
        if (failure->token.line == 0) throw RuntimeError(op, failure->what());
        throw *failure;
    }
    return text;
}

void Interpreter::checkNumberOperand(const Token& op, const Value& operand) {
    if (std::holds_alternative<double>(operand)) return;
    throw RuntimeError(op, "Operand must be a number.");
}

void Interpreter::checkNumberOperands(const Token& op, const Value& left, const Value& right) {
    if (std::holds_alternative<double>(left) && std::holds_alternative<double>(right)) return;
    throw RuntimeError(op, "Operands must be numbers.");
}

// Comparison operators take two numbers or two strings; anything else is an error
void Interpreter::checkOrderedOperands(const Token& op, const Value& left, const Value& right) {
    if (std::holds_alternative<double>(left) && std::holds_alternative<double>(right)) return;
    if (std::holds_alternative<std::string>(left) && std::holds_alternative<std::string>(right)) return;
    throw RuntimeError(op, "Operands must be two numbers or two strings.");
}

bool Interpreter::isEqual(const Value& a, const Value& b) {
    return a == b; // std::variant provides value equality when held types are comparable
}