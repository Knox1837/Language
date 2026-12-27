// parser.cpp - implements the grammar below via recursive descent.
// Each rule is one function; a function calls the functions for the rules one level higher in precedence, so precedence is encoded directly in the call structure (classic recursive-descent technique).
//
// program     -> declaration* EOF
// declaration -> classDecl | funDecl | varDecl | statement
// classDecl   -> "class" IDENTIFIER "{" function* "}"
// function    -> IDENTIFIER "(" parameters? ")" block   (a method — no "def" keyword)
// funDecl     -> "def" IDENTIFIER "(" parameters? ")" block
// parameters  -> parameter ( "," parameter )*      (a parameter with a default may only be followed by parameters with defaults)
// parameter   -> IDENTIFIER ( "=" expression )? | "..." IDENTIFIER      (the "..." rest parameter must be last and has no default)
// varDecl     -> "var" IDENTIFIER ( "=" expression )? ";"
// statement   -> exprStmt | printStmt | ifStmt | whileStmt | returnStmt | block
// switchStmt  -> "switch" "(" expression ")" "{" clause* "}"
// clause      -> ( "case" expression ( "," expression )* | "default" ) ":" declaration*     (no fall-through; "default" must be last)
// ifStmt      -> "if" "(" expression ")" statement ( "else" statement )?
// whileStmt   -> "while" "(" expression ")" statement
// forStmt     -> "for" "(" ( varDecl | exprStmt | ";" ) expression? ";" expression? ")" statement (desugars to a whileStmt; no dedicated AST node) | "for" "(" "var" IDENTIFIER ( "," IDENTIFIER )? "in" expression ")" statement   (a for-in loop; has its own ForInStmt node)
// tryStmt     -> "try" block ( "catch" "(" IDENTIFIER ( "," IDENTIFIER )? ")" block )? ( "finally" block )?     (at least one of catch and finally)
// returnStmt  -> "return" expression? ";"
// block       -> "{" declaration* "}"
// exprStmt    -> expression ";" | target ( "++" | "--" ) ";"   (a statement only; sugar for target += 1 / target -= 1. The same form is allowed as the increment clause of a classic for)
// printStmt   -> "print" expression ";"
// expression  -> assignment
// assignment  -> ( call "." )? IDENTIFIER "=" assignment | conditional
// conditional -> logicOr ( "?" expression ":" conditional )?
// logicOr     -> logicAnd ( "or" logicAnd )*
// logicAnd    -> equality ( "and" equality )*
// equality    -> comparison ( ( "!=" | "==" ) comparison )*
// comparison  -> term ( ( ">" | ">=" | "<" | "<=" ) term )*
// term        -> factor ( ( "-" | "+" ) factor )*
// factor      -> unary ( ( "/" | "*" ) unary )*
// unary       -> ( "!" | "-" ) unary | call
// call        -> primary ( "(" arguments? ")" | "." IDENTIFIER )*
// arguments   -> expression ( "," expression )*
// primary     -> NUMBER | STRING | "true" | "false" | "nil" | "this" | "(" expression ")" | IDENTIFIER

#include "parser.h"
#include <unordered_set>
#include <iostream>
#include <unordered_map>

Parser::Parser(std::vector<Token> tokens, std::string sourceDir) : tokens(std::move(tokens)), sourceDir(std::move(sourceDir)) {}

namespace {
// Sets a counter for the lifetime of one scope and puts the old value back on the way out, including when a ParseError unwinds through it. Without this, an error in a loop body would leave the loop depth raised and a later `break` outside any loop would be wrongly accepted.
struct DepthGuard {
    int& counter;
    int saved;
    DepthGuard(int& counter, int value) : counter(counter), saved(counter) { counter = value; }
    ~DepthGuard() { counter = saved; }
};
} // namespace

std::vector<StmtPtr> Parser::parse() {
    std::vector<StmtPtr> statements;
    while (!isAtEnd()) {
        statements.push_back(declaration());
    }
    return statements;
}

// statements

StmtPtr Parser::declaration() {
    try {
        if (match({TokenType::IMPORT})) return importDeclaration();
        if (match({TokenType::CLASS})) return classDeclaration();
        if (match({TokenType::DEF})) return functionDeclaration();
        if (match({TokenType::VAR})) return varDeclaration();
        return statement();
    } catch (const ParseError&) {
        synchronize();
        return nullptr; // caller should skip nulls; kept simple for this stage
    }
}

StmtPtr Parser::importDeclaration() {
    Token path = consume(TokenType::STRING, "Expect a string file path after 'import'.");
    consume(TokenType::AS, "Expect 'as' after import path.");
    Token alias = consume(TokenType::IDENTIFIER, "Expect a name after 'as'.");
    consume(TokenType::SEMICOLON, "Expect ';' after import statement.");
    return std::make_unique<ImportStmt>(std::move(path), std::move(alias), sourceDir);
}

