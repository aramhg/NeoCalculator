// SPDX-License-Identifier: GPL-3.0-or-later
// Odd roots of negative numbers in real mode. Part of GiacEngine.cpp.
//
// Among real numbers b^(p/q), p/q in lowest terms and q odd, is surd(b,q)^p for every b.
// Giac takes the principal, complex, value of a power. So in real mode each such power is
// written with surd() as it is read, and what comes back is written as a power again, which
// reads the same. Complex mode is not touched.
//
// The exponent counts only when it is an exact fraction: 0.2 read as a double is a rounded
// number, with no denominator, and stays a principal power.

constexpr int kRootDepth = 4 * enginecontract::kMaxTreeDepth;

// The value of an exponent made of whole numbers: 1/3, -2/6, 2/10^1. names: a name can have
// a stored value.
bool exactRational(const giac::gen& g, bool names, giac::context* ctx, giac::gen& out, int depth = 0) {
    if (depth > 16) return false;
    const auto whole = [](const giac::gen& n) { return n.type == giac::_INT_ || n.type == giac::_ZINT; };
    if (whole(g) || (g.type == giac::_FRAC && whole(g._FRACptr->num) && whole(g._FRACptr->den))) {
        out = g;
        return true;
    }
    if (g.type == giac::_IDNT) {
        if (!names || g == giac::cst_pi) return false;
        const giac::gen value = giac::eval(g, 1, ctx);
        return value != g && exactRational(value, false, ctx, out, depth + 1);
    }
    if (g.type != giac::_SYMB) return false;
    const auto& function = g._SYMBptr->sommet;
    const giac::gen& inner = g._SYMBptr->feuille;
    const auto part = [&](const giac::gen& child, giac::gen& value) {
        return exactRational(child, names, ctx, value, depth + 1);
    };
    giac::gen a, b;
    if (function == giac::at_neg) {
        if (!part(inner, a)) return false;
        out = -a;
        return true;
    }
    if (function == giac::at_inv) {
        if (!part(inner, a) || giac::is_zero(a)) return false;
        out = giac::inv(a, ctx);
        return true;
    }
    if (inner.type != giac::_VECT) return false;
    const giac::vecteur& list = *inner._VECTptr;
    if (function == giac::at_plus || function == giac::at_prod) {
        out = function == giac::at_plus ? 0 : 1;
        for (const auto& child : list) {
            if (!part(child, a)) return false;
            out = function == giac::at_plus ? out + a : out * a;
        }
        return true;
    }
    if (list.size() != 2 || !part(list[0], a) || !part(list[1], b)) return false;
    if (function == giac::at_binary_minus) out = a - b;
    else if (function == giac::at_division && !giac::is_zero(b)) out = a * giac::inv(b, ctx);
    // 10^n of a decimal
    else if (function == giac::at_pow && a.type == giac::_INT_ && b.type == giac::_INT_ && b.val >= 0 && b.val <= 64)
        out = giac::pow(a, b.val);
    else return false;
    return true;
}

// Whether a power of it needs no rewriting: it is not negative whatever its names are.
bool neverNegative(const giac::gen& g, int depth = 0) {
    if (depth > 16) return false;
    if (g.type == giac::_INT_) return g.val >= 0;
    if (g.type == giac::_ZINT) return giac::is_positive(g, giac::context0);
    if (g.type == giac::_FRAC) return neverNegative(g._FRACptr->num, depth + 1) && neverNegative(g._FRACptr->den, depth + 1);
    if (g == giac::cst_pi) return true;
    if (g.type != giac::_SYMB) return false;
    const auto& function = g._SYMBptr->sommet;
    const giac::gen& inner = g._SYMBptr->feuille;
    if (function == giac::at_sqrt || function == giac::at_abs || function == giac::at_exp) return !giac::has_i(inner);
    if (function == giac::at_inv) return neverNegative(inner, depth + 1);
    if (inner.type != giac::_VECT) return false;
    const giac::vecteur& list = *inner._VECTptr;
    if (function == giac::at_pow && list.size() == 2) {
        if (neverNegative(list[0], depth + 1)) return true;
        giac::gen exponent;
        if (giac::has_i(list[0]) || !exactRational(list[1], false, nullptr, exponent)) return false;
        // An even power, and a principal root of an even order: it has a value only from 0 up.
        if (exponent.type == giac::_INT_) return exponent.val % 2 == 0;
        return exponent.type == giac::_FRAC && exponent._FRACptr->den.type == giac::_INT_ &&
               exponent._FRACptr->den.val % 2 == 0;
    }
    if (function != giac::at_plus && function != giac::at_prod && function != giac::at_division) return false;
    return std::all_of(list.begin(), list.end(), [&](const giac::gen& child) { return neverNegative(child, depth + 1); });
}

