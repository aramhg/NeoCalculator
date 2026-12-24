// SPDX-License-Identifier: GPL-3.0-or-later
// Giac behind the math service: every operation as an application asks for it, and the
// rules of the engine. One context, one lock, one result, no tree that is wrong.

#include "math/AngleModeRuntime.h"
#include "math/CalculationEngine.h"
#include "math/giac/GiacEngine.h"
#include "math/giac/GiacMathEngine.h"
#include "math/service/MathService.h"
#include "math/tutor/Derivation.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

using namespace numos;
using namespace numos::api;
using Angle = vpam::AngleMode;
using vpam::NodePtr;
using K = EngineNodeKind;

namespace {
int g_checks = 0, g_failed = 0;
void check(bool ok, const std::string& what) {
    ++g_checks;
    if (ok) return;
    ++g_failed;
    std::printf("FAIL %s\n", what.c_str());
}

// ── Expressions ─────────────────────────────────────────────────────────

// Makes the tree that the editor makes. Ans is Ans, capital letters are variables.
class Reader {
public:
    explicit Reader(const std::string& text) : _text(text) {}
    NodePtr row(const char* stop = "") {
        auto out = vpam::makeRow();
        auto& row = static_cast<vpam::NodeRow&>(*out);
        for (; _at < _text.size() && std::string(stop).find(_text[_at]) == std::string::npos;) item(row);
        return out;
    }

private:
    static vpam::NodeRow& asRow(NodePtr& node) { return static_cast<vpam::NodeRow&>(*node); }
    NodePtr inside() {   // ( ... )
        ++_at;
        auto out = row(")");
        ++_at;
        return out;
    }
    std::string word(bool number) {
        std::string out;
        while (_at < _text.size() && (number ? std::isdigit(_text[_at]) || _text[_at] == '.' : std::isalpha(_text[_at])))
            out += _text[_at++];
        return out;
    }
    void item(vpam::NodeRow& row) {
        const char c = _text[_at];
        if (std::isdigit(c)) row.appendChild(vpam::makeNumber(word(true)));
        else if (std::isalpha(c)) name(row);
        else if (c == '(') row.appendChild(vpam::makeParen(inside()));
        else if (c == '^') {
            ++_at;
            auto base = vpam::makeRow(), exponent = vpam::makeRow();
            asRow(base).appendChild(row.removeChild(row.childCount() - 1));
            if (_text[_at] == '(') exponent = inside();
            else item(asRow(exponent));
            row.appendChild(vpam::makePower(std::move(base), std::move(exponent)));
        } else {
            ++_at;
            row.appendChild(vpam::makeOperator(c == '+' ? vpam::OpKind::Add : c == '-' ? vpam::OpKind::Sub
                                               : c == '*' ? vpam::OpKind::Mul : vpam::OpKind::Div));
        }
    }
    void name(vpam::NodeRow& row) {
        const std::string text = word(false);
        static const struct { const char* name; vpam::FuncKind kind; } functions[] = {
            {"sin", vpam::FuncKind::Sin}, {"cos", vpam::FuncKind::Cos}, {"tan", vpam::FuncKind::Tan},
            {"asin", vpam::FuncKind::ArcSin}, {"acos", vpam::FuncKind::ArcCos}, {"atan", vpam::FuncKind::ArcTan},
            {"ln", vpam::FuncKind::Ln}, {"log", vpam::FuncKind::Log}};
        if (text == "pi") return row.appendChild(vpam::makeConstant(vpam::ConstKind::Pi));
        if (text == "e") return row.appendChild(vpam::makeConstant(vpam::ConstKind::E));
        if (text == "i") return row.appendChild(vpam::makeConstant(vpam::ConstKind::Imag));
        if (text == "Ans") return row.appendChild(vpam::makeVariable(vpam::VAR_ANS));
        if (text == "frac") {
            ++_at;
            auto top = this->row(",");
            ++_at;
            auto bottom = this->row(")");
            ++_at;
            return row.appendChild(vpam::makeFraction(std::move(top), std::move(bottom)));
        }
        if (text == "abs") return row.appendChild(vpam::makeBar(inside()));
        if (text == "sqrt") return row.appendChild(vpam::makeRoot(inside()));
        for (const auto& function : functions)
            if (text == function.name) return row.appendChild(vpam::makeFunction(function.kind, inside()));
        if (text.size() == 1) return row.appendChild(vpam::makeVariable(text[0]));
        auto call = vpam::makeCall(text);
        do {
            ++_at;
            static_cast<vpam::NodeCall&>(*call).appendArgument(this->row(",)"));
        } while (_at < _text.size() && _text[_at] == ',');
        ++_at;
        row.appendChild(std::move(call));
    }