StmtPtr Parser::classDeclaration() {
    Token name = consume(TokenType::IDENTIFIER, "Expect class name.");

    ExprPtr superclass = nullptr;
    if (match({TokenType::LESS})) {
        consume(TokenType::IDENTIFIER, "Expect superclass name.");
        superclass = std::make_unique<Variable>(previous());
    }

    consume(TokenType::LEFT_BRACE, "Expect '{' before class body.");

    DepthGuard notStatic(staticDepth, 0); // a class declared inside a static method has ordinary methods of its own
    std::vector<std::unique_ptr<FunctionStmt>> methods;
    std::vector<std::unique_ptr<FunctionStmt>> staticMethods;
    std::vector<std::unique_ptr<FunctionStmt>> setters;
    std::vector<StaticFieldDecl> staticFields;
    std::unordered_map<std::string, bool> instanceNames; // every method and getter name declared so far in this body -> is it a getter? A name can't be both
    std::unordered_set<std::string> setterNames; // a setter may share a name with a getter, not with a method
    std::unordered_set<std::string> staticMethodNames;
    std::unordered_set<std::string> staticFieldNames;
    // `get` and `set` are only keywords here, and only when a name follows them: `get(key) { }` and `set(key, v) { }` are still ordinary methods.
    auto atGetter = [&]() { return check(TokenType::IDENTIFIER) && peek().lexeme == "get" && checkAhead(1, TokenType::IDENTIFIER); };
    auto atSetter = [&]() { return check(TokenType::IDENTIFIER) && peek().lexeme == "set" && checkAhead(1, TokenType::IDENTIFIER); };
    // after `static`: `name = ...;` or `name;` is a field, `name(` a method
    auto atStaticField = [&]() { return check(TokenType::IDENTIFIER) && (checkAhead(1, TokenType::EQUAL) || checkAhead(1, TokenType::SEMICOLON)); };
    while (!check(TokenType::RIGHT_BRACE) && !isAtEnd()) {
        if (match({TokenType::STATIC})) {
            DepthGuard inStatic(staticDepth, 1);
            if (atStaticField()) {
                Token fieldName = consume(TokenType::IDENTIFIER, "Expect static field name.");
                ExprPtr initializer = nullptr;
                if (match({TokenType::EQUAL})) initializer = expression();
                consume(TokenType::SEMICOLON, "Expect ';' after static field.");
                if (!staticFieldNames.insert(fieldName.lexeme).second) error(fieldName, "Duplicate static field '" + fieldName.lexeme + "'."); // reported, not thrown
                staticFields.push_back(StaticFieldDecl{std::move(fieldName), std::move(initializer)});
                continue;
            }
            if (atGetter()) {
                error(peek(), "A getter can't be static."); // reported, not thrown; the rest is parsed as a static method
                advance(); // the `get`
            } else if (atSetter()) {
                error(peek(), "A setter can't be static.");
                advance(); // the `set`
            }
            auto method = functionBody("method");
            if (method->name.lexeme == "init") error(method->name, "A static method can't be named 'init'."); // reported, not thrown
            staticMethodNames.insert(method->name.lexeme);
            staticMethods.push_back(std::move(method));
        } else {
            bool getter = atGetter();
            bool setter = !getter && atSetter();
            if (getter || setter) advance(); // the `get` / `set`
            auto method = functionBody(getter ? "getter" : setter ? "setter" : "method");
            if (getter) {
                method->isGetter = true;
                if (!method->params.empty()) error(method->name, "A getter can't have parameters.");
                if (method->name.lexeme == "init") error(method->name, "A getter can't be named 'init'.");
            }
            if (setter) {
                method->isSetter = true;
                if (method->params.size() != 1 || method->hasRest || method->defaults[0]) error(method->name, "A setter must have exactly one parameter.");
                if (method->name.lexeme == "init") error(method->name, "A setter can't be named 'init'.");
                auto seen = instanceNames.find(method->name.lexeme);
                if (seen != instanceNames.end() && !seen->second) error(method->name, "A class can't have both a setter and a method named '" + method->name.lexeme + "'.");
                setterNames.insert(method->name.lexeme);
                setters.push_back(std::move(method)); // repeating a setter is allowed (the later one wins), like a method
                continue;
            }
            auto seen = instanceNames.find(method->name.lexeme);
            if (seen != instanceNames.end() && seen->second != getter) {
                // repeating a name within one kind is allowed (the later one wins); a getter and a method sharing a name is not
                error(method->name, "A class can't have both a getter and a method named '" + method->name.lexeme + "'.");
            }
            if (!getter && setterNames.count(method->name.lexeme)) error(method->name, "A class can't have both a setter and a method named '" + method->name.lexeme + "'.");
            instanceNames[method->name.lexeme] = getter;
            methods.push_back(std::move(method));
        }
    }
    for (const StaticFieldDecl& field : staticFields) {
        if (staticMethodNames.count(field.name.lexeme)) error(field.name, "A class can't have both a static field and a static method named '" + field.name.lexeme + "'.");
    }

    consume(TokenType::RIGHT_BRACE, "Expect '}' after class body.");
    auto classStmt = std::make_unique<ClassStmt>(std::move(name), std::move(superclass), std::move(methods), std::move(staticMethods));
    classStmt->setters = std::move(setters);
    classStmt->staticFields = std::move(staticFields);
    return classStmt;
}

std::unique_ptr<FunctionStmt> Parser::functionBody(const std::string& kind) {
    Token name = consume(TokenType::IDENTIFIER, "Expect " + kind + " name.");
    consume(TokenType::LEFT_PAREN, "Expect '(' after " + kind + " name.");
    return functionRest(std::move(name), kind);
}

ExprPtr Parser::functionExpression() {
    Token keyword = previous(); // the "def"
    consume(TokenType::LEFT_PAREN, "Expect '(' after 'def' in a function expression.");
    Token name(TokenType::IDENTIFIER, "", keyword.line); // anonymous: an empty name, which is how it prints as <fn>
    return std::make_unique<FunctionExpr>(functionRest(std::move(name), "function"));
}