// surd(base, q)^p for q > 1 odd. A root of such a root is one root: the solver of Giac
// loses roots of two inside each other.
giac::gen rootPower(giac::gen base, int p, int q) {
    int times = 1;
    giac::gen inside = base;
    if (base.is_symb_of_sommet(giac::at_pow)) {
        const giac::vecteur& of = *base._SYMBptr->feuille._VECTptr;
        if (of.size() == 2 && of[1].type == giac::_INT_ && of[1].val > 0) {
            inside = of[0];
            times = of[1].val;
        }
    }
    if (inside.is_symb_of_sommet(giac::at_surd)) {
        const giac::vecteur& of = *inside._SYMBptr->feuille._VECTptr;
        if (of[1].type == giac::_INT_ && of[1].val > 1 && of[1].val % 2 && of[1].val <= 1000 / q && std::abs(p) <= 1000 / times) {
            base = of[0];
            q *= of[1].val;
            p *= times;
        }
    }
    giac::gen root = giac::symbolic(giac::at_surd, giac::makesequence(base, q));
    if (std::abs(p) != 1) root = giac::symbolic(giac::at_pow, giac::makesequence(root, std::abs(p)));
    return p < 0 ? giac::gen(giac::symbolic(giac::at_inv, root)) : root;
}

// names as in exactRational().
giac::gen realRoots(const giac::gen& g, bool names, giac::context* ctx, int depth = 0) {
    if (depth > kRootDepth) return g;
    if (g.type == giac::_VECT) {
        giac::vecteur children(*g._VECTptr);
        bool changed = false;
        for (auto& child : children) {
            const giac::gen out = realRoots(child, names, ctx, depth + 1);
            changed = changed || out != child;
            child = out;
        }
        return changed ? giac::gen(children, g.subtype) : g;
    }
    if (g.type != giac::_SYMB) return g;
    const giac::gen inner = realRoots(g._SYMBptr->feuille, names, ctx, depth + 1);
    if (g._SYMBptr->sommet == giac::at_pow && inner.type == giac::_VECT && inner._VECTptr->size() == 2) {
        const giac::gen base = inner._VECTptr->front(), written = inner._VECTptr->back();
        giac::gen exponent;
        if (written.type != giac::_INT_ && !neverNegative(base) && !giac::has_i(base) &&
            exactRational(written, names, ctx, exponent) && exponent.type == giac::_FRAC &&
            exponent._FRACptr->den.type == giac::_INT_ && exponent._FRACptr->den.val % 2 != 0 &&
            exponent._FRACptr->num.type == giac::_INT_) {
            const int q = std::abs(exponent._FRACptr->den.val);
            const int p = exponent._FRACptr->num.val * (exponent._FRACptr->den.val < 0 ? -1 : 1);
            if (q > 1) return rootPower(base, p, q);
        }
    }
    // (x^(1/3))^3 is x, which Giac sees of its own power and not of surd().
    if (g._SYMBptr->sommet == giac::at_pow && inner.type == giac::_VECT && inner._VECTptr->size() == 2) {
        const giac::gen &root = inner._VECTptr->front(), &times = inner._VECTptr->back();
        if (times.type == giac::_INT_ && root.is_symb_of_sommet(giac::at_surd)) {
            const giac::vecteur& of = *root._SYMBptr->feuille._VECTptr;
            if (of[1].type == giac::_INT_ && of[1].val > 1 && of[1].val % 2 && times.val % of[1].val == 0) {
                const int n = times.val / of[1].val;
                return n == 1 ? of[0] : giac::gen(giac::symbolic(giac::at_pow, giac::makesequence(of[0], n)));
            }
        }
    }
    if (inner == g._SYMBptr->feuille) return g;
    giac::gen out = giac::symbolic(g._SYMBptr->sommet, inner);
    out.subtype = g.subtype;
    return out;
}

