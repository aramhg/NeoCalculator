// SPDX-License-Identifier: GPL-3.0-or-later
// Is an integrand real everywhere between two bounds? Part of GiacEngine.cpp.
//
// Not from samples: the range of every part of the function is bounded over whole pieces
// of the interval, and a piece that decides nothing is halved. Real is a proof. What
// cannot be proven, such as an unknown function or a radicand that touches 0 at a place
// that no double holds, is Unknown.
//
// The proof trusts only what IEEE 754 defines: + - * / sqrt and remainder of doubles,
// rounded to nearest, and their neighbours. Nothing defines how exact sin, exp or pow of
// a library are, and not every library has a true fma. So sin and exp are bounded by their
// series here, the inverse functions by these, and the library only offers a first guess.

enum class RealDomainCheck : uint8_t { Real, Complex, Unknown };

namespace realdomain {

using State = RealDomainCheck;
constexpr double kInf = std::numeric_limits<double>::infinity();
constexpr double kMost = std::numeric_limits<double>::max();
constexpr double kPi = 3.14159265358979323846;   // the double below pi
constexpr size_t kMaxNodes = 2000;
constexpr int kMaxDepth = 2 * enginecontract::kMaxTreeDepth;
constexpr int kMaxDegree = 40;
constexpr int kMaxLooks = 2000;       // pieces of the interval
constexpr double kShortest = 1e-15;   // of a piece, for an interval of the length 1

// ── Ranges ──────────────────────────────────────────────────────────────
// A range has every value of its part. An end that a double holds exactly is not moved,
// so 1-t with t up to 1 does not go below 0.

struct Range {
    double lo = -kInf, hi = kInf;
    State state = State::Real;
    // The end itself is no value inside the interval, at most at its bounds. So 1/x has no
    // pole between 0 and 1.
    bool loOpen = false, hiOpen = false;
    bool pole = false;   // a denominator may be 0

