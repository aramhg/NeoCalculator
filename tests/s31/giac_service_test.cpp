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
#include <functional>
#include <map>
#include <set>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

#include <sys/wait.h>
#include <unistd.h>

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

// GIAC-02: a value that Giac cannot take.
void lostValues() {
    GiacEngine::instance().assign("A", "100");
    auto with = context();
    with.variables.values = {stored('A', "7*(", 7), stored('B', "3", 3), stored('C', "undef", 0)};
    const auto lost = [&](const MathResult& r, const char* what) {
        refused(r, MathErrorCode::EngineFailure, std::string("a lost value in ") + what);
        check(r.diagnostics.text.find("value of A") != std::string::npos, std::string("and it is named: ") + what);
    };
    lost(run(EvaluateOp{ex("frac(1,A)+B")}, with), "a calculation");
    lost(run(TransformOp{AlgebraTransform::Expand, ex("(x+A)^2")}, with), "a transform");
    lost(run(SolveOp{{{ex("x"), ex("A")}}, {"x"}}, with), "an equation");
    lost(run(DerivativeOp{ex("x^2"), "x", ex("A")}, with), "the place of a derivative");
    lost(run(IntegralOp{ex("x"), "x", ex("0"), ex("A")}, with), "the bound of an integral");
    values(run(EvaluateOp{ex("B+1")}, with), "4", "", "a request without it goes on");
    values(run(EvaluateOp{ex("C+1")}, with), "undefined", nullptr, "an undefined value is one that Giac takes");
    GiacEngine::instance().assign("A", "100");
    with.variables.values = {stored('A', "A", 1)};
    const auto own = run(EvaluateOp{ex("A+1")}, with);
    const auto* shown = std::get_if<Values>(&own.payload);
    check(!shown || shown->items[0].exactText.find("101") == std::string::npos, "a value that names itself");
    with.variables.values = {stored('A', "7*(", 7)};
    GiacEngine::instance().assign("A", "100");
    run(EvaluateOp{ex("A")}, with);
    const GiacEngine::Session session;
    const auto seen = GiacEngine::instance().evaluate("A", Angle::RAD);
    check(seen.exactText.find("100") == std::string::npos && seen.exactText.find('7') == std::string::npos,
          "the value from before is gone: " + seen.exactText);
}

// GIAC-01: what a curve may name, however large its text is.
void sampledNames() {
    auto& engine = GiacEngine::instance();
    engine.assign("hidden", "5");
    const auto nested = [](int times, const std::string& inner) {
        std::string text;
        for (int i = 0; i < times; ++i) text += "sin(";
        return text + inner + std::string(size_t(times), ')');
    };
    const auto sum = [](int terms, const std::string& last) {
        std::string text;
        for (int i = 0; i < terms; ++i) text += "sin(x+" + std::to_string(i) + ")+";
        return text + last;
    };
    const auto both = [&](const std::string& text, bool valid, const std::string& what) {
        const auto one = engine.compileNumeric(text.c_str(), "x", true, Angle::RAD);
        const auto two = engine.compileNumeric2D(text.c_str(), "x", "y", Angle::RAD);
        check(one.valid() == valid && two.valid() == valid && (valid || (!one.diagnostic().empty() && !two.diagnostic().empty())),
              what + ": " + one.diagnostic() + ", " + two.diagnostic());
        double value = 0;
        check(engine.evaluateNumeric(one, 1.0, value, Angle::RAD) == valid &&
                  engine.evaluateNumeric2D(two, 1.0, 1.0, value, Angle::RAD) == valid, what + ": the value");
    };
    both("hidden+x", false, "a hidden name first");
    both(sum(2000, "hidden"), false, "after more than 4096 nodes");
    for (const int depth : {40, 70, 100, 300})
        both(nested(depth, "x+hidden"), false, "at depth " + std::to_string(depth));
    both(nested(20, "x"), true, "deep and without one");
    both(sum(90, "x"), true, "long and without one");
    both("sin(x)+", false, "half an expression");
    both(sum(2000, "x"), false, "not seen whole");
    engine.release("hidden");
    // The mark of an input too large does not stay for the next one.
    check(engine.compileNumeric(nested(300, "x").c_str(), "x", true, Angle::RAD).diagnostic() == kInputTooComplex, "too deep");
    check(engine.compileNumeric("  ", "x", true, Angle::RAD).diagnostic() != kInputTooComplex, "a blank text after it");
    check(engine.compileNumeric2D(nested(300, "y").c_str(), "x", "y", Angle::RAD).diagnostic() == kInputTooComplex, "too deep");
    check(engine.compileNumeric2D("x+y", "x", "y", Angle::RAD).valid(), "and a right one after it");
}

