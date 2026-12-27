// compiler.cpp: implements the Pratt parser to convert tokens to bytecode.
// parsePrecedence() is the heart of it: it looks up the current token's prefix rule (how to start parsing an expression from this token) and repeatedly applies infix rules as long as the next token's precedence is high enough
// This single loop replaces the tree-walker's whole ladder of equality()/comparison()/term()/factor()/unary() functions.

#include "compiler.h"
#include "../lexer/lexer.h"
#include <iostream>
#include <cstdlib>

std::shared_ptr<VMFunction> Compiler::compile(const std::string& source, bool internalNames) {
    Lexer lexer(source);
    if (internalNames) lexer.allowInternalNames();
    tokens = lexer.scanTokens();
    current = 0;
    hadError = lexer.hadError(); // an error the lexer already printed (unknown escape, stray character, unterminated string) means the program is not run
    functionStack.clear();
    classStack.clear();

    // The top-level script is treated as a function too (name "<script>", arity 0) 
    // This is what lets the VM push it onto the same call-frame stack as any real function, uniformly, rather than needing separate "top-level vs. inside a call" execution code.
    auto scriptFunction = std::make_shared<VMFunction>();
    scriptFunction->name = "<script>";
    scriptFunction->arity = 0;
    functionStack.push_back(FunctionState{scriptFunction, {}, {}, 0});

    functionStack.back().locals.push_back(LocalVar{Token(TokenType::IDENTIFIER, "", 0), 0});

    while (!isAtEnd()) {
        declaration();
    }

    emitByte(OpCode::OP_NIL); // implicit "return nil;" if the script/function falls off the end
    emitByte(OpCode::OP_RETURN);

    return hadError ? nullptr : scriptFunction;
}

// declarations & statements

void Compiler::declaration() {
    if (match(TokenType::DEF)) {
        functionDeclaration();
    } else if (match(TokenType::IMPORT)) {
        importDeclaration();
    } else if (match(TokenType::CLASS)) {
        classDeclaration();
    } else if (match(TokenType::VAR)) {
        varDeclaration();
    } else {
        statement();
    }
}

// def(params) { body } in expression position: an anonymous function. The `def` is already consumed (it was the prefix token). functionBody() leaves the new closure on the stack, which is exactly the value of the expression.
void Compiler::functionExpression(bool) {
    functionBody("", FunctionType::FUNCTION, "function", true);
}

void Compiler::functionDeclaration() {
    consume(TokenType::IDENTIFIER, "Expect function name.");
    Token nameToken = previous();

    // Declared and immediately marked initialized BEFORE compiling the body this is what lets the function reference its own name recursively inside its own body.
    declareVariable(nameToken);
    if (current_().scopeDepth > 0) {
        markInitialized();
    }
    size_t globalConstant = (current_().scopeDepth == 0) ? identifierConstant(nameToken) : 0;

    functionBody(nameToken.lexeme, FunctionType::FUNCTION, "function");

    defineVariable(globalConstant);
}

void Compiler::functionBody(const std::string& name, FunctionType type, const std::string& kind, bool anonymous) {
    auto function = std::make_shared<VMFunction>();
    function->name = name;
    function->isGetter = nextFunctionIsGetter;
    nextFunctionIsGetter = false;
    functionStack.push_back(FunctionState{function, {}, {}, 0});
    functionStack.back().type = type;
    // Same slot-0 reservation as the top-level script
    bool isMethod = (type == FunctionType::METHOD || type == FunctionType::INITIALIZER);
    functionStack.back().locals.push_back(LocalVar{isMethod ? Token(TokenType::THIS, "this", 0) : Token(TokenType::IDENTIFIER, "", 0), 0});

    beginScope();

    consume(TokenType::LEFT_PAREN, anonymous ? "Expect '(' after 'def' in a function expression." : "Expect '(' after " + kind + " name.");
    bool sawDefault = false;
    if (!check(TokenType::RIGHT_PAREN)) {
        do {
            if (match(TokenType::ELLIPSIS)) {
                // A rest parameter: one more local, right after the fixed parameters, that the VM fills with an array of the extra arguments (see VM::call). It has no default and must be last. `arity` counts only the fixed parameters.
                function->hasRest = true;
                consume(TokenType::IDENTIFIER, "Expect parameter name after '...'.");
                Token restName = previous();
                declareVariable(restName);
                markInitialized();
                if (check(TokenType::COMMA)) errorAt(peek(), "A rest parameter must be the last parameter.");
                continue; // on to the `while (match(COMMA))` test
            }
            function->arity++;
            if (function->arity > 255) {
                errorAt(peek(), "Can't have more than 255 parameters.");
            }
            consume(TokenType::IDENTIFIER, "Expect parameter name.");
            Token paramName = previous();
            if (match(TokenType::EQUAL)) {
                // A default value. The code below runs at the start of EVERY call, before the body: if the caller passed this argument, jump over it; otherwise compute the default and store it in the parameter's slot (slot = index + 1, since slot 0 is the callee). It is compiled BEFORE the parameter is declared, so it can use the parameters before it but not itself or later ones, the same as in the tree-walker.
                sawDefault = true;
                size_t parameterIndex = static_cast<size_t>(function->arity - 1);
                emitByte(OpCode::OP_JUMP_IF_ARG);
                emitByte(static_cast<uint8_t>(parameterIndex > 255 ? 255 : parameterIndex));
                emitByte(0xFF); // placeholder high byte
                emitByte(0xFF); // placeholder low byte
                size_t skipPlaceholder = currentChunk().code.size() - 2;
                expression();
                declareVariable(paramName);
                markInitialized();
                emitByte(OpCode::OP_SET_LOCAL);
                emitByte(static_cast<uint8_t>(parameterIndex + 1 > 255 ? 255 : parameterIndex + 1));
                emitByte(OpCode::OP_POP);
                patchJump(skipPlaceholder);
            } else {
                if (sawDefault) errorAt(previous(), "A parameter without a default can't follow one with a default.");
                function->minArity = function->arity;
                declareVariable(paramName);
                markInitialized(); // a parameter's value is already sitting in its stack slot by the time the body runs (the caller pushed it as an argument) 
            }
        } while (match(TokenType::COMMA));
    }
    consume(TokenType::RIGHT_PAREN, "Expect ')' after parameters.");

    consume(TokenType::LEFT_BRACE, "Expect '{' before " + kind + " body.");
    block();

    emitReturn(); // implicit return if the body falls off the end without an explicit one: nil, or `this` for an initializer

    // Capture the finished function's upvalue list BEFORE popping its FunctionState (which owns that list)
    function->upvalueCount = static_cast<int>(current_().upvalues.size());
    std::vector<UpvalueInfo> capturedUpvalues = std::move(current_().upvalues);

    // No endScope() call here
    functionStack.pop_back();

    // Unlike a plain value constant (emitConstant()), a function needs OP_CLOSURE — not OP_CONSTANT, followed by one (isLocal, index) byte-pair per upvalue it captures, so the VM knows exactly how to build this specific closure instance at the moment this bytecode runs.
    emitConstantOp(OpCode::OP_CLOSURE, makeConstant(VMValue{function}));
    for (const UpvalueInfo& upvalue : capturedUpvalues) {
        emitByte(upvalue.isLocal ? 1 : 0);
        emitByte(upvalue.index);
    }
}

void Compiler::emitReturn() {
    if (current_().type == FunctionType::INITIALIZER) {
        emitByte(OpCode::OP_GET_LOCAL); // an initializer always returns the instance it was called on, which sits in slot 0
        emitByte(static_cast<uint8_t>(0));
    } else {
        emitByte(OpCode::OP_NIL);
    }
    emitByte(OpCode::OP_RETURN);
}

void Compiler::classDeclaration() {
    consume(TokenType::IDENTIFIER, "Expect class name.");
    Token className = previous();
    size_t nameConstant = identifierConstant(className);
    declareVariable(className);

    emitConstantOp(OpCode::OP_CLASS, nameConstant);
    // Defined BEFORE the body is compiled, so methods can refer to their own class by name (for a global that's a global lookup at call time; for a local it's an upvalue).
    defineVariable(nameConstant);

    classStack.push_back(false);
    bool outerInStatic = inStaticMethod;
    inStaticMethod = false; // a class declared inside a static method has ordinary methods of its own

    if (match(TokenType::LESS)) {
        consume(TokenType::IDENTIFIER, "Expect superclass name.");
        Token superName = previous();
        variable(false); // pushes the superclass value
        if (superName.lexeme == className.lexeme) {
            errorAt(superName, "A class can't inherit from itself.");
        }
        beginScope();
        current_().locals.push_back(LocalVar{Token(TokenType::SUPER, "super", superName.line), -1});
        markInitialized();

        namedVariable(className, false); // [.. superclass subclass]
        emitByte(OpCode::OP_INHERIT);    // checks and links, then pops the subclass: [.. superclass]
        classStack.back() = true;
    }

    namedVariable(className, false); // the class itself, kept on the stack while the methods are attached to it
    consume(TokenType::LEFT_BRACE, "Expect '{' before class body.");
    std::unordered_map<std::string, bool> instanceNames;
    std::unordered_set<std::string> setterNames; // a setter may share a name with a getter, not with a method
    std::unordered_set<std::string> staticMethodNames;
    // `get` and `set` are only keywords here, and only when a name follows them: `get(key) { }` and `set(key, v) { }` are still ordinary methods.
    auto atGetter = [&]() { return check(TokenType::IDENTIFIER) && peek().lexeme == "get" && checkAhead(1, TokenType::IDENTIFIER); };
    auto atSetter = [&]() { return check(TokenType::IDENTIFIER) && peek().lexeme == "set" && checkAhead(1, TokenType::IDENTIFIER); };
    // after `static`: `name = ...;` or `name;` is a field, `name(` a method
    auto atStaticField = [&]() { return check(TokenType::IDENTIFIER) && (checkAhead(1, TokenType::EQUAL) || checkAhead(1, TokenType::SEMICOLON)); };

    // Pass 1: every method, getter, setter and static method. A static field's initializer may use any of them (call a static method, build an instance of the class), wherever in the body it is written, so the fields wait for pass 2.
    const int bodyStart = current;
    while (!check(TokenType::RIGHT_BRACE) && !isAtEnd()) {
        if (match(TokenType::STATIC)) {
            if (atStaticField()) {
                skipStaticField();
                continue;
            }
            if (atGetter()) {
                errorAt(peek(), "A getter can't be static."); // reported; the rest is compiled as a static method
                advance(); // the `get`
            } else if (atSetter()) {
                errorAt(peek(), "A setter can't be static.");
                advance(); // the `set`
            }
            staticMethodNames.insert(peek().lexeme);
            staticMethod();
        } else {
            bool getter = atGetter();
            bool setter = !getter && atSetter();
            if (getter || setter) advance(); // the `get` / `set`
            method(getter, setter, instanceNames, setterNames);
        }
    }

    // Pass 2: the static fields, in source order, now that the class has all its methods. (The tokens are simply read again; everything else is stepped over without a word, since pass 1 reported its errors.)
    const int bodyEnd = current;
    current = bodyStart;
    std::unordered_set<std::string> staticFieldNames;
    while (current < bodyEnd && !isAtEnd()) {
        if (match(TokenType::STATIC) && atStaticField()) {
            staticField(staticFieldNames, staticMethodNames);
        } else {
            skipClassMember();
        }
    }
    current = bodyEnd;
    consume(TokenType::RIGHT_BRACE, "Expect '}' after class body.");
    emitByte(OpCode::OP_POP); // the class
    inStaticMethod = outerInStatic;

    if (classStack.back()) {
        endScope(); // discards (or closes, if a method captured it) the hidden `super` local
    }
    classStack.pop_back();
}

