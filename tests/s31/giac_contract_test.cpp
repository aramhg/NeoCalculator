// SPDX-License-Identifier: GPL-3.0-or-later
// Real answers of Giac against the math API. Each one is put into a MathResult
// by the shortest possible adapter and judged by consistent(): the tree, the
// absence of doubles in an exact form, the members of a set, and whether a set is
// called whole only when it is.
#include "hal/FileSystem.h"
#include "math/AngleModeRuntime.h"
#include "math/CalculationEngine.h"
#include "math/MathAST.h"
#include "math/VariableManager.h"
#include "math/VariableStore.h"
#include "math/api/MathApi.h"
#include "math/giac/GiacEngine.h"

// Giac's headers, as numos_giac is built: they use these two without including them.
#include <libintl.h>
#include <unistd.h>
#include "config.h"
#include "gen.h"
#include "identificateur.h"
#include "rpn.h"
#include "solve.h"
#include "subst.h"
#include "unary.h"
#include "usual.h"

#include <chrono>
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using namespace numos;
using namespace numos::api;
using K = EngineNodeKind;

namespace {
int g_checks = 0, g_failed = 0;
void check(bool ok, const std::string& what) {
    ++g_checks;
    if (ok) return;
    ++g_failed;
    std::printf("FAIL %s\n", what.c_str());
}

// The angle mode of the requests. The global setting is always the other one, so an
// engine that looks at it instead of the request gives a wrong answer.
vpam::AngleMode g_angle;
void ask(vpam::AngleMode angle) {
    g_angle = angle;
    setAngleMode(angle == vpam::AngleMode::DEG ? vpam::AngleMode::RAD : vpam::AngleMode::DEG);
}

GiacEngine& engine() { return GiacEngine::instance(); }

bool contains(const EngineResultNode& node, K kind) {
    return node.kind == kind ||
           std::any_of(node.children.begin(), node.children.end(),
                       [&](const EngineResultNode& child) { return contains(child, kind); });
}
bool equal(const EngineResultNode& a, const EngineResultNode& b) {
    return a.kind == b.kind && a.text == b.text && a.rows == b.rows && a.columns == b.columns &&
           a.leftClosed == b.leftClosed && a.rightClosed == b.rightClosed &&
           a.fallbackReason == b.fallbackReason &&
           std::equal(a.children.begin(), a.children.end(), b.children.begin(), b.children.end(), equal);
}
// The contract has no tree with a hole in it: all or nothing, with the reason.
EngineResultNode whole(const EngineResultNode& tree) {
    if (!contains(tree, K::Unsupported)) return tree;
    EngineResultNode none;
    none.kind = K::Unsupported;
    const EngineResultNode* at = &tree;
    while (at->kind != K::Unsupported)
        for (const auto& child : at->children)
            if (contains(child, K::Unsupported)) { at = &child; break; }
    none.fallbackReason = at->fallbackReason;
    return none;
}

EvaluationRequest ask(Operation operation) {
    EvaluationRequest request;
    request.operation = std::move(operation);
    request.context.angle = g_angle;
    return request;
}
MathExpression one() {
    auto row = vpam::makeRow();
    static_cast<vpam::NodeRow*>(row.get())->appendChild(vpam::makeNumber("1"));
    return freeze(*row).expression;
}
MathResult success(decltype(MathResult::payload) payload) {
    MathResult result;
    result.status = MathStatus::Success;
    result.diagnostics.code = MathErrorCode::None;
    result.payload = std::move(payload);
    return result;
}

StructuredEngineResult evaluated(const std::string& text) {
    return engine().evaluateStructured(text.c_str(), true, g_angle);
}
// The tree as text. Giac may turn the terms of a sum round when it reads a text
// again, so their order is left out.
std::string spelled(const EngineResultNode& node) {
    std::vector<std::string> parts;
    for (const auto& child : node.children) parts.push_back(spelled(child));
    if (node.kind == K::Add) std::sort(parts.begin(), parts.end());
    std::string out = std::to_string(static_cast<int>(node.kind)) + ":" + node.text + "(";
    for (const auto& part : parts) out += part + " ";
    return out + ")";
}
EngineResultNode evaluatedRadians(const std::string& text) {
    return engine().evaluateStructured(text.c_str(), true, vpam::AngleMode::RAD).tree;
}
bool evaluationFits(const StructuredEngineResult& r) {
    Answer answer;
    const auto tree = whole(r.tree);
    const bool found = tree.kind != K::Unsupported;
    auto& text = r.base.hasDouble ? answer.approximateText : answer.exactText;
    text = r.base.exactText;
    if (found) (r.base.hasDouble ? answer.approximate : answer.exact) = MathValue{tree, nullptr};
    answer.reuse = CalculationEngine::reusePolicyForResult(tree);
    auto result = success(Values{{answer}});
    if (!found) {
        result.completeness = Completeness::TextOnly;
        result.diagnostics.treeFallback = tree.fallbackReason;
    }
    return consistent(ask(EvaluateOp{one()}), result);
}

void evaluations() {
    const char* const exact[] = {
        "1/3+1/7", "sqrt(2)+sqrt(3)", "-1/2", "2^200", "2^(1/3)", "(-8)^(1/3)", "x^(-1/3)", "x^(2/3)",
        "pi/4", "exp(1)", "exp(i*pi/7)", "(2+3*i)^2", "1/(2+i)", "(1+i)/2", "(3+4*i)/(5-2*i)", "x!", "rand", "x^2-4", "abs(x)", "f(x)", "f(1,2)", "f([1,2])",
        "max(x,y)", "norm([x,y])", "x>2", "x<=2", "x>1 and x<3", "x<1 or x>3", "not(x>1)", "true", "1<2",
        "solve(x^2>4,x)", "solve(x^2<=4,x)", "piecewise(x>0,1,-1)", "piecewise(x>0,x,x<0,-x,0)",
        "piecewise(x>0,1)", "x and y", "(x>1) and y", "not(x)", "0..inf", "1..3", "-inf..inf", "[]",
        "[1,[2,3]]", "[[1,2],[3]]", "[[1,2],[3,4]]", "set[1,2]", "x^2=4", "[1,0/0]", "limit(1/x,x,0)",
        "ln(0)", "int(1/(x^2+a),x)", "int(exp(-x^2)*sin(x)/x,x)", "diff(f(x),x)", "sum(1/k^2,k,1,inf)",
        "inv([[a,b],[c,d]])", "series(sin(x),x,0,5)", "exact(0.1)", "int(exp(-x^2),x,0,inf)"};
    const char* const rounded[] = {"1+0.5", "sqrt(2)*0.5", "[1/3,0.5]", "x+1.5", "sin(1.0)", "1/3.0",
                                   "0.1+0.2*i", "x=0.5", "1e-30", "evalf(pi)", "seq(0.5*k,k,1,200)"};
    for (const char* text : exact) {
        const auto r = evaluated(text);
        check(r.base.ok() && r.hasTree && !r.base.hasDouble && !contains(r.tree, K::Decimal) &&
                  evaluationFits(r), std::string("exact: ") + text);
    }
    for (const char* text : rounded) {
        const auto r = evaluated(text);
        check(r.base.ok() && r.base.hasDouble && evaluationFits(r), std::string("rounded: ") + text);
    }
    for (const char* text : {"seq(k,k,1,200)", "5 mod 3", "inf..0", "0..-inf", "piecewise(x,1,2)", "f@g"}) {
        const auto r = evaluated(text);
        check(r.base.ok() && whole(r.tree).kind == K::Unsupported && evaluationFits(r),
              std::string("only a text: ") + text);
    }
    check(evaluated("2^20000").tree.text.size() == 6021, "all 6021 digits of 2^20000 are kept");
    check(evaluated("2^20000").base.approximateText.empty(), "2^20000 is not about infinity");
    check(!evaluated("10^400*1.0").base.ok(), "a number too large for a double is no answer");
    const auto ends = [](const char* text, K lower, K upper, const char* printed) {
        const auto r = evaluated(text);
        check(r.tree.kind == K::Interval && r.tree.children[0].kind == lower &&
                  r.tree.children[1].kind == upper && r.base.exactText == printed,
              std::string("the ends of ") + text + ": " + r.base.exactText);
    };
    ends("-inf..inf", K::MinusInfinity, K::PlusInfinity, "(-infinity) .. (+infinity)");
    ends("-inf..1", K::MinusInfinity, K::Integer, "(-infinity) .. 1");
    ends("1..inf", K::Integer, K::PlusInfinity, "1 .. (+infinity)");
    ends("-3..1+1", K::Integer, K::Integer, "(-3) .. 2");
    ends("sqrt(8)..x+x", K::Mul, K::Mul, "(2*sqrt(2)) .. (2*x)");
    const auto inside = evaluated("[-inf..1,2]").tree;
    check(inside.kind == K::List && inside.children[0].kind == K::Interval &&
              inside.children[0].children[0].kind == K::MinusInfinity,
          "an interval in a list keeps -infinity");
    check(engine().transformStructured(AlgebraTransform::Simplify, "-inf..1", g_angle).base.exactText ==
              "(-infinity) .. 1", "Simplify keeps -infinity");
    check(!equal(evaluated("f(1,2)").tree, evaluated("f([1,2])").tree),
          "two arguments are not one list");
    check(evaluated("1<2").tree.kind == K::Boolean, "true is not a number");
}

struct Set {
    MathResult result;
    StructuredSolveResult raw;
    bool fits = false;
};
Set solved(const std::string& left, const std::string& right,
           SolveDomainPolicy domain = SolveDomainPolicy::RealOnly) {
    Set out;
    out.raw = engine().solveStructured({left, right}, "x", domain, g_angle);
    const auto& raw = out.raw;
    RootSet set;
    set.kind = raw.setKind;
    set.exactText = raw.rawExactText;
    set.bindings = raw.bindings;
    set.families = raw.families;
    set.restrictions = raw.restrictions;
    set.groups = raw.groups;
    for (auto& group : set.groups)
        for (auto& root : group.values) {
            if (!contains(root.exactValue, K::Decimal)) continue;
            root.exactValue = {};
            root.exactValue.kind = K::Unsupported;
            if (root.approximateText.empty()) root.approximateText = root.exactText;
            root.exactText.clear();
        }
    out.result = success(set);
    auto& completeness = out.result.completeness;
    auto& kind = std::get<RootSet>(out.result.payload).kind;
    switch (raw.coverage) {
        case SolveCoverage::Finite: completeness = Completeness::Complete; break;
        case SolveCoverage::PeriodicComplete:
            completeness = set.restrictions.empty() ? Completeness::Complete : Completeness::Conditional;
            break;
        default: completeness = Completeness::Partial;
    }
    if (completeness == Completeness::Partial && kind == SolutionSetKind::NoSolution)
        kind = SolutionSetKind::Solutions;
    auto request = ask(SolveOp{{{one(), one()}}, {"x"}});
    request.context.domain = domain;
    out.fits = raw.ok() && consistent(request, out.result);
    return out;
}

void sets() {
    struct Case { const char *left, *right; Completeness completeness; size_t members; };
    const auto complete = Completeness::Complete, partial = Completeness::Partial,
               conditional = Completeness::Conditional;
    const Case cases[] = {
        {"x^2", "2", complete, 2}, {"x^2", "-1", complete, 0}, {"x", "x", complete, 0},
        {"x^5-x-1", "0", complete, 1}, {"x^3-3*x+1", "0", complete, 3}, {"0.5*x", "1", complete, 1},
        {"exp(x)", "0.5", complete, 1}, {"exp(x)", "-1", complete, 0}, {"sqrt(x)", "3", complete, 1},
        {"sin(x)", "1/2", complete, 2}, {"sin(x)", "2", complete, 0},
        {"tan(x)", "1", conditional, 1}, {"1", "tan(x)", conditional, 1},
        {"tan(x)^2", "3", conditional, 2}, {"tan(x)+1", "tan(x)^2", conditional, 2},
        {"cos(2*x)", "1/2", complete, 2}, {"tan(x)", "2", conditional, 1},
        {"sin(-x/3)", "1/2", complete, 2}, {"sin(pi*x)", "1/2", partial, 2},
        // A factor that is not rational: the engine gives some roots and no family.
        {"sin((sqrt(3)-1)*x)", "1/2", partial, 2}, {"sin((1-sqrt(2))*x)", "1/2", partial, 2},
        {"sin((pi-4)*x)", "1/2", partial, 2}, {"cos(ln(2)*x)", "1/2", partial, 2},
        {"tan((2-sqrt(5))*x)", "1", partial, 1},
        // Found by a search: x^2*exp(-x) = 10^-6 has two more roots near 0.
        {"exp(-x)*x^2", "1/1000000", partial, 1}, {"exp(x)", "x+2", partial, 2},
        {"ln(x)", "x-2", partial, 2}, {"2^x+3^x", "0", partial, 0}, {"x^x", "0.1", partial, 0},
        {"cos(x)", "x", partial, 1}, {"tan(x)", "tan(2*x)", partial, 1}};
    for (const bool degrees : {false, true}) {
        ask(degrees ? vpam::AngleMode::DEG : vpam::AngleMode::RAD);
        for (const auto& c : cases) {
            const auto set = solved(c.left, c.right);
            const std::string name = std::string(c.left) + " = " + c.right + (degrees ? " deg" : " rad");
            const size_t members = set.raw.groups.size() + set.raw.families.size();
            // How many roots a search meets depends on the unit; 0 stays 0.
            const bool count = members == c.members ||
                               (degrees && set.result.completeness == partial && c.members && members);
            check(set.fits && set.result.completeness == c.completeness && count,
                  name + ": " + std::to_string(members) + " members, completeness " +
                      std::to_string(int(set.result.completeness)) + (set.fits ? "" : ", not consistent"));
            for (const auto& family : set.raw.families) {
                check(spelled(evaluatedRadians(family.offset)) == spelled(family.offsetValue) &&
                          spelled(evaluatedRadians(family.period)) == spelled(family.periodValue),
                      name + ": the text and the tree of a family agree");
                // Each member is put into the equation, in the unit of the request.
                for (const char* k : {"-3", "0", "1", "10"}) {
                    const std::string x = degrees
                        ? "((" + family.offset + ")+(" + k + ")*(" + family.period + "))*pi/180"
                        : "((" + family.offset + ")+(" + k + ")*(" + family.period + "))";
                    const auto put = [&](std::string side) {
                        for (size_t at = 0; (at = side.find('x', at)) != std::string::npos; at += x.size())
                            side.replace(at, 1, x);
                        return side;
                    };
                    const auto difference = engine().evaluateStructured(
                        ("evalf(" + put(c.left) + "-(" + put(c.right) + "))").c_str(), false,
                        vpam::AngleMode::RAD);
                    check(difference.base.ok() && std::fabs(std::strtod(difference.base.exactText.c_str(),
                                                                        nullptr)) < 1e-6,
                          name + ": k = " + k + " leaves " + difference.base.exactText);
                }
            }
            for (const auto& condition : set.raw.restrictions) {
                const auto again = evaluated(condition.exactText);
                check(equal(again.tree, condition.expression) &&
                          condition.expression.kind == K::Function && condition.expression.text == "cos" &&
                          condition.side == (std::string(c.left) == "1" ? EquationSide::Right
                                                                       : EquationSide::Left),
                      name + ": the text, the tree and the side of the condition agree");
            }
        }
    }
    const auto family = solved("sin(x)", "1/2").raw.families;
    check(family.size() == 2 && family[0].offset == "30" && family[0].period == "360",
          "a family in degrees is 30 + 360k");
    ask(vpam::AngleMode::RAD);
    const auto complex = solved("x^5-x-1", "0", SolveDomainPolicy::RealAndComplex);
    check(complex.fits && complex.raw.groups.size() == 5, "complex roots found as numbers");
}

// Numeric roots of a polynomial are called Complete, so none may be missing. Each
// polynomial is made of factors with a known number of real roots.
void polynomials() {
    unsigned seed = 20261224;
    const auto random = [&](int from, int to) {
        seed = seed * 1103515245u + 12345u;
        return from + int((seed >> 16) % unsigned(to - from + 1));
    };
    for (int i = 0; i < 150; ++i) {
        std::string text;
        size_t real = 0;
        const auto factor = [&](const std::string& f) { text += (text.empty() ? "(" : "*(") + f + ")"; };
        // x^3+p*x+q with p > 0 has one real root and no rational form of it.
        factor("x^3+" + std::to_string(random(1, 9)) + "*x+" + std::to_string(random(1, 9)));
        ++real;
        if (random(0, 1)) {
            factor("x^2+" + std::to_string(random(1, 9)));
        } else {
            factor("x^2-" + std::to_string(10 + i % 7));
            real += 2;
        }
        const auto expanded = engine().transformStructured(AlgebraTransform::Expand,
                                                           (text + "+0").c_str(), g_angle).base.exactText;
        const auto set = solved(expanded, "0");
        check(set.fits && set.result.completeness == Completeness::Complete &&
                  set.raw.groups.size() == real,
              expanded + ": " + std::to_string(set.raw.groups.size()) + " of " + std::to_string(real));
    }
}

// Two modes in turn, through every call that takes one.
// The text with x replaced: (13/10+7*i/10) and the like. No function name here has an x.
std::string at(std::string text, const std::string& value) {
    for (size_t i = text.find('x'); i != std::string::npos; i = text.find('x', i + value.size()))
        text.replace(i, 1, value);
    return text;
}

// factor() lost a part of i where an irrational coefficient stood before one with i, and
// solve() then answered "no solution" in complex mode. With i first some gave factor() = 0.
void factorWithI() {
    for (const std::string p : {"x^2+sqrt(2)*x+i", "x^3+sqrt(2)*x^2+i", "x^2+sqrt(3)*x+i",
                                "sqrt(2)*x^2+x+i", "x^2+sqrt(2)*x+sqrt(3)*i",
                                "x^2+sqrt(2+sqrt(3))*x+i", "x^2+sqrt(2)/3*x+2*i", "x^2+i*x+sqrt(2)",
                                "x^2+i*x+sqrt(2)/3", "x^2+i*x+sqrt(2+sqrt(3))", "x^2+i*sqrt(5)*x+sqrt(2)"}) {
        const auto factored = engine().evaluate(("factor(" + p + ")").c_str(), vpam::AngleMode::RAD).exactText;
        for (const std::string value : {"(13/10+7*i/10)", "(3/7)"}) {
            const auto off = engine().realNumber(
                "abs((" + at(factored, value) + ")-(" + at(p, value) + "))", vpam::AngleMode::RAD);
            check(off && *off < 1e-8, "the factors of " + p + " multiply out: " + factored);
        }
    }
    const auto r = engine().solveStructured({"x^2+sqrt(2)*x+i", "0"}, "x", SolveDomainPolicy::RealAndComplex,
                                            vpam::AngleMode::RAD);
    check(r.status == MathEngineStatus::Ok && r.setKind != SolutionSetKind::NoSolution,
          "x^2+sqrt(2)*x+i has two roots: " + r.rawExactText);
}

// factor() over roots must not change the polynomial. It may refuse, or leave it as it is.
void factorNeverChanges() {
    using vpam::AngleMode;
    for (const std::string p : {"x^2-sqrt(pi+1)*x-sqrt(2)*sqrt(pi)", "x^2+sqrt(pi+1)*x-sqrt(2)*sqrt(pi)",
                                "sqrt(3)*(x+1)*(x+i)", "(x+1)*(x+i/2)*sqrt(2)",
                                "(sqrt(2+sqrt(3))*x+sqrt(2+sqrt(3)))*(x+i/2)",
                                "(x-sqrt(2))*(x^2+sqrt(3))*(x+sqrt(pi))",
                                "(x-sqrt(ln(2)))*(x^2+sqrt(pi))", "(x+sqrt(ln(2)))*(x^4-sqrt(2*pi))"}) {
        for (const std::string name : {"factor", "cfactor"}) {
            // Refused only after two minutes, as before this test: too slow to run here.
            if (name == "factor" && p == "(x+sqrt(ln(2)))*(x^4-sqrt(2*pi))") continue;
            const auto r = engine().evaluate((name + "(" + p + ")").c_str(), AngleMode::RAD);
            if (r.status != MathEngineStatus::Ok) continue;
            for (const std::string value : {"(13/10+7*i/10)", "(3/7)"}) {
                const auto off = engine().realNumber(
                    "abs((" + at(r.exactText, value) + ")-(" + at(p, value) + "))", AngleMode::RAD);
                check(off && *off < 1e-8, "the " + name + " of " + p + " multiplies out: " + r.exactText);
            }
        }
    }
    // Two real roots each. A changed sign left none, and "no solution".
    for (const std::string p : {"x^2-sqrt(pi+1)*x-sqrt(2)*sqrt(pi)", "x^2+sqrt(2*pi)*x-sqrt(pi+1)"}) {
        const auto r = engine().solveStructured({p, "0"}, "x", SolveDomainPolicy::RealOnly, AngleMode::RAD);
        check(r.status == MathEngineStatus::Ok && r.setKind != SolutionSetKind::NoSolution,
              p + " has two real roots: " + r.rawExactText);
    }
    // Roots of two parameters: the factors were 1, the integral 0 and no root was found.
    const std::string q = "x^3-sqrt(ln(2))*x^2+sqrt(pi)*x-sqrt(ln(2))*sqrt(pi)";
    const auto r = engine().solveStructured({q, "0"}, "x", SolveDomainPolicy::RealOnly, AngleMode::RAD);
    check(r.status != MathEngineStatus::Ok || r.setKind != SolutionSetKind::NoSolution,
          q + " has a real root: " + r.rawExactText);
    const auto area = engine().calculus(
        {CalculusOperation::IntegrateIndefinite, "1/((x-sqrt(ln(2)))*(x^2+sqrt(pi)))", "x"}, {}, AngleMode::RAD);
    check(area.status != MathEngineStatus::Ok || area.exactText != "0",
          "the antiderivative of a reciprocal is not 0");
}

// Each of these ended the program.
void crashesBecomeAnswers() {
    using vpam::AngleMode;
    for (const std::string given : {"factor(sqrt(pi)*(x+1)*(x+i/2))", "cfactor((x+i)*(x+sqrt(ln(2))))"}) {
        const auto r = engine().evaluate(given.c_str(), AngleMode::RAD);
        check(r.status != MathEngineStatus::Ok || !r.exactText.empty(), given + " ends");
    }
    const std::string p = "(x-sqrt(ln(2)))*(x^2+sqrt(pi))";
    const auto roots = engine().solveStructured({p, "0"}, "x", SolveDomainPolicy::RealAndComplex, AngleMode::RAD);
    check(roots.status != MathEngineStatus::Ok || roots.setKind != SolutionSetKind::NoSolution,
          p + " has three roots: " + roots.rawExactText);
    const std::string power = "abs(((-8/27)^(3/2))^(-1/2))";
    const auto value = engine().realNumber(power, AngleMode::RAD);
    const auto simple = engine().simplify(power.c_str(), AngleMode::RAD);
    check(value && simple.status == MathEngineStatus::Ok, power + " is simplified: " + simple.exactText);
    // The absolute value of a root of a negative number was the root itself.
    for (const std::string given : {power, std::string("abs(sqrt(1-pi))"), std::string("abs((-1/2)^(1/2))")}) {
        const auto shown = engine().evaluate(given.c_str(), AngleMode::RAD);
        check(shown.status == MathEngineStatus::Ok && shown.approximateText.find('i') == std::string::npos,
              given + " is real: " + shown.exactText + " ~ " + shown.approximateText);
    }
    // The numeric roots of the polynomial of degree 43 behind it are too rough to be proven,
    // so none found is allowed, but not as a proven statement.
    const auto deep = engine().solveStructured({"(x^(1/3)+1)^(-1/7)+x^2", "4"}, "x",
                                               SolveDomainPolicy::RealAndComplex, AngleMode::RAD);
    check(deep.status != MathEngineStatus::Ok || deep.setKind != SolutionSetKind::NoSolution ||
              deep.coverage != SolveCoverage::Finite,
          "a root is not denied: " + deep.rawExactText);
}

// ^(1/2) denests a root of a+b*sqrt(c) as sqrt() does, also where it is negative.
void negativeNestedRoots() {
    using vpam::AngleMode;
    for (const std::string inner : {"sqrt(3)-2", "-3-2*sqrt(2)", "-6+2*sqrt(5)", "-7-4*sqrt(3)"}) {
        for (const std::string power : {"", "abs", "^(3/2)"}) {
            std::string given = "(" + inner + ")^(1/2)";
            if (power == "abs") given = "abs(" + given + ")";
            if (power == "^(3/2)") given = "((" + inner + ")^(1/2))^(3)";
            const std::string other =
                power == "abs" ? "sqrt(-(" + inner + "))"
                               : power.empty() ? "i*sqrt(-(" + inner + "))" : "(i*sqrt(-(" + inner + ")))^3";
            const auto apart = engine().evaluate(("abs(evalf(" + given + "-(" + other + ")))<1/1000000").c_str(),
                                                 AngleMode::RAD);
            check(apart.exactText == "true" || apart.exactText == "1",
                  given + " = " + other + ": " + apart.exactText);
        }
        const std::string x = "x-(" + inner + ")^(1/2)";
        const auto root = engine().solveStructured({x, "0"}, "x", SolveDomainPolicy::RealAndComplex, AngleMode::RAD);
        const auto value = engine().evaluate(
            ("abs(evalf(sum(" + root.rawExactText + ")-i*sqrt(-(" + inner + "))))<1/1000000").c_str(), AngleMode::RAD);
        check(value.exactText == "true" || value.exactText == "1", x + ": " + root.rawExactText);
    }
}

// Multiple roots where the factorization over two parameter roots fails: the numeric roots
// must be all there, once each, and the answer is not proven.
void multipleRootsBesideParameters() {
    using vpam::AngleMode;
    const auto solve = [](const std::string& p) {
        return engine().solveStructured({p, "0"}, "x", SolveDomainPolicy::RealOnly, AngleMode::RAD);
    };
    for (const auto& [a, b] : std::vector<std::pair<std::string, std::string>>{
             {"sqrt(pi)", "sqrt(ln(2))"}, {"sqrt(pi)", "sqrt(ln(3))"}, {"sqrt(ln(2))", "sqrt(pi)"}}) {
        // (x-a)*(x-b)^2
        const std::string p = "x^3-(" + a + "+2*" + b + ")*x^2+(2*" + a + "*" + b + "+" + b + "^2)*x-" + a + "*" + b + "^2";
        const auto r = solve(p);
        // Doubles cannot prove the double root: two near values or one fewer are
        // shown, and then the answer is not complete. Every value is a or b.
        bool right = true;
        for (const auto& group : r.groups)
            for (const auto& root : group.values) {
                const auto apart = engine().evaluate(("abs(evalf((" + root.exactText + "-" + a + ")*(" +
                                                      root.exactText + "-" + b + ")))<1/100000").c_str(), AngleMode::RAD);
                right = right && (apart.exactText == "true" || apart.exactText == "1");
            }
        const size_t commas = std::count(r.rawExactText.begin(), r.rawExactText.end(), ',');
        check(r.status != MathEngineStatus::Ok ||
                  (right && (r.coverage != SolveCoverage::Finite ||
                             (commas == 1 && r.rawExactText.find("sqrt") != std::string::npos))),
              p + ": " + r.rawExactText);
    }
    const auto none = solve("x^4+(sqrt(ln(3))+sqrt(pi))*x^2+sqrt(ln(3))*sqrt(pi)");
    check(none.status == MathEngineStatus::Ok && none.setKind == SolutionSetKind::NoSolution, "no real root");
    const auto two = solve("x^6+(sqrt(ln(3))+sqrt(pi)-sqrt(e))*x^4+(sqrt(ln(3))*sqrt(pi)-sqrt(e)*sqrt(ln(3))-"
                           "sqrt(e)*sqrt(pi))*x^2-sqrt(e)*sqrt(ln(3))*sqrt(pi)");
    check(two.status == MathEngineStatus::Ok && std::count(two.rawExactText.begin(), two.rawExactText.end(), ',') == 1,
          "two roots: " + two.rawExactText);
    // These ended the program, or ran for minutes.
    for (const std::string given : {"partfrac(1/((x-sqrt(ln(2)))*(x+sqrt(pi+1))))",
                                    "partfrac(1/((x-sqrt(ln(2)))*(x-sqrt(2*pi))))",
                                    "partfrac(1/((x-sqrt(2*pi))*(x^2-sqrt(2))))",
                                    "partfrac(1/((x-sqrt(pi))*(x^2-sqrt(2))))"}) {
        const auto r = engine().evaluate(given.c_str(), AngleMode::RAD);
        check(r.status != MathEngineStatus::Ok || !r.exactText.empty(), given + " ends");
    }
}

// QA: roots that are different must stay different, and all of them must be there.
void distinctRootsQa() {
    using vpam::AngleMode;
    const auto solve = [](const std::string& p) {
        return engine().solveStructured({p, "0"}, "x", SolveDomainPolicy::RealOnly, AngleMode::RAD);
    };
    const auto count = [](const StructuredSolveResult& r) {
        return r.setKind == SolutionSetKind::NoSolution
                   ? size_t(0)
                   : 1 + size_t(std::count(r.rawExactText.begin(), r.rawExactText.end(), ','));
    };
    // Roots near 1000.98, 1002.03 and 1002.98: one was left, and the answer complete.
    const struct { const char* p; size_t roots; } cases[] = {
        {"(x-1001)*(x-1002)*(x-1003)+pi/100", 3},
        {"(x-1001)*(x-1002)*(x-1003)+pi", 1},
        {"(x+1001)*(x+1002)*(x+1003)+e/100", 3},
        // Roots 1-5.6e-7, 1+5.6e-7 and 2: the two were joined to 1, which is no root.
        {"(x-1)^2*(x-2)+pi/10^13", 3},
        // Only 2: a complex pair beside 1 was shown as the real root 1.
        {"(x-1)^2*(x-2)-pi/10^14", 1},
    };
    for (const auto& one : cases) {
        const auto r = solve(one.p);
        check(r.status == MathEngineStatus::Ok && count(r) == one.roots,
              std::string(one.p) + " has " + std::to_string(one.roots) + " real roots: " + r.rawExactText);
    }
    const auto roots = engine().evaluate("proot([1,-3006,3012011,-1006011006])", AngleMode::RAD);
    check(roots.exactText.find("1000.9999") != std::string::npos || roots.exactText.find("1001.0000") != std::string::npos ||
              roots.exactText.find("1001.0,") != std::string::npos,
          "1001 is a root to eight digits: " + roots.exactText);
}

// solve() read x, a name, as a function in these. A segfault only by chance: this runs the code.
void rootsBesideNames() {
    for (const std::string given : {"solve(abs(ln(sqrt(x)-1)+1)=pi/2,x)", "solve(sqrt(x+1)=x-1,x)",
                                    "solve(x*sign(x)+x=2,x)"}) {
        const auto r = engine().evaluate(given.c_str(), vpam::AngleMode::RAD);
        check(r.status == MathEngineStatus::Ok && r.exactText.rfind("list[", 0) == 0 && r.exactText != "list[]",
              given + ": " + r.exactText);
    }
}

// The same read in lvarfracpow(): the first word of a name stood for its function. Here it is
// made that of surd(), so the crash does not wait for chance.
void nameIsNoRoot() {
    giac::gen name{giac::identificateur("t")};
    int*& word = name._IDNTptr->ref_count;
    int* const saved = word;
    std::memcpy(&word, giac::at_surd, sizeof word);
    const bool none = giac::lvarfracpow(name).empty();
    word = saved;
    check(none, "a name is no fractional power");
}

// factor() refused a product whose rootof() doubles cannot evaluate, and solve() did not end.
// Each has a root: a root, or an answer that is not complete, or an error.
void rootsAfterElimination() {
    for (const auto& [left, right] : std::vector<std::pair<std::string, std::string>>{
             {"x+sqrt(x-7*sqrt(3))", "10^6*sqrt(2)+2+sqrt((10^6*sqrt(2)+2)-7*sqrt(3))"},
             {"x+sqrt(x-10^12*sqrt(2))", "10^15*sqrt(5)+1+sqrt((10^15*sqrt(5)+1)-10^12*sqrt(2))"}}) {
        const auto start = std::chrono::steady_clock::now();
        const auto r = engine().solveStructured({left, right}, "x", SolveDomainPolicy::RealOnly, vpam::AngleMode::RAD);
        const auto taken = std::chrono::steady_clock::now() - start;
        check(r.status != MathEngineStatus::Ok || r.setKind != SolutionSetKind::NoSolution ||
                  r.coverage != SolveCoverage::Finite,
              "no solution is not complete: " + left);
        // 1 s and 7 s on a desktop.
        check(taken < std::chrono::seconds(120), "ends: " + left);
    }
}

// qa13: x = K is a root by construction, so "no solution, complete" is false. 3042c22e refused these.
void shiftedRadicalQa() {
    for (const std::string K : {"2*(10^12*sqrt(2))", "3*(10^12*sqrt(2))"}) {
        const std::string c = "10^12*sqrt(2)";
        const auto r = engine().solveStructured({"x+sqrt(x-" + c + ")", K + "+sqrt(" + K + "-" + c + ")"}, "x",
                                                SolveDomainPolicy::RealOnly, vpam::AngleMode::RAD);
        check(!(r.status == MathEngineStatus::Ok && r.setKind == SolutionSetKind::NoSolution &&
                r.coverage == SolveCoverage::Finite),
              "root x=" + K + " reported as no solution, complete");
    }
}

// An error that unwinds an evaluation left Giac pointing at an argument that was destroyed,
// and the next error message read it. Few functions of Giac throw, so one is made here.
giac::gen throwing(const giac::gen&, const giac::context*) { throw std::runtime_error("thrown"); }
const char kThrowing[] = "numos_throwing";
const giac::unary_function_eval kThrows(0, &throwing, kThrowing);
const giac::unary_function_ptr kThrowsPointer(&kThrows);

void errorStateAfterAnException() {
    giac::context ctx;
    const giac::gen inner = giac::symbolic(&kThrowsPointer, giac::gen(1));
    for (const bool numeric : {false, true}) {
        bool thrown = false;
        try {
            const giac::gen outer = giac::symbolic(giac::at_sin, inner);
            if (numeric) outer._SYMBptr->evalf(1, &ctx);
            else outer._SYMBptr->eval(1, &ctx);
        } catch (const std::runtime_error&) {
            thrown = true;
        }
        const std::string how = numeric ? "evalf" : "eval";
        check(thrown, how + " of a throwing function");
        check(!giac::last_evaled_argptr(&ctx) && !giac::last_evaled_function_name(&ctx),
              "error state after " + how);
    }
}

// The division of -2^31 by -1 ended in SIGFPE: solve() met it in a minimal polynomial.
void smallestIntByMinusOne() {
    const giac::gen smallest(int(0x80000000u)), minus(-1);
    check(giac::rdiv(smallest, minus, giac::context0).print(giac::context0) == "2147483648", "-2^31 / -1");
    check(giac::is_exactly_zero(smallest % minus), "-2^31 % -1");
    check((-smallest).print(giac::context0) == "2147483648", "-(-2^31)");
}

// 1/(-(x+1)) printed as "-1x+1)" and 1/(a/b) as "1/a/b".
void reciprocalPrints() {
    giac::context ctx;
    const auto read = [&](const char* text) { return giac::gen(std::string(text), &ctx); };
    const giac::gen a = read("a"), b = read("b"), sum = read("x+1");
    const auto wrap = [](const giac::unary_function_ptr* op, const giac::gen& g) {
        return giac::gen(giac::symbolic(op, g));
    };
    const giac::gen quotient = wrap(giac::at_division, giac::makesequence(a, b));
    const giac::gen inverses[] = {
        wrap(giac::at_inv, wrap(giac::at_neg, sum)),
        wrap(giac::at_inv, wrap(giac::at_neg, quotient)),
        wrap(giac::at_inv, quotient),
    };
    for (const auto& inverse : inverses) {
        for (const giac::gen& value :
             {inverse, wrap(giac::at_prod, giac::makesequence(b, inverse))}) {
            const std::string text = value.print(&ctx);
            const giac::gen again(text, &ctx);
            const giac::gen rest = giac::_simplify(
                giac::gen(giac::symbolic(giac::at_binary_minus, giac::makesequence(value, again))), &ctx);
            check(std::count(text.begin(), text.end(), '(') == std::count(text.begin(), text.end(), ')') &&
                      giac::is_exactly_zero(rest),
                  "reciprocal printed as " + text);
        }
    }
}

// With complex numbers (-8)^(1/3) is the principal value, and beside a unit it is too.
void quantityDomain() {
    auto expression = vpam::makeRow();
    auto base = vpam::makeRow();
    static_cast<vpam::NodeRow*>(base.get())->appendChild(vpam::makeOperator(vpam::OpKind::Sub));
    static_cast<vpam::NodeRow*>(base.get())->appendChild(vpam::makeNumber("8"));
    auto* row = static_cast<vpam::NodeRow*>(expression.get());
    row->appendChild(vpam::makePower(vpam::makeParen(std::move(base)),
                                     vpam::makeFraction(vpam::makeNumber("1"), vpam::makeNumber("3"))));
    units::Atom metre;
    metre.unit = units::UnitId(1);
    row->appendChild(vpam::makeUnit(metre));
    auto& calculation = CalculationEngine::instance();
    calculation.setDomain(SolveDomainPolicy::RealOnly);
    const auto real = calculation.evaluate(expression.get(), vpam::AngleMode::RAD);
    check(real.status == MathEngineStatus::Ok && real.exactText == "-2", "real cube root beside m: " + real.exactText);
    calculation.setDomain(SolveDomainPolicy::RealAndComplex);
    const auto complex = calculation.evaluate(expression.get(), vpam::AngleMode::RAD);
    check(complex.quantityError == quantity::Error::ComplexPending,
          "principal cube root beside m: " + complex.exactText);
    calculation.setDomain(SolveDomainPolicy::RealOnly);
}

// In complex mode these did not end. 3 s together on a desktop.
void complexNestedRadical() {
    const std::string K = "sqrt(10^18+1)+1/7";
    std::vector<std::pair<std::string, std::string>> given{
        {"x+sqrt(x-sqrt(10^18+1))", K + "+sqrt(" + K + "-sqrt(10^18+1))"}};
    for (const std::string C : {"10^12*sqrt(2)", "10^8*sqrt(5)", "sqrt(2)/10^12"})
        given.push_back({"x+sqrt(x-sqrt((" + C + ")^2+1)+" + C + ")", "3"});
    const auto start = std::chrono::steady_clock::now();
    for (const auto& [left, right] : given) {
        const auto r = engine().solveStructured({left, right}, "x", SolveDomainPolicy::RealAndComplex, vpam::AngleMode::RAD);
        check(r.status != MathEngineStatus::Ok || r.setKind == SolutionSetKind::NoSolution || !r.groups.empty(),
              "answered: " + left);
    }
    check(std::chrono::steady_clock::now() - start < std::chrono::seconds(120), "complex nested radicals end");
}

// Each has a root, the left side there is the right one. "No solution" was called complete.
void rootsNotToBeDenied() {
    const auto solve = [](const std::string& left, const std::string& right) {
        return engine().solveStructured({left, right}, "x", SolveDomainPolicy::RealOnly, vpam::AngleMode::RAD);
    };
    // The elimination finds nothing, or rootof() stands for a wrong number.
    for (const auto& [left, right] : std::vector<std::pair<std::string, std::string>>{
             {"x+(x+3*sqrt(5))^(1/3)", "10^12*sqrt(5)+5+((10^12*sqrt(5)+5)+3*sqrt(5))^(1/3)"},
             {"1/sqrt(x-10^6*sqrt(3))", "1/sqrt((10^24*sqrt(3)+1)-10^6*sqrt(3))"}}) {
        const auto r = solve(left, right);
        check(r.status != MathEngineStatus::Ok || r.setKind != SolutionSetKind::NoSolution ||
                  r.coverage != SolveCoverage::Finite,
              "no solution is not complete: " + left);
    }
    // The form made to test them had sqrt(c*pi^2) as a decimal.
    const auto both = solve("x^2+10^12*pi*x", "(sqrt(2)+pi)^2+10^12*pi*(sqrt(2)+pi)");
    check(both.status == MathEngineStatus::Ok && both.groups.size() == 2, "both roots: " + both.rawExactText);
}

void angles() {
    using vpam::AngleMode;
    auto& e = engine();
    vpam::NodePtr sine = vpam::makeRow(), turn = vpam::makeRow(), polar = vpam::makeRow();
    const auto put = [](vpam::NodePtr& row, vpam::NodePtr node) {
        static_cast<vpam::NodeRow*>(row.get())->appendChild(std::move(node));
    };
    put(sine, vpam::makeFunction(vpam::FuncKind::Sin, vpam::makeNumber("30")));
    put(turn, vpam::makeFunction(vpam::FuncKind::ArcTan, vpam::makeNumber("1")));
    auto call = vpam::makeCall("Pol");
    for (int i = 0; i < 2; ++i)
        static_cast<vpam::NodeCall*>(call.get())->appendArgument(vpam::makeNumber("1"));
    put(polar, std::move(call));
    auto& calculation = CalculationEngine::instance();
    for (int i = 0; i < 4; ++i) {
        const bool degrees = i & 1;
        ask(degrees ? AngleMode::DEG : AngleMode::RAD);
        const auto global = angleMode();
        const std::string unit = degrees ? " in degrees" : " in radians";
        const auto is = [&](const std::string& got, const char* deg, const char* rad, const char* what) {
            check(got == (degrees ? deg : rad), what + unit + ": " + got);
        };
        is(e.evaluate("asin(1)", g_angle).exactText, "90", "pi/2", "evaluate");
        is(e.simplify("asin(1)", g_angle).exactText, "90", "pi/2", "simplify");
        is(evaluated("sin(30)").base.exactText, "1/2", "sin(30)", "evaluateStructured");
        is(e.transformStructured(AlgebraTransform::Simplify, "cos(180)", g_angle).base.exactText,
           "-1", "cos(180)", "transform");
        is(calculation.evaluate(sine.get(), g_angle).exactText, "1/2", "sin(30)", "Calculation");
        is(calculation.evaluate(turn.get(), g_angle).exactText, "45", "pi/4", "Calculation atan");
        const auto both = calculation.evaluate(polar.get(), g_angle);
        is(both.second ? both.second->exactText : "none", "45", "pi/4", "Pol");
        const auto quantity = quantity::evaluate(sine.get(), nullptr, nullptr, g_angle);
        is(quantity.value.coefficient, "1/2", "sin(30)", "Quantity");
        double y = 0;
        const auto curve = e.compileNumeric("sin(x)", "x", true, g_angle);
        const bool one = e.evaluateNumeric(curve, 90, y, g_angle);
        check(one && std::fabs(y - (degrees ? 1 : std::sin(90.0))) < 1e-9, "a curve" + unit);
        const auto plane = e.compileNumeric2D("sin(x)+y", "x", "y", g_angle);
        const bool two = e.evaluateNumeric2D(plane, 90, 1, y, g_angle);
        check(two && std::fabs(y - 1 - (degrees ? 1 : std::sin(90.0))) < 1e-9, "a relation" + unit);
        const auto family = e.solveStructured({"sin(x)", "1/2"}, "x", SolveDomainPolicy::RealOnly, g_angle);
        is(family.families.empty() ? "none" : family.families[0].period, "360", "2*pi", "solve");
        check(e.periodicAnswerCurrent(family, g_angle) && !e.periodicAnswerCurrent(family, global),
              "an answer belongs to the mode it was made in");
        e.assign("Q", "asin(1)", g_angle);
        is(e.evaluate("Q", g_angle).exactText, "90", "pi/2", "assign");
        check(angleMode() == global, "the global setting is untouched");
    }
}

// Every quantity that the quantity code makes follows the contract.
void quantities() {
    int made = 0, points = 0, uncertain = 0;
    std::string wrong;
    const auto keep = [&](const quantity::Analysis& analysis, const char* what) {
        if (analysis.error != quantity::Error::None) return;
        ++made;
        points += analysis.value.role == quantity::Value::Role::TemperaturePoint;
        uncertain += bool(analysis.value.uncertainty);
        VariableValue value;
        value.name = 'A';
        value.scalar.ok = false;
        value.quantity = std::make_shared<const quantity::Value>(analysis.value);
        auto request = ask(EvaluateOp{one()});
        request.context.variables.values = {value};
        if (validate(request) != MathErrorCode::None) wrong += std::string(" ") + what;
    };
    const auto product = [](vpam::NodePtr first, vpam::NodePtr second) {
        auto out = vpam::makeRow();
        auto* row = static_cast<vpam::NodeRow*>(out.get());
        row->appendChild(std::move(first));
        row->appendChild(std::move(second));
        return out;
    };
    const auto measured = [&](uint32_t source, const units::Atom& atom) {
        return product(vpam::makeMeasurement(vpam::makeNumber("9.81"), vpam::makeNumber("0.02"), source),
                       vpam::makeUnit(atom));
    };
    for (const auto& definition : units::kDefinitions)
        for (int role = 0; role < 3; ++role) {
            units::Atom atom;
            atom.unit = definition.id;
            atom.role = units::TemperatureRole(role);
            if (!units::valid(atom)) continue;
            keep(quantity::evaluate(product(vpam::makeNumber("5"), vpam::makeUnit(atom)).get(), nullptr,
                                    nullptr, vpam::AngleMode::RAD), definition.key);
            const auto uncertainValue = measured(1, atom);
            keep(quantity::evaluate(uncertainValue.get(), nullptr, nullptr, vpam::AngleMode::RAD), definition.key);
            const auto ratio = vpam::makeFraction(measured(3, atom), measured(2, atom));
            keep(quantity::evaluate(ratio.get(), nullptr, nullptr, vpam::AngleMode::RAD), definition.key);
        }
    for (unsigned id = 1; id < 400; ++id) {
        units::ReferenceAtom reference;
        reference.reference = units::ReferenceId(id);
        if (!units::valid(reference)) continue;
        const auto node = vpam::makeQuantityReference(reference);
        keep(quantity::evaluate(node.get(), nullptr, nullptr, vpam::AngleMode::RAD), "constant");
    }
    std::printf("quantities: %d made, %d temperature points, %d uncertain\n", made, points, uncertain);
    check(wrong.empty(), "quantities outside the contract:" + wrong);
    check(made > 100 && points && uncertain > 50, "quantities of many units were made");
}

// A stored value stays the same number when the mode changes.
void storedValues() {
    using vpam::AngleMode;
    const auto DEG = AngleMode::DEG, RAD = AngleMode::RAD;
    auto& calculation = CalculationEngine::instance();
    const auto of = [](vpam::FuncKind kind, vpam::NodePtr argument) {
        auto row = vpam::makeRow();
        static_cast<vpam::NodeRow*>(row.get())->appendChild(vpam::makeFunction(kind, std::move(argument)));
        return row;
    };
    const auto third = [] { return vpam::makeFraction(vpam::makeNumber("1"), vpam::makeNumber("3")); };
    const auto near = [](const CalculationEvaluation& value, double expected) {
        return value.ok() && std::fabs(std::strtod(value.approximateText.c_str(), nullptr) - expected) < 1e-9;
    };
    std::vector<vpam::NodePtr> inputs;
    inputs.push_back(of(vpam::FuncKind::ArcSin, third()));
    inputs.push_back(of(vpam::FuncKind::ArcTan, vpam::makeNumber("2")));
    inputs.push_back(of(vpam::FuncKind::Sin, vpam::makeNumber("20")));
    inputs.push_back(of(vpam::FuncKind::Cos, of(vpam::FuncKind::ArcTan, vpam::makeNumber("2"))));
    inputs.push_back(of(vpam::FuncKind::Sin, vpam::makeVariable('x')));
    const auto ans = vpam::makeVariable(vpam::VAR_ANS), memory = vpam::makeVariable('B');
    for (const auto& input : inputs)
        for (const auto from : {DEG, RAD}) {
            const auto to = from == DEG ? RAD : DEG;
            ask(from);
            const auto value = calculation.evaluate(input.get(), from);
            const double number = std::strtod(value.approximateText.c_str(), nullptr);
            check(calculation.commitResultAns(value, nullptr) && calculation.storeAns('B'),
                  "a result is stored: " + value.exactText);
            check(calculation.evaluate(ans.get(), from).exactText == value.exactText,
                  "Ans is written as before in its own mode: " + value.exactText);
            if (input == inputs.back()) continue;
            const auto other = calculation.evaluate(ans.get(), to);
            check(near(other, number) && near(calculation.evaluate(memory.get(), to), number),
                  value.exactText + " in the other mode is " + other.exactText + " = " + other.approximateText);
            // Stored again in the other mode and read back in the first.
            check(calculation.commitResultAns(other, nullptr) &&
                      near(calculation.evaluate(ans.get(), from), number),
                  value.exactText + " survives the way there and back");
        }
    check(engine().inAngleMode("sin(x)", DEG, RAD) != "sin(x)" &&
              engine().inAngleMode("x^2+sinh(x)", DEG, DEG) == "x^2+sinh(x)" &&
              engine().inAngleMode("sqrt(2)", DEG, RAD) == "sqrt(2)",
          "only trigonometry is rewritten");
    // Through the file, also one of the first version, without a mode in it.
    const auto folder = std::filesystem::temp_directory_path() / "numos_giac_contract_test";
    std::filesystem::create_directories(folder);
    LittleFS.setRoot(folder.string().c_str());
    ask(DEG);
    const auto value = calculation.evaluate(inputs[0].get(), DEG);
    const bool saved = LittleFS.begin(true) && calculation.commitResultAns(value, nullptr) &&
                       calculation.saveExactValues();
    const auto readBack = [&](vpam::AngleMode mode) {
        ask(mode);
        const auto seven = calculation.evaluate(vpam::makeNumber("7").get(), mode);
        return calculation.commitResultAns(seven, nullptr) && calculation.loadExactValues(mode);
    };
    check(saved && readBack(RAD) && near(calculation.evaluate(ans.get(), RAD), 19.47122063449069),
          "the file keeps the mode");
    const auto path = folder / "exact.dat";
    std::string data;
    {
        std::ifstream in(path, std::ios::binary);
        data.assign(std::istreambuf_iterator<char>(in), {});
    }
    data[3] = '1';
    for (size_t at = 4; at + 11 <= data.size();
         at += 7 + uint8_t(data[at]) + 256 * uint8_t(data[at + 1]))
        data[at + 2] &= ~0x40;
    uint32_t sum = 2166136261u;
    for (size_t i = 0; i + 4 < data.size(); ++i) sum = (sum ^ uint8_t(data[i])) * 16777619u;
    for (int i = 0; i < 4; ++i) data[data.size() - 4 + i] = char(sum >> (8 * i));
    std::ofstream(path, std::ios::binary) << data;
    check(readBack(DEG) && near(calculation.evaluate(ans.get(), DEG), 19.47122063449069) &&
              readBack(RAD) && near(calculation.evaluate(ans.get(), RAD), 0.339836909454122),
          "a file without a mode is read in the current one");
    std::filesystem::remove_all(folder);
}

// The snapshot of the variables that a request takes with it.
void snapshots() {
    using vpam::AngleMode;
    const auto DEG = AngleMode::DEG, RAD = AngleMode::RAD;
    auto& calculation = CalculationEngine::instance();
    const auto result = [](const char* text, AngleMode mode) {
        CalculationEvaluation out;
        const auto raw = engine().evaluateStructured(text, true, mode);
        out.status = raw.base.status;
        out.exactText = raw.base.exactText;
        out.angle = mode;
        out.reusePolicy = ResultReusePolicy::FullyRoundTrippable;
        out.exactValValid = raw.hasTree && raw.tree.kind != K::Decimal &&
                            CalculationEngine::resultTreeToExactVal(raw.tree, out.exactVal);
        return out;
    };
    const auto in = [&](const VariableSnapshot& variables, char name) {
        const auto& all = variables.values;
        const auto at = std::find_if(all.begin(), all.end(),
                                     [&](const VariableValue& value) { return value.name == name; });
        return at == all.end() ? VariableValue{} : *at;
    };
    const auto accepted = [&](const VariableSnapshot& variables, AngleMode mode) {
        auto request = ask(EvaluateOp{one()});
        request.context.angle = mode;
        request.context.variables = variables;
        return validate(request) == MathErrorCode::None;
    };
    const auto ans = vpam::makeVariable(vpam::VAR_ANS);
    const auto folder = std::filesystem::temp_directory_path() / "numos_giac_snapshot_test";
    std::filesystem::create_directories(folder);
    LittleFS.setRoot(folder.string().c_str());

    enum Scalar { Exact, Approximate, None };
    const struct {
        const char* text;
        Scalar scalar;
        double number;   // in the mode of the text
    } cases[] = {
        {"7", Exact, 7}, {"-5/6", Exact, -5.0 / 6}, {"0", Exact, 0},
        {"2^100", Approximate, 1267650600228229401496703205376.0},
        {"-1/2^100", Approximate, -1 / 1267650600228229401496703205376.0},
        {"9223372036854775807", Approximate, 9223372036854775807.0},
        {"sqrt(2)", Approximate, 1.4142135623730951}, {"pi", Approximate, 3.141592653589793},
        {"sqrt(2)+1/3", Approximate, 1.7475468957064285}, {"0.1", Approximate, 0.1},
        {"exp(-60)", Approximate, 8.7565107626965204e-27},
        {"asin(1/3)", Approximate, 19.471220634490692}, {"sin(20)", Approximate, 0.3420201433256687},
        {"10^400", None, 0}, {"1+i", None, 0}, {"[[1,2],[3,4]]", None, 0}, {"x+1", None, 0},
        {"sin(x)", None, 0}, {"-infinity", None, 0}};
    for (const auto& c : cases) {
        const auto value = result(c.text, DEG);
        check(value.ok() && calculation.commitResultAns(value, value.exactValValid ? &value.exactVal : nullptr),
              std::string("a result for the snapshot: ") + c.text);
        for (const auto mode : {DEG, RAD}) {
            const auto variables = calculation.snapshot(mode);
            const auto got = in(variables, vpam::VAR_ANS);
            const bool scalar = c.scalar == None ? !got.scalar.ok
                : c.scalar == Exact ? got.scalarIsExact && got.scalar.toDouble() == c.number
                : got.scalar.approximate && std::fabs(got.scalar.approxVal - c.number) <=
                                                8 * std::fabs(c.number) * 2.220446049250313e-16;
            check(accepted(variables, mode) && scalar && !got.quantity &&
                      (mode == RAD || got.exactText == value.exactText),
                  std::string("the snapshot of ") + c.text + ": " + got.exactText);
            if (c.scalar != Approximate) continue;
            const auto read = calculation.evaluate(ans.get(), mode, variables);
            const double number = std::strtod((read.approximateText.empty() ? read.exactText
                                                                            : read.approximateText).c_str(), nullptr);
            check(read.ok() && std::fabs(number - c.number) <= 1e-9 * std::fabs(c.number),
                  std::string("read back from the snapshot: ") + c.text + " = " + read.exactText);
        }
    }

    // A change after the request does not reach it, and nothing stays in the engine.
    const auto set = [&](const char* text) {
        const auto value = result(text, RAD);
        return calculation.commitResultAns(value, value.exactValValid ? &value.exactVal : nullptr) &&
               calculation.storeAns('A');
    };
    const auto a = vpam::makeVariable('A');
    check(set("sqrt(3)"), "A is stored");
    const auto before = calculation.snapshot(RAD);
    check(set("5"), "A is stored again");
    check(calculation.evaluate(a.get(), RAD, before).exactText == "sqrt(3)" &&
              calculation.evaluate(a.get(), RAD).exactText == "5" &&
              calculation.evaluate(a.get(), RAD, before).exactText == "sqrt(3)",
          "a request keeps the variables it was made with");
    check(!calculation.evaluate(a.get(), RAD, VariableSnapshot{}).ok(),
          "a variable that is not in the snapshot has no value");

    // A quantity travels whole.
    units::Atom metre;
    for (const auto& definition : units::kDefinitions)
        if (std::string(definition.key) == "metre") metre.unit = definition.id;
    auto length = vpam::makeRow();
    static_cast<vpam::NodeRow*>(length.get())->appendChild(vpam::makeNumber("5"));
    static_cast<vpam::NodeRow*>(length.get())->appendChild(vpam::makeUnit(metre));
    const auto five = calculation.evaluate(length.get(), RAD);
    check(five.quantity && calculation.commitResultAns(five, nullptr), "a quantity is stored");
    const auto withUnit = calculation.snapshot(RAD);
    check(accepted(withUnit, RAD) && in(withUnit, vpam::VAR_ANS).quantity == five.quantity &&
              !in(withUnit, vpam::VAR_ANS).scalar.ok && set("1") &&
              calculation.evaluate(ans.get(), RAD, withUnit).quantity,
          "a quantity in the snapshot");
    // An application that reads A as a number must not see the value from before.
    const auto twice = [&] {
        calculation.syncVariables(RAD);
        return engine().evaluateStructured("2*A", true, RAD).base;
    };
    const auto number = twice();
    check(number.exactText == "2" && calculation.commitResultAns(five, nullptr) &&
              calculation.storeAns('A') && !twice().ok() && set("4") && twice().exactText == "8",
          "a quantity in A leaves no older number there");

    // The engine is asked once for each text, and not at all for a rational one.
    struct Reader final : ExactTextReader {
        int asked = 0;
        std::string inAngleMode(const std::string& text, AngleMode, AngleMode) override {
            ++asked;
            return "other " + text;
        }
        std::optional<double> realNumber(const std::string&, AngleMode) override {
            ++asked;
            return 0.25;
        }
    } reader;
    auto& scalars = vpam::VariableManager::instance();
    VariableStore store(scalars);
    scalars.resetAll();
    store.snapshot(RAD, reader);
    const auto third = vpam::ExactVal::fromFrac(1, 3);
    const bool rational = store.rotateAns({"1/3", RAD}, &third) && (store.snapshot(RAD, reader), !reader.asked);
    const bool once = store.rotateAns({"sin(1/3)", RAD}, nullptr) &&
                      (store.snapshot(RAD, reader), store.snapshot(RAD, reader), reader.asked == 1) &&
                      (store.snapshot(DEG, reader), store.snapshot(DEG, reader), reader.asked == 2);
    check(rational && once && in(store.snapshot(DEG, reader), vpam::VAR_ANS).exactText == "other sin(1/3)" &&
              in(store.snapshot(RAD, reader), vpam::VAR_PREANS).exactText == "1/3" && reader.asked == 2,
          "an answer about a text is kept");
    // The scalar was changed by somebody else: the text beside it is not used.
    scalars.setVariable(vpam::VAR_ANS, vpam::ExactVal::fromFrac(-6, 4));
    check(in(store.snapshot(RAD, reader), vpam::VAR_ANS).exactText == "-3/2", "the scalar wins");
    for (const auto& scalar : {vpam::ExactVal::fromRadical(2, 3), vpam::ExactVal::fromPi(1, 6),
                               vpam::ExactVal::fromE(2, 3), vpam::ExactVal::makeError("Math ERROR"),
                               vpam::ExactVal::fromDouble(1e300), vpam::ExactVal::fromDouble(0.125)}) {
        scalars.setVariable('B', scalar);
        check(accepted(store.snapshot(RAD, reader), RAD),
              "a scalar alone: " + in(store.snapshot(RAD, reader), 'B').exactText);
    }
    // Every text of a number that the store makes, alone or from the engine. The texts of
    // both are those of C, so -0 and 1e-05 are among them.
    for (const double number : {0.5, -0.0, 0.0, 1.0, -3.0, 1e5, 1e-5, 123456.75, 1e15, 1e16, 1e17, -1e20, 1.0 / 3,
                                1e100, DBL_MAX, -DBL_MAX, DBL_MIN, 5e-324, HUGE_VAL, -HUGE_VAL, std::nan("")}) {
        vpam::ExactVal scalar;
        scalar.approximate = true;
        scalar.approxVal = number;
        scalars.setVariable('B', scalar);
        for (const auto mode : {DEG, RAD})
            check(accepted(store.snapshot(mode, reader), mode),
                  "S1-NUMBERS: a rounded scalar alone: " + in(store.snapshot(mode, reader), 'B').exactText);
    }
    for (const char* text : {"0.5", "evalf(1/3)", "evalf(-2)", "0.0", "-0.0", "1e5", "1e-5", "1.5e20", "evalf(10^20)",
                             "evalf(-10^300)", "evalf(2^-1070)", "evalf(1/3)*10^12", "1e400", "10^400*1.0", "1/0",
                             "-1/0", "0/0", "1/(-2)", "007", "-(1/2)", "10^30/7", "evalf(1+i)", "evalf(pi)*10^9",
                             "2^31*1.0", "1.0", "6/4", "-0"}) {
        const auto value = result(text, RAD);
        if (!calculation.commitResultAns(value, value.exactValValid ? &value.exactVal : nullptr)) continue;
        for (const auto mode : {DEG, RAD}) {
            const auto variables = calculation.snapshot(mode);
            check(accepted(variables, mode), std::string("S1-NUMBERS: what the engine gives for ") + text + ": " +
                                                 in(variables, vpam::VAR_ANS).exactText);
        }
        if (std::getenv("NUMOS_SHOW")) std::printf("%s -> %s\n", text, in(calculation.snapshot(RAD), vpam::VAR_ANS).exactText.c_str());
    }
    // A fraction whose parts no double can hold, though the fraction itself fits. When the
    // snapshot is refused, every request after it is refused too, also after a restart.
    const std::string power(309, '0');
    const struct { const char* text; std::string stored; } fractions[] = {
        {"10^308/(10^309+1)", "1" + power.substr(1) + "/1" + power.substr(1) + "1"},   // 0.1
        {"1/10^309", "1/1" + power},
        {"-7/10^310", "-7/1" + power + "0"},
        {"1/10^400", "1/1" + std::string(400, '0')},
        {"(10^309+1)/10^308", "1" + power.substr(1) + "1/1" + power.substr(1)}};
    for (const auto& c : fractions) {
        const auto value = result(c.text, RAD);
        check(calculation.commitResultAns(value, value.exactValValid ? &value.exactVal : nullptr) &&
                  in(calculation.snapshot(RAD), vpam::VAR_ANS).exactText == c.stored,
              std::string("a long fraction is stored: ") + c.text);
        VariableSnapshot alone;   // PreAns is the fraction before
        alone.values = {in(calculation.snapshot(RAD), vpam::VAR_ANS)};
        check(accepted(alone, RAD),
              std::string("S1-T06: the store makes a snapshot that validate() refuses: ") + c.text);
    }
    // The edges of it: what is stored, and the number that goes with it. HUGE_VAL: none.
    const auto ten = [](int zeros) { return "1" + std::string(zeros, '0'); };
    const auto sevens = [](int digits) { return std::string(digits, '7'); };
    char largest[400], above[400];
    std::snprintf(largest, sizeof largest, "%.0f", DBL_MAX);
    std::snprintf(above, sizeof above, "2%.308s", largest + 1);
    const struct { std::string text; double number; } edges[] = {
        {"1/" + ten(308), 1e-308}, {"1/" + ten(309), 1e-309}, {"-7/" + ten(310), -7e-310},
        {"3/" + ten(323), 3e-323}, {"3/" + ten(324), 5e-324}, {"1/" + ten(324), 0.0}, {"-1/" + ten(400), 0.0},
        {"1/" + ten(4000), 0.0}, {ten(400) + "/3", HUGE_VAL}, {"-" + ten(400) + "/3", HUGE_VAL}, {ten(309), HUGE_VAL},
        {ten(309) + "/7", 1.4285714285714286e308}, {"-" + ten(309) + "/7", -1.4285714285714286e308},
        {ten(309) + "/3", HUGE_VAL}, {ten(700) + "/" + sevens(350), HUGE_VAL}, {ten(700) + "/" + sevens(400), 1.2857142857142857e300},
        {sevens(400) + "/" + ten(400), 0.7777777777777778}, {"-" + sevens(400) + "/" + ten(401), -0.07777777777777778},
        {sevens(400) + "/" + ten(715), 7.777777777777778e-316}, {ten(1000) + "/" + ten(692), 1e308},
        {largest, DBL_MAX}, {std::string("-") + largest, -DBL_MAX}, {above, HUGE_VAL},
        {std::string(largest) + "/" + largest, 1.0}, {std::string(above) + "/" + above, 1.0},
        {"1/" + std::string(largest), 5.56268464626800346e-309}, {"999999999999999999/" + ten(309), 1e-291},
        {"1234567890123456789/3", 411522630041152256.0}, {"1/1234567890123456789", 8.100000072900001e-19}};
    const auto goes = [&](const VariableValue& value, const std::string& text, double number) {
        const auto& scalar = value.scalar;
        VariableSnapshot alone;
        alone.values = {value};
        const double off = std::max(4 * DBL_EPSILON * std::fabs(number), number == 0 ? 0 : 5e-324);
        return value.exactText == text && accepted(alone, RAD) && !value.scalarIsExact &&
               (number == HUGE_VAL ? !scalar.ok
                                   : scalar.ok && scalar.approximate && std::fabs(scalar.approxVal - number) <= off);
    };
    for (const auto& c : edges) {
        const std::string what = c.text.substr(0, 12) + "... (" + std::to_string(c.text.size()) + ")";
        reader.asked = 0;
        const bool kept = store.rotateAns({c.text, RAD}, nullptr);
        const auto value = in(store.snapshot(DEG, reader), vpam::VAR_ANS);
        check(kept && goes(value, c.text, c.number) && !reader.asked,
              "S1-T06: the number of " + what + ": " + std::to_string(value.scalar.ok) + " " +
                  std::to_string(value.scalar.approxVal));
        // A file from before the repair: the scalar beside the text is a wrong 0, or an
        // older value. The text says what was stored.
        vpam::ExactVal zero;
        zero.approximate = true;
        for (const auto& wrong : {zero, vpam::ExactVal::fromInt(0), vpam::ExactVal::fromFrac(2, 3)}) {
            const bool saved = store.store('C', {c.text, RAD}, &wrong) && store.save() && scalars.saveToFlash();
            scalars.setVariable('C', vpam::ExactVal::fromInt(9));
            VariableStore restarted(scalars);
            const bool loaded = scalars.loadFromFlash() && restarted.load(RAD);
            check(saved && loaded && goes(in(restarted.snapshot(RAD, reader), 'C'), c.text, c.number) &&
                      accepted(restarted.snapshot(RAD, reader), RAD),
                  "S1-T06: after a restart, beside a wrong number: " + what);
        }
    }
    std::filesystem::remove_all(folder);
}
// factor() over an extension with pi inside gave gcd() expressions of its own internal
// polynomials: the program ended with a null pointer.
void gcdOfInternalForm() {
    const std::string u = "(x^2+100*sqrt(pi))";
    for (const auto domain : {SolveDomainPolicy::RealOnly, SolveDomainPolicy::RealAndComplex}) {
        const auto r = engine().solveStructured({"sqrt" + u + "-" + u + "^(1/3)", "0"}, "x", domain,
                                                vpam::AngleMode::RAD);
        // No root is real, the complex ones are not found: an error, never "no solution".
        check(r.status != MathEngineStatus::Ok, "a factorization that cannot be done is refused");
    }
    // Another end of the program: the solver of fractional powers called itself.
    const std::string w = "(x^3-sqrt(2)*x-1)";
    const auto deep = engine().solveStructured({w + "^(3/2)-x^3-sqrt(2)*x-1", "0"}, "x",
                                               SolveDomainPolicy::RealOnly, vpam::AngleMode::RAD);
    check(deep.status != MathEngineStatus::Ok, "a solver that does not end is stopped");
    // A third one: factor() multiplied a polynomial with terms that had no exponents.
    const std::string v = "(sqrt(2)*x^3-pi*x+e)";
    const auto bad = engine().solveStructured({"sqrt" + v + "+abs" + v, "0"}, "x",
                                              SolveDomainPolicy::RealOnly, vpam::AngleMode::RAD);
    check(bad.status != MathEngineStatus::Ok, "a malformed polynomial is refused");
    check(engine().evaluate("factor(x^2-2*sqrt(2)*x+2)", vpam::AngleMode::RAD).exactText ==
              "(x-sqrt(2))^2",
          "factorization with a root after the refusal");
}

// A series that cancels to nothing was read as if it had a first term: the program ended.
void emptySeries() {
    auto& e = engine();
    check(e.evaluate("limit((floor(x)-1)^2,x,1,1)", vpam::AngleMode::RAD).exactText == "0",
          "the limit of a power of an empty series");
    const std::string text = "sqrt(1-1/(1+atan((1+x)/(1-x))^2))";
    std::string simple = e.simplify(text.c_str(), vpam::AngleMode::RAD).exactText;
    for (size_t at = simple.find('x'); at != std::string::npos; at = simple.find('x', at + 6))
        simple.replace(at, 1, "(3/10)");
    const auto value = e.realNumber(simple, vpam::AngleMode::RAD);
    check(value && std::abs(*value - 0.73277202907) < 1e-9, "simplify() of an atan beside a root");
    // Integral and solver took the same way, the solver in degrees too.
    for (const auto angle : {vpam::AngleMode::RAD, vpam::AngleMode::DEG}) {
        e.calculus({CalculusOperation::IntegrateIndefinite, text, "x"}, {}, angle);
        const auto roots = e.solveStructured({text, "1/2"}, "x", SolveDomainPolicy::RealOnly, angle);
        check(roots.setKind != SolutionSetKind::NoSolution, "solving it has roots or no answer");
    }
}
} // namespace

