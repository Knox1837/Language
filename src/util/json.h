// json.h - JSON for jsonParse() and jsonStringify(), written once so the tree-walker and the VM can't disagree.
// The text is read into / written from a plain tree (JsonValue) that knows nothing about either engine's values; each engine converts between its own arrays, maps, strings and numbers and that tree (the few lines of conversion live next to the built-ins, in io_lib.cpp and vm_stdlib.cpp).
// The parser is strict RFC 8259 JSON: no comments, no trailing commas, no single quotes, no leading zeros, no NaN/Infinity, \u escapes (with surrogate pairs) become UTF-8. Anything may be the top-level value. Nesting deeper than kMaxJsonDepth levels is refused, so hostile input cannot exhaust the C++ stack (the recursion is that deep, no deeper, in the parser and in both engines' converters).
#pragma once
#include <cmath>
#include <cstdlib>
#include <string>
#include <vector>
#include "basics.h"        // encodeCodePoint
#include "number_format.h" // formatNumber

constexpr int kMaxJsonDepth = 200;

struct JsonValue {
    enum class Type { Null, Bool, Number, String, Array, Object };
    Type type = Type::Null;
    bool boolean = false;
    double number = 0;
    std::string text;              // String
    std::vector<JsonValue> items;  // Array: the elements. Object: the member values, in document order
    std::vector<std::string> keys; // Object: the member names, parallel to `items` (a repeated name appears twice: the later one wins when it is turned into a map)
};

class JsonParser {
public:
    explicit JsonParser(const std::string& text) : s(text) {}

    // Parses the whole text. On failure returns false and sets `error` to "Invalid JSON at line L, column C: reason."
    bool parse(JsonValue& out, std::string& error) {
        skipWhitespace();
        if (!value(out, 0) ) {
            error = message;
            return false;
        }
        skipWhitespace();
        if (pos < s.size()) {
            fail("unexpected text after the value");
            error = message;
            return false;
        }
        return true;
    }

private:
    const std::string& s;
    size_t pos = 0;
    std::string message;

    bool fail(const std::string& reason) { return failAt(pos, reason); }

    bool failAt(size_t where, const std::string& reason) {
        size_t line = 1, lineStart = 0;
        for (size_t i = 0; i < where && i < s.size(); i++) {
            if (s[i] == '\n') {
                line++;
                lineStart = i + 1;
            }
        }
        message = "Invalid JSON at line " + std::to_string(line) + ", column " + std::to_string(where - lineStart + 1) + ": " + reason + ".";
        return false;
    }

    static std::string describe(unsigned char c) {
        if (c == '\'') return "\"'\""; // the quote character itself, shown in double quotes
        if (c >= 0x20 && c < 0x7F) return std::string("'") + static_cast<char>(c) + "'";
        static const char* digits = "0123456789ABCDEF";
        return std::string("byte 0x") + digits[c >> 4] + digits[c & 15];
    }

    void skipWhitespace() {
        while (pos < s.size() && (s[pos] == ' ' || s[pos] == '\t' || s[pos] == '\n' || s[pos] == '\r')) pos++;
    }

    bool value(JsonValue& out, int depth) {
        if (pos >= s.size()) return fail("unexpected end of input");
        const char c = s[pos];
        if (c == '{') return object(out, depth);
        if (c == '[') return array(out, depth);
        if (c == '"') {
            out.type = JsonValue::Type::String;
            return string(out.text);
        }
        if (c == 't') return literal("true", out, JsonValue::Type::Bool, true);
        if (c == 'f') return literal("false", out, JsonValue::Type::Bool, false);
        if (c == 'n') return literal("null", out, JsonValue::Type::Null, false);
        if (c == '-' || (c >= '0' && c <= '9')) return number(out);
        return fail("unexpected character " + describe(static_cast<unsigned char>(c)));
    }

    bool literal(const char* word, JsonValue& out, JsonValue::Type type, bool boolean) {
        const std::string w(word);
        if (s.compare(pos, w.size(), w) != 0) return fail("unexpected character " + describe(static_cast<unsigned char>(s[pos])));
        pos += w.size();
        out.type = type;
        out.boolean = boolean;
        return true;
    }