    std::string _text;
    size_t _at = 0;
};
MathExpression ex(const std::string& text) {
    if (text.empty()) return {};
    const auto frozen = freeze(*Reader(text).row());
    check(bool(frozen.expression), "the test expression " + text);
    return frozen.expression;
}

// ── The service, with its worker ────────────────────────────────────────

GiacMathEngine g_giac;

struct Running {
    MathService service{{&g_giac}};
    std::thread worker{[this] { service.work(); }};
    ClientId client = service.open();
    ~Running() {
        service.stop();
        worker.join();
    }
    MathResult wait() {
        MathResult out;
        while (!service.poll(client, out)) std::this_thread::sleep_for(std::chrono::microseconds(50));
        return out;
    }
};
Running* g_run = nullptr;

EvaluationContext context(Angle angle = Angle::RAD, AnswerMode mode = AnswerMode::Auto) {
    EvaluationContext out;
    out.angle = angle;
    out.mode = mode;
    // The global mode is always the other one: an engine that reads it is found out.
    return out;
}
MathResult run(Operation operation, EvaluationContext with = context()) {
    EvaluationRequest request{g_run->client, std::move(with), std::move(operation)};
    const auto id = g_run->service.submit(request);
    auto out = g_run->wait();
    check(id && out.id == id && consistent(request, out), "a result by the contract");
    MathResult more;
    check(!g_run->service.poll(g_run->client, more), "one result");
    return out;
}
std::string told(const MathResult& r) {
    return " (code " + std::to_string(int(r.diagnostics.code)) + " " + r.diagnostics.text + ")";
}
void refused(const MathResult& r, MathErrorCode code, const std::string& what) {
    check(r.diagnostics.code == code && r.payload.index() == 0, what + told(r));
}
VariableValue stored(char name, const char* text, double value) {
    VariableValue out;
    out.name = name;
    out.exactText = text;
    if (std::string(text).find_first_not_of("-0123456789/") == std::string::npos) {
        out.scalar = vpam::ExactVal::fromInt(std::atoi(text));
        out.scalarIsExact = true;
    } else {
        out.scalar = vpam::ExactVal::fromDouble(value);
        out.scalar.approximate = true;
        out.scalar.approxVal = value;
    }
    return out;
}

void values(const MathResult& r, const char* exact, const char* approximate, const std::string& what,
            Completeness completeness = Completeness::Complete) {
    const auto* items = std::get_if<Values>(&r.payload);
    if (!items) return check(false, what + ": no value" + told(r));
    const auto& item = items->items[0];
    const bool same = item.exactText == exact && (!approximate || item.approximateText == approximate) &&
                      r.completeness == completeness;
    check(same, what + ": " + item.exactText + " | " + item.approximateText + " completeness " +
                    std::to_string(int(r.completeness)));
}

void evaluation() {
    values(run(EvaluateOp{ex("frac(1,3)+frac(1,7)")}), "10/21", "0.47619047619", "a fraction");
    values(run(EvaluateOp{ex("2+3")}), "5", "", "5 has no second form");
    values(run(EvaluateOp{ex("2+3")}, context(Angle::RAD, AnswerMode::Approximate)), "5", "5.0", "5 as a number");
    values(run(EvaluateOp{ex("0.1+0.2")}), "3/10", "0.3", "decimals are exact");
    values(run(EvaluateOp{ex("sqrt(8)")}, context(Angle::RAD, AnswerMode::Exact)), "2*sqrt(2)", "", "exact only");
    for (const auto& [digits, text] : {std::pair<int, const char*>{3, "0.333"}, {12, "0.333333333333"},
                                       {15, "0.333333333333333"}, {1, "0.3"}}) {
        auto with = context();
        with.digits = uint8_t(digits);
        const auto r = run(EvaluateOp{ex("frac(1,3)")}, with);
        values(r, "1/3", text, "digits");
        check(std::get<Values>(r.payload).items[0].approximate->tree.text == text, "digits of the tree");
    }
    values(run(EvaluateOp{ex("sin(30)")}, context(Angle::DEG)), "1/2", "0.5", "degrees");
    values(run(EvaluateOp{ex("atan(1)")}), "pi/4", "0.785398163397", "radians");
    values(run(EvaluateOp{ex("frac(1,0)")}), "oo", nullptr, "infinity is a value");
    values(run(EvaluateOp{ex("frac(0,0)")}), "undefined", "", "undefined is a value");
    values(run(EvaluateOp{ex("x+x")}), "2*x", nullptr, "x is free");
    values(run(EvaluateOp{ex("2^200")}), "1606938044258990275541962092341162602522202993782792835301376",
           "1.60693804426e+60", "a large number");
    refused(run(EvaluateOp{ex("10^400000+0.5")}), MathErrorCode::ResultTooLarge, "too large for any form");
    refused(run(EvaluateOp{ex("2+")}), MathErrorCode::ParseError, "an unfinished expression");
    const auto longest = run(EvaluateOp{ex("2^20000")});
    check(std::get_if<Values>(&longest.payload) &&
              std::get<Values>(longest.payload).items[0].exactText.size() == 6021, "6021 digits");

    auto small = context();
    small.limits.resultNodes = 3;
    const auto r = run(EvaluateOp{ex("x^2+3*x+1")}, small);
    check(r.completeness == Completeness::TextOnly && r.diagnostics.treeFallback == EngineFallbackReason::NodeLimit,
          "a tree over the limit of the request is a text");
    small = context();
    small.limits.inputBytes = 4;
    refused(run(EvaluateOp{ex("123456")}, small), MathErrorCode::InputTooLarge, "inputBytes");

    // Pol and Rec.
    auto pair = run(EvaluateOp{ex("Pol(1,1)")}, context(Angle::DEG));
    check(pair.payload.index() == 1 && std::get<Values>(pair.payload).items.size() == 2 &&
              std::get<Values>(pair.payload).items[0].exactText == "sqrt(2)" &&
              std::get<Values>(pair.payload).items[1].exactText == "45", "Pol(1, 1)" + told(pair));
    pair = run(EvaluateOp{ex("Rec(2,30)")}, context(Angle::DEG));
    check(pair.payload.index() == 1 && std::get<Values>(pair.payload).items[0].exactText == "sqrt(3)" &&
              std::get<Values>(pair.payload).items[1].exactText == "1", "Rec(2, 30)" + told(pair));
    refused(run(EvaluateOp{ex("Pol(i,1)")}), MathErrorCode::InvalidDomain, "Pol of a complex number");
}

void variables() {
    auto with = context();
    with.variables.values = {stored('A', "7", 7), stored(vpam::VAR_ANS, "sqrt(2)", std::sqrt(2.0))};
    values(run(EvaluateOp{ex("A+1")}, with), "8", "", "A from the snapshot");
    values(run(EvaluateOp{ex("Ans^2")}, with), "2", "", "Ans is exact");
    values(run(EvaluateOp{ex("A+1")}), "undefined", nullptr, "without a snapshot A has no value");
    // What another user of the context left there.
    GiacEngine::instance().assign("A", "100");
    GiacEngine::instance().assign("x", "5");
    values(run(EvaluateOp{ex("A+x")}, with), "x+7", nullptr, "nothing from outside gets in");
    GiacEngine::instance().assign("x", "5");
    const auto roots = run(SolveOp{{{ex("A*x"), ex("14")}}, {"x"}}, with);
    check(roots.payload.index() == 2 && std::get<RootSet>(roots.payload).groups.size() == 1 &&
              std::get<RootSet>(roots.payload).groups[0].values[0].exactText == "2", "A in an equation" + told(roots));
}

void transforms() {
    const auto to = [](AlgebraTransform kind, const char* text) { return run(TransformOp{kind, ex(text)}); };
    values(to(AlgebraTransform::Expand, "(x+1)^2"), "x^2+2*x+1", nullptr, "expand");
    values(to(AlgebraTransform::Factor, "x^2-1"), "(x-1)*(x+1)", nullptr, "factor");
    values(to(AlgebraTransform::Simplify, "sin(x)^2+cos(x)^2"), "1", nullptr, "simplify");
}

struct Roots {
    MathResult result;
    const RootSet* set;
    std::string all;
};
Roots roots(std::vector<std::pair<const char*, const char*>> equations, std::vector<std::string> unknowns,
            EvaluationContext with = context(), bool steps = false) {
    SolveOp op;
    for (const auto& [left, right] : equations) op.equations.push_back({ex(left), ex(right)});
    op.unknowns = std::move(unknowns);
    op.withSteps = steps;
    static MathResult kept;
    kept = run(std::move(op), std::move(with));
    Roots out{kept, std::get_if<RootSet>(&kept.payload), {}};
    if (out.set)
        for (const auto& group : out.set->groups)
            for (const auto& root : group.values)
                out.all += (root.exactText.empty() ? "~" + root.approximateText : root.exactText) + " ";
    return out;
}
void expect(const Roots& r, SolutionSetKind kind, Completeness completeness, const char* all, const std::string& what) {
    check(r.set && r.set->kind == kind && r.result.completeness == completeness && r.all == all,
          what + ": " + (r.set ? "kind " + std::to_string(int(r.set->kind)) + " completeness " +
                                     std::to_string(int(r.result.completeness)) + " " + r.all : told(r.result)));
}
void equations() {
    using S = SolutionSetKind;
    using C = Completeness;
    expect(roots({{"x^2", "2"}}, {"x"}), S::Solutions, C::Complete, "-sqrt(2) sqrt(2) ", "x^2 = 2");
    expect(roots({{"x^2", "0.25"}}, {"x"}), S::Solutions, C::Complete, "-1/2 1/2 ", "a decimal gives exact roots");
    expect(roots({{"x^2", "0-1"}}, {"x"}), S::NoSolution, C::Complete, "", "no real root");
    auto both = context();
    both.domain = SolveDomainPolicy::RealAndComplex;
    const auto complex = roots({{"x^2", "0-1"}}, {"x"}, both);
    check(complex.set && complex.set->groups.size() == 2 && complex.result.completeness == C::Complete, "two complex roots");
    expect(roots({{"x", "x"}}, {"x"}), S::AllValues, C::Complete, "", "every x");
    const auto hole = roots({{"frac(x,x)", "1"}}, {"x"});
    check(!hole.set || hole.set->kind != S::AllValues, "x/x = 1 is not true for every x");
    expect(roots({{"x+a", "0"}}, {"x"}), S::Solutions, C::Complete, "-a ", "a parameter");
    expect(roots({{"x+y", "3"}, {"x-y", "1"}}, {"x", "y"}), S::Solutions, C::Complete, "2 1 ", "a linear system");
    expect(roots({{"x^2+y^2", "5"}, {"x-y", "1"}}, {"x", "y"}), S::Solutions, C::Complete, "-1 -2 2 1 ", "a circle and a line");
    const auto family = roots({{"x+y", "1"}, {"2*x+2*y", "2"}}, {"x", "y"});
    check(!family.set || (family.set->kind == S::Unsupported && family.result.completeness == C::TextOnly),
          "a line of solutions is not every pair" + told(family.result));
    expect(roots({{"x+y", "1"}, {"x+y", "2"}}, {"x", "y"}), S::NoSolution, C::Complete, "", "parallel lines");
    const auto transcendental = roots({{"e^x", "y"}, {"y", "2"}}, {"x", "y"});
    check(!transcendental.set || transcendental.result.completeness != C::Complete, "a system with e^x is not proven complete");
    const auto searched = roots({{"cos(x)", "x"}}, {"x"});
    expect(searched, S::Solutions, C::Partial, "~0.739085133215 ", "found by a search");
    refused(roots({{"cos(x)", "x"}}, {"x"}, context(Angle::RAD, AnswerMode::Exact)).result,
            MathErrorCode::EngineFailure, "a number is no exact root");
    const auto exact = roots({{"x^2", "2"}}, {"x"}, context(Angle::RAD, AnswerMode::Exact));
    check(exact.set && exact.set->groups.size() == 2 && exact.set->groups[0].values[0].approximateText.empty(), "exact only");
    for (const auto angle : {Angle::DEG, Angle::RAD}) {
        const auto sine = roots({{"sin(x)", "frac(1,2)"}}, {"x"}, context(angle));
        check(sine.set && sine.set->kind == S::Periodic && sine.set->families.size() == 2 &&
                  sine.set->families[0].period == (angle == Angle::DEG ? "360" : "2*pi"), "sin(x) = 1/2");
    }
    expect(roots({{"asin(x)", "1"}}, {"x"}, context(Angle::DEG)), S::Solutions, C::Complete, "sin(1) ",
           "a sine as a root in degrees");
    const auto steps = roots({{"2*x+1", "5"}}, {"x"}, context(), true);
    check(steps.set && steps.set->steps && !steps.set->steps->steps.empty(), "steps");
    check(!roots({{"2*x+1", "5"}}, {"x"}).set->steps, "steps only when asked for");
}

void calculus() {
    const auto d = [](const char* f, const char* at = "", Angle angle = Angle::RAD) {
        return run(DerivativeOp{ex(f), "x", ex(at)}, context(angle));
    };
    const auto integral = [](const char* f, const char* a = "", const char* b = "", Angle angle = Angle::RAD) {
        return run(IntegralOp{ex(f), "x", ex(a), ex(b)}, context(angle));
    };
    const auto deg = Angle::DEG;
    values(d("x^3"), "3*x^2", nullptr, "d x^3");
    values(d("5"), "0", nullptr, "d 5");
    values(d("sin(x)"), "cos(x)", nullptr, "d sin");
    values(d("sin(x)", "", deg), "pi/180*cos(x)", nullptr, "d sin in degrees");
    values(d("x^3", "2"), "12", nullptr, "d x^3 at 2");
    values(d("sin(x)", "60", deg), "pi/360", "0.00872664625997", "d sin at 60 degrees");
    values(d("abs(x)", "0-3"), "-1", nullptr, "d abs at -3");
    refused(d("abs(x)", "0"), MathErrorCode::InvalidDomain, "abs has no derivative at 0");
    refused(d("abs(x)+x", "0"), MathErrorCode::InvalidDomain, "nor abs(x)+x");
    refused(d("sqrt(x^2)", "0"), MathErrorCode::InvalidDomain, "nor sqrt(x^2)");
    refused(d("sqrt(x)", "0"), MathErrorCode::InvalidDomain, "nor sqrt(x)");
    refused(d("ln(x)", "0-1"), MathErrorCode::InvalidDomain, "ln is not real at -1");
    refused(d("frac(1,x)", "0"), MathErrorCode::InvalidDomain, "1/x at 0");
    refused(d("frac(x^2,x)", "0"), MathErrorCode::InvalidDomain, "x^2/x has a hole at 0");
    refused(d("floor(x)", "2"), MathErrorCode::InvalidDomain, "floor jumps at 2");
    values(d("x*abs(x)", "0"), "0", nullptr, "x*abs(x) has one");
    values(integral("x^2"), "x^3/3", nullptr, "an antiderivative");
    values(integral("x^2", "0", "3"), "9", nullptr, "a definite integral");
    values(integral("frac(1,1+x^2)", "0", "1"), "pi/4", "0.785398163397", "atan in radians");
    values(integral("frac(1,1+x^2)", "0", "1", deg), "pi/4", "0.785398163397", "the same area in degrees");
    values(integral("sin(x)", "0", "180", deg), "360/pi", "114.591559026", "sin in degrees");
    refused(run(IntegralOp{ex("frac(0,0)"), "x", {}, {}}), MathErrorCode::InvalidDomain, "an undefined integrand");
    const auto pole = integral("frac(1,x^2)", "0-1", "1");
    const auto* area = std::get_if<Values>(&pole.payload);
    check(!area || area->items[0].exactText.find("infinity") != std::string::npos ||
              area->items[0].exactText == "undefined", "1/x^2 over 0 has no finite area: " +
              (area ? area->items[0].exactText : std::string()));
    const auto open = integral("e^(sin(x))");
    check(open.completeness == Completeness::Unevaluated, "an integral without a formula");
    const auto number = integral("e^(0-x^2)*sin(x)", "0", "1");
    const auto* n = std::get_if<Values>(&number.payload);
    check(n && std::fabs(std::strtod(n->items[0].approximateText.c_str(), nullptr) - 0.294698) < 1e-5,
          "its number between 0 and 1: " + (n ? n->items[0].approximateText : std::string()) + told(number));
    // Each number agrees with a sum over the curve.
    for (const auto angle : {Angle::RAD, deg})
        for (const char* f : {"x^2*sin(x)", "frac(1,2+cos(x))", "e^x*cos(x)", "sqrt(x+1)", "atan(x)", "tan(frac(x,2))"}) {
            const auto r = integral(f, "0", "1", angle);
            const auto curve = run(SampleOp{ex(f), "x", {0, 1, 1001}}, context(angle));
            const auto* v = std::get_if<Values>(&r.payload);
            const auto* s = std::get_if<Samples>(&curve.payload);
            double sum = 0;
            for (size_t i = 0; s && i < s->y.size(); ++i)
                sum += s->y[i] * (i == 0 || i == 1000 ? 1 : i % 2 ? 4 : 2) / 3000;
            const double got = v ? std::strtod(v->items[0].approximateText.c_str(), nullptr) : NAN;
            check(std::fabs(got - sum) < 1e-9 * (1 + std::fabs(sum)), std::string("the area of ") + f + ": " +
                      std::to_string(got) + " and " + std::to_string(sum) + told(r));
        }
}

void curves() {
    const auto curve = [](const char* f, double from, double to, uint16_t points, double tolerance = 0,
                          EvaluationContext with = context()) {
        SampleOp op;
        op.expression = ex(f);
        op.range = {from, to, points};
        op.tolerance = tolerance;
        static MathResult kept;
        kept = run(std::move(op), std::move(with));
        static const Samples none;
        const auto* got = std::get_if<Samples>(&kept.payload);
        check(got, std::string("a curve of ") + f + told(kept));
        return std::pair<const Samples&, Completeness>(got ? *got : none, kept.completeness);
    };
    const auto breaks = [&](const char* f, double from, double to, uint16_t points, std::vector<uint32_t> wanted) {
        const auto [s, c] = curve(f, from, to, points);
        check(s.breaks == wanted && c == Completeness::Complete && s.x.size() == points,
              std::string("breaks of ") + f + ": " + std::to_string(s.breaks.size()));
    };
    breaks("x^2", -2, 2, 11, {});
    breaks("sin(50*x)", 0, 6, 100, {});
    breaks("e^(20*x)", -3, 3, 20, {});
    breaks("atan(1000*x)", -1, 1.1, 20, {});       // steep, and still one line
    breaks("frac(1,x)", -1, 1, 20, {10});
    breaks("frac(1,x^2)", -1, 1, 20, {10});
    breaks("tan(x)", 0, 3, 7, {4});
    breaks("floor(x)", 0.5, 3.5, 7, {1, 3, 5});
    breaks("abs(x)", -1, 1.1, 22, {});
    const auto root = curve("sqrt(x)", -1, 1, 5).first;
    check(root.y.size() == 5 && std::isnan(root.y[0]) && std::isnan(root.y[1]) && root.y[2] == 0 && root.y[4] == 1,
          "no value left of 0");
    check(std::isnan(curve("frac(x,x)", -1, 1, 3).first.y[1]), "x/x has a hole at 0");
    auto with = context(Angle::DEG);
    with.variables.values = {stored('A', "2", 2)};
    const auto scaled = curve("A*sin(x)", 0, 90, 4, 0, with).first;
    check(scaled.y.size() == 4 && std::fabs(scaled.y[1] - 1) < 1e-12 && std::fabs(scaled.y[3] - 2) < 1e-12,
          "a variable and degrees");

    for (const char* f : {"sin(x)", "x^3", "e^x", "abs(x-0.3)", "sin(10*x)"}) {
        const auto [s, c] = curve(f, -3, 3, 7, 0.01);
        // Points between the points, from a second and denser curve.
        const auto kept = s;
        const auto dense = curve(f, -3, 3, 3001).first;
        double worst = 0;
        size_t at = 1;
        for (size_t i = 0; i < dense.x.size(); ++i) {
            while (at + 1 < kept.x.size() && kept.x[at] < dense.x[i]) ++at;
            const double part = (dense.x[i] - kept.x[at - 1]) / (kept.x[at] - kept.x[at - 1]);
            worst = std::max(worst, std::fabs(dense.y[i] - (kept.y[at - 1] * (1 - part) + kept.y[at] * part)));
        }
        check(c == Completeness::Complete && worst < 0.0125,
              std::string("the tolerance of ") + f + ": " + std::to_string(worst) + " with " + std::to_string(kept.x.size()));
    }
    auto few = context();
    few.limits.samplePoints = 50;
    const auto [s, c] = curve("sin(x)", 0, 30, 20, 1e-6, few);
    check(c == Completeness::Partial && s.x.size() <= 50 && s.x.size() >= 20, "the points end before the tolerance");
    few = context();
    few.limits.timeMs = 1;
    refused(run(SampleOp{ex("sin(x)"), "x", {0, 1, 20000}}, few), MathErrorCode::Timeout, "the time ends");
    refused(run(SampleOp{ex("a*x"), "x", {0, 1, 3}}), MathErrorCode::UnsupportedOperation, "a free parameter has no curve");

    SampleOp plane;
    plane.expression = ex("x^2-y");
    plane.range = {0, 2, 3};
    plane.secondVariable = "y";
    plane.secondRange = {0, 1, 2};
    const auto r = run(plane);
    const auto* grid = std::get_if<SampleGrid>(&r.payload);
    check(grid && grid->values == std::vector<double>{0, 1, 4, -1, 0, 3}, "a grid, row by row" + told(r));
}

// Every operation with every kind of expression. The service publishes InternalFailure
// in place of a result that breaks the contract, so there must be none.
void everything() {
    const char* const all[] = {
        "x", "7", "x^2-4", "frac(1,x)", "sqrt(x)", "x^(frac(1,3))", "e^x", "ln(x)", "log(x)", "sin(x)", "cos(2*x)",
        "tan(x)", "asin(x)", "atan(x)", "abs(x)", "floor(x)", "frac(x^2-1,x-1)", "x*e^(0-x)", "frac(sin(x),x)",
        "x^x", "0.1*x+0.7", "a*x+b", "i*x", "sqrt(0-1)", "pi*x", "frac(0,0)", "frac(1,0)", "A*x", "x^5-x-1",
        "e^(0-x^2)", "ln(ln(x))", "sin(x)*cos(x)", "frac(1,x^4+1)", "2^x-3^x", "gcd(12,18)", "max(x,1)", "sign(x)",
        "x^40", "frac(x,3)-0.25", "10^30*x", "10^(0-30)*x"};
    int answers = 0, compared = 0;
    std::string broken, wrong;
    const auto note = [&](const char* text, const char* operation, const MathResult& r) {
        answers += r.status == MathStatus::Success;
        if (r.status == MathStatus::InternalError) broken += std::string(operation) + " " + text + "; ";
    };
    // The formulas against the curve, which is made of numbers only.
    const auto points = [](const MathExpression& f, SampleRange range, const EvaluationContext& with) {
        SampleOp op;
        op.expression = f;
        op.range = range;
        op.findBreaks = false;
        const auto r = run(op, with);
        const auto* s = std::get_if<Samples>(&r.payload);
        return s ? s->y : std::vector<double>(range.points, NAN);
    };
    AnswerMode mode = AnswerMode::Auto;
    const auto compare = [&](const char* text, const char* operation, Angle angle, const std::string& got, double wanted,
                             double error) {
        char* end = nullptr;
        const double number = std::strtod(got.c_str(), &end);
        if (got.empty() || *end) return;   // complex, with a parameter, or infinite
        // The curve is real and can end at a bound of the area.
        if (std::isnan(wanted) && (mode == AnswerMode::Approximate || std::string(operation) == "area")) return;
        ++compared;
        if (!(std::fabs(number - wanted) <= error * (1 + std::fabs(wanted))))
            wrong += std::string(operation) + (angle == Angle::DEG ? " DEG " : " RAD ") + text + ": " + got + " and " +
                     std::to_string(wanted) + "; ";
    };
    const auto shown = [](const MathResult& r) {
        const auto* v = std::get_if<Values>(&r.payload);
        return !v ? std::string() : v->items[0].approximateText.empty() ? v->items[0].exactText : v->items[0].approximateText;
    };
    for (mode = AnswerMode::Auto; mode <= AnswerMode::Approximate; mode = AnswerMode(int(mode) + 1))
        for (const auto angle : {Angle::RAD, Angle::DEG})
            for (const char* text : all) {
                auto with = context(angle, mode);
                with.variables.values = {stored('A', "sqrt(2)", std::sqrt(2.0))};
                with.domain = mode == AnswerMode::Approximate ? SolveDomainPolicy::RealAndComplex
                                                              : SolveDomainPolicy::RealOnly;
                const auto f = ex(text);
                note(text, "evaluate", run(EvaluateOp{f}, with));
                for (const auto kind : {AlgebraTransform::Simplify, AlgebraTransform::Expand, AlgebraTransform::Factor})
                    note(text, "transform", run(TransformOp{kind, f}, with));
                const auto roots = run(SolveOp{{{f, ex("1")}}, {"x"}, true}, with);
                note(text, "solve", roots);
                if (const auto* set = std::get_if<RootSet>(&roots.payload))
                    for (const auto& group : set->groups)
                        if (const auto& root = group.values[0]; root.hasApproximateReal) {
                            const double x = root.approximateReal, step = 1e-7 * (1 + std::fabs(x));
                            const auto y = points(f, {x - step, x + step, 3}, with);
                            // Left and right of the root, or as near as the curve is steep.
                            compare(text, "root", angle, "1", y[1], 1e-9 + std::fabs(y[2] - y[0]));
                        }
                note(text, "system", run(SolveOp{{{f, ex("y")}, {ex("x+y"), ex("2")}}, {"x", "y"}}, with));
                note(text, "derivative", run(DerivativeOp{f, "x", {}}, with));
                const auto slope = run(DerivativeOp{f, "x", ex("frac(1,2)")}, with);
                note(text, "derivative at", slope);
                const auto near = points(f, {0.5 - 1e-4, 0.5 + 1e-4, 3}, with);
                compare(text, "derivative", angle, shown(slope), (near[2] - near[0]) / 2e-4, 1e-6);
                note(text, "integral", run(IntegralOp{f, "x", {}, {}}, with));
                const auto area = run(IntegralOp{f, "x", ex("1"), ex("2")}, with);
                note(text, "area", area);
                const auto y = points(f, {1, 2, 201}, with);
                double sum = 0;
                for (int i = 0; i <= 200; ++i) sum += y[i] * (i == 0 || i == 200 ? 1 : i % 2 ? 4 : 2) / 600;
                compare(text, "area", angle, shown(area), sum, text[0] == 'f' && text[1] == 'l' ? 2e-3 : 1e-6);
                SampleOp op;
                op.expression = f;
                op.range = {-2, 2, 9};
                op.tolerance = 0.1;
                with.limits.samplePoints = 200;
                note(text, "curve", run(op, with));
            }
    check(broken.empty(), "a result by the contract from: " + broken);
    check(answers > 1800, "answers: " + std::to_string(answers));
    check(wrong.empty(), "a wrong number from: " + wrong);
    check(compared > 350, "compared: " + std::to_string(compared));
    std::printf("%d answers, %d compared with the curve\n", answers, compared);
}

void withUnits() {
    const auto length = [](const char* number) {
        auto row = vpam::makeRow();
        auto& r = static_cast<vpam::NodeRow&>(*row);
        r.appendChild(vpam::makeNumber(number));
        units::Atom atom;
        for (uint16_t id = 1; id < 200; ++id)
            if (const auto* unit = units::definition(units::UnitId(id)))
                if (std::string(unit->symbol) == "m") atom.unit = units::UnitId(id);
        r.appendChild(vpam::makeUnit(atom));
        return freeze(*row).expression;
    };
    const auto r = run(EvaluateOp{length("2.5")});
    const auto* v = std::get_if<Values>(&r.payload);
    check(v && v->items[0].exactText == "5/2" && v->items[0].exact && v->items[0].exact->quantity &&
              v->items[0].exact->quantity->dimension.powers[0] == 1, "2.5 m" + told(r));
    refused(run(DerivativeOp{length("2"), "x", {}}), MathErrorCode::UnsupportedOperation, "no unit in a derivative");
}

// ── One context ─────────────────────────────────────────────────────────

// The applications that are not moved yet use the context from their own task while the
// worker calculates with other variables, another angle mode and other digits.
void twoTasks() {
    std::atomic<bool> leave{false};
    std::atomic<int> outside{0}, wrong{0};
    std::thread old([&] {
        auto root = Reader("sin(A)+frac(1,3)").row();
        VariableSnapshot values;
        values.values = {stored('A', "30", 30)};
        auto handle = GiacEngine::instance().compileNumeric("sin(x)", "x", true, Angle::DEG);
        while (!leave) {
            const auto ev = CalculationEngine::instance().evaluate(root.get(), Angle::DEG, values);
            double y = 0;
            const bool sampled = GiacEngine::instance().evaluateNumeric(handle, 30.0, y, Angle::DEG);
            if (ev.exactText != "5/6" || ev.approximateText != "0.833333333333" || !sampled || std::fabs(y - 0.5) > 1e-15)
                ++wrong;
            ++outside;
        }
    });
    auto with = context();
    with.digits = 5;
    with.variables.values = {stored('A', "2", 2)};
    int inside = 0;
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < until) {
        const auto r = run(EvaluateOp{ex("sin(A)*sin(A)+cos(A)*cos(A)+frac(A,3)")}, with);
        const auto* v = std::get_if<Values>(&r.payload);
        inside += v && std::fabs(std::strtod(v->items[0].approximateText.c_str(), nullptr) - 1.6667) < 1e-9;
        const auto s = run(SampleOp{ex("sin(A*x)"), "x", {0, 1, 5}}, with);
        const auto* c = std::get_if<Samples>(&s.payload);
        inside += c && std::fabs(c->y[4] - std::sin(2.0)) < 1e-14;
        if (inside % 2) break;
    }
    leave = true;
    old.join();
    check(inside > 20 && inside % 2 == 0 && outside > 20 && !wrong,
          "two tasks, one context: " + std::to_string(inside) + " " + std::to_string(outside) + " " + std::to_string(wrong));
}