// y^c for y < 0, written with -y.
giac::gen principalPower(const giac::gen& negative, const giac::gen& exponent) {
    const giac::gen phase = giac::symbolic(giac::at_exp, giac::cst_i * giac::cst_pi * exponent);
    const giac::gen root = giac::symbolic(giac::at_pow, giac::makesequence(-negative, exponent));
    return giac::symbolic(giac::at_prod, giac::makesequence(root, phase));
}

// An even root of a negative constant is not real, but Giac joins two of them into an odd
// power, (y^(1/6))^2 to y^(1/3), which in what comes back reads as the real root. So it is
// written with its negated radicand, which Giac can join without harm:
// y^(p/q) = (-y)^(p/q)*e^(i*pi*p/q). Applied to what was typed, after realRoots().
giac::gen principalEvenRoots(const giac::gen& g, giac::context* ctx, int depth = 0) {
    if (depth > kRootDepth) return g;
    if (g.type == giac::_VECT) {
        giac::vecteur children(*g._VECTptr);
        bool changed = false;
        for (auto& child : children) {
            const giac::gen out = principalEvenRoots(child, ctx, depth + 1);
            changed = changed || out != child;
            child = out;
        }
        return changed ? giac::gen(children, g.subtype) : g;
    }
    if (g.type != giac::_SYMB) return g;
    const giac::gen inner = principalEvenRoots(g._SYMBptr->feuille, ctx, depth + 1);
    const auto& function = g._SYMBptr->sommet;
    // The value of a constant if it is a negative real number.
    const auto negative = [&](const giac::gen& constant, giac::gen& value) {
        if (neverNegative(constant)) return false;
        const giac::vecteur names = giac::lidnt(constant);
        if (!std::all_of(names.begin(), names.end(), [](const giac::gen& n) { return n == giac::cst_pi; })) return false;
        value = giac::eval(constant, giac::eval_level(ctx), ctx);
        const giac::gen number = giac::evalf_double(value, 1, ctx);
        // A rational number has its sign. Other values near 0 can be rounding.
        const bool rational = value.type == giac::_INT_ || value.type == giac::_ZINT || value.type == giac::_FRAC;
        return number.type == giac::_DOUBLE_ && number._DOUBLE_val < (rational ? 0 : -1e-9);
    };
    giac::gen base, exponent, value;
    // exp(ln(y)/3) Giac makes into y^(1/3) as well.
    giac::gen argument;
    if (function == giac::at_exp) argument = inner;
    // e^x
    else if (function == giac::at_pow && inner.type == giac::_VECT && inner._VECTptr->size() == 2 &&
             inner._VECTptr->front().is_symb_of_sommet(giac::at_exp) &&
             inner._VECTptr->front()._SYMBptr->feuille == 1)
        argument = inner._VECTptr->back();
    if (argument.type == giac::_SYMB) {
        giac::gen factor = 1;
        const giac::gen* log = nullptr;
        const auto take = [&](const giac::gen& part, bool divides, const auto& self, int level) -> bool {
            if (level > 8) return false;
            if (!divides && !log && part.is_symb_of_sommet(giac::at_ln)) {
                log = &part._SYMBptr->feuille;
                return true;
            }
            if (part.is_symb_of_sommet(giac::at_inv)) return self(part._SYMBptr->feuille, !divides, self, level + 1);
            if (part.is_symb_of_sommet(giac::at_division) && part._SYMBptr->feuille.type == giac::_VECT &&
                part._SYMBptr->feuille._VECTptr->size() == 2)
                return self(part._SYMBptr->feuille._VECTptr->front(), divides, self, level + 1) &&
                       self(part._SYMBptr->feuille._VECTptr->back(), !divides, self, level + 1);
            if (part.is_symb_of_sommet(giac::at_prod) && part._SYMBptr->feuille.type == giac::_VECT) {
                for (const auto& child : *part._SYMBptr->feuille._VECTptr)
                    if (!self(child, divides, self, level + 1)) return false;
                return true;
            }
            giac::gen number;
            if (!exactRational(part, false, ctx, number) || (divides && giac::is_zero(number))) return false;
            factor = factor * (divides ? giac::inv(number, ctx) : number);
            return true;
        };
        if (take(argument, false, take, 0) && log && factor.type == giac::_FRAC && negative(*log, value))
            return principalPower(value, factor);
    }
    if (function == giac::at_sqrt) {
        base = inner;
        exponent = giac::fraction(1, 2);
    } else if (inner.type == giac::_VECT && inner._VECTptr->size() == 2) {
        if (function == giac::at_pow) {
            base = inner._VECTptr->front();
            if (!exactRational(inner._VECTptr->back(), false, ctx, exponent)) exponent = 0;
        } else if ((function == giac::at_surd || function == giac::at_NTHROOT)) {
            const bool first = function == giac::at_surd;
            const giac::gen &order = first ? inner._VECTptr->back() : inner._VECTptr->front();
            base = first ? inner._VECTptr->front() : inner._VECTptr->back();
            if (order.type == giac::_INT_ && order.val != 0)
                exponent = giac::fraction(order.val < 0 ? -1 : 1, std::abs(order.val));
        }
    }
    if (exponent.type == giac::_FRAC && exponent._FRACptr->den.type == giac::_INT_ &&
        exponent._FRACptr->den.val % 2 == 0 && negative(base, value)) {
        return principalPower(value, exponent);
    }
    if (inner == g._SYMBptr->feuille) return g;
    giac::gen out = giac::symbolic(function, inner);
    out.subtype = g.subtype;
    return out;
}