    bool nonzero() const { return lo > 0 || hi < 0 || (lo == 0 && loOpen) || (hi == 0 && hiOpen); }
};

double outward(double v, bool upward, int steps = 1) {
    for (; steps > 0; --steps) v = std::nextafter(v, upward ? kInf : -kInf);
    return v;
}
// A result too large for a double, seen from inside.
double overflowed(bool positive, bool upward) {
    return positive ? (upward ? kInf : kMost) : (upward ? -kMost : -kInf);
}
State worse(State a, State b) {
    if (a == State::Complex || b == State::Complex) return State::Complex;
    return a == State::Unknown || b == State::Unknown ? State::Unknown : State::Real;
}
Range anything(const Range& from) {
    Range out;
    out.state = from.state;
    out.pole = from.pole;
    return out;
}
// One range from two. The ends come later.
Range joined(const Range& a, const Range& b) {
    Range out;
    out.state = worse(a.state, b.state);
    out.pole = a.pole || b.pole;
    return out;
}

double added(double a, double b, bool upward) {
    const double sum = a + b;
    if (std::isnan(sum)) return upward ? kInf : -kInf;
    if (std::isinf(sum)) return std::isinf(a) || std::isinf(b) ? sum : overflowed(sum > 0, upward);
    const double part = sum - a, rest = (a - (sum - part)) + (b - part);
    return rest == 0 ? sum : outward(sum, upward);
}
Range between(double lo, double hi) {
    Range out;
    out.lo = lo;
    out.hi = hi;
    return out;
}
Range add(const Range& a, const Range& b) {
    Range out = joined(a, b);
    out.lo = added(a.lo, b.lo, false);
    out.hi = added(a.hi, b.hi, true);
    out.loOpen = a.loOpen || b.loOpen;
    out.hiOpen = a.hiOpen || b.hiOpen;
    return out;
}
Range negated(Range a) {
    std::swap(a.lo, a.hi);
    std::swap(a.loOpen, a.hiOpen);
    a.lo = -a.lo;
    a.hi = -a.hi;
    return a;
}

// Is a*b, rounded to p, exact? By Dekker, without fma. Only for numbers whose halves and
// their products are neither lost nor too large.
bool exactProduct(double a, double b, double p) {
    const auto medium = [](double v) { return std::fabs(v) > 1e-120 && std::fabs(v) < 1e120; };
    if (!medium(a) || !medium(b)) return false;
    const auto split = [](double v, double& high, double& low) {
        const double c = 134217729.0 * v;   // 2^27 + 1
        high = c - (c - v);
        low = v - high;
    };
    double ah, al, bh, bl;
    split(a, ah, al);
    split(b, bh, bl);
    return ((ah * bh - p) + ah * bl + al * bh) + al * bl == 0;
}
double multiplied(double a, double b, bool upward) {
    if (a == 0 || b == 0) return 0;   // beside an infinity too: that is only a limit
    const double product = a * b;
    if (std::isinf(product))
        return std::isinf(a) || std::isinf(b) ? product : overflowed(product > 0, upward);
    if (exactProduct(a, b, product)) return product;
    const double out = outward(product, upward);
    return (a > 0) == (b > 0) ? std::max(out, 0.0) : std::min(out, 0.0);
}
Range multiply(const Range& a, const Range& b) {
    Range out = joined(a, b);
    out.lo = kInf;
    out.hi = -kInf;
    const bool nonzero = a.nonzero() && b.nonzero();
    for (const bool aHigh : {false, true})
        for (const bool bHigh : {false, true}) {
            const double x = aHigh ? a.hi : a.lo, y = bHigh ? b.hi : b.lo;
            const bool open = (aHigh ? a.hiOpen : a.loOpen) || (bHigh ? b.hiOpen : b.loOpen);
            const double low = multiplied(x, y, false), high = multiplied(x, y, true);
            if (low <= out.lo) out.loOpen = low == 0 ? nonzero : open && (low < out.lo || out.loOpen);
            if (high >= out.hi) out.hiOpen = high == 0 ? nonzero : open && (high > out.hi || out.hiOpen);
            out.lo = std::min(out.lo, low);
            out.hi = std::max(out.hi, high);
        }
    return out;
}
Range inverse(const Range& a) {
    Range out = anything(a);
    out.pole = out.pole || !a.nonzero();
    if ((a.lo < 0 && a.hi > 0) || (a.lo == 0 && a.hi == 0)) return out;
    const auto one = [](double v, bool upward) {
        if (std::isinf(v)) return 0.0;
        const double q = 1 / v;
        if (std::isinf(q)) return overflowed(q > 0, upward);
        return exactProduct(q, v, 1) ? q : outward(q, upward);
    };
    out.lo = a.hi == 0 ? -kInf : one(a.hi, false);
    out.hi = a.lo == 0 ? kInf : one(a.lo, true);
    out.loOpen = a.hiOpen || std::isinf(a.hi);
    out.hiOpen = a.loOpen || std::isinf(a.lo);
    return out;
}

// ── Functions of one double ─────────────────────────────────────────────

Range piRange() { return between(kPi, outward(kPi, true)); }

// 1 + z/(k*(k+1)) * (1 + z/((k+2)*(k+3)) * ...) for z from -3 to 3: with z = -x^2 it is
// sin(x)/x from k = 2. What is left out after 14 factors is below 1e-25.
Range oddSeries(const Range& z) {
    Range sum = between(1 - 1e-15, 1 + 1e-15);
    for (int k = 28; k >= 2; k -= 2)
        sum = add(between(1, 1), multiply(multiply(z, inverse(between(k * (k + 1), k * (k + 1)))), sum));
    return sum;
}
Range sineOf(const Range& x) { return multiply(x, oddSeries(negated(multiply(x, x)))); }   // |x| < 1.7

Range expOf(double x) {
    if (x == 0) return between(1, 1);
    if (x < -745) return between(0, x == -kInf ? 0 : std::numeric_limits<double>::denorm_min());
    if (x > 709.79) return between(x == kInf ? kInf : kMost, kInf);
    constexpr double kLn2 = 0x1.62e42fefa39efp-1;   // the double below ln(2)
    const double k = std::round(x / kLn2);
    const Range rest = add(between(x, x), negated(multiply(between(k, k), between(kLn2, outward(kLn2, true)))));
    // |rest| < 0.4, so what is left out is below 1e-29.
    Range sum = between(1 - 1e-15, 1 + 1e-15);
    for (int n = 20; n >= 1; --n)
        sum = add(between(1, 1), multiply(multiply(rest, inverse(between(n, n))), sum));
    const auto scaled = [&](double v, bool upward) {
        const double out = std::ldexp(v, int(k));
        if (std::isinf(out)) return overflowed(true, upward);
        return out < 1e-300 ? std::max(0.0, outward(out, upward)) : out;   // rounded there
    };
    return between(scaled(sum.lo, false), scaled(sum.hi, true));
}

// Where a rising function has the value y, from a guess that is moved until f shows that
// the place is between the two ends. least and most: ends that need no proof.
template <class F>
Range placeOf(double y, double guess, F f, double least, double most) {
    if (std::isfinite(guess))
        for (double off = 1e-15 * (1 + std::fabs(guess)); off < 1e-2; off *= 4) {
            const double lo = std::max(least, guess - off), hi = std::min(most, guess + off);
            if ((lo == least || f(lo).hi <= y) && (hi == most || f(hi).lo >= y)) return between(lo, hi);
        }
    return between(least, most);
}
Range lnOf(double x) {
    if (x == 1) return between(0, 0);
    if (x == 0 || std::isinf(x)) return x == 0 ? between(-kInf, -kInf) : between(kInf, kInf);
    return placeOf(x, std::log(x), expOf, -kInf, kInf);
}
Range sinhOf(double x) {
    if (x == 0 || std::isinf(x)) return between(x, x);
    if (std::fabs(x) < 1.5) return multiply(between(x, x), oddSeries(multiply(between(x, x), between(x, x))));
    const Range e = expOf(x);
    return multiply(add(e, negated(inverse(e))), between(0.5, 0.5));
}
Range coshOf(double x) {
    if (x == 0 || std::isinf(x)) return x == 0 ? between(1, 1) : between(kInf, kInf);
    const Range e = expOf(std::fabs(x));
    Range out = multiply(add(e, inverse(e)), between(0.5, 0.5));
    out.lo = std::max(out.lo, 1.0);
    return out;
}
Range tanhOf(double x) {
    if (x < 0) return negated(tanhOf(-x));
    if (x == 0) return between(0, 0);
    if (x > 20) return between(outward(1, false), 1);
    Range out = multiply(sinhOf(x), inverse(coshOf(x)));
    out.hi = std::min(out.hi, 1.0);
    return out;
}
Range asinhOf(double x) {
    if (x == 0 || std::isinf(x)) return between(x, x);
    return placeOf(x, std::asinh(x), sinhOf, -kInf, kInf);
}
Range acoshOf(double x) {   // from 1
    if (x == 1 || std::isinf(x)) return x == 1 ? between(0, 0) : between(kInf, kInf);
    return placeOf(x, std::acosh(x), coshOf, 0, kInf);
}
Range atanhOf(double x) {   // from -1 to 1
    if (x == 0) return between(0, 0);
    if (std::fabs(x) == 1) return between(x * kInf, x * kInf);
    const Range one = between(1, 1), at = between(x, x);
    const Range ratio = multiply(add(one, at), inverse(add(one, negated(at))));
    return multiply(between(lnOf(ratio.lo).lo, lnOf(ratio.hi).hi), between(0.5, 0.5));
}
Range asinOf(double x) {   // from -1 to 1
    if (x < 0) return negated(asinOf(-x));
    if (x == 0) return between(0, 0);
    const double most = piRange().hi / 2;
    return x == 1 ? between(kPi / 2, most)
                  : placeOf(x, std::asin(x), [](double v) { return sineOf(between(v, v)); }, 0, most);
}
Range acosOf(double x) {
    if (x == 1) return between(0, 0);
    Range out = add(multiply(piRange(), between(0.5, 0.5)), negated(asinOf(x)));
    out.lo = std::max(out.lo, 0.0);
    return out;
}
Range atanOf(double x) {   // asin(x/sqrt(1+x^2)), checked with tan
    if (x < 0) return negated(atanOf(-x));
    if (x == 0) return between(0, 0);
    const double most = piRange().hi / 2;
    if (std::isinf(x)) return between(kPi / 2, most);
    const auto tangent = [](double v) {
        const Range quarter = multiply(piRange(), between(0.5, 0.5)), at = between(v, v);
        const Range cosine = sineOf(add(quarter, negated(at)));
        return cosine.lo > 0 ? multiply(sineOf(at), inverse(cosine)) : between(0, kInf);
    };
    return placeOf(x, std::atan(x), tangent, 0, most);
}
Range sqrtOf(double x) {
    const double y = std::sqrt(x);
    if (y == 0 || std::isinf(y) || exactProduct(y, y, x)) return between(y, y);
    return between(outward(y, false), outward(y, true));
}

// f of a range, for a rising function f of one double.
template <class F>
Range rising(const Range& a, F f) {
    Range out = a;
    out.lo = f(a.lo).lo;
    out.hi = f(a.hi).hi;
    return std::isnan(out.lo) || std::isnan(out.hi) ? anything(a) : out;
}

// The part of a range where a function is real. If all of it is outside, the function is
// complex there.
Range within(Range a, double least, double most) {
    if (a.state != State::Real) return anything(a);
    if (a.hi < least || a.lo > most) a.state = State::Complex;
    else if (a.lo < least || a.hi > most) a.state = State::Unknown;
    if (a.state != State::Real) return anything(a);
    return a;
}

// sin(pi*v), exact where it is 0, 1 or -1.
Range sineOfTurns(const Range& v) {
    Range out = anything(v);
    out.lo = -1;
    out.hi = 1;
    // Between larger numbers a double has no place for halves.
    if (std::fabs(v.lo) > 1e12 || std::fabs(v.hi) > 1e12 || v.hi - v.lo >= 2) return out;
    const auto at = [](double x, bool upward) {
        const double part = std::remainder(x, 2.0);   // exact, from -1 to 1
        if (part == 0 || std::fabs(part) == 1) return 0.0;
        if (std::fabs(part) == 0.5) return part * 2;
        // Measured from the nearest place where it is 0, for the error of pi.
        const double near = std::fabs(part) <= 0.5 ? part : (part > 0 ? 1 : -1) - part;
        const Range sine = sineOf(multiply(piRange(), between(near, near)));
        return std::clamp(upward ? sine.hi : sine.lo, -1.0, 1.0);
    };
    const auto has = [&](double place) { return place + 2 * std::ceil((v.lo - place) / 2) <= v.hi; };
    if (!has(-0.5)) {
        const double left = at(v.lo, false), right = at(v.hi, false);
        out.lo = std::min(left, right);
        out.loOpen = (left > out.lo || v.loOpen) && (right > out.lo || v.hiOpen);
    }
    if (!has(0.5)) {
        const double left = at(v.lo, true), right = at(v.hi, true);
        out.hi = std::max(left, right);
        out.hiOpen = (left < out.hi || v.loOpen) && (right < out.hi || v.hiOpen);
    }
    return out;
}

Range absolute(const Range& a) {
    if (a.lo >= 0) return a;
    if (a.hi <= 0) return negated(a);
    Range out = anything(a);
    out.lo = 0;
    out.hi = std::max(-a.lo, a.hi);
    return out;
}
// n above 0. The base is not below 0.
Range raised(const Range& base, double n) {
    const bool whole = n == std::floor(n) && n < 1e9;
    return rising(base, [&](double x) {
        if (x == 0 || x == 1 || std::isinf(x)) return between(x, x);
        if (!whole) {
            // n itself can be a rounded fraction.
            const Range power = multiply(lnOf(x), between(outward(n, false), outward(n, true)));
            return between(expOf(power.lo).lo, expOf(power.hi).hi);
        }
        Range out = between(1, 1), square = between(x, x);
        for (unsigned long left = (unsigned long)n; left; left >>= 1) {
            if (left & 1) out = multiply(out, square);
            if (left > 1) square = multiply(square, square);
        }
        return out;
    });
}

// ── The function ────────────────────────────────────────────────────────

enum class Op : uint8_t {
    Constant, Part, Free, Unknown, Add, Multiply, Negate, Inverse, Power, Root, OddRoot, Exp, Ln, Sqrt,
    Sin, Cos, SinTurns, CosTurns, Asin, Acos, Atan, Sinh, Cosh, Tanh, Asinh, Acosh, Atanh,
    Abs, Sign, Floor, Ceil, Round, Min, Max,
    Real,  // real for each real number, and nothing more is known
    Both   // two forms of the same value
};

class Function {
public:
    // place: the variable, written with the part, which goes from 0 to 1.
    Function(const giac::gen& function, const giac::gen& variable, const giac::gen& place, const giac::gen& part,
             giac::context* ctx)
        : _variable(variable), _place(place), _part(part), _ctx(ctx) {
        compile(function, 0);
    }