std::unique_ptr<FunctionStmt> Parser::functionRest(Token name, const std::string& kind) {
    std::vector<Token> params;
    std::vector<ExprPtr> defaults;
    bool sawDefault = false;
    bool hasRest = false;
    if (!check(TokenType::RIGHT_PAREN)) {
        do {
            if (params.size() >= 255) {
                error(peek(), "Can't have more than 255 parameters.");
            }
            if (match({TokenType::ELLIPSIS})) {
                // A rest parameter: it gets an array of the extra arguments. It has no default and must be last.
                hasRest = true;
                params.push_back(consume(TokenType::IDENTIFIER, "Expect parameter name after '...'."));
                defaults.push_back(nullptr);
                if (check(TokenType::COMMA)) error(peek(), "A rest parameter must be the last parameter."); // reported, not thrown, so the rest of the list still parses
                continue; // on to the `while (match(COMMA))` test
            }
            params.push_back(consume(TokenType::IDENTIFIER, "Expect parameter name."));
            if (match({TokenType::EQUAL})) {
                sawDefault = true;
                defaults.push_back(expression()); // evaluated at each call that leaves this argument out
            } else {
                if (sawDefault) error(previous(), "A parameter without a default can't follow one with a default.");
                defaults.push_back(nullptr);
            }
        } while (match({TokenType::COMMA}));
    }
    consume(TokenType::RIGHT_PAREN, "Expect ')' after parameters.");

    consume(TokenType::LEFT_BRACE, "Expect '{' before " + kind + " body.");
    DepthGuard noLoop(loopDepth, 0); // a loop outside this function does not make `break` legal inside it
    DepthGuard noSwitch(switchDepth, 0); // nor does a switch
    DepthGuard inFunction(functionDepth, functionDepth + 1); // `return` is legal from here to the closing brace
    std::vector<StmtPtr> body = block();

    return std::make_unique<FunctionStmt>(std::move(name), std::move(params), std::move(defaults), hasRest, std::move(body));
}

StmtPtr Parser::functionDeclaration() {
    return functionBody("function");
}

StmtPtr Parser::varDeclaration() {
    Token name = consume(TokenType::IDENTIFIER, "Expect variable name.");

    ExprPtr initializer = nullptr;
    if (match({TokenType::EQUAL})) {
        initializer = expression();
    }

    consume(TokenType::SEMICOLON, "Expect ';' after variable declaration.");
    return std::make_unique<VarStmt>(std::move(name), std::move(initializer));
}

StmtPtr Parser::statement() {
    if (match({TokenType::PRINT})) return printStatement();
    if (match({TokenType::IF})) return ifStatement();
    if (match({TokenType::SWITCH})) return switchStatement();
    if (match({TokenType::WHILE})) return whileStatement();
    if (match({TokenType::DO})) return doWhileStatement();
    if (match({TokenType::FOR})) return forStatement();
    if (match({TokenType::RETURN})) return returnStatement();
    if (match({TokenType::BREAK})) return breakStatement();
    if (match({TokenType::CONTINUE})) return continueStatement();
    if (match({TokenType::TRY})) return tryStatement();
    if (match({TokenType::THROW})) return throwStatement();
    if (match({TokenType::LEFT_BRACE})) {
        return std::make_unique<BlockStmt>(block());
    }
    return expressionStatement();
}

StmtPtr Parser::printStatement() {
    Token keyword = previous(); // the `print` that statement() just matched
    ExprPtr value = expression();
    consume(TokenType::SEMICOLON, "Expect ';' after value.");
    return std::make_unique<PrintStmt>(std::move(keyword), std::move(value));
}

StmtPtr Parser::ifStatement() {
    consume(TokenType::LEFT_PAREN, "Expect '(' after 'if'.");
    ExprPtr condition = expression();
    consume(TokenType::RIGHT_PAREN, "Expect ')' after if condition.");

    StmtPtr thenBranch = statement();
    StmtPtr elseBranch = nullptr;
    if (match({TokenType::ELSE})) {
        elseBranch = statement();
    }

    return std::make_unique<IfStmt>(std::move(condition), std::move(thenBranch), std::move(elseBranch));
}

StmtPtr Parser::switchStatement() {
    Token keyword = previous();
    consume(TokenType::LEFT_PAREN, "Expect '(' after 'switch'.");
    ExprPtr subject = expression();
    consume(TokenType::RIGHT_PAREN, "Expect ')' after switch value.");
    consume(TokenType::LEFT_BRACE, "Expect '{' before switch body.");

    DepthGuard inSwitch(switchDepth, switchDepth + 1); // `break` is legal in the clauses; loopDepth is left alone so `continue` still needs a loop around the switch
    std::vector<SwitchClause> clauses;
    bool sawDefault = false;
    while (!check(TokenType::RIGHT_BRACE) && !isAtEnd()) {
        if (sawDefault && (check(TokenType::CASE) || check(TokenType::DEFAULT))) {
            error(peek(), "'default' must be the last clause in a switch."); // reported, not thrown, so the rest of the switch still parses
        }
        SwitchClause clause;
        if (match({TokenType::CASE})) {
            do {
                clause.values.push_back(expression());
            } while (match({TokenType::COMMA}));
            consume(TokenType::COLON, "Expect ':' after case value.");
        } else if (match({TokenType::DEFAULT})) {
            clause.isDefault = true;
            sawDefault = true;
            consume(TokenType::COLON, "Expect ':' after 'default'.");
        } else {
            throw error(peek(), "Expect 'case' or 'default' in switch body.");
        }
        while (!check(TokenType::CASE) && !check(TokenType::DEFAULT) && !check(TokenType::RIGHT_BRACE) && !isAtEnd()) {
            clause.body.push_back(declaration());
        }
        clauses.push_back(std::move(clause));
    }
    consume(TokenType::RIGHT_BRACE, "Expect '}' after switch body.");
    return std::make_unique<SwitchStmt>(std::move(keyword), std::move(subject), std::move(clauses));
}