void cancelled() {
    // While Giac calculates: exactly one result, Cancelled, and none after close().
    EvaluationRequest slow{g_run->client, context(), SampleOp{ex("sin(x)^3"), "x", {0, 1, 20000}}};
    const auto id = g_run->service.submit(slow);
    while (!g_run->service.busy()) std::this_thread::yield();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    g_run->service.cancel(id);
    MathResult r = g_run->wait(), more;
    check(r.id == id && r.status == MathStatus::Cancelled, "cancelled while Giac calculates");
    while (g_run->service.busy()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    check(!g_run->service.poll(g_run->client, more), "and no second result");
    const auto gone = g_run->service.open();
    slow.client = gone;
    g_run->service.submit(slow);
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    g_run->service.close(gone);
    while (g_run->service.busy()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    check(!g_run->service.poll(gone, more), "nothing after close()");
    values(run(EvaluateOp{ex("2+2")}), "4", "", "the engine goes on after both");
}

}  // namespace

int main() {
    setAngleMode(Angle::DEG);
    {
        Running running;
        g_run = &running;
        evaluation();
        variables();
        transforms();
        equations();
        calculus();
        curves();
        withUnits();
        everything();
        cancelled();
        twoTasks();
    }
    GiacEngine::instance().shutdown();
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    std::fflush(stdout);
    std::_Exit(g_failed ? 1 : 0);
}