    Range over(double from, double to) {
        for (auto& n : _nodes)
            if (n.op == Op::Part) {
                n.range.lo = from;
                n.range.hi = to;
                n.range.loOpen = from == 0;
                n.range.hiOpen = to == 1;
            } else if (n.op != Op::Constant) n.range = value(n);
        return _nodes.back().range;
    }

private:
    // The parts of a node stand before it.
    struct Node {
        Op op;
        std::vector<int> parts;
        double exponent;
        Range range;
    };

    int node(Op op, std::vector<int> parts = {}, double exponent = 0) {
        _nodes.push_back({op, std::move(parts), exponent, {}});
        return int(_nodes.size()) - 1;
    }
    int constant(double lo, double hi) {
        if (std::isnan(lo) || std::isnan(hi)) return node(Op::Unknown);
        const int out = node(Op::Constant);
        _nodes.back().range.lo = lo;
        _nodes.back().range.hi = hi;
        return out;
    }
    int unreal(State state) {
        const int out = node(Op::Constant);
        _nodes.back().range.state = state;
        return out;
    }
    int product(int a, int b) { return node(Op::Multiply, {a, b}); }

    giac::gen evaluated(const giac::gen& g) const {
        return giac::eval(giac::subst(g, _variable, _place, false, _ctx), giac::eval_level(_ctx), _ctx);
    }
    static bool has(const giac::gen& g, const giac::gen& name) {
        const giac::vecteur names = giac::lidnt(g);
        return std::find(names.begin(), names.end(), name) != names.end();
    }
    // A denominator that is one number for the whole interval is no pole of the function.
    int inverted(int of, const giac::gen& g) {
        const int out = node(Op::Inverse, {of});
        _nodes[out].exponent = has(g, _part) || has(g, _variable) ? 1 : 0;
        return out;
    }