StmtPtr Parser::whileStatement() {
    consume(TokenType::LEFT_PAREN, "Expect '(' after 'while'.");
    ExprPtr condition = expression();
    consume(TokenType::RIGHT_PAREN, "Expect ')' after while condition.");
    StmtPtr body;
    {
        DepthGuard inLoop(loopDepth, loopDepth + 1);
        body = statement();
    }
    return std::make_unique<WhileStmt>(std::move(condition), std::move(body));
}

StmtPtr Parser::doWhileStatement() {
    StmtPtr body;
    {
        DepthGuard inLoop(loopDepth, loopDepth + 1);
        body = statement();
    }
    consume(TokenType::WHILE, "Expect 'while' after the body of a do-while loop.");
    consume(TokenType::LEFT_PAREN, "Expect '(' after 'while'.");
    ExprPtr condition = expression();
    consume(TokenType::RIGHT_PAREN, "Expect ')' after while condition.");
    consume(TokenType::SEMICOLON, "Expect ';' after do-while condition.");
    auto loop = std::make_unique<WhileStmt>(std::move(condition), std::move(body));
    loop->runBodyFirst = true;
    return loop;
}

StmtPtr Parser::forStatement() {
    // "for (init; cond; incr) body" into: { init; while (cond) { body; incr; }}
    consume(TokenType::LEFT_PAREN, "Expect '(' after 'for'.");

    // "for (var x in xs)"- told apart from the three-clause form by looking two tokens past "var". "for (x in xs)" (the "var" forgotten) is routed here too, so it gets one clear message instead of a cascade.
    // "for (var k, v in m)": a comma right after the name can only be the two-variable form.
    if ((check(TokenType::VAR) && checkAhead(1, TokenType::IDENTIFIER) && (checkAhead(2, TokenType::IN) || checkAhead(2, TokenType::COMMA))) ||
        (check(TokenType::IDENTIFIER) && (checkAhead(1, TokenType::IN) || (checkAhead(1, TokenType::COMMA) && checkAhead(2, TokenType::IDENTIFIER) && checkAhead(3, TokenType::IN))))) {
        return forInStatement();
    }

    StmtPtr initializer;
    if (match({TokenType::SEMICOLON})) {
        initializer = nullptr;
    } else if (match({TokenType::VAR})) {
        initializer = varDeclaration();
    } else {
        initializer = expressionStatement();
    }

    ExprPtr condition = nullptr;
    if (!check(TokenType::SEMICOLON)) {
        condition = expression();
    }
    consume(TokenType::SEMICOLON, "Expect ';' after loop condition.");

    ExprPtr increment = nullptr;
    if (!check(TokenType::RIGHT_PAREN)) {
        increment = statementExpression();
    }
    consume(TokenType::RIGHT_PAREN, "Expect ')' after for clauses.");

    StmtPtr body;
    {
        DepthGuard inLoop(loopDepth, loopDepth + 1);
        body = statement();
    }

    // No condition means an infinite loop, same as C's "for (;;)".
    if (condition == nullptr) {
        condition = std::make_unique<Literal>(LiteralValue{true});
    }
    // The increment is NOT appended to the body: `continue` skips the rest of the body, and the increment must still run. WhileStmt runs it after the body on every iteration (and not after a `break`).
    body = std::make_unique<WhileStmt>(std::move(condition), std::move(body), std::move(increment));

    // Prepend the initializer, if present, in its own enclosing block so the loop variable's scope is limited to the loop itself.
    if (initializer != nullptr) {
        std::vector<StmtPtr> outer;
        outer.push_back(std::move(initializer));
        outer.push_back(std::move(body));
        body = std::make_unique<BlockStmt>(std::move(outer));
    }

    return body;
}

StmtPtr Parser::forInStatement() {
    if (!match({TokenType::VAR})) {
        error(peek(), "Expect 'var' before the loop variable in a for-in loop."); // reported, not thrown, so the rest of the loop still parses
    }
    Token name = consume(TokenType::IDENTIFIER, "Expect loop variable name.");
    std::optional<Token> valueName;
    if (match({TokenType::COMMA})) {
        valueName = consume(TokenType::IDENTIFIER, "Expect second loop variable name.");
        if (valueName->lexeme == name.lexeme) error(*valueName, "The two loop variables must have different names.");
    }
    consume(TokenType::IN, "Expect 'in' after the loop variable.");
    ExprPtr iterable = expression();
    Token paren = consume(TokenType::RIGHT_PAREN, "Expect ')' after for-in clause.");

    StmtPtr body;
    {
        DepthGuard inLoop(loopDepth, loopDepth + 1);
        body = statement();
    }
    return std::make_unique<ForInStmt>(std::move(name), std::move(valueName), std::move(paren), std::move(iterable), std::move(body));
}

