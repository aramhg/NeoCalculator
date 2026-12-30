// What solve() answers is checked against the equation as written, in long doubles, for the
// cases where Giac is known to claim too much. Included by GiacEngine.cpp.

namespace solve_doubts {

constexpr int kDepth = 64;
constexpr int kDegree = 30;
using Poly = std::vector<long double>;   // lowest degree first

// The value of g at x. NaN: the equation is not defined there. false: not known to this walk.
bool value(const giac::gen& g, const giac::gen& var, long double x, bool degrees, long double& out, int depth = 0) {
    if (depth > kDepth) return false;
    if (g == var) { out = x; return true; }
    if (g.type == giac::_INT_) { out = g.val; return true; }
    if (g.type == giac::_DOUBLE_) { out = g._DOUBLE_val; return true; }
    if (g.type == giac::_ZINT) { out = std::strtold(g.print(giac::context0).c_str(), nullptr); return true; }
    if (g.type == giac::_FRAC) {
        long double n = 0, d = 0;
        if (!value(g._FRACptr->num, var, x, degrees, n, depth + 1) ||
            !value(g._FRACptr->den, var, x, degrees, d, depth + 1)) return false;
        out = n / d;
        return true;
    }
    if (g == giac::cst_pi) { out = std::acos(-1.0L); return true; }
    if (g.type != giac::_SYMB) return false;
    const auto& op = g._SYMBptr->sommet;
    const giac::gen& f = g._SYMBptr->feuille;
    if (op == giac::at_plus || op == giac::at_prod) {
        const bool sum = op == giac::at_plus;
        if (f.type != giac::_VECT) return value(f, var, x, degrees, out, depth + 1);
        out = sum ? 0 : 1;
        for (const auto& child : *f._VECTptr) {
            long double v = 0;
            if (!value(child, var, x, degrees, v, depth + 1)) return false;
            out = sum ? out + v : out * v;
        }
        return true;
    }
    if (op == giac::at_pow) {
        long double b = 0, e = 0;
        if (f.type != giac::_VECT || f._VECTptr->size() != 2 ||
            !value(f._VECTptr->front(), var, x, degrees, b, depth + 1) ||
            !value(f._VECTptr->back(), var, x, degrees, e, depth + 1)) return false;
        // An odd root of a negative number is real here, and pow() does not say so.
        if (b < 0 && e != std::floor(e)) return false;
        out = b == 0 && e <= 0 ? NAN : std::pow(b, e);
        return true;
    }
    if (op == giac::at_division || op == giac::at_binary_minus) {
        long double a = 0, b = 0;
        if (f.type != giac::_VECT || f._VECTptr->size() != 2 ||
            !value(f._VECTptr->front(), var, x, degrees, a, depth + 1) ||
            !value(f._VECTptr->back(), var, x, degrees, b, depth + 1)) return false;
        out = op == giac::at_binary_minus ? a - b : b == 0 ? NAN : a / b;
        return true;
    }
    long double v = 0;
    if (f.type == giac::_VECT || !value(f, var, x, degrees, v, depth + 1)) return false;
    if (std::isnan(v)) { out = v; return true; }
    if (op == giac::at_neg) out = -v;
    else if (op == giac::at_inv) out = v == 0 ? NAN : 1 / v;
    else if (op == giac::at_sqrt) out = std::sqrt(v);
    else if (op == giac::at_ln) out = v > 0 ? std::log(v) : NAN;
    else if (op == giac::at_log10) out = v > 0 ? std::log10(v) : NAN;
    else if (op == giac::at_exp) out = std::exp(v);
    else if (op == giac::at_abs) out = std::fabs(v);
    else if (degrees) return false;
    else if (op == giac::at_sin) out = std::sin(v);
    else if (op == giac::at_cos) out = std::cos(v);
    else if (op == giac::at_tan) out = std::tan(v);
    else if (op == giac::at_atan) out = std::atan(v);
    else return false;
    return true;
}

bool has(const giac::gen& g, const giac::gen& var) { return written(g, var) > 0; }

void terms(const giac::gen& g, bool minus, std::vector<std::pair<giac::gen, bool>>& out, int depth = 0) {
    if (depth < kDepth && g.type == giac::_SYMB) {
        const giac::gen& f = g._SYMBptr->feuille;
        if (g._SYMBptr->sommet == giac::at_plus && f.type == giac::_VECT) {
            for (const auto& child : *f._VECTptr) terms(child, minus, out, depth + 1);
            return;
        }
        if (g._SYMBptr->sommet == giac::at_neg) return terms(f, !minus, out, depth + 1);
        if (g._SYMBptr->sommet == giac::at_binary_minus && f.type == giac::_VECT && f._VECTptr->size() == 2) {
            terms(f._VECTptr->front(), minus, out, depth + 1);
            return terms(f._VECTptr->back(), !minus, out, depth + 1);
        }
    }
    out.push_back({g, minus});
}

// Do the constant terms of this sum cancel in numbers, where their form does not show a 0?
bool hiddenZero(const std::vector<std::pair<giac::gen, bool>>& sum, const giac::gen& var, bool degrees,
                giac::context* ctx) {
    long double total = 0, size = 0;
    giac::gen exact = 0;
    int count = 0;
    bool function = false;
    for (const auto& [term, minus] : sum) {
        long double v = 0;
        if (has(term, var) || !value(term, var, 0, degrees, v) || !std::isfinite(v)) continue;
        total += minus ? -v : v;
        size += std::fabs(v);
        exact = minus ? exact - term : exact + term;
        function = function || term.type == giac::_SYMB;
        ++count;
    }
    if (count < 2 || !function || !(size > 0) || std::fabs(total) > 1e-15L * size) return false;
    return !giac::is_exactly_zero(giac::ratnormal(exact, ctx));
}

bool anyHiddenZero(const giac::gen& g, const giac::gen& var, bool degrees, giac::context* ctx, int depth = 0) {
    if (depth > kDepth) return false;
    if (g.type == giac::_VECT)
        return std::any_of(g._VECTptr->begin(), g._VECTptr->end(), [&](const giac::gen& child) {
            return anyHiddenZero(child, var, degrees, ctx, depth + 1);
        });
    if (g.type != giac::_SYMB) return false;
    if (g._SYMBptr->sommet == giac::at_plus || g._SYMBptr->sommet == giac::at_binary_minus) {
        std::vector<std::pair<giac::gen, bool>> sum;
        terms(g, false, sum);
        if (hiddenZero(sum, var, degrees, ctx)) return true;
    }
    return anyHiddenZero(g._SYMBptr->feuille, var, degrees, ctx, depth + 1);
}

// f^g with x in g, and f not a positive constant: roots where f is 1, -1 or 0 are lost.
// constant: only such an f without x, where even "no root" is not to be believed.
bool freeBase(const giac::gen& g, const giac::gen& var, bool degrees, bool constant, int depth = 0) {
    if (depth > kDepth) return false;
    if (g.type == giac::_VECT)
        return std::any_of(g._VECTptr->begin(), g._VECTptr->end(), [&](const giac::gen& child) {
            return freeBase(child, var, degrees, constant, depth + 1);
        });
    if (g.type != giac::_SYMB) return false;
    const giac::gen& f = g._SYMBptr->feuille;
    if (g._SYMBptr->sommet == giac::at_pow && f.type == giac::_VECT && f._VECTptr->size() == 2 &&
        has(f._VECTptr->back(), var)) {
        const giac::gen& base = f._VECTptr->front();
        long double v = 0;
        if (has(base, var)) { if (!constant) return true; }
        else if (value(base, var, 0, degrees, v) && !(v > 0 && v != 1)) return true;
    }
    return freeBase(f, var, degrees, constant, depth + 1);
}

bool polynomial(const giac::gen& g, const giac::gen& var, bool degrees, Poly& out, int depth = 0) {
    if (depth > kDepth) return false;
    if (!has(g, var)) {
        long double v = 0;
        if (!value(g, var, 0, degrees, v) || !std::isfinite(v)) return false;
        out = {v};
        return true;
    }
    if (g == var) { out = {0, 1}; return true; }
    if (g.type != giac::_SYMB) return false;
    const auto& op = g._SYMBptr->sommet;
    const giac::gen& f = g._SYMBptr->feuille;
    const auto times = [](const Poly& a, const Poly& b) {
        Poly c(a.size() + b.size() - 1, 0);
        for (size_t i = 0; i < a.size(); ++i)
            for (size_t j = 0; j < b.size(); ++j) c[i + j] += a[i] * b[j];
        return c;
    };
    if (op == giac::at_neg) {
        if (!polynomial(f, var, degrees, out, depth + 1)) return false;
        for (auto& c : out) c = -c;
        return true;
    }
    if (op == giac::at_pow) {
        if (f.type != giac::_VECT || f._VECTptr->size() != 2) return false;
        const giac::gen& n = f._VECTptr->back();
        Poly base;
        if (n.type != giac::_INT_ || n.val < 1 || n.val > kDegree ||
            !polynomial(f._VECTptr->front(), var, degrees, base, depth + 1) ||
            (base.size() - 1) * n.val > kDegree) return false;
        out = {1};
        for (int i = 0; i < n.val; ++i) out = times(out, base);
        return true;
    }
    if (op == giac::at_binary_minus || op == giac::at_division) {
        Poly a, b;
        if (f.type != giac::_VECT || f._VECTptr->size() != 2 ||
            !polynomial(f._VECTptr->front(), var, degrees, a, depth + 1) ||
            !polynomial(f._VECTptr->back(), var, degrees, b, depth + 1)) return false;
        if (op == giac::at_binary_minus) {
            a.resize(std::max(a.size(), b.size()), 0);
            for (size_t i = 0; i < b.size(); ++i) a[i] -= b[i];
        } else {
            if (has(f._VECTptr->back(), var) || b[0] == 0) return false;
            for (auto& c : a) c /= b[0];
        }
        out = a;
        return true;
    }
    if ((op != giac::at_plus && op != giac::at_prod) || f.type != giac::_VECT) return false;
    const bool sum = op == giac::at_plus;
    out = {sum ? 0.0L : 1.0L};
    for (const auto& child : *f._VECTptr) {
        Poly p;
        if (!polynomial(child, var, degrees, p, depth + 1)) return false;
        if (sum) {
            out.resize(std::max(out.size(), p.size()), 0);
            for (size_t i = 0; i < p.size(); ++i) out[i] += p[i];
        } else {
            if (out.size() + p.size() - 2 > kDegree) return false;
            out = times(out, p);
        }
    }
    return true;
}

// Keeps a stored value of var out of an evaluation.
struct Quoted {
    giac::context* ctx;
    size_t size;
    Quoted(giac::context* c, const giac::gen& var)
        : ctx(c), size(c->quoted_global_vars ? c->quoted_global_vars->size() : 0) {
        if (ctx->quoted_global_vars) ctx->quoted_global_vars->push_back(var);
    }
    ~Quoted() { if (ctx->quoted_global_vars) ctx->quoted_global_vars->resize(size); }
};

// Is g exactly 0? Unevaluated, x*sqrt(2)/3-sqrt(2)/3*x does not cancel. Not normal(): over
// nested roots with complex values it ends in SIGFPE in minimal_polynomial().
bool vanishes(const giac::gen& g, const giac::gen& var, giac::context* ctx) {
    const Quoted quoted(ctx, var);
    return giac::is_exactly_zero(giac::ratnormal(giac::eval(g, 1, ctx), ctx));
}

// Is the coefficient of var^i in the polynomial g exactly 0?
bool coefficientVanishes(const giac::gen& g, const giac::gen& var, size_t i, giac::context* ctx) {
    const Quoted quoted(ctx, var);
    giac::gen d = giac::ratnormal(giac::eval(g, 1, ctx), ctx);
    for (size_t k = 0; k < i; ++k) d = giac::derive(d, var, ctx);
    return vanishes(giac::subst(d, var, giac::gen(0), false, ctx), var, ctx);
}

// Does the root have a value? 1/(4*atan(1)-pi) has none.
bool finiteRoot(const giac::gen& root, const giac::gen& var, giac::context* ctx) {
    const Quoted quoted(ctx, var);
    const giac::gen v = giac::ratnormal(giac::eval(root, 1, ctx), ctx);
    return !giac::is_undef(v) && !giac::is_inf(v);
}

long double at(const Poly& p, long double x, long double* size = nullptr) {
    long double v = 0, s = 0;
    for (size_t i = p.size(); i-- > 0;) {
        v = v * x + p[i];
        s = s * std::fabs(x) + std::fabs(p[i]);
    }
    if (size) *size = s;
    return v;
}

// The real roots, one between two turning points where the sign changes.
Poly realRootsOf(const Poly& p, long double bound) {
    Poly out;
    if (p.size() < 2) return out;
    Poly slope;
    for (size_t i = 1; i < p.size(); ++i) slope.push_back(p[i] * i);
    Poly ends = realRootsOf(slope, bound);
    ends.insert(ends.begin(), -bound);
    ends.push_back(bound);
    for (size_t i = 0; i + 1 < ends.size(); ++i) {
        long double a = ends[i], b = ends[i + 1];
        const long double fa = at(p, a), fb = at(p, b);
        if (fb == 0) { out.push_back(b); continue; }
        if (fa == 0 || (fa < 0) == (fb < 0)) continue;
        for (int step = 0; step < 400; ++step) {
            const long double m = a + (b - a) / 2;
            if (m == a || m == b) break;
            if ((at(p, m) < 0) == (fa < 0)) a = m; else b = m;
        }
        out.push_back(a);
    }
    return out;
}

// Is the sum at x far from 0, beside the size of its terms?
bool farFromZero(const std::vector<std::pair<giac::gen, bool>>& sum, const giac::gen& var, long double x,
                 bool degrees) {
    long double total = 0, size = 0;
    for (const auto& [term, minus] : sum) {
        long double v = 0;
        if (!value(term, var, x, degrees, v) || !std::isfinite(v)) return false;
        total += minus ? -v : v;
        size += std::fabs(v);
    }
    return std::fabs(total) > 1e-6L * size;
}

// Is a divisor inside g at x nothing but rounding: a sum that cancels?
bool divisorCancels(const giac::gen& g, const giac::gen& var, long double x, bool degrees, int depth = 0) {
    if (depth > kDepth) return false;
    if (g.type == giac::_VECT)
        return std::any_of(g._VECTptr->begin(), g._VECTptr->end(), [&](const giac::gen& child) {
            return divisorCancels(child, var, x, degrees, depth + 1);
        });
    if (g.type != giac::_SYMB) return false;
    const giac::gen& f = g._SYMBptr->feuille;
    const giac::gen* divisor = nullptr;
    if (g._SYMBptr->sommet == giac::at_inv) divisor = &f;
    if (g._SYMBptr->sommet == giac::at_division && f.type == giac::_VECT && f._VECTptr->size() == 2)
        divisor = &f._VECTptr->back();
    if (divisor && has(*divisor, var)) {
        std::vector<std::pair<giac::gen, bool>> sum;
        const giac::gen& d = *divisor;
        const bool power = d.type == giac::_SYMB && d._SYMBptr->sommet == giac::at_pow &&
                           d._SYMBptr->feuille.type == giac::_VECT;
        terms(power ? d._SYMBptr->feuille._VECTptr->front() : d, false, sum);
        long double total = 0, size = 0;
        bool known = sum.size() > 1;
        for (const auto& [term, minus] : sum) {
            long double v = 0;
            known = known && value(term, var, x, degrees, v);
            total += minus ? -v : v;
            size += std::fabs(v);
        }
        if (known && size > 0 && std::fabs(total) <= 1e-12L * size) return true;   // x is a double
    }
    return divisorCancels(f, var, x, degrees, depth + 1);
}

} // namespace solve_doubts