    // The degree of a rational function of the part, or -1 for anything that Giac should not
    // bring into another form here: that can take very long.
    int degree(const giac::gen& g, int depth = 0) const {
        if (depth > kMaxDepth) return -1;
        if (g == _part) return 1;
        if (g.type != giac::_SYMB) return g.type == giac::_VECT ? -1 : 0;
        const auto& function = g._SYMBptr->sommet;
        const giac::gen& a = g._SYMBptr->feuille;
        if (function == giac::at_neg || function == giac::at_inv) return degree(a, depth + 1);
        const bool list = a.type == giac::_VECT && !a._VECTptr->empty();
        if (list && function == giac::at_pow && a._VECTptr->back().type == giac::_INT_) {
            const int base = degree(a._VECTptr->front(), depth + 1), n = std::abs(a._VECTptr->back().val);
            return base <= 0 ? base : n <= kMaxDegree / base ? base * n : -1;
        }
        if (list && (function == giac::at_plus || function == giac::at_prod || function == giac::at_division ||
                     function == giac::at_binary_minus)) {
            int out = 0;
            for (const auto& child : *a._VECTptr) {
                const int one = degree(child, depth + 1);
                if (one < 0 || (out += one) > kMaxDegree) return -1;
            }
            return out;
        }
        return has(g, _part) || nestedRoots(g) > 1 ? -1 : 0;
    }

    // The argument of a function that is real only on one side of a number. The factors
    // show where it only touches that number: x^2-2*x+1 is (x-1)^2.
    int limited(const giac::gen& a, int depth) {
        const int plain = compile(a, depth + 1);
        try {
            const giac::gen written = evaluated(a);
            const int size = degree(written);
            if (size < 0) return plain;
            const giac::gen normal = giac::ratnormal(written, _ctx);
            const giac::gen factors = size ? giac::_factor(normal, _ctx) : normal;   // x-x is 0
            if (giac::is_undef(factors)) return plain;
            const int second = compile(factors, depth + 1);
            return node(Op::Both, {plain, second});
        } catch (const std::bad_alloc&) {
            throw;
        } catch (...) {
            return plain;
        }
    }

