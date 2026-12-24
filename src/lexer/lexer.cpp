// lexer.cpp: Implementation of the Lexer class
#include "lexer.h"
#include <cerrno>
#include <cstdlib>
#include <iostream>

const std::unordered_map<std::string, TokenType> Lexer::keywords = {
    {"and", TokenType::AND}, {"or", TokenType::OR},
    {"if", TokenType::IF}, {"else", TokenType::ELSE},
    {"true", TokenType::TRUE}, {"false", TokenType::FALSE},
    {"nil", TokenType::NIL}, {"for", TokenType::FOR},
    {"while", TokenType::WHILE}, {"do", TokenType::DO}, {"def", TokenType::DEF},
    {"break", TokenType::BREAK}, {"continue", TokenType::CONTINUE},
    {"return", TokenType::RETURN}, {"var", TokenType::VAR},
    {"print", TokenType::PRINT}, {"class", TokenType::CLASS}, {"this", TokenType::THIS},
    {"super", TokenType::SUPER},
    {"import", TokenType::IMPORT}, {"as", TokenType::AS}, {"in", TokenType::IN}, {"try", TokenType::TRY}, {"catch", TokenType::CATCH}, {"finally", TokenType::FINALLY}, {"throw", TokenType::THROW},
    {"switch", TokenType::SWITCH}, {"case", TokenType::CASE}, {"default", TokenType::DEFAULT}, {"static", TokenType::STATIC},
};

Lexer::Lexer(std::string source) : source(std::move(source)) {}

std::vector<Token> Lexer::scanTokens() {
    // Skip UTF-8 byte-order mark if present (common on Windows-saved files)
    if (source.size() >= 3 &&
        (unsigned char)source[0] == 0xEF &&
        (unsigned char)source[1] == 0xBB &&
        (unsigned char)source[2] == 0xBF) {
        start = current = 3;
    }

    while (!isAtEnd()) {
        start = current;
        scanToken();
    }
    tokens.emplace_back(TokenType::END_OF_FILE, "", line);
    return tokens;
}

bool Lexer::isAtEnd() const { return current >= (int)source.size(); }

char Lexer::advance() { return source[current++]; }

bool Lexer::match(char expected) {
    if (isAtEnd() || source[current] != expected) return false;
    current++;
    return true;
}

char Lexer::peek() const {
    if (isAtEnd()) return '\0';
    return source[current];
}

char Lexer::peekNext() const {
    if (current + 1 >= (int)source.size()) return '\0';
    return source[current + 1];
}

void Lexer::addToken(TokenType type) {
    addToken(type, source.substr(start, current - start));
}

void Lexer::addToken(TokenType type, const std::string& literalText) {
    tokens.emplace_back(type, literalText, line);
}

void Lexer::scanToken() {
    char c = advance();
    switch (c) {
        case '(': addToken(TokenType::LEFT_PAREN); break;
        case ')': addToken(TokenType::RIGHT_PAREN); break;
        case '{': addToken(TokenType::LEFT_BRACE); break;
        case '}': addToken(TokenType::RIGHT_BRACE); break;
        case '[': addToken(TokenType::LEFT_BRACKET); break;
        case ']': addToken(TokenType::RIGHT_BRACKET); break;
        case ',': addToken(TokenType::COMMA); break;
        case ':': addToken(TokenType::COLON); break;
        case '.':
            if (peek() == '.' && peekNext() == '.') { // "..." marks a rest parameter: def f(a, ...rest)
                advance();
                advance();
                addToken(TokenType::ELLIPSIS);
            } else {
                addToken(TokenType::DOT);
            }
            break;
        case '-': addToken(match('-') ? TokenType::MINUS_MINUS : match('=') ? TokenType::MINUS_EQUAL : TokenType::MINUS); break;
        case '+': addToken(match('+') ? TokenType::PLUS_PLUS : match('=') ? TokenType::PLUS_EQUAL : TokenType::PLUS); break;
        case '?': addToken(TokenType::QUESTION); break;
        case ';': addToken(TokenType::SEMICOLON); break;
        case '*':
            if (match('*')) {
                addToken(match('=') ? TokenType::STAR_STAR_EQUAL : TokenType::STAR_STAR); // ** and **=
            } else {
                addToken(match('=') ? TokenType::STAR_EQUAL : TokenType::STAR);
            }
            break;
        case '%': addToken(match('=') ? TokenType::PERCENT_EQUAL : TokenType::PERCENT); break;

        case '!': addToken(match('=') ? TokenType::BANG_EQUAL : TokenType::BANG); break;
        case '=': addToken(match('=') ? TokenType::EQUAL_EQUAL : TokenType::EQUAL); break;
        case '<': addToken(match('=') ? TokenType::LESS_EQUAL : TokenType::LESS); break;
        case '>': addToken(match('=') ? TokenType::GREATER_EQUAL : TokenType::GREATER); break;

        case '/':
            if (match('/')) {
                // comment: consume until end of line
                while (peek() != '\n' && !isAtEnd()) advance();
            } else if (match('*')) {
                blockComment();
            } else if (match('=')) {
                addToken(TokenType::SLASH_EQUAL);
            } else {
                addToken(TokenType::SLASH);
            }
            break;

        case ' ':
        case '\r':
        case '\t':
            break; // ignore whitespace
        case '\n':
            line++;
            break;

        case '"': string_(); break;

        default:
            if (isDigit(c)) {
                number();
            } else if (isAlpha(c) || (c == '$' && internalNames && isAlpha(peek()))) {
                identifier();
            } else {
                std::cerr << "[line " << line << "] Unexpected character: " << c << "\n";
                errored = true;
            }
            break;
    }
}