// For reals b^(p/q) with an odd q is the real root; with complex numbers the principal value.
void oddRoots() {
    const auto value = [](const char* text, const char* wanted) {
        const auto r = engine().simplify(text, vpam::AngleMode::RAD);
        check(r.ok() && r.exactText == wanted, std::string(text) + " is " + wanted + ": " + r.exactText + r.diagnostic);
    };
    value("(-8)^(1/3)", "-2");
    value("(-8)^(2/3)", "4");
    value("(-8)^(-1/3)", "-1/2");
    value("(-8)^(2/6)", "-2");
    value("surd(-8,3)-(-8)^(1/3)", "0");
    value("abs(x^(1/3)+1)", "abs(x^(1/3)+1)");   // Giac took x^(1/3) for positive
    value("sign(x^(1/3))", "sign(x^(1/3))");
    value("abs(x^(1/3))", "abs(x)^(1/3)");
    value("(x^(1/3))^3", "x");
    value("(x^2)^(1/6)", "abs(x)^(1/3)");
    value("limit((x^(1/3)+2)/(x+8),x=-8)*24/8^(1/3)", "1");
    value("limit((x+8)/(x^(1/3)+2),x=-8)", "12");
    value("limit((x^3+1)^(1/3)-x,x=-infinity)", "0");
    const auto number = [](const char* text, double wanted) {
        const auto r = engine().simplify(text, vpam::AngleMode::RAD);
        const std::string& shown = r.approximateText.empty() ? r.exactText : r.approximateText;
        check(r.ok() && std::fabs(std::strtod(shown.c_str(), nullptr) - wanted) < 1e-9,
              std::string(text) + ": " + shown + r.diagnostic);
    };
    number("limit(x^(1/3),x=-8)", -2);
    TaylorRequest at;
    at.expression = "x^(1/3)";
    at.center = "-8";
    at.order = 1;
    const auto terms = engine().taylorStructured(at, vpam::AngleMode::RAD);
    check(terms.base.ok() && terms.base.exactText == "list[-8^(1/3), 8^(1/3)/24]",
          "the terms of x^(1/3) at -8 are real: " + terms.base.exactText + terms.base.diagnostic);
    const auto principal = engine().simplify("(-8)^(1/3)", vpam::AngleMode::RAD, SolveDomainPolicy::RealAndComplex);
    check(principal.ok() && principal.exactText == "i*sqrt(3)+1", "the principal value: " + principal.exactText);
    const auto even = engine().simplify("(-8)^(1/2)", vpam::AngleMode::RAD);
    check(even.ok() && even.exactText.find('i') != std::string::npos, "an even root is not real: " + even.exactText);
    // A curve of the Grapher.
    const auto curve = engine().compileNumeric("x^(1/3)", "x", true, vpam::AngleMode::RAD);
    double y = 0;
    check(engine().evaluateNumeric(curve, -8, y, vpam::AngleMode::RAD) && std::fabs(y + 2) < 1e-12,
          "the curve of x^(1/3) at -8: " + std::to_string(y));
}