StmtPtr Parser::tryStatement() {
    consume(TokenType::LEFT_BRACE, "Expect '{' after 'try'.");
    StmtPtr tryBody = std::make_unique<BlockStmt>(block());

    std::vector<CatchClause> catches;
    StmtPtr finallyBody;
    if (!check(TokenType::CATCH) && !check(TokenType::FINALLY)) {
        consume(TokenType::CATCH, "Expect 'catch' or 'finally' after the try block.");
    }
    while (match({TokenType::CATCH})) {
        CatchClause clause{previous(), Token(TokenType::IDENTIFIER, "", previous().line), nullptr, std::nullopt, nullptr};
        if (!catches.empty() && !catches.back().type) {
            error(catches.back().keyword, "A catch without a type catches every error, so it must be the last catch.");
        }
        consume(TokenType::LEFT_PAREN, "Expect '(' after 'catch'.");
        clause.name = consume(TokenType::IDENTIFIER, "Expect a variable name for the caught error.");
        if (match({TokenType::COLON})) clause.type = expression();
        if (match({TokenType::COMMA})) {
            clause.infoName = consume(TokenType::IDENTIFIER, "Expect a second variable name for the error's line and trace.");
            if (clause.infoName->lexeme == clause.name.lexeme) error(*clause.infoName, "The two catch variables must have different names.");
        }
        consume(TokenType::RIGHT_PAREN, "Expect ')' after the catch variable.");
        consume(TokenType::LEFT_BRACE, "Expect '{' before the catch body.");
        clause.body = std::make_unique<BlockStmt>(block());
        catches.push_back(std::move(clause));
    }
    if (match({TokenType::FINALLY})) {
        consume(TokenType::LEFT_BRACE, "Expect '{' before the finally body.");
        finallyBody = std::make_unique<BlockStmt>(block());
    }
    return std::make_unique<TryStmt>(std::move(tryBody), std::move(catches), std::move(finallyBody));
}

StmtPtr Parser::throwStatement() {
    Token keyword = previous();
    ExprPtr value = expression();
    consume(TokenType::SEMICOLON, "Expect ';' after thrown value.");
    return std::make_unique<ThrowStmt>(std::move(keyword), std::move(value));
}

StmtPtr Parser::returnStatement() {
    Token keyword = previous();
    ExprPtr value = nullptr;
    if (!check(TokenType::SEMICOLON)) {
        value = expression();
    }
    consume(TokenType::SEMICOLON, "Expect ';' after return value.");
    if (functionDepth == 0) {
        // Reported but NOT thrown, like `break` outside a loop. The tree-walker still runs the rest of a file that had a syntax error, and a ReturnStmt executed outside any function would escape as an uncaught exception and abort the process, so an empty block takes its place.
        error(keyword, "Can't return from top-level code.");
        return std::make_unique<BlockStmt>(std::vector<StmtPtr>{});
    }
    return std::make_unique<ReturnStmt>(std::move(keyword), std::move(value));
}

StmtPtr Parser::breakStatement() {
    Token keyword = previous();
    consume(TokenType::SEMICOLON, "Expect ';' after 'break'.");
    if (loopDepth == 0 && switchDepth == 0) {
        // Reported but NOT thrown: unwinding would make synchronize() skip tokens (including the closing brace of the enclosing block) and produce a second, confusing error. An empty block takes the statement's place, so a surrounding `if` or loop body is never null.
        error(keyword, "Can't use 'break' outside of a loop or switch.");
        return std::make_unique<BlockStmt>(std::vector<StmtPtr>{});
    }
    return std::make_unique<BreakStmt>(std::move(keyword));
}

StmtPtr Parser::continueStatement() {
    Token keyword = previous();
    consume(TokenType::SEMICOLON, "Expect ';' after 'continue'.");
    if (loopDepth == 0) {
        error(keyword, "Can't use 'continue' outside of a loop."); // reported, not thrown: see breakStatement()
        return std::make_unique<BlockStmt>(std::vector<StmtPtr>{});
    }
    return std::make_unique<ContinueStmt>(std::move(keyword));
}

StmtPtr Parser::expressionStatement() {
    ExprPtr expr = statementExpression();
    consume(TokenType::SEMICOLON, "Expect ';' after expression.");
    return std::make_unique<ExpressionStmt>(std::move(expr));
}

std::vector<StmtPtr> Parser::block() {
    std::vector<StmtPtr> statements;
    while (!check(TokenType::RIGHT_BRACE) && !isAtEnd()) {
        statements.push_back(declaration());
    }
    consume(TokenType::RIGHT_BRACE, "Expect '}' after block.");
    return statements;
}

// expressions

ExprPtr Parser::expression() {
    ExprPtr expr = assignment();
    if (check(TokenType::PLUS_PLUS) || check(TokenType::MINUS_MINUS)) {
        error(peek(), "'++' and '--' can only be used as statements, not inside an expression.");
        advance(); // reported, not thrown: the rest of the statement still parses
    }
    return expr;
}