// GIAC-04: at any depth that the contract allows, numbers or a refusal that says why.
void nestedDeeply() {
    const struct { const char *before, *after; } kinds[] = {
        {"sin(", ")"}, {"sqrt(", ")"}, {"abs(", ")"}, {"(", ")"}, {"frac(1,1+", ")"}, {"frac(", ",2)"},
        {"1.01^(", ")"}, {"ln(3+", ")"}, {"2-(", ")"}};
    for (const auto& kind : kinds) {
        int answered = 0, refusedAll = 0;
        for (int depth = 1; depth < 40; ++depth) {
            std::string text, back;
            for (int i = 0; i < depth; ++i) {
                text += kind.before;
                back += kind.after;
            }
            text += "x" + back;
            const std::string what = std::string(kind.before) + " " + std::to_string(depth) + " times";
            const auto honest = [&](const MathResult& r, bool value) {
                const bool no = r.status != MathStatus::Success && r.diagnostics.code == MathErrorCode::InputTooLarge;
                check(no || value, what + told(r));
                answered += !no;
                refusedAll += no;
            };
            const auto curve = run(SampleOp{ex(text), "x", {0.5, 1, 3}});
            const auto* points = std::get_if<Samples>(&curve.payload);
            honest(curve, points && std::isfinite(points->y[1]));
            SampleOp plane{ex(text), "x", {0.5, 1, 2}};
            plane.secondVariable = "y";
            plane.secondRange = {0.5, 1, 2};
            const auto flat = run(plane);
            const auto* cells = std::get_if<SampleGrid>(&flat.payload);
            honest(flat, cells && std::isfinite(cells->values[0]));
            // An exact 1.01^1.01^1.01 takes Giac minutes, and nothing can stop it yet.
            if (text[1] == '.') continue;
            const auto number = run(EvaluateOp{ex(std::string(text).replace(text.rfind('x'), 1, "0.5"))});
            honest(number, std::get_if<Values>(&number.payload) != nullptr);
        }
        std::printf("%s: %d answered, %d refused\n", kind.before, answered, refusedAll);
        check(answered > 20, std::string(kind.before) + " at usual depths");
    }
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

// GIAC-05: a very small number is not 0, and 0 is not a very small number.
// GIAC-18: Simplify of two nested roots of numbers did not end when no simpler form is there.
void rootsOfNumbers() {
    for (const auto& [f, form] : {
             std::pair("1*sqrt(5+sqrt(5))+2*sqrt(5-3*sqrt(5))", ""), std::pair("sqrt(8-sqrt(3))+sqrt(5)+1", ""),
             std::pair("5*sqrt(7+3*sqrt(2))+2*sqrt(7-3*sqrt(2))", ""), std::pair("sqrt(2-sqrt(7))+3*sqrt(6-sqrt(7))", ""),
             std::pair("sqrt(2+sqrt(3))+sqrt(2-sqrt(3))", "sqrt(6)"), std::pair("sqrt(2+sqrt(2))*sqrt(2-sqrt(2))", "sqrt(2)"),
             std::pair("sqrt(3+sqrt(2))*sqrt(3-sqrt(2))", "sqrt(7)"), std::pair("sqrt(3+2*sqrt(2))+sqrt(5)", "sqrt(2)+sqrt(5)+1"),
             std::pair("sqrt(3+sqrt(5))*(sqrt(10)-sqrt(2))", "4"), std::pair("sin(frac(2*pi,5))", "")}) {
        const auto start = std::chrono::steady_clock::now();
        auto with = context();
        with.domain = SolveDomainPolicy::RealAndComplex;   // sqrt(5-3*sqrt(5)) is not real
        const auto r = run(TransformOp{AlgebraTransform::Simplify, ex(f)}, with);
        const auto* v = std::get_if<Values>(&r.payload);
        const std::string text = v ? v->items[0].exactText : "";
        check(v && (*form ? text == form : text.size() < 60), std::string("simplified ") + f + ": " + text + told(r));
        check(std::chrono::steady_clock::now() - start < std::chrono::seconds(10), std::string("it ends: ") + f);
    }
    const auto area = run(IntegralOp{ex("sqrt(abs(x-sqrt(2)))"), "x", ex("1"), ex("2")});
    const auto* v = std::get_if<Values>(&area.payload);
    check(v && std::fabs(std::strtod(v->items[0].approximateText.c_str(), nullptr) - 0.476617998258) < 1e-9,
          "the area of sqrt(abs(x-sqrt(2))): " + (v ? v->items[0].approximateText : told(area)));
}

// GIAC-17: a root of a square is an absolute value, also inside of an integral.
void rootsOfSquares() {
    for (const auto& [f, form] : {std::pair("sqrt(x+1-2*sqrt(x))", "abs(sqrt(x)-1)"),
                                  std::pair("sqrt(x+1+2*sqrt(x))", "sqrt(x)+1"),
                                  std::pair("sqrt(3-2*sqrt(2))", "sqrt(2)-1"),
                                  std::pair("sqrt(0-3+2*sqrt(2))", "i*sqrt(2)-i"),
                                  std::pair("sqrt(0-3-2*sqrt(2))", "i*sqrt(2)+i")}) {
        auto complex = context();
        complex.domain = SolveDomainPolicy::RealAndComplex;
        const auto r = run(EvaluateOp{ex(f)}, complex);
        const auto* v = std::get_if<Values>(&r.payload);
        check(v && v->items[0].exactText == form, std::string(f) + " is " + (v ? v->items[0].exactText : told(r)));
    }
    struct Case { const char* f; double (*value)(double); };
    for (const Case& c : {
             Case{"sqrt(x+1-2*sqrt(x))", [](double x) { return std::fabs(std::sqrt(x) - 1); }},
             Case{"frac(1,sqrt(x+4-4*sqrt(x)))", [](double x) { return 1 / std::fabs(std::sqrt(x) - 2); }},
             Case{"frac(sqrt(x),sqrt(x+1-2*sqrt(x)))", [](double x) { return std::sqrt(x) / std::fabs(std::sqrt(x) - 1); }},
             // ln(0) in it before: the root under it is a square after x=(t^2-1)/2
             Case{"frac(1,sqrt(x+1+sqrt(2*x+1)))", [](double x) { return 1 / std::sqrt(x + 1 + std::sqrt(2 * x + 1)); }},
             // GIAC-22: the wrong sign of a root, so the slope of another function
             Case{"sqrt(5-x*sqrt(5))", [](double x) { return std::sqrt(5 - x * std::sqrt(5.0)); }},
             Case{"sqrt(5-sqrt(2*x+1))", [](double x) { return std::sqrt(5 - std::sqrt(2 * x + 1)); }},
             Case{"sqrt(5-sqrt(x+frac(1,2)))", [](double x) { return std::sqrt(5 - std::sqrt(x + 0.5)); }},
             Case{"sqrt(4-x+sqrt(2*x+1))", [](double x) { return std::sqrt(4 - x + std::sqrt(2 * x + 1)); }},
             Case{"frac(1,sqrt(4-x-sqrt(x+frac(1,2))))", [](double x) { return 1 / std::sqrt(4 - x - std::sqrt(x + 0.5)); }},
             Case{"x*sqrt(x+sqrt(9-2*x))", [](double x) { return x * std::sqrt(x + std::sqrt(9 - 2 * x)); }},
             // with a constant i before
             Case{"x*sqrt(x+sqrt(2*x+1))", [](double x) { return x * std::sqrt(x + std::sqrt(2 * x + 1)); }},
             Case{"frac(x,sqrt(x+1-sqrt(2*x+1)))", [](double x) { return x / std::sqrt(x + 1 - std::sqrt(2 * x + 1)); }}}) {
        const auto r = run(IntegralOp{ex(c.f), "x", {}, {}});
        const auto* v = std::get_if<Values>(&r.payload);
        const std::string text = v ? v->items[0].exactText : "0";
        const auto there = GiacEngine::instance().evaluate(("evalf(subst(" + text + ",x=0.8))").c_str(), Angle::RAD);
        check(there.exactText.find('i') == std::string::npos, std::string("a real antiderivative of ") + c.f + ": " + there.exactText);
        for (const double x : {0.3, 0.8, 2.4, 6.1}) {
            if (!std::isfinite(c.value(x))) continue;
            const std::string at = std::to_string(x);
            const auto difference = GiacEngine::instance().evaluate(
                ("evalf(subst(" + text + ",x=" + at + "+0.001)-subst(" + text + ",x=" + at + "-0.001))").c_str(), Angle::RAD);
            const auto& number = difference.approximateText.empty() ? difference.exactText : difference.approximateText;
            check(v && std::fabs(std::strtod(number.c_str(), nullptr) / 0.002 / c.value(x) - 1) < 1e-4,
                  std::string("the antiderivative of ") + c.f + " at " + at + ": " + text + ": " + number);
        }
    }
}

// GIAC-23, 24: found by random expressions and their values.
void valuesStay() {
    const auto slopeAt = [](const char* f, const char* x) {
        const auto r = run(DerivativeOp{ex(f), "x", ex(x)});
        const auto* v = std::get_if<Values>(&r.payload);
        const std::string text = !v ? "" : v->items[0].approximateText.empty() ? v->items[0].exactText : v->items[0].approximateText;
        return text.empty() ? NAN : std::strtod(text.c_str(), nullptr);
    };
    // asin' took the wrong branch of the root in it
    const auto slope = run(DerivativeOp{ex("asin(frac(sqrt(4*x+2)+1,sqrt(19)))"), "x", {}});
    const auto* s = std::get_if<Values>(&slope.payload);
    check(s && s->items[0].exactText.find("rootof") == std::string::npos, "the slope of asin of a root: " +
          (s ? s->items[0].exactText : told(slope)));
    for (const double x : {0.25, 0.75, 1.5}) {
        const double u = (std::sqrt(4 * x + 2) + 1) / std::sqrt(19.0);
        const double wanted = 2 / std::sqrt(4 * x + 2) / std::sqrt(19.0) / std::sqrt(1 - u * u);
        const auto text = std::to_string(int(x * 4)) + ",4)";
        const double got = slopeAt("asin(frac(sqrt(4*x+2)+1,sqrt(19)))", ("frac(" + text).c_str());
        check(std::fabs(got - wanted) < 1e-9, "the slope of asin of a root at " + std::to_string(x) + ": " + std::to_string(got));
    }
    // |sin(x^2-4)| was sin(x^2-4)
    values(run(EvaluateOp{ex("abs(sin(x^2-4))")}), "abs(sin(x^2-4))", nullptr, "the absolute value of a sine");
    check(std::fabs(slopeAt("abs(sin(4-x^2))", "frac(17,10)") + 1.5118491570) < 1e-8, "and its slope");
    // The stack was full, or it took for ever.
    for (const char* f : {"frac(sin(4-x^2),sqrt(x)+sqrt(x))*atan(x^2+1)", "sqrt(sin(5-x))-atan(frac(2*x+1,2))",
                          "frac(abs(sin(5-x)),acos(frac(acos(frac(x,4)),4)))"}) {
        const auto start = std::chrono::steady_clock::now();
        const auto r = run(TransformOp{AlgebraTransform::Simplify, ex(f)});
        check(std::holds_alternative<Values>(r.payload), std::string("simplified ") + f + told(r));
        check(std::chrono::steady_clock::now() - start < std::chrono::seconds(5), std::string("it ends: ") + f);
    }
    // another sign of a root
    const auto r = run(TransformOp{AlgebraTransform::Simplify, ex("ln(sqrt(2*x+1)-x+1)*sin(frac(sqrt(x),2))")});
    const auto* v = std::get_if<Values>(&r.payload);
    check(v && v->items[0].exactText == "ln(sqrt(2*x+1)-x+1)*sin(sqrt(x)/2)", "the sign of a root stays: " +
          (v ? v->items[0].exactText : told(r)));
}

// GIAC-26: i may be a step on the way to a real answer, but not in it.
void realForms() {
    auto complexAllowed = context();
    complexAllowed.domain = SolveDomainPolicy::RealAndComplex;
    const auto exact = [](const MathResult& r) {
        const auto* v = std::get_if<Values>(&r.payload);
        return v ? v->items[0].exactText : told(r);
    };
    for (const auto& [f, wanted] : {std::pair("e^(x^2)", "sqrt(pi)/2*erfi(x)"), std::pair("e^(0-x^2)", "sqrt(pi)/2*erf(x)")}) {
        const auto text = exact(run(IntegralOp{ex(f), "x"}));
        check(text == wanted, std::string("the antiderivative of ") + f + ": " + text);
    }
    // Compared with the function: the slope between two near places.
    for (const char* f : {"e^(x^2)", "e^(x^2+x)", "x^2*e^(x^2)", "e^(2*x^2)", "frac(e^x,sqrt(x))", "sinh(x^2)",
                          "3*e^(frac(x^2,3))", "e^(x^2)+e^(0-x^2)+x", "x^4*e^(x^2)", "e^(3*x^2-x)"}) {
        const auto text = exact(run(IntegralOp{ex(f), "x"}));
        auto number = [&](const std::string& of, const char* x) {
            const auto r = GiacEngine::instance().evaluate(("evalf(subst(" + of + ",x=" + x + "))").c_str(), Angle::RAD);
            return std::strtod((r.approximateText.empty() ? r.exactText : r.approximateText).c_str(), nullptr);
        };
        const auto at = run(DerivativeOp{ex(std::string("x*(") + f + ")"), "x", {}});
        const double slope = (number(text, "1.201") - number(text, "1.199")) / 0.002;
        const auto area = run(IntegralOp{ex(f), "x", ex("frac(1199,1000)"), ex("frac(1201,1000)")});
        const auto* v = std::get_if<Values>(&area.payload);
        const double wanted = v ? std::strtod((v->items[0].approximateText.empty() ? v->items[0].exactText
                                                                                   : v->items[0].approximateText).c_str(), nullptr) / 0.002 : NAN;
        check(text.find("erfi(") != std::string::npos && std::fabs(slope - wanted) < 1e-6 * std::fabs(wanted),
              std::string("a real formula with its slope: ") + f + ": " + text + ": " + std::to_string(slope) + ", " + std::to_string(wanted));
        check(at.status == MathStatus::Success, "the product has a slope");
    }
    // Real, but without a way to write it here. Not real at all.
    for (const char* f : {"sin(x^2)", "cos(x^2)", "frac((x+4)^(frac(1,3)),x+1)"}) {
        refused(run(IntegralOp{ex(f), "x"}), MathErrorCode::UnsupportedOperation, std::string("no real form: ") + f);
        check(std::holds_alternative<Values>(run(IntegralOp{ex(f), "x", ex("0"), ex("1")}).payload), std::string("but an area: ") + f);
    }
    refused(run(IntegralOp{ex("sqrt(0-1-x^2)"), "x"}), MathErrorCode::InvalidDomain, "the function has no real value");
    // With complex values allowed nothing changes.
    for (const char* f : {"e^(x^2)", "sin(x^2)", "sqrt(0-1-x^2)"}) {
        const auto text = exact(run(IntegralOp{ex(f), "x"}, complexAllowed));
        check(text.find('i') != std::string::npos && text.find("erfi") == std::string::npos, std::string("complex allowed: ") + f + ": " + text);
    }
    // The function itself
    for (const auto& [x, wanted] : {std::pair("0.001", 0.00112837954322), std::pair("1", 1.6504257587975), std::pair("-1", -1.6504257587975),
                                    std::pair("5", 8298273880.6768), std::pair("26", 7.4157e291)}) {
        const auto r = GiacEngine::instance().evaluate((std::string("evalf(erfi(") + x + "))").c_str(), Angle::RAD);
        const double got = std::strtod((r.approximateText.empty() ? r.exactText : r.approximateText).c_str(), nullptr);
        const double z = std::strtod(x, nullptr);
        check(std::fabs(z) > 20 ? std::fabs(got / (std::exp(z * z) / z / std::sqrt(M_PI) * (1 + 0.5 / z / z)) - 1) < 1e-5
                                : std::fabs(got / wanted - 1) < 1e-11, std::string("erfi(") + x + "): " + r.exactText + " " + r.approximateText);
    }
}

void smallNumbers() {
    // GIAC-15: abs() took it for 0.
    const auto absolute = run(EvaluateOp{ex("abs(frac(sqrt(2),10^13)-frac(1,10^14))")});
    const auto* a = std::get_if<Values>(&absolute.payload);
    check(a && std::fabs(std::strtod(a->items[0].approximateText.c_str(), nullptr) - 1.31421356237e-13) < 1e-22,
          "the absolute value of a small number: " + (a ? a->items[0].exactText : std::string()));
    const auto near = [](const MathResult& r, double wanted, const std::string& what) {
        const auto* v = std::get_if<Values>(&r.payload);
        const std::string text = !v ? "" : v->items[0].approximateText.empty() ? v->items[0].exactText
                                                                              : v->items[0].approximateText;
        const double got = text.empty() ? NAN : std::strtod(text.c_str(), nullptr);
        check(std::fabs(got - wanted) <= 1e-9 * std::fabs(wanted), what + ": " + text + told(r));
    };
    const auto area = [](const char* f, const char* from, const char* to) {
        return run(IntegralOp{ex(f), "x", ex(from), ex(to)});
    };
    const double quartic = 0.866972987339911;   // of 1/(x^4+1) from 0 to 1
    for (const int digits : {8, 10, 20, 40}) {
        const std::string small = "10^(0-" + std::to_string(digits) + ")";
        const double unit = std::pow(10.0, -digits);
        near(run(EvaluateOp{ex(small + "*(sqrt(2)+sqrt(3))")}), unit * (std::sqrt(2.0) + std::sqrt(3.0)), "a sum of roots " + small);
        near(run(EvaluateOp{ex("frac(" + small + ",1+sqrt(2))")}), unit * (std::sqrt(2.0) - 1), "a quotient " + small);
        near(run(TransformOp{AlgebraTransform::Simplify, ex(small + "*(sqrt(6)-sqrt(2)*sqrt(3)+pi)")}), unit * M_PI, "simplify " + small);
        near(area(("frac(" + small + ",x^4+1)").c_str(), "0", "1"), unit * quartic, "an area " + small);
        near(area((small + "*x").c_str(), "1", "2"), unit * 1.5, "a simple area " + small);
        near(run(DerivativeOp{ex(small + "*x^2"), "x", ex("2")}), unit * 4, "a slope " + small);
        refused(area((small + "*sqrt(x)").c_str(), "0-1", "1"), MathErrorCode::InvalidDomain, "a small complex area " + small);
        refused(run(DerivativeOp{ex(small + "*x*sqrt(x)"), "x", ex("0")}), MathErrorCode::InvalidDomain,
                "small and complex beside the point " + small);
        const auto none = roots({{"x^2", ("0-" + small).c_str()}}, {"x"});
        check(none.set && none.set->kind == SolutionSetKind::NoSolution, "no real root of x^2 = -" + small + " " + none.all);
    }
    near(run(EvaluateOp{ex("(1+10^(0-12))*sqrt(2)-sqrt(2)")}), 1e-12 * std::sqrt(2.0), "a small difference");
    near(run(EvaluateOp{ex("atan(frac(1,3))+atan(frac(1,2))-frac(pi,4)+10^(0-11)")}), 1e-11, "a small rest");
    values(run(EvaluateOp{ex("sqrt(2+sqrt(3))-frac(sqrt(6),2)-frac(sqrt(2),2)")}), "0", nullptr, "and this is 0");
    values(area("x^3", "0-1", "1"), "0", nullptr, "an odd function");
    values(area("10^(0-20)*sin(x)", "0-1", "1"), "0", nullptr, "a small odd function");
}

// GIAC-06: Giac took hours for four roots inside each other, and nothing can stop it.
void nestedRootsEnd() {
    for (const char* inner : {"1", "x"}) {
        std::string text = inner;
        double at2 = inner[0] == 'x' ? 2 : 1;
        for (int i = 0; i < 6; ++i) {
            text = "sqrt(1+" + text + ")";
            at2 = std::sqrt(1 + at2);
        }
        const auto start = std::chrono::steady_clock::now();
        const auto f = ex(text);
        const auto value = run(EvaluateOp{f});
        const auto* v = std::get_if<Values>(&value.payload);
        check(v && (inner[0] == 'x' || std::fabs(std::strtod(v->items[0].approximateText.c_str(), nullptr) - at2) < 1e-11),
              "nested roots of " + text + told(value));
        for (const auto kind : {AlgebraTransform::Simplify, AlgebraTransform::Expand}) {
            const auto same = run(TransformOp{kind, f});
            check(same.status == MathStatus::Success, "nested roots, transformed" + told(same));
        }
        refused(run(TransformOp{AlgebraTransform::Factor, f}), MathErrorCode::InputTooLarge, "nested roots, factored");
        run(DerivativeOp{f, "x", {}});
        run(DerivativeOp{f, "x", ex("2")});
        const auto area = run(IntegralOp{f, "x", ex("2"), ex("2.000001")});
        const auto* a = std::get_if<Values>(&area.payload);
        check(a && std::fabs(std::strtod((a->items[0].approximateText.empty() ? a->items[0].exactText
                                                                              : a->items[0].approximateText).c_str(),
                                         nullptr) / 1e-6 - at2) < 1e-6, "the area under nested roots" + told(area));
        if (inner[0] == 'x')
            refused(run(IntegralOp{f, "x", {}, {}}), MathErrorCode::InputTooLarge, "no antiderivative of nested roots");
        run(SolveOp{{{f, ex("frac(3,2)")}}, {"x"}});
        check(std::chrono::steady_clock::now() - start < std::chrono::seconds(10), "nested roots take too long: " + text);
    }
    // Few levels, but several of them: these crashed or did not end.
    const auto start2 = std::chrono::steady_clock::now();
    const auto number = [](const char* text, double wanted) {
        const auto r = run(EvaluateOp{ex(text)});
        const auto* v = std::get_if<Values>(&r.payload);
        check(v && std::fabs(std::strtod(v->items[0].approximateText.c_str(), nullptr) - wanted) < 1e-11,
              std::string("several nested roots: ") + text + told(r));
        const auto simple = run(TransformOp{AlgebraTransform::Simplify, ex(text)});
        const auto* s = std::get_if<Values>(&simple.payload);
        check(s && std::fabs(std::strtod(s->items[0].approximateText.c_str(), nullptr) - wanted) < 1e-11,
              std::string("several nested roots, simplified: ") + text + told(simple));
    };
    const double p = std::sqrt(1 + std::sqrt(2.0)), q = std::sqrt(1 + std::sqrt(3.0));
    number("frac(1,sqrt(2)*sqrt(1+sqrt(2)))+frac(1,sqrt(3)*sqrt(1+sqrt(3)))", 1 / (std::sqrt(2.0) * p) + 1 / (std::sqrt(3.0) * q));
    number("frac(1+frac(1,sqrt(2)),sqrt(1+sqrt(2)))+frac(1+frac(1,sqrt(3)),sqrt(1+sqrt(3)))",
           (1 + 1 / std::sqrt(2.0)) / p + (1 + 1 / std::sqrt(3.0)) / q);
    number("(1+2^(frac(1,3)))^(frac(1,3))+(2+2^(frac(1,3)))^(frac(1,3))",
           std::cbrt(1 + std::cbrt(2.0)) + std::cbrt(2 + std::cbrt(2.0)));
    number("sqrt(1+sqrt(2))+sqrt(1+sqrt(3))+sqrt(1+sqrt(5))", p + q + std::sqrt(1 + std::sqrt(5.0)));
    values(run(EvaluateOp{ex("sqrt(2+sqrt(3))+sqrt(2-sqrt(3))")}), "sqrt(6)", nullptr, "two nested roots are one");
    // GIAC-10: these became rootof(...), which has no tree.
    for (const char* f : {"2*sqrt(1+sqrt(x))", "x*sqrt(1+sqrt(x))", "frac(4,3)*sqrt(1+sqrt(2+x))",
                          "frac(1,sqrt(1+x))+frac(1,sqrt(1+sqrt(4+x)))"}) {
        const auto r = run(TransformOp{AlgebraTransform::Simplify, ex(f)});
        const auto* v = std::get_if<Values>(&r.payload);
        check(v && r.completeness == Completeness::Complete && v->items[0].exact &&
                  v->items[0].exactText.find("rootof") == std::string::npos,
              std::string("simplified without rootof: ") + f + ": " + (v ? v->items[0].exactText : std::string()));
    }
    for (const char* f : {"sqrt(1+sqrt(x))+sqrt(2+sqrt(x))", "sqrt(1+sqrt(x))+sqrt(1+sqrt(x+1))",
                          "sqrt(1+sqrt(x))*sqrt(1+sqrt(x+1))", "sqrt(1+sqrt(x))+sqrt(2+sqrt(y))",
                          "sqrt(1+x)*sqrt(1+sqrt(4+x))", "sqrt(1+x)+sqrt(1+sqrt(4+x))",
                          "frac(1,sqrt(x)*sqrt(1+sqrt(x)))+frac(1,sqrt(x+1)*sqrt(1+sqrt(x+1)))",
                          "frac(sqrt(1+sqrt(x)),sqrt(2+sqrt(x)))+frac(1,3)",
                          "sqrt(x+sqrt(x+1))+sqrt(x+sqrt(x+2))", "sqrt(1+x)+sqrt(1+sqrt(x))+sqrt(2+sqrt(x+1))"}) {
        check(run(EvaluateOp{ex(f)}).status == MathStatus::Success, std::string("evaluate ") + f);
        for (const auto kind : {AlgebraTransform::Simplify, AlgebraTransform::Expand})
            check(run(TransformOp{kind, ex(f)}).status == MathStatus::Success, std::string("transform ") + f);
    }
    check(std::chrono::steady_clock::now() - start2 < std::chrono::seconds(10), "several nested roots take too long");

    std::string powers = "x";
    for (int i = 0; i < 9; ++i) powers = "(" + powers + ")^(frac(1,2))";
    SampleOp plane{ex(powers + "+y"), "x", {1, 2, 5}};
    plane.secondVariable = "y";
    plane.secondRange = {1, 2, 5};
    const auto start = std::chrono::steady_clock::now();
    const auto flat = run(plane);
    const auto* cells = std::get_if<SampleGrid>(&flat.payload);
    check(cells && std::fabs(cells->values[4] - (std::pow(2.0, 1.0 / 512) + 1)) < 1e-14 &&
              std::chrono::steady_clock::now() - start < std::chrono::seconds(3), "nested powers in a grid" + told(flat));
}

// GIAC-08: Giac read behind the end of an array here and crashed. Its own command is
// used, so the case stays whatever the engine asks for.
void nestedRootsCrash() {
    const auto r = GiacEngine::instance().evaluate(
        "evalf(simplify(1/(sqrt(2)*sqrt(1+sqrt(2)))+1/(sqrt(3)*sqrt(1+sqrt(3)))))", Angle::RAD);
    check(r.ok() && std::fabs(std::strtod(r.exactText.c_str(), nullptr) - 0.804386966087) < 1e-9,
          "fractions with nested roots: " + r.exactText + r.diagnostic);
}

void transforms() {
    const auto to = [](AlgebraTransform kind, const char* text) { return run(TransformOp{kind, ex(text)}); };
    values(to(AlgebraTransform::Expand, "(x+1)^2"), "x^2+2*x+1", nullptr, "expand");
    values(to(AlgebraTransform::Factor, "x^2-1"), "(x-1)*(x+1)", nullptr, "factor");
    values(to(AlgebraTransform::Simplify, "sin(x)^2+cos(x)^2"), "1", nullptr, "simplify");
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
    // GIAC-14: 0 is a root by its exact value, and a number found beside it is 0 only if no
    // other root is there.
    const auto beside = [](const char* left, const char* right, std::vector<double> wanted) {
        const auto found = roots({{left, right}}, {"x"});
        std::vector<double> near;
        if (found.set)
            for (const auto& group : found.set->groups) {
                const auto& root = group.values[0];
                const double number = std::strtod((root.approximateText.empty() ? root.exactText : root.approximateText).c_str(), nullptr);
                if (std::fabs(number) < 0.1) near.push_back(number);
            }
        std::sort(near.begin(), near.end());
        bool same = near.size() == wanted.size();
        for (size_t i = 0; same && i < near.size(); ++i) same = std::fabs(near[i] - wanted[i]) <= 1e-9 * std::fabs(wanted[i]);
        std::string all;
        for (const double number : near) {
            char one[40];
            std::snprintf(one, sizeof one, "%.12g ", number);
            all += one;
        }
        check(same, std::string("the roots beside 0 of ") + left + " = " + right + ": " + all);
    };
    // and a root of its own is not 0, and not noise
    beside("e^x+x", "1+10^(0-20)", {5e-21});
    beside("cos(x)+x", "1+10^(0-18)", {1e-18});
    beside("x*e^x", "10^(0-30)", {1e-30});
    beside("sin(x)", "10^(0-10)*x+10^(0-20)", {1.0000000001e-20});
    beside("e^x-1-x", "10^(0-20)", {-1.41421356235e-10, 1.41421356239e-10});
    beside("x^2", "10^(0-10)*sin(x)", {0, 1e-10});
    beside("sin(x)", "frac(x,3)", {0});
    beside("sin(x)", "10^(0-10)*x", {0});
    beside("sin(x)", "0.0000000001*x", {0});
    beside("sin(x)", "3*10^(0-20)*x", {0});
    beside("sin(x)", "10^(0-7)*x", {0});
    beside("tan(x)", "10^(0-10)*x", {0});
    beside("sin(x)", "x", {0});
    beside("e^x", "1+x", {0});
    beside("sin(x)", "10^(0-10)*x+10^(0-13)", {1.0000000001e-13});   // not 0, however small
    beside("sin(x)", "10^(0-10)*x+10^(0-20)", {1.0000000001e-20});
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

// GIAC-07: an area is a real number only if every value of the function is proven real.
template <class Integral>
void realIntegrands(const Integral& integral) {
    const auto real = [&](const char* f, const char* a, const char* b, double expected) {
        const auto r = integral(f, a, b);
        const auto* v = std::get_if<Values>(&r.payload);
        const auto& text = v ? v->items[0].approximateText.empty() ? v->items[0].exactText
                                                                   : v->items[0].approximateText
                             : std::string();
        check(v && std::fabs(std::strtod(text.c_str(), nullptr) - expected) <= 1e-8 * (1 + std::fabs(expected)),
              std::string("a real area of ") + f + " from " + a + " to " + b + ": " + text + told(r));
    };
    real("sqrt(x)", "0", "4", 16.0 / 3);
    real("ln(x)", "1", "4", 4 * std::log(4.0) - 3);
    // Real only up to a bound, or touching the edge inside.
    real("sqrt(1-x^2)", "0-1", "1", M_PI / 2);
    real("sqrt(x^2-2*x+1)", "0", "2", 1);
    real("sqrt(sin(x))", "0", "pi", 2.39628046947);
    real("sqrt(1-sin(x))", "0", "2", 0.893307668140);
    real("asin(x)", "0-1", "1", 0);
    real("acos(x)", "0-1", "1", M_PI);
    real("sqrt(x-sqrt(2))", "sqrt(2)", "2", 2.0 / 3 * std::pow(2 - std::sqrt(2.0), 1.5));
    real("frac(1,sqrt(x))", "0", "1", 2);
    real("frac(1,sqrt(1-x^2))", "0", "1", M_PI / 2);
    real("x*ln(x)", "0", "1", -0.25);
    real("tan(x)", "0", "frac(pi,4)", std::log(2.0) / 2);

    // GIAC-11: Giac called itself for ever in the first three and read beside a list in the last.
    real("sqrt(abs(x^2-frac(3,2)))", "0", "2", 1.95452484874);
    real("frac(sqrt(x),x^2+x-frac(1,3))", "1", "2", 0.379185566953);
    real("sqrt(abs(x^2+x-frac(4,3)))", "0", "2", 2.29514465525);
    refused(integral("acos(x)-ln(x^2-frac(pi,4))", "0-1", "1"), MathErrorCode::InvalidDomain, "an integral that crashed");
    // GIAC-12: these two crashed in a factorization with pi in it, the second one only
    // where complex values are allowed.
    real("asin(sqrt(abs(x-frac(pi,4))))", "0", "1", 0.583918196);
    {
        auto complexAllowed = context();
        complexAllowed.domain = SolveDomainPolicy::RealAndComplex;
        for (const char* f : {"asin(sqrt(abs(x-frac(pi,4))))", "acos(x)-ln(x^2-frac(pi,4))"}) {
            const auto r = run(IntegralOp{ex(f), "x", ex("0-1"), ex("1")}, complexAllowed);
            check(r.payload.index() == 1 || r.diagnostics.code != MathErrorCode::None, std::string("it ends: ") + f);
        }
        // Giac was left in the middle of it, with complex values on.
        const auto after = run(EvaluateOp{ex("abs(x)")});
        const auto* v = std::get_if<Values>(&after.payload);
        check(v && v->items[0].exactText == "abs(x)", "and it leaves nothing behind: " +
              (v ? v->items[0].exactText : std::string()));
    }

    const auto complex = [&](const char* f, const char* a, const char* b) {
        const auto r = integral(f, a, b);
        refused(r, MathErrorCode::InvalidDomain, std::string("complex values of ") + f + " from " + a + " to " + b);
        check(r.diagnostics.text == kIntegrandComplex, "and it says so: " + r.diagnostics.text);
    };
    complex("sqrt(x)", "0-1", "4");
    complex("ln(x)", "0-1", "4");
    // Between the 24 places that were looked at before.
    complex("sqrt((x-0.3)^2-10^(0-6))", "0", "1");
    complex("sqrt((x-0.3)^2-10^(0-10))", "0", "1");
    complex("sqrt(x^2-x+0.2499)", "0", "1");
    complex("sqrt(x^2-x+0.24999)", "0", "1");
    complex("ln(x-10^(0-7))", "0", "1");
    // The imaginary parts cancel: ln(x) has i*pi on the left, and i*x is odd.
    complex("x*sqrt(x^2-1)", "0-1", "1");
    complex("sin(x)*sqrt(x^2-2)", "0-1", "1");

    const auto unproven = [&](const char* f, const char* a, const char* b) {
        const auto r = integral(f, a, b);
        refused(r, MathErrorCode::UnsupportedOperation, std::string("not proven: ") + f + " from " + a + " to " + b);
        check(r.diagnostics.text == kRealNotProven, "and it says so: " + r.diagnostics.text);
    };
    unproven("sqrt(abs(x-frac(1,3)))^2*frac(1,sqrt(abs(x-frac(1,3))))", "0", "1");   // a pole inside
    unproven("sqrt(x)*sqrt(x-2)", "0-2", "0-1");   // real as a whole, but no part of it is

    // The writer of the applications has no infinity and no free names in a bound.
    const auto status = [](const char* f, const char* a, const char* b, bool realOnly = true) {
        CalculusRequest request;
        request.operation = CalculusOperation::IntegrateIndefinite;
        request.expression = f;
        CalculusDetails details;
        details.lower = a;
        details.upper = b;
        details.realOnly = realOnly;
        const auto r = GiacEngine::instance().calculus(request, details, Angle::RAD);
        return r.ok()                                   ? r.exactText
               : r.diagnostic == kIntegrandComplex &&
                       r.status == MathEngineStatus::Undefined ? std::string("complex")
               : r.diagnostic == kRealNotProven &&
                       r.status == MathEngineStatus::Unsupported ? std::string("unknown")
                                                        : "refused: " + r.diagnostic;
    };
    const auto is = [&](const char* f, const char* a, const char* b, const std::string& wanted) {
        const auto got = status(f, a, b);
        check(got == wanted, std::string(f) + " from " + a + " to " + b + " is " + wanted + ": " + got);
        const auto open = status(f, a, b, false);
        check(open != "complex" && open != "unknown", std::string("no new limit when complex values are allowed: ") + f);
    };
    is("exp(-x)", "0", "+infinity", "1");
    is("1/(1+x^2)", "-infinity", "+infinity", "pi");
    is("1/x^2", "1", "+infinity", "1");
    // Giac makes x of it before it integrates, but the root is complex below 0.
    real("(x^3)^(frac(1,3))", "0-1", "1", 0);   // x for every real x
    real("sqrt(x-x)", "0", "1", 0);
    // Complex only beyond the 1000 that stood for infinity before.
    is("sqrt(5000-x)/(1+x^4)", "0", "+infinity", "complex");
    is("sqrt(x+5000)/(1+x^4)", "-infinity", "0", "complex");
    is("sqrt(q)", "0", "1", "unknown");
    for (const char* f : {"sqrt(x)", "x^2", "ln(x)"}) {
        is(f, "1", "p", "unknown");
        is(f, "p", "q", "unknown");
    }
    is("sqrt(x-p)", "0", "1", "unknown");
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
    for (const char* f : {"x^(frac(3,2))", "x*sqrt(x)", "x^(frac(5,2))"})
        refused(d(f, "0"), MathErrorCode::InvalidDomain, std::string("not real on the left: ") + f);
    const auto close = [](const MathResult& r, double wanted, const std::string& what) {
        const auto* v = std::get_if<Values>(&r.payload);
        const std::string text = !v ? "" : v->items[0].approximateText.empty() ? v->items[0].exactText
                                                                              : v->items[0].approximateText;
        // "1/12" has no decimals beside it
        const size_t slash = text.find('/');
        double got = text.empty() ? NAN : std::strtod(text.c_str(), nullptr);
        if (slash != std::string::npos) got /= std::strtod(text.c_str() + slash + 1, nullptr);
        check(std::fabs(got - wanted) <= 1e-9 * (1 + std::fabs(wanted)), what + ": " + text + told(r));
    };
    values(d("x^(frac(4,3))", "0"), "0", nullptr, "x^(4/3) is real on both sides of 0");
    refused(d("x^(frac(1,3))", "0"), MathErrorCode::InvalidDomain, "x^(1/3) is upright at 0");
    close(run(DerivativeOp{ex("x^(frac(1,3))"), "x", ex("0-8")}), 1.0 / 12, "the slope of x^(1/3) at -8");
    close(run(IntegralOp{ex("x^(frac(1,3))"), "x", ex("0-8"), ex("0-1")}), -11.25, "the area of x^(1/3) below 0");
    close(run(IntegralOp{ex("x^(frac(1,3))"), "x", ex("0-8"), ex("8")}), 0, "and it is odd");
    close(run(IntegralOp{ex("abs(x^(frac(1,3))+1)"), "x", ex("0-8"), ex("8")}), 24.5, "abs() of it");
    close(run(IntegralOp{ex("sqrt(1+x^(frac(4,3)))"), "x", ex("0-8"), ex("0-1")}), 20.0100366518, "a root around it");
    close(run(IntegralOp{ex("sqrt(1+x^(frac(2,3)))"), "x", ex("0-8"), ex("0-1")}), 13.2916203824, "one that did not end");
    refused(d("(1-x)^(frac(3,2))", "1"), MathErrorCode::InvalidDomain, "not real on the right");
    values(d("x^(frac(3,2))", "4"), "3", nullptr, "x^(3/2) at 4");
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
    // Giac takes the exact area for a wrong one here, and its own check finds that.
    const auto inner = GiacEngine::instance().evaluate("integrate(1/(1+x^2),x,0,1)", Angle::DEG);
    check(inner.ok() && std::fabs(std::strtod(inner.exactText.c_str(), nullptr) - 0.78539816339745) < 1e-11,
          "an area inside a calculation in degrees is one number: " + inner.exactText);
    refused(integral("sqrt(x)", "0-1", "1"), MathErrorCode::InvalidDomain, "sqrt is not real below 0");
    refused(integral("ln(x)", "0-1", "1"), MathErrorCode::InvalidDomain, "nor ln");
    refused(integral("ln(x)", "1", "0-1"), MathErrorCode::InvalidDomain, "nor with the bounds turned round");
    values(integral("sqrt(x)", "0", "1"), "2/3", nullptr, "from 0 it is");
    values(integral("ln(x)", "0", "1"), "-1", nullptr, "ln from 0");
    auto complex = context();
    complex.domain = SolveDomainPolicy::RealAndComplex;
    realIntegrands(integral);
    check(run(IntegralOp{ex("sqrt(x)"), "x", ex("0-1"), ex("1")}, complex).payload.index() == 1,
          "a complex area when it is asked for");
    refused(run(IntegralOp{ex("frac(0,0)"), "x", {}, {}}), MathErrorCode::InvalidDomain, "an undefined integrand");
    const auto pole = integral("frac(1,x^2)", "0-1", "1");
    const auto* area = std::get_if<Values>(&pole.payload);
    check(!area || area->items[0].exactText.find("infinity") != std::string::npos ||
              area->items[0].exactText == "undefined", "1/x^2 over 0 has no finite area: " +
              (area ? area->items[0].exactText : std::string()));
    // GIAC-21: with abs() in it Giac looked for a limit, for half a minute and in vain.
    {
        const auto start = std::chrono::steady_clock::now();
        const auto slope = run(DerivativeOp{ex("(3+(3+frac(1,3+abs(x+1)+x^2))^(frac(1,3)))^(frac(1,3))"), "x", ex("2")});
        const auto* v = std::get_if<Values>(&slope.payload);
        check(v && std::fabs(std::strtod((v->items[0].approximateText.empty() ? v->items[0].exactText
                                                                              : v->items[0].approximateText).c_str(), nullptr) +
                             0.000964687) < 1e-9, "a slope of nested cube roots with abs(): " + told(slope));
        check(std::chrono::steady_clock::now() - start < std::chrono::seconds(10), "and it ends");
        const auto at = [](const char* f, const char* x) { return run(DerivativeOp{ex(f), "x", ex(x)}); };
        values(at("abs(x-1)", "3"), "1", nullptr, "right of the corner");
        values(at("abs(x-1)", "0"), "-1", nullptr, "left of it");
        refused(at("abs(x-1)", "1"), MathErrorCode::InvalidDomain, "in the corner");
        values(at("x*abs(x)", "0"), "0", nullptr, "no corner");
    }
    // GIAC-19: asin(-sqrt(2)/sqrt(2)) was a number beside -pi/2, with a part i.
    values(integral("sqrt(2-x^2)", "0-sqrt(2)", "sqrt(2)"), "pi", nullptr, "a half circle");
    values(integral("sqrt(3-x^2)", "0-sqrt(3)", "sqrt(3)"), "3*pi/2", nullptr, "a greater one");
    values(integral("sqrt(2-x^2)", "0-sqrt(2)", "0"), "pi/2", nullptr, "a quarter");
    values(integral("frac(1,sqrt(5-x^2))", "0-sqrt(5)", "sqrt(5)"), "pi", nullptr, "with poles at its ends");
    // GIAC-13: antiderivatives that did not end. Each one is compared with its function.
    for (const auto& [f, slope] : {std::pair("sqrt(x+sqrt(x))", 1.98725774), std::pair("sqrt(x+sqrt(x+1))", 2.06007497),
                                   std::pair("sqrt(x+3)*sqrt(3*x)", 6.23538291),
                                   std::pair("sqrt(1+sqrt(x))+sqrt(2+sqrt(x))", 3.48054964)}) {
        const auto start = std::chrono::steady_clock::now();
        const auto r = integral(f);
        const auto* v = std::get_if<Values>(&r.payload);
        const std::string text = v ? v->items[0].exactText : "0";
        const auto difference = GiacEngine::instance().evaluate(
            ("evalf(subst(" + text + ",x=2.401)-subst(" + text + ",x=2.399))").c_str(), Angle::RAD);
        const auto& number = difference.approximateText.empty() ? difference.exactText : difference.approximateText;
        check(v && r.completeness != Completeness::Unevaluated &&   // one is too deep for a tree
                  std::fabs(std::strtod(number.c_str(), nullptr) / 0.002 - slope) < 1e-5,
              std::string("the antiderivative of ") + f + " has its slope: " + text + ": " + number + ", completeness " + std::to_string(int(r.completeness)) + told(r));
        check(std::chrono::steady_clock::now() - start < std::chrono::seconds(20), std::string("it ends: ") + f);
    }
    // Products of nested roots would take for ever, so Giac is not asked.
    for (const char* f : {"sqrt(1+sqrt(x))*sqrt(2+sqrt(x+1))", "frac(sqrt(x+sqrt(x+3)),sqrt(3*x*sqrt(x+3)))",
                          "frac(sqrt(x+sqrt(5)),(x+1)^(frac(1,3)))",
                          "sqrt(x^2+sqrt(2*x+1))*(x^2+sqrt(x+1))^(frac(1,3))"}) {
        const auto start = std::chrono::steady_clock::now();
        refused(integral(f), MathErrorCode::InputTooLarge, std::string("no antiderivative of ") + f);
        check(std::chrono::steady_clock::now() - start < std::chrono::seconds(5), std::string("refused at once: ") + f);
        check(std::holds_alternative<Values>(integral(f, "1", "2").payload), std::string("but an area: ") + f);
    }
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
    breaks("frac(1,(x-0.3)^2)", -1, 1, 50, {32});
    breaks("(x-0.3)^(0-2)", -1, 1, 50, {32});
    breaks("frac(1,x^2-0.6*x+0.09)", -1, 1, 50, {32});
    breaks("x+frac(0.0001,x-0.3)", -1, 1, 20, {13});
    breaks("x+0.1*frac(abs(x-0.3),x-0.3)", -1, 1, 4, {2});
    breaks("ln(abs(x-0.3))", -1, 1, 50, {32});
    breaks("round(x)", 0.1, 3.1, 7, {1, 3, 5});
    // Continuous, or with a hole only.
    breaks("frac(sin(x),x)", -1, 1.01, 20, {});
    breaks("frac(x^2-0.09,x-0.3)", -1, 1, 20, {});
    breaks("frac(e^x-1,x)", -1, 1.01, 20, {});
    breaks("sqrt(abs(x-0.3))", -1, 1, 20, {});
    breaks("frac(1,x^2+0.0001)", -1, 1.01, 20, {});
    breaks("(x-0.3)*frac(abs(x-0.3),x-0.3)", -1, 1, 20, {});
    breaks("10^9+x", -1, 1, 20, {});
    for (const char* f : {"frac(1,(x-0.3)^2)", "x+0.1*frac(abs(x-0.3),x-0.3)", "x+frac(0.0001,x-0.3)", "tan(x)", "floor(2*x)"}) {
        const auto [s, c] = curve(f, -1.2, 2, 20, 0.01);
        check(c == Completeness::Complete && s.breaks.size() == (std::string(f) == "floor(2*x)" ? 7u : 1u) &&
                  s.x.size() < 12000, std::string("breaks with a tolerance: ") + f + " " +
                  std::to_string(s.breaks.size()) + " in " + std::to_string(s.x.size()) + " points");
    }
    for (const char* f : {"(x-1)^2", "(x-1)^(4-2)", "(x-1)^(frac(4,2))", "frac(1,(x-1)^(0-2))"}) {
        const auto [s, c] = curve(f, -1, 0, 2);
        check(s.y.size() == 2 && std::fabs(s.y[0] - 4) < 1e-12 && std::fabs(s.y[1] - 1) < 1e-12,
              std::string("a whole exponent, however written: ") + f);
    }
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

// ── Acceptance of stage 3 ───────────────────────────────────────────────

// S3-01, S3-02: a name inside the engine is not a name of the user. An expression of the
// API has names of one letter, so the longer ones are given to GiacEngine here. The answer
// has to be the one for the letter w.
struct Asked {
    CalculusOperation operation;
    const char* expression;   // N is the name
    const char* at = "";
    const char* upper = "";
};
struct Got {
    MathEngineStatus status;
    std::string text, diagnostic;
};
Got ask(const Asked& what, const std::string& name, bool realOnly) {
    std::string text;
    for (const char* c = what.expression; *c; ++c) text += *c == 'N' ? name : std::string(1, *c);
    CalculusRequest request;
    request.operation = what.operation;
    request.expression = text;
    request.variable = "x";
    CalculusDetails details;
    details.realOnly = realOnly;
    if (*what.upper) {
        details.lower = what.at;
        details.upper = what.upper;
    } else {
        details.at = what.at;
    }
    const auto r = GiacEngine::instance().calculus(request, details, Angle::RAD);
    return {r.status, r.exactText, r.diagnostic};
}
const char* const kInside[] = {"numos_step", "numos_part", "numos_erfi0", "t_nostep", "t_root", "t_", "x_solve", "t", "u"};

void namesInside() {
    using O = CalculusOperation;
    const Asked all[] = {
        // S3-01
        {O::Differentiate, "N*abs(x)", "0"}, {O::Differentiate, "N*x^2", "0"}, {O::Differentiate, "N*x", "0"},
        {O::Differentiate, "x^2+N", "0"}, {O::Differentiate, "abs(x-2)+N", "2"}, {O::Differentiate, "N*abs(x-2)", "3"},
        {O::Differentiate, "abs(x)*x+N*x", "0"}, {O::Differentiate, "sqrt(x+N)", "2"},
        // S3-02
        {O::IntegrateIndefinite, "sqrt(x)+N"}, {O::IntegrateIndefinite, "sqrt(x+N)"},
        {O::IntegrateIndefinite, "ln(x+N)"}, {O::IntegrateIndefinite, "sqrt(1+sqrt(x))+N"},
        {O::IntegrateIndefinite, "sqrt(N-x)"}, {O::IntegrateIndefinite, "N*e^(x^2)"},
        {O::IntegrateIndefinite, "sqrt(N+sqrt(x+N))"}, {O::IntegrateIndefinite, "sqrt(x)+N", "0", "1"},
        {O::IntegrateIndefinite, "sqrt(x+N)", "0", "1"}, {O::IntegrateIndefinite, "ln(x+N)", "1", "2"},
        {O::IntegrateIndefinite, "sqrt(N-x)", "0", "1"}, {O::IntegrateIndefinite, "sqrt(N^2+x)", "0", "1"},
        {O::IntegrateIndefinite, "sqrt(1+sqrt(x))+N", "0", "1"}};
    auto& engine = GiacEngine::instance();
    const auto withW = [](std::string text, const std::string& name) {
        const auto part = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; };
        for (size_t at = 0; (at = text.find(name, at)) != std::string::npos; ++at)
            if ((at == 0 || !part(text[at - 1])) && (at + name.size() == text.size() || !part(text[at + name.size()])))
                text.replace(at, name.size(), "w");
        return text;
    };
    std::map<std::string, Got> first;
    for (int round = 0; round < 2; ++round)
        for (const bool realOnly : {true, false})
            for (const auto& what : all) {
                const auto wanted = ask(what, "w", realOnly);
                for (const std::string name : kInside) {
                    const auto got = ask(what, name, realOnly);
                    const auto told = std::string("S3-02: ") + what.expression + " with N = " + name + ": " + got.text +
                                      " (" + got.diagnostic + "), wanted " + wanted.text + " (" + wanted.diagnostic + ")";
                    bool same = got.status == wanted.status && got.text.empty() == wanted.text.empty();
                    if (same && !got.text.empty()) {
                        // Other names are sorted in another order, so the value is compared.
                        const std::string mine = withW(got.text, name);
                        if (mine != wanted.text) {
                            const auto difference = engine.evaluate(
                                ("evalf(subst((" + mine + ")-(" + wanted.text + "),[x,w]=[0.37,1.9]))").c_str(), Angle::RAD);
                            const auto& number = difference.approximateText.empty() ? difference.exactText : difference.approximateText;
                            char* end = nullptr;
                            same = std::fabs(std::strtod(number.c_str(), &end)) < 1e-9 && end != number.c_str() && !*end;
                        }
                    }
                    check(same, told);
                    // S3-03: nothing depends on what was asked before.
                    const auto key = name + what.expression + what.at + what.upper + (realOnly ? "r" : "c");
                    if (round == 0) first[key] = got;
                    else check(first[key].text == got.text && first[key].status == got.status, "S3-03: the same again: " + told);
                }
            }
    // The answers of the table itself
    for (const bool realOnly : {true, false}) {
        check(ask({O::Differentiate, "N*abs(x)", "0"}, "numos_step", realOnly).status == MathEngineStatus::Undefined, "S3-01: a corner");
        check(ask({O::Differentiate, "N*x^2", "0"}, "numos_step", realOnly).text == "0", "S3-01: N*x^2");
        check(ask({O::Differentiate, "N*x", "0"}, "numos_step", realOnly).text == "numos_step", "S3-01: N*x");
        check(ask({O::Differentiate, "x^2+N", "0"}, "numos_step", realOnly).text == "0", "S3-01: x^2+N");
    }
    check(ask({O::IntegrateIndefinite, "sqrt(x+N)", "0", "1"}, "numos_part", true).status == MathEngineStatus::Unsupported,
          "S3-02: not proven real for every N");
    // The unknown of a request can have such a name as well.
    for (const char* name : kInside) {
        values(run(DerivativeOp{ex("5"), name, ex("2")}), "0", nullptr, std::string("the slope of 5 by ") + name);
        values(run(IntegralOp{ex("sqrt(2)"), name, ex("0"), ex("1")}), "sqrt(2)", nullptr, std::string("an area by ") + name);
    }
    // S3-03, through the service
    const auto plain = [] {
        const auto r = run(IntegralOp{ex("sqrt(x+sqrt(x))"), "x"});
        const auto* v = std::get_if<Values>(&r.payload);
        return v ? v->items[0].exactText : told(r);
    };
    const auto before = plain();
    ask(all[0], "numos_step", true);
    ask(all[9], "numos_part", true);
    check(plain() == before, "S3-03: an answer after others");
}

// A name is refused by every operation, or every operation can use it for its unknown.
// Giac reads some free names as a function, a number, a unit or half a command.
void namesOfUnknowns() {
    const auto every = [&](const std::string& name) {
        SampleOp curve;
        curve.expression = ex("5");
        curve.variable = name;
        curve.range = {0, 1, 3};
        auto columns = curve, rows = curve;
        columns.secondVariable = rows.variable = "y";
        rows.secondVariable = name;
        columns.secondRange = rows.secondRange = {0, 1, 3};
        const auto five = ex("5"), y = ex("y");
        return std::vector<Operation>{
            SolveOp{{{five, five}}, {name}, false}, SolveOp{{{y, five}}, {name}, false},
            SolveOp{{{y, five}, {ex("w"), ex("1")}}, {"y", name}, true},
            DerivativeOp{five, name, {}}, DerivativeOp{y, name, ex("2")}, IntegralOp{five, name, {}, {}},
            IntegralOp{five, name, ex("0"), ex("1")}, IntegralOp{five, name, ex("0"), y},
            IntegralOp{ex("sqrt(y)"), name, ex("1"), ex("2")}, curve, columns, rows};
    };
    // What a result says, with the name of the unknown taken out.
    const auto told = [](const MathResult& r, const std::string& name) {
        std::string out = std::to_string(int(r.diagnostics.code)) + "/" + std::to_string(int(r.completeness)) + ":";
        const std::function<void(const EngineResultNode&)> tree = [&](const EngineResultNode& node) {
            out += std::to_string(int(node.kind)) + (node.kind == K::Symbol && node.text == name ? "N" : node.text) + "(";
            for (const auto& child : node.children) tree(child);
            out += ")";
        };
        if (const auto* v = std::get_if<Values>(&r.payload)) {
            if (v->items[0].exact) tree(v->items[0].exact->tree);
            if (v->items[0].approximate) tree(v->items[0].approximate->tree);
        } else if (const auto* s = std::get_if<RootSet>(&r.payload)) {
            out += "set " + std::to_string(int(s->kind));
            for (const auto& group : s->groups)
                for (const auto& root : group.values) tree(root.exactValue);
        } else if (const auto* c = std::get_if<Samples>(&r.payload)) {
            for (const double value : c->y) out += std::to_string(value) + ",";
        } else if (const auto* g = std::get_if<SampleGrid>(&r.payload)) {
            for (const double value : g->values) out += std::to_string(value) + ",";
        }
        return out;
    };
    std::vector<std::string> wanted;
    for (const auto& operation : every("t")) wanted.push_back(told(run(operation), "t"));
    for (const char* name :
         {"limit", "series", "derive", "gcd", "factor", "sum", "sign", "floor", "red", "step", "to", "list", "mod",
          "and", "if", "while", "Infinity", "theta", "G", "_n", "_m", "t_", "x_s", "x_d", "x_i", "x_l", "x_v", "x_f"}) {
        const auto operations = every(name);
        for (size_t i = 0; i < operations.size(); ++i) {
            const auto got = told(run(operations[i]), name);
            check(got == wanted[i], std::string("S1-NAMES: operation ") + std::to_string(i) + " by " + name + ": " + got +
                                        ", wanted " + wanted[i]);
        }
    }
    for (const char* name : {"infinity", "inf", "oo", "plus_inf", "minus_inf", "unsigned_inf", "undef", "pi", "Pi", "PI",
                             "e", "i", "I", "euler_gamma", "true", "false", "True", "False", "numos_Ans",
                             "numos_PreAns", "numos_M", "sin", "integrate"})
        for (const auto& operation : every(name))
            refused(run(operation), MathErrorCode::InvalidRequest, std::string("S1-NAMES: not a free name: ") + name);

    values(run(IntegralOp{ex("5"), "t", ex("0"), ex("1")}), "5", nullptr, "S1-NAMES: the area under 5");
    // 5*red is not an input: Giac would read 5*63488.
    const auto reuse = [](const char* name) {
        const auto r = run(IntegralOp{ex("5"), name, {}, {}});
        const auto* v = std::get_if<Values>(&r.payload);
        return v ? v->items[0].reuse : ResultReusePolicy::NonReusable;
    };
    check(reuse("t") == ResultReusePolicy::FullyRoundTrippable && reuse("theta") == ResultReusePolicy::FullyRoundTrippable &&
              reuse("red") == ResultReusePolicy::DisplayOnly && reuse("gcd") == ResultReusePolicy::DisplayOnly &&
              reuse("_n") == ResultReusePolicy::DisplayOnly,
          "S1-NAMES: a name that Giac does not read back stays out of new expressions");
    // Giac gives a type to a name that ends so, and a bound became a text.
    for (const std::string name : {"x_s", "x_d", "x_i", "x_l", "x_v", "x_f"}) {
        CalculusRequest request;
        request.operation = CalculusOperation::IntegrateIndefinite;
        request.expression = name + "^2+abs(" + name + ")";
        request.variable = name;
        CalculusDetails details;
        details.lower = "-1";
        details.upper = "1";
        const auto r = GiacEngine::instance().calculus(request, details, Angle::RAD);
        check(r.ok() && r.exactText == "5/3", "S1-NAMES: an area by " + name + ": " + r.exactText + " " + r.diagnostic);
    }
}

// The letters of the keyboard, inside the expression too. e, i and I are constants of an
// engine, A-F and M are stored.
void everyLetter() {
    for (char c = 'A'; c <= 'z'; ++c) {
        if (!std::isalpha(static_cast<unsigned char>(c))) continue;
        const std::string name(1, c), square = name + "^2";
        const auto area = run(IntegralOp{ex(square), name, ex("0"), ex("3")});
        const auto slope = run(DerivativeOp{ex(square), name, ex("3")});
        const auto roots = run(SolveOp{{{ex(square), ex("4")}}, {name}, false});
        if (std::string("ABCDEFMeiI").find(c) != std::string::npos) {
            for (const auto* r : {&area, &slope, &roots})
                refused(*r, MathErrorCode::InvalidRequest, "S1-NAMES: not an unknown: " + name);
            continue;
        }
        values(area, "9", nullptr, "S1-NAMES: the area under the square of " + name);
        values(slope, "6", nullptr, "S1-NAMES: the slope of the square of " + name);
        const auto* set = std::get_if<RootSet>(&roots.payload);
        check(set && roots.completeness == Completeness::Complete && set->groups.size() == 2 &&
                  set->groups[0].values[0].exactText == "-2" && set->groups[1].values[0].exactText == "2",
              "S1-NAMES: the roots of the square of " + name + told(roots));
    }
}

// In a copy of the program with an alarm, before the worker starts: nothing can stop a
// calculation that does not end. In degrees sin(2) is sin(pi/90) for Giac.
void slopesInDegreesEnd() {
    const struct { const char* f; const char* at; double slope; } cases[] = {
        {"sin(x)", "7", 0.0173231983}, {"sin(x)", "2", 0.0174426604}, {"sin(x)", "10", 0.0171881378},
        {"tan(x)", "2", 0.0174745761}};
    for (const auto& c : cases) {
        std::fflush(nullptr);
        const pid_t child = fork();
        if (child == 0) {
            alarm(5);
            Running running;
            g_run = &running;
            const auto r = run(DerivativeOp{ex(c.f), "x", ex(c.at)}, context(Angle::DEG));
            const auto* v = std::get_if<Values>(&r.payload);
            _exit(v && std::fabs(std::strtod(v->items[0].approximateText.c_str(), nullptr) - c.slope) < 1e-9 ? 0 : 1);
        }
        int status = -1;
        const bool ended = child > 0 && waitpid(child, &status, 0) == child;
        check(ended && WIFEXITED(status) && WEXITSTATUS(status) == 0,
              std::string("S3: the slope of ") + c.f + " at " + c.at + " degrees is found within 5 s" +
                  (ended && WIFSIGNALED(status) ? ": stopped by signal " + std::to_string(WTERMSIG(status)) : ""));
    }
}

// S3: a sine of a part of pi has i beside a root of unity, and a square root can be there
// too. Bringing them into one form did not end. Now all of them are in one field, and a
// form that was found before is still found. Each in a copy of the program with an alarm.
void rootsOfUnityEnd() {
    const double degree = std::acos(-1.0) / 180;
    struct Case { std::string name; Operation operation; Angle angle; double number; std::string form; };
    std::vector<Case> cases;
    const auto slope = [&](const char* f, const char* at, double wanted) {
        cases.push_back({std::string("the slope of ") + f + " at " + at + " degrees", DerivativeOp{ex(f), "x", ex(at)},
                         Angle::DEG, wanted, ""});
    };
    for (const int at : {1, 6, 14, 22, 50, 90, 100, 302, 3602})
        slope("sin(x)", std::to_string(at).c_str(), degree * std::cos(at * degree));
    slope("sin(x)", "0-10", degree * std::cos(10 * degree));
    slope("sin(x)", "frac(5,2)", degree * std::cos(2.5 * degree));
    slope("sin(x)", "frac(367,10)", degree * std::cos(36.7 * degree));
    for (const int at : {3, 6, 10}) {
        const double t = at * degree;
        const std::string text = std::to_string(at);
        slope("cos(x)", text.c_str(), -degree * std::sin(t));
        slope("tan(x)", text.c_str(), degree / std::cos(t) / std::cos(t));
        slope("x*sin(x)", text.c_str(), std::sin(t) + t * std::cos(t));
        slope("sin(x)*cos(3*x)", text.c_str(), degree * (std::cos(t) * std::cos(3 * t) - 3 * std::sin(t) * std::sin(3 * t)));
        slope("frac(x,1+sin(x))", text.c_str(), (1 + std::sin(t) - t * std::cos(t)) / std::pow(1 + std::sin(t), 2));
        slope("sqrt(2+sin(x))", text.c_str(), degree * std::cos(t) / 2 / std::sqrt(2 + std::sin(t)));
        slope("sin(x)+sqrt(2)*cos(x)", text.c_str(), degree * (std::cos(t) - std::sqrt(2.0) * std::sin(t)));
        slope("sin(cos(x))", text.c_str(), -degree * degree * std::sin(t) * std::cos(std::cos(t) * degree));
    }
    // sin(x)*cos(3*x) at 78 has a nested root beside a root of order 60
    slope("sin(x)*cos(3*x)", "78", 0.0393014405162);
    {   // the root of a large number beside a root of unity
        const double t = 100 * degree;
        slope("sin(x)*sqrt(x^2+1)", "100",
              degree * std::cos(t) * std::sqrt(10001.0) + std::sin(t) * 100 / std::sqrt(10001.0));
    }
    {   // roots of unity of a large order: the powers of one number had exponents in the thousands
        const double t = 12.34 * degree;
        slope("sin(x)*sin(2*x)*sin(4*x)", "12.34",
              degree * (std::cos(t) * std::sin(2 * t) * std::sin(4 * t) + 2 * std::sin(t) * std::cos(2 * t) * std::sin(4 * t) +
                        4 * std::sin(t) * std::sin(2 * t) * std::cos(4 * t)));
    }
    for (const auto& [f, form] : {
             std::pair("pi*sin(frac(pi,9))", ""), std::pair("sqrt(3)*sin(frac(4*pi,9))", ""),
             std::pair("cos(frac(pi,5))*cos(frac(pi,7))", ""), std::pair("pi*tan(frac(pi,90))", ""),
             std::pair("pi*sin(frac(pi,16))", "pi*sin(pi/16)"), std::pair("pi*sin(frac(pi,9))*cos(frac(pi,9))", ""),
             std::pair("sin(frac(pi,7))*sin(frac(2*pi,7))*sin(frac(3*pi,7))", "sqrt(7)/8"),
             std::pair("pi*sin(frac(pi,7))*sin(frac(2*pi,7))*sin(frac(3*pi,7))", "pi*sqrt(7)/8"),
             std::pair("sqrt(3)*sin(frac(pi,9))*sin(frac(2*pi,9))*sin(frac(4*pi,9))", "3/8"),
             std::pair("tan(frac(pi,9))*tan(frac(2*pi,9))*tan(frac(4*pi,9))", "sqrt(3)"),
             std::pair("cos(frac(pi,360))+cos(frac(239*pi,360))-cos(frac(119*pi,360))", "0"),
             std::pair("frac(cos(frac(pi,90))+cos(frac(59*pi,90))-cos(frac(29*pi,90)),pi)", "0"),
             // forms that were found before, inside of a function and beside another root
             std::pair("sin(cos(frac(pi,7))-cos(frac(2*pi,7))+cos(frac(3*pi,7)))", "sin(1/2)"),
             std::pair("ln(cos(frac(pi,9))*cos(frac(2*pi,9))*cos(frac(4*pi,9)))", "-ln(8)"),
             std::pair("ln(sin(frac(pi,90))^2+cos(frac(pi,90))^2+x)", "ln(x+1)"),
             std::pair("sqrt(x)*(cos(frac(pi,7))-cos(frac(2*pi,7))+cos(frac(3*pi,7)))", "sqrt(x)/2"),
             // had 4800 characters, with half angles
             std::pair("cos(frac(89*pi,180))*(x-cos(frac(6*pi,13)))^4*(x+sin(frac(89*pi,180)))^2",
                       "cos(89*pi/180)*(x-cos(6*pi/13))^4*(x+sin(89*pi/180))^2"),
             std::pair("x*sin(frac(4*pi,9))", ""), std::pair("(sin(frac(pi,60))+x)^4*cos(frac(pi,7))", ""),
             std::pair("(sin(frac(pi,7001))+sin(frac(4*pi,7001)))*pi", ""),
             std::pair("3-sqrt(2)-frac(1,x+sin(frac(5*pi,13)))", ""),
             std::pair("frac(1,cos(frac(pi,10)))+frac(1,2+cos(frac(2*pi,9)))*x", ""), // had numbers of 50 digits
             std::pair("sin(frac(pi,24))*frac(1,2+cos(frac(pi,24)))-sqrt(x)*x", ""), // refused when pi is lost in alg_lvar()
             std::pair("frac(1,cos(frac(pi,7)))*frac(1,2+cos(frac(pi,180)))*pi-3+sqrt(5)", "")})
        cases.push_back({std::string("simplified ") + f, TransformOp{AlgebraTransform::Simplify, ex(f)}, Angle::RAD, NAN, form});
    cases.push_back({"an area in degrees", IntegralOp{ex("sin(x)*sqrt(2)"), "x", ex("0"), ex("10")}, Angle::DEG,
                     std::sqrt(2.0) * (1 - std::cos(10 * degree)) / degree, ""});
    cases.push_back({"an area with powers of pi", IntegralOp{ex("x^2*cos(x)"), "x", ex("1"), ex("2")}, Angle::DEG, 2.33238908944, ""});
    for (const auto& c : cases) {
        std::fflush(nullptr);
        const pid_t child = fork();
        if (child == 0) {
            alarm(5);
            Running running;
            g_run = &running;
            const auto r = run(c.operation, context(c.angle));
            const auto* v = std::get_if<Values>(&r.payload);
            bool right = v && v->items[0].exactText.find('%') == std::string::npos;
            if (right) {   // numbers that nobody can read
                int digits = 0;
                for (const char ch : v->items[0].exactText) {
                    digits = ch >= '0' && ch <= '9' ? digits + 1 : 0;
                    if (digits > 20) right = false;
                }
            }
            if (right && !c.form.empty()) right = v->items[0].exactText == c.form;
            if (right && !std::isnan(c.number)) {
                const auto& text = v->items[0].approximateText.empty() ? v->items[0].exactText : v->items[0].approximateText;
                right = std::fabs(std::strtod(text.c_str(), nullptr) - c.number) < 1e-9;
            }
            if (!right) std::printf("%s: %s\n", c.name.c_str(), v ? v->items[0].exactText.c_str() : told(r).c_str());
            std::fflush(stdout);
            _exit(right ? 0 : 1);
        }
        int status = -1;
        const bool ended = child > 0 && waitpid(child, &status, 0) == child;
        check(ended && WIFEXITED(status) && WEXITSTATUS(status) == 0,
              "S3: " + c.name + (ended && WIFSIGNALED(status) ? ": stopped by signal " + std::to_string(WTERMSIG(status)) : ""));
    }
    // The tutor asks Giac itself whether two results are equal.
    struct Pair { const char* authored; const char* native; const char* shown; bool same; };
    for (const Pair& p : {Pair{"x^2*sin(pi/7)", "2*x*sin(pi/7)", "x*sin(pi/7)+x*sin(pi/7)", true},
                          Pair{"x^2*sin(pi/7)", "3*x*sin(pi/7)", "2*x*sin(pi/7)", false},
                          Pair{"x*tan(pi/16)", "tan(pi/16)", "sin(pi/16)/cos(pi/16)", true},
                          Pair{"x^2*sin(pi/180)/(2+cos(pi/180))", "2*x*sin(pi/180)/(2+cos(pi/180))",
                               "2*x/(2+cos(pi/180))*sin(pi/180)", true}}) {
        std::fflush(nullptr);
        const pid_t child = fork();
        if (child == 0) {
            alarm(5);
            numos::CalculusRequest request;
            request.expression = p.authored;
            request.variable = "x";
            request.operation = numos::CalculusOperation::Differentiate;
            auto& engine = numos::GiacEngine::instance();
            const bool right = engine.verifyCalculusTutor(request, p.native, vpam::AngleMode::RAD).agreed == p.same &&
                               (!p.same || engine.verifyCalculusTutor(request, p.shown, vpam::AngleMode::RAD).agreed);
            _exit(right ? 0 : 1);
        }
        int status = -1;
        check(child > 0 && waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0,
              std::string("S3: the tutor compares ") + p.authored + " with " + p.native);
    }
}

// S3-04
void erfiAsked() {
    auto both = context();
    both.domain = SolveDomainPolicy::RealAndComplex;
    const auto number = [](const MathResult& r) {
        const auto* v = std::get_if<Values>(&r.payload);
        if (!v) return double(NAN);
        const auto& text = v->items[0].approximateText.empty() ? v->items[0].exactText : v->items[0].approximateText;
        char* end = nullptr;
        const double out = std::strtod(text.c_str(), &end);
        return end != text.c_str() && !*end ? out : double(NAN);
    };
    const auto near = [&](const MathResult& r, double wanted, const std::string& what) {
        check(std::fabs(number(r) - wanted) <= 1e-10 * std::fabs(wanted), "S3-04: " + what + ": " + std::to_string(number(r)) + told(r));
    };
    values(run(EvaluateOp{ex("erfi(0)")}), "0", nullptr, "erfi(0)");
    near(run(EvaluateOp{ex("erfi(1)")}), 1.6504257587975429, "erfi(1)");
    near(run(EvaluateOp{ex("erfi(0-1)")}), -1.6504257587975429, "erfi(-1)");
    near(run(EvaluateOp{ex("erfi(sqrt(4))")}), 18.564802414575553, "erfi(sqrt(4))");
    near(run(EvaluateOp{ex("erf(1)")}), 0.84270079294971487, "erf(1)");
    values(run(EvaluateOp{ex("erfi(x)")}), "erfi(x)", nullptr, "erfi(x)");
    values(run(EvaluateOp{ex("erfi(sqrt(x))")}), "erfi(sqrt(x))", nullptr, "erfi(sqrt(x))");
    values(run(EvaluateOp{ex("frac(erfi(x),erfi(x))")}), "1", nullptr, "erfi(x)/erfi(x)");
    near(run(DerivativeOp{ex("erfi(x)"), "x", ex("1")}), 2 * std::exp(1.0) / std::sqrt(M_PI), "the slope in 1");
    near(run(DerivativeOp{ex("erfi(sqrt(x))"), "x", ex("4")}), std::exp(4.0) / std::sqrt(M_PI) / 2, "the slope of erfi(sqrt(x)) in 4");
    const auto slope = run(DerivativeOp{ex("erfi(x)"), "x", {}});
    const auto* s = std::get_if<Values>(&slope.payload);
    check(s && s->items[0].exactText.find("exp(x^2)") != std::string::npos, "S3-04: the slope" + told(slope));
    const auto whole = run(IntegralOp{ex("erfi(x)"), "x"});
    check(whole.status == MathStatus::Success || whole.diagnostics.code != MathErrorCode::None, "S3-04: the integral ends");
    // x*erfi(x)-e^(x^2)/sqrt(pi) from 0 to 1
    near(run(IntegralOp{ex("erfi(x)"), "x", ex("0"), ex("1")}), 1.6504257587975429 - (std::exp(1.0) - 1) / std::sqrt(M_PI), "its area");
    near(run(IntegralOp{ex("e^(x^2)"), "x", ex("0"), ex("1")}), 1.4626517459071816, "the area of e^(x^2)");
    refused(run(EvaluateOp{ex("erfi(i)")}), MathErrorCode::InvalidDomain, "S3-04: erfi(i) for reals");
    const auto complex = run(EvaluateOp{ex("erfi(i)")}, both);   // i*erf(1)
    const auto* c = std::get_if<Values>(&complex.payload);
    check(c && (c->items[0].approximateText + c->items[0].exactText).find("0.84270079") != std::string::npos,
          "S3-04: erfi(i) is i*erf(1): " + (c ? c->items[0].exactText + " " + c->items[0].approximateText : told(complex)));
    for (const char* f : {"erfi(27)", "erfi(0-30)"}) {
        const auto r = run(EvaluateOp{ex(f)});
        const auto* v = std::get_if<Values>(&r.payload);
        check(v && v->items[0].approximateText.empty() && !v->items[0].approximate && v->items[0].exact,
              std::string("S3-04: only the exact form of ") + f + told(r));
    }
    for (const char* f : {"erfi(100)", "erfi(0-100)", "erfi(frac(1,0))", "erfi(frac(0,0))", "erfi(10^400)"}) {
        const auto r = run(EvaluateOp{ex(f)});
        check(r.status != MathStatus::InternalError && !std::isfinite(number(r)), std::string("S3-04: no number for ") + f);
    }
    // For reals no answer has i in it, but a step can.
    for (const char* f : {"sqrt(0-1)", "ln(0-1)", "asin(2)", "(0-8)^(frac(1,6))", "i*x", "2+3*i"}) {
        refused(run(EvaluateOp{ex(f)}), MathErrorCode::InvalidDomain, std::string("for reals: ") + f);
        check(run(EvaluateOp{ex(f)}, both).status == MathStatus::Success, std::string("with complex values: ") + f);
    }
    // (-8)^(1/3) is -2 for reals and the principal value with complex numbers.
    for (const auto& [f, wanted] : {std::pair("(0-8)^(frac(1,3))", -2.0), {"(0-8)^(frac(2,3))", 4.0},
                                    {"(0-8)^(0-frac(1,3))", -0.5}, {"(0-32)^0.2", -2.0}}) {
        near(run(EvaluateOp{ex(f)}), wanted, f);
        const auto principal = run(EvaluateOp{ex(f)}, both);
        const auto* v = std::get_if<Values>(&principal.payload);
        check(v && v->items[0].approximateText.find('i') != std::string::npos,
              std::string("the principal value: ") + f + told(principal));
    }
    values(run(EvaluateOp{ex("im(2+3*i)")}), "3", nullptr, "im(2+3*i)");
    values(run(EvaluateOp{ex("i^2")}), "-1", nullptr, "i^2");
    values(run(EvaluateOp{ex("sqrt(0-1)^2")}), "-1", nullptr, "sqrt(-1)^2");
}

// S3-05, S3-06: the two limits that Giac does not keep. This writes down what it does, it is
// not a wish: the answer is right, and not called Timeout or OutOfMemory afterwards.
void limitsOfGiac() {
    auto hurry = context();
    hurry.limits.timeMs = 1;
    values(run(IntegralOp{ex("e^x*cos(x)*x^3"), "x", ex("0"), ex("1")}, hurry),
           std::get<Values>(run(IntegralOp{ex("e^x*cos(x)*x^3"), "x", ex("0"), ex("1")}).payload).items[0].exactText.c_str(),
           nullptr, "S3-05: an integral has no steps where the time is looked at");
    refused(run(SampleOp{ex("sin(x)^3+cos(x)"), "x", {0, 1, 20000}}, hurry), MathErrorCode::Timeout, "S3-05: a curve has them");
    values(run(EvaluateOp{ex("2+2")}), "4", "", "S3-05: the worker is free after it");
    auto poor = context();
    poor.limits.engineBytes = 1;
    const auto wide = run(TransformOp{AlgebraTransform::Expand, ex("(x+1)^40")}, poor);
    check(!static_cast<IMathEngine&>(g_giac).keepsMemoryBudget() && wide.status == MathStatus::Success,
          "S3-06: Giac says that it doesn't keep engineBytes" + told(wide));
    auto narrow = context();
    narrow.limits.resultBytes = 200;
    const auto cut = run(TransformOp{AlgebraTransform::Expand, ex("(x+1)^40")}, narrow);
    refused(cut, MathErrorCode::ResultTooLarge, "S3-06: resultBytes is kept");
}

// S3-07: a root is one of the equation as it was written.
void rootsAreChecked() {
    using S = SolutionSetKind;
    const struct { const char *left, *right, *roots; } all[] = {
        // squared on the way
        {"sqrt(x+2)", "x", "2 "}, {"sqrt(2*x+3)", "x", "3 "}, {"sqrt(x)", "0-1", ""}, {"sqrt(x)+sqrt(x-5)", "1", ""},
        {"sqrt(x+7)", "x-5", "9 "}, {"abs(x)", "0-1", ""}, {"abs(x-1)", "2*x", "1/3 "}, {"sqrt(x^2)", "x-2", ""},
        // a denominator is 0 there
        {"frac(x^2-1,x-1)", "2", ""}, {"frac(1,x-1)+frac(1,x+1)", "frac(2,x^2-1)", ""}, {"frac(1,x)", "0", ""},
        {"frac(x^2-3*x+2,x-1)", "0", "2 "}, {"frac(x,x^2-x)", "frac(1,x-1)+x", ""},
        // the logarithm of a negative number
        {"ln(x)+ln(x-1)", "ln(2)", "2 "}, {"ln(x-3)+ln(x)", "ln(4)", "4 "}, {"ln(x^2)", "0", "-1 1 "}, {"ln(x)", "ln(0-2)", ""},
        {"ln(x)", "ln(2*x+1)", ""}, {"ln(x-1)*(x+5)", "0", "2 "}, {"log(x)", "log(2*x+1)", ""}, {"sqrt(x)", "sqrt(2*x+1)", ""},
        {"sqrt(x-3)*(x-2)", "0", "3 "}, {"asin(x)*(x-2)", "0", "0 "}, {"frac(1,sqrt(x))", "frac(1,sqrt(2*x+1))", ""},
        {"sqrt(x-1)+sqrt(1-x)", "0", "1 "},
        {"sqrt(ln(x))", "0-1", ""}, {"(x+1)*ln(x)", "0", "1 "}, {"x*sqrt(x-1)", "0", "1 "}, {"(x-1)*asin(x-3)", "0", "3 "},
        {"(x+2)*sqrt(x)*sqrt(x)", "0", "0 "}, {"(x-1)*sqrt(x-5)", "2*(x-1)", "9 "}, {"sqrt(x-3)*sqrt(x-5)", "0", "5 "}, {"sqrt(x^2-2)", "0", "-sqrt(2) sqrt(2) "}, {"ln(abs(x))", "ln(2*x+1)", "-1/3 "},
        // only reals
        {"x^3", "1", "1 "}, {"x^4", "1", "-1 1 "}, {"x^2+x+1", "0", ""}, {"asin(x)", "2", ""}, {"e^x", "0-1", ""}, {"sin(x)", "2", ""}};
    for (const auto& one : all) {
        const auto found = roots({{one.left, one.right}}, {"x"});
        const std::string text = std::string("S3-07: ") + one.left + " = " + one.right;
        const bool none = !*one.roots;
        // Refused or not complete is allowed, a false root or a false "none" is not.
        if (found.set && found.set->kind != S::Unsupported && found.result.completeness == Completeness::Complete)
            check((none ? found.set->kind == S::NoSolution : found.set->kind == S::Solutions) && found.all == one.roots,
                  text + ": " + found.all + ", wanted " + one.roots + " kind " + std::to_string(int(found.set->kind)));
        else
            check(!none || found.all.empty(), text + ": not complete: " + found.all);
        if (!found.set) continue;
        for (const auto& group : found.set->groups) {
            const auto& root = group.values[0].exactText.empty() ? group.values[0].approximateText : group.values[0].exactText;
            const auto put = [&](const char* side) {
                std::string written = side;
                for (size_t at = 0; (at = written.find("frac(", at)) != std::string::npos;) {
                    int depth = 0;
                    size_t end = at + 5;
                    for (; depth || written[end] != ','; ++end) depth += (written[end] == '(') - (written[end] == ')');
                    size_t close = end + 1;
                    for (; depth || written[close] != ')'; ++close) depth += (written[close] == '(') - (written[close] == ')');
                    written = written.substr(0, at) + "((" + written.substr(at + 5, end - at - 5) + ")/(" +
                              written.substr(end + 1, close - end - 1) + "))" + written.substr(close + 1);
                }
                return GiacEngine::instance().realNumber("simplify(subst(" + written + ",x=" + root + "))", Angle::RAD);
            };
            const auto left = put(one.left), right = put(one.right);
            check(left && right && std::fabs(*left - *right) < 1e-7 * (1 + std::fabs(*left)), text + ": " + root + " fits");
        }
    }
    // A family of roots for a parameter is no answer for every value of it: sin(x) = 2 has none.
    const auto family = roots({{"sin(x)", "a"}}, {"x"});
    check(!family.set || family.set->kind != S::Periodic || family.result.completeness != Completeness::Complete,
          "S3-07: sin(x) = a needs a condition on a: " + family.all);
    // Giac gives numbers that are no roots: they are left out, also in the text.
    for (const char* f : {"sqrt(ln(x))", "sqrt(sin(x))", "sqrt(tan(x))"}) {
        const auto found = roots({{f, "0-1"}}, {"x"});
        check(found.all.empty() && found.result.completeness != Completeness::Complete &&
              (!found.set || found.set->exactText == "list[]"), std::string("S3-07: no root of ") + f + " = -1: " + found.all);
    }
    const auto own = roots({{"sin(x)", "sqrt(1-cos(x)^2)"}}, {"x"});
    check(own.result.diagnostics.code != MathErrorCode::None && own.all.empty(), "S3-07: no parameter of Giac: " + own.all);
    // Finding nothing by a search is no proof that there is nothing.
    for (const char* f : {"ln(abs(x-50))", "ln(abs(x-30))"}) {
        const auto found = roots({{f, "0-sqrt(abs(x))"}}, {"x"});
        check(!found.set || found.set->kind != S::NoSolution,
              std::string("S3-07: not \"no roots\" for ") + f + told(found.result));
    }
    // Only a number: found by a search, but for a polynomial, whose roots are isolated.
    for (const auto& [left, right] : {std::pair("sqrt(x)+x^5", "3"), std::pair("abs(x)^3+x", "frac(1,2)"), std::pair("x+ln(x)", "frac(1,2)")}) {
        const auto found = roots({{left, right}}, {"x"});
        check(found.set && found.result.completeness == Completeness::Partial,
              std::string("S3-07: a number is not complete: ") + left + told(found.result));
    }
    check(roots({{"x^5-x", "1"}}, {"x"}).result.completeness == Completeness::Complete, "S3-07: all roots of a polynomial");
    // Among complex numbers these have no end of roots.
    auto complex = context();
    complex.domain = SolveDomainPolicy::RealAndComplex;
    for (const auto& [left, right] : {std::pair("e^x", "1"), std::pair("e^x", "0-1"), std::pair("2^x", "8"),
                                      std::pair("e^(2*x)-3*e^x+2", "0"), std::pair("x*(e^x-1)", "0"),
                                      std::pair("re(x)", "2"), std::pair("im(x)", "2"), std::pair("arg(x)", "1"),
                                      std::pair("x*conj(x)", "1"), std::pair("x^i", "2"),
                                      std::pair("x^(frac(3,2))", "0-1"), std::pair("x^(frac(3,2))", "i"),
                                      std::pair("x^(frac(3,2))", "0-i"), std::pair("sqrt(x^3)", "i")}) {
        const auto found = roots({{left, right}}, {"x"}, complex);
        check(found.result.completeness != Completeness::Complete,
              std::string("S3-07: not all complex roots of ") + left + " = " + right + ": " + found.all);
    }
    for (const auto& [left, right] : {std::pair("x^3", "1"), std::pair("ln(x)", "1"), std::pair("sqrt(x)", "2")})
        check(roots({{left, right}}, {"x"}, complex).result.completeness == Completeness::Complete,
              std::string("S3-07: these are all complex roots of ") + left);
    // Systems written as products, in both orders: Giac lost roots and called the rest all.
    {
        const struct { const char *f, *g, *lost; size_t count; } all[] = {
            {"(x-1)*(y+1)", "y+2*x^2+2*x+1", "1 -5 ", 0}, {"(x-3)*(y+2)", "y+3*x^2+x+3", "3 -33 ", 0},
            {"(y+3)*(y-3)", "0-2*x+3*y+1", "5 3 ", 2}, {"(x-1)*(x+y+3)", "y+3*x^2+3*x+2", "1 -8 ", 0},
            {"(x+0)*(y-4)", "x+y+3", "-7 4 ", 2}, {"(x-0)*(y+1)", "y+1*x^2+2*x+2", "0 -2 ", 0}};
        for (const auto& one : all)
            for (const bool swapped : {false, true}) {
                const auto found = roots({{swapped ? one.g : one.f, "0"}, {swapped ? one.f : one.g, "0"}}, {"x", "y"});
                const std::string text = std::string("S3-07: ") + one.f + ", " + one.g + ": " + found.all + told(found.result);
                check(found.all.find(one.lost) != std::string::npos, text);
                if (one.count) check(found.set && found.set->groups.size() == one.count, text);
            }
    }
    // Systems, against roots known without Giac. No root may be wrong, "complete" may not lose
    // one, and "no roots" may not be said where there are some. Among them the ones that
    // were broken: written out, gsolve() had "no roots" where a root is only a number.
    {
        const auto judge = [&](const std::string& f, const std::string& g, const std::vector<std::pair<double, double>>& real,
                               bool all) {
            for (const bool swapped : {false, true}) {
                const auto found = roots({{swapped ? g.c_str() : f.c_str(), "0"}, {swapped ? f.c_str() : g.c_str(), "0"}},
                                         {"x", "y"});
                std::vector<std::pair<double, double>> got;
                if (found.set && found.set->kind == S::Solutions)
                    for (const auto& group : found.set->groups) {
                        const auto number = [](const auto& v) {
                            return v.hasApproximateReal ? v.approximateReal : std::strtod(v.exactText.c_str(), nullptr);
                        };
                        got.emplace_back(number(group.values[0]), number(group.values[1]));
                    }
                const auto has = [](const auto& list, const auto& pair) {
                    return std::any_of(list.begin(), list.end(), [&](const auto& other) {
                        return std::fabs(other.first - pair.first) + std::fabs(other.second - pair.second) < 1e-6;
                    });
                };
                const std::string text = "S3-07: " + f + " = 0, " + g + " = 0: " + found.all + told(found.result);
                for (const auto& pair : got) check(has(real, pair), "a wrong root, " + text);
                const bool complete = found.result.completeness == Completeness::Complete;
                const bool none = found.set && found.set->kind == S::NoSolution;
                for (const auto& pair : real) {
                    if (complete || none) check(has(got, pair), "a root lost, " + text);
                    if (all) check(has(got, pair), "a root not found, " + text);
                }
            }
        };
        const auto three = roots({{"z+y^2-3*y", "0"}, {"y*z-1", "0"}, {"(z+2)*(x-1)", "0"}}, {"x", "y", "z"});
        check(three.result.completeness != Completeness::Complete && (!three.set || three.set->kind != S::NoSolution),
              "S3-07: three unknowns, not proven" + told(three.result));
        const double p = 1.3247179572447460, q = 1.1673039782614187;
        judge("x^3-x-1", "x*y-1", {{p, 1 / p}}, true);
        judge("x^3-x-1", "x*y+5*y-1", {{p, 1 / (p + 5)}}, true);
        judge("x^3-x-1", "(y-1)*(x+5)", {{p, 1}}, true);
        judge("x^5-x-1", "(y-1)*(x+3)", {{q, 1}}, true);
        judge("(x-1)*(y-1)", "y^3-y-1", {{1, p}}, false);
        judge("x^3-x-1", "x*y+2", {{p, -2 / p}}, false);
        judge("x^4-x-1", "x*y-3", {{1.2207440846057595, 3 / 1.2207440846057595}, {-0.72449195900051562, -3 / 0.72449195900051562}}, false);
        judge("(x-1)*(y+1)", "y+2*x^2+2*x+1", {{1, -5}, {0, -1}, {-1, -1}}, true);
        const double up = (1 + std::sqrt(10.0)) / 3, down = (1 - std::sqrt(10.0)) / 3;
        judge("(y-2*x-3)*(2*y+2)", "3*x^2-y", {{down, 3 * down * down}, {up, 3 * up * up}}, true);
        judge("(y-2*x-3)*(y+1)", "y-3*x^2", {{down, 3 * down * down}, {up, 3 * up * up}}, true);
        {
            const double pi = std::acos(-1.0);
            std::vector<std::pair<double, double>> three;
            for (const int k : {2, 4, 8}) three.emplace_back(2 * std::cos(k * pi / 9), 3 / std::cos(k * pi / 9));
            judge("x^3-3*x+1", "x*y-6", three, false);
        }
        // Generated: a line and a parabola through known points, written as a product and not.
        for (int a = -3; a <= 3; ++a)
            for (int b = a + 1; b <= 3; b += 2) {
                const auto n = [](int v) { return "(" + (v < 0 ? "0-" + std::to_string(-v) : std::to_string(v)) + ")"; };
                const std::string line = "y-(x+1)";
                judge("y-(x^2-x*" + n(a + b - 1) + "+" + n(a * b + 1) + ")", line, {{a, a + 1}, {b, b + 1}}, true);
                judge("(x-" + n(a) + ")*(x-" + n(b) + ")", line, {{a, a + 1}, {b, b + 1}}, true);
                judge("(x-" + n(a) + ")*(y-" + n(b) + ")", line, {{a, a + 1}, {b - 1, b}}, a != b - 1);
            }
    }
    // Products written out, against the roots of their factors. Giac took 3*x^2+1 in
    // 9*x^4-6*x^3-6*x^2-2*x-3 for x^2+1638, as 3*1638 is 1 for the modulus it works with.
    {
        const auto r = run(TransformOp{AlgebraTransform::Factor, ex("9*x^4-6*x^3-6*x^2-2*x-3")});
        const auto* v = std::get_if<Values>(&r.payload);
        check(v && v->items[0].exactText.find("3*x^2+1") != std::string::npos,
              "S3-07: factors: " + (v ? v->items[0].exactText : "") + told(r));
        unsigned seed = 1;
        const auto next = [&](int from, int to) {
            seed = seed * 1103515245u + 12345u;
            return from + int((seed >> 16) % unsigned(to - from + 1));
        };
        for (int i = 0; i < 60; ++i) {
            std::vector<int> product{1};
            std::vector<double> real;
            for (int factor = 0; factor < 2; ++factor) {
                const int a = next(2, 6), b = next(-6, 6), c = next(-6, 6);
                std::vector<int> more(product.size() + 2);
                for (size_t k = 0; k < product.size(); ++k)
                    more[k] += a * product[k], more[k + 1] += b * product[k], more[k + 2] += c * product[k];
                product = more;
                const double d = b * b - 4 * a * c;
                if (d >= 0) real.push_back((-b - std::sqrt(d)) / (2 * a)), real.push_back((-b + std::sqrt(d)) / (2 * a));
            }
            std::string text = "0";
            for (size_t k = 0; k < product.size(); ++k)
                text += (product[k] < 0 ? "-" : "+") + std::to_string(std::abs(product[k])) +
                        (k < 4 ? "*x^" + std::to_string(4 - k) : "");   // 0*x^0 has no value at 0
            const auto found = roots({{text.c_str(), "0"}}, {"x"});
            std::vector<double> got;
            if (found.set && found.set->kind == S::Solutions)
                for (const auto& group : found.set->groups) {
                    const auto& root = group.values[0];
                    got.push_back(root.hasApproximateReal ? root.approximateReal : std::strtod(root.exactText.c_str(), nullptr));
                }
            const auto in = [](const std::vector<double>& list, double x) {
                return std::any_of(list.begin(), list.end(), [&](double y) { return std::fabs(x - y) < 1e-6; });
            };
            const std::string all = "S3-07: " + text + " = 0: " + found.all + told(found.result);
            for (const double x : got) check(in(real, x), "a wrong root, " + all);
            for (const double x : real) check(in(got, x), "a root not found, " + all);
        }
    }
    // A steep root is a root.
    for (const auto& [left, right, near] :
         {std::tuple("(x-20)*e^x", "1", 20.000000002), std::tuple("(x-3)*e^(5*x)", "1", 3.0000003059),
          std::tuple("(x-4)*e^(5*x)", "1", 4.00000000206), std::tuple("(x-1)*e^(20*x)", "3", 1.00000000618),
          std::tuple("e^(x^2)*(x-5)", "1", 5.0000000000139)}) {
        const auto found = roots({{left, right}}, {"x"});
        bool there = false;
        if (found.set)
            for (const auto& group : found.set->groups) {
                const auto& r = group.values[0];
                const double n = std::strtod((r.approximateText.empty() ? r.exactText : r.approximateText).c_str(), nullptr);
                there = there || std::fabs(n - near) < 1e-8;
            }
        check(there, std::string("S3-07: a steep root of ") + left + " = " + right + ": " + found.all + told(found.result));
    }
    {
        const auto waves = roots({{"e^x*sin(x)", "1"}}, {"x"});
        check(waves.set && waves.set->groups.size() >= 7, "S3-07: e^x*sin(x) = 1: " + waves.all);
    }
    // 3 is 0/0, however a number beside it rounds.
    for (const auto& [left, right] : {std::pair("frac(ln(4-x),x-3)", "5"), std::pair("frac(ln(4-x),sin(x-3))", "0-2"),
                                      std::pair("frac(ln(4-x),sin(x-3))", "100"), std::pair("frac(sin(x-3),ln(4-x))", "5"),
                                      std::pair("frac(ln(4-x),(x-3)^2)", "5")}) {
        const auto found = roots({{left, right}}, {"x"});
        bool three = false;
        if (found.set)
            for (const auto& group : found.set->groups) {
                const auto& r = group.values[0];
                const double n = std::strtod((r.approximateText.empty() ? r.exactText : r.approximateText).c_str(), nullptr);
                three = three || std::fabs(n - 3) < 1e-6;
            }
        check(!three && found.result.completeness != Completeness::Complete, std::string("S3-07: 3 is no root of ") + left);
    }
    // One answer is not the one for every a, so it is never complete, and "none" is not said.
    const struct { const char *left, *right, *roots; } general[] = {
        {"a*x", "1", "1/a "}, {"x^2", "a", "-sqrt(a) sqrt(a) "}, {"sqrt(x)", "a", "a^2 "}, {"ln(a*x)", "0", "1/a "},
        {"abs(x)", "a", ""}, {"sqrt(x+a)", "x", ""}, {"frac(x^2-a^2,x-a)", "0", "-a "}};
    for (const auto& one : general) {
        const auto found = roots({{one.left, one.right}}, {"x"});
        const std::string text = std::string("S3-07: ") + one.left + " = " + one.right + ": " + found.all + told(found.result);
        if (!*one.roots) refused(found.result, MathErrorCode::EngineFailure, text);
        else check(found.set && found.set->kind == S::Solutions && found.result.completeness == Completeness::Partial &&
                   found.all == one.roots, text);
    }
    expect(roots({{"x+a", "3"}}, {"x"}), S::Solutions, Completeness::Complete, "-a+3 ", "S3-07: true for every a");
    expect(roots({{"x+y", "a"}, {"x-y", "1"}}, {"x", "y"}), S::Solutions, Completeness::Complete, "(a+1)/2 (a-1)/2 ",
           "S3-07: a system that is true for every a");
    expect(roots({{"x+a", "x+a+1"}}, {"x"}), S::NoSolution, Completeness::Complete, "", "S3-07: for no a");
    // Every member of a family is a root.
    for (const char* f : {"sin(x)-frac(1,2)", "cos(2*x)", "tan(x)-1", "sin(x)*cos(x)", "sin(x)^2-frac(1,4)"}) {
        const auto found = roots({{f, "0"}}, {"x"});
        if (!found.set || found.set->kind != S::Periodic) continue;
        for (const auto& one : found.set->families)
            for (const char* n : {"-7", "0", "1", "12"}) {
                std::string written = f;
                if (const size_t at = written.find("frac("); at != std::string::npos)
                    written = written.substr(0, at) + (written[at + 7] == '2' ? "1/2" : "1/4");
                const auto left = GiacEngine::instance().realNumber(
                    "subst(" + written + ",x=(" + one.offset + ")+(" + n + ")*(" + one.period + "))", Angle::RAD);
                check(left && std::fabs(*left) < 1e-9, std::string("S3-07: ") + f + ": " + one.offset + " + n*" + one.period);
            }
    }
}

// These ended at once before GIAC-13 and not at all after it.
void integralsThatEnd() {
    const auto value = [](const MathResult& r) {
        const auto* v = std::get_if<Values>(&r.payload);
        if (!v) return double(NAN);
        const auto& text = v->items[0].approximateText.empty() ? v->items[0].exactText : v->items[0].approximateText;
        return std::strtod(text.c_str(), nullptr);
    };
    const struct { const char *f, *from, *to; double a, b; double (*at)(double); } all[] = {
        {"sqrt(abs(x-1))*sqrt(5-x)", "0", "4", 0, 4, [](double x) { return std::sqrt(std::fabs(x - 1) * (5 - x)); }},
        {"sqrt(abs(2*x+1)+sqrt(2*x+1))", "0", "2", 0, 2,
         [](double x) { return std::sqrt(std::fabs(2 * x + 1) + std::sqrt(2 * x + 1)); }},
        {"sqrt(frac(9-2*x,4))*sqrt(abs(2*x+1))", "0-1", "1", -1, 1,
         [](double x) { return std::sqrt((9 - 2 * x) / 4 * std::fabs(2 * x + 1)); }}};
    for (const auto& one : all) {
        const auto whole = run(IntegralOp{ex(one.f), "x"});
        check(whole.status == MathStatus::Success, std::string("the integral of ") + one.f + told(whole));
        // The midpoint rule
        constexpr int n = 400000;
        double sum = 0;
        for (int i = 0; i < n; ++i) sum += one.at(one.a + (i + 0.5) * (one.b - one.a) / n);
        const auto area = run(IntegralOp{ex(one.f), "x", ex(one.from), ex(one.to)});
        check(std::fabs(value(area) - sum * (one.b - one.a) / n) < 1e-5,
              std::string("its area: ") + one.f + ": " + std::to_string(value(area)) + told(area));
    }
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

// In complex mode i was added to the extension of sqrt(pi): factor() ended the program.
// The roots have to be all there, not only no crash.
void rootsBesideParameters() {
    for (const auto& [left, degree] : std::vector<std::pair<const char*, size_t>>{
             {"x^2-sqrt(pi)", 2}, {"x^2+sqrt(pi)", 2}, {"x^3+100*sqrt(pi)", 3}, {"x^2+x+sqrt(pi)", 2},
             {"x^2+1/sqrt(pi)", 2}, {"x^2+sqrt(ln(2))", 2}, {"x^2-sqrt(2*pi)", 2},
             {"x^2+sqrt(2)*x+sqrt(pi)", 2}}) {
        const auto result = GiacEngine::instance().solveStructured({left, "0"}, "x",
                                                                   SolveDomainPolicy::RealAndComplex, Angle::RAD);
        std::set<std::string> found;
        for (const auto& group : result.groups) {
            for (const auto& value : group.values) {
                found.insert(value.approximateText);
                const auto residual = GiacEngine::instance().evaluateStructured(
                    ("abs(subst(" + std::string(left) + ",x=" + value.exactText + "))<10^(-8)").c_str(), true, Angle::RAD);
                check(residual.base.exactText == "true" || residual.base.exactText == "1",
                      std::string("a wrong root of ") + left + ": " + value.exactText);
            }
        }
        check(found.size() == degree, std::string("not every root of ") + left);
    }
}

// A fraction whose value fits a double though its parts do not, in Ans and in functions.
void longFractions() {
    const std::string zeros(399, '0');
    auto with = context();
    with.variables.values = {stored(vpam::VAR_ANS, "0.0", 10.0)};
    with.variables.values[0].exactText = "1" + zeros + "1/1" + zeros;   // 10 + 10^-399
    const auto root = run(EvaluateOp{ex("sqrt(Ans)")}, with);
    const auto* v = std::get_if<Values>(&root.payload);
    check(v && v->items[0].approximateText == "3.16227766017",
          "S1-LONG-ROOT: sqrt(10+10^-399) is 3.162..., not " + (v ? v->items[0].approximateText : told(root)));
    const auto polar = run(EvaluateOp{ex("Pol(Ans,1)")}, with);
    check(polar.diagnostics.code != MathErrorCode::InvalidDomain,
          "S1-LONG-POL: 10+10^-399 is a real number" + told(polar));

    // The expected values were calculated with 1300 digits. "" is a value over the range.
    for (const auto& [text, expected] : std::vector<std::pair<const char*, const char*>>{
             {"sqrt(10^400+1)/10^200", "1.0"},
             {"-(10^400+1)/10^399", "-10.0"},
             {"sqrt(2)*10^308/(10^309+1)", "0.141421356237"},
             {"sqrt(2)*10^300/(10^320+1)", "1.41421356237e-20"},   // not through 1e-320, which has 4 digits
             {"sqrt(2)/10^309", "1.41421356237e-309"},
             {"1/10^400", "0.0"},
             {"5+sqrt(2)*10^308/(10^309+1)", "5.14142135624"},
             {"(10^400+1)^(1/3)/10^133", "2.15443469003"},
             {"sqrt(3*10^401+1)-sqrt(10^401)", "2.31494791488e+200"},
             {"ln(2)*(10^400+1)/10^399", "6.9314718056"},
             {"ln(10^400+1)", "921.034037198"},
             {"sin((10^400+1)/10^399)", "-0.544021110889"},
             {"(10^310+1)^(1/3)", "2.15443469003e+103"},   // crashed for 10^309+1
             {"(10^309+1)^(1/3)", "1e+103"},
             {"3*ln(10)*(ln(7*10^399)+6)", "6401.26044102"},   // crashed as well
             // A root over the range times a small one: repairing Giac's choice of the sign once
             // turned these negative.
             {"sqrt(17*10^309+1)*sqrt(2)", "1.84390889146e+155"},
             {"sqrt(17*10^309+1)*sqrt(3)", "2.25831795813e+155"},
             {"sqrt(10^400+3)/sqrt(29)", "1.85695338177e+199"},
             {"sqrt(10^400+3)*sqrt(29)", "5.38516480713e+200"},
             {"sqrt(7*10^320+1)*sqrt(6)", "6.48074069841e+160"},
             {"sqrt(10^400+1-10^308)/sqrt(12)", "2.88675134595e+199"},
             {"-sqrt(10^400+3)/sqrt(29)", "-1.85695338177e+199"},   // simplify() lost the sign
             {"10^308", "1e+308"},
             {"10^400", ""},
             {"-sqrt(10^800+1)", ""}}) {
        const auto result = run(EvaluateOp{ex(text)}, context(Angle::RAD));
        const auto* values = std::get_if<Values>(&result.payload);
        check(values && values->items[0].approximateText == expected,
              std::string("long fraction ") + text + ": " + (values ? values->items[0].approximateText : told(result)));
        const auto number = GiacEngine::instance().realNumber(values ? values->items[0].exactText : "", Angle::RAD);
        const double value = std::strtod(expected, nullptr);
        check(*expected ? number && std::fabs(*number - value) <= 1e-11 * std::fabs(value) : !number,
              std::string("long fraction as a real number ") + text);
    }
    // realNumber() reads the text as written, where a difference is not a sum.
    for (const auto& [text, value] : std::vector<std::pair<const char*, double>>{
             {"(10^400-5)/10^399", 10.0}, {"sqrt(10^400-5)", 1e200}}) {
        const auto number = GiacEngine::instance().realNumber(text, Angle::RAD);
        check(number && std::fabs(*number - value) <= 1e-11 * value, std::string("long difference ") + text);
    }
    const auto list = GiacEngine::instance().evaluateStructured("[-sqrt(10^400+3)/sqrt(29),1]", true, Angle::RAD);
    check(list.base.approximateText == "[-1.85695338177e+199, 1.0]", "a sign in a list: " + list.base.approximateText);
    // Without small factors this number is a square in doubles; it has no double itself.
    const auto square = run(EvaluateOp{ex("sqrt(27*10^313-5)/sqrt(25)")}, context(Angle::RAD));
    const auto* kept = std::get_if<Values>(&square.payload);
    check(kept && kept->items[0].exactText.rfind("sqrt(", 0) == 0, "a root over the range stays exact" + told(square));
    // The simplifier took other roads with the new values: 5 s and 0.25 s in place of 5 ms.
    for (const char* text : {"(22+pi+10^401)*sqrt(sqrt(3))/5", "(2+pi+10^200)*sqrt(sqrt(3))/5"}) {
        const auto began = std::chrono::steady_clock::now();
        GiacEngine::instance().evaluateStructured(text, true, Angle::RAD);
        check(std::chrono::steady_clock::now() - began < std::chrono::milliseconds(150),
              std::string("a huge sum beside nested roots is fast: ") + text);
    }
    // Each sin doubled the time: 16 took 30 ms, and 40 would never end.
    std::string nested = "10^400";
    for (int i = 0; i < 20; ++i) nested = "sin(1+" + nested + ")";
    const auto start = std::chrono::steady_clock::now();
    GiacEngine::instance().realNumber(nested, Angle::RAD);
    check(std::chrono::steady_clock::now() - start < std::chrono::seconds(1), "a nested number over the range ends");
}

// The pi/4 in two rules of Giac is an angle: 45 in degrees.
void eighthTurns() {
    const auto exact = [](const char* text, Angle angle) {
        const auto result = run(EvaluateOp{ex(text)}, context(angle));
        const auto* values = std::get_if<Values>(&result.payload);
        return values ? values->items[0].exactText : told(result);
    };
    for (const auto& [text, expected] : std::vector<std::pair<const char*, const char*>>{
             {"sqrt(1+sin(20))", "sqrt(2)*cos(35)"},
             {"sqrt(1-sin(20))", "sqrt(2)*sin(35)"},
             {"atan((1+tan(10))/(1-tan(10)))", "55"},
             {"atan((tan(10)-1)/(tan(10)+1))", "-35"}}) {
        const std::string got = exact(text, Angle::DEG);
        check(got == expected, std::string("in degrees ") + text + " is " + expected + ", not " + got);
    }
    const std::string radians = exact("sqrt(1+sin(20))", Angle::RAD);
    check(radians == "-sqrt(2)*cos(10-pi/4)", "radians stay: " + radians);   // the cosine is negative
}

// 10^308 has 1024 bits and has a double since mpz_get_d() takes it. x^2 has none at the root
// 5*10^307, and ksolve.cc drops the root, as it does for constants from 10^155. Until that
// is repaired there, "no solution" must not be called complete.
void rootAtTheEndOfDoubles() {
    for (const auto& [left, right] : std::vector<std::pair<const char*, const char*>>{
             {"sqrt(x^2+10^308)", "x+1"},
             {"x+1", "sqrt(x^2+10^308)"},
             {"sqrt(x^2+10^308)-x", "1"}}) {
        const auto result = run(SolveOp{{{ex(left), ex(right)}}, {"x"}}, context(Angle::RAD));
        const auto* set = std::get_if<RootSet>(&result.payload);
        check(!set || set->kind != SolutionSetKind::NoSolution || result.completeness != Completeness::Complete,
              std::string("x = (10^308-1)/2 solves ") + left + " = " + right + told(result));
    }
}

// A part below the range of a double (sin(10^-400)) was taken for an exact zero, so its
// product with a part over the range was 0. No number is allowed, a wrong one is not.
void vanishedParts() {
    for (const auto& [text, value] : std::vector<std::pair<const char*, double>>{
             {"10^400*sin(10^(-400))", 1.0},
             {"10^400*sin(10^(-400))+1", 2.0},
             {"1/(1+10^400*sin(10^(-400)))", 0.5},
             {"sqrt(3+10^400*sin(10^(-400)))", 2.0},
             {"10^400*e^(-1000)", 5.07595889754946e-35},
             {"(10^400+1)*e^(-921)", 1.03462309152716},
             {"10^400*ln(1+10^(-200))", 1.0e200},
             {"10^400*acos(1-10^(-400))", 1.4142135623731e200},
             {"10^309*sin(10^(-330))", 1.0e-21},
             {"sqrt(10^400+2*10^200+5)-10^200", 1.0},
             // Such a term is not nothing beside a huge factor, or where the rest cancels.
             {"1+10^400*e^(-1000)", 1.0},
             {"(1+e^(-1000)-1)*10^400", 5.07595889754946e-35}}) {
        const auto result = GiacEngine::instance().evaluateStructured(text, true, Angle::RAD);
        const std::string& shown = result.base.approximateText;
        check(shown.empty() || std::fabs(std::strtod(shown.c_str(), nullptr) - value) <= 1e-9 * value,
              std::string("a vanished part ") + text + ": " + shown);
        const auto number = GiacEngine::instance().realNumber(text, Angle::RAD);
        check(!number || std::fabs(*number - value) <= 1e-9 * value,
              std::string("a vanished part as a real number ") + text + ": " + std::to_string(number.value_or(0)));
    }
}

// Parts which are tiny but no 0 keep their value: Giac's is_zero() is true of 1e-200, and
// a function of a tiny argument needs no second calculation.
void tinyParts() {
    for (const auto& [text, value] : std::vector<std::pair<const char*, double>>{
             {"10^300*sin(10^(-200))^2", 1.0e-100},
             {"sin(10^(-200))^2*10^300", 1.0e-100},
             {"cos(10^(-400))", 1.0},
             {"sin(1/(10^309+1))*2", 2.0e-309},
             {"sin(21/10^310)*10^310", 21.0}}) {
        const auto number = GiacEngine::instance().realNumber(text, Angle::RAD);
        check(number && std::fabs(*number - value) <= 1e-9 * value,
              std::string("a tiny part ") + text + ": " + std::to_string(number.value_or(0)));
    }
    // A term below the range for certain changes no digit of a sum.
    for (const auto& [text, shown] : std::vector<std::pair<const char*, const char*>>{
             {"1+e^(-1000)", "1.0"},
             {"1/(1+e^(-1000))", "1.0"},
             {"2-e^(-1000)", "2.0"},
             {"1+1/cosh(1000)", "1.0"}}) {
        const auto result = GiacEngine::instance().evaluateStructured(text, true, Angle::RAD);
        check(result.base.approximateText == shown,
              std::string("a term below the range ") + text + ": " + result.base.approximateText);
    }
}

// The same term with a factor, as an integral from 0 to 1000 gives it, is as far below the
// range. Before the repair these had a decimal; a list must not show "undef" for such a part.
void tinyTermsWithFactors() {
    for (const auto& [text, shown] : std::vector<std::pair<const char*, const char*>>{
             {"1+2*e^(-1000)", "1.0"},
             {"1-801*e^(-800)", "1.0"},
             {"1+e^(-1000)*pi", "1.0"},
             {"5+3/e^(800)", "5.0"},
             {"int(x*e^(-x),x,0,1000)", "1.0"},
             {"ln(2+3*e^(-800))", "0.69314718056"},
             {"int(x^2*e^(-x),x,0,1000)", "2.0"},
             {"int(e^(-x)*sin(x),x,0,1000)", "0.5"}}) {
        const auto result = GiacEngine::instance().evaluateStructured(text, true, Angle::RAD);
        check(result.base.approximateText == shown,
              std::string("a term below the range with a factor ") + text + ": " + result.base.approximateText);
    }
    const auto list = GiacEngine::instance().evaluateStructured("[1.0,e^(-1000)]", true, Angle::RAD);
    check(list.base.approximateText.find("undef") == std::string::npos,
          std::string("a list with a part below the range: ") + list.base.approximateText);
    // Pol(1, e^-1000) is r = 1, theta = 0 to every digit shown.
    const auto polar = run(EvaluateOp{ex("Pol(1,e^(-1000))")}, context(Angle::RAD));
    check(std::get_if<Values>(&polar.payload) != nullptr, "Pol(1,e^(-1000)) is refused" + told(polar));
    const auto rectangular = run(EvaluateOp{ex("Rec(5,10^(-400))")}, context(Angle::RAD));
    check(std::get_if<Values>(&rectangular.payload) != nullptr, "Rec(5,10^(-400)) is refused" + told(rectangular));
}

}  // namespace

int main() {
    setAngleMode(Angle::DEG);
    slopesInDegreesEnd();
    rootsOfUnityEnd();
    {
        Running running;
        g_run = &running;
        evaluation();
        variables();
        longFractions();
        vanishedParts();
        tinyParts();
        tinyTermsWithFactors();
        rootAtTheEndOfDoubles();
        eighthTurns();
        lostValues();
        sampledNames();
        nestedDeeply();
        smallNumbers();
        rootsOfSquares();
        rootsOfNumbers();
        valuesStay();
        realForms();
        nestedRootsCrash();
        nestedRootsEnd();
        transforms();
        equations();
        calculus();
        curves();
        withUnits();
        everything();
        namesInside();
        namesOfUnknowns();
        everyLetter();
        erfiAsked();
        limitsOfGiac();
        rootsAreChecked();
        integralsThatEnd();
        cancelled();
        twoTasks();
        rootsBesideParameters();
    }
    GiacEngine::instance().shutdown();
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    std::fflush(stdout);
    std::_Exit(g_failed ? 1 : 0);
}