// The number under a root written as surd(b,n), or as the NTHROOT(n,b) that Giac makes of it.
bool isSurd(const giac::gen& g, giac::gen& radicand, giac::gen& order) {
    if (g.type != giac::_SYMB) return false;
    const auto& function = g._SYMBptr->sommet;
    const giac::gen& inner = g._SYMBptr->feuille;
    if ((function != giac::at_surd && function != giac::at_NTHROOT) || inner.type != giac::_VECT ||
        inner._VECTptr->size() != 2)
        return false;
    const bool first = function == giac::at_surd;
    radicand = first ? inner._VECTptr->front() : inner._VECTptr->back();
    order = first ? inner._VECTptr->back() : inner._VECTptr->front();
    return true;
}

bool hasSurd(const giac::gen& g, int depth = 0) {
    if (depth > kRootDepth) return false;
    if (g.type == giac::_VECT)
        return std::any_of(g._VECTptr->begin(), g._VECTptr->end(),
                           [&](const giac::gen& child) { return hasSurd(child, depth + 1); });
    if (g.type != giac::_SYMB) return false;
    giac::gen radicand, order;
    return isSurd(g, radicand, order) || hasSurd(g._SYMBptr->feuille, depth + 1);
}

// A power of one radicand b, or 1: the root itself, b, their powers and products of those.
bool powerOfRadicand(const giac::gen& g, giac::gen& b, int depth = 0) {
    if (depth > kRootDepth) return false;
    if (g.type == giac::_INT_) return g.val == 1 || g.val == -1;
    giac::gen radicand, order;
    if (!isSurd(g, radicand, order)) {
        if (g.type == giac::_SYMB) {
            const auto& function = g._SYMBptr->sommet;
            const giac::gen& inner = g._SYMBptr->feuille;
            if (function == giac::at_neg || function == giac::at_inv) return powerOfRadicand(inner, b, depth + 1);
            if (inner.type != giac::_VECT) return false;
            if (function == giac::at_pow && inner._VECTptr->size() == 2)
                return inner._VECTptr->back().type == giac::_INT_ &&
                       powerOfRadicand(inner._VECTptr->front(), b, depth + 1);
            return function == giac::at_prod &&
                   std::all_of(inner._VECTptr->begin(), inner._VECTptr->end(), [&](const giac::gen& factor) {
                       return powerOfRadicand(factor, b, depth + 1);
                   });
        }
        if (g.type != giac::_IDNT) return false;
        radicand = g;
    }
    if (b.type == giac::_INT_) b = radicand;
    return b == radicand;
}