// `target++;` and `target--;` are STATEMENTS (as in Go), sugar for `target += 1;` and `target -= 1;`: they build exactly the nodes `+= 1` builds, so the target is evaluated once and the errors are the same. They are not expressions because C's `a[i++]` has two plausible meanings (the old value or the new one) and silently picking the wrong one is worse than refusing.
ExprPtr Parser::statementExpression() {
    ExprPtr expr = assignment();
    if (!match({TokenType::PLUS_PLUS, TokenType::MINUS_MINUS})) return expr;

    Token opToken = previous();
    bool increment = opToken.type == TokenType::PLUS_PLUS;
    Token baseOp(increment ? TokenType::PLUS : TokenType::MINUS, increment ? "+" : "-", opToken.line);
    auto one = [] { return std::make_unique<Literal>(LiteralValue{1.0}); };

    if (auto* varExpr = dynamic_cast<Variable*>(expr.get())) {
        Token name = varExpr->name;
        auto binary = std::make_unique<Binary>(std::make_unique<Variable>(name), std::move(baseOp), one());
        return std::make_unique<Assign>(std::move(name), std::move(binary));
    }
    if (auto* getExpr = dynamic_cast<Get*>(expr.get())) {
        return std::make_unique<CompoundSet>(std::move(getExpr->object), getExpr->name, std::move(baseOp), one());
    }
    if (auto* indexExpr = dynamic_cast<Index*>(expr.get())) {
        return std::make_unique<CompoundIndexSet>(std::move(indexExpr->object), indexExpr->bracket,
                                                    std::move(indexExpr->indexExpr), std::move(baseOp), one());
    }

    // `x = y++` parses as the assignment `x = y` followed by "++"; say what is actually wrong with it, as the VM does.
    bool wasAssignment = dynamic_cast<Assign*>(expr.get()) || dynamic_cast<Set*>(expr.get()) || dynamic_cast<IndexSet*>(expr.get()) ||
                         dynamic_cast<CompoundSet*>(expr.get()) || dynamic_cast<CompoundIndexSet*>(expr.get());
    error(opToken, wasAssignment ? "'++' and '--' can only be used as statements, not inside an expression."
                                 : "Invalid increment/decrement target.");
    return expr;
}

ExprPtr Parser::conditional() {
    ExprPtr expr = logicOr();
    if (match({TokenType::QUESTION})) {
        ExprPtr thenBranch = expression(); // any expression, assignment included, like C
        consume(TokenType::COLON, "Expect ':' after the '?' branch of a conditional expression.");
        ExprPtr elseBranch = conditional(); // right-associative: a ? b : c ? d : e is a ? b : (c ? d : e)
        return std::make_unique<Conditional>(std::move(expr), std::move(thenBranch), std::move(elseBranch));
    }
    return expr;
}

ExprPtr Parser::assignment() {
    ExprPtr expr = conditional();

    if (match({TokenType::EQUAL})) {
        Token equals = previous();
        ExprPtr value = assignment(); // right-associative: a = b = c

        if (auto* varExpr = dynamic_cast<Variable*>(expr.get())) {
            Token name = varExpr->name;
            return std::make_unique<Assign>(std::move(name), std::move(value));
        }
        if (auto* getExpr = dynamic_cast<Get*>(expr.get())) {
            // "a.b = c" parses as Get(a, b) first (via call()), then gets reinterpreted as Set here once we see the "=" same trick used for plain variable assignment
            return std::make_unique<Set>(std::move(getExpr->object), getExpr->name, std::move(value));
        }
        if (auto* indexExpr = dynamic_cast<Index*>(expr.get())) {
            // "a[i] = c" parses as Index(a, i) first, then reinterpreted as IndexSet here, same trick as Get/Set above.
            return std::make_unique<IndexSet>(std::move(indexExpr->object), indexExpr->bracket,
                                               std::move(indexExpr->indexExpr), std::move(value));
        }

        error(equals, "Invalid assignment target.");
    }

    // Compound assignment: x += value  equivalent to  x = x + value.
    static const std::unordered_map<TokenType, TokenType> compoundOps = {
        {TokenType::PLUS_EQUAL, TokenType::PLUS},
        {TokenType::MINUS_EQUAL, TokenType::MINUS},
        {TokenType::STAR_EQUAL, TokenType::STAR},
        {TokenType::SLASH_EQUAL, TokenType::SLASH},
        {TokenType::PERCENT_EQUAL, TokenType::PERCENT},
        {TokenType::STAR_STAR_EQUAL, TokenType::STAR_STAR},
    };
    for (auto& [compoundType, baseType] : compoundOps) {
        if (match({compoundType})) {
            Token opToken = previous();
            ExprPtr value = assignment();
            Token baseOp(baseType, opToken.lexeme.substr(0, opToken.lexeme.size() - 1), opToken.line);

            if (auto* varExpr = dynamic_cast<Variable*>(expr.get())) {
                // Plain variable: safe to desugar, since re-reading a variable by name has no side effects to duplicate.
                Token name = varExpr->name;
                auto binary = std::make_unique<Binary>(std::make_unique<Variable>(name), std::move(baseOp), std::move(value));
                return std::make_unique<Assign>(std::move(name), std::move(binary));
            }
            if (auto* getExpr = dynamic_cast<Get*>(expr.get())) {
                return std::make_unique<CompoundSet>(std::move(getExpr->object), getExpr->name,
                                                       std::move(baseOp), std::move(value));
            }
            if (auto* indexExpr = dynamic_cast<Index*>(expr.get())) {
                return std::make_unique<CompoundIndexSet>(std::move(indexExpr->object), indexExpr->bracket,
                                                            std::move(indexExpr->indexExpr), std::move(baseOp),
                                                            std::move(value));
            }

            error(opToken, "Invalid compound assignment target.");
            return expr;
        }
    }

    return expr;
}

ExprPtr Parser::logicOr() {
    ExprPtr expr = logicAnd();
    while (match({TokenType::OR})) {
        Token op = previous();
        ExprPtr right = logicAnd();
        expr = std::make_unique<Logical>(std::move(expr), std::move(op), std::move(right));
    }
    return expr;
}