// QA of c33c20e1: values that the real odd root must not change.
void oddRootsQa() {
    const auto run = [](const char* text) { return engine().simplify(text, vpam::AngleMode::RAD); };
    const auto shown = [](const MathEngineResult& r) { return r.exactText + " | " + r.approximateText; };
    // A principal sixth root squared is the principal cube root: not real for a negative radicand.
    for (const char* text : {"((1-sqrt(2))^(1/6))^2", "sqrt(2-pi)^(2/3)"}) {
        const auto r = run(text);
        check(r.ok() && r.approximateText.find('i') != std::string::npos,
              std::string(text) + " is not real: " + shown(r));
    }
    // The areas of positive functions that diverge at 0 are +infinity, or refused.
    for (const char* text : {"int(x^(-4/3),x,0,1)", "int(x^(-4/3),x,-infinity,infinity)",
                             "int((2*x+1)^(-4/3),x,-1/2,0)"}) {
        const auto r = run(text);
        check(!r.ok() || r.exactText.find("infinity") != std::string::npos || r.exactText == "oo",
              std::string(text) + " diverges: " + shown(r));
    }
    const auto limit = [&](const char* text, double wanted) {
        const auto r = run(text);
        const std::string& number = r.approximateText.empty() ? r.exactText : r.approximateText;
        check(r.ok() && std::fabs(std::strtod(number.c_str(), nullptr) - wanted) < 1e-9,
              std::string(text) + " is " + std::to_string(wanted) + ": " + shown(r));
    };
    limit("limit((8*x)^(1/3)/x^(1/3),x=0)", 2);
    limit("limit(sin(x)^(1/3)/x^(1/3),x=0)", 1);
    const auto up = run("limit(x^(-1/3),x=0,1)");
    check(up.ok() && up.exactText == "+infinity", "limit(x^(-1/3),x=0,1) is +infinity: " + shown(up));
}