// u^m+1 and u^m-1 with u the root, times a power of u: their zeros are roots of unity, and
// the areas of 1/(x^(5/3)+1) or 1/(x^(5/3)+x) take milliseconds.
bool unitBinomial(const giac::gen& terms) {
    giac::gen b = 0;
    return terms.type == giac::_VECT && terms._VECTptr->size() == 2 &&
           powerOfRadicand(terms._VECTptr->front(), b) && powerOfRadicand(terms._VECTptr->back(), b);
}

// A denominator with a high power of a root in a sum, 1/(x^(5/3)+2) or 1/(x^(-4/3)+2): the
// antiderivative is a sum over the zeros of a polynomial, and Giac can work on it for
// minutes. It cannot be stopped.
bool slowRootDenominator(const giac::gen& g, int depth = 0, bool below = false, bool sum = false,
                         bool inverted = false) {
    if (depth > kRootDepth) return false;
    if (g.type == giac::_VECT)
        return std::any_of(g._VECTptr->begin(), g._VECTptr->end(), [&](const giac::gen& child) {
            return slowRootDenominator(child, depth + 1, below, sum, inverted);
        });
    if (g.type != giac::_SYMB) return false;
    const auto& function = g._SYMBptr->sommet;
    const giac::gen& inner = g._SYMBptr->feuille;
    if (function == giac::at_inv) return slowRootDenominator(inner, depth + 1, true, false, sum);
    if (function == giac::at_plus)
        return !(below && unitBinomial(inner)) && slowRootDenominator(inner, depth + 1, below, below, false);
    if (function == giac::at_pow && inner.type == giac::_VECT && inner._VECTptr->size() == 2) {
        const giac::gen &base = inner._VECTptr->front(), &n = inner._VECTptr->back();
        giac::gen radicand, order;
        if ((sum || inverted) && n.type == giac::_INT_ && isSurd(base, radicand, order) &&
            std::abs(n.val) >= (inverted || n.val < 0 || order.val < 0 ? 4 : 5))
            return true;
    }
    return slowRootDenominator(inner, depth + 1, below, sum, false);
}

