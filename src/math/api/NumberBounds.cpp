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
 * NumberBounds.cpp: interval arithmetic on doubles. It relies on two facts only:
 * +, -, * and / of IEEE 754 doubles are right to half a unit in the last place,
 * and frexp and ldexp are exact. Every operation moves its ends out by more than
 * that. A function is a series, and what the series leaves out is in the bounds too.
 */

#include "MathLimits.h"
#include "NodeShape.h"
#include "NumberBounds.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <limits>

namespace numos::api {
namespace {

static_assert(std::numeric_limits<double>::is_iec559 && DBL_MANT_DIG == 53,
              "the bounds rest on IEEE 754 doubles");
#ifdef __FAST_MATH__
#error "the bounds need the rounding of IEEE 754: build this file without -ffast-math"
#endif

using Bounds = NumberBounds;
using Maybe = std::optional<Bounds>;

// The ends as computed by one operation, or by a constant right to the last place.
// Half a unit is at most DBL_EPSILON / 2 of the value, and DBL_MIN covers an underflow.
Maybe widened(double low, double high) {
    low -= std::fabs(low) * (4 * DBL_EPSILON) + DBL_MIN;
    high += std::fabs(high) * (4 * DBL_EPSILON) + DBL_MIN;
    if (!std::isfinite(low) || !std::isfinite(high) || low > high) return std::nullopt;
    return Bounds{low, high};
}
Bounds point(double value) { return {value, value}; }

Maybe operator-(const Maybe& a) { return a ? Maybe(Bounds{-a->high, -a->low}) : a; }
Maybe operator+(const Maybe& a, const Maybe& b) {
    return a && b ? widened(a->low + b->low, a->high + b->high) : std::nullopt;
}
Maybe operator-(const Maybe& a, const Maybe& b) { return a + -b; }
Maybe operator*(const Maybe& a, const Maybe& b) {
    if (!a || !b) return std::nullopt;
    const double ends[] = {a->low * b->low, a->low * b->high, a->high * b->low, a->high * b->high};
    return widened(*std::min_element(ends, ends + 4), *std::max_element(ends, ends + 4));
}
Maybe inverse(const Maybe& a) {
    if (!a || (a->low <= 0 && a->high >= 0)) return std::nullopt;
    return widened(1 / a->high, 1 / a->low);
}
Maybe operator/(const Maybe& a, const Maybe& b) { return a * inverse(b); }

Maybe pi() { return widened(3.141592653589793238, 3.141592653589793238); }
Maybe ln2() { return widened(0.693147180559945309, 0.693147180559945309); }

// Of a growing function: its value at both ends.
template <class F>
Maybe growing(F at, const Maybe& a) {
    if (!a) return a;
    const Maybe low = at(a->low), high = at(a->high);
    return low && high ? Maybe(Bounds{low->low, high->high}) : std::nullopt;
}

// Every series below is rewritten without leaving anything out: a finite number of
// steps around one last bracket T, which is the whole rest of the series, not its next
// term. The proof beside each says between which two numbers T lies for the arguments
// that the code lets through, and the loop starts from these two numbers. Each step
// keeps the true value inside, so the result holds it for any number of steps: fewer
// steps would make the bounds wider, never wrong.

Maybe expAt(double x) {
    if (std::fabs(x) > 700) return std::nullopt;
    // x = n ln 2 + r. A bad n would only make r large, and that is refused.
    const int n = static_cast<int>(x / 0.693147180559945309 + (x < 0 ? -0.5 : 0.5));
    const Maybe r = Maybe(point(x)) - Maybe(point(n)) * ln2();
    if (!r || r->low < -0.5 || r->high > 0.5) return std::nullopt;
    // e^r = 1 + r/1 (1 + r/2 (... (1 + r/20 T))), T = 1 + r/21 + r^2/(21*22) + ...
    // |T - 1| <= q + q^2 + ... with q = |r|/21 < 0.03, so 0 < T < 2.
    Maybe sum = Bounds{0, 2};
    for (int k = 20; k >= 1; --k) sum = point(1) + r * sum / point(k);
    return sum ? widened(std::ldexp(sum->low, n), std::ldexp(sum->high, n)) : sum;
}
Maybe lnAt(double x) {
    if (!(x > 0)) return std::nullopt;
    int n = 0;
    double m = std::frexp(x, &n);
    if (m < 0.7) {
        m *= 2;
        --n;
    }
    // x = m 2^n exactly, ln m = 2 z (1 + z^2/3 + z^4/5 + ...)
    const Maybe z = (Maybe(point(m)) - point(1)) / (Maybe(point(m)) + point(1));
    if (!z || z->low < -0.5 || z->high > 0.5) return std::nullopt;
    // The rest after 1/29 is z^2 T, T = 1/31 + z^2/33 + ... No term is negative and
    // z^2 <= 1/4, so 0 < T <= 1/31 (1 + 1/4 + 1/16 + ...) < 1.
    Maybe sum = Bounds{0, 1};
    for (int k = 29; k >= 1; k -= 2) sum = inverse(point(k)) + z * z * sum;
    const Maybe small = point(2) * z * sum;
    return n ? Maybe(point(n)) * ln2() + small : small;
}
Maybe atanAt(double x) {
    if (x < 0) return -atanAt(-x);
    if (x > 2) return pi() / point(2) - growing(atanAt, inverse(point(x)));
    if (x > 0.45) {
        const Maybe turned = (Maybe(point(x)) - point(1)) / (Maybe(point(x)) + point(1));
        return pi() / point(4) + growing(atanAt, turned);
    }
    // x (1 - x^2/3 + x^4/5 - ...). The rest after 1/51 is -x^2 T, T = 1/53 - x^2/55 + ...
    // Its terms change sign and fall, because x^2 < 1, so 0 < T < 1/53.
    Maybe sum = Bounds{0, 1};
    for (int k = 51; k >= 1; k -= 2)
        sum = inverse(point(k)) - Maybe(point(x)) * point(x) * sum;
    return point(x) * sum;
}
Maybe asinAt(double x) {
    const Maybe rest = (Maybe(point(1)) - point(x)) * (Maybe(point(1)) + point(x));
    if (!rest || rest->low <= 0) return std::nullopt;
    const Maybe cosine = growing(expAt, growing(lnAt, rest) / point(2));
    return growing(atanAt, point(x) / cosine);
}
// sin(x + quarters * pi/2)
Maybe sine(const Maybe& x, int quarters) {
    if (!x || std::fabs(x->low) > 1e9 || std::fabs(x->high) > 1e9) return std::nullopt;
    // low + high is 2x, so this is 2x/pi rounded: the quarter turns in x.
    const double turns = std::floor((x->low + x->high) / 3.141592653589793238 + 0.5);
    const Maybe r = x - Maybe(point(turns)) * pi() / point(2);
    if (!r || r->low < -1 || r->high > 1) return std::nullopt;
    const int quarter = static_cast<int>((static_cast<long long>(turns) + quarters) & 3);
    const bool cosine = quarter % 2;
    // sin r = r (1 - r^2/(2*3) (1 - r^2/(4*5) (...))), cos r = 1 - r^2/(1*2) (1 - ...)
    // The last bracket T = 1 - r^2/(k(k+1)) + ... has terms that change sign and fall,
    // because r^2 <= 1 as checked above, so 0 < T <= 1.
    Maybe sum = Bounds{0, 1};
    for (int k = cosine ? 21 : 22; k >= 1; k -= 2)
        sum = point(1) - r * r * sum / point(k * (k + 1));
    if (!cosine) sum = r * sum;
    return quarter >= 2 ? -sum : sum;
}

// Of a positive number.
Maybe power(const Maybe& base, const Maybe& exponent) {
    return growing(expAt, growing(lnAt, base) * exponent);
}
Maybe function(const std::string& name, const Bounds& a) {
    if (name == "ln") return growing(lnAt, a);
    if (name == "log10") return growing(lnAt, a) / lnAt(10);
    if (name == "exp") return growing(expAt, a);
    if (name == "atan") return growing(atanAt, a);
    if (name == "asin") return growing(asinAt, a);
    if (name == "acos") return pi() / point(2) - growing(asinAt, a);
    if (name == "sin") return sine(a, 0);
    if (name == "cos") return sine(a, 1);
    if (name == "abs")
        return Bounds{a.low > 0 ? a.low : a.high < 0 ? -a.high : 0, std::max(-a.low, a.high)};
    return std::nullopt;
}
// 15 digits are exact in a double. The digits after them add less than one.
Maybe integer(const std::string& text) {
    const size_t sign = text[0] == '-', digits = text.size() - sign;
    double value = 0;
    for (size_t i = 0; i < std::min<size_t>(digits, 15); ++i) value = value * 10 + (text[sign + i] - '0');
    Maybe out = Bounds{value, digits > 15 ? value + 1 : value};
    for (size_t i = 15; out && i < digits; ++i) out = out * point(10);
    return sign ? -out : out;
}

Maybe boundsAt(const EngineResultNode& node, int depth) {
    using K = EngineNodeKind;
    if (depth > limits::kMaxTreeDepth || !wellFormedNode(node)) return std::nullopt;
    if (node.kind == K::Integer) return integer(node.text);
    if (node.kind == K::Pi) return pi();
    if (node.kind == K::EulerE) return expAt(1);
    if (node.children.empty()) return std::nullopt;   // any other leaf is not a number
    Maybe out = boundsAt(node.children[0], depth + 1);
    if (!out) return out;
    if (node.kind == K::Neg) return -out;
    if (node.kind == K::Inv) return inverse(out);
    if (node.kind == K::Sqrt) return power(out, point(0.5));
    if (node.kind == K::Function)
        return node.children.size() == 1 ? function(node.text, *out) : std::nullopt;
    if (node.kind != K::Add && node.kind != K::Mul && node.kind != K::Rational &&
        node.kind != K::Pow && node.kind != K::Root)
        return std::nullopt;   // [2] is not the number 2
    for (size_t i = 1; out && i < node.children.size(); ++i) {
        const Maybe next = boundsAt(node.children[i], depth + 1);
        switch (node.kind) {
            case K::Add: out = out + next; break;
            case K::Mul: out = out * next; break;
            case K::Rational: out = out / next; break;
            case K::Pow: out = power(out, next); break;
            case K::Root: out = power(out, inverse(next)); break;
            default: return std::nullopt;
        }
    }
    return out;
}

}  // namespace

std::optional<NumberBounds> realBounds(const EngineResultNode& node) { return boundsAt(node, 0); }

}  // namespace numos::api