void Compiler::staticField(std::unordered_set<std::string>& fieldNames, const std::unordered_set<std::string>& staticMethodNames) {
    consume(TokenType::IDENTIFIER, "Expect static field name.");
    Token name = previous();
    size_t nameConstant = identifierConstant(name);
    if (!fieldNames.insert(name.lexeme).second) errorAt(name, "Duplicate static field '" + name.lexeme + "'.");
    if (staticMethodNames.count(name.lexeme)) errorAt(name, "A class can't have both a static field and a static method named '" + name.lexeme + "'.");

    // The initializer runs once, when the class is built, in the scope the class is declared in: no `this` or `super`, like a static method.
    bool outer = inStaticMethod;
    inStaticMethod = true;
    if (match(TokenType::EQUAL)) expression();
    else emitByte(OpCode::OP_NIL);
    inStaticMethod = outer;
    consume(TokenType::SEMICOLON, "Expect ';' after static field.");

    emitConstantOp(OpCode::OP_STATIC_FIELD, nameConstant);
}

// Moves past one token, keeping track of how deeply nested in ( [ { it is.
static void skipToken(const Token& token, int& depth) {
    switch (token.type) {
        case TokenType::LEFT_PAREN: case TokenType::LEFT_BRACKET: case TokenType::LEFT_BRACE: depth++; break;
        case TokenType::RIGHT_PAREN: case TokenType::RIGHT_BRACKET: case TokenType::RIGHT_BRACE: depth--; break;
        default: break;
    }
}

void Compiler::skipStaticField() {
    advance(); // the name
    int depth = 0;
    while (!isAtEnd()) {
        if (depth == 0 && (check(TokenType::SEMICOLON) || check(TokenType::RIGHT_BRACE))) break; // the end of the field (or of the class, if its `;` is missing)
        skipToken(peek(), depth);
        advance();
    }
    match(TokenType::SEMICOLON);
}

void Compiler::skipClassMember() {
    // [get|set] name "(" params ")" "{" body "}", with the `static` (if any) already gone
    while (!isAtEnd() && !check(TokenType::LEFT_PAREN) && !check(TokenType::RIGHT_BRACE)) advance();
    int depth = 0;
    bool sawBody = false;
    while (!isAtEnd()) {
        if (depth == 0 && sawBody) break;
        if (depth == 0 && check(TokenType::RIGHT_BRACE)) break; // malformed: the end of the class
        if (check(TokenType::LEFT_BRACE) && depth == 0) sawBody = true;
        skipToken(peek(), depth);
        advance();
        if (sawBody && depth == 0) break;
    }
}

void Compiler::staticMethod() {
    consume(TokenType::IDENTIFIER, "Expect method name.");
    Token name = previous();
    size_t nameConstant = identifierConstant(name);
    if (name.lexeme == "init") errorAt(name, "A static method can't be named 'init'.");

    // An ordinary function (slot 0 is the callee, not `this`): it is called as Class.name(...), with no receiver.
    bool outer = inStaticMethod;
    inStaticMethod = true;
    functionBody(name.lexeme, FunctionType::FUNCTION, "method"); // leaves the new closure on the stack
    inStaticMethod = outer;

    emitConstantOp(OpCode::OP_STATIC_METHOD, nameConstant);
}

void Compiler::method(bool getter, bool setter, std::unordered_map<std::string, bool>& instanceNames, std::unordered_set<std::string>& setterNames) {
    consume(TokenType::IDENTIFIER, getter ? "Expect getter name." : setter ? "Expect setter name." : "Expect method name.");
    Token name = previous();
    size_t nameConstant = identifierConstant(name);

    if (setter) {
        // exactly one plain parameter, as in the tree-walker (which looks at the parsed parameter list): not none, two, a default or a rest
        bool onePlainParameter = check(TokenType::LEFT_PAREN) && checkAhead(1, TokenType::IDENTIFIER) && checkAhead(2, TokenType::RIGHT_PAREN);
        if (!onePlainParameter) errorAt(name, "A setter must have exactly one parameter.");
        if (name.lexeme == "init") errorAt(name, "A setter can't be named 'init'.");
        auto seenSetter = instanceNames.find(name.lexeme);
        if (seenSetter != instanceNames.end() && !seenSetter->second) errorAt(name, "A class can't have both a setter and a method named '" + name.lexeme + "'.");
        setterNames.insert(name.lexeme); // repeating a setter is allowed (the later one wins), like a method
        functionBody(name.lexeme, FunctionType::METHOD, "setter"); // leaves the new closure on the stack
        emitConstantOp(OpCode::OP_SETTER, nameConstant);
        return;
    }
    auto seen = instanceNames.find(name.lexeme);
    if (seen != instanceNames.end() && seen->second != getter) {
        // repeating a name within one kind is allowed (the later one wins); a getter and a method sharing a name is not
        errorAt(name, "A class can't have both a getter and a method named '" + name.lexeme + "'.");
    }
    if (!getter && setterNames.count(name.lexeme)) errorAt(name, "A class can't have both a setter and a method named '" + name.lexeme + "'.");
    instanceNames[name.lexeme] = getter;

    if (getter) {
        // Only a real parameter after the "(" counts, as in the tree-walker (which looks at the parsed parameter list).
        bool hasParameter = check(TokenType::LEFT_PAREN) && static_cast<size_t>(current) + 1 < tokens.size()
            && (tokens[static_cast<size_t>(current) + 1].type == TokenType::IDENTIFIER || tokens[static_cast<size_t>(current) + 1].type == TokenType::ELLIPSIS);
        if (hasParameter) errorAt(name, "A getter can't have parameters.");
        if (name.lexeme == "init") errorAt(name, "A getter can't be named 'init'.");
        nextFunctionIsGetter = true; // read (and cleared) by functionBody
    }

    // Like the tree-walker, a method named "init" is the initializer, whatever else is going on.
    FunctionType type = (name.lexeme == "init") ? FunctionType::INITIALIZER : FunctionType::METHOD;
    functionBody(name.lexeme, type, getter ? "getter" : "method"); // leaves the new closure on the stack

    emitConstantOp(OpCode::OP_METHOD, nameConstant);
}

void Compiler::varDeclaration() {
    consume(TokenType::IDENTIFIER, "Expect variable name.");
    Token nameToken = previous();

    // For a LOCAL, declareVariable() records it in `locals` right away (before the initializer is compiled) 
    declareVariable(nameToken);
    size_t globalConstant = (current_().scopeDepth == 0) ? identifierConstant(nameToken) : 0;

    if (match(TokenType::EQUAL)) {
        // `var f = def(n) { ... f(n - 1) ... };` inside a function: the lambda refers to the variable it is being stored in. A named local function can do this because its name is marked initialized before its body is compiled, so do the same here when the initializer IS a function expression.
        if (current_().scopeDepth > 0 && check(TokenType::DEF)) {
            markInitialized();
        }
        expression();
    } else {
        // "var x;" with no initializer -> nil, matching the tree-walker's default. 
        emitConstant(VMValue{std::monostate{}});
    }

    consume(TokenType::SEMICOLON, "Expect ';' after variable declaration.");

    defineVariable(globalConstant);
}

void Compiler::importDeclaration() {
    consume(TokenType::STRING, "Expect a string file path after 'import'.");
    // OP_IMPORT is emitted right after the path so a runtime error (missing file, circular import) reports the line of the path, like the tree-walker.
    emitConstantOp(OpCode::OP_IMPORT, makeConstant(VMValue{previous().lexeme}));

    consume(TokenType::AS, "Expect 'as' after import path.");
    consume(TokenType::IDENTIFIER, "Expect a name after 'as'.");
    Token alias = previous();
    consume(TokenType::SEMICOLON, "Expect ';' after import statement.");

    declareVariable(alias); // a no-op at global scope; for a local, the pushed module object already sits in the slot it names
    size_t globalConstant = (current_().scopeDepth == 0) ? identifierConstant(alias) : 0;
    defineVariable(globalConstant);
}

void Compiler::declareVariable(const Token& name) {
    if (current_().scopeDepth == 0) return; // globals aren't tracked in `locals` at all

    auto& locals = current_().locals;

    // Disallow redeclaring the same name twice in the SAME block
    // e.g. "{ var a = 1; var a = 2; }"  
    for (int i = static_cast<int>(locals.size()) - 1; i >= 0; i--) {
        if (locals[i].depth != -1 && locals[i].depth < current_().scopeDepth) break;
        if (locals[i].name.lexeme == name.lexeme) {
            errorAt(name, "A variable with this name already exists in this scope.");
            return;
        }
    }

    // depth is set to -1 ("not yet initialized") rather than scopeDepth immediately
    locals.push_back(LocalVar{name, -1});
}

void Compiler::markInitialized() {
    if (current_().scopeDepth == 0) return; // no-op for globals — nothing to mark
    current_().locals.back().depth = current_().scopeDepth;
}

void Compiler::defineVariable(size_t globalConstant) {
    if (current_().scopeDepth > 0) {
        markInitialized();
        return;
    }
    emitConstantOp(OpCode::OP_DEFINE_GLOBAL, globalConstant);
}

int Compiler::resolveLocal(FunctionState& state, const Token& name) {
    // Search backward (innermost/most-recently-declared first) so shadowing resolves to the closest enclosing declaration.
    for (int i = static_cast<int>(state.locals.size()) - 1; i >= 0; i--) {
        if (state.locals[i].name.lexeme == name.lexeme) {
            if (state.locals[i].depth == -1) {
                // Found the name, but it's this same declaration, still mid-initializer (see declareVariable()'s sentinel)
                errorAt(name, "Cannot read a local variable in its own initializer.");
                return -1;
            }
            return i; // this local's slot IS its index in `locals`,
                      // relative to this function's OWN call frame
        }
    }
    return -1; // not a local — caller falls back to treating it as a global
}

int Compiler::resolveUpvalue(int functionIndex, const Token& name) {
    if (functionIndex == 0) {
        return -1; // no enclosing function — this IS the top-level script
    }
    int enclosingIndex = functionIndex - 1; // functionStack is nested in compile order, so the immediately enclosing function is always right below this one

    // First check: is `name` a LOCAL declared directly in the immediately enclosing function? If so, this is a one-level capture.
    int local = resolveLocal(functionStack[enclosingIndex], name);
    if (local != -1) {
        // Mark it captured so its scope-exit emits OP_CLOSE_UPVALUE (heap-preserve it) instead of a plain OP_POP 
        functionStack[enclosingIndex].locals[local].isCaptured = true;
        return addUpvalue(functionIndex, static_cast<uint8_t>(local), true);
    }

    // Not a direct local of the enclosing function
    int upvalue = resolveUpvalue(enclosingIndex, name);
    if (upvalue != -1) {
        return addUpvalue(functionIndex, static_cast<uint8_t>(upvalue), false);
    }

    return -1; // not found anywhere outward either — caller treats it as a global
}

