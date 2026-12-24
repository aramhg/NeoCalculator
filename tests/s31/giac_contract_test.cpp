// SPDX-License-Identifier: GPL-3.0-or-later
// Real answers of Giac against the math API. Each one is put into a MathResult
// by the shortest possible adapter and judged by consistent(): the tree, the
// absence of doubles in an exact form, the members of a set, and whether a set is
// called whole only when it is.
#include "math/AngleModeRuntime.h"
#include "math/CalculationEngine.h"
#include "math/MathAST.h"
#include "math/api/MathApi.h"
#include "math/giac/GiacEngine.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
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
    for (const char* text : {"seq(k,k,1,200)", "5 mod 3", "piecewise(x,1,2)", "f@g"}) {
        const auto r = evaluated(text);
        check(r.base.ok() && whole(r.tree).kind == K::Unsupported && evaluationFits(r),
              std::string("only a text: ") + text);
    }
    check(evaluated("2^20000").tree.text.size() == 6021, "all 6021 digits of 2^20000 are kept");
    check(evaluated("2^20000").base.approximateText.empty(), "2^20000 is not about infinity");
    check(!evaluated("10^400*1.0").base.ok(), "a number too large for a double is no answer");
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
} // namespace

int main() {
    angles();
    ask(vpam::AngleMode::RAD);
    evaluations();
    sets();
    polynomials();
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    std::fflush(stdout);
    std::_Exit(g_failed != 0);
}
