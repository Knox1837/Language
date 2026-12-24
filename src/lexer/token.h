#pragma once
#include <string>

enum class TokenType {
    // Single-character
    LEFT_PAREN, RIGHT_PAREN, LEFT_BRACE, RIGHT_BRACE,
    LEFT_BRACKET, RIGHT_BRACKET,
    COMMA, DOT, ELLIPSIS, MINUS, PLUS, SEMICOLON, SLASH, STAR, COLON, PERCENT, QUESTION,
    PLUS_EQUAL, MINUS_EQUAL, STAR_EQUAL, SLASH_EQUAL, PERCENT_EQUAL,
    STAR_STAR, STAR_STAR_EQUAL, // ** and **=

    // One or two character
    PLUS_PLUS, MINUS_MINUS,
    BANG, BANG_EQUAL,
    EQUAL, EQUAL_EQUAL,
    GREATER, GREATER_EQUAL,
    LESS, LESS_EQUAL,

    // Literals
    IDENTIFIER, STRING, NUMBER,

    // Keywords
    AND, OR, IF, ELSE, TRUE, FALSE, NIL,
    FOR, WHILE, DO, DEF, RETURN, VAR, PRINT, CLASS, THIS, SUPER, IMPORT, AS, BREAK, CONTINUE, IN, TRY, CATCH, FINALLY, THROW, SWITCH, CASE, DEFAULT, STATIC,

    END_OF_FILE
};

struct Token {
    TokenType type;
    std::string lexeme;
    int line;

    Token(TokenType type, std::string lexeme, int line)
        : type(type), lexeme(std::move(lexeme)), line(line) {}
};