// The repair of those findings: both sides of a zero of a radicand, areas that diverge
// inside an unbounded range, principal values that Giac joins, integrals that hang.
void oddRootsRepair() {
    const auto run = [](const char* text) { return engine().simplify(text, vpam::AngleMode::RAD); };
    const auto shown = [](const MathEngineResult& r) { return r.exactText + " | " + r.approximateText; };
    const auto number = [&](const char* text, double re, double im) {
        const auto r = run(text);
        const std::string& printed = r.approximateText.empty() ? r.exactText : r.approximateText;
        char* rest = nullptr;
        const double got = std::strtod(printed.c_str(), &rest);
        const double other = *rest == '+' || *rest == '-' ? std::strtod(rest, nullptr) : 0;
        check(r.ok() && std::fabs(got - re) < 1e-9 && std::fabs(other - im) < 1e-9, std::string(text) + ": " + shown(r));
    };
    number("limit(x^(1/3)/abs(x)^(1/3),x=0,-1)", -1, 0);
    number("limit((x^(1/3))^2/(x^2)^(1/3),x=0)", 1, 0);
    number("limit((-x)^(1/3)/x^(1/3),x=0)", -1, 0);
    number("limit(atan(x^(-1/3)),x=0,-1)", -std::acos(0.0), 0);
    number("limit(exp(x^(-1/3)),x=0,-1)", 0, 0);
    const auto sides = run("limit(x^(1/3)/abs(x)^(1/3),x=0)");
    check(!sides.ok(), "a limit with two values: " + shown(sides));
    for (const char* text : {"int(x^(-2),x,-infinity,infinity)", "int(x^(-2),x,-1,infinity)",
                             "int(x^(-4/3),x,-infinity,1)", "int(x^(-4/3),x,-1,infinity)",
                             "int(1/(x^2-2*x+1),x,-infinity,infinity)", "int((x-1)^(-4/3),x,-infinity,infinity)"}) {
        const auto r = run(text);
        check(!r.ok() || r.exactText.find("infinity") != std::string::npos || r.exactText == "oo",
              std::string(text) + " diverges: " + shown(r));
    }
    number("int(1/(x^2),x,1,infinity)", 1, 0);
    number("int(x^(-2/3)/(1+x^2),x,-infinity,infinity)", 4 * std::acos(0.0), 0);
    // (pi-2)^(1/3) and (sqrt(2)-1)^(1/3), turned by 60 and 120 degrees.
    const double a = std::cbrt(2 * std::acos(0.0) - 2), b = std::cbrt(std::sqrt(2.0) - 1), s3 = std::sqrt(3.0);
    number("e^(ln(2-pi)/3)", a / 2, a * s3 / 2);
    number("sqrt(2-pi)^(2/3)", a / 2, a * s3 / 2);
    number("(1-sqrt(2))^(1/6)*(1-sqrt(2))^(1/6)", b / 2, b * s3 / 2);
    number("((i^2)^(1/6))^2", 0.5, s3 / 2);
    CalculusRequest request;
    request.operation = CalculusOperation::IntegrateIndefinite;
    CalculusDetails bounds;
    const char* slow[][3] = {{"1/(x^(-5/7)+2)", "-infinity", "1"}, {"1/((-x-27)^(-5/3)+2)", "-8", "infinity"},
                             {"1/((x+1)^(5/3)+2)", "-infinity", "10"}, {"1/((x+1)^(-4/3)+2)", "-27", "1"}};
    for (const auto& one : slow) {
        request.expression = one[0];
        bounds.lower = one[1];
        bounds.upper = one[2];
        const auto r = engine().calculus(request, bounds, vpam::AngleMode::RAD);
        check(!r.ok(), std::string(one[0]) + " is refused: " + r.exactText);
    }
    request.operation = CalculusOperation::Differentiate;
    request.expression = "(-8)^(1/3)*x";
    const auto real = engine().evaluateCalculusStructured(request, vpam::AngleMode::RAD);
    const auto complex = engine().evaluateCalculusStructured(request, vpam::AngleMode::RAD,
                                                             SolveDomainPolicy::RealAndComplex);
    check(real.ok() && (real.exactText == "-2" || real.exactText == "-8^(1/3)"), "d/dx in real mode: " + real.exactText);
    check(complex.ok() && complex.exactText.find('i') != std::string::npos, "d/dx in complex mode: " + complex.exactText);
    check(engine().verifyCalculusTutor(request, "-2", vpam::AngleMode::RAD).agreed, "the tutor, real");
    check(!engine().verifyCalculusTutor(request, "-2", vpam::AngleMode::RAD, SolveDomainPolicy::RealAndComplex).agreed,
          "the tutor, complex");
}

