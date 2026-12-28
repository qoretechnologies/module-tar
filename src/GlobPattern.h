/* -*- mode: c++; indent-tabs-mode: nil -*- */
/** @file GlobPattern.h patterns for names */
/*
    Qore zip module

    Copyright (C) 2026 Qore Technologies, s.r.o.

    Permission is hereby granted, free of charge, to any person obtaining a
    copy of this software and associated documentation files (the "Software"),
    to deal in the Software without restriction, including without limitation
    the rights to use, copy, modify, merge, publish, distribute, sublicense,
    and/or sell copies of the Software, and to permit persons to whom the
    Software is furnished to do so, subject to the following conditions:

    The above copyright notice and this permission notice shall be included in
    all copies or substantial portions of the Software.

    THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
    IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
    FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
    AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
    LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
    FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
    DEALINGS IN THE SOFTWARE.
*/

#ifndef _QORE_GLOBPATTERN_H
#define _QORE_GLOBPATTERN_H

#include <algorithm>
#include <cstdint>
#include <cwctype>
#include <string>
#include <utility>
#include <vector>

//! A pattern for names; the zip and tar modules have the same file
/** It matches as fnmatch() without flags in a UTF-8 locale: "*" is any text and "?" any character, also a slash or a
    dot at the start; "[...]" is one of its characters, ranges and classes, "[!...]" or "[^...]" one that is none of
    them; a backslash takes the special meaning from the character after it. Bytes that are not UTF-8 are characters of
    their own.

    The number of steps is never higher than the length of the pattern multiplied by that of the name, as only the last
    "*" is tried again: what comes before it was found at the first possible place, so no other place is better. A step
    looks for a character in the sorted ranges of a set, so that it is short also for a very long set.
*/
class GlobPattern {
public:
    explicit GlobPattern(const std::string& pattern) {
        const std::vector<uint32_t> p = decode(pattern);
        for (size_t i = 0; i < p.size() && valid; ++i) {
            Token t;
            if (p[i] == '*') {
                if (!tokens.empty() && tokens.back().type == Token::Any) {
                    continue;
                }
                t.type = Token::Any;
            } else if (p[i] == '?') {
                t.type = Token::One;
            } else if (p[i] == '\\') {
                // nothing matches a pattern that ends with one
                if (++i == p.size()) {
                    valid = false;
                    break;
                }
                t.addRange(p[i], p[i]);
            } else if (p[i] != '[' || !parseSet(p, i, t)) {
                t.addRange(p[i], p[i]);
            }
            tokens.push_back(std::move(t));
        }
    }

    //! Compares a name with the pattern
    /** @param name the name
        @param cancelled called after each 65536 steps: returns true if the comparison must end
        @param steps if not nullptr, the number of steps is added to it

        @return 1 if the name matches, 0 if not, -1 if the comparison was ended
    */
    template <class Cancelled>
    int match(const std::string& name, Cancelled&& cancelled, uint64_t* steps = nullptr) const {
        if (!valid) {
            return 0;
        }
        const std::vector<uint32_t> text = decode(name);
        size_t t = 0;
        size_t n = 0;
        // the place after the last "*", and where in the name the text for it is tried
        size_t star = 0;
        size_t from = 0;
        for (uint64_t count = 1; n < text.size() || t < tokens.size(); ++count) {
            if (steps) {
                ++*steps;
            }
            if (!(count % 65536) && cancelled()) {
                return -1;
            }
            if (t < tokens.size() && tokens[t].type == Token::Any) {
                star = ++t;
                from = n;
            } else if (n < text.size() && t < tokens.size() && tokens[t].matches(text[n])) {
                ++t;
                ++n;
            } else if (star && from < text.size()) {
                t = star;
                n = ++from;
            } else {
                return 0;
            }
        }
        return 1;
    }

private:
    struct Token {
        enum { Any, One, Set } type = Set;
        bool negated = false;
        //! an unknown class ends the set: what does not match before it does not match at all
        bool ended = false;
        //! in the order of their characters and without overlaps after sort()
        std::vector<std::pair<uint32_t, uint32_t>> ranges;
        //! each class once
        std::vector<wctype_t> classes;

        void addRange(uint32_t from, uint32_t to) {
            if (!ended) {
                ranges.emplace_back(from, to);
            }
        }

        void sort() {
            // a range whose end is before its start has no characters
            ranges.erase(std::remove_if(ranges.begin(), ranges.end(), [](const std::pair<uint32_t, uint32_t>& r) {
                return r.first > r.second;
            }), ranges.end());
            std::sort(ranges.begin(), ranges.end());
            size_t n = 0;
            for (const auto& r : ranges) {
                if (n && r.first <= ranges[n - 1].second) {
                    ranges[n - 1].second = std::max(ranges[n - 1].second, r.second);
                } else {
                    ranges[n++] = r;
                }
            }
            ranges.resize(n);
        }

