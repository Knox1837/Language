// indexing.h - how a script number becomes a position in an array or a string, shared by both engines so they cannot disagree.
#pragma once
#include <cmath>
#include <cstddef>

// A position for a[i] and s[i]. The number is truncated toward zero (so 0.9 and -0.5 both mean 0), and a negative one counts from the end: -1 is the last element, -size the first. False if it is not a valid position: NaN, infinity, or past either end. Everything is checked as a double BEFORE any integer cast, so huge values are simply out of range.
inline bool resolveIndex(double d, size_t size, size_t& out) {
    if (std::isnan(d)) return false;
    double position = std::trunc(d);
    if (position < 0) position += static_cast<double>(size);
    if (position < 0 || position >= static_cast<double>(size)) return false;
    out = static_cast<size_t>(position);
    return true;
}

// One end of a slice a[start:end]. Truncated toward zero, a negative one counts from the end, and the result is CLAMPED into 0..size, so a slice never fails for being out of range (a[2:100] is just the tail). False only for NaN.
inline bool resolveSliceBound(double d, size_t size, size_t& out) {
    if (std::isnan(d)) return false;
    double position = std::trunc(d);
    if (position < 0) position += static_cast<double>(size);
    if (position < 0) position = 0;
    if (position > static_cast<double>(size)) position = static_cast<double>(size);
    out = static_cast<size_t>(position);
    return true;
}