// A pole where an odd root is negative, and limits from one side of a zero of the radicand.
void oddRootPoles() {
    const auto run = [](const char* text) { return engine().simplify(text, vpam::AngleMode::RAD); };
    const auto shown = [](const MathEngineResult& r) { return r.exactText + " | " + r.approximateText; };
    for (const char* text : {"int(1/(x^(1/3)+2),x,-10,1)", "int(1/(x^(1/3)+2),x,1,-10)", "int(1/(x^(1/3)+2),x,-27,0)",
                             "int(1/(x^(1/5)+1),x,-3,0)", "int(1/(2*x^(1/3)+1),x,-1,1)",
                             "int(1/(x^(1/3)+2),x,-infinity,1)", "int(1/(x+8),x,-infinity,1)",
                             "int(tan(x^(1/3)),x,-8,0)", "int(1/(x^(5/3)+1),x,-infinity,0)",
                             "int(1/(x^(5/3)+1),x,-infinity,1)", "int(x^(-5/3),x,-infinity,2)"}) {
        const auto r = run(text);
        check(!r.ok() || r.exactText.find("integrate") != std::string::npos,
              std::string(text) + " diverges: " + shown(r));
    }
    const auto number = [&](const char* text, double wanted) {
        const auto r = run(text);
        const std::string& printed = r.approximateText.empty() ? r.exactText : r.approximateText;
        check(r.ok() && std::fabs(std::strtod(printed.c_str(), nullptr) - wanted) < 1e-9 &&
                  printed.find('i') == std::string::npos,
              std::string(text) + ": " + shown(r));
    };
    number("int(x^(-5/3),x,-infinity,-1)", -1.5);
    number("int(x^(-1/3),x,-1,1)", 0);
    number("int(x^(-2/3),x,-8,8)", 12);
    number("int(1/(x^(1/3)+2),x,-7,1)", 21.009479447);
    const auto limit = [&](const char* text, const char* wanted) {
        const auto r = run(text);
        check(r.ok() && r.exactText == wanted, std::string(text) + " is " + wanted + ": " + shown(r));
    };
    limit("limit(x^(-1/3),x=0,-1)", "-infinity");
    limit("limit(x^(-1/3),x=0,1)", "+infinity");
    limit("limit((x-1)^(-1/3),x=1,-1)", "-infinity");
    limit("limit(x^(-5/3),x=0,-1)", "-infinity");
    limit("limit((x+8)^(-1/5),x=-8,-1)", "-infinity");
    limit("limit(-x^(-1/3),x=0,1)", "-infinity");
    limit("limit((-x)^(-1/3),x=0,1)", "-infinity");
    limit("limit(x^(-2/3),x=0,-1)", "+infinity");
    limit("limit(x^(-1/3),x=0)", "oo");
    // A pole at the zero of the radicand: the sign is that of the function.
    limit("int((2*x)^(-4/3),x,-infinity,2)", "+infinity");
    limit("int(x^(-4/3),x,0,1)", "+infinity");
    limit("int(x^(-4/3)+ln(abs(x)),x,-1,infinity)", "+infinity");
    limit("int(1/(x-2)^2,x,infinity,0)", "-infinity");
    limit("int(x^(-5/3),x,-3,0)", "-infinity");
    limit("int(x^(-5/3),x,0,2)", "+infinity");

    // Up to infinity the singular points were searched in a long antiderivative without end.
    number("int(sqrt(abs(x))/(1+x^4),x,-infinity,infinity)", 1.700217692);
    number("int(abs(x^(1/3))/(1+x^2),x,-2,3)", 2.032245782);

    // All roots asked, where proot lost the real one among many close ones.
    const auto holds = [](const std::string& left, const std::string& right, const char* root) {
        const auto r = engine().solveStructured({left, right}, "x", SolveDomainPolicy::RealAndComplex,
                                                vpam::AngleMode::RAD);
        check(r.rawExactText.find(root) != std::string::npos,
              left + " = " + right + " has " + root + ": " + r.rawExactText);
    };
    holds("(x^(1/3)+1)^(-1/5)+x^2", "4", "1.77389461425");
    holds("(x^(1/5)+1)^(-1/5)+x^2", "4", "1.7719012792");
    holds("x*(4-x^2)^15-(1-(4-x^2)^5)^3", "0", "-2.29281935684");
}