    int compile(const giac::gen& g, int depth) {
        if (depth > kMaxDepth || _nodes.size() > kMaxNodes) return node(Op::Unknown);
        const auto inside = [&](const giac::gen& child) { return compile(child, depth + 1); };
        switch (g.type) {
            case giac::_INT_: return constant(g.val, g.val);
            case giac::_DOUBLE_: return constant(g._DOUBLE_val, g._DOUBLE_val);
            case giac::_ZINT: {
                const giac::gen v = giac::evalf_double(g, 1, _ctx);
                if (v.type != giac::_DOUBLE_) return node(Op::Unknown);
                return constant(outward(v._DOUBLE_val, false, 2), outward(v._DOUBLE_val, true, 2));
            }
            case giac::_FRAC: {
                const int top = inside(g._FRACptr->num), bottom = inside(g._FRACptr->den);
                return product(top, inverted(bottom, g._FRACptr->den));
            }
            case giac::_CPLX: return unreal(State::Complex);
            case giac::_IDNT:
                if (g == _part) return node(Op::Part);
                if (g == _variable) return inside(_place);
                if (g == giac::cst_pi) return constant(kPi, outward(kPi, true));
                if (giac::is_undef(g) || giac::is_inf(g)) return node(Op::Unknown);
                if (const giac::gen value = evaluated(g); value != g) return inside(value);
                return node(Op::Free);   // any real number
            case giac::_SYMB: break;
            default: return node(Op::Unknown);
        }
        const auto& function = g._SYMBptr->sommet;
        const giac::gen& a = g._SYMBptr->feuille;
        const auto is = [&](const auto&... names) { return ((function == names) || ...); };

        if (a.type == giac::_VECT) {
            const giac::vecteur& of = *a._VECTptr;
            if (is(giac::at_plus, giac::at_prod, giac::at_min, giac::at_max) && !of.empty()) {
                std::vector<int> parts;
                for (const auto& child : of) parts.push_back(inside(child));
                return node(is(giac::at_plus)   ? Op::Add
                            : is(giac::at_prod) ? Op::Multiply
                            : is(giac::at_min)  ? Op::Min : Op::Max, std::move(parts));
            }
            if (of.size() != 2) return other(g, depth);
            const giac::gen &x = of.front(), &y = of.back();
            if (is(giac::at_pow)) return power(x, y, depth);
            // NTHROOT(n, x) is what Giac makes of surd(x, n).
            if (is(giac::at_surd) || is(giac::at_NTHROOT)) {
                const giac::gen& radicand = is(giac::at_surd) ? x : y;
                const giac::gen& order = is(giac::at_surd) ? y : x;
                // Giac writes 1/surd(x, 3) as surd(x, -3).
                if (order.type == giac::_INT_ && order.val != 0) {
                    const int n = std::abs(order.val);
                    const int root = n % 2 ? node(Op::OddRoot, {inside(radicand)}, 1.0 / n)
                                           : node(Op::Root, {limited(radicand, depth)}, 1.0 / n);
                    return order.val > 0 ? root : inverted(root, radicand);
                }
            }
            if (is(giac::at_binary_minus, giac::at_division)) {
                const int left = inside(x), right = inside(y);
                return is(giac::at_division) ? product(left, inverted(right, y))
                                             : node(Op::Add, {left, node(Op::Negate, {right})});
            }
            return other(g, depth);
        }
        if (is(giac::at_sin, giac::at_cos, giac::at_tan)) {
            // In half turns the places where the function is 0 are whole numbers.
            const giac::gen written = evaluated(a);
            const bool rational = degree(written) >= 0;
            const giac::gen turns = rational ? giac::ratnormal(written / giac::cst_pi, _ctx) : written;
            const bool exact = rational && !has(turns, giac::cst_pi);
            const int angle = inside(exact ? turns : a);
            const Op sine = exact ? Op::SinTurns : Op::Sin, cosine = exact ? Op::CosTurns : Op::Cos;
            if (!is(giac::at_tan)) return node(is(giac::at_sin) ? sine : cosine, {angle});
            const int top = node(sine, {angle});
            return product(top, inverted(node(cosine, {angle}), a));
        }
        if (is(giac::at_inv)) return inverted(inside(a), a);
        if (is(giac::at_log10)) return product(node(Op::Ln, {limited(a, depth)}), constant(0.43, 0.44));
        const auto real = [&] {
            return is(giac::at_plus)    ? Op::Add
                   : is(giac::at_neg)   ? Op::Negate
                   : is(giac::at_exp)   ? Op::Exp
                   : is(giac::at_atan)  ? Op::Atan
                   : is(giac::at_sinh)  ? Op::Sinh
                   : is(giac::at_cosh)  ? Op::Cosh
                   : is(giac::at_tanh)  ? Op::Tanh
                   : is(giac::at_asinh) ? Op::Asinh
                   : is(giac::at_abs)   ? Op::Abs
                   : is(giac::at_sign)  ? Op::Sign
                   : is(giac::at_floor) ? Op::Floor
                   : is(giac::at_ceil)  ? Op::Ceil
                   : is(giac::at_round) ? Op::Round
                   : is(giac::at_erf) || is(giac::at_erfi) ? Op::Real
                                        : Op::Unknown;
        }();
        if (real != Op::Unknown) return node(real, {inside(a)});
        const auto partly = is(giac::at_sqrt)    ? Op::Sqrt
                            : is(giac::at_ln)    ? Op::Ln
                            : is(giac::at_asin)  ? Op::Asin
                            : is(giac::at_acos)  ? Op::Acos
                            : is(giac::at_acosh) ? Op::Acosh
                            : is(giac::at_atanh) ? Op::Atanh
                                                 : Op::Unknown;
        return partly == Op::Unknown ? other(g, depth) : node(partly, {limited(a, depth)});
    }