    bool number(JsonValue& out) {
        const size_t start = pos;
        if (s[pos] == '-') pos++;
        if (pos >= s.size() || s[pos] < '0' || s[pos] > '9') return fail("invalid number");
        if (s[pos] == '0') {
            pos++;
            if (pos < s.size() && s[pos] >= '0' && s[pos] <= '9') return fail("a number can't have leading zeros");
        } else {
            while (pos < s.size() && s[pos] >= '0' && s[pos] <= '9') pos++;
        }
        if (pos < s.size() && s[pos] == '.') {
            pos++;
            if (pos >= s.size() || s[pos] < '0' || s[pos] > '9') return fail("invalid number: digits are needed after the '.'");
            while (pos < s.size() && s[pos] >= '0' && s[pos] <= '9') pos++;
        }
        if (pos < s.size() && (s[pos] == 'e' || s[pos] == 'E')) {
            pos++;
            if (pos < s.size() && (s[pos] == '+' || s[pos] == '-')) pos++;
            if (pos >= s.size() || s[pos] < '0' || s[pos] > '9') return fail("invalid number: digits are needed in the exponent");
            while (pos < s.size() && s[pos] >= '0' && s[pos] <= '9') pos++;
        }
        const double d = std::strtod(s.substr(start, pos - start).c_str(), nullptr);
        if (!std::isfinite(d)) return failAt(start, "number out of range");
        out.type = JsonValue::Type::Number;
        out.number = d;
        return true;
    }

    bool hex4(unsigned& out) {
        if (pos + 4 > s.size()) return fail("invalid \\u escape");
        out = 0;
        for (int i = 0; i < 4; i++) {
            const char c = s[pos + i];
            out <<= 4;
            if (c >= '0' && c <= '9') out |= static_cast<unsigned>(c - '0');
            else if (c >= 'a' && c <= 'f') out |= static_cast<unsigned>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') out |= static_cast<unsigned>(c - 'A' + 10);
            else return fail("invalid \\u escape");
        }
        pos += 4;
        return true;
    }

    bool string(std::string& out) {
        const size_t opening = pos;
        pos++; // the opening quote
        out.clear();
        while (true) {
            if (pos >= s.size()) return failAt(opening, "unterminated string");
            const unsigned char c = static_cast<unsigned char>(s[pos]);
            if (c == '"') {
                pos++;
                return true;
            }
            if (c < 0x20) return fail("control character in string (write it as an escape such as \\n)");
            if (c != '\\') {
                out += static_cast<char>(c);
                pos++;
                continue;
            }
            pos++; // the backslash
            if (pos >= s.size()) return failAt(opening, "unterminated string");
            const char escaped = s[pos++];
            switch (escaped) {
                case '"': out += '"'; break;
                case '\\': out += '\\'; break;
                case '/': out += '/'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'n': out += '\n'; break;
                case 'r': out += '\r'; break;
                case 't': out += '\t'; break;
                case 'u': {
                    unsigned unit = 0;
                    if (!hex4(unit)) return false;
                    uint32_t codePoint = unit;
                    if (unit >= 0xD800 && unit <= 0xDBFF) {
                        // a high surrogate must be followed by \u and a low surrogate
                        unsigned low = 0;
                        if (pos + 2 > s.size() || s[pos] != '\\' || s[pos + 1] != 'u') return fail("unpaired surrogate in \\u escape");
                        pos += 2;
                        if (!hex4(low)) return false;
                        if (low < 0xDC00 || low > 0xDFFF) return fail("unpaired surrogate in \\u escape");
                        codePoint = 0x10000 + ((unit - 0xD800) << 10) + (low - 0xDC00);
                    } else if (unit >= 0xDC00 && unit <= 0xDFFF) {
                        return fail("unpaired surrogate in \\u escape");
                    }
                    out += encodeCodePoint(codePoint);
                    break;
                }
                default:
                    pos--;
                    return fail("invalid escape sequence '\\" + std::string(1, escaped) + "'");
            }
        }
    }

