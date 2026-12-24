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

// See NodeShape.h.

#include "NodeShape.h"
#include "MathLimits.h"
#include "MathNames.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace numos::api {
namespace {

// Skips decimal digits from `at`; false if there is none.
bool digits(const std::string& text, size_t& at) {
    const size_t from = at;
    while (at < text.size() && text[at] >= '0' && text[at] <= '9') ++at;
    return at > from;
}
bool condition(const EngineResultNode& node) {
    return node.kind == EngineNodeKind::Relation || node.kind == EngineNodeKind::Logic ||
           node.kind == EngineNodeKind::Boolean || node.kind == EngineNodeKind::Equation;
}
bool infinite(const EngineResultNode& node) {
    return node.kind == EngineNodeKind::PlusInfinity || node.kind == EngineNodeKind::MinusInfinity ||
           node.kind == EngineNodeKind::UnsignedInfinity;
}

// Is the number small enough for a double? strtod() reads the decimal point that the
// locale of the program has, so it gets the number without one: 1.5e3 is 15e2.
bool fitsDouble(std::string text) {
    const size_t e = text.find_first_of("eE");
    long long exponent = 0;
    if (e != std::string::npos) {
        exponent = std::clamp(std::strtoll(text.c_str() + e + 1, nullptr, 10), -1000000000LL, 1000000000LL);
        text.resize(e);
    }
    const size_t point = text.find('.');
    if (point != std::string::npos) {
        exponent -= static_cast<long long>(text.size() - point - 1);
        text.erase(point, 1);
    }
    text += "e" + std::to_string(exponent);
    return std::isfinite(std::strtod(text.c_str(), nullptr));
}
// -12, 0.5, 1.5e-30: no plus in front and a digit on both sides of the point.
bool decimalText(const std::string& text) {
    if (text.empty()) return false;
    size_t at = text[0] == '-' ? 1 : 0;
    if (!digits(text, at)) return false;
    if (at < text.size() && text[at] == '.' && !digits(text, ++at)) return false;
    if (at < text.size() && (text[at] == 'e' || text[at] == 'E')) {
        ++at;
        if (at < text.size() && (text[at] == '+' || text[at] == '-')) ++at;
        if (!digits(text, at)) return false;
    }
    return at == text.size() && fitsDouble(text);
}
// A part of a fraction: 3, i, -i or 2+3i. Giac writes 1/(2+i) with such a part.
bool wholeNumber(const EngineResultNode& node) {
    if (node.kind == EngineNodeKind::Integer || node.kind == EngineNodeKind::ImagUnit) return true;
    if (node.kind == EngineNodeKind::Neg)
        return node.children.size() == 1 && node.children[0].kind == EngineNodeKind::ImagUnit;
    return node.kind == EngineNodeKind::Complex &&
           std::all_of(node.children.begin(), node.children.end(), [](const EngineResultNode& part) {
               return part.kind == EngineNodeKind::Integer;
           });
}
// Of a whole number that is well formed: 0 and 0+0i.
bool zero(const EngineResultNode& node) {
    if (node.kind == EngineNodeKind::Integer) return node.text == "0";
    return node.kind == EngineNodeKind::Complex &&
           std::all_of(node.children.begin(), node.children.end(), zero);
}

// Of an interval: a number or an expression, or the infinity of its own side, open.
bool lowerEnd(const EngineResultNode& end, bool closed) {
    return !infinite(end) || (end.kind == EngineNodeKind::MinusInfinity && !closed);
}
bool upperEnd(const EngineResultNode& end, bool closed) {
    return !infinite(end) || (end.kind == EngineNodeKind::PlusInfinity && !closed);
}

// The kinds whose text says something. In every other kind it is empty.
bool hasText(EngineNodeKind kind) {
    using K = EngineNodeKind;
    return kind == K::Integer || kind == K::Decimal || kind == K::Symbol || kind == K::Boolean ||
           kind == K::Function || kind == K::Relation || kind == K::Logic;
}

}  // namespace

bool integerText(const std::string& text) {
    if (text.empty()) return false;
    const size_t first = text[0] == '-' ? 1 : 0;
    size_t at = first;
    return digits(text, at) && at == text.size() && (text[first] != '0' || text == "0");
}

bool wellFormedNode(const EngineResultNode& node) {
    using K = EngineNodeKind;
    const size_t children = node.children.size();
    const std::string& text = node.text;
    if (node.fallbackReason != EngineFallbackReason::None ||
        (!text.empty() && !hasText(node.kind)) ||
        (node.kind != K::Matrix && (node.rows || node.columns)) ||
        (node.kind != K::Interval && (node.leftClosed || node.rightClosed)))
        return false;
    switch (node.kind) {
        case K::Integer: return !children && integerText(text);
        case K::Decimal: return !children && decimalText(text);
        case K::Symbol: return !children && nameText(text);
        case K::Boolean: return !children && (text == "true" || text == "false");
        case K::Pi:
        case K::EulerE:
        case K::ImagUnit:
        case K::PlusInfinity:
        case K::MinusInfinity:
        case K::UnsignedInfinity:
        case K::Undefined: return !children;
        case K::Neg:
        case K::Inv:
        case K::Sqrt:
        case K::Unevaluated: return children == 1;
        case K::Pow:
        case K::Equation:
        case K::Assignment:
        case K::Complex: return children == 2;
        case K::Rational:
            return children == 2 && wholeNumber(node.children[0]) &&
                   wholeNumber(node.children[1]) && !zero(node.children[1]);
        case K::Root: {
            if (children != 2 || node.children[1].kind != K::Integer) return false;
            const std::string& degree = node.children[1].text;
            return !degree.empty() && degree[0] != '-' && degree[0] != '0' && degree != "1";
        }
        case K::Interval:
            return children == 2 && lowerEnd(node.children[0], node.leftClosed) &&
                   upperEnd(node.children[1], node.rightClosed);
        case K::Relation:
            return children == 2 && (text == "<" || text == "<=" || text == ">" ||
                                     text == ">=" || text == "!=");
        case K::Logic:
            return (text == "not" ? children == 1
                                  : children >= 2 && (text == "and" || text == "or")) &&
                   std::all_of(node.children.begin(), node.children.end(), condition);
        case K::Piecewise:
            for (size_t i = 0; i + 1 < children; i += 2)
                if (!condition(node.children[i])) return false;
            return children >= 2 && (children + 1) / 2 <= limits::kMaxPiecewiseBranches;
        case K::Add:
        case K::Mul: return children >= 1;
        case K::Function: return nameText(text);
        case K::List: return children <= limits::kMaxListElements;
        case K::Set: return children <= limits::kMaxSetElements;
        case K::Matrix:
            return node.rows && node.rows <= limits::kMaxMatrixRows && node.columns &&
                   node.columns <= limits::kMaxMatrixColumns && children <= limits::kMaxMatrixCells &&
                   children == size_t(node.rows) * node.columns;
        case K::Unsupported: break;
    }
    return false;
}

}  // namespace numos::api
