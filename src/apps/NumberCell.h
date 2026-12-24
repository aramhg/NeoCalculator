/*
 * NeoCalculator - NumOS
 * Copyright (C) 2026 Juan Ramon
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 */

/**
 * NumberCell.h: the text of a number while it is typed into a table cell or a
 * parameter row. Shared by Statistics, Regression and Probability.
 */

#pragma once

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "../input/KeyCodes.h"

class NumberCell {
public:
    const char* text() const { return _text; }
    bool empty() const { return _length == 0; }
    double value() const { return std::atof(_text); }

    void clear() {
        _length = 0;
        _text[0] = '\0';
    }

    /// The shortest text that reads back as the same number.
    void set(double number) {
        for (int digits = 1; digits <= 17; ++digits) {
            std::snprintf(_text, sizeof(_text), "%.*g", digits, number);
            if (std::atof(_text) == number) break;
        }
        _length = static_cast<int>(std::strlen(_text));
    }

    /// The key may begin a new number in place of the old one.
    static bool starts(KeyCode code) {
        return keyCodeDigitValue(code) >= 0 || code == KeyCode::DOT ||
               code == KeyCode::SUB || isSign(code);
    }

    /// Digit, point, sign or DEL. False when the key is not for the number.
    bool type(KeyCode code) {
        const int digit = keyCodeDigitValue(code);
        if (digit >= 0) return append(static_cast<char>('0' + digit));
        if (code == KeyCode::DOT)
            return std::strpbrk(_text, ".e") ? false : append('.');
        if (code == KeyCode::SUB && _length == 0) return append('-');
        if (isSign(code)) {
            if (_text[0] == '-') {
                std::memmove(_text, _text + 1, static_cast<size_t>(_length));
                --_length;
            } else if (_length < kLimit) {
                std::memmove(_text + 1, _text, static_cast<size_t>(_length) + 1);
                _text[0] = '-';
                ++_length;
            }
            return true;
        }
        if (code == KeyCode::DEL && _length > 0) {
            _text[--_length] = '\0';
            return true;
        }
        return false;
    }

private:
    static constexpr int kLimit = 26;   // -1.2345678901234567e-308 fits
    static constexpr int kTypingLimit = 14;

    static bool isSign(KeyCode code) {
        return code == KeyCode::NEG || code == KeyCode::NEGATE;
    }
    bool append(char c) {
        if (_length >= kTypingLimit) return false;
        _text[_length++] = c;
        _text[_length] = '\0';
        return true;
    }

    char _text[kLimit + 2] = {};
    int _length = 0;
};