    // Giac may write a function that is not known here with others, such as sec with cos.
    int other(const giac::gen& g, int depth) {
        const giac::gen value = evaluated(g);
        return value == g ? node(Op::Unknown) : compile(value, depth + 1);
    }

    // Giac takes the complex value of a root of a negative number. surd() is the real one.
    int power(const giac::gen& base, const giac::gen& written, int depth) {
        giac::gen exponent = evaluated(written);
        if (exponent.type == giac::_DOUBLE_ && std::fabs(exponent._DOUBLE_val) < 1e9 &&
            exponent._DOUBLE_val == std::floor(exponent._DOUBLE_val))
            exponent = int(exponent._DOUBLE_val);
        if (exponent.type == giac::_INT_ && exponent.val) {
            const int out = node(Op::Power, {compile(base, depth + 1)}, std::fabs(double(exponent.val)));
            return exponent.val > 0 ? out : inverted(out, base);
        }
        if (exponent.type == giac::_FRAC && exponent._FRACptr->num.type == giac::_INT_ &&
            exponent._FRACptr->den.type == giac::_INT_) {
            const double n = double(exponent._FRACptr->num.val) / exponent._FRACptr->den.val;
            // Rounding the exponent does not change where the root is real.
            const int out = node(n == 0.5 || n == -0.5 ? Op::Sqrt : Op::Root, {limited(base, depth)}, std::fabs(n));
            return n > 0 ? out : inverted(out, base);
        }
        const int logarithm = node(Op::Ln, {limited(base, depth)});
        return node(Op::Exp, {product(compile(exponent, depth + 1), logarithm)});
    }

    Range value(const Node& n) const {
        if (n.op == Op::Free) return {};
        if (n.op == Op::Unknown) {
            Range out;
            out.state = State::Unknown;
            return out;
        }
        const Range& a = _nodes[n.parts[0]].range;
        const auto fold = [&](auto join) {
            Range out = a;
            for (size_t i = 1; i < n.parts.size(); ++i) out = join(out, _nodes[n.parts[i]].range);
            return out;
        };
        const auto steps = [&](double (*f)(double)) {
            Range out = anything(a);
            out.lo = f(a.lo);
            out.hi = f(a.hi);
            return out;
        };
        Range half;
        half.lo = half.hi = 0.5;
        const auto turns = [&] {
            return multiply(a, inverse(piRange()));
        };
        switch (n.op) {
            case Op::Add: return fold(add);
            case Op::Multiply: return fold(multiply);
            case Op::Min:
                return fold([](const Range& x, const Range& y) {
                    Range out = joined(x, y);
                    out.lo = std::min(x.lo, y.lo);
                    out.hi = std::min(x.hi, y.hi);
                    return out;
                });
            case Op::Max:
                return fold([](const Range& x, const Range& y) {
                    Range out = joined(x, y);
                    out.lo = std::max(x.lo, y.lo);
                    out.hi = std::max(x.hi, y.hi);
                    return out;
                });
            case Op::Both: {
                // Either form is right, so both hold.
                const Range& b = _nodes[n.parts[1]].range;
                if (a.state != State::Real || b.state != State::Real) return a.state == State::Real ? a : b;
                if (std::max(a.lo, b.lo) > std::min(a.hi, b.hi)) return a;
                Range out = anything(a);
                out.lo = std::max(a.lo, b.lo);
                out.hi = std::min(a.hi, b.hi);
                out.loOpen = (a.lo == out.lo && a.loOpen) || (b.lo == out.lo && b.loOpen);
                out.hiOpen = (a.hi == out.hi && a.hiOpen) || (b.hi == out.hi && b.hiOpen);
                return out;
            }
            case Op::Negate: return negated(a);
            case Op::Inverse: {
                Range out = inverse(a);
                if (n.exponent == 0) out.pole = a.pole;
                return out;
            }
            case Op::Power: {
                if (std::fmod(n.exponent, 2) == 0 || a.lo >= 0) return raised(absolute(a), n.exponent);
                if (a.hi <= 0) return negated(raised(negated(a), n.exponent));
                return ofBothSigns(a, n.exponent);
            }
            case Op::OddRoot:
                return a.lo >= 0   ? raised(a, n.exponent)
                       : a.hi <= 0 ? negated(raised(negated(a), n.exponent))
                                   : ofBothSigns(a, n.exponent);
            case Op::Root: {
                const Range base = within(a, 0, kInf);
                return base.state == State::Real ? raised(base, n.exponent) : base;
            }
            case Op::Sqrt: {
                const Range x = within(a, 0, kInf);
                if (x.state != State::Real) return x;
                return rising(x, sqrtOf);
            }
            case Op::Ln: {
                const Range x = within(a, 0, kInf);
                return x.state == State::Real ? rising(x, lnOf) : x;
            }
            case Op::Exp: {
                Range out = rising(a, expOf);
                out.loOpen = out.loOpen || out.lo == 0;   // it is never 0
                return out;
            }
            case Op::Sin: return sineOfTurns(turns());
            case Op::Cos: return sineOfTurns(add(turns(), half));
            case Op::SinTurns: return sineOfTurns(a);
            case Op::CosTurns: return sineOfTurns(add(a, half));
            case Op::Asin: case Op::Acos: {
                const Range x = within(a, -1, 1);
                if (x.state != State::Real) return x;
                if (n.op == Op::Asin) return rising(x, asinOf);
                return rising(negated(x), [](double v) { return acosOf(-v); });
            }
            case Op::Atan: return rising(a, atanOf);
            case Op::Sinh: return rising(a, sinhOf);
            case Op::Cosh: return rising(absolute(a), coshOf);
            case Op::Tanh: return rising(a, tanhOf);
            case Op::Asinh: return rising(a, asinhOf);
            case Op::Acosh: {
                const Range x = within(a, 1, kInf);
                return x.state == State::Real ? rising(x, acoshOf) : x;
            }
            case Op::Atanh: {
                const Range x = within(a, -1, 1);
                return x.state == State::Real ? rising(x, atanhOf) : x;
            }
            case Op::Abs: return absolute(a);
            case Op::Sign: return steps([](double v) { return double((v > 0) - (v < 0)); });
            case Op::Floor: return steps([](double v) { return std::floor(v); });
            case Op::Ceil: return steps([](double v) { return std::ceil(v); });
            case Op::Round: {
                Range one;
                one.lo = -1;
                one.hi = 1;
                return add(a, one);
            }
            default: return anything(a);
        }
    }
    static Range ofBothSigns(const Range& a, double n) {
        Range below = anything(a), above = anything(a);
        below.lo = 0;
        below.hi = -a.lo;
        above.lo = 0;
        above.hi = a.hi;
        Range out = anything(a);
        out.lo = -raised(below, n).hi;
        out.hi = raised(above, n).hi;
        return out;
    }

