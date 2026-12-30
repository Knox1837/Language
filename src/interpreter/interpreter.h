// interpreter.h: declares Interpreter, the tree-walking evaluator.
// Both ExprVisitor (to compute values) and StmtVisitor (to execute statements). Same "visitor stores result internally" pattern  as ASTPrinter
#pragma once
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>
#include "../ast/expr.h"
#include "../ast/stmt.h"
#include "environment.h"
#include "../util/trace.h" // TraceEntry
#include "value.h"
#include "lox_class.h"
#include "lox_instance.h"

class ModuleLoader; // forward declared to avoid a circular include with module_loader.h

class Interpreter : public ExprVisitor, public StmtVisitor {
public:
    // `errorClassesFrom`: an interpreter whose built-in error classes (Error, TypeError, ...) this one should share instead of defining its own. ModuleLoader passes the importing interpreter, so an error object made inside an imported file is of the same class as the importer's `Error`, and a typed catch recognises it.
    explicit Interpreter(const Interpreter* errorClassesFrom = nullptr);
    ~Interpreter(); // defined in interpreter.cpp, where ModuleLoader is a complete type (needed because unique_ptr<ModuleLoader>'s destructor requires the full definition, which this header only forward-declares)

    // The interpreter that is running right now (interpret() and run() set it for their duration), or nullptr. stringifyValue is a free function with no interpreter parameter; it finds the one to call a toString() method with here. Any interpreter will do: a function runs in its own closure's scope, whichever interpreter calls it.
    static Interpreter* active();

    // Exposes the global scope so ModuleLoader can wrap it in a ModuleObject after running an imported file's top-level code.
    std::shared_ptr<Environment> getGlobalEnvironment() const { return environment; }

    // Called once by main.cpp after construction, with the directory the top-level script lives in 
    void setModuleBaseDir(const std::string& dir);

    // Used by ModuleLoader itself when running an imported file in a fresh Interpreter, so that the imported file's own imports resolve relative to its own directory rather than the importing script's directory.
    void setSharedModuleLoader(std::shared_ptr<ModuleLoader> loader);

    // Entry point: executes a whole program (list of top-level statements).
    // Catches RuntimeError internally and reports it, matching how a real script runner behaves (one runtime error stops execution and prints it). Returns false if a runtime error stopped the program (main.cpp turns that into the exit code).
    bool interpret(const std::vector<StmtPtr>& statements);

    // Like interpret(), but lets a RuntimeError escape instead of printing it. ModuleLoader uses this to run an imported file, so that an error inside the file stops the whole program (it travels up through the `import` statement to the top-level interpret(), which reports it once) instead of being printed and swallowed while the importer carries on.
    void run(const std::vector<StmtPtr>& statements);

    // Runs `statements` in a fresh scope chained to `newEnv`'s parent chain.
    // Public because UserFunction::call() needs it to run a function body in a scope chained to the function's closure, not the caller's scope.
    void executeBlock(const std::vector<StmtPtr>& statements, std::shared_ptr<Environment> newEnv);

    // Evaluates one expression with `env` as the current scope, then restores the previous scope (also when an error passes through). UserFunction uses it to evaluate default parameter values in the call's own scope.
    Value evaluateIn(Expr& expr, std::shared_ptr<Environment> env);

    // expression visitors: each computes a Value and stores it in `result`
    void visitBinaryExpr(Binary& expr) override;
    void visitGroupingExpr(Grouping& expr) override;
    void visitLiteralExpr(Literal& expr) override;
    void visitUnaryExpr(Unary& expr) override;
    void visitVariableExpr(Variable& expr) override;
    void visitAssignExpr(Assign& expr) override;
    void visitLogicalExpr(Logical& expr) override;
    void visitConditionalExpr(Conditional& expr) override;
    void visitCallExpr(Call& expr) override;
    void visitGetExpr(Get& expr) override;
    void visitSetExpr(Set& expr) override;
    Value getClassProperty(LoxClass& klass, const Token& name); // Class.name: a static field, else a static method
    void setClassField(LoxClass& klass, const Token& name, const Value& value); // Class.name = value
    void visitThisExpr(This& expr) override;
    void visitFunctionExpr(FunctionExpr& expr) override;
    void visitSuperExpr(Super& expr) override;
    void visitArrayLiteralExpr(ArrayLiteral& expr) override;
    void visitIndexExpr(Index& expr) override;
    void visitSliceExpr(Slice& expr) override;
    void visitIndexSetExpr(IndexSet& expr) override;
    void visitMapLiteralExpr(MapLiteral& expr) override;
    void visitCompoundSetExpr(CompoundSet& expr) override;
    void visitCompoundIndexSetExpr(CompoundIndexSet& expr) override;