        bool matches(uint32_t c) const {
            if (type == One) {
                return true;
            }
            // the last range that starts at the character or before it
            auto i = std::upper_bound(ranges.begin(), ranges.end(), c,
                    [](uint32_t v, const std::pair<uint32_t, uint32_t>& r) {
                return v < r.first;
            });
            bool found = (i != ranges.begin() && c <= (i - 1)->second)
                || std::any_of(classes.begin(), classes.end(), [c](wctype_t w) {
                return c < Byte && iswctype(static_cast<wint_t>(c), w);
            });
            return found ? !negated : negated && !ended;
        }
    };

    //! Added to a byte that is not part of a UTF-8 character
    static constexpr uint32_t Byte = 0x110000;

    std::vector<Token> tokens;
    bool valid = true;

    static std::vector<uint32_t> decode(const std::string& s) {
        std::vector<uint32_t> rv;
        rv.reserve(s.size());
        for (size_t i = 0; i < s.size();) {
            const unsigned char c = s[i];
            const size_t len = c < 0x80 ? 1 : c >= 0xc2 && c < 0xe0 ? 2 : (c & 0xf0) == 0xe0 ? 3
                : c >= 0xf0 && c < 0xf5 ? 4 : 0;
            uint32_t v = len < 2 ? c : c & (0x7f >> len);
            size_t j = 1;
            for (; j < len && i + j < s.size() && (s[i + j] & 0xc0) == 0x80; ++j) {
                v = v << 6 | (s[i + j] & 0x3f);
            }
            if (!len || j < len || (len == 3 && (v < 0x800 || (v >= 0xd800 && v < 0xe000)))
                || (len == 4 && (v < 0x10000 || v >= Byte))) {
                rv.push_back(static_cast<uint32_t>(Byte) + c);
                ++i;
            } else {
                rv.push_back(v);
                i += len;
            }
        }
        return rv;
    }

    //! Reads "[...]"
    /** @param i the place of "[", set to that of "]"

        @return false if it has no end: then "[" is a character as any other
    */
    bool parseSet(const std::vector<uint32_t>& p, size_t& i, Token& t) {
        Token set;
        size_t j = i + 1;
        if (j < p.size() && (p[j] == '!' || p[j] == '^')) {
            set.negated = true;
            ++j;
        }
        for (bool first = true; j < p.size(); first = false) {
            if (p[j] == ']' && !first) {
                set.sort();
                t = std::move(set);
                i = j;
                return true;
            }
            if (p[j] == '[' && j + 1 < p.size() && p[j + 1] == ':') {
                std::string name;
                size_t k = j + 2;
                while (k < p.size() && p[k] >= 'a' && p[k] <= 'z') {
                    name += static_cast<char>(p[k++]);
                }
                if (k + 1 < p.size() && p[k] == ':' && p[k + 1] == ']') {
                    wctype_t w = wctype(name.c_str());
                    if (!w) {
                        set.ended = true;
                    } else if (!set.ended
                        && std::find(set.classes.begin(), set.classes.end(), w) == set.classes.end()) {
                        set.classes.push_back(w);
                    }
                    j = k + 2;
                    continue;
                }
            }
            uint32_t from;
            if (!parseChar(p, j, from)) {
                return false;
            }
            uint32_t to = from;
            if (j + 1 == p.size() && p[j] == '-') {
                // nothing matches a pattern that ends in a range
                valid = false;
                return false;
            }
            // a "-" at the end of the set is a character as any other
            if (j + 1 < p.size() && p[j] == '-' && p[j + 1] != ']') {
                ++j;
                if (!parseChar(p, j, to)) {
                    return false;
                }
            }
            set.addRange(from, to);
        }
        return false;
    }

    //! Reads a character of a set: x, \x, [.x.] or [=x=]
    static bool parseChar(const std::vector<uint32_t>& p, size_t& j, uint32_t& c) {
        if (p[j] == '[' && j + 4 < p.size() && (p[j + 1] == '.' || p[j + 1] == '=') && p[j + 3] == p[j + 1]
            && p[j + 4] == ']') {
            c = p[j + 2];
            j += 5;
            return true;
        }
        if (p[j] == '\\' && ++j == p.size()) {
            return false;
        }
        c = p[j++];
        return true;
    }
};

#endif // _QORE_GLOBPATTERN_H
