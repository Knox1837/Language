// basics.h: the logic behind range(), ord(), chr() and time(), written once so the tree-walker and the VM can't disagree. Each engine's built-in is a thin wrapper that checks the argument types and calls these (same messages, same results).
#pragma once
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

// getenv()
// The value of an environment variable. False if it is not set (an empty name, or one containing '=' or a NUL, is never set). A variable set to the empty string is found, with the value "".
inline bool readEnvironmentVariable(const std::string& name, std::string& value) {
    if (name.empty() || name.find('=') != std::string::npos || name.find('\0') != std::string::npos) return false;
#if defined(_MSC_VER)
    char* buffer = nullptr;
    size_t size = 0;
    if (_dupenv_s(&buffer, &size, name.c_str()) != 0 || buffer == nullptr) return false;
    value = buffer;
    std::free(buffer);
    return true;
#else
    const char* found = std::getenv(name.c_str());
    if (found == nullptr) return false;
    value = found;
    return true;
#endif
}

// range()

// range() builds the whole array, so a typo such as range(1e9) is refused instead of using all the memory.
constexpr size_t kMaxRangeLength = 10000000;

// The numbers start, start + step, start + 2*step, ... up to (not including) stop; with a negative step they count down. Each one is computed as start + i*step, not by repeated addition, so rounding error doesn't build up (range(0, 1, 0.1) ends at 0.9, not 0.9999999999999999).
// Returns false and sets `error` for NaN/infinite arguments, a zero step, or more than kMaxRangeLength elements.
inline bool buildRange(double start, double stop, double step, std::vector<double>& out, std::string& error) {
    if (!std::isfinite(start) || !std::isfinite(stop) || !std::isfinite(step)) {
        error = "range() arguments must be finite numbers.";
        return false;
    }
    if (step == 0) {
        error = "range() step must not be zero.";
        return false;
    }
    const std::string tooMany = "range() would create more than " + std::to_string(kMaxRangeLength) + " elements.";
    if ((stop - start) / step > static_cast<double>(kMaxRangeLength)) { // checked up front so nothing huge is allocated
        error = tooMany;
        return false;
    }
    for (size_t i = 0;; i++) {
        double value = start + static_cast<double>(i) * step;
        if (step > 0 ? value >= stop : value <= stop) break;
        if (i >= kMaxRangeLength) {
            error = tooMany;
            return false;
        }
        out.push_back(value);
    }
    return true;
}

// ord() / chr(): strings hold UTF-8, so a "character" is a Unicode code point

// Decodes `s` if it is exactly one well-formed UTF-8 character (no overlong forms, no surrogates, nothing above U+10FFFF). The strictness means chr() and ord() always agree.
inline bool decodeOneCodePoint(const std::string& s, uint32_t& codePoint) {
    auto at = [&](size_t i) { return static_cast<unsigned char>(s[i]); };
    auto continuation = [&](size_t i, unsigned lo = 0x80, unsigned hi = 0xBF) { return at(i) >= lo && at(i) <= hi; };
    if (s.empty()) return false;
    unsigned b0 = at(0);
    if (b0 < 0x80) {
        if (s.size() != 1) return false;
        codePoint = b0;
        return true;
    }
    if (b0 >= 0xC2 && b0 <= 0xDF) {
        if (s.size() != 2 || !continuation(1)) return false;
        codePoint = ((b0 & 0x1F) << 6) | (at(1) & 0x3F);
        return true;
    }
    if (b0 >= 0xE0 && b0 <= 0xEF) {
        if (s.size() != 3) return false;
        // E0 would be an overlong form below A0; ED would be a surrogate above 9F
        unsigned lo = (b0 == 0xE0) ? 0xA0 : 0x80, hi = (b0 == 0xED) ? 0x9F : 0xBF;
        if (!continuation(1, lo, hi) || !continuation(2)) return false;
        codePoint = ((b0 & 0x0F) << 12) | ((at(1) & 0x3F) << 6) | (at(2) & 0x3F);
        return true;
    }
    if (b0 >= 0xF0 && b0 <= 0xF4) {
        if (s.size() != 4) return false;
        unsigned lo = (b0 == 0xF0) ? 0x90 : 0x80, hi = (b0 == 0xF4) ? 0x8F : 0xBF; // F0: no overlong; F4: nothing above U+10FFFF
        if (!continuation(1, lo, hi) || !continuation(2) || !continuation(3)) return false;
        codePoint = ((b0 & 0x07) << 18) | ((at(1) & 0x3F) << 12) | ((at(2) & 0x3F) << 6) | (at(3) & 0x3F);
        return true;
    }
    return false; // a stray continuation byte, or a byte that never starts a character
}

// Is `n` a code point chr() accepts: an integer from 0 to 0x10FFFF that is not a surrogate (U+D800..U+DFFF)?
inline bool codePointFromNumber(double n, uint32_t& codePoint) {
    if (!std::isfinite(n) || n != std::floor(n) || n < 0 || n > 0x10FFFF) return false;
    uint32_t value = static_cast<uint32_t>(n);
    if (value >= 0xD800 && value <= 0xDFFF) return false;
    codePoint = value;
    return true;
}

inline std::string encodeCodePoint(uint32_t cp) {
    std::string out;
    if (cp < 0x80) {
        out += static_cast<char>(cp);
    } else if (cp < 0x800) {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
    return out;
}

inline const char* ordError() { return "ord() argument must be exactly one character."; }
inline const char* chrError() { return "chr() argument must be an integer from 0 to 1114111 that is not a surrogate."; }

// time()

// Seconds since 1970-01-01 00:00:00 UTC, with the fraction of a second (clock() is CPU time since the program started; this is the wall clock).
inline double wallClockSeconds() {
    return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
}