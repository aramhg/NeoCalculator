// SPDX-License-Identifier: GPL-3.0-or-later
// Three places in Giac allocated an object with new and never deleted it. Each
// calculation is repeated: after the first runs the number of live C++
// allocations must not grow.
#include <libintl.h>
#include <unistd.h>
#include "config.h"
#include "gen.h"
#include "identificateur.h"
#include "input_lexer.h"
#include "poly.h"
#include "prog.h"
#include "solve.h"
#include "usual.h"
#include "vecteur.h"

#include <cstdio>
#include <cstdlib>
#include <new>
#include <ostream>
#include <string>

namespace {
long long liveBlocks = 0;
}
void* operator new(std::size_t n) {
    void* p = std::malloc(n ? n : 1);
    if (!p) throw std::bad_alloc();
    ++liveBlocks;
    return p;
}
void* operator new[](std::size_t n) { return ::operator new(n); }
void operator delete(void* p) noexcept {
    if (!p) return;
    --liveBlocks;
    std::free(p);
}
void operator delete[](void* p) noexcept { ::operator delete(p); }
void operator delete(void* p, std::size_t) noexcept { ::operator delete(p); }
void operator delete[](void* p, std::size_t) noexcept { ::operator delete(p); }

namespace {
unsigned failures = 0;

// run() returns false for a wrong value.
template <typename Run> void stable(const char* what, Run run) {
    bool right = true;
    for (int i = 0; i < 3; ++i) right = run() && right;
    const long long blocks = liveBlocks;
    for (int i = 0; i < 20; ++i) right = run() && right;
    const long long grown = liveBlocks - blocks;
    std::printf("%s|%s|grown=%lld\n", right && !grown ? "OK" : "FAIL", what, grown);
    failures += !right || grown;
}
}

int main() {
    giac::context ctx;
    std::ostream quiet(nullptr); // the parser's warnings
    giac::logptr(&quiet, &ctx);
    const auto read = [&](const char* text) { return giac::gen(std::string(text), &ctx); };

    // Period parameters are only made with complex values and all solutions.
    giac::complex_mode(true, &ctx);
    giac::all_trig_sol(true, &ctx);
    const giac::gen x = read("x");
    for (const char* text : {"sinh(x)-2", "cosh(x)-2", "tanh(x)-1/2"}) {
        const giac::gen equation = read(text);
        stable(text, [&] {
            const giac::vecteur roots = giac::solve(equation, *x._IDNTptr, 3, &ctx);
            return !roots.empty() &&
                   giac::gen(roots).print(&ctx).find("n_") != std::string::npos;
        });
    }

    // exact_div of two polynomials: (x^2-y^2)/(x-y).
    const auto polynomial = [](int degree, int constant) {
        giac::polynome p(1);
        p.coord.push_back(giac::monomial<giac::gen>(giac::gen(1), degree, 1, 1));
        p.coord.push_back(giac::monomial<giac::gen>(giac::gen(constant), 0, 1, 1));
        return giac::gen(p);
    };
    const giac::gen dividend = polynomial(2, -1), divisor = polynomial(1, -1),
                    quotient = polynomial(1, 1);
    stable("exact_div", [&] { return giac::exact_div(dividend, divisor) == quotient; });

    // A parameter that is no name gets a new identifier, once for each name. It
    // is removed from the table, so that the next run makes it again.
    const giac::gen arguments = read("[x+y]"), body = read("x");
    stable("parameter that is no name", [&] {
        const giac::gen program = giac::symb_program_sto(arguments, 0 * arguments, body,
                                                         read("f"), false, &ctx);
        giac::lock_syms_mutex();
        const auto removed = giac::syms().erase("x_y");
        giac::unlock_syms_mutex();
        return removed == 1;
    });
    return failures ? 1 : 0;
}