// Skips a block comment (the "/*" is already consumed) up to and including the first "*/". Block comments do NOT nest, as in C: the first "*/" ends the comment, wherever it is. Newlines inside count towards the line number, so errors after the comment still report the right line. An unterminated one swallows the rest of the file, so the error names the line where the comment BEGAN (the end of the file would tell the reader nothing).
void Lexer::blockComment() {
    int startLine = line;
    while (!isAtEnd()) {
        if (peek() == '*' && peekNext() == '/') {
            advance(); // *
            advance(); // /
            return;
        }
        if (peek() == '\n') line++;
        advance();
    }
    std::cerr << "[line " << startLine << "] Unterminated block comment.\n";
    errored = true;
}

// Scans a string literal (the opening quote is already consumed) and builds its VALUE: the text between the quotes with escape sequences replaced by the characters they stand for. \n newline    \t tab    \r carriage return    \\ backslash    \" double quote    \$ dollar sign
// A backslash followed by anything else is an error ("Unknown escape sequence"). The two characters are kept as written so the rest of the file still scans, and errored is set so the VM refuses to run.
//
// String interpolation: "n = ${n + 1}!" holds an expression between "${" and the matching "}". The lexer turns such a string into the tokens of an ordinary expression, so the parser, the compiler and both engines need to know nothing about it:
//     ("n = " + $str(n + 1) + "!")
// `$str` is a hidden alias of str() that a program can neither type nor shadow. A string without "${" is still one STRING token. Write \${ for a literal "${".
void Lexer::string_() {
    const int startLine = line;
    std::vector<StringPart> parts;
    std::string value;
    bool interpolated = false;
    while (peek() != '"' && !isAtEnd()) {
        char c = advance();
        if (c == '\n') line++; // a string may span lines
        if (c == '$' && peek() == '{') {
            advance(); // the {
            StringPart literal;
            literal.text = std::move(value);
            literal.line = line;
            parts.push_back(std::move(literal));
            value.clear();
            StringPart expression;
            expression.isExpr = true;
            expression.line = line;
            if (!scanInterpolation(expression)) return; // (the error is printed; what is left of the string is dropped)
            parts.push_back(std::move(expression));
            interpolated = true;
            continue;
        }
        if (c != '\\') {
            value += c;
            continue;
        }
        if (isAtEnd()) break; // a lone backslash at the very end: reported below as an unterminated string
        char escaped = advance(); // consumed here, so an escaped quote (\") does not end the string
        switch (escaped) {
            case 'n': value += '\n'; break;
            case 't': value += '\t'; break;
            case 'r': value += '\r'; break;
            case '\\': value += '\\'; break;
            case '"': value += '"'; break;
            case '$': value += '$'; break;
            default:
                std::cerr << "[line " << line << "] Unknown escape sequence '\\" << escaped << "' in string.\n";
                errored = true;
                if (escaped == '\n') line++;
                value += '\\';
                value += escaped;
                break;
        }
    }
    if (isAtEnd()) {
        std::cerr << "[line " << line << "] Unterminated string.\n";
        errored = true;
        return;
    }
    advance(); // closing quote
    if (!interpolated) {
        addToken(TokenType::STRING, value);
        return;
    }

    StringPart last;
    last.text = std::move(value);
    last.line = line;
    parts.push_back(std::move(last));
    tokens.emplace_back(TokenType::LEFT_PAREN, "(", startLine);
    bool first = true;
    for (StringPart& part : parts) {
        if (!part.isExpr && part.text.empty()) continue; // an empty piece adds nothing
        if (part.isExpr && part.tokens.empty()) continue; // an empty "${}" (already reported) adds nothing either
        if (!first) tokens.emplace_back(TokenType::PLUS, "+", part.line);
        first = false;
        if (!part.isExpr) {
            tokens.emplace_back(TokenType::STRING, part.text, part.line);
            continue;
        }
        tokens.emplace_back(TokenType::IDENTIFIER, "$str", part.line);
        tokens.emplace_back(TokenType::LEFT_PAREN, "(", part.line);
        for (Token& token : part.tokens) tokens.push_back(std::move(token));
        tokens.emplace_back(TokenType::RIGHT_PAREN, ")", part.line);
    }
    if (first) tokens.emplace_back(TokenType::STRING, "", startLine); // (only when every `${}` was empty, which was reported)
    tokens.emplace_back(TokenType::RIGHT_PAREN, ")", line);
}