    bool array(JsonValue& out, int depth) {
        if (depth >= kMaxJsonDepth) return fail("nested deeper than " + std::to_string(kMaxJsonDepth) + " levels");
        pos++; // [
        out.type = JsonValue::Type::Array;
        skipWhitespace();
        if (pos < s.size() && s[pos] == ']') {
            pos++;
            return true;
        }
        while (true) {
            out.items.emplace_back();
            if (!value(out.items.back(), depth + 1)) return false;
            skipWhitespace();
            if (pos >= s.size()) return fail("unexpected end of input");
            if (s[pos] == ',') {
                pos++;
                skipWhitespace();
                continue;
            }
            if (s[pos] == ']') {
                pos++;
                return true;
            }
            return fail("expected ',' or ']' but found " + describe(static_cast<unsigned char>(s[pos])));
        }
    }

    bool object(JsonValue& out, int depth) {
        if (depth >= kMaxJsonDepth) return fail("nested deeper than " + std::to_string(kMaxJsonDepth) + " levels");
        pos++; // {
        out.type = JsonValue::Type::Object;
        skipWhitespace();
        if (pos < s.size() && s[pos] == '}') {
            pos++;
            return true;
        }
        while (true) {
            if (pos >= s.size()) return fail("unexpected end of input");
            if (s[pos] != '"') return fail("expected a string as the member name but found " + describe(static_cast<unsigned char>(s[pos])));
            std::string key;
            if (!string(key)) return false;
            skipWhitespace();
            if (pos >= s.size()) return fail("unexpected end of input");
            if (s[pos] != ':') return fail("expected ':' after the member name but found " + describe(static_cast<unsigned char>(s[pos])));
            pos++;
            skipWhitespace();
            out.keys.push_back(std::move(key));
            out.items.emplace_back();
            if (!value(out.items.back(), depth + 1)) return false;
            skipWhitespace();
            if (pos >= s.size()) return fail("unexpected end of input");
            if (s[pos] == ',') {
                pos++;
                skipWhitespace();
                continue;
            }
            if (s[pos] == '}') {
                pos++;
                return true;
            }
            return fail("expected ',' or '}' but found " + describe(static_cast<unsigned char>(s[pos])));
        }
    }
};

inline bool parseJson(const std::string& text, JsonValue& out, std::string& error) {
    JsonParser parser(text);
    return parser.parse(out, error);
}

// Writing

inline void writeJsonString(const std::string& text, std::string& out) {
    static const char* digits = "0123456789abcdef";
    out += '"';
    for (const char ch : text) {
        const unsigned char c = static_cast<unsigned char>(ch);
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    out += "\\u00";
                    out += digits[c >> 4];
                    out += digits[c & 15];
                } else {
                    out += ch; // bytes of 0x20 and up, including UTF-8 sequences, are written as they are
                }
        }
    }
    out += '"';
}

// `indent` is the number of spaces per level, 0 for the compact form ({"a":1,"b":[1,2]}); with a positive indent members go one per line and a space follows each ':'.
inline void writeJson(const JsonValue& value, int indent, int level, std::string& out) {
    auto newline = [&](int atLevel) {
        out += '\n';
        out.append(static_cast<size_t>(indent) * static_cast<size_t>(atLevel), ' ');
    };
    switch (value.type) {
        case JsonValue::Type::Null: out += "null"; return;
        case JsonValue::Type::Bool: out += value.boolean ? "true" : "false"; return;
        case JsonValue::Type::Number: out += value.number == 0 ? std::string("0") : formatNumber(value.number); return; // (-0 is written as 0, like JavaScript)
        case JsonValue::Type::String: writeJsonString(value.text, out); return;
        case JsonValue::Type::Array:
        case JsonValue::Type::Object: {
            const bool isObject = value.type == JsonValue::Type::Object;
            out += isObject ? '{' : '[';
            if (!value.items.empty()) {
                for (size_t i = 0; i < value.items.size(); i++) {
                    if (i > 0) out += ',';
                    if (indent > 0) newline(level + 1);
                    if (isObject) {
                        writeJsonString(value.keys[i], out);
                        out += indent > 0 ? ": " : ":";
                    }
                    writeJson(value.items[i], indent, level + 1, out);
                }
                if (indent > 0) newline(level);
            }
            out += isObject ? '}' : ']';
            return;
        }
    }
}

inline std::string jsonToText(const JsonValue& value, int indent) {
    std::string out;
    writeJson(value, indent, 0, out);
    return out;
}