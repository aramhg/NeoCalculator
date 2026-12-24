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
 * SequenceFormula.h: value of a typed formula such as 2*n-1, n^2/(n+1) or 3n.
 * + - * / ^, parentheses, decimal numbers, the letter n and implicit products.
 */

#pragma once

#include <cctype>
#include <cmath>
#include <cstdlib>

class SequenceFormula {
public:
    /// NaN when the text is not a complete formula or the value is undefined.
    static double evaluate(const char* text, double n) {
        SequenceFormula formula(text, n);
        const double value = formula.sum();
        return formula._failed || *formula._at || !std::isfinite(value) ? std::nan("") : value;
    }

private:
    SequenceFormula(const char* text, double n) : _at(text), _n(n) {}

    bool take(char c) {
        if (*_at != c) return false;
        ++_at;
        return true;
    }

    double sum() {
        double value = product();
        while (!_failed) {
            if (take('+')) value += product();
            else if (take('-')) value -= product();
            else break;
        }
        return value;
    }

    double product() {
        double value = sign();
        while (!_failed) {
            if (take('*')) value *= sign();
            else if (take('/')) value /= sign();
            else if (*_at == 'n' || *_at == '(' || *_at == '.' || std::isdigit(static_cast<unsigned char>(*_at)))
                value *= power();   // 2n, 3(n+1)
            else break;
        }
        return value;
    }

    // -n^2 is -(n^2)
    double sign() {
        bool negative = false;
        for (;;) {
            if (take('-')) negative = !negative;
            else if (!take('+')) break;
        }
        const double value = power();
        return negative ? -value : value;
    }

    double power() {
        const double base = atom();
        if (_failed || !take('^')) return base;
        return std::pow(base, sign());
    }

    double atom() {
        if (take('n')) return _n;
        if (take('(')) {
            const double value = sum();
            take(')');   // a missing last parenthesis is allowed
            return value;
        }
        const char* start = _at;
        double value = 0.0, unit = 1.0;
        int digits = 0;
        for (; std::isdigit(static_cast<unsigned char>(*_at)); ++_at, ++digits) value = value * 10.0 + (*_at - '0');
        if (take('.'))
            for (; std::isdigit(static_cast<unsigned char>(*_at)); ++_at, ++digits) value += (*_at - '0') * (unit /= 10.0);
        if (!digits) {
            _failed = true;
            return 0.0;
        }
        return digits > 15 || unit < 1.0 ? std::strtod(start, nullptr) : value;
    }

    const char* _at;
    double _n;
    bool _failed = false;
};