// QA of that repair: right answers that became wrong or are refused.
void oddRootsRepairQa() {
    const auto near = [](const std::string& text, double wanted, bool ok, const std::string& shown) {
        check(ok && std::fabs(std::strtod(text.c_str(), nullptr) - wanted) < 1e-9, shown);
    };
    const auto run = [&](const char* text, double wanted) {
        const auto r = engine().simplify(text, vpam::AngleMode::RAD);
        const std::string& number = r.approximateText.empty() ? r.exactText : r.approximateText;
        near(number, wanted, r.ok() && number.find('i') == std::string::npos,
             std::string(text) + " is " + std::to_string(wanted) + ": " + r.exactText + " | " + r.approximateText);
    };
    const double pi = 2 * std::acos(0.0);
    // Convergent areas up to infinity of functions with abs(): shown as undefined.
    run("int(sqrt(abs(x))/(1+x^2),x,-infinity,infinity)", pi * std::sqrt(2.0));
    run("int(abs(x)^(1/3)/(1+x^2),x,-infinity,infinity)", 2 * pi / std::sqrt(3.0));
    run("int(sqrt(abs(x))*exp(-x^2),x,-infinity,infinity)", std::tgamma(0.75));
    run("int(sqrt(abs(x))/(1+x^2),x,-1,infinity)", 2.70893696348);
    // x^(1/3)*(x-a)^(1/3)/x^(1/3) goes to -a^(1/3); a is nearer to 0 than the first sample.
    run("limit((x*(x-1/10^4))^(1/3)/x^(1/3),x=0,1)", -std::cbrt(1e-4));
    // Convergent areas with a power of a root in the denominator: refused.
    CalculusRequest request;
    request.operation = CalculusOperation::IntegrateIndefinite;
    const struct { const char* f; const char* from; const char* to; double wanted; } areas[] = {
        {"1/(x^(5/3)+x)", "1", "infinity", 1.5 * std::log(2.0)},
        {"1/(x^(5/3)+1)", "0", "infinity", 0.6 * pi / std::sin(0.6 * pi)},
        {"x/(x^(8/3)+1)", "-infinity", "infinity", 0},
    };
    for (const auto& one : areas) {
        request.expression = one.f;
        CalculusDetails bounds;
        bounds.lower = one.from;
        bounds.upper = one.to;
        const auto r = engine().calculus(request, bounds, vpam::AngleMode::RAD);
        const std::string& number = r.approximateText.empty() ? r.exactText : r.approximateText;
        near(number, one.wanted, r.ok(), std::string(one.f) + " from " + one.from + ": " + r.exactText + " | " + r.diagnostic);
    }
}