int Compiler::addUpvalue(int functionIndex, uint8_t index, bool isLocal) {
    auto& upvalues = functionStack[functionIndex].upvalues;

    // Reuse an existing capture for the exact same (index, isLocal) pair if this function already captures it — avoids redundant duplicate upvalue slots
    for (size_t i = 0; i < upvalues.size(); i++) {
        if (upvalues[i].index == index && upvalues[i].isLocal == isLocal) {
            return static_cast<int>(i);
        }
    }

    if (upvalues.size() >= 256) {
        errorAt(previous(), "Too many closure variables captured in one function (limit 256).");
        return 0;
    }

    upvalues.push_back(UpvalueInfo{index, isLocal});
    return static_cast<int>(upvalues.size() - 1);
}

void Compiler::beginScope() {
    current_().scopeDepth++;
}

void Compiler::endScope() {
    current_().scopeDepth--;
    auto& locals = current_().locals;
    // Pop every local that belonged to the block just exited. 
    // Emitted as individual OP_POP instructions (one per local) rather than a single "pop N" instruction
    while (!locals.empty() && locals.back().depth > current_().scopeDepth) {
        if (locals.back().isCaptured) {
            emitByte(OpCode::OP_CLOSE_UPVALUE);
        } else {
            emitByte(OpCode::OP_POP);
        }
        locals.pop_back();
    }
}

void Compiler::statement() {
    if (match(TokenType::PRINT)) {
        printStatement();
    } else if (match(TokenType::RETURN)) {
        returnStatement();
    } else if (match(TokenType::IF)) {
        ifStatement();
    } else if (match(TokenType::SWITCH)) {
        switchStatement();
    } else if (match(TokenType::WHILE)) {
        whileStatement();
    } else if (match(TokenType::DO)) {
        doWhileStatement();
    } else if (match(TokenType::FOR)) {
        forStatement();
    } else if (match(TokenType::BREAK)) {
        breakStatement();
    } else if (match(TokenType::CONTINUE)) {
        continueStatement();
    } else if (match(TokenType::TRY)) {
        tryStatement();
    } else if (match(TokenType::THROW)) {
        throwStatement();
    } else if (match(TokenType::LEFT_BRACE)) {
        beginScope();
        block();
        endScope();
    } else {
        expressionStatement();
    }
}

void Compiler::block() {
    while (!check(TokenType::RIGHT_BRACE) && !isAtEnd()) {
        declaration();
    }
    consume(TokenType::RIGHT_BRACE, "Expect '}' after block.");
}

void Compiler::printStatement() {
    expression();
    consume(TokenType::SEMICOLON, "Expect ';' after value.");
    emitByte(OpCode::OP_PRINT);
}

void Compiler::returnStatement() {
    if (current_().type == FunctionType::SCRIPT) {
        // The top level of a file (or a REPL line) is not a function. Report it, but still consume the value and the ';' so one mistake gives one error.
        errorAt(previous(), "Can't return from top-level code.");
        if (!match(TokenType::SEMICOLON)) {
            expression();
            consume(TokenType::SEMICOLON, "Expect ';' after return value.");
            emitByte(OpCode::OP_POP);
        }
        return;
    }
    if (current_().type == FunctionType::INITIALIZER) {
        // Like the tree-walker, an initializer's return value is ignored: it always returns `this`. A returned expression is still EVALUATED (for its side effects) and then discarded.
        if (!match(TokenType::SEMICOLON)) {
            expression();
            consume(TokenType::SEMICOLON, "Expect ';' after return value.");
            emitByte(OpCode::OP_POP);
        }
        if (!current_().finallies.empty()) {
            emitExit(0, 0, ExitMode::RETURN_THIS); // run the finally blocks this return leaves, then return `this`
            return;
        }
        emitReturn();
        return;
    }

    if (match(TokenType::SEMICOLON)) {
        // Bare "return;" -> nil, matching the tree-walker's ReturnStmt
        // with no value expression.
        emitByte(OpCode::OP_NIL);
    } else {
        expression();
        consume(TokenType::SEMICOLON, "Expect ';' after return value.");
    }
    if (!current_().finallies.empty()) {
        // Inside a try with a finally: park the value in that try's hidden slot (it is on top of the stack, where the cleanup below would pop it), run the finally blocks, then return it.
        emitByte(OpCode::OP_SET_LOCAL);
        emitByte(static_cast<uint8_t>(current_().finallies.back().retvalSlot));
        emitByte(OpCode::OP_POP);
        emitExit(0, 0, ExitMode::RETURN_VALUE);
        return;
    }
    emitByte(OpCode::OP_RETURN);
}

void Compiler::ifStatement() {
    consume(TokenType::LEFT_PAREN, "Expect '(' after 'if'.");
    expression(); // condition; leaves its value on the stack
    consume(TokenType::RIGHT_PAREN, "Expect ')' after if condition.");

    // Placeholder jump: if the condition is falsey, skip the then-branch entirely.
    size_t thenJump = emitJump(OpCode::OP_JUMP_IF_FALSE);
    emitByte(OpCode::OP_POP); // discard the (truthy) condition value before running the then-branch
    statement();

    // Unconditional jump at the END of the then-branch, to skip past the else-branch entirely
    size_t elseJump = emitJump(OpCode::OP_JUMP);

    patchJump(thenJump); // NOW we know how far to jump if the condition was false — right here
    emitByte(OpCode::OP_POP); // discard the (falsey) condition value before running the else-branch

    if (match(TokenType::ELSE)) {
        statement();
    }
    patchJump(elseJump);
}

// switch (subject) { case a, b: ... default: ... }
// The subject stays on the stack as a hidden local for the whole switch. Each case value is compared with it in turn (GET_LOCAL, value, EQUAL); a match jumps to that clause's body, a miss goes on to the next test, and when every test of a clause has missed the body is skipped. A body that finishes jumps to the end, so there is no fall-through. `default` is last, so its body is simply what runs when every skip has landed on it.
void Compiler::switchStatement() {
    consume(TokenType::LEFT_PAREN, "Expect '(' after 'switch'.");
    beginScope(); // holds the hidden subject
    int switchScopeDepth = current_().scopeDepth;
    expression();
    consume(TokenType::RIGHT_PAREN, "Expect ')' after switch value.");
    consume(TokenType::LEFT_BRACE, "Expect '{' before switch body.");
    current_().locals.push_back(LocalVar{Token(TokenType::IDENTIFIER, " subject", previous().line), switchScopeDepth});
    size_t subjectIndex = current_().locals.size() - 1; // a local's index in `locals` is its stack slot
    if (subjectIndex > 255) {
        errorAt(previous(), "Too many local variables in function.");
        subjectIndex = 255;
    }
    uint8_t subjectSlot = static_cast<uint8_t>(subjectIndex);

    LoopInfo entry{switchScopeDepth, 0, {}, current_().tryDepth};
    entry.isSwitch = true;
    current_().loops.push_back(std::move(entry)); // so `break` finds this switch
    std::vector<size_t> doneJumps;
    bool sawDefault = false;
    while (!check(TokenType::RIGHT_BRACE) && !isAtEnd()) {
        if (sawDefault && (check(TokenType::CASE) || check(TokenType::DEFAULT))) {
            errorAt(peek(), "'default' must be the last clause in a switch.");
        }
        if (match(TokenType::CASE)) {
            std::vector<size_t> toBody;
            do {
                emitByte(OpCode::OP_GET_LOCAL);
                emitByte(subjectSlot);
                expression();
                emitByte(OpCode::OP_EQUAL);
                size_t noMatch = emitJump(OpCode::OP_JUMP_IF_FALSE);
                emitByte(OpCode::OP_POP);                  // matched: discard the comparison result
                toBody.push_back(emitJump(OpCode::OP_JUMP)); // and go to this clause's body
                patchJump(noMatch);
                emitByte(OpCode::OP_POP);                  // missed: discard it and try the next value
            } while (match(TokenType::COMMA));
            consume(TokenType::COLON, "Expect ':' after case value.");
            size_t skipBody = emitJump(OpCode::OP_JUMP); // no value matched: step over the body
            for (size_t jump : toBody) patchJump(jump);
            switchClauseBody();
            doneJumps.push_back(emitJump(OpCode::OP_JUMP));
            patchJump(skipBody);
        } else if (match(TokenType::DEFAULT)) {
            sawDefault = true;
            consume(TokenType::COLON, "Expect ':' after 'default'.");
            switchClauseBody();
        } else {
            errorAt(peek(), "Expect 'case' or 'default' in switch body.");
            // skip to the next clause so one stray statement gives one error (and the loop cannot spin)
            while (!check(TokenType::CASE) && !check(TokenType::DEFAULT) && !check(TokenType::RIGHT_BRACE) && !isAtEnd()) advance();
        }
    }
    consume(TokenType::RIGHT_BRACE, "Expect '}' after switch body.");

    for (size_t jump : doneJumps) patchJump(jump);
    LoopInfo finished = std::move(current_().loops.back()); // by value: compiling the clauses may have grown functionStack
    current_().loops.pop_back();
    for (size_t breakJump : finished.breakJumps) patchJump(breakJump); // `break` has already popped the clause's own locals, so the stack is [.. subject] on every path to here
    endScope(); // pops the subject
}

void Compiler::switchClauseBody() {
    beginScope();
    while (!check(TokenType::CASE) && !check(TokenType::DEFAULT) && !check(TokenType::RIGHT_BRACE) && !isAtEnd()) {
        declaration();
    }
    endScope();
}

void Compiler::whileStatement() {
    size_t loopStart = currentChunk().code.size(); // remember where the condition check begins, to jump back to it

    consume(TokenType::LEFT_PAREN, "Expect '(' after 'while'.");
    expression();
    consume(TokenType::RIGHT_PAREN, "Expect ')' after while condition.");

    size_t exitJump = emitJump(OpCode::OP_JUMP_IF_FALSE);
    emitByte(OpCode::OP_POP); // discard the (truthy) condition before running the body

    current_().loops.push_back(LoopInfo{current_().scopeDepth, loopStart, {}, current_().tryDepth});
    statement();
    LoopInfo loop = std::move(current_().loops.back()); // by value: compiling the body may have grown functionStack, so no reference is held across it
    current_().loops.pop_back();

    emitLoop(loopStart); // jump BACK to re-check the condition

    patchJump(exitJump);
    emitByte(OpCode::OP_POP); // discard the (falsey) condition that caused the loop to exit

    // `break` lands here: after the condition has been discarded, because a break happens inside the body, where the condition was already popped.
    for (size_t breakJump : loop.breakJumps) patchJump(breakJump);
}