    // statement visitors: each performs an action (no return value)
    void visitExpressionStmt(ExpressionStmt& stmt) override;
    void visitPrintStmt(PrintStmt& stmt) override;
    void visitVarStmt(VarStmt& stmt) override;
    void visitBlockStmt(BlockStmt& stmt) override;
    void visitIfStmt(IfStmt& stmt) override;
    void visitWhileStmt(WhileStmt& stmt) override;
    void visitFunctionStmt(FunctionStmt& stmt) override;
    void visitReturnStmt(ReturnStmt& stmt) override;
    void visitClassStmt(ClassStmt& stmt) override;
    void visitImportStmt(ImportStmt& stmt) override;
    void visitSwitchStmt(SwitchStmt& stmt) override;
    void visitBreakStmt(BreakStmt& stmt) override;
    void visitContinueStmt(ContinueStmt& stmt) override;
    void visitForInStmt(ForInStmt& stmt) override;
    void visitTryStmt(TryStmt& stmt) override;
    void visitThrowStmt(ThrowStmt& stmt) override;
    void runTryCatch(TryStmt& stmt); // the try body and the catch, without the finally

    // A new instance of the built-in error class `className` (AssertionError, ...) with `message` set: what assert() raises. If there is no such class, the message itself.
    Value makeErrorObject(const std::string& className, Value message);

private:
    // `break` and `continue` do not throw: they set this flag, every enclosing block stops executing as soon as it sees the flag set, and the nearest enclosing loop reads it and resets it. (`return` uses an exception because it has to cross function calls; these never leave their function, so a flag is enough and costs nothing when unused.)
    enum class LoopSignal { NONE, BREAK, CONTINUE };
    LoopSignal loopSignal = LoopSignal::NONE;

    // The built-in error classes by name (see util/error_classes.h), found once after the prelude that defines them has run (or taken from another interpreter). A typed catch compares against these, not against the global variables of the same names, which a program may reassign.
    std::unordered_map<std::string, std::shared_ptr<LoxClass>> errorClasses;
    std::vector<StmtPtr> preludeStatements; // the prelude's AST, kept alive because the error classes' methods point into it
    void installErrorClasses();
    // The first time a try catches an error object (an instance of Error), it is told where the error came from: `line` (a number) and `trace` (an array of strings, like info["trace"]), unless it already has a field of that name (set by an earlier catch, or by the class itself).
    void describeErrorObject(const Value& value, int line, const std::vector<TraceEntry>& trace);

    std::shared_ptr<Environment> environment; // current scope; starts as globals
    std::shared_ptr<ModuleLoader> moduleLoader; // shared across the whole import graph, not per-file

    Value result; // scratch slot: evaluate() reads this after accept() runs

    Value evaluate(Expr& expr);   // helper: run accept() and return `result`
    void execute(Stmt& stmt);     // helper: run accept() for a statement

    // Type-checking helpers used by binary/unary operators
    static bool hasToStringInstance(const Value& value);
    static std::string instanceText(const Token& op, const Value& instance);
    static void checkNumberOperand(const Token& op, const Value& operand);
    static void checkNumberOperands(const Token& op, const Value& left, const Value& right);
    static void checkOrderedOperands(const Token& op, const Value& left, const Value& right);
    static bool isEqual(const Value& a, const Value& b);
    static Value applyArithmeticOp(TokenType op, const Token& opToken, const Value& left, const Value& right);
};