    const giac::gen _variable, _place, _part;
    giac::context* _ctx;
    std::vector<Node> _nodes;
};

// place: the variable, written with the part. poles: set to true if there can be one.
RealDomainCheck over(const giac::gen& function, const giac::gen& variable, const giac::gen& place,
                     const giac::gen& part, bool& poles, giac::context* ctx) {
    Function ranges(function, variable, place, part, ctx);
    // The widest piece first: a wide part where the function is complex is found before
    // the places that decide nothing are cut into small pieces.
    std::deque<std::pair<double, double>> open{{0.0, 1.0}};
    bool proven = true;
    int values = 50;
    for (int looks = 0; !open.empty(); ++looks) {
        if (looks > kMaxLooks) return RealDomainCheck::Unknown;
        const auto [from, to] = open.front();
        open.pop_front();
        const Range range = ranges.over(from, to);
        if (range.state == State::Real && !range.pole) continue;
        const double middle = from + (to - from) / 2;
        // Some part of the function is complex on this whole piece. The function can still
        // be real, such as sqrt(x)*sqrt(x-2) below 0, so its own value decides.
        if (range.state == State::Complex) {
            if (values-- == 0) return RealDomainCheck::Unknown;
            const giac::gen x = giac::evalf_double(giac::subst(place, part, giac::gen(middle), false, ctx), 1, ctx);
            if (x.type == giac::_DOUBLE_ && complexAt(function, variable, x._DOUBLE_val, ctx))
                return RealDomainCheck::Complex;
        }
        if (to - from < kShortest) {
            if (range.state == State::Real) poles = true;
            else proven = false;
            continue;
        }
        open.push_back({from, middle});
        open.push_back({middle, to});
    }
    return proven ? RealDomainCheck::Real : RealDomainCheck::Unknown;
}

}  // namespace realdomain

// function: as it was written, because evaluation makes x of (x^3)^(1/3), which is complex
// below 0. Its angles are in radians, which has to be the mode of Giac too. A free name in
// it is any real number. poles: true if a denominator can be 0 inside the interval.
RealDomainCheck checkRealDomain(const giac::gen& function, const giac::gen& variable, const giac::gen& lower,
                                const giac::gen& upper, bool& poles, giac::context* ctx) {
    poles = false;
    const giac::gen part(giac::identificateur(" numos_part"));
    const auto over = [&](const giac::gen& place) {
        return realdomain::over(function, variable, place, part, poles, ctx);
    };
    const auto finite = [&](const giac::gen& g) {
        const giac::gen number = giac::evalf_double(g, 1, ctx);
        return number.type == giac::_DOUBLE_ && std::isfinite(number._DOUBLE_val);
    };
    giac::gen from = lower, to = upper;
    if (from == giac::plus_inf || to == giac::minus_inf) std::swap(from, to);
    const bool fromFinite = finite(from), toFinite = finite(to);
    const giac::gen beyond = part / (giac::gen(1) - part);   // from 0 to infinity
    if (fromFinite && toFinite) return over(from + part * (to - from));
    if (fromFinite && to == giac::plus_inf) return over(from + beyond);
    if (from == giac::minus_inf && toFinite) return over(to - beyond);
    if (from == giac::minus_inf && to == giac::plus_inf) {
        const auto right = over(beyond);
        // 0, where the two halves meet, is inside the interval.
        return right == RealDomainCheck::Complex ? right : realdomain::worse(right, over(-beyond));
    }
    return RealDomainCheck::Unknown;   // a bound with a parameter
}