ExprPtr Parser::logicAnd() {
    ExprPtr expr = equality();
    while (match({TokenType::AND})) {
        Token op = previous();
        ExprPtr right = equality();
        expr = std::make_unique<Logical>(std::move(expr), std::move(op), std::move(right));
    }
    return expr;
}

ExprPtr Parser::equality() {
    ExprPtr expr = comparison();
    while (match({TokenType::BANG_EQUAL, TokenType::EQUAL_EQUAL})) {
        Token op = previous();
        ExprPtr right = comparison();
        expr = std::make_unique<Binary>(std::move(expr), std::move(op), std::move(right));
    }
    return expr;
}

ExprPtr Parser::comparison() {
    ExprPtr expr = term();
    while (match({TokenType::GREATER, TokenType::GREATER_EQUAL, TokenType::LESS, TokenType::LESS_EQUAL})) {
        Token op = previous();
        ExprPtr right = term();
        expr = std::make_unique<Binary>(std::move(expr), std::move(op), std::move(right));
    }
    return expr;
}

ExprPtr Parser::term() {
    ExprPtr expr = factor();
    while (match({TokenType::MINUS, TokenType::PLUS})) {
        Token op = previous();
        ExprPtr right = factor();
        expr = std::make_unique<Binary>(std::move(expr), std::move(op), std::move(right));
    }
    return expr;
}

ExprPtr Parser::factor() {
    ExprPtr expr = unary();
    while (match({TokenType::SLASH, TokenType::STAR, TokenType::PERCENT})) {
        Token op = previous();
        ExprPtr right = unary();
        expr = std::make_unique<Binary>(std::move(expr), std::move(op), std::move(right));
    }
    return expr;
}

ExprPtr Parser::unary() {
    if (match({TokenType::BANG, TokenType::MINUS})) {
        Token op = previous();
        ExprPtr right = unary();
        return std::make_unique<Unary>(std::move(op), std::move(right));
    }
    return power();
}

// base ** exponent. Binds tighter than a unary minus on its left (-2 ** 2 is -(2 ** 2), as in Python) but the exponent may itself be unary (2 ** -1), and it is right-associative (2 ** 3 ** 2 is 2 ** 9), because the exponent is parsed by unary(), which comes back here.
ExprPtr Parser::power() {
    ExprPtr base = call();
    if (match({TokenType::STAR_STAR})) {
        Token op = previous();
        ExprPtr exponent = unary();
        return std::make_unique<Binary>(std::move(base), std::move(op), std::move(exponent));
    }
    return base;
}

ExprPtr Parser::call() {
    ExprPtr expr = primary();

    // Loop supports chains like abc()() or a.b.c() or a.b().c or arr[0][1]
    while (true) {
        if (match({TokenType::LEFT_PAREN})) {
            expr = finishCall(std::move(expr));
        } else if (match({TokenType::DOT})) {
            Token name = consume(TokenType::IDENTIFIER, "Expect property name after '.'.");
            expr = std::make_unique<Get>(std::move(expr), std::move(name));
        } else if (match({TokenType::LEFT_BRACKET})) {
            Token bracket = previous();
            ExprPtr first; // the index, or the start of a slice
            if (!check(TokenType::COLON)) first = expression();
            if (match({TokenType::COLON})) {
                // a[start:end] with either side optional. (A ternary inside the brackets, a[c ? 1 : 2], is consumed whole by expression() above, so a ':' seen here is the slice's.)
                ExprPtr last;
                if (!check(TokenType::RIGHT_BRACKET)) last = expression();
                consume(TokenType::RIGHT_BRACKET, "Expect ']' after slice.");
                expr = std::make_unique<Slice>(std::move(expr), std::move(bracket), std::move(first), std::move(last));
            } else {
                consume(TokenType::RIGHT_BRACKET, "Expect ']' after index.");
                expr = std::make_unique<Index>(std::move(expr), std::move(bracket), std::move(first));
            }
        } else {
            break;
        }
    }

    return expr;
}

ExprPtr Parser::finishCall(ExprPtr callee) {
    std::vector<ExprPtr> arguments;
    std::vector<bool> isSpread;
    std::vector<Token> spreadEnd;
    bool anySpread = false;
    if (!check(TokenType::RIGHT_PAREN)) {
        do {
            if (arguments.size() >= 255) {
                error(peek(), "Can't have more than 255 arguments.");
            }
            bool spread = match({TokenType::ELLIPSIS}); // `...xs`: the elements of the array xs, in place
            arguments.push_back(expression());
            isSpread.push_back(spread);
            spreadEnd.push_back(previous());
            anySpread = anySpread || spread;
        } while (match({TokenType::COMMA}));
    }

    Token paren = consume(TokenType::RIGHT_PAREN, "Expect ')' after arguments.");
    if (anySpread) {
        return std::make_unique<Call>(std::move(callee), std::move(paren), std::move(arguments), std::move(isSpread), std::move(spreadEnd));
    }
    return std::make_unique<Call>(std::move(callee), std::move(paren), std::move(arguments));
}