// The path of the integral template in Calculation (evaluateStructured), against values
// found by hand or by an independent quadrature.
void oddRootIntegralPathQa() {
    const auto integral = [](const char* text, double wanted) {
        const auto r = engine().evaluateStructured(text, true, vpam::AngleMode::RAD);
        const std::string& number = r.base.approximateText.empty() ? r.base.exactText : r.base.approximateText;
        char* rest = nullptr;
        const double got = std::strtod(number.c_str(), &rest);
        check(r.base.ok() && !number.empty() && *rest == '\0' && std::fabs(got - wanted) < 1e-8,
              std::string(text) + ": " + r.base.exactText + " | " + r.base.approximateText + " | " + r.base.diagnostic);
    };
    // The answer is (b-a)*f(x), with x in it.
    integral("int((x-9)^(1/3)*cos(x),x,0,1)", -1.72020387657);
    integral("int((x-1)^(2/3)*(x-2)^(1/7),x,0,1)", -0.642074000909);
    integral("int((1-x)^(2/3)*(x-2)^(1/3),x,-8,1)", -43.1669108705);
    // A positive integrand with the answer 0.
    integral("int((1-x)^(2/3)/(1+x^2),x,-infinity,infinity)", 6.85564906694);
    integral("int((1-x)^(1/3)/(1+x^2),x,-infinity,infinity)", 1.82535678668);
    // An odd integrand: 0. "vector::reserve" now.
    integral("int(x^(1/5)*exp(-x^2),x,-8,8)", 0);
}