// The area under an integrand with surd(), by halving the worst piece (Gauss-Kronrod 7/15).
// tegral() of Giac gives 16 for the 24.5 under abs(surd(x,3)+1) from -8 to 8. False: no
// finite value at some place, or not right to 1e-9.
bool surdQuadrature(const giac::gen& function, const giac::gen& variable, const giac::gen& lower,
                    const giac::gen& upper, double& out, giac::context* ctx) {
    static constexpr double node[8] = {0.991455371120812639, 0.949107912342758525, 0.864864423359769073,
                                       0.741531185599394440, 0.586087235467691130, 0.405845151377397167,
                                       0.207784955007898468, 0.0};
    static constexpr double kronrod[8] = {0.022935322010529225, 0.063092092629978553, 0.104790010322250184,
                                          0.140653259715525919, 0.169004726639267903, 0.190350578064785410,
                                          0.204432940075298892, 0.209482141084727828};
    static constexpr double gauss[4] = {0.129484966168869693, 0.279705391489276668, 0.381830050505118945,
                                        0.417959183673469388};
    struct Piece { double a, b, area, error; };
    const auto number = [&](const giac::gen& g, double& value) {
        const giac::gen result = giac::evalf_double(g, 1, ctx);
        if (result.type != giac::_DOUBLE_ || !std::isfinite(result._DOUBLE_val)) return false;
        value = result._DOUBLE_val;
        return true;
    };
    double from, to;
    if (!number(lower, from) || !number(upper, to)) return false;
    const auto measured = [&](Piece& piece) {
        const double middle = (piece.a + piece.b) / 2, half = (piece.b - piece.a) / 2;
        double fine = 0, coarse = 0;
        for (int i = 0; i < 8; ++i)
            for (const double side : {-1.0, 1.0}) {
                if (i == 7 && side > 0) continue;
                double value;
                const giac::gen at(middle + side * half * node[i]);
                if (!number(giac::subst(function, variable, at, false, ctx), value)) return false;
                fine += kronrod[i] * value;
                if (i % 2) coarse += gauss[i / 2] * value;
            }
        piece.area = fine * half;
        piece.error = std::fabs((fine - coarse) * half);
        return true;
    };
    std::vector<Piece> pieces{{from, to, 0, 0}};
    if (!measured(pieces.front())) return false;
    while (pieces.size() < 200) {
        double area = 0, error = 0;
        for (const auto& piece : pieces) {
            area += piece.area;
            error += piece.error;
        }
        if (error <= 1e-9 * (1 + std::fabs(area))) {
            out = area;
            return true;
        }
        auto worst = std::max_element(pieces.begin(), pieces.end(),
                                      [](const Piece& x, const Piece& y) { return x.error < y.error; });
        const double middle = (worst->a + worst->b) / 2;
        Piece right{middle, worst->b, 0, 0};
        worst->b = middle;
        if (!measured(*worst) || !measured(right)) return false;
        pieces.push_back(right);
    }
    return false;
}

// The same value as it is shown and read again: surd(x,3) is x^(1/3).
giac::gen asPowers(const giac::gen& g, int depth = 0) {
    if (depth > kRootDepth) return g;
    if (g.type == giac::_VECT) {
        giac::vecteur children(*g._VECTptr);
        bool changed = false;
        for (auto& child : children) {
            const giac::gen out = asPowers(child, depth + 1);
            changed = changed || out != child;
            child = out;
        }
        return changed ? giac::gen(children, g.subtype) : g;
    }
    if (g.type != giac::_SYMB) return g;
    const giac::gen inner = asPowers(g._SYMBptr->feuille, depth + 1);
    giac::gen out = g;
    if (inner != g._SYMBptr->feuille) {
        out = giac::symbolic(g._SYMBptr->sommet, inner);
        out.subtype = g.subtype;
    }
    giac::gen radicand, order;
    if (!isSurd(out, radicand, order)) return out;
    // Giac writes 1/surd(x,3) as surd(x,-3).
    if (order.type == giac::_INT_ && std::abs(order.val) > 1 && order.val % 2)
        return giac::symbolic(giac::at_pow, giac::makesequence(
                                                radicand, giac::fraction(order.val < 0 ? -1 : 1, std::abs(order.val))));
    // In a number of evalf() the order is a double as well.
    if (order.type == giac::_DOUBLE_ && std::fabs(order._DOUBLE_val) > 1 &&
        std::fabs(std::fmod(order._DOUBLE_val, 2)) == 1)
        return giac::symbolic(giac::at_pow, giac::makesequence(radicand, giac::gen(1 / order._DOUBLE_val)));
    return out;
}