ExprPtr Parser::primary() {
    if (match({TokenType::FALSE})) return std::make_unique<Literal>(LiteralValue{false});
    if (match({TokenType::TRUE})) return std::make_unique<Literal>(LiteralValue{true});
    if (match({TokenType::NIL})) return std::make_unique<Literal>(LiteralValue{std::monostate{}});
    if (match({TokenType::THIS})) {
        if (staticDepth > 0) error(previous(), "Can't use 'this' in a static method."); // reported, not thrown
        return std::make_unique<This>(previous());
    }
    if (match({TokenType::DEF})) return functionExpression();

    if (match({TokenType::SUPER})) {
        Token keyword = previous();
        if (staticDepth > 0) error(keyword, "Can't use 'super' in a static method."); // reported, not thrown
        consume(TokenType::DOT, "Expect '.' after 'super'.");
        Token method = consume(TokenType::IDENTIFIER, "Expect superclass method name.");
        return std::make_unique<Super>(std::move(keyword), std::move(method));
    }

    if (match({TokenType::NUMBER})) {
        double value = std::stod(previous().lexeme);
        return std::make_unique<Literal>(LiteralValue{value});
    }

    if (match({TokenType::STRING})) {
        return std::make_unique<Literal>(LiteralValue{previous().lexeme});
    }

    if (match({TokenType::IDENTIFIER})) {
        return std::make_unique<Variable>(previous());
    }

    if (match({TokenType::LEFT_PAREN})) {
        ExprPtr expr = expression();
        consume(TokenType::RIGHT_PAREN, "Expect ')' after expression.");
        return std::make_unique<Grouping>(std::move(expr));
    }

    if (match({TokenType::LEFT_BRACKET})) {
        std::vector<ExprPtr> elements;
        std::vector<bool> isSpread;
        std::vector<Token> spreadEnd;
        bool anySpread = false;
        if (!check(TokenType::RIGHT_BRACKET)) {
            do {
                bool spread = match({TokenType::ELLIPSIS}); // `...xs`: the elements of the array xs, in place
                elements.push_back(expression());
                isSpread.push_back(spread);
                spreadEnd.push_back(previous());
                anySpread = anySpread || spread;
            } while (match({TokenType::COMMA}));
        }
        consume(TokenType::RIGHT_BRACKET, "Expect ']' after array elements.");
        auto literal = std::make_unique<ArrayLiteral>(std::move(elements));
        if (anySpread) {
            literal->isSpread = std::move(isSpread);
            literal->spreadEnd = std::move(spreadEnd);
        }
        return literal;
    }

    // Map literal: {"key": expr, "key2": expr2, ...}. Only reachable from within expression parsing (this is primary(), not statement()) so it never conflicts with "{" starting a block: that decision is already made one level up, in statement().
    if (match({TokenType::LEFT_BRACE})) {
        std::vector<std::pair<ExprPtr, ExprPtr>> entries;
        std::vector<bool> isSpread;
        std::vector<Token> entryEnd;
        bool anySpread = false;
        if (!check(TokenType::RIGHT_BRACE)) {
            do {
                if (match({TokenType::ELLIPSIS})) { // `...m`: the entries of the map m, in place
                    entries.emplace_back(nullptr, expression());
                    isSpread.push_back(true);
                    anySpread = true;
                } else {
                    ExprPtr keyExpr = expression();
                    consume(TokenType::COLON, "Expect ':' after map key.");
                    ExprPtr valueExpr = expression();
                    entries.emplace_back(std::move(keyExpr), std::move(valueExpr));
                    isSpread.push_back(false);
                }
                entryEnd.push_back(previous());
            } while (match({TokenType::COMMA}));
        }
        Token closeBrace = consume(TokenType::RIGHT_BRACE, "Expect '}' after map entries.");
        auto literal = std::make_unique<MapLiteral>(std::move(entries), std::move(closeBrace));
        if (anySpread) {
            literal->isSpread = std::move(isSpread);
            literal->entryEnd = std::move(entryEnd);
        }
        return literal;
    }

    throw error(peek(), "Expect expression.");
}

// token-stream helpers

bool Parser::match(std::initializer_list<TokenType> types) {
    for (TokenType type : types) {
        if (check(type)) {
            advance();
            return true;
        }
    }
    return false;
}

bool Parser::check(TokenType type) const {
    if (isAtEnd()) return false;
    return peek().type == type;
}

bool Parser::checkAhead(int offset, TokenType type) const {
    size_t index = static_cast<size_t>(current) + static_cast<size_t>(offset);
    return index < tokens.size() && tokens[index].type == type;
}

Token Parser::advance() {
    if (!isAtEnd()) current++;
    return previous();
}

bool Parser::isAtEnd() const { return peek().type == TokenType::END_OF_FILE; }

Token Parser::peek() const { return tokens[current]; }

Token Parser::previous() const { return tokens[current - 1]; }

Token Parser::consume(TokenType type, const std::string& message) {
    if (check(type)) return advance();
    throw error(peek(), message);
}

ParseError Parser::error(const Token& token, const std::string& message) {
    if (token.type == TokenType::END_OF_FILE) {
        std::cerr << "[line " << token.line << "] Error at end: " << message << "\n";
    } else {
        std::cerr << "[line " << token.line << "] Error at '" << token.lexeme << "': " << message << "\n";
    }
    return ParseError();
}

void Parser::synchronize() {
    advance();
    while (!isAtEnd()) {
        if (previous().type == TokenType::SEMICOLON) return;
        switch (peek().type) {
            case TokenType::IF:
            case TokenType::WHILE:
            case TokenType::DO:
            case TokenType::FOR:
            case TokenType::PRINT:
            case TokenType::VAR:
            case TokenType::DEF:
            case TokenType::CLASS:
            case TokenType::RETURN:
            case TokenType::IMPORT:
                return;
            default:
                break;
        }
        advance();
    }
}