void Compiler::doWhileStatement() {
    size_t bodyStart = currentChunk().code.size();

    LoopInfo info{current_().scopeDepth, 0, {}, current_().tryDepth};
    info.forwardContinue = true;
    current_().loops.push_back(std::move(info));
    statement();
    LoopInfo loop = std::move(current_().loops.back()); // by value: compiling the body may have grown functionStack, so no reference is held across it
    current_().loops.pop_back();

    for (size_t continueJump : loop.continueJumps) patchJump(continueJump); // `continue` lands on the condition check

    consume(TokenType::WHILE, "Expect 'while' after the body of a do-while loop.");
    consume(TokenType::LEFT_PAREN, "Expect '(' after 'while'.");
    expression();
    consume(TokenType::RIGHT_PAREN, "Expect ')' after while condition.");
    consume(TokenType::SEMICOLON, "Expect ';' after do-while condition.");

    size_t exitJump = emitJump(OpCode::OP_JUMP_IF_FALSE);
    emitByte(OpCode::OP_POP); // the (truthy) condition
    emitLoop(bodyStart);      // run the body again

    patchJump(exitJump);
    emitByte(OpCode::OP_POP); // the (falsey) condition that ended the loop

    // `break` lands here: a break happens inside the body, where there is no condition on the stack
    for (size_t breakJump : loop.breakJumps) patchJump(breakJump);
}

bool Compiler::checkAhead(int offset, TokenType type) const {
    size_t index = current + static_cast<size_t>(offset);
    return index < tokens.size() && tokens[index].type == type;
}

void Compiler::forInStatement() {
    // "for (var x in xs) body" or "for (var k, v in xs) body".
    
    if (!match(TokenType::VAR)) {
        errorAt(peek(), "Expect 'var' before the loop variable in a for-in loop.");
    }
    consume(TokenType::IDENTIFIER, "Expect loop variable name.");
    Token name = previous();
    Token valueName = name; // only meaningful when twoVars
    bool twoVars = false;
    if (match(TokenType::COMMA)) {
        twoVars = true;
        consume(TokenType::IDENTIFIER, "Expect second loop variable name.");
        valueName = previous();
        if (valueName.lexeme == name.lexeme) errorAt(valueName, "The two loop variables must have different names.");
    }
    consume(TokenType::IN, "Expect 'in' after the loop variable.");

    beginScope(); // holds the two hidden locals
    int loopScopeDepth = current_().scopeDepth;

    expression();
    consume(TokenType::RIGHT_PAREN, "Expect ')' after for-in clause.");
    emitByte(twoVars ? OpCode::OP_ITER_PREP2 : OpCode::OP_ITER_PREP); // a runtime error here reports the line of the ")", like the tree-walker
    current_().locals.push_back(LocalVar{Token(TokenType::IDENTIFIER, " iterable", previous().line), loopScopeDepth});
    if (twoVars) {
        // OP_ITER_PREP2 also pushed the "kind" (array/string or flattened map) just above the iterable
        current_().locals.push_back(LocalVar{Token(TokenType::IDENTIFIER, " kind", previous().line), loopScopeDepth});
    }
    emitConstant(VMValue{0.0});
    current_().locals.push_back(LocalVar{Token(TokenType::IDENTIFIER, " position", previous().line), loopScopeDepth});

    size_t loopStart = currentChunk().code.size();
    size_t exitJump = emitJump(twoVars ? OpCode::OP_ITER_NEXT2 : OpCode::OP_ITER_NEXT);

    beginScope(); // one scope per iteration, holding just `x` (or `k` and `v`)
    current_().locals.push_back(LocalVar{name, current_().scopeDepth}); // the element OP_ITER_NEXT just pushed already sits in its slot
    if (twoVars) current_().locals.push_back(LocalVar{valueName, current_().scopeDepth}); // OP_ITER_NEXT2 pushed the second value right after the first

    current_().loops.push_back(LoopInfo{loopScopeDepth, loopStart, {}, current_().tryDepth});
    statement();
    LoopInfo loop = std::move(current_().loops.back()); // by value: compiling the body may have grown functionStack
    current_().loops.pop_back();

    endScope(); // pops `x` (or `k` and `v`), closing its upvalue first if a closure captured it
    emitLoop(loopStart);

    patchJump(exitJump); // the iterable ran out `break` lands in the same place: it has already discarded `x` and the body's locals, so the stack is [.. array position] on both paths.
    for (size_t breakJump : loop.breakJumps) patchJump(breakJump);

    endScope(); // pops the position and the array
}

void Compiler::forStatement() {
    // A comma right after the name can only be the two-variable form: a classic for-loop's "var i" is followed by "=" or ";".
    if (check(TokenType::LEFT_PAREN) &&
        ((checkAhead(1, TokenType::VAR) && checkAhead(2, TokenType::IDENTIFIER) && (checkAhead(3, TokenType::IN) || checkAhead(3, TokenType::COMMA))) ||
         (checkAhead(1, TokenType::IDENTIFIER) && (checkAhead(2, TokenType::IN) || (checkAhead(2, TokenType::COMMA) && checkAhead(3, TokenType::IDENTIFIER) && checkAhead(4, TokenType::IN)))))) {
        advance(); // the "("
        forInStatement();
        return;
    }

    // "for (init; cond; incr) body" — compiled directly to the equivalent jump/loop bytecode
    beginScope(); // so a "var i" in the init-clause is scoped to the loop, matching the tree-walker

    consume(TokenType::LEFT_PAREN, "Expect '(' after 'for'.");

    if (match(TokenType::SEMICOLON)) {
        // no initializer
    } else if (match(TokenType::VAR)) {
        varDeclaration(); // consumes its own trailing ';'
    } else {
        expressionStatement(); // consumes its own trailing ';'
    }

    size_t loopStart = currentChunk().code.size();

    // Condition is optional; if omitted, treat as "always true" (infinite loop, same as the tree-walker's for-loop desugaring).
    size_t exitJump = static_cast<size_t>(-1);
    bool hasCondition = !check(TokenType::SEMICOLON);
    if (hasCondition) {
        expression();
        consume(TokenType::SEMICOLON, "Expect ';' after loop condition.");
        exitJump = emitJump(OpCode::OP_JUMP_IF_FALSE);
        emitByte(OpCode::OP_POP); // discard the (truthy) condition
    } else {
        consume(TokenType::SEMICOLON, "Expect ';' after loop condition.");
    }

    // The increment clause is parsed HERE (before the body) but must EXECUTE after the body each iteration. 
    if (!check(TokenType::RIGHT_PAREN)) {
        size_t bodyJump = emitJump(OpCode::OP_JUMP);
        size_t incrementStart = currentChunk().code.size();

        statementExpression(TokenType::RIGHT_PAREN); // the increment expression, e.g. "i = i + 1" or "i++"
        emitByte(OpCode::OP_POP); // it's a bare expression — discard its unused result

        consume(TokenType::RIGHT_PAREN, "Expect ')' after for clauses.");

        emitLoop(loopStart);      // after the increment, jump back to re-check the condition
        loopStart = incrementStart; // the BODY's end should now loop back to the increment, not the condition
        patchJump(bodyJump);      // the jump we emitted above lands here — right before the body
    } else {
        consume(TokenType::RIGHT_PAREN, "Expect ')' after for clauses.");
    }

    // From here `loopStart` is where `continue` must go: the increment clause if there is one (it was just assigned above), otherwise the condition.
    // The loop's scope depth is the for-scope's own (it holds `var i`), so break/continue leave `i` alone and discard only what the body declared.
    current_().loops.push_back(LoopInfo{current_().scopeDepth, loopStart, {}, current_().tryDepth});
    statement(); // the loop body
    LoopInfo loop = std::move(current_().loops.back());
    current_().loops.pop_back();

    emitLoop(loopStart);

    if (hasCondition) {
        patchJump(exitJump);
        emitByte(OpCode::OP_POP); // discard the (falsey) condition that caused the loop to exit
    }

    // `break` lands here: after the loop (and after the condition was discarded), but BEFORE endScope() pops the loop variable, which the break path still has on the stack.
    for (size_t breakJump : loop.breakJumps) patchJump(breakJump);

    endScope();
}

void Compiler::expressionStatement() {
    statementExpression(TokenType::SEMICOLON);
    consume(TokenType::SEMICOLON, "Expect ';' after expression.");
    // Discard the expression's unused result, matching the tree-walker's ExpressionStmt (evaluate and discard) 
    emitByte(OpCode::OP_POP);
}

// expressions (Pratt parsing)

// Maps a compound-assignment token (+= -= *= /= %= **=) to the arithmetic opcode it applies.
// Returns false if `type` isn't one, leaving `op` untouched.
static bool compoundAssignOp(TokenType type, OpCode& op) {
    switch (type) {
        case TokenType::PLUS_EQUAL:    op = OpCode::OP_ADD;      return true;
        case TokenType::MINUS_EQUAL:   op = OpCode::OP_SUBTRACT; return true;
        case TokenType::STAR_EQUAL:    op = OpCode::OP_MULTIPLY; return true;
        case TokenType::SLASH_EQUAL:   op = OpCode::OP_DIVIDE;   return true;
        case TokenType::PERCENT_EQUAL: op = OpCode::OP_MODULO;   return true;
        case TokenType::STAR_STAR_EQUAL: op = OpCode::OP_POWER;  return true;
        default: return false;
    }
}

void Compiler::expression() {
    parsePrecedence(Precedence::ASSIGNMENT);
    if (check(TokenType::PLUS_PLUS) || check(TokenType::MINUS_MINUS)) {
        advance(); // reported, not fatal: compiling carries on, the program just won't run
        errorAt(previous(), "'++' and '--' can only be used as statements, not inside an expression.");
    }
}

// `target++;` and `target--;` are statements (see the tree-walker's Parser::statementExpression for why). The single-pass compiler has no AST to look back at, so it works out in advance WHICH token may be the ++/--: the one right before the end of the statement at bracket depth 0. A target's accessor then treats exactly that token like `+=` with an implicit 1. Any other ++/-- (inside brackets, after a non-target like `f()`, in the middle of an expression) is left alone and ends up as an error.
size_t Compiler::findTrailingIncDec(TokenType terminator) const {
    int depth = 0;
    for (size_t i = current; i < tokens.size(); i++) {
        TokenType t = tokens[i].type;
        if (t == TokenType::END_OF_FILE) return NO_INCDEC;
        bool ends = false;
        if (t == TokenType::LEFT_PAREN || t == TokenType::LEFT_BRACKET || t == TokenType::LEFT_BRACE) {
            depth++;
        } else if (t == TokenType::RIGHT_PAREN || t == TokenType::RIGHT_BRACKET || t == TokenType::RIGHT_BRACE) {
            if (depth == 0) {
                if (t != terminator) return NO_INCDEC; // the enclosing construct closed first: not our statement's end
                ends = true;
            } else {
                depth--;
            }
        } else if (t == terminator && depth == 0) {
            ends = true;
        }
        if (ends) {
            if (i > current && (tokens[i - 1].type == TokenType::PLUS_PLUS || tokens[i - 1].type == TokenType::MINUS_MINUS)) return i - 1;
            return NO_INCDEC;
        }
    }
    return NO_INCDEC;
}

