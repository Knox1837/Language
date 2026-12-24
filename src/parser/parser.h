// parser.h: declares Parser, which consumes the flat Token stream from the Lexer and builds a tree of Stmt/Expr nodes (the AST). Each grammar rule (defined in parser.cpp) gets its own  method, following standard recursive-descent structure
#pragma once
#include <vector>
#include <stdexcept>
#include "../lexer/token.h"
#include "../ast/expr.h"
#include "../ast/stmt.h"

// Thrown internally when a parse rule can't match; caught in synchronize() or at the top level to continue parsing after reporting an error
struct ParseError : std::runtime_error {
    ParseError() : std::runtime_error("parse error") {}
};

class Parser {
public:
    // sourceDir: the directory of the file being parsed, stamped on every import statement so its path resolves against that file (empty: the main script, resolved against the loader's base directory).
    explicit Parser(std::vector<Token> tokens, std::string sourceDir = "");

    // Entry point: parses the whole token stream into a list of top-level statements.
    std::vector<StmtPtr> parse();

private:
    std::vector<Token> tokens;
    std::string sourceDir;
    int current = 0;
    int staticDepth = 0;   // 1 while parsing the body of a `static` method (and any function nested in it): `this` and `super` mean nothing there
    int functionDepth = 0; // how many function bodies enclose the current position: `return` is only legal inside one
    int switchDepth = 0; // how many switch bodies enclose the current position inside the current function: `break` is legal inside one even with no loop around it, `continue` is not
    int loopDepth = 0; // how many loop BODIES enclose the current position inside the current function; 0 means `break`/`continue` are not allowed here

    // statement grammar rules
    StmtPtr declaration();      // "class" decl, "def" function, "var" declaration, or falls through to statement()
    StmtPtr importDeclaration(); // "import" STRING "as" IDENTIFIER ";"
    StmtPtr classDeclaration(); // "class" IDENTIFIER "{" function* "}"
    std::unique_ptr<FunctionStmt> functionBody(const std::string& kind); // shared by top-level "def" and class methods: name, then functionRest()
    std::unique_ptr<FunctionStmt> functionRest(Token name, const std::string& kind); // after the "(": params? ")" block
    ExprPtr functionExpression(); // "def" "(" params? ")" block, in expression position (an anonymous function); the "def" is already consumed
    StmtPtr functionDeclaration(); // "def" IDENTIFIER "(" params? ")" block -- wraps functionBody()
    StmtPtr varDeclaration();   // "var" IDENTIFIER ("=" expression)? ";"
    StmtPtr statement();        // dispatches to printStmt/ifStmt/whileStmt/returnStmt/block/exprStmt
    StmtPtr printStatement();   // "print" expression ";"
    StmtPtr ifStatement();      // "if" "(" expression ")" statement ("else" statement)?
    StmtPtr switchStatement();
    StmtPtr whileStatement();   // "while" "(" expression ")" statement
    StmtPtr doWhileStatement(); // "do" statement "while" "(" expression ")" ";"  (`do` already consumed)
    StmtPtr forStatement();     // "for" "(" (varDecl|exprStmt|";") expression? ";" expression? ")" statement -- desugars to a whileStmt
    StmtPtr returnStatement();  // "return" expression? ";"
    StmtPtr tryStatement();     // "try" block ( "catch" "(" IDENTIFIER ( ":" expression )? ( "," IDENTIFIER )? ")" block )* ( "finally" block )?
    StmtPtr throwStatement();   // "throw" expression ";"
    StmtPtr forInStatement();   // "var" IDENTIFIER "in" expression ")" statement -- the rest of "for (var x in xs) body" once the "(" is consumed
    StmtPtr breakStatement();   // "break" ";"     -- only inside a loop
    StmtPtr continueStatement(); // "continue" ";" -- only inside a loop
    StmtPtr expressionStatement(); // expression ";"  |  target "++" ";"  |  target "--" ";"
    std::vector<StmtPtr> block();  // "{" declaration* "}"

    // expression grammar rules, lowest to highest precedence
    ExprPtr expression();  // -> assignment   (a trailing ++ / -- here is an error: they are statements)
    ExprPtr statementExpression(); // -> assignment | target ("++" | "--"); the form an expression statement and the increment clause of a for may take
    ExprPtr assignment();  // -> IDENTIFIER "=" assignment | conditional
    ExprPtr conditional(); // -> logicOr ( "?" expression ":" conditional )?
    ExprPtr logicOr();     // -> logicAnd ( "or" logicAnd )*
    ExprPtr logicAnd();    // -> equality ( "and" equality )*
    ExprPtr equality();    // -> comparison ( ("!=" | "==") comparison )*
    ExprPtr comparison();  // -> term ( (">" | ">=" | "<" | "<=") term )*
    ExprPtr term();        // -> factor ( ("-" | "+") factor )*
    ExprPtr factor();      // -> unary ( ("/" | "*") unary )*
    ExprPtr unary();       // -> ("!" | "-") unary | power
    ExprPtr power();       // -> call ( "**" unary )?
    ExprPtr call();        // -> primary ( "(" arguments? ")" | "." IDENTIFIER | "[" expression "]" )*
    ExprPtr finishCall(ExprPtr callee); // parses the argument list once "(" is seen
    ExprPtr primary();     // -> NUMBER | STRING | "true" | "false" | "nil" | "(" expr ")" | IDENTIFIER

    // token-stream helpers
    bool match(std::initializer_list<TokenType> types); // advance+true if current matches any
    bool check(TokenType type) const;   // is current token this type? (no advance)
    bool checkAhead(int offset, TokenType type) const; // is the token `offset` places after the current one this type? (false past the end)
    Token advance();                    // consume and return current token
    bool isAtEnd() const;
    Token peek() const;
    Token previous() const;
    Token consume(TokenType type, const std::string& message); // expect a token or error
    ParseError error(const Token& token, const std::string& message);
    void synchronize(); // discard tokens until a likely statement boundary, after an error
};