// Scans the expression of a "${...}" (the "${" is already consumed) with the ordinary scanner, up to the "}" that closes it: braces inside (a map literal, a function body) are counted, and a string inside is scanned as a string, so a "}" in it does not count. The tokens go to `part`.
bool Lexer::scanInterpolation(StringPart& part) {
    const int openLine = line;
    if (interpolationDepth >= 50) {
        std::cerr << "[line " << line << "] String interpolation is nested too deeply.\n";
        errored = true;
        current = static_cast<int>(source.size()); // give up on the rest of the file: nothing sensible is left to scan
        return false;
    }
    interpolationDepth++;
    const size_t before = tokens.size();
    int braces = 0;
    bool closed = false;
    while (!isAtEnd()) {
        start = current;
        const char c = source[current];
        scanToken();
        if (c == '{') {
            braces++;
        } else if (c == '}') {
            if (braces == 0) {
                tokens.pop_back(); // the closing brace is not part of the expression
                closed = true;
                break;
            }
            braces--;
        }
    }
    interpolationDepth--;
    part.tokens.assign(tokens.begin() + static_cast<std::ptrdiff_t>(before), tokens.end());
    tokens.erase(tokens.begin() + static_cast<std::ptrdiff_t>(before), tokens.end());
    if (!closed) {
        std::cerr << "[line " << openLine << "] Unterminated '${' in string.\n";
        errored = true;
        return false;
    }
    if (part.tokens.empty()) {
        std::cerr << "[line " << openLine << "] Empty '${}' in string.\n";
        errored = true;
    }
    return true;
}

void Lexer::number() {
    while (isDigit(peek())) advance();
    if (peek() == '.' && isDigit(peekNext())) {
        advance();
        while (isDigit(peek())) advance();
    }
    // Exponent: e or E, an optional + or -, then at least one digit (1e5, 2.5E-3). If no digit follows, the e is NOT part of the number and stays for the next token, exactly as before ("2e" is the number 2 then the name e).
    if (peek() == 'e' || peek() == 'E') {
        size_t digitAt = static_cast<size_t>(current) + 1;
        if (digitAt < source.size() && (source[digitAt] == '+' || source[digitAt] == '-')) digitAt++;
        if (digitAt < source.size() && isDigit(source[digitAt])) {
            while (static_cast<size_t>(current) < digitAt) advance(); // the e and the sign
            while (isDigit(peek())) advance();
        }
    }
    std::string text = source.substr(start, current - start);
    // The parser and compiler convert the text with std::stod, which throws when the value overflows to infinity or underflows (1e999, 1e-999). Reject those here with a normal error instead.
    errno = 0;
    std::strtod(text.c_str(), nullptr);
    if (errno == ERANGE) {
        std::cerr << "[line " << line << "] Number literal is out of range.\n";
        errored = true;
        return;
    }
    addToken(TokenType::NUMBER, text);
}

void Lexer::identifier() {
    while (isAlphaNumeric(peek())) advance();
    std::string text = source.substr(start, current - start);
    auto it = keywords.find(text);
    TokenType type = (it != keywords.end()) ? it->second : TokenType::IDENTIFIER;
    addToken(type, text);
}

bool Lexer::isDigit(char c) { return c >= '0' && c <= '9'; }
bool Lexer::isAlpha(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}
bool Lexer::isAlphaNumeric(char c) { return isAlpha(c) || isDigit(c); }