void Compiler::statementExpression(TokenType terminator) {
    size_t savedAt = incDecAt;
    int savedDepth = incDecDepth;
    incDecAt = findTrailingIncDec(terminator);
    incDecDepth = parseDepth + 1; // the depth the parsePrecedence() below will run at
    parsePrecedence(Precedence::ASSIGNMENT); // not expression(): this is where a trailing ++/-- is allowed
    if (incDecAt != NO_INCDEC && current == incDecAt) {
        // Nobody consumed it, so what came before it is not a variable, property or index (or it is nested inside something, as in `x = y++`).
        advance();
        errorAt(previous(), "Invalid increment/decrement target.");
    }
    incDecAt = savedAt;
    incDecDepth = savedDepth;
}

void Compiler::conditional(bool) {
    // The condition is already on the stack and the "?" is consumed. Same shape as an if/else, except that each branch leaves its value on the stack.
    size_t elseJump = emitJump(OpCode::OP_JUMP_IF_FALSE);
    emitByte(OpCode::OP_POP);          // the condition was truthy: discard it
    expression();                      // the "?" branch: any expression, assignment included
    consume(TokenType::COLON, "Expect ':' after the '?' branch of a conditional expression.");
    size_t endJump = emitJump(OpCode::OP_JUMP);
    patchJump(elseJump);
    emitByte(OpCode::OP_POP);          // the condition was falsey: discard it
    parsePrecedence(Precedence::CONDITIONAL); // the ":" branch; at this level so that a ? b : c ? d : e is right-associative
    patchJump(endJump);
}

void Compiler::parsePrecedence(Precedence precedence) {
    struct DepthGuard { int& depth; explicit DepthGuard(int& d) : depth(d) { depth++; } ~DepthGuard() { depth--; } } depthGuard(parseDepth);
    advance();
    ParseFn prefixRule = getRule(previous().type).prefix;
    if (!prefixRule) {
        errorAt(previous(), "Expect expression.");
        return;
    }

    // Only allow the expression we're about to parse to be treated as an assignment TARGET if we were entered at ASSIGNMENT precedence or lower
    bool canAssign = precedence <= Precedence::ASSIGNMENT;
    (this->*prefixRule)(canAssign);

    while (precedence <= getRule(peek().type).precedence) {
        advance();
        ParseFn infixRule = getRule(previous().type).infix;
        (this->*infixRule)(canAssign);
    }

    // If canAssign was true but nothing consumed the "=" (e.g. the parsed expression wasn't a valid assignment target)
    // a stray "=" left over here is a real error rather than silently ignored.
    if (canAssign && match(TokenType::EQUAL)) {
        errorAt(previous(), "Invalid assignment target.");
    }
    // Same for a leftover compound operator (e.g. "1 += 2" or "a + b += c"); same message as the tree-walker's parser.
    OpCode ignored = OpCode::OP_ADD;
    if (canAssign && compoundAssignOp(peek().type, ignored)) {
        advance();
        errorAt(previous(), "Invalid compound assignment target.");
    }
}

void Compiler::number(bool) {
    double value = std::stod(previous().lexeme);
    emitConstant(value);
}

void Compiler::stringLiteral(bool) {
    // The lexer already strips the surrounding quotes when it produces the STRING token's lexeme, so we can just store it directly as a VMValue string.
    emitConstant(VMValue{previous().lexeme});
}

void Compiler::literal(bool) {
    switch (previous().type) {
        case TokenType::TRUE:  emitByte(OpCode::OP_TRUE);  break;
        case TokenType::FALSE: emitByte(OpCode::OP_FALSE); break;
        case TokenType::NIL:   emitByte(OpCode::OP_NIL);   break;
        default: break; // unreachable given the parse-rule table below
    }
}

void Compiler::grouping(bool) {
    expression();
    consume(TokenType::RIGHT_PAREN, "Expect ')' after expression.");
}

void Compiler::unary(bool) {
    TokenType opType = previous().type;
    parsePrecedence(Precedence::UNARY); // compile the operand
    if (opType == TokenType::MINUS) {
        emitByte(OpCode::OP_NEGATE);
    } else if (opType == TokenType::BANG) {
        emitByte(OpCode::OP_NOT);
    }
}

// base ** exponent. The exponent is compiled at UNARY level: that lets it start with a unary minus (2 ** -1) and, since "**" itself outranks UNARY, makes the operator right-associative (2 ** 3 ** 2 is 2 ** 9).
void Compiler::power(bool) {
    parsePrecedence(Precedence::UNARY);
    emitByte(OpCode::OP_POWER);
}

void Compiler::binary(bool) {
    TokenType opType = previous().type;
    const ParseRule& rule = getRule(opType);
    // +1 so same-precedence operators are left-associative: parsing the right operand stops at, rather than including, another operator of this same precedence (e.g. "1 - 2 - 3" groups as "(1-2)-3").
    parsePrecedence(static_cast<Precedence>(static_cast<int>(rule.precedence) + 1));

    switch (opType) {
        case TokenType::PLUS:          emitByte(OpCode::OP_ADD);      break;
        case TokenType::MINUS:         emitByte(OpCode::OP_SUBTRACT); break;
        case TokenType::STAR:          emitByte(OpCode::OP_MULTIPLY); break;
        case TokenType::SLASH:         emitByte(OpCode::OP_DIVIDE);   break;
        case TokenType::PERCENT:       emitByte(OpCode::OP_MODULO);   break;
        case TokenType::EQUAL_EQUAL:   emitByte(OpCode::OP_EQUAL);    break;
        case TokenType::BANG_EQUAL:    emitByte(OpCode::OP_EQUAL); emitByte(OpCode::OP_NOT); break;
        case TokenType::GREATER:       emitByte(OpCode::OP_GREATER);  break;
        case TokenType::GREATER_EQUAL: emitByte(OpCode::OP_LESS); emitByte(OpCode::OP_NOT); break;
        case TokenType::LESS:          emitByte(OpCode::OP_LESS);     break;
        case TokenType::LESS_EQUAL:    emitByte(OpCode::OP_GREATER); emitByte(OpCode::OP_NOT); break;
        default: break; // unreachable given the parse-rule table below
    }
}

void Compiler::and_(bool) {
    // Short-circuit: if the left operand (already on the stack) is falsey, skip evaluating the right operand entirely and leave the falsey left value as the whole expression's result
    size_t endJump = emitJump(OpCode::OP_JUMP_IF_FALSE);
    emitByte(OpCode::OP_POP); // left was truthy — discard it, result becomes whatever the right side is
    parsePrecedence(Precedence::AND);
    patchJump(endJump);
}

void Compiler::or_(bool) {
    // Mirror of and_(): if the left operand is truthy, skip the right operand and keep the left value as the result.
    size_t elseJump = emitJump(OpCode::OP_JUMP_IF_FALSE);
    size_t endJump = emitJump(OpCode::OP_JUMP);
    patchJump(elseJump);
    emitByte(OpCode::OP_POP);
    parsePrecedence(Precedence::OR);
    patchJump(endJump);
}

void Compiler::variable(bool canAssign) {
    namedVariable(previous(), canAssign);
}

void Compiler::namedVariable(const Token& name, bool canAssign) {
    int localSlot = resolveLocal(current_(), name);

    OpCode getOp, setOp;
    size_t operand;           // a local/upvalue slot (one byte) or, for a global, a constant-pool index (may need OP_WIDE)
    bool isGlobal = false;
    if (localSlot != -1) {
        getOp = OpCode::OP_GET_LOCAL;
        setOp = OpCode::OP_SET_LOCAL;
        operand = static_cast<uint8_t>(localSlot);
    } else {
        int upvalueSlot = resolveUpvalue(static_cast<int>(functionStack.size()) - 1, name);
        if (upvalueSlot != -1) {
            getOp = OpCode::OP_GET_UPVALUE;
            setOp = OpCode::OP_SET_UPVALUE;
            operand = static_cast<uint8_t>(upvalueSlot);
        } else {
            getOp = OpCode::OP_GET_GLOBAL;
            setOp = OpCode::OP_SET_GLOBAL;
            operand = identifierConstant(name);
            isGlobal = true;
        }
    }
    auto emitOp = [&](OpCode op) {
        if (isGlobal) {
            emitConstantOp(op, operand);
        } else {
            emitByte(op);
            emitByte(static_cast<uint8_t>(operand));
        }
    };

    OpCode compoundOp = OpCode::OP_ADD; // only meaningful when compoundAssignOp() returns true below
    if (canAssign && match(TokenType::EQUAL)) {
        expression();
        emitOp(setOp);
    } else if (canAssign && compoundAssignOp(peek().type, compoundOp)) {
        // "x op= value" means "x = x op value": read x, evaluate value, apply op, store back.
        advance();
        emitOp(getOp);
        expression();
        emitByte(compoundOp);
        emitOp(setOp);
    } else if (canAssign && atIncDec()) {
        // "x++" / "x--" as a statement: "x += 1" / "x -= 1".
        OpCode incDecOp = peek().type == TokenType::PLUS_PLUS ? OpCode::OP_ADD : OpCode::OP_SUBTRACT;
        advance();
        emitOp(getOp);
        emitConstant(VMValue{1.0});
        emitByte(incDecOp);
        emitOp(setOp);
    } else {
        emitOp(getOp);
    }
}

void Compiler::call(bool) {
    bool hasSpread = false;
    uint8_t argCount = argumentList(hasSpread);
    if (hasSpread) {
        emitByte(OpCode::OP_CALL_SPREAD); // the arguments are one array on the stack; the count is known only at run time
        return;
    }
    emitByte(OpCode::OP_CALL);
    emitByte(argCount);
}

void Compiler::thisExpr(bool) {
    if (inStaticMethod) {
        errorAt(previous(), "Can't use 'this' in a static method.");
        return;
    }
    if (classStack.empty()) {
        // The tree-walker only finds this out at run time ("Undefined variable 'this'."); the VM can tell from the source text alone.
        errorAt(previous(), "Can't use 'this' outside of a class.");
        return;
    }
    namedVariable(previous(), false); // `this` is simply local slot 0 of the enclosing method (or an upvalue of it, from a nested function)
}

void Compiler::superExpr(bool) {
    Token keyword = previous();
    if (inStaticMethod) {
        errorAt(keyword, "Can't use 'super' in a static method.");
    } else if (classStack.empty()) {
        errorAt(keyword, "Can't use 'super' outside of a class.");
    } else if (!classStack.back()) {
        errorAt(keyword, "Can't use 'super' in a class with no superclass.");
    }
    consume(TokenType::DOT, "Expect '.' after 'super'.");
    consume(TokenType::IDENTIFIER, "Expect superclass method name.");
    size_t nameConstant = identifierConstant(previous());

    namedVariable(Token(TokenType::THIS, "this", keyword.line), false);   // the receiver ...
    namedVariable(Token(TokenType::SUPER, "super", keyword.line), false); // ... and the superclass of the class this code was written in
    emitConstantOp(OpCode::OP_GET_SUPER, nameConstant);
}

