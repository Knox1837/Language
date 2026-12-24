// Scans raw source text into a flat list of tokens
#pragma once
#include <string>
#include <vector>
#include <unordered_map>
#include "token.h"

class Lexer {
public:
    explicit Lexer(std::string source);
    std::vector<Token> scanTokens();

    // True if scanTokens() reported any error (an unexpected character, an unterminated string, an unterminated block comment, an unknown escape sequence). The message has already been printed. The tree-walking interpreter carries on regardless, as it does for any syntax error; the VM refuses to run the program.
    bool hadError() const { return errored; }

    // Lets the source use names that start with `$` ($className...): the hidden aliases of builtins that the prelude calls, so a program's own variable of the same plain name can't break it (the same trick as `$str`, see string_). Only the engines turn this on, for the prelude; a program can never type such a name.
    void allowInternalNames() { internalNames = true; }

private:
    std::string source;
    std::vector<Token> tokens;
    int start = 0;
    int current = 0;
    int line = 1;
    bool errored = false;
    bool internalNames = false;

    static const std::unordered_map<std::string, TokenType> keywords;

    bool isAtEnd() const;
    char advance();
    bool match(char expected);
    char peek() const;
    char peekNext() const;

    void scanToken();
    void addToken(TokenType type);
    void addToken(TokenType type, const std::string& literalText);

    void string_();
    // One piece of a string being scanned: literal text, or (for `${...}`) the tokens of the expression.
    struct StringPart {
        bool isExpr = false;
        std::string text;
        std::vector<Token> tokens;
        int line = 0;
    };
    int interpolationDepth = 0; // how many `${` are open right now (strings inside an interpolated expression can interpolate too)
    bool scanInterpolation(StringPart& part); // after "${": scans tokens up to the matching "}" into `part`; false (error already printed) if there is none
    void blockComment();
    void number();
    void identifier();

    static bool isDigit(char c);
    static bool isAlpha(char c);
    static bool isAlphaNumeric(char c);
};