// Odd roots in limits from the exact leading term, and areas whose antiderivative has no
// value at an end or a jump, in radians and in degrees.
void oddRootLeadingTerms() {
    const auto limit = [](const char* text, const char* wanted) {
        const auto r = engine().evaluate(text, vpam::AngleMode::RAD);
        check(r.ok() && r.exactText == wanted, std::string(text) + " is " + wanted + ": " + r.exactText);
    };
    limit("limit((x^2+x/10^6)^(1/3)*x^(-1/5),x=0)", "0");
    limit("limit((x^2+27*x)^(1/3)/x^(1/3),x=0)", "3");
    limit("limit(x^(-1/3)-x^(-2/3),x=0)", "-infinity");
    limit("limit(x^(-1/3)-(8*x)^(-1/3),x=0,1)", "+infinity");
    limit("limit(1/(x^(1/3)-x^(1/5)),x=0,1)", "-infinity");
    limit("limit((sin(x)-x)^(-1/3),x=0,-1)", "+infinity");
    limit("limit(x^(1/3)/(x+8)^(1/3),x=-8,1)", "-infinity");
    limit("limit((x+8)^(1/3)/(x+8),x=-8)", "+infinity");
    limit("limit(((x-1)*(x-2))^(-1/3)+(x-1)^(-1/3),x=1,-1)", "0");   // the poles cancel
    limit("limit(x-10^5*x^(2/3),x=+infinity)", "+infinity");
    limit("limit(1/(x^(-1/3)+(x^2)^(-2/3)*(x^2)^(-1/5)),x=0)", "0");
    for (const auto angle : {vpam::AngleMode::RAD, vpam::AngleMode::DEG}) {
        const auto area = [&](const char* text, double wanted) {
            const auto r = engine().evaluateStructured(text, true, angle);
            const std::string& number = r.base.approximateText.empty() ? r.base.exactText : r.base.approximateText;
            char* rest = nullptr;
            const double got = std::strtod(number.c_str(), &rest);
            check(r.base.ok() && !number.empty() && *rest == '\0' && std::fabs(got - wanted) < 1e-8,
                  std::string(text) + ": " + r.base.exactText + " | " + r.base.approximateText + " | " + r.base.diagnostic);
        };
        area("int(x^(2/5)*exp(-x^2),x,0,1)", 0.494031826955);
        area("int(x^(2/3)*exp(-x^2),x,0,1)", 0.397455186922);
        area("int(x^(4/3)*exp(-x^2),x,-8,8)", 0.92771933363);
        area("int((-x)^(9/5)*exp(-x^2),x,1,0)", 0.206689756119);
        area("int((-x)^(-1/3)*(x^2-3),x,-8,8)", 0);
        area("int(sign(x)/(x^2+2*x+5),x,-infinity,infinity)", -std::atan(0.5));
        area("int(abs(x)/(1+x^2)^2,x,-infinity,infinity)", 1);
        area("int(sign(x)*exp(-x^2/2+x),x,-1,infinity)", 2.9153924529);
        for (const char* text : {"int((3*x+4)^(2/3),x,-infinity,infinity)", "int(x^(1/3)/(x-50000)^2,x,0,infinity)",
                                 "int(1/abs(x),x,-1,infinity)"}) {
            const auto r = engine().evaluateStructured(text, true, angle);
            check(r.base.ok() && (r.base.exactText == "+infinity" || r.base.exactText == "oo"),
                  std::string(text) + " diverges: " + r.base.exactText + " | " + r.base.diagnostic);
        }
        const auto both = engine().evaluateStructured("int(x^(1/3),x,-infinity,infinity)", true, angle);
        check(!both.base.ok(), "two infinite areas of different sign: " + both.base.exactText);
    }
}

// A pole is of order 1 or more, by the exponent and the logarithms, not by how fast the values grow.
void orderOfOddRootPoles() {
    for (const auto angle : {vpam::AngleMode::RAD, vpam::AngleMode::DEG}) {
        const auto run = [&](const char* text) { return engine().evaluateStructured(text, true, angle); };
        const auto shown = [](const char* text, const StructuredEngineResult& r) {
            return std::string(text) + ": " + r.base.exactText + " | " + r.base.approximateText + " | " + r.base.diagnostic;
        };
        const std::pair<const char*, double> finite[] = {
            {"int(x^(-20/21),x,0,1)", 21},       {"int(x^(-28/29),x,-1,1)", 58},
            {"int((x-2)^(-2/3)*ln(x-2)^8,x,2,3)", 793618560},
            {"int(x^(-10/11)*ln(x),x,0,1)", -121}, {"int(x^(-8/7),x,0,0)", 0}};
        for (const auto& one : finite) {
            // Limits with a logarithm are refused in degrees, as before.
            if (angle == vpam::AngleMode::DEG && std::string(one.first).find("ln") != std::string::npos) continue;
            const auto r = run(one.first);
            const std::string& number = r.base.approximateText.empty() ? r.base.exactText : r.base.approximateText;
            char* rest = nullptr;
            const double got = std::strtod(number.c_str(), &rest);
            check(r.base.ok() && !number.empty() && *rest == '\0' && std::fabs(got - one.second) < 1e-8 * (1 + std::fabs(one.second)),
                  shown(one.first, r));
        }
        for (const char* text : {"int(x^(-22/21),x,0,1)", "int(x^(-22/21)*ln(x)^2,x,0,1)", "int((x+5/2)^(-10/9)/(x+9),x,-3,3)",
                                 "int((x-pi)^(-22/21),x,0,4)", "int(x^(1/3)/(x-50000)^2,x,0,infinity)"}) {
            const auto r = run(text);
            check(r.base.ok() && (r.base.exactText == "+infinity" || r.base.exactText == "oo"), shown(text, r));
        }
        const auto mixed = run("int(x^(-22/21)*ln(x),x,-1,2)");
        check(!mixed.base.ok(), shown("a logarithm of negative numbers", mixed));
        check(engine().evaluate("limit(cos(x)/surd(x,3),x=0,-1)", angle).exactText == "-infinity", "cos(x)/surd(x,3) before 0");
        check(engine().evaluate("limit(sin(x)/surd(x,3),x=0)", angle).exactText == "0", "sin(x)/surd(x,3) at 0");
    }
    const auto pole = engine().evaluateStructured("int(x^(1/3)/(x-50000)^2,x,0,infinity)", true, vpam::AngleMode::RAD,
                                                  SolveDomainPolicy::RealAndComplex);
    check(pole.base.exactText == "+infinity", "a pole with complex values on: " + pole.base.exactText + " | " + pole.base.approximateText);
}

// The area of a real function is never shown as a complex number.
void complexAreas() {
    const auto run = [](const char* text) { return engine().evaluateStructured(text, true, vpam::AngleMode::RAD); };
    const auto shown = [](const StructuredEngineResult& r) {
        return r.base.exactText + " | " + r.base.approximateText + " | " + r.base.diagnostic;
    };
    const auto complex = [](const StructuredEngineResult& r) {
        const std::string& text = r.base.approximateText.empty() ? r.base.exactText : r.base.approximateText;
        return text.find('i') != std::string::npos && text.find("inf") == std::string::npos;
    };
    for (const char* text : {"int((0-x)^(-1/3)*x/(1+x^4),x,-8,8)", "int(x^(2/3)*sin(x),x,-8,8)",
                             "int((-1-x)^(2/3)*cos(x),x,1,4)", "int(x^(5/3)*cos(x),x,-3,0)"}) {
        const auto r = run(text);
        check(!r.base.ok() || !complex(r), std::string(text) + " is real: " + shown(r));
    }
    const auto odd = run("int(x^(5/3)*cos(x),x,-8,8)");   // 0, taken numerically
    const std::string& number = odd.base.approximateText.empty() ? odd.base.exactText : odd.base.approximateText;
    check(odd.base.ok() && !complex(odd) && std::fabs(std::strtod(number.c_str(), nullptr)) < 1e-8,
          "the odd integrand gives 0: " + shown(odd));
    // Functions that are complex in real mode too keep their value.
    for (const char* text : {"int(sqrt(x),x,-4,0)", "int(sqrt(x-2),x,0,1)"}) {
        const auto r = run(text);
        check(r.base.ok() && complex(r), std::string(text) + " stays complex: " + shown(r));
    }
}

// QA: the integral template in degrees. All right on f8c1a053, "undefined" with the patch.
void oddRootIntegralDegreesQa() {
    const auto integral = [](const char* text, double wanted) {
        const auto r = engine().evaluateStructured(text, true, vpam::AngleMode::DEG);
        const std::string& number = r.base.approximateText.empty() ? r.base.exactText : r.base.approximateText;
        char* rest = nullptr;
        const double got = std::strtod(number.c_str(), &rest);
        check(r.base.ok() && !number.empty() && *rest == '\0' && std::fabs(got - wanted) < 1e-8,
              std::string("DEG ") + text + ": " + r.base.exactText + " | " + r.base.approximateText);
    };
    integral("int(x^(-1/3),x,0,8)", 6);
    integral("int(1/x^(1/3),x,0,1)", 1.5);
    integral("int(x^(-1/3),x,-8,0)", -6);
    integral("int(x^(-1/3),x,-8,8)", 0);
    integral("int((x-2)^(-1/3),x,2,8)", 1.5 * std::cbrt(36.0));
    integral("int((1-x)^(-1/3),x,0,1)", 1.5);
}

// QA: integrable singularities beside an odd root. Each value is by substitution; all are
// right on f8c1a053 and shown as infinite with norayr-all-4.
void integrableSingularityQa() {
    const auto integral = [](const char* text, double wanted) {
        const auto r = engine().evaluateStructured(text, true, vpam::AngleMode::RAD);
        const std::string& number = r.base.approximateText.empty() ? r.base.exactText : r.base.approximateText;
        char* rest = nullptr;
        const double got = std::strtod(number.c_str(), &rest);
        check(r.base.ok() && !number.empty() && *rest == '\0' && std::fabs(got - wanted) < 1e-8 * (1 + std::fabs(wanted)),
              std::string(text) + ": " + r.base.exactText + " | " + r.base.approximateText);
    };
    // int_0^1 u^(a-1)*ln(u)^n du = (-1)^n n!/a^(n+1)
    integral("int(x^(-6/7)*ln(x)^2,x,0,1)", 686);
    integral("int((x-2)^(-6/7)*ln(x-2)^2,x,2,3)", 686);
    integral("int((x-2)^(-4/5)*ln(x-2)^4,x,2,3)", 75000);
    integral("int((x-2)^(-20/21),x,2,3)", 21);
    integral("int((x-2)^(-20/21),x,0,3)", 21 * (1 + std::pow(2.0, 1.0 / 21)));
    integral("int((3*x-1)^(-20/21),x,0,1)", 7 * (1 + std::pow(2.0, 1.0 / 21)));
}

int main() {
    angles();
    storedValues();
    snapshots();
    quantities();
    ask(vpam::AngleMode::RAD);
    evaluations();
    sets();
    polynomials();
    oddRoots();
    gcdOfInternalForm();
    factorWithI();
    factorNeverChanges();
    crashesBecomeAnswers();
    negativeNestedRoots();
    multipleRootsBesideParameters();
    rootsNotToBeDenied();
    distinctRootsQa();
    rootsBesideNames();
    nameIsNoRoot();
    rootsAfterElimination();
    shiftedRadicalQa();
    complexNestedRadical();
    errorStateAfterAnException();
    quantityDomain();
    smallestIntByMinusOne();
    reciprocalPrints();
    emptySeries();
    oddRootsQa();
    oddRootsRepair();
    oddRootPoles();
    oddRootsRepairQa();
    oddRootIntegralPathQa();
    oddRootIntegralDegreesQa();
    integrableSingularityQa();
    complexAreas();
    oddRootLeadingTerms();
    orderOfOddRootPoles();
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    std::fflush(stdout);
    std::_Exit(g_failed != 0);
}