uint8_t Compiler::argumentList(bool& hasSpread) {
    uint8_t count = 0;
    if (!check(TokenType::RIGHT_PAREN)) {
        do {
            bool spread = match(TokenType::ELLIPSIS);
            if (spread && !hasSpread) {
                // The first `...`: the plain arguments compiled so far are already on the stack, so gather them into an array. From here on every argument is added to that array (OP_ARRAY_APPEND / OP_ARRAY_EXTEND), and OP_CALL_SPREAD unpacks it for the call.
                hasSpread = true;
                emitByte(OpCode::OP_ARRAY);
                emitByte(0); // OP_ARRAY's 2-byte count: at most 255 plain arguments can precede the first spread, so the high byte is 0
                emitByte(count);
            }
            expression();
            if (count == 255) {
                errorAt(previous(), "Can't have more than 255 arguments.");
            } else {
                count++;
            }
            if (hasSpread) emitByte(spread ? OpCode::OP_ARRAY_EXTEND : OpCode::OP_ARRAY_APPEND); // emitted right after the expression, so an error is reported on its last line (the tree-walker does the same)
        } while (match(TokenType::COMMA));
    }
    consume(TokenType::RIGHT_PAREN, "Expect ')' after arguments.");
    return count;
}

bool Compiler::literalHasSpread() const {
    int depth = 0;
    for (size_t i = static_cast<size_t>(current); i < tokens.size(); i++) {
        switch (tokens[i].type) {
            case TokenType::LEFT_PAREN: case TokenType::LEFT_BRACKET: case TokenType::LEFT_BRACE: depth++; break;
            case TokenType::RIGHT_PAREN: case TokenType::RIGHT_BRACKET: case TokenType::RIGHT_BRACE:
                if (depth == 0) return false; // the literal's own closing bracket
                depth--;
                break;
            case TokenType::ELLIPSIS: if (depth == 0) return true; break;
            case TokenType::END_OF_FILE: return false;
            default: break;
        }
    }
    return false;
}

void Compiler::arrayLiteral(bool) {
    // The "[" is already consumed.
    if (literalHasSpread()) {
        // A literal with a spread is built one element at a time: an empty array first, then each element is appended (OP_ARRAY_APPEND) or, for `...xs`, all of xs is (OP_ARRAY_EXTEND, emitted right after the expression so a bad spread is reported on its last line, as in the tree-walker).
        emitByte(OpCode::OP_ARRAY);
        emitByte(0);
        emitByte(0);
        do {
            bool spread = match(TokenType::ELLIPSIS);
            expression();
            emitByte(spread ? OpCode::OP_ARRAY_EXTEND : OpCode::OP_ARRAY_APPEND);
        } while (match(TokenType::COMMA));
        consume(TokenType::RIGHT_BRACKET, "Expect ']' after array elements.");
        return;
    }
    // Each element's value is left on the stack; OP_ARRAY then gathers them into one array.
    int count = 0;
    if (!check(TokenType::RIGHT_BRACKET)) {
        do {
            expression();
            if (count == 65535) {
                errorAt(previous(), "Can't have more than 65535 elements in an array literal.");
            }
            count++;
        } while (match(TokenType::COMMA));
    }
    consume(TokenType::RIGHT_BRACKET, "Expect ']' after array elements.");
    emitByte(OpCode::OP_ARRAY);
    emitByte(static_cast<uint8_t>((count >> 8) & 0xFF)); // 2-byte big-endian count, like jump offsets
    emitByte(static_cast<uint8_t>(count & 0xFF));
}

void Compiler::mapLiteral(bool) {
    // The "{" is already consumed.
    if (literalHasSpread()) {
        // A literal with a spread is built one entry at a time: an empty map first, then each entry is added with its key checked (OP_MAP_PUT, right after the value) or, for `...m`, all of m is (OP_MAP_EXTEND, right after the expression); a later entry wins over an earlier one with the same key. The tree-walker does the same.
        emitByte(OpCode::OP_MAP);
        emitByte(0);
        emitByte(0);
        do {
            if (match(TokenType::ELLIPSIS)) {
                expression();
                emitByte(OpCode::OP_MAP_EXTEND);
            } else {
                expression();
                consume(TokenType::COLON, "Expect ':' after map key.");
                expression();
                emitByte(OpCode::OP_MAP_PUT);
            }
        } while (match(TokenType::COMMA));
        consume(TokenType::RIGHT_BRACE, "Expect '}' after map entries.");
        return;
    }
    // Each key is an expression (usually a string literal); each entry leaves its key, then its value, on the stack, and OP_MAP gathers them all and checks the keys.
    int count = 0;
    if (!check(TokenType::RIGHT_BRACE)) {
        do {
            expression();
            consume(TokenType::COLON, "Expect ':' after map key.");
            expression();
            if (count == 65535) {
                errorAt(previous(), "Can't have more than 65535 entries in a map literal.");
            }
            count++;
        } while (match(TokenType::COMMA));
    }
    consume(TokenType::RIGHT_BRACE, "Expect '}' after map entries.");
    emitByte(OpCode::OP_MAP);
    emitByte(static_cast<uint8_t>((count >> 8) & 0xFF)); // 2-byte big-endian count, like array literals and jumps
    emitByte(static_cast<uint8_t>(count & 0xFF));
}

void Compiler::index(bool canAssign) {
    // The object is already on the stack; the "[" is consumed.
    bool hasStart = false;
    if (!check(TokenType::COLON)) {
        expression(); // the index, or the start of a slice
        hasStart = true;
    }
    if (match(TokenType::COLON)) {
        // a[start:end], either side optional: an omitted bound pushes nothing and its flag bit stays clear. (A ternary inside the brackets, a[c ? 1 : 2], is consumed whole by expression(), so a ':' seen here is the slice's.)
        bool hasEnd = false;
        if (!check(TokenType::RIGHT_BRACKET)) {
            expression();
            hasEnd = true;
        }
        consume(TokenType::RIGHT_BRACKET, "Expect ']' after slice.");
        emitByte(OpCode::OP_SLICE);
        emitByte(static_cast<uint8_t>((hasStart ? 1 : 0) | (hasEnd ? 2 : 0)));
        return; // a slice is not an assignment target: an "=" after it is reported by the caller
    }
    consume(TokenType::RIGHT_BRACKET, "Expect ']' after index.");

    OpCode compoundOp = OpCode::OP_ADD; // only meaningful when compoundAssignOp() returns true below
    if (canAssign && match(TokenType::EQUAL)) {
        expression();
        emitByte(OpCode::OP_SET_INDEX);
    } else if (canAssign && compoundAssignOp(peek().type, compoundOp)) {
        // "a[i] op= v": unlike a plain variable, naming the target twice would evaluate `a` and `i` twice (a[next()] += 1 would call next() twice). So duplicate the already-evaluated pair instead: read through the copy, leave the original pair for the store.
        advance();
        emitByte(OpCode::OP_DUP2);      // [a i]         -> [a i a i]
        emitByte(OpCode::OP_GET_INDEX); // [a i a i]     -> [a i current]   (type and range errors surface here, BEFORE the right side runs, like the tree-walker)
        expression();                    //               -> [a i current v]
        emitByte(compoundOp);            //               -> [a i result]
        emitByte(OpCode::OP_SET_INDEX); //               -> [result]
    } else if (canAssign && atIncDec()) {
        // "a[i]++" / "a[i]--" as a statement: "a[i] += 1" / "a[i] -= 1", the pair evaluated once.
        OpCode incDecOp = peek().type == TokenType::PLUS_PLUS ? OpCode::OP_ADD : OpCode::OP_SUBTRACT;
        advance();
        emitByte(OpCode::OP_DUP2);       // [a i]         -> [a i a i]
        emitByte(OpCode::OP_GET_INDEX);  //               -> [a i current]
        emitConstant(VMValue{1.0});      //               -> [a i current 1]
        emitByte(incDecOp);              //               -> [a i result]
        emitByte(OpCode::OP_SET_INDEX);  //               -> [result]
    } else {
        emitByte(OpCode::OP_GET_INDEX);
    }
}

void Compiler::dot(bool canAssign) {
    consume(TokenType::IDENTIFIER, "Expect property name after '.'.");
    size_t nameConstant = identifierConstant(previous());

    OpCode compoundOp = OpCode::OP_ADD; // only meaningful when compoundAssignOp() returns true below
    if (canAssign && match(TokenType::EQUAL)) {
        // The tree-walker checks that the object can hold fields BEFORE evaluating the right side, so a bad target must fail before the right side's side effects.
        emitByte(OpCode::OP_CHECK_FIELDS);
        expression();
        emitConstantOp(OpCode::OP_SET_PROPERTY, nameConstant);
    } else if (canAssign && compoundAssignOp(peek().type, compoundOp)) {
        // "obj.x op= v": like a[i] += v, the object must be evaluated ONCE, so duplicate it instead of naming it twice.
        advance();
        emitByte(OpCode::OP_CHECK_FIELDS);
        emitByte(OpCode::OP_DUP);          // [obj]      -> [obj obj]
        emitConstantOp(OpCode::OP_GET_PROPERTY, nameConstant); // [obj obj]  -> [obj current]
        expression();                      //            -> [obj current v]
        emitByte(compoundOp);              //            -> [obj result]
        emitConstantOp(OpCode::OP_SET_PROPERTY, nameConstant); //            -> [result]
    } else if (canAssign && atIncDec()) {
        // "obj.x++" / "obj.x--" as a statement: "obj.x += 1" / "obj.x -= 1", the object evaluated once.
        OpCode incDecOp = peek().type == TokenType::PLUS_PLUS ? OpCode::OP_ADD : OpCode::OP_SUBTRACT;
        advance();
        emitByte(OpCode::OP_CHECK_FIELDS);
        emitByte(OpCode::OP_DUP);          // [obj]      -> [obj obj]
        emitConstantOp(OpCode::OP_GET_PROPERTY, nameConstant); // [obj obj]  -> [obj current]
        emitConstant(VMValue{1.0});        //            -> [obj current 1]
        emitByte(incDecOp);                //            -> [obj result]
        emitConstantOp(OpCode::OP_SET_PROPERTY, nameConstant); //            -> [result]
    } else {
        emitConstantOp(OpCode::OP_GET_PROPERTY, nameConstant);
    }
}

size_t Compiler::identifierConstant(const Token& name) {
    // Reuses the same constant pool OP_CONSTANT already draws from. a variable's name is stored as a VMValue string, exactly like a number literal is stored as a VMValue double.
    return makeConstant(VMValue{name.lexeme});
}

size_t Compiler::makeConstant(VMValue value) {
    int index = currentChunk().addConstant(std::move(value));
    if (index < 0) {
        if (!current_().reportedConstantOverflow) {
            current_().reportedConstantOverflow = true;
            errorAt(previous(), "Too many constants in one function.");
        }
        return 0;
    }
    return static_cast<size_t>(index);
}

// parse rule table
// One entry per TokenType this increment cares about; every other token type gets {nullptr, nullptr, NONE} via the default-constructed fallback in getRule().