// Is 0 a root of the function, and the only one from -reach to reach? Proven, not from
// values: f and its first derivatives are exactly 0 there, up to one that does not change
// its sign in the whole interval. false: not proven.
bool onlyRootIsZero(const giac::gen& function, const giac::gen& variable, double reach, giac::context* ctx) {
    constexpr int kMostDerivatives = 4;
    const giac::gen part(giac::identificateur(" numos_part"));
    const giac::gen place = giac::gen(reach) * (giac::gen(2) * part - giac::gen(1));
    giac::gen f = function;
    for (int i = 0; i <= kMostDerivatives; ++i) {
        int budget = kCalculusInputNodeBudget;
        if (giac::is_undef(f) || !smooth(f, 0, budget)) return false;
        if (i > 0) {
            const auto range = realdomain::Function(f, variable, place, part, ctx).over(0, 1);
            if (range.state != RealDomainCheck::Real || range.pole) return false;
            if (range.lo > 0 || range.hi < 0) return true;
            // It may touch 0, as cos(x)-1 does, but not be 0 all along.
            if ((range.lo == 0 || range.hi == 0) && !giac::is_zero(giac::ratnormal(f, ctx), ctx)) return true;
        }
        const giac::gen atZero = giac::eval(giac::subst(f, variable, giac::gen(0), false, ctx),
                                            giac::eval_level(ctx), ctx);
        if (!giac::is_exactly_zero(giac::ratnormal(atZero, ctx))) return false;
        f = giac::eval(giac::derive(f, variable, ctx), giac::eval_level(ctx), ctx);
    }
    return false;
}

// All roots from -reach to reach, proven. In doubles 1+10^-20 is 1, so f(0), f'(0) and f''(0)
// are taken exactly, and the third derivative by its bounds: f = c0+c1*x+c2*x^2/2+c3*x^3/6.
// false: not proven, or no root there.
bool rootsBesideZero(const giac::gen& function, const giac::gen& variable, double reach,
                     std::vector<double>& roots, giac::context* ctx) {
    giac::gen exact[3];
    double c[3];
    giac::gen f = function;
    for (int i = 0; i < 4; ++i) {
        int budget = kCalculusInputNodeBudget;
        if (giac::is_undef(f) || !smooth(f, 0, budget)) return false;
        if (i == 3) break;
        exact[i] = giac::ratnormal(giac::eval(giac::subst(f, variable, giac::gen(0), false, ctx),
                                              giac::eval_level(ctx), ctx), ctx);
        const giac::gen number = giac::evalf_double(exact[i], 1, ctx);
        if (giac::has_num_coeff(exact[i]) || number.type != giac::_DOUBLE_ || !std::isfinite(number._DOUBLE_val)) return false;
        c[i] = number._DOUBLE_val;
        f = giac::eval(giac::derive(f, variable, ctx), giac::eval_level(ctx), ctx);
    }
    const giac::gen part(giac::identificateur(" numos_part"));
    const auto third = realdomain::Function(f, variable, giac::gen(reach) * (giac::gen(2) * part - giac::gen(1)),
                                            part, ctx).over(0, 1);
    if (third.state != RealDomainCheck::Real || third.pole || !std::isfinite(third.lo) || !std::isfinite(third.hi)) return false;
    const double middle = third.lo / 2 + third.hi / 2, width = (third.hi - third.lo) * 0.51;

    // The roots of the first three terms.
    double t[2];
    int count = 0;
    const giac::gen discriminant = giac::ratnormal(exact[1] * exact[1] - giac::gen(2) * exact[0] * exact[2], ctx);
    const giac::gen d = giac::evalf_double(discriminant, 1, ctx);
    if (d.type != giac::_DOUBLE_ || !(d._DOUBLE_val > 0)) return false;
    if (c[2] == 0) {
        t[count++] = -c[0] / c[1];
    } else {
        const double sum = -(c[1] + std::copysign(std::sqrt(d._DOUBLE_val), c[1]));
        t[count++] = sum / c[2];
        t[count++] = 2 * c[0] / sum;
    }
    const auto value = [&](double x) {
        double out = c[2] == 0 ? c[1] : c[2] / 2;
        for (int i = 0; i < count; ++i) out *= x - t[i];
        return out + middle * x * x * x / 6;
    };
    const auto error = [&](double x) {
        return width * std::fabs(x * x * x) / 6 + 1e-14 * (std::fabs(value(x)) + std::fabs(middle * x * x * x));
    };
    const auto sign = [&](double x) { return std::fabs(value(x)) <= 2 * error(x) ? 0 : value(x) > 0 ? 1 : -1; };

    for (int i = 0; i < count; ++i) {
        if (std::fabs(t[i]) > 2 * reach) continue;
        if (std::fabs(t[i]) > reach / 2) return false;   // in or out: not clear
        double x = t[i];
        if (!giac::is_exactly_zero(exact[0]) || x != 0) {
            for (int k = 0; k < 4; ++k) {
                const double slope = c[1] + c[2] * x + middle * x * x / 2;
                if (slope != 0) x -= value(x) / slope;
            }
            // The function changes its sign beside it.
            const double near = 1e-11 * std::fabs(x);
            if (!std::isfinite(x) || near == 0 || sign(x - near) * sign(x + near) >= 0) return false;
        }
        roots.push_back(x);
    }
    // Not more of them: f' has one sign, or f'' has one and there are two, or one between
    // two ends with different signs.
    const double most = std::max(std::fabs(third.lo), std::fabs(third.hi)) * reach;
    const bool oneAtMost = std::fabs(c[1]) > 1.01 * (std::fabs(c[2]) + most) * reach;
    const bool twoAtMost = std::fabs(c[2]) > 1.01 * most;
    if (roots.size() == 1) return oneAtMost || (twoAtMost && sign(-reach) * sign(reach) < 0);
    return roots.size() == 2 && twoAtMost;
}