const Compiler::ParseRule& Compiler::getRule(TokenType type) {
    static const ParseRule numberRule     = { &Compiler::number,       nullptr,           Precedence::NONE };
    static const ParseRule stringRule     = { &Compiler::stringLiteral, nullptr,          Precedence::NONE };
    static const ParseRule literalRule    = { &Compiler::literal,      nullptr,           Precedence::NONE };
    static const ParseRule termRule       = { nullptr,                 &Compiler::binary, Precedence::TERM };
    static const ParseRule powerRule      = { nullptr,                 &Compiler::power,  Precedence::POWER };
    static const ParseRule factorRule     = { nullptr,                 &Compiler::binary, Precedence::FACTOR };
    static const ParseRule minusRule      = { &Compiler::unary,        &Compiler::binary, Precedence::TERM }; // '-' is BOTH unary and binary
    static const ParseRule bangRule       = { &Compiler::unary,        nullptr,           Precedence::NONE }; // '!' is unary-only
    static const ParseRule equalityRule   = { nullptr,                 &Compiler::binary, Precedence::EQUALITY };
    static const ParseRule comparisonRule = { nullptr,                 &Compiler::binary, Precedence::COMPARISON };
    static const ParseRule andRule        = { nullptr,                 &Compiler::and_,   Precedence::AND };
    static const ParseRule orRule         = { nullptr,                 &Compiler::or_,    Precedence::OR };
    static const ParseRule variableRule   = { &Compiler::variable,     nullptr,           Precedence::NONE };
    static const ParseRule parenRule      = { &Compiler::grouping,     &Compiler::call,   Precedence::CALL };
    static const ParseRule bracketRule    = { &Compiler::arrayLiteral, &Compiler::index,  Precedence::CALL }; // '[' starts an array literal in prefix position and an index in infix position
    static const ParseRule dotRule        = { nullptr,                 &Compiler::dot,    Precedence::CALL };
    static const ParseRule braceRule      = { &Compiler::mapLiteral,   nullptr,           Precedence::NONE }; // prefix only: a map literal
    static const ParseRule thisRule       = { &Compiler::thisExpr,     nullptr,           Precedence::NONE };
    static const ParseRule functionRule   = { &Compiler::functionExpression, nullptr,     Precedence::NONE }; // prefix only: `def(...) { ... }` as an expression
    static const ParseRule superRule      = { &Compiler::superExpr,    nullptr,           Precedence::NONE };
    static const ParseRule questionRule   = { nullptr,                 &Compiler::conditional, Precedence::CONDITIONAL };
    static const ParseRule noRule         = { nullptr,                 nullptr,           Precedence::NONE };

    switch (type) {
        case TokenType::NUMBER:         return numberRule;
        case TokenType::STRING:         return stringRule;
        case TokenType::TRUE:
        case TokenType::FALSE:
        case TokenType::NIL:            return literalRule;
        case TokenType::IDENTIFIER:     return variableRule;
        case TokenType::LEFT_PAREN:     return parenRule;
        case TokenType::LEFT_BRACKET:   return bracketRule;
        case TokenType::LEFT_BRACE:     return braceRule;
        case TokenType::THIS:           return thisRule;
        case TokenType::DEF:            return functionRule;
        case TokenType::SUPER:          return superRule;
        case TokenType::DOT:            return dotRule;
        case TokenType::MINUS:          return minusRule;
        case TokenType::PLUS:           return termRule;
        case TokenType::SLASH:
        case TokenType::STAR:
        case TokenType::PERCENT:        return factorRule;
        case TokenType::STAR_STAR:      return powerRule;
        case TokenType::BANG:           return bangRule;
        case TokenType::BANG_EQUAL:
        case TokenType::EQUAL_EQUAL:    return equalityRule;
        case TokenType::GREATER:
        case TokenType::GREATER_EQUAL:
        case TokenType::LESS:
        case TokenType::LESS_EQUAL:     return comparisonRule;
        case TokenType::AND:            return andRule;
        case TokenType::OR:             return orRule;
        case TokenType::QUESTION:       return questionRule;
        default:                        return noRule;
    }
}

// token-stream helpers

const Token& Compiler::peek() const { return tokens[current]; }
const Token& Compiler::previous() const { return tokens[current - 1]; }
bool Compiler::isAtEnd() const { return peek().type == TokenType::END_OF_FILE; }

Token Compiler::advance() {
    if (!isAtEnd()) current++;
    return previous();
}

bool Compiler::check(TokenType type) const {
    if (isAtEnd()) return false;
    return peek().type == type;
}

bool Compiler::match(TokenType type) {
    if (!check(type)) return false;
    advance();
    return true;
}

void Compiler::consume(TokenType type, const std::string& message) {
    if (check(type)) {
        advance();
        return;
    }
    errorAt(peek(), message);
}

void Compiler::errorAt(const Token& token, const std::string& message) {
    hadError = true;
    std::cerr << "[line " << token.line << "] Compile error";
    if (token.type == TokenType::END_OF_FILE) {
        std::cerr << " at end";
    } else {
        std::cerr << " at '" << token.lexeme << "'";
    }
    std::cerr << ": " << message << "\n";
}

// bytecode emission

int Compiler::currentLine() const {
    // previous() is the token most recently consumed — attributing
    // emitted bytecode to it gives reasonable line numbers for errors.
    return current > 0 ? tokens[current - 1].line : 0;
}

void Compiler::emitByte(uint8_t byte) {
    currentChunk().write(byte, currentLine());
}

void Compiler::emitByte(OpCode op) {
    currentChunk().write(op, currentLine());
}

void Compiler::emitConstant(VMValue value) {
    emitConstantOp(OpCode::OP_CONSTANT, makeConstant(std::move(value)));
}

void Compiler::emitConstantOp(OpCode op, size_t constantIndex) {
    if (constantIndex <= 0xFF) {
        emitByte(op);
        emitByte(static_cast<uint8_t>(constantIndex));
    } else {
        emitByte(OpCode::OP_WIDE); // tells the VM the operand of the NEXT instruction is 2 bytes
        emitByte(op);
        emitByte(static_cast<uint8_t>((constantIndex >> 8) & 0xFF)); // big-endian, like jump offsets
        emitByte(static_cast<uint8_t>(constantIndex & 0xFF));
    }
}

void Compiler::emitLoopLocalsCleanup(int loopScopeDepth) {
    auto& locals = current_().locals;
    // Innermost first, the same order endScope() uses. The locals stay registered: the code after this jump (the rest of the block) is compiled as usual and its endScope() emits the same pops for the path that does NOT jump.
    for (size_t i = locals.size(); i > 0 && locals[i - 1].depth > loopScopeDepth; --i) {
        emitByte(locals[i - 1].isCaptured ? OpCode::OP_CLOSE_UPVALUE : OpCode::OP_POP);
    }
}

void Compiler::emitHandlerPops(int downToTryDepth) {
    for (int depth = current_().tryDepth; depth > downToTryDepth; depth--) emitByte(OpCode::OP_POP_HANDLER);
}

Compiler::TryShape Compiler::scanTryShape() const {
    // `current` is at the "{" of the try body. Skip that block, then see whether a catch and/or a finally follows. Strings are single tokens, so counting braces is exact.
    auto skipBlock = [&](size_t i) {
        int depth = 0;
        for (; i < tokens.size() && tokens[i].type != TokenType::END_OF_FILE; i++) {
            if (tokens[i].type == TokenType::LEFT_BRACE) depth++;
            else if (tokens[i].type == TokenType::RIGHT_BRACE && --depth == 0) return i + 1;
        }
        return i;
    };
    TryShape shape{false, false, false};
    size_t i = skipBlock(current);
    int catches = 0;
    bool typed = false;
    while (i < tokens.size() && tokens[i].type == TokenType::CATCH) {
        shape.hasCatch = true;
        catches++;
        while (i < tokens.size() && tokens[i].type != TokenType::LEFT_BRACE && tokens[i].type != TokenType::END_OF_FILE) {
            if (tokens[i].type == TokenType::COLON) typed = true; // the "(e)", "(e, info)" or "(e: Class)"
            i++;
        }
        i = skipBlock(i);
    }
    shape.multi = catches > 1 || typed;
    shape.hasFinally = i < tokens.size() && tokens[i].type == TokenType::FINALLY;
    return shape;
}

// Leaves the current position for a target, in one of three ways (`mode`): JUMP for break and continue (the caller emits the jump itself), RETURN_VALUE for a `return` whose value is already parked in the innermost finally's hidden slot, RETURN_THIS for a `return` in an initializer. For each try-with-finally being left, innermost first: discard that try's body locals, unregister its handlers, and call its finally block. Then discard what remains down to the target and unregister the handlers above it. Without any finally in the way this is the same code a break/continue always was.
void Compiler::emitExit(int targetScopeDepth, int targetTryDepth, ExitMode mode) {
    FunctionState& fs = current_();
    size_t onStack = fs.locals.size(); // how many of the compile-time locals are still on the runtime stack as the code emitted here runs
    int tryDepth = fs.tryDepth;
    auto popLocalsTo = [&](size_t count) {
        while (onStack > count) {
            emitByte(fs.locals[onStack - 1].isCaptured ? OpCode::OP_CLOSE_UPVALUE : OpCode::OP_POP);
            onStack--;
        }
    };

    for (size_t i = fs.finallies.size(); i > 0 && fs.finallies[i - 1].tryDepthBefore >= targetTryDepth; --i) {
        size_t localCount = fs.finallies[i - 1].localCount;
        popLocalsTo(localCount);
        while (tryDepth > fs.finallies[i - 1].tryDepthBefore) {
            emitByte(OpCode::OP_POP_HANDLER);
            tryDepth--;
        }
        fs.finallies[i - 1].callSites.push_back(emitJump(OpCode::OP_CALL_FINALLY));

        if (mode == ExitMode::RETURN_VALUE) {
            // Hand the value on to the next try out, or leave it on top for the return.
            emitByte(OpCode::OP_GET_LOCAL);
            emitByte(static_cast<uint8_t>(fs.finallies[i - 1].retvalSlot));
            bool outerToo = i > 1 && fs.finallies[i - 2].tryDepthBefore >= targetTryDepth;
            if (outerToo) {
                emitByte(OpCode::OP_SET_LOCAL);
                emitByte(static_cast<uint8_t>(fs.finallies[i - 2].retvalSlot));
                emitByte(OpCode::OP_POP);
            }
        }
    }

    if (mode == ExitMode::RETURN_VALUE) {
        emitByte(OpCode::OP_RETURN); // the value is on top; the frame, and with it every local and handler, goes
        return;
    }
    if (mode == ExitMode::RETURN_THIS) {
        emitReturn();
        return;
    }
    while (onStack > 0 && fs.locals[onStack - 1].depth > targetScopeDepth) popLocalsTo(onStack - 1);
    while (tryDepth > targetTryDepth) {
        emitByte(OpCode::OP_POP_HANDLER);
        tryDepth--;
    }
}

void Compiler::throwStatement() {
    Token keyword = previous();
    expression();
    consume(TokenType::SEMICOLON, "Expect ';' after thrown value.");
    currentChunk().write(OpCode::OP_THROW, keyword.line);
}

void Compiler::catchClauses() {
    // The handler has pushed the error value and the info map: they stay on the stack as two hidden locals for every clause to test.
    if (current_().locals.size() + 6 > 255) errorAt(previous(), "Too many local variables in function.");
    beginScope();
    const int line = previous().line;
    current_().locals.push_back(LocalVar{Token(TokenType::IDENTIFIER, " caught", line), current_().scopeDepth});
    current_().locals.push_back(LocalVar{Token(TokenType::IDENTIFIER, " caughtinfo", line), current_().scopeDepth});
    const uint8_t valueSlot = static_cast<uint8_t>(current_().locals.size() - 2);
    const uint8_t infoSlot = static_cast<uint8_t>(current_().locals.size() - 1);

    std::vector<size_t> endJumps;
    bool lastTyped = false;
    while (match(TokenType::CATCH)) {
        Token keyword = previous();
        consume(TokenType::LEFT_PAREN, "Expect '(' after 'catch'.");
        consume(TokenType::IDENTIFIER, "Expect a variable name for the caught error.");
        Token name = previous();
        bool typed = false;
        size_t skip = 0;
        if (match(TokenType::COLON)) {
            typed = true;
            emitByte(OpCode::OP_GET_LOCAL); emitByte(valueSlot);
            emitByte(OpCode::OP_GET_LOCAL); emitByte(infoSlot);
            expression(); // the class
            currentChunk().write(OpCode::OP_CATCH_MATCH, keyword.line); // (the line of the `catch`, as in the tree-walker)
            skip = emitJump(OpCode::OP_JUMP_IF_FALSE); // the value to bind (or nil) stays on top
        } else {
            emitByte(OpCode::OP_GET_LOCAL); emitByte(valueSlot); // an untyped catch binds the thrown value itself
        }
        Token infoName = name;
        bool hasInfo = false;
        if (match(TokenType::COMMA)) {
            hasInfo = true;
            consume(TokenType::IDENTIFIER, "Expect a second variable name for the error's line and trace.");
            infoName = previous();
            if (infoName.lexeme == name.lexeme) errorAt(infoName, "The two catch variables must have different names.");
        }
        consume(TokenType::RIGHT_PAREN, "Expect ')' after the catch variable.");
        consume(TokenType::LEFT_BRACE, "Expect '{' before the catch body.");

        beginScope();
        current_().locals.push_back(LocalVar{name, current_().scopeDepth}); // the value to bind is on top of the stack
        if (hasInfo) {
            emitByte(OpCode::OP_GET_LOCAL); emitByte(infoSlot);
            current_().locals.push_back(LocalVar{infoName, current_().scopeDepth});
        }
        beginScope();
        block();
        endScope();
        endScope(); // pops the variable(s)
        endJumps.push_back(emitJump(OpCode::OP_JUMP));
        if (typed) {
            patchJump(skip); // not this clause: drop the nil and try the next
            emitByte(OpCode::OP_POP);
        }
        lastTyped = typed;
        if (!typed && check(TokenType::CATCH)) {
            errorAt(keyword, "A catch without a type catches every error, so it must be the last catch.");
        }
    }
    if (lastTyped) emitByte(OpCode::OP_RETHROW); // no clause matched: the error carries on, with the trace it had
    for (size_t jump : endJumps) patchJump(jump);
    endScope(); // pops the error value and the info map
}

void Compiler::tryStatement() {
    // try { body } catch (e) { handler }   or   try { body } catch (e, info) { handler }   or   try { body } finally { cleanup }   or all three.
    TryShape shape = scanTryShape();
    consume(TokenType::LEFT_BRACE, "Expect '{' after 'try'.");
    if (!shape.hasCatch && !shape.hasFinally) {
        beginScope();
        block();
        endScope();
        errorAt(peek(), "Expect 'catch' or 'finally' after the try block."); // one clear error: the rest of the file still compiles normally instead of cascading
        return;
    }

    // With a finally the whole statement gets a scope of its own holding three hidden slots, and a catch-all handler (registered first, so it is the OUTER one: a catch inside it gets first try at an error from the try body, and an error from the catch body reaches it).
    //   [..outer locals, " retval", " error", " errinfo"]   <- the handler's stack height
    // A `return` parks its value in " retval" while the finally runs; an error that was caught for the finally is stored in " error" and " errinfo" so the block can run and the error can be raised again afterwards.
    size_t finallyHandlerJump = 0;
    if (shape.hasFinally) {
        if (current_().locals.size() + 4 > 255) {
            errorAt(previous(), "Too many local variables in function.");
        }
        beginScope();
        for (const char* hidden : {" retval", " error", " errinfo"}) {
            emitByte(OpCode::OP_NIL);
            current_().locals.push_back(LocalVar{Token(TokenType::IDENTIFIER, hidden, previous().line), current_().scopeDepth});
        }
        current_().finallies.push_back(FinallyInfo{current_().tryDepth, current_().locals.size(), current_().locals.size() - 3, {}});
        finallyHandlerJump = emitJump(OpCode::OP_TRY);
        emitByte(2);
        current_().tryDepth++;
    }

    size_t tryJump = 0;
    size_t infoFlag = 0;
    size_t endJump = 0;
    if (shape.hasCatch) {
        tryJump = emitJump(OpCode::OP_TRY);
        emitByte(0); // OP_TRY's flag byte: patched to 1 below if the catch turns out to have a second variable
        infoFlag = currentChunk().code.size() - 1;
        current_().tryDepth++;
    }
    beginScope();
    block();
    endScope();
    if (shape.hasCatch) {
        current_().tryDepth--;
        emitByte(OpCode::OP_POP_HANDLER);
        endJump = emitJump(OpCode::OP_JUMP);

        patchJump(tryJump); // the catch block starts here
        if (shape.multi) {
            currentChunk().code[infoFlag] = 1; // the handler pushes the error value and then the info map
            catchClauses();
            patchJump(endJump);
        } else {
            if (!match(TokenType::CATCH)) {
                errorAt(peek(), "Expect 'catch' after the try block.");
                return;
            }
            consume(TokenType::LEFT_PAREN, "Expect '(' after 'catch'.");
            consume(TokenType::IDENTIFIER, "Expect a variable name for the caught error.");
            Token name = previous();
            Token infoName = name; // only meaningful when hasInfo
            bool hasInfo = false;
            if (match(TokenType::COMMA)) {
                hasInfo = true;
                consume(TokenType::IDENTIFIER, "Expect a second variable name for the error's line and trace.");
                infoName = previous();
                if (infoName.lexeme == name.lexeme) errorAt(infoName, "The two catch variables must have different names.");
                currentChunk().code[infoFlag] = 1;
            }
            consume(TokenType::RIGHT_PAREN, "Expect ')' after the catch variable.");
            consume(TokenType::LEFT_BRACE, "Expect '{' before the catch body.");

            beginScope();
            current_().locals.push_back(LocalVar{name, current_().scopeDepth}); // the error value is already in its slot
            if (hasInfo) current_().locals.push_back(LocalVar{infoName, current_().scopeDepth}); // the info map was pushed right after it
            beginScope();
            block();
            endScope();
            endScope(); // pops the error value (and the info map)

            patchJump(endJump);
        }
    }

    if (!shape.hasFinally) return;

    // The try (and catch) ended normally: unregister the catch-all handler, run the finally block, skip the error path.
    current_().tryDepth--;
    emitByte(OpCode::OP_POP_HANDLER);
    current_().finallies.back().callSites.push_back(emitJump(OpCode::OP_CALL_FINALLY));
    size_t overErrorPath = emitJump(OpCode::OP_JUMP);

    // An error reached the catch-all handler: the VM has stored it in the hidden slots. Run the finally block, then raise the error again.
    patchJump(finallyHandlerJump);
    current_().finallies.back().callSites.push_back(emitJump(OpCode::OP_CALL_FINALLY));
    emitByte(OpCode::OP_RETHROW);

    // The finally block itself, as a subroutine. From here on this try is no longer being left by a break or return, so a `return` INSIDE the finally block does not run it again.
    FinallyInfo info = std::move(current_().finallies.back());
    current_().finallies.pop_back();
    for (size_t site : info.callSites) patchJump(site);

    if (!match(TokenType::FINALLY)) {
        errorAt(peek(), "Expect 'finally' after the catch block.");
        return;
    }
    consume(TokenType::LEFT_BRACE, "Expect '{' before the finally body.");
    current_().locals.push_back(LocalVar{Token(TokenType::IDENTIFIER, " return address", previous().line), current_().scopeDepth}); // OP_CALL_FINALLY pushed it: a slot like any other, at index localCount
    beginScope();
    block();
    endScope();
    current_().locals.pop_back(); // not popped by an instruction: OP_END_FINALLY takes it off and jumps
    emitByte(OpCode::OP_END_FINALLY);

    patchJump(overErrorPath);
    endScope(); // pops the three hidden slots
}

void Compiler::breakStatement() {
    Token keyword = previous();
    consume(TokenType::SEMICOLON, "Expect ';' after 'break'.");
    if (current_().loops.empty()) {
        errorAt(keyword, "Can't use 'break' outside of a loop or switch.");
        return;
    }
    emitExit(current_().loops.back().scopeDepth, current_().loops.back().tryDepth, ExitMode::JUMP);
    size_t jump = emitJump(OpCode::OP_JUMP);
    current_().loops.back().breakJumps.push_back(jump);
}

void Compiler::continueStatement() {
    Token keyword = previous();
    consume(TokenType::SEMICOLON, "Expect ';' after 'continue'.");
    // `continue` belongs to the innermost LOOP: a switch in between is skipped over (and exited, popping its subject).
    LoopInfo* target = nullptr;
    for (size_t i = current_().loops.size(); i-- > 0;) {
        if (!current_().loops[i].isSwitch) {
            target = &current_().loops[i];
            break;
        }
    }
    if (!target) {
        errorAt(keyword, "Can't use 'continue' outside of a loop.");
        return;
    }
    emitExit(target->scopeDepth, target->tryDepth, ExitMode::JUMP);
    if (target->forwardContinue) {
        target->continueJumps.push_back(emitJump(OpCode::OP_JUMP)); // a do-while's condition is still ahead
    } else {
        emitLoop(target->continueTarget);
    }
}

size_t Compiler::emitJump(OpCode jumpOp) {
    emitByte(jumpOp);
    emitByte(0xFF); // placeholder high byte
    emitByte(0xFF); // placeholder low byte
    return currentChunk().code.size() - 2; // position of the placeholder itself
}

void Compiler::patchJump(size_t jumpPlaceholderOffset) {
    // Distance from right after the 2-byte operand to the current (i.e. "jump to here") position.
    size_t distance = currentChunk().code.size() - jumpPlaceholderOffset - 2;
    if (distance > 0xFFFF) {
        errorAt(previous(), "Too much code to jump over (limit 65535 bytes for this increment).");
        return;
    }
    currentChunk().patchJumpAt(jumpPlaceholderOffset, static_cast<uint16_t>(distance));
}

void Compiler::emitLoop(size_t loopStartOffset) {
    emitByte(OpCode::OP_LOOP);
    // +2: account for OP_LOOP's own 2-byte operand, which sits between "now" and the jump landing there otherwise the jump would land 2 bytes short of loopStartOffset.
    size_t distance = currentChunk().code.size() - loopStartOffset + 2;
    if (distance > 0xFFFF) {
        errorAt(previous(), "Loop body too large to jump over (limit 65535 bytes for this increment).");
        return;
    }
    emitByte(static_cast<uint8_t>((distance >> 8) & 0xFF));
    emitByte(static_cast<uint8_t>(distance & 0xFF));
}