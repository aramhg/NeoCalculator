// SPDX-License-Identifier: GPL-3.0-or-later
// Stage 3: the sets of roots that the solver gives, against sets known without Giac, and
// the required tests S3-T09..T18 that no other file has.
//
// The rule for every equation: no wrong root is shown; Complete and Conditional have exactly
// the true roots; "no roots" is not said where there is one. Partial or a refusal is allowed,
// but not in controls(), where the whole answer is known to be within reach.
//
// Every case runs in a copy of the program with a time limit: Giac cannot be stopped.
// This process starts no thread, or the copies could hold a lock of it for ever.
// -v shows the answer to every case.

#include "math/AngleModeRuntime.h"
#include "math/giac/GiacEngine.h"
#include "math/giac/GiacMathEngine.h"
#include "math/service/MathService.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

using namespace numos;
using namespace numos::api;
using Angle = vpam::AngleMode;
using vpam::NodePtr;
using K = EngineNodeKind;

namespace {
constexpr unsigned kSeconds = 5;   // for one case
bool g_verbose = false;

// The copies count here too.
struct Counts { int checks, failed; };
Counts* const g_counts = static_cast<Counts*>(mmap(nullptr, sizeof(Counts), PROT_READ | PROT_WRITE,
                                                   MAP_SHARED | MAP_ANONYMOUS, -1, 0));
void check(bool ok, const std::string& what) {
    ++g_counts->checks;
    if (ok) return;
    ++g_counts->failed;
    std::printf("FAIL %s\n", what.c_str());
}

void inCopy(const std::string& what, const std::function<void()>& test) {
    std::fflush(nullptr);
    const pid_t child = fork();
    if (child == 0) {
        const rlimit none{0, 0};
        setrlimit(RLIMIT_CORE, &none);
        alarm(kSeconds);
        test();
        std::fflush(nullptr);
        _exit(0);
    }
    int status = -1;
    if (child < 0 || waitpid(child, &status, 0) != child) return check(false, what + ": no copy of the program");
    check(WIFEXITED(status) && WEXITSTATUS(status) == 0,
          what + (WIFSIGNALED(status) && WTERMSIG(status) == SIGALRM ? ": did not end" : ": crashed"));
}

// One line for each cause, so that a repair is seen as one line that turns green.
void group(const char* cause, void (*test)()) {
    const int before = g_counts->failed;
    test();
    const int failed = g_counts->failed - before;
    std::printf("%s %s%s\n", failed ? "RED  " : "green", cause,
                failed ? (": " + std::to_string(failed) + " failed").c_str() : "");
}

// ── Expressions ─────────────────────────────────────────────────────────

// Makes the tree that the editor makes, as in giac_service_test.cpp.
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
};
EvaluationContext context(Angle angle = Angle::RAD, AnswerMode mode = AnswerMode::Auto) {
    EvaluationContext out;
    out.angle = angle;
    out.mode = mode;
    return out;
}
// Only in a copy of the program: it starts the worker.
MathResult run(Operation operation, EvaluationContext with = context()) {
    static Running running;
    EvaluationRequest request{running.client, std::move(with), std::move(operation)};
    const auto id = running.service.submit(request);
    MathResult out;
    while (!running.service.poll(running.client, out)) std::this_thread::sleep_for(std::chrono::microseconds(50));
    check(id && out.id == id && consistent(request, out) && out.status != MathStatus::InternalError,
          "a result by the contract");
    return out;
}
std::string told(const MathResult& r) {
    return " (code " + std::to_string(int(r.diagnostics.code)) + " " + r.diagnostics.text + ")";
}
void refused(const MathResult& r, MathErrorCode code, const std::string& what) {
    check(r.diagnostics.code == code && r.payload.index() == 0, what + told(r));
}
void value(const MathResult& r, const std::string& exact, const std::string& what) {
    const auto* v = std::get_if<Values>(&r.payload);
    check(v && v->items[0].exactText == exact && r.completeness == Completeness::Complete,
          what + ": " + (v ? v->items[0].exactText : told(r)));
}

// ── Numbers of an answer ────────────────────────────────────────────────

// Of a greater range than double: e^1000 is a root as any other.
using Real = long double;
const Real kPi = std::acos(-1.0L);

// The value of a tree, calculated here and not by Giac. NAN: not known here, or not real.
Real number(const EngineResultNode& node) {
    const auto at = [&](size_t i) { return number(node.children[i]); };
    Real out = node.kind == K::Mul ? 1 : 0;
    switch (node.kind) {
        case K::Integer: case K::Decimal: return std::strtold(node.text.c_str(), nullptr);
        case K::Rational: return at(0) / at(1);
        case K::Pi: return kPi;
        case K::EulerE: return std::exp(1.0L);
        case K::Neg: return -at(0);
        case K::Inv: return 1 / at(0);
        case K::Pow: return std::pow(at(0), at(1));
        case K::Sqrt: return std::sqrt(at(0));
        case K::Root: return std::pow(at(0), 1 / at(1));
        case K::Add:
            for (size_t i = 0; i < node.children.size(); ++i) out += at(i);
            return out;
        case K::Mul:
            for (size_t i = 0; i < node.children.size(); ++i) out *= at(i);
            return out;
        case K::Function: {
            static const struct { const char* name; Real (*f)(Real); } all[] = {
                {"ln", std::log}, {"exp", std::exp}, {"abs", std::fabs}, {"sin", std::sin}, {"cos", std::cos},
                {"tan", std::tan}, {"asin", std::asin}, {"acos", std::acos}, {"atan", std::atan}};
            for (const auto& one : all)
                if (node.children.size() == 1 && node.text == one.name) return one.f(at(0));
            return NAN;
        }
        default: return NAN;
    }
}
Real number(const StructuredSolution& root) {
    const Real exact = number(root.exactValue);
    return !std::isnan(exact) ? exact : root.hasApproximateReal ? root.approximateReal : NAN;
}
// The root 10^(-20) is not 0.
bool same(Real a, Real b) { return std::fabs(a - b) <= (b == 0 ? 1e-12L : 1e-9L * std::fabs(b)); }

// ── The judge ───────────────────────────────────────────────────────────

struct Line { Real offset, period; };   // offset + n*period for every whole n
struct Truth {
    enum { Roots, All, Lines, Part } kind = Roots;
    std::vector<Real> roots;                 // all of them, none if it is empty
    std::vector<Line> lines;
    std::function<bool(Real)> holds;         // Part: true for these, but not for every x
};
Truth only(std::vector<Real> roots) { return {Truth::Roots, std::move(roots), {}, {}}; }
Truth none() { return only({}); }
Truth every() { return {Truth::All, {}, {}, {}}; }
Truth repeated(std::vector<Line> lines) { return {Truth::Lines, {}, std::move(lines), {}}; }
Truth where(std::function<bool(Real)> holds) { return {Truth::Part, {}, {}, std::move(holds)}; }

struct Case {
    const char *left, *right;
    Truth truth;
    Angle angle = Angle::RAD;
};

bool isRoot(const Truth& truth, Real x) {
    if (truth.kind == Truth::All) return true;
    if (truth.kind == Truth::Part) return truth.holds(x);
    if (truth.kind == Truth::Roots)
        return std::any_of(truth.roots.begin(), truth.roots.end(), [&](Real root) { return same(x, root); });
    return std::any_of(truth.lines.begin(), truth.lines.end(), [&](const Line& line) {
        const Real n = (x - line.offset) / line.period;
        return std::fabs(n - std::round(n)) * line.period < 1e-8;
    });
}

std::string shown(const MathResult& r) {
    static const char* const kinds[] = {"Solutions", "NoSolution", "AllValues", "Unsupported", "Periodic"};
    static const char* const how[] = {"Complete", "Unevaluated", "Conditional", "Partial", "TextOnly"};
    const auto* set = std::get_if<RootSet>(&r.payload);
    if (!set) return "refused" + told(r);
    std::string out = std::string(kinds[int(set->kind)]) + " " + how[int(r.completeness)];
    for (const auto& group : set->groups) {
        out += " [";
        for (const auto& root : group.values)
            out += " " + (root.exactText.empty() ? "~" + root.approximateText : root.exactText);
        out += " ]";
    }
    for (const auto& line : set->families) out += " " + line.offset + "+n*" + line.period;
    for (const auto& condition : set->restrictions) out += " if " + condition.exactText + "!=0";
    return set->kind == SolutionSetKind::Unsupported ? out + " " + set->exactText : out;
}

void judge(const Case& one, bool whole = false) {
    const std::string text = std::string(one.left) + " = " + one.right + (one.angle == Angle::DEG ? " in degrees" : "");
    inCopy(text, [&] {
        const auto r = run(SolveOp{{{ex(one.left), ex(one.right)}}, {"x"}}, context(one.angle));
        const std::string got = text + ": " + shown(r);
        if (g_verbose) std::printf("     %s\n", got.c_str());
        const auto* set = std::get_if<RootSet>(&r.payload);
        const auto& truth = one.truth;
        const bool all = set && (r.completeness == Completeness::Complete || r.completeness == Completeness::Conditional);
        if (whole) check(all, "all roots are within reach: " + got);
        if (!set || set->kind == SolutionSetKind::Unsupported) return;
        if (set->kind == SolutionSetKind::NoSolution)
            return check(truth.kind == Truth::Roots && truth.roots.empty(), "there is a root: " + got);
        if (set->kind == SolutionSetKind::AllValues) return check(truth.kind == Truth::All, "not every x: " + got);

        // The members of a family near 0; they say all about it, the periods are few.
        std::vector<Real> found;
        Real longest = 0;
        for (const auto& line : set->families) longest = std::max(longest, std::fabs(number(line.periodValue)));
        for (const auto& line : truth.lines) longest = std::max(longest, line.period);
        const Real window = 6 * longest;
        const auto members = [&](Real offset, Real period, std::vector<Real>& out) {
            for (Real n = std::ceil((-window - offset) / period); offset + n * period <= window; ++n)
                out.push_back(offset + n * period);
        };
        for (const auto& group : set->groups) found.push_back(number(group.values[0]));
        for (const auto& line : set->families) {
            const Real offset = number(line.offsetValue), period = std::fabs(number(line.periodValue));
            if (!std::isfinite(offset) || !(period > 0)) return check(false, "a family without numbers: " + got);
            members(offset, period, found);
        }
        for (const Real x : found)
            if (!std::isfinite(x) || !isRoot(truth, x)) return check(false, "a wrong root: " + got);
        if (!all) return;
        std::vector<Real> wanted = truth.roots;
        for (const auto& line : truth.lines) members(line.offset, line.period, wanted);
        check(truth.kind == Truth::Roots || truth.kind == Truth::Lines, "these are not all: " + got);
        for (const Real x : wanted)
            if (std::none_of(found.begin(), found.end(), [&](Real y) { return std::fabs(y - x) < 1e-8L || same(y, x); }))
                return check(false, "a root is missing: " + got);
        // Two roots nearer than same() are still two, and one is not two.
        if (truth.kind == Truth::Roots)
            check(found.size() == wanted.size(), std::to_string(wanted.size()) + " roots, not " +
                                                     std::to_string(found.size()) + ": " + got);
    });
}
void judge(const std::vector<Case>& all) {
    for (const auto& one : all) judge(one);
}

// A system for x and y; points are all its solutions.
void judge(const std::vector<std::pair<const char*, const char*>>& equations, const std::vector<std::array<Real, 2>>& points) {
    std::string text = "the system";
    for (const auto& [left, right] : equations) text += std::string(" ") + left + " = " + right + ",";
    inCopy(text, [&] {
        SolveOp op;
        for (const auto& [left, right] : equations) op.equations.push_back({ex(left), ex(right)});
        op.unknowns = {"x", "y"};
        const auto r = run(op);
        const std::string got = text + " " + shown(r);
        if (g_verbose) std::printf("     %s\n", got.c_str());
        const auto* set = std::get_if<RootSet>(&r.payload);
        if (!set || set->kind == SolutionSetKind::Unsupported) return;
        check(set->kind != SolutionSetKind::AllValues, "not every pair: " + got);
        check(set->kind != SolutionSetKind::NoSolution || points.empty(), "there is a root: " + got);
        for (const auto& group : set->groups)
            if (std::none_of(points.begin(), points.end(), [&](const auto& point) {
                    return same(number(group.values[0]), point[0]) && same(number(group.values[1]), point[1]);
                })) return check(false, "a wrong root: " + got);
        if (r.completeness == Completeness::Complete && set->kind == SolutionSetKind::Solutions)
            check(set->groups.size() == points.size(), "these are not all: " + got);
    });
}

// ── False complete answers, by their causes ─────────────────────────────
// Every set was found by hand, the numbers in it with 60 digits.

const Real kLn2 = std::log(2.0L), kLn3 = std::log(3.0L), kLn10 = std::log(10.0L);

// The unknown stands in one place. Giac looks for the root by numbers and only near 0, and
// that it found nothing is taken for a proof.
void farRoots() {
    judge({{"e^(2*x+1)", "10^30", only({(30 * kLn10 - 1) / 2})},
           {"e^(2*x)", "10^30", only({15 * kLn10})},
           {"2^(x+1)", "10^12", only({12 * kLn10 / kLn2 - 1})},
           {"2^(x+1)", "10^12", only({12 * kLn10 / kLn2 - 1}), Angle::DEG},
           {"2^(x+1)", "10^9", only({9 * kLn10 / kLn2 - 1})},
           {"3^(x+2)", "10^15", only({15 * kLn10 / kLn3 - 2})},
           {"e^(1-x)", "10^30", only({1 - 30 * kLn10})},
           {"2^(x+1)", "2^2000", only({1999})},
           {"e^(x+1)", "10^400", only({400 * kLn10 - 1})},
           {"cosh(x)", "10^20", only({-kLn2 - 20 * kLn10, kLn2 + 20 * kLn10})},
           {"sinh(x+1)", "10^20", only({kLn2 + 20 * kLn10 - 1})},
           {"tanh(x)", "1-10^(0-20)", only({(kLn2 + 20 * kLn10) / 2})},
           {"ln(x)", "1000", only({std::exp(1000.0L)})},
           {"ln(2*x+1)", "1000", only({(std::exp(1000.0L) - 1) / 2})},
           {"ln(x^2)", "60", only({-std::exp(30.0L), std::exp(30.0L)})},
           {"log(x)", "400", only({1e400L})}});
    judge({{"2^(x+1)", "10^12"}, {"y", "x"}}, {{12 * kLn10 / kLn2 - 1, 12 * kLn10 / kLn2 - 1}});
}

// Powers and roots of the unknown, and no other function of it.
void largeAlgebraic() {
    judge({{"x^3-x", "10^15", only({100000.0000033333333L})},
           {"x^3+x", "10^12", only({9999.99996666666667L})},
           {"x^5-x", "10^20", only({10000})},
           {"x^7+x", "10^40", only({517947.467923121110L})},
           {"x^2-x", "10^30", only({-1e15L + 0.5L, 1e15L + 0.5L})},
           {"5*sqrt(x)", "3*x-10^12", only({333334295585.1708726L})},   // 3*s^2-5*s-10^12 = 0, s >= 0
           {"5*sqrt(x)", "3*x-10^6", only({334296.973673215294L})},
           {"sqrt(x)", "x-10^9", only({1000031623.27659L})},
           {"sqrt(x)", "x^2-10^12", only({1000000.000500000L})},
           {"x^(frac(1,3))", "x-10^6", only({1000100.00333344L})},
           {"sqrt(x)", "10^10", only({1e20L})}});
    judge({{"x^5-x", "10^20"}, {"y", "x"}}, {{10000, 10000}});
}

// One exact root is taken for the whole answer.
void lostBesideAnother() {
    judge({{"(x-1)*(2^(x+1)-10^12)", "0", only({1, 12 * kLn10 / kLn2 - 1})},
           {"(x-1)*(e^x-10^30)", "0", only({1, 30 * kLn10})},
           {"e^(x^2)", "10^10", only({-std::sqrt(10 * kLn10), std::sqrt(10 * kLn10)})},
           {"e^(x^2)", "5", only({-std::sqrt(std::log(5.0L)), std::sqrt(std::log(5.0L))})}});
}

// f^g = 1 where f = 1, where g = 0 and f is not, and where f = -1 and g is even.
void powersOfOne() {
    judge({{"(x+1)^x", "1", only({-2, 0})},
           {"(x^2-5*x+5)^(x^2-9*x+20)", "1", only({1, 2, 3, 4, 5})},
           {"(x-2)^(x+1)", "1", only({-1, 1, 3})},
           {"(x-3)^x", "1", only({0, 2, 4})},
           {"(2*x+1)^(x+3)", "1", only({-3, -1, 0})},
           {"x^(x-1)", "1", only({-1, 1})},
           {"(0-1)^x", "1", repeated({{0, 2}})},
           {"(0-1)^x", "0-1", repeated({{1, 2}})},
           {"(0-1)^(2*x)", "1", repeated({{0, 1}})},
           {"x^x", "1", only({1})},                   // (-1)^(-1) is -1
           {"(x^2)^x", "1", only({-1, 1})},           // 0^0 has no value
           {"abs(x)^(x-2)", "1", only({-1, 1, 2})},
           {"(0-2)^x", "4", only({2})}});
    judge({{"(x+1)^x", "1"}, {"y", "x"}}, {{-2, -2}, {0, 0}});
}

// A constant that is 0 and does not look so.
void hiddenZeros() {
    judge({{"x+ln(6)", "x+ln(2)+ln(3)", every()},
           {"x+ln(4)", "x+2*ln(2)", every()},
           {"x+log(2)+log(5)", "x+1", every()},
           {"x+sqrt(6)", "x+sqrt(2)*sqrt(3)", every()},
           {"x+atan(frac(1,2))+atan(frac(1,3))", "x+frac(pi,4)", every()},
           {"x+sin(1)^2+cos(1)^2", "x+1", every()},
           {"x+sqrt(2)", "x+1.41421356237", none()},
           {"x+10^(0-20)", "x", none()}});
}
// The same as the coefficient of the highest power: the unknown has no such power.
void hiddenZeroFactors() {
    judge({{"(ln(6)-ln(2)-ln(3))*x", "0", every()},
           {"x*ln(4)", "2*x*ln(2)", every()},
           {"(ln(6)-ln(2)-ln(3))*x", "1", none()},
           {"frac(1,x)", "ln(6)-ln(2)-ln(3)", none()},
           {"x*(sin(1)^2+cos(1)^2-1)", "1", none()},
           {"x*(atan(frac(1,2))+atan(frac(1,3))-frac(pi,4))", "1", none()},
           {"(sqrt(3+2*sqrt(2))-1-sqrt(2))*x", "1", none()},
           {"(ln(6)-ln(2)-ln(3))*x^2+x", "1", only({1})},
           {"(ln(6)-ln(2)-ln(3))*x^3+x^2", "4", only({-2, 2})}});
    judge({{"(ln(6)-ln(2)-ln(3))*x", "1"}, {"y", "1"}}, {});
}
// The same as a discriminant: the root is a double one, not none.
void hiddenDoubleRoots() {
    judge({{"x^2-2*ln(6)*x+(ln(2)+ln(3))^2", "0", only({std::log(6.0L)})},
           {"x^2+ln(4)*x+ln(2)^2", "0", only({-kLn2})},
           {"x^2", "ln(6)-ln(2)-ln(3)", only({0})},
           {"x^2-2*x+1", "ln(6)-ln(2)-ln(3)", only({1})},
           {"x^2-2*sqrt(6)*x+(sqrt(2)*sqrt(3))^2", "0", only({std::sqrt(6.0L)})},
           {"x^2-2*ln(2)*x+ln(2)^2", "0", only({kLn2})}});
}

// A small number in a polynomial is not 0.
void nearlyDouble() {
    judge({{"x^3-3*x+2", "0-10^(0-20)", only({-2})},             // (x-1)^2*(x+2), and -2-1.1e-21
           {"x^3-3*x+2", "0-10^(0-16)", only({-2})},
           {"x^3-3*x+2", "0-10^(0-12)", only({-2})},
           {"x^5-5*x+4", "0-10^(0-20)", only({-1.65062919143938822L})},   // (x-1)^2*(x^3+2*x^2+3*x+4)
           {"(x^3-x-1)^2", "0-10^(0-20)", none()},
           {"x^6-3*x^2+2", "0-10^(0-20)", none()},               // the first one, for x^2
           {"x^2-2*x+1", "0-10^(0-20)", none()},
           {"x^2-2*x+1", "10^(0-20)", only({1 - 1e-10L, 1 + 1e-10L})},
           {"x^4-2*x^2+1", "0-10^(0-20)", none()},
           {"x^4", "0-10^(0-40)", none()},
           {"x^2", "10^(0-40)", only({-1e-20L, 1e-20L})}});
    judge({{"x^3-3*x+2", "0-10^(0-20)"}, {"y", "x"}}, {{-2, -2}});
    judge({{"x^2-2*x+1", "0-10^(0-20)"}, {"y", "x"}}, {});
}
// The right number of roots, but 12 digits are shown and not all of them are right.
void wrongDigits() {
    judge({{"x^3-3*x+2", "10^(0-20)", only({-2, 1 - 5.7735026919e-11L, 1 + 5.7735026918e-11L})},
           {"x^2-10^20*x+1", "0", only({1e-20L, 1e20L})}});      // 0 is no root
}

// A denominator inside a denominator, or beside a factor that cancels it.
void innerDenominators() {
    judge({{"frac(1,1+frac(1,x))", "frac(x,2)", only({1})},
           {"frac(x,frac(1,x))", "0", none()},
           {"frac(x,ln(x))", "0", none()},
           {"x*frac(1,ln(x))", "0", none()},
           {"frac(x-1,frac(1,x-1))", "0", none()},
           {"frac(x^2-1,frac(1,x+1))", "0", only({1})},
           {"frac(x,x+frac(1,x))", "0", none()},
           {"frac(x-3,1+frac(1,x-3))", "0", none()},
           {"frac(x,1-frac(1,1-frac(1,x)))", "0", none()},
           {"sqrt(x)*frac(1,frac(1,x))", "0", none()},
           {"frac(x,tan(x))", "0", none()},           // where tan(x) has a pole it has no value
           {"frac(1,1+frac(1,x))", "0", none()},
           {"frac(1,frac(1,x))", "0", none()},
           {"frac(x-1,ln(x))", "0", none()},
           {"x+frac(1,x)-frac(1,x)", "0", none()},
           {"x*(1+frac(1,x))", "1", none()},
           {"(x-2)*frac(x,x)", "0", only({2})},
           {"x*frac(x,x)", "0", none()},
           {"x*x^(0-1)", "x", only({1})}});
    judge({{"frac(x,frac(1,x))", "0"}, {"y", "x+1"}}, {});
    judge({{"frac(1,1+frac(1,x))", "frac(x,2)"}, {"y", "x"}}, {{1, 1}});
}

// 0/0 in 0, and beside it a number found by the search looks like a root. Or the search
// does not see a small number.
void onlyLikeRoots() {
    judge({{"frac(sin(x),x)", "1", none()},           // |sin(x)| < |x|
           {"frac(e^x-1,x)", "1", none()},            // e^x > 1+x
           {"frac(x,ln(x+1))", "1", none()},
           {"frac(1-cos(x),x^2)", "frac(1,2)", none()},
           {"sin(x)^2", "1+10^(0-20)", none()},
           {"sin(x)", "1+10^(0-20)", none()},
           {"e^(x-1)", "x-10^(0-9)", none()},
           {"frac(ln(x),x-1)", "1", none()}});
}

// True for many x, but not for every x: a function has no real value for the others.
void trueOnlyInPart() {
    const auto positive = [](Real x) { return x > 0; };
    const auto notNegative = [](Real x) { return x >= 0; };
    const auto notZero = [](Real x) { return x != 0; };
    judge({{"x^0", "1", where(notZero)},              // EvaluateOp has no value for 0^0 either
           {"(x-1)^0", "1", where([](Real x) { return x != 1; })},
           {"sqrt(x)*sqrt(x+1)", "sqrt(x^2+x)", where(notNegative)},
           {"sqrt(x)^2", "x", where(notNegative)},
           {"e^(ln(x))", "x", where(positive)},
           {"ln(x^2)", "2*ln(x)", where(positive)},
           {"frac(1,frac(1,x))", "x", where(notZero)},
           {"0*ln(x)", "0", where(positive)},
           {"abs(x)", "x", where(notNegative)},
           {"abs(x-1)+abs(x+1)", "2", where([](Real x) { return std::fabs(x) <= 1; })},
           {"sin(asin(x))", "x", where([](Real x) { return std::fabs(x) <= 1; })},
           {"tan(x)*cos(x)", "sin(x)", where([](Real x) { return std::fabs(std::cos(x)) > 1e-9L; })}});
}

// tan(89.99 degrees) is large, but it is no pole.
void steepTangents() {
    const Real steep = std::atan(1e4L), degree = 180 / kPi;
    judge({{"tan(x)^2", "10000*tan(x)", repeated({{0, 180}, {steep * degree, 180}}), Angle::DEG},
           {"tan(x)^2", "100000000", repeated({{steep * degree, 180}, {-steep * degree, 180}}), Angle::DEG},
           {"tan(x)^2-10001*tan(x)+10000", "0", repeated({{45, 180}, {steep * degree, 180}}), Angle::DEG},
           {"tan(x)^2", "2*tan(x)", repeated({{0, 180}, {std::atan(2.0L) * degree, 180}}), Angle::DEG},
           {"tan(x)", "10000", repeated({{steep * degree, 180}}), Angle::DEG},
           {"tan(x)^2", "10000*tan(x)", repeated({{0, kPi}, {steep, kPi}})},
           {"tan(x)^2", "100000000", repeated({{steep, kPi}, {-steep, kPi}})}});
}

// Functions that come near a value and never have it. Infinity is no root.
void neverReached() {
    judge({{"e^x", "0", none()}, {"2^x", "0", none()}, {"e^(0-x^2)", "0", none()},
           {"atan(x)", "frac(pi,2)", none()}, {"atan(x)", "2", none()},
           {"atan(x)", "90", none(), Angle::DEG}, {"asin(x)", "91", none(), Angle::DEG},
           {"acos(x)", "181", none(), Angle::DEG},
           {"tanh(x)", "1", none()}, {"cosh(x)", "frac(1,2)", none()},
           {"frac(1,ln(x))", "0", none()}, {"frac(1,x^2+1)", "0", none()}, {"e^(e^x)", "1", none()},
           {"(x-2)*(atan(x)-frac(pi,2))", "0", only({2})},
           {"x*e^x", "0", only({0})}, {"e^x", "e^(2*x)", only({0})}});
}

void families() {
    judge({{"tan(x)^2", "3", repeated({{60, 180}, {-60, 180}}), Angle::DEG},
           {"sin(x)^2", "0-10^(0-20)", none()}, {"cos(x)^2+1", "0", none()},
           {"sin(x)", "1", repeated({{kPi / 2, 2 * kPi}})}, {"cos(x)", "0-1", repeated({{180, 360}}), Angle::DEG},
           {"sin(x)^2", "sin(x)", repeated({{0, kPi}, {kPi / 2, 2 * kPi}})},
           {"cos(x)^2", "1", repeated({{0, kPi}})},
           {"2*sin(x)^2-sin(x)-1", "0", repeated({{kPi / 2, 2 * kPi}, {-kPi / 6, 2 * kPi}, {7 * kPi / 6, 2 * kPi}})},
           {"sin(x)^2", "frac(1,3)*sin(x)", repeated({{0, 180}, {std::asin(1 / 3.0L) * 180 / kPi, 360},
                                                     {180 - std::asin(1 / 3.0L) * 180 / kPi, 360}}), Angle::DEG},
           {"sin(x)*cos(x)", "0", repeated({{0, kPi / 2}})},
           {"tan(x)*cos(x)", "1", none()},           // only where tan(x) has a pole
           {"frac(sin(2*x),cos(x))", "0", repeated({{0, kPi}})}});
}

void moreEquations() {
    judge({{"x^3+sqrt(x)", "ln(2)", only({0.397392411269356060L})},
           {"x^3+x", "ln(2)", only({0.537692857762991282L})},
           {"abs(abs(x)-2)", "1", only({-3, -1, 1, 3})},
           {"x^(frac(2,3))", "4", only({-8, 8})},    // (-8)^(1/3) is -2 for reals
           {"4^x-2^(x+1)", "8", only({2})},
           {"x^(ln(x))", "e", only({std::exp(-1.0L), std::exp(1.0L)})},
           {"log(x)^2", "log(x)", only({1, 10})},
           {"asin(x)", "acos(x)", only({std::sqrt(0.5L)})}});
    judge({{"x*y", "0"}, {"x+y", "1"}}, {{0, 1}, {1, 0}});
    judge({{"x+y", "3"}, {"x-y", "1"}, {"x*y", "2"}}, {{2, 1}});   // one equation more
    judge({{"x+y", "3"}, {"x-y", "1"}, {"x*y", "5"}}, {});
}

// For reals b^(p/q) with an odd q is the real root also of a negative b.
void oddRoots() {
    judge({"(x-1)^(frac(1,3))*(x+2)", "0", only({-2, 1})}, true);
    judge({"x^(frac(1,3))", "0-2", only({-8})}, true);
    judge({"x^(frac(1,3))+x", "0-10", only({-8})}, true);
    judge({"x^(frac(3,5))", "0-8", only({-32})}, true);
    judge({"x^(0-frac(1,3))", "0-frac(1,2)", only({-8})}, true);
    judge({"x^0.2", "0-2", only({-32})});             // a written decimal is exact
    judge({"(x+1)^(frac(2,3))-2*(x+1)^(frac(1,3))", "3", only({-2, 26})}, true);
    judge({"(x^2)^(frac(1,6))", "2", only({-8, 8})});
    judge({"sqrt(x^(frac(1,3)))", "1", only({1})});
    judge({"ln(x^(frac(1,3)))", "0", only({1})});
    judge({"abs(x^(frac(1,3))+1)", "1", only({-8, 0})});
    judge({"e^(x^(frac(1,3)))", "frac(1,e)", only({-1})}, true);
    // roots inside roots
    judge({"(x^(frac(1,3))+1)^(frac(1,5))", "2", only({29791})}, true);
    judge({"(x^(frac(1,3))-9)^(frac(1,3))", "0-2", only({1})}, true);
    judge({"(x^(frac(1,5)))^(frac(1,3))", "2", only({32768})}, true);
    judge({"(x^(frac(1,3))+(x+1)^(frac(1,3)))^(frac(1,3))", "0", only({-0.5L})}, true);
    judge({"x^(frac(1,2))*x^(frac(1,2))", "x", where([](Real x) { return x >= 0; })});
}

// ln, sqrt and powers of complex numbers have one value each.
void principalValues() {
    const struct { const char *left, *right; std::vector<const char*> roots; } all[] = {
        {"ln(x)", "5*i", {}}, {"ln(x)", "4*i", {}}, {"ln(x)", "0-pi*i", {}}, {"ln(x)", "1+4*i", {}},
        {"sqrt(x)", "0-1", {}}, {"sqrt(x)", "0-i", {}}, {"e^x", "0", {}},
        {"ln(x)", "pi*i", {"-1"}}, {"sqrt(x)", "i", {"-1"}},
        {"x^(frac(1,3))", "0-2", {}}};
    for (const auto& one : all) {
        const std::string text = std::string(one.left) + " = " + one.right + " with complex values";
        inCopy(text, [&] {
            auto with = context();
            with.domain = SolveDomainPolicy::RealAndComplex;
            const auto r = run(SolveOp{{{ex(one.left), ex(one.right)}}, {"x"}}, with);
            const std::string got = text + ": " + shown(r);
            if (g_verbose) std::printf("     %s\n", got.c_str());
            const auto* set = std::get_if<RootSet>(&r.payload);
            if (!set || set->kind == SolutionSetKind::Unsupported) return;
            check(set->kind == SolutionSetKind::Solutions || one.roots.empty(), "there is a root: " + got);
            for (const auto& group : set->groups)
                check(std::any_of(one.roots.begin(), one.roots.end(), [&](const char* root) {
                    return group.values[0].exactText == root;
                }), "a wrong root: " + got);
            if (r.completeness == Completeness::Complete)
                check(set->groups.size() == one.roots.size(), "these are not all: " + got);
        });
    }
}

// ── Large numbers and small differences ─────────────────────────────────
// Roots of polynomials by a sign change, the others by hand, with 60 digits.

// How many roots a polynomial has with complex values. Only the count is known here, so
// an answer that has as many can still have a wrong one.
void complexCounts(const std::vector<std::tuple<const char*, const char*, size_t>>& all) {
    for (const auto& [left, right, count] : all) {
        const std::string text = std::string(left) + " = " + right + " with complex values";
        inCopy(text, [&, left = left, right = right, count = count] {
            auto with = context();
            with.domain = SolveDomainPolicy::RealAndComplex;
            const auto r = run(SolveOp{{{ex(left), ex(right)}}, {"x"}}, with);
            const std::string got = text + ": " + shown(r);
            if (g_verbose) std::printf("     %s\n", got.c_str());
            const auto* set = std::get_if<RootSet>(&r.payload);
            if (!set || set->kind == SolutionSetKind::Unsupported) return;
            check(set->kind == SolutionSetKind::Solutions, "there is a root: " + got);
            if (r.completeness == Completeness::Complete)
                check(set->groups.size() == count, std::to_string(count) + " roots: " + got);
        });
    }
}

// Far from 0 a candidate can have a large residual and be a root, or be none.
void farAndNone() {
    judge({{"sqrt(x^2+10^30)", "x", none()}, {"e^x+10^30", "10^30", none()},
           {"sqrt(x)+10^20", "10^20-1", none()}, {"sqrt(x-10^20)", "sqrt(1-x)", none()},
           {"abs(x-10^20)+abs(x+10^20)", "10^20", none()},
           {"sqrt(x+1)-sqrt(x)", "10^(0-10)", only({2.5e19L})},
           {"(e^(2*x+1)-10^30)*sqrt(34-x)", "0", only({34})},       // the other factor is 0 at 34.04
           {"(e^x-10^30)*sqrt(69-x)", "0", only({69})},
           {"frac(x^2-10^40,x-10^20)", "0", only({-1e20L})}, {"frac(x^2-10^40,x-10^20)", "2*10^20", none()}});
    complexCounts({{"x^3-x", "10^15", 3}, {"x^5-x", "10^20", 5}, {"x^8+x", "10^40", 8}, {"x^4-10^10*x+1", "0", 4}});
    judge({{"x+y", "3*10^18"}, {"x*y", "2*10^36"}}, {{1e18L, 2e18L}, {2e18L, 1e18L}});
}

// numos_only_rounding(): an inner part is 0 but for rounding, and the whole is not.
void innerRounding() {
    judge({{"sqrt(x^3-x-10^15)", "0-1", none()},
           {"sqrt(x^3-x-10^6)", "0-10^(0-3)", none()},
           {"sqrt(x^5-x-10^15)+1", "0", none()},
           {"abs(x^3-x-10^15)", "0-frac(1,10)", none()},
           {"abs(x^3+6*x-4*10^28)+2", "0", none()},
           {"abs(e^(5*x)-8*10^16)", "0-1", none()},
           {"abs(e^(2*x+1)-10^20)+1", "0", none()},
           {"frac(x^3-x-10^15,(x^3-x-10^15)^2)", "0", none()},
           {"frac(x^3-x-10^6,(x^3-x-10^6)*(x-1))", "0", none()},
           {"frac(e^(2*x)-10^30,x-15*ln(10))", "0", none()},
           {"(x^3+3*x-4*10^18)*sqrt(1587401-x)", "0", only({1587401})}});   // the cubic is 0 at 1587401.05
}

// numos_proot(): two numbers near a double root are called two real roots.
void nearlyDoubleFar() {
    judge({{"(x^3+x-10^6)^2+10^(0-6)", "0", none()}, {"(x^3+2*x-10^10)^2+10^(0-6)", "0", none()},
           {"(x^5+6*x-81*10^12)^2+1", "0", none()}});
}

// solve_numeric_check(): beside pi or sqrt(2) a complex root is dropped for its residual.
void complexBesideConstants() {
    complexCounts({{"x^3-sqrt(2)*x", "10^12", 3}, {"x^3-ln(2)*x", "10^12", 3}, {"x^4+pi*x", "10^20", 4}});
}

// solve_cleaned(): of a*x^n+b*x^m the factor x is taken for the one with the root.
void complexTwoTerms() {
    complexCounts({{"x^5+x", "0", 5}, {"x^5-2*x", "0", 5}, {"x^6", "5*x^2", 5}, {"x^10-3*x", "0", 10}});
}

// sameRawGroup(): numbers nearer than 10^(-12) are taken for one.
void rootsJoined() {
    judge({{"x^3+x^2", "10^(0-26)", only({-1, -1e-13L, 1e-13L})},
           {"pi*x^3+x^2", "10^(0-26)", only({-1 / kPi, -1e-13L, 1e-13L})},
           {"x^3-10^6*x^2+10^(0-20)", "0", only({-1e-13L, 1e-13L, 1e6L})}});
}

// A root that rounding puts outside of the domain is dropped, and nothing says so.
void besideDomainEnd() {
    judge({{"ln(10*x-5)", "0-108", only({0.5})}, {"ln(18*x+20)", "0-240", only({-10 / 9.0L})},
           {"sqrt(x^3+6*x-3*10^23)", "0", only({66943295.0082169223L})},
           {"sqrt(x^5+5*x-7*10^15)", "0", only({1475.77316159424093979L})}});
}

// numos_bounds::sharpen(): the root is taken as good to 1e-15, but beside pi, e or ln(3) the
// solver leaves an error near 1e-13. The root then seems to be outside of the domain, and
// nothing says that it was dropped.
void sharpenedTooFar() {
    judge({{"sqrt(x^3+pi*x-1)", "0", only({0.308925390472883780L})},
           {"sqrt(x^3+pi*x-1)", "0", only({0.308925390472883780L}), Angle::DEG},
           {"x^2*sqrt(x^3+pi*x-1)", "0", only({0.308925390472883780L})},   // at x=0 sqrt(-1)
           {"sqrt(x^3+pi*x-1)*(x-5)", "0", only({0.308925390472883780L, 5})},
           {"(x^3+pi*x-1)^(frac(3,2))", "0", only({0.308925390472883780L})},
           {"sqrt(1-x)*sqrt(x^5+pi*x-sqrt(5))", "0", only({0.669080739336840242L, 1})},
           {"sqrt(x^3-ln(3)*x-frac(9,4))*(sqrt(3)-x)", "0", only({1.58646219190776177L, std::sqrt(3.0L)})},
           {"sqrt(x^5+e*x-10^4)", "0", only({6.30740836715348528L})},
           {"sqrt(1-(x^3+x-e))", "0", only({1.33563180397702753L})}});
}

// numos_bounds::power(): of an odd root of a part that may be 0 nothing is known, and the
// candidate is dropped. The residual is no help: the cube root of 10^(-16) is over 10^(-6).
void oddRootOfNearZero() {
    judge({{"(x^3+x-1)^(frac(1,3))", "0", only({0.682327803828019327L})},
           {"(x^3-x-1)^(frac(1,3))", "0", only({1.32471795724474603L})},
           {"(x^3-2*x-5)^(frac(1,3))", "0", only({2.09455148154232659L})},
           {"(x^3-3*x+1)^(frac(1,3))", "0", only({-1.87938524157181677L, 0.347296355333860698L, 1.53208888623795607L})},
           {"(x^5-x-3)^(frac(1,3))", "0", only({1.34129353169069925L})},
           {"(x^5-x-1)^(frac(1,5))", "0", only({1.16730397826141868L})},
           {"(x^3+x-1)^(frac(1,3))*(x-5)", "0", only({0.682327803828019327L, 5})},
           {"(10^7-x)*(x^3+11*x-ln(3))^(frac(1,3))", "0", only({0.0997835244442206910L, 1e7L})},
           {"(x+sqrt(2)*sqrt(x)-pi)^(frac(2,3))", "0", only({1.44285492880443L})},
           // The part is 1 here, but its terms of 10^12 leave a wide range around it.
           {"(x^3-10^4*x^2-ln(2))^(frac(1,3))", "1", only({10000.0000000169315L})}});
}

// solve_numeric_check(): the check of a root with pi and large numbers inside ends after
// 8 to 20 seconds with "vector::reserve", and the whole equation is refused.
void checkWithoutEnd() {
    for (const auto& [left, right] : {std::pair("frac(ln(3)*x+1,x+10^6*sqrt(x+2)+sqrt(2))", "5"),
                                      std::pair("frac(pi*x-8,x+10^5*sqrt(x)-9)", "10^5"),
                                      std::pair("frac(pi*x-8,x+10^6*sqrt(x)-9)", "10^6")}) {
        const std::string text = std::string(left) + " = " + right;
        inCopy(text, [&, left = left, right = right] {
            const auto r = run(SolveOp{{{ex(left), ex(right)}}, {"x"}});
            check(r.payload.index() != 0, "an answer in a short time: " + text + told(r));
        });
    }
}

// Still judged by a fixed residual, or by a power that is 0 as a double.
void fixedLimits() {
    judge({{"x+10^(0-6)*sqrt(x)", "0", only({0})}, {"x+10^20*sqrt(x)", "1", only({1e-40L})},
           {"frac(2^(x+1)-10^30,(2^(x+1)-10^30)^2)", "0", none()},
           {"2^x", "2^(x+1)", none(), Angle::DEG}});
}

// A true root r is put back into the equation, and where a power of it is over the largest double
// the two sides are infinite: the root is dropped, and the answer is still called proven.
// The first four said Partial before the roots were proven, the others were wrong then too.
void droppedByOverflow() {
    judge({{"x^5+x", "10^309", only({6.3095734448019324943e61L})}, {"x^3+x", "10^309", only({1e103L})},
           {"x^5+x", "10^309", only({6.3095734448019324943e61L}), Angle::DEG},
           {"x^6", "10^309+x", only({-3.1622776601683793320e51L, 3.1622776601683793320e51L})},
           {"x^7", "6*10^45*x^6+2", only({6e45L})}, {"x^3", "10^155*x^2+1", only({1e155L})},
           {"x^20", "6*10^15*x^19+2", only({-0.15325500648158459017L, 6e15L})}});
}

// Real roots that were wrong or incomplete before they were isolated in whole numbers. The
// roots are from an exact Sturm sequence.
void provenRoots() {
    for (const Case& one : std::initializer_list<Case>{
             {"x^5-2*(1000*x-1)^2", "0", only({0.000999999977639321475L, 0.001000000022360681025L, 125.991438318411148L})},
             {"x^3-3*x+2+10^(0-60)", "0", only({-2})}, {"(x-10^9)^3-x", "0", only({1000001000.000333333L})},
             {"x^5+x", "10^300", only({1e60L})}, {"x^20+x", "10^300", only({-1e15L, 1e15L})}})
        judge(one, true);
}

// The value of an expression, with 9 digits, or its form if there is a name in it.
struct Shown {
    const char* text;
    Real number;
    const char* form = "";
    Angle angle = Angle::RAD;
    bool simplify = true;
};
void values(const std::vector<Shown>& all) {
    for (const auto& one : all) {
        const std::string text = std::string(one.text) + (one.angle == Angle::DEG ? " in degrees" : "");
        inCopy(text, [&] {
            const Operation op = one.simplify ? Operation(TransformOp{AlgebraTransform::Simplify, ex(one.text)})
                                              : Operation(EvaluateOp{ex(one.text)});
            const auto r = run(op, context(one.angle));
            const auto* v = std::get_if<Values>(&r.payload);
            if (!v) return check(false, text + told(r));
            const auto& got = v->items[0];
            if (*one.form) return check(got.exactText == one.form, text + ": " + got.exactText + ", not " + one.form);
            const std::string& shown = got.approximateText.empty() ? got.exactText : got.approximateText;
            if (one.number == one.number)
                check(same(std::strtold(shown.c_str(), nullptr), one.number), text + ": " + got.exactText + " ~" + shown);
        });
    }
}

// simplify_parts(): it came with the numbers of one cyclotomic field. Each part is simplified
// alone, and equal parts are not taken together after it.
void partsLeftApart() {
    values({{"sqrt(x+1)*(sin(frac(2*pi,9))^2+cos(frac(2*pi,9))^2)-sqrt(x+1)", NAN, "0"},
            {"sqrt(x+1)*(sin(frac(pi,7))^2+cos(frac(pi,7))^2)-sqrt(x+1)", NAN, "0"},
            {"x*(tan(frac(2*pi,17))-frac(sin(frac(2*pi,17)),cos(frac(2*pi,17))))", NAN, "0"},
            {"x*(tan(frac(7*pi,45))-frac(sin(frac(7*pi,45)),cos(frac(7*pi,45))))", NAN, "0"}});
}

// simplify() with a square root beside sines of parts of pi. The first two ended before, or
// were refused; the last one stops the program by its stack.
void simplifyWithoutEnd() {
    values({{"x*frac(tan(frac(5*pi,18))+sqrt(2),sin(frac(7*pi,36))-sqrt(3))", NAN},
            {"x*frac(tan(frac(13*pi,36))+1,cos(frac(pi,9))-sqrt(3))", NAN},
            {"(cos(frac(pi,10))+pi)^4", 280.555037179585602L}});
}

// sqrt(1+sin(t)) = sqrt(2)*|cos(t/2-pi/4)|: pi/4 is in radians there and t in degrees.
// atan((1+tan(t))/(1-tan(t))) = atan(tan(pi/4+t)) has the same pi/4.
void halfAngleInDegrees() {
    values({{"sqrt(1+sin(20))", 1.15845593067913840822L, "", Angle::DEG, false},
            {"sqrt(1-sin(20))", 0.81115957534527771051L, "", Angle::DEG, false},
            {"sqrt(1+sin(20))", 1.15845593067913840822L, "", Angle::DEG},
            {"sqrt(1+cos(60))", 1.22474487139158904910L, "", Angle::DEG, false},
            {"sqrt(3-3*sin(200))", 2.00650453026636231L, "", Angle::DEG, false},
            {"sqrt(1/2+sin(20)/2)", 0.81915204428899178L, "", Angle::DEG},
            {"atan((1+tan(10))/(1-tan(10)))", 55.0L, "", Angle::DEG, false},
            {"atan((tan(70)+1)/(tan(70)-1))", 65.0L, "", Angle::DEG, false},
            {"atan((tan(10)-1)/(tan(10)+1))", -35.0L, "", Angle::DEG},
            {"atan((1+tan(1/10))/(1-tan(1/10)))", 0.88539816339744831L, "", Angle::RAD, false},
            {"sqrt(1+sin(1/3))", 1.15203936425634008982L, "", Angle::RAD, false}});
    // With the unknown in the angle: sqrt(1+sin(x)) = 1 at x = 0 and 180.
    judge({{"sqrt(1+sin(x))", "1", repeated({{0, 180}}), Angle::DEG},
           {"atan((1+tan(x))/(1-tan(x)))", "55", repeated({{10, 180}}), Angle::DEG}});
}

// im(ln(f)) is in radians in degrees too. It was 180*(floats)/pi, and simplify() did not end.
void argumentOfLogInDegrees() {
    const std::vector<std::pair<const char*, double>> all = {
        {"subst(im(ln(x)),x=-2)", 3.141592653589793},
        {"subst(im(ln(x)),x=3)", 0.0},
        {"subst(abs(ln(x)+1),x=-2)", 3.568802568947665},
        {"subst(im(ln(sqrt(x))),x=-4)", 1.5707963267948966},
        {"subst(im(ln(x*x)),x=-2)", 0.0},
        {"arg(-2)", 180.0},
        {"subst(simplify(sqrt(ln(x)^2/(ln(x)^2+1))),x=3)", 0.7395172482756841},
        {"subst(simplify(sqrt(1-1/(1+ln(x)^2))),x=3)", 0.7395172482756841}};
    for (const auto& one : all)
        inCopy(one.first, [&] {
            const auto r = GiacEngine::instance().evaluate(one.first, Angle::DEG);
            const std::string& shown = r.approximateText.empty() ? r.exactText : r.approximateText;
            check(same(std::strtod(shown.c_str(), nullptr), one.second),
                  std::string(one.first) + " in degrees: " + r.exactText.substr(0, 80) + " ~" + shown);
        });
}

// tsimplify() gave undef for forms that have a value: then simplify() answers with the input.
void simplifyKeepsDefinedInput() {
    struct Case { const char* text; double value; };
    const Case values[] = {{"subst(simplify(abs(ln(pi*x)+1)),x=3)", 3.243342174517509},
                           {"subst(simplify(abs(ln(pi*x)+1)),x=-3)", 4.515403953368217},
                           {"subst(simplify([abs(ln(pi*x)+1),x+x])[0],x=-3)", 4.515403953368217},
                           {"subst(simplify([x+x,abs(ln(pi*x)+1)])[0],x=-3)", -6.0},
                           {"subst(left(simplify(abs(ln(pi*x)+1)=x+x)),x=-3)", 4.515403953368217},
                           {"subst(right(simplify(x+x=abs(ln(pi*x)+1))),x=-3)", 4.515403953368217}};
    for (const Angle angle : {Angle::RAD, Angle::DEG}) {
        for (const auto& one : values)
            inCopy(one.text, [&] {
                const auto r = GiacEngine::instance().evaluate(one.text, angle);
                const std::string& shown = r.approximateText.empty() ? r.exactText : r.approximateText;
                check(same(std::strtod(shown.c_str(), nullptr), one.value),
                      std::string(one.text) + ": " + r.exactText.substr(0, 80) + " ~" + shown);
            });
        // These have no value: a zero that does not look so divides.
        for (const std::string text : {"simplify(0/0)", "simplify((sqrt(8)-2*sqrt(2))/(sqrt(12)-2*sqrt(3)))",
                                       "simplify(abs(ln(pi*x)+1)+0/0)",
                                       "simplify([abs(ln(pi*x)+1),(sqrt(8)-2*sqrt(2))/(sqrt(12)-2*sqrt(3))])"})
            inCopy(text, [&] {
                const auto r = GiacEngine::instance().evaluate(text.c_str(), angle);
                check(!r.ok(), text + ": " + r.exactText.substr(0, 80) + ", not refused");
            });
    }
}

// A series that cancels to nothing is also read by the logarithm: the program ends.
void logOfEmptySeries() {
    for (const char* text : {"limit(ln(floor(x)-1),x,1,1)", "limit(ln((floor(x)-1)^2),x,1,1)",
                             "limit((floor(x)-1)^x,x,1,1)", "limit(ln(floor(1/x)),x,+infinity)",
                             "series(ln(abs(x-1)-(x-1)),x=1,4,1)"})
        inCopy(text, [text] { GiacEngine::instance().evaluate(text, Angle::RAD); });
}

// ln(0) has no series. A failed expansion made a term 0, or left only the order term.
void failedExpansion() {
    for (const char* text : {"series(exp(x)*ln(floor(1/x)),x=+infinity,3)",
                             "series(exp(-x)*ln(floor(1/x)),x=+infinity,3)",
                             "series(ln(abs(floor(x)-1)),x=1,3,1)", "series(ln(ln(floor(x)-1)),x=1,3,1)",
                             "series(ln(ln(floor(1/x))),x=+infinity,3)"})
        inCopy(text, [text] {
            const auto r = GiacEngine::instance().evaluate(text, Angle::RAD);
            check(!r.ok(), std::string("no series of ln(0): ") + text + " = " + r.exactText);
        });
}

// numos_bounds::power(): a square root of a part on both sides of 0 is taken as real, also where
// it need not be (strict off). Roots that are not real are shown again, as before 2493c3cc.
void rootOfBothSigns() {
    judge({{"x*(x^4+8800000000000*pi*x^2+sqrt(5))", "0", only({0})},
           {"(x-1)*(x^4+8800000000000*pi*x^2+sqrt(5))", "0", only({1})},
           {"sqrt(x^2+3*ln(5)*x+11)*(x^4+8800000000000*pi*x^2+sqrt(5))", "0", none()}});
    // The same in complex mode refutes a true root, and the answer is "no solution, Complete".
    complexCounts({{"sqrt(x-sqrt(2)*10^20)", "i*sqrt(3)", 1}, {"sqrt(x-sqrt(2)*10^18)", "i*sqrt(3)", 1}});
    complexCounts({{"sqrt(x-sqrt(2)*10^17)", "i", 1}});
    // An exact complex value can be a fraction with a complex numerator.
    complexCounts({{"0-37*10^11*x^3-80*10^12*sqrt(2)", "0", 3}, {"0-31*10^28*ln(3)*x^3-1*10^15", "0", 3},
                   {"76*10^(0-2)*sqrt(5)*x^3+13*10^23", "0", 3}});
}

// How many roots are shown with complex values, complete or not.
void complexShown(const std::vector<std::tuple<const char*, const char*, size_t>>& all) {
    for (const auto& [left, right, count] : all) {
        const std::string text = std::string(left) + " = " + right + " with complex values";
        inCopy(text, [&, left = left, right = right, count = count] {
            auto with = context();
            with.domain = SolveDomainPolicy::RealAndComplex;
            const auto r = run(SolveOp{{{ex(left), ex(right)}}, {"x"}}, with);
            const std::string got = text + ": " + shown(r);
            if (g_verbose) std::printf("     %s\n", got.c_str());
            const auto* set = std::get_if<RootSet>(&r.payload);
            check(set && set->groups.size() == count, std::to_string(count) + " roots: " + got);
        });
    }
}

// Roots that were not tested at all, or dropped as "oo" without a proof.
void untestedRoots() {
    complexCounts({{"frac(1,sqrt(x-sqrt(2)*10))", "frac(0-i,2)", 1}});
    complexShown({{"frac(1,sqrt(x-sqrt(2)*10))", "frac(0-i,2)", 1}, {"frac(1,sqrt(x-e*10))", "frac(i,sqrt(3))", 0},
                  {"sqrt(x-pi*10^15)", "i*sqrt(3)", 1}});
    judge({{"sqrt(x-pi*10^15)", "i*sqrt(3)", none()}});
}

// The radicand of these is on the cut of the root, and rounding leaves it on either side.
void rootsOnTheCut() {
    complexShown({{"sqrt(x^3+e*x^2+10^6)", "i*sqrt(3)", 3}, {"sqrt(x^3+e*x+10^7)", "i*sqrt(3)", 3},
                  {"sqrt(x^3+sqrt(2)*x^2+10^7)", "i*2", 3}, {"sqrt(x^4+x+10^4)", "i*2", 4},
                  {"sqrt(x^3+e*x^2+10^6)", "0-i*sqrt(3)", 0}, {"sqrt(x^4+x+10^4)", "0-i*2", 0}});
}

// The same three families with other polynomials still end the program. Each must end with
// an answer or with an error.
void solveStillCrashes() {
    struct Case { const char* left; SolveDomainPolicy domain; };
    const std::vector<Case> cases = {
        {"sqrt(x^3+sqrt(e)*x^2-e*x+sqrt(5))+abs(x^3+sqrt(e)*x^2-e*x+sqrt(5))", SolveDomainPolicy::RealOnly},
        {"sqrt(x^5+sqrt(e)*x^4-sqrt(2)*x+sqrt(pi))+abs(x^5+sqrt(e)*x^4-sqrt(2)*x+sqrt(pi))", SolveDomainPolicy::RealOnly},
        {"(x^2+sqrt(pi)*x+sqrt(2))^(1/4)-(x^2+sqrt(pi)*x+sqrt(2))^(1/3)", SolveDomainPolicy::RealOnly},
        {"x^2+sqrt(pi)", SolveDomainPolicy::RealAndComplex},
        {"x^3+100*sqrt(pi)", SolveDomainPolicy::RealAndComplex}};
    for (const auto& one : cases)
        inCopy(one.left, [&] {
            GiacEngine::instance().solveStructured({one.left, "0"}, "x", one.domain, vpam::AngleMode::RAD);
        });
}

// Each has a root for every degree, so "no roots" is wrong: a refusal is allowed.
void noRootsBesideParameters() {
    for (const char* left : {"x^2-sqrt(2)*sqrt(pi)*x+sqrt(pi+1)",
                             "x^4-sqrt(2)*x^3+sqrt(pi+1)*x-sqrt(2)*sqrt(pi)",
                             "x^5+sqrt(2*pi)*x^4+sqrt(2)*sqrt(pi)"})
        inCopy(left, [&] {
            const auto r = GiacEngine::instance().solveStructured({left, "0"}, "x", SolveDomainPolicy::RealAndComplex,
                                                                  vpam::AngleMode::RAD);
            check(r.setKind != SolutionSetKind::NoSolution, std::string("no roots said of ") + left);
        });
}

// A product of factors is its input. factor() of the first one was 1 before the repair too.
void factorsBesideParameters() {
    const std::string p = "(x-sqrt(ln(2)))*(x^2+sqrt(pi))";
    for (const char* operation : {"factor", "cfactor"})
        inCopy(operation + p, [&] {
            const auto r = GiacEngine::instance().evaluateStructured((operation + ("(" + p + ")")).c_str(), true,
                                                                     vpam::AngleMode::RAD);
            if (r.base.status != MathEngineStatus::Ok) return;
            const auto same = GiacEngine::instance().evaluateStructured(
                ("abs(subst((" + r.base.exactText + ")-(" + p + "),x=3))<10^(-8)").c_str(), true, vpam::AngleMode::RAD);
            check(same.base.exactText == "true" || same.base.exactText == "1",
                  operation + std::string("(") + p + ") = " + r.base.exactText);
        });
}

// The same fault seen elsewhere: a factor lost beside the others, a primitive of 0, and
// residues that are wrong where one constant is written in two ways. Each is zero at x=3.
void transformsBesideParameters() {
    const struct { const char *given, *same; } all[] = {
        {"cfactor((x^2+1)*(x+sqrt(2)*sqrt(pi)))", "(x^2+1)*(x+sqrt(2)*sqrt(pi))"},
        {"diff(int(1/((x-sqrt(ln(2)))*(x^2+sqrt(pi))),x),x)", "1/((x-sqrt(ln(2)))*(x^2+sqrt(pi)))"},
        {"partfrac(1/((x-sqrt(2*pi))*(x+sqrt(2)*sqrt(pi))*(x-sqrt(ln(2)))))",
         "1/((x-sqrt(2*pi))*(x+sqrt(2)*sqrt(pi))*(x-sqrt(ln(2))))"}};
    for (const auto& one : all)
        inCopy(one.given, [&] {
            const auto r = GiacEngine::instance().evaluateStructured(one.given, true, vpam::AngleMode::RAD);
            if (r.base.status != MathEngineStatus::Ok) return;
            const auto same = GiacEngine::instance().evaluateStructured(
                ("abs(subst((" + r.base.exactText + ")-(" + one.same + "),x=3))<10^(-8)").c_str(), true,
                vpam::AngleMode::RAD);
            check(same.base.exactText == "true" || same.base.exactText == "1",
                  std::string(one.given) + " = " + r.base.exactText);
        });
}

// minimal_polynomial() took the first conjugate within 1e-6: factor() and normal() changed
// the sign of a root beside a large multiple of another one.
void nearConjugates() {
    const auto simplified = [](const char* text, const char* wanted) {
        inCopy(text, [&] {
            const auto r = GiacEngine::instance().simplify(text, vpam::AngleMode::RAD);
            check(r.ok() && r.exactText == wanted, std::string(text) + " is " + wanted + ": " + r.exactText + r.diagnostic);
        });
    };
    simplified("factor(x-sqrt(2)*10^7-sqrt(3))", "x-10000000*sqrt(2)-sqrt(3)");
    simplified("normal(x-sqrt(2)*10^7-sqrt(3))", "x-10000000*sqrt(2)-sqrt(3)");
    simplified("normal(x-sqrt(3)*10^12-sqrt(2))", "x-sqrt(2)-1000000000000*sqrt(3)");
    // Two roots of this quadratic are the same double.
    simplified("factor(x^2-(3*sqrt(5)+10^20*sqrt(2))^2)",
               "x^2-600000000000000000000*sqrt(10)-20000000000000000000000000000000000000045");
    const Real root = std::sqrt(std::sqrt(2.0L) * 1e12L + std::sqrt(3.0L));
    judge(Case{"x^2", "sqrt(2)*10^12+sqrt(3)", only({-root, root})}, true);
    judge(Case{"x+sqrt(x-sqrt(2)*10^12)", "sqrt(2)*10^12+3+sqrt(3)", only({std::sqrt(2.0L) * 1e12L + 3})}, true);
    complexCounts({{"x^2", "sqrt(2)*10^12+sqrt(3)", 2}, {"x+sqrt(x-sqrt(2)*10^12)", "sqrt(2)*10^12+3+sqrt(3)", 1}});
}

// A root -10^6-1.4e-12*i of an equation with i is computed without imaginary part.
void rootsBesideTheRealAxis() {
    complexShown({{"x^3+10^6*x^2+i*sqrt(2)", "0", 3}, {"x^3-10^6*x^2+i*sqrt(3)", "0", 3}, {"x^3+10^6*x^2+i*pi", "0", 3}});
}

// Doubles cannot tell -3 from the radicand e*10^15-3-e*10^15: pi and e are taken in whole numbers.
void constantsThatCancel() {
    judge({{"frac(1,sqrt(x-e*10^15))", "frac(i,sqrt(3))", none()},
           {"frac(1,sqrt(x-e*10^15))", "frac(0-i,sqrt(3))", none()},
           {"frac(1,sqrt(x-pi*10^15))", "frac(i,2)", none()}});
    complexShown({{"frac(1,sqrt(x-e*10^15))", "frac(i,sqrt(3))", 0}, {"frac(1,sqrt(x-e*10^15))", "frac(0-i,sqrt(3))", 1},
                  {"sqrt(x-e*10^15)", "0-i*sqrt(3)", 0}, {"sqrt(x-e*10^15)", "i*sqrt(3)", 1},
                  {"frac(1,sqrt(x-pi*10^15))", "frac(i,2)", 0}});
}

// Rounding in an exact equation may cost the word "Complete", never a root in silence.
void roundedRoots() {
    const auto shows = [](const char* left, std::vector<Real> wanted, bool complete) {
        inCopy(left, [&] {
            const auto r = run(SolveOp{{{ex(left), ex("0")}}, {"x"}}, context(Angle::RAD));
            const std::string got = std::string(left) + ": " + shown(r);
            const auto* set = std::get_if<RootSet>(&r.payload);
            if (!set || set->kind != SolutionSetKind::Solutions) return check(false, "there are roots: " + got);
            if (!complete) check(r.completeness == Completeness::Partial, "not proven to be all: " + got);
            check(set->groups.size() == wanted.size(), std::to_string(wanted.size()) + " roots: " + got);
            for (const Real x : wanted)
                check(std::any_of(set->groups.begin(), set->groups.end(), [&](const auto& group) {
                          return std::fabs(number(group.values[0]) - x) <= 1e-8L * std::fabs(x);
                      }), "a root is missing or wrong: " + got);
        });
    };
    const Real root3 = std::sqrt(3.0L), big = std::sqrt(1e20L + 1);
    shows("x^2+sqrt(10^20+1)*x+sqrt(3)", {-big, -root3 / big}, false);
    shows("x^2-sqrt(10^20+1)*x+sqrt(2)", {big, std::sqrt(2.0L) / big}, false);
    shows("x^2+sqrt(10^10+1)*x+sqrt(3)", {-std::sqrt(1e10L + 1), -root3 / std::sqrt(1e10L + 1)}, false);
    shows("(x^2+sqrt(10^20+1)*x+sqrt(3))*(x-5)", {-big, -root3 / big, 5}, false);
    const Real outer = std::sqrt(big), inner = std::sqrt(root3 / big);
    shows("x^4-sqrt(10^20+1)*x^2+sqrt(3)", {-outer, -inner, inner, outer}, false);
    shows("x^6-sqrt(10^20+1)*x^3+sqrt(3)", {std::cbrt(root3 / big), std::cbrt(big)}, false);
    shows("ln(x)^2+sqrt(10^20+1)*ln(x)+sqrt(3)", {std::exp(-root3 / big)}, false);
    // y^3-y+pi/100 = 0 with x = y+a+1: close roots far from 0 are lost in doubles.
    const Real y[] = {-1.015352600435811L, 0.031447024982566L, 0.983905575453245L};
    for (const Real a : {1000.0L, 2000.0L, 10000.0L, 100000.0L}) {
        const std::string n = std::to_string(long(a));
        const std::string text = "(x-" + n + ")*(x-" + n + "-1)*(x-" + n + "-2)+pi/100";
        shows(text.c_str(), {a + 1 + y[0], a + 1 + y[1], a + 1 + y[2]}, true);
    }
}

// The residual needs more than 512 bits here: "no solution" for a true root.
void rootsOfHugeResiduals() {
    complexShown({{"sqrt(x^2+10^(frac(401,2)))", "x+1", 1}, {"sqrt(x^2+10^(frac(311,2)))", "x+1", 1}});
}

// These stay whole and right, whatever is repaired above.
void controls() {
    const Real third = kPi / 3;
    for (const Case& one : std::initializer_list<Case>{
             {"2^x", "8", only({3})}, {"e^x", "0-1", none()}, {"sqrt(x+2)", "x", only({2})},
             {"x^5-x", "1", only({1.16730397826141868L})}, {"tan(x)^2", "3", repeated({{third, kPi}, {-third, kPi}})},
             {"x*ln(x)", "0", only({1})}, {"x+1", "x+2", none()}, {"x", "x", every()}, {"sin(x)^2", "4", none()},
             {"sin(x)", "frac(1,2)", repeated({{30, 360}, {150, 360}}), Angle::DEG},
             {"atan(x)", "45", only({1}), Angle::DEG}, {"acos(x)", "180", only({-1}), Angle::DEG},
             {"e^(2*x+1)", "5", only({(std::log(5.0L) - 1) / 2})}, {"x^2-2*x+1", "0", only({1})}})
        judge(one, true);
}

// ── Required tests of the plan ──────────────────────────────────────────

// S3-T09: every class of the engine as GiacMathEngine gives it out.
void classes() {
    using C = Completeness;
    using S = SolutionSetKind;
    const struct { const char *left, *right; S kind; C completeness; bool roots; } all[] = {
        {"x^2", "2", S::Solutions, C::Complete, true},                 // Finite
        {"x^2", "0-1", S::NoSolution, C::Complete, false},
        {"x", "x", S::AllValues, C::Complete, false},
        {"sin(x)", "frac(1,2)", S::Periodic, C::Complete, false},      // PeriodicComplete
        {"sin(x)", "2", S::NoSolution, C::Complete, false},
        {"tan(x)", "1", S::Periodic, C::Conditional, false},           // with a condition
        {"sin(x^2)", "0", S::Solutions, C::Partial, true},             // Representatives
        {"cos(x)", "x", S::Solutions, C::Partial, true},               // Searched
        {"ln(abs(x-50))", "0-sqrt(abs(x))", S::Solutions, C::Partial, false},   // and nothing found
        {"a*x", "1", S::Solutions, C::Partial, true}};
    for (const auto& one : all) {
        const std::string text = std::string("S3-T09: ") + one.left + " = " + one.right;
        inCopy(text, [&] {
            const auto r = run(SolveOp{{{ex(one.left), ex(one.right)}}, {"x"}});
            const auto* set = std::get_if<RootSet>(&r.payload);
            check(set && set->kind == one.kind && r.completeness == one.completeness &&
                      set->groups.empty() != one.roots &&
                      set->restrictions.empty() == (one.completeness != C::Conditional) &&
                      set->families.empty() == (one.kind != S::Periodic), text + ": " + shown(r));
        });
    }
    inCopy("S3-T09: a line", [] {
        const auto r = run(SolveOp{{{ex("x+y"), ex("1")}, {ex("2*x+2*y"), ex("2")}}, {"x", "y"}});
        const auto* set = std::get_if<RootSet>(&r.payload);
        check(!set || (set->kind == S::Unsupported && r.completeness == C::TextOnly), "S3-T09: a line is a text: " + shown(r));
    });
}

// S3-T10: a root beside a pole, a jump or the end of a logarithm.
void besideBreaks() {
    const Real small = std::exp(-10.0L);
    judge({{"frac(1,x-1)", "1000", only({1.001L})}, {"frac(1,x)", "x", only({-1, 1})},
           {"ln(abs(x-2))", "0-10", only({2 - small, 2 + small})},
           {"frac(1,x-1)", "10^9", only({1 + 1e-9L})}, {"frac(1,x)", "10^12", only({1e-12L})},
           {"frac(1,x)+frac(1,x-1)", "0", only({0.5})},
           {"frac(1,(x-1)^2)", "10^6", only({0.999L, 1.001L})},
           {"frac(abs(x),x)", "1", where([](Real x) { return x > 0; })},
           {"frac(abs(x),x)", "0", none()},                        // it jumps over 0
           {"frac(abs(x),x)+x", "0", none()}, {"frac(abs(x),x)*2+x", "1", none()},
           {"e^(frac(1,x))", "0", none()}, {"e^(frac(1,x))", "2", only({1 / kLn2})},
           {"atan(frac(1,x))", "0", none()}});
    // All values, so nothing in the answer hides behind same().
    for (const auto& [left, right, wanted] : {std::tuple("frac(1,x-1)", "1000", "1001/1000"),
                                              std::tuple("frac(1,x)", "10^12", "1/1000000000000")})
        inCopy(left, [&, left = left, right = right, wanted = wanted] {
            const auto r = run(SolveOp{{{ex(left), ex(right)}}, {"x"}});
            const auto* set = std::get_if<RootSet>(&r.payload);
            check(set && set->groups.size() == 1 && set->groups[0].values[0].exactText == wanted &&
                      r.completeness == Completeness::Complete, std::string("S3-T10: ") + left + ": " + shown(r));
        });
}

// S3-T14: nothing of a refused area stays for the next one.
void integralAfterRefusal() {
    inCopy("S3-T14", [] {
        for (int i = 0; i < 3; ++i) {
            refused(run(IntegralOp{ex("sqrt(x)"), "x", ex("0-1"), ex("1")}), MathErrorCode::InvalidDomain,
                    "S3-T14: sqrt(x) from -1");
            value(run(IntegralOp{ex("x^2"), "x", ex("0"), ex("3")}), "9", "S3-T14: x^2 after it");
        }
        value(run(IntegralOp{ex("sqrt(x)"), "x", ex("0"), ex("1")}), "2/3", "S3-T14: sqrt(x) itself from 0");
    });
}

// S3-T15: families that are damaged on the way from Giac are never given out as all roots,
// and the next answer is whole. The hook is in the periodic solver only.
void damagedOutput() {
    // sin gives two families, so 3 takes one of them away; 5 takes the condition of tan.
    for (unsigned fault = 1; fault <= 13; ++fault) {
        const std::string text = "S3-T15: fault " + std::to_string(fault);
        inCopy(text, [&] {
            const char* const left = fault == 5 ? "tan(x)" : "sin(x)";
            const Real root = fault == 5 ? std::atan(0.5L) : kPi / 6;
            const auto solve = [&] { return run(SolveOp{{{ex(left), ex("frac(1,2)")}}, {"x"}}); };
            GiacEngine::instance().debugPeriodicFault(fault);
            const auto bad = solve();
            GiacEngine::instance().debugPeriodicFault(0);
            if (g_verbose) std::printf("     %s: %s\n", text.c_str(), shown(bad).c_str());
            if (const auto* set = std::get_if<RootSet>(&bad.payload)) {
                check(set->families.empty() && set->kind != SolutionSetKind::NoSolution &&
                          bad.completeness != Completeness::Complete && bad.completeness != Completeness::Conditional,
                      text + " is not whole: " + shown(bad));
                for (const auto& group : set->groups)
                    check(std::fabs((fault == 5 ? std::tan(number(group.values[0])) : std::sin(number(group.values[0]))) - 0.5) < 1e-9,
                          text + ", a wrong root: " + shown(bad));
            } else {
                check(bad.diagnostics.code != MathErrorCode::None, text + " has a reason" + told(bad));
            }
            const auto good = solve();
            const auto* set = std::get_if<RootSet>(&good.payload);
            check(set && set->kind == SolutionSetKind::Periodic && !set->families.empty() &&
                      std::any_of(set->families.begin(), set->families.end(),
                                  [&](const auto& line) { return same(number(line.offsetValue), root); }),
                  text + ", then whole again: " + shown(good));
        });
    }
}

// S3-T16: after every kind of failure the same questions have the same answers.
void afterErrors() {
    const struct { const char* name; MathErrorCode code; Operation operation; AnswerMode mode; } all[] = {
        {"ParseError", MathErrorCode::ParseError, EvaluateOp{ex("2+")}, AnswerMode::Auto},
        {"InvalidDomain", MathErrorCode::InvalidDomain, EvaluateOp{ex("ln(0-1)")}, AnswerMode::Auto},
        {"ResultTooLarge", MathErrorCode::ResultTooLarge, EvaluateOp{ex("10^400000+0.5")}, AnswerMode::Auto},
        {"EngineFailure", MathErrorCode::EngineFailure, SolveOp{{{ex("cos(x)"), ex("x")}}, {"x"}}, AnswerMode::Exact},
        {"a reset", MathErrorCode::None, EvaluateOp{ex("1")}, AnswerMode::Auto}};
    inCopy("S3-T16", [&] {
        const auto answers = [](const std::string& when) {
            value(run(EvaluateOp{ex("2+2")}), "4", "S3-T16: 2+2 " + when);
            const auto r = run(SolveOp{{{ex("x^2"), ex("2")}}, {"x"}});
            const auto* set = std::get_if<RootSet>(&r.payload);
            check(set && set->groups.size() == 2 && r.completeness == Completeness::Complete &&
                      set->groups[0].values[0].exactText == "-sqrt(2)" && set->groups[1].values[0].exactText == "sqrt(2)" &&
                      set->groups[1].values[0].approximateText == "1.41421356237", "S3-T16: x^2 = 2 " + when + ": " + shown(r));
        };
        answers("at first");
        for (int round = 0; round < 2; ++round)
            for (const auto& one : all) {
                if (one.code == MathErrorCode::None) GiacEngine::instance().reset();
                else refused(run(one.operation, context(Angle::RAD, one.mode)), one.code, std::string("S3-T16: ") + one.name);
                answers(std::string("after ") + one.name);
            }
    });
}

// S3-T18: what the solver cannot do is refused, and it says why.
void unsupported() {
    for (const auto& [left, right] : {std::pair("floor(x)", "2"), std::pair("erf(x)", "frac(1,2)")})
        inCopy(left, [left = left, right = right] {
            const auto r = run(SolveOp{{{ex(left), ex(right)}}, {"x"}});
            if (g_verbose) std::printf("     %s = %s: %s\n", left, right, shown(r).c_str());
            check(r.payload.index() == 0 && r.diagnostics.code != MathErrorCode::None && !r.diagnostics.text.empty(),
                  std::string("S3-T18: refused with a reason: ") + left + ": " + shown(r));
        });
}

}  // namespace

namespace {
// QA: an even negative power of an odd root at a zero of its radicand is positive on both
// sides. Its wrong sign was hidden as unsigned infinity at f8c1a053.
// QA, round 3: values beside the point are taken too near to it, or too near to 0 for
// infinity. f8c1a053 and round 2 give the right sign for these.
void limitSignFarOut() {
    const std::pair<const char*, const char*> all[] = {
        {"limit(x^(1/3)*(ln(x)-30),x=+infinity)", "+infinity"},
        {"limit(x-10^5*x^(2/3),x=+infinity)", "+infinity"},
        {"limit(x^(1/3)*(x-10^13),x=+infinity)", "+infinity"},
        {"limit(x^(1/3)-x/10^9,x=+infinity)", "-infinity"},
        {"int((ln(x)-31)*x^(-2/3),x,1,+infinity)", "+infinity"},
        {"limit(surd(x-1,3)^(-2)*(x-1+1/10^13),x=1,-1)", "+infinity"}};
    for (const auto& one : all)
        inCopy(one.first, [&] {
            const auto r = GiacEngine::instance().evaluate(one.first, Angle::RAD);
            // Unsigned infinity is allowed, the other sign is not.
            check(r.exactText == one.second || r.exactText == "oo",
                  std::string(one.first) + " is " + one.second + ": " + r.exactText);
        });
}

// QA, round 3: in complex mode the zeros of the denominator are listed as roots.
void rootsOfTheDenominator() {
    const std::pair<const char*, size_t> all[] = {
        {"(x^2-3/pi)*(x+e^10)/sqrt(x^2-3/pi)", 1}, {"(x^2-2*e^3)*(x-7)/sqrt(x^2-2*e^3)", 1},
        {"(x^3+3*e^30)*(x+2*sqrt(2))/sqrt(x^3+3*e^30)", 1}};
    for (const auto& one : all)
        inCopy(one.first, [&] {
            const auto domain = std::string(one.first).find("x^3") != std::string::npos
                                    ? numos::SolveDomainPolicy::RealOnly
                                    : numos::SolveDomainPolicy::RealAndComplex;
            numos::SolveEquation equation{one.first, "0"};
            const auto r = GiacEngine::instance().solveStructured(
                equation, "x", domain, Angle::RAD);
            size_t roots = 0;
            std::string shown;
            for (const auto& group : r.groups)
                for (const auto& value : group.values) {
                    ++roots;
                    shown += value.exactText + "; ";
                }
            check(roots == one.second, std::string(one.first) + " has one root: " + shown);
        });
}

// QA, round 4: in degrees these limits are 0 on f8c1a053 and end in "only in radian mode" now,
// because surd(0,-3) is no longer 0.
void degreeLimitsOverAnOddRoot() {
    const char* texts[] = {"limit(sin(x)/surd(x,3),x=0)", "limit(sin(x)/x^(1/3),x=0)",
                           "limit((1-cos(x))/surd(x,3),x=0)", "limit(x*sin(x)/surd(x^2,3),x=0)"};
    for (const char* text : texts)
        inCopy(text, [text] {
            const auto r = GiacEngine::instance().evaluate(text, Angle::DEG);
            check(r.exactText == "0", std::string(text) + " is 0 in degrees: " + r.exactText + " " + r.diagnostic);
        });
}

void limitSignBesideAPole() {
    const char* texts[] = {"limit((x*(x-1/10^4))^(-2/3)*x^(1/5),x=1/10^4)",
                           "limit((x*(x-1/10^4))^(-2/3)/x^(4/5),x=1/10^4)",
                           "limit((x*(x+1/10^4))^(-1/3)/x^(1/5),x=-1/10^4,1)",
                           "limit(((x-1/10^8)*(x+1))^(-2/3)/surd(x,3),x=1/10^8)",
                           "limit((x*(x-10^4))^(-2/3)*x^(1/5),x=10^4)"};
    for (const char* text : texts)
        inCopy(text, [text] {
            const auto r = GiacEngine::instance().evaluate(text, Angle::RAD);
            check(r.exactText != "-infinity", std::string(text) + " is positive: " + r.exactText);
        });
}
}  // namespace

namespace {
// QA: wrong already on f8c1a053, 1.46012759277. x -> 1/x turns x^(3/2)/(1+x^4) into
// sqrt(x)/(1+x^4), so the area is that under sqrt(abs(x))/(1+x^4), pi/(2*sin(3*pi/8)).
void areaOfHighPowerOfAbs() {
    const char* text = "int(abs(x)^(3/2)/(1+x^4),x,-infinity,infinity)";
    inCopy(text, [text] {
        const auto r = GiacEngine::instance().evaluateStructured(text, true, Angle::RAD);
        const std::string& number = r.base.approximateText.empty() ? r.base.exactText : r.base.approximateText;
        char* rest = nullptr;
        const double got = std::strtod(number.c_str(), &rest);
        check(r.base.ok() && !number.empty() && *rest == '\0' && std::fabs(got - 1.7002176923707) < 1e-8,
              std::string(text) + ": " + r.base.exactText + " | " + r.base.approximateText);
    });
}
// An odd root over another root: the limit had no end. The function has no value on that side, so
// an error is the answer. The others have a root inside a root and must stay.
void limitOfNestedRootsEnds() {
    for (const char* text : {"limit(1/surd(surd(x,2)/surd(x+4,3),3),x,0,-1)",
                             "limit(1/surd(surd(surd(-25*x,2),3)/surd(x^3,2),3),x=0)",
                             "limit(1/surd(surd(x,2)/surd(ln(abs(x+4)),3),3),x,0,-1)"})
        inCopy(text, [text] {
            const auto r = GiacEngine::instance().evaluateStructured(text, true, Angle::RAD);
            check(!r.base.ok(), std::string(text) + ": " + r.base.exactText);
        });
    for (const auto& [text, wanted] : std::vector<std::pair<const char*, const char*>>{
             {"limit(surd(surd(x,3),3),x=-512)", "-2"},
             {"limit(surd(x^2+surd(x,3),3),x=8)-surd(66,3)", "0"},
             {"limit(surd(surd(x,3)+10,3),x=-8,1)", "2"},
             {"limit(surd(surd(x,3),3)/surd(x,9),x=0)", "1"},
             {"limit(surd(sqrt(x),3),x=0,1)", "0"}})
        inCopy(text, [text = text, wanted = wanted] {
            const auto r = GiacEngine::instance().evaluateStructured(text, true, Angle::RAD);
            check(r.base.ok() && r.base.exactText == wanted, std::string(text) + ": " + r.base.exactText);
        });
}
// The same irrational coefficient on both sides is 0 exactly: the equation is not refused.
void sameCoefficientOnBothSides() {
    for (const Case& one : std::vector<Case>{
             {"x^2+pi", "3*x+pi", only({0, 3})},
             {"x^2+sqrt(2)", "3*x+sqrt(2)", only({0, 3})},
             {"pi*x+1", "pi*x+2", none()},
             {"x^2+2*x+pi", "x^2+5*x+pi", only({0})},
             {"pi*x^2+x", "pi*x^2+3", only({3})},
             {"x*(x+pi)", "pi*x+4", only({-2, 2})},
             {"x*sqrt(2)/3+x^2", "sqrt(2)/3*x", only({0})},   // written in two ways
             {"(x^2-7)*(x+sqrt(3)^2)/(x^2-7)", "0", only({-3})},
             {"(x^2-7)*(x-sqrt(2)^2)/(x^2-7)", "0", only({2})},
             {"(x^2+1)*(x-sqrt(5)^2)", "0", only({5})}})
        judge(one, true);
    // The coefficient of x is 0, and Giac divides by it.
    judge({{"x*4*atan(1)", "pi*x+1", none()},
           {"x*4*atan(1)", "pi*x+2", none()},
           {"4*atan(1)*x^2+x", "pi*x^2+3", only({3})}});
    // QA: with complex values normal() of the same coefficient on both sides ends in SIGFPE.
    const std::string crash = "x^2+sqrt(sin(pi/5)+sqrt(cos(pi/7))) = 3*x+sqrt(sin(pi/5)+sqrt(cos(pi/7)))";
    inCopy(crash + " with complex values", [&] {
        auto with = context();
        with.domain = SolveDomainPolicy::RealAndComplex;
        const auto r = run(SolveOp{{{ex("x^2+sqrt(sin(pi/5)+sqrt(cos(pi/7)))"),
                                     ex("3*x+sqrt(sin(pi/5)+sqrt(cos(pi/7)))")}}, {"x"}}, with);
        const auto* set = std::get_if<RootSet>(&r.payload);
        check(set && (set->kind == SolutionSetKind::Unsupported ||
                      (set->kind == SolutionSetKind::Solutions && set->groups.size() == 2)), crash + ": " + shown(r));
    });
    // The same nested roots as a coefficient, or written in two ways. With real values Giac
    // divided -2^31 by -1 here. Written alike they are answered, else maybe refused.
    const char* const root = "sqrt(sin(pi/5)+sqrt(cos(pi/7)))";
    const char* const turned = "sqrt(sqrt(cos(pi/7))+sin(pi/5))";
    for (const bool alike : {true, false})
        for (const auto& [left, right] : std::vector<std::pair<std::string, std::string>>{
                 {std::string("x^2+") + root, std::string("3*x+") + (alike ? root : turned)},
                 {std::string(root) + "*x+x^2", std::string(alike ? root : turned) + "*x+4"}})
            for (const auto domain : {SolveDomainPolicy::RealOnly, SolveDomainPolicy::RealAndComplex}) {
                const std::string text = left + " = " + right +
                                         (domain == SolveDomainPolicy::RealOnly ? "" : " with complex values");
                inCopy(text, [&] {
                    alarm(30);   // 3 s on a desktop with real values
                    auto with = context();
                    with.domain = domain;
                    const auto r = run(SolveOp{{{ex(left.c_str()), ex(right.c_str())}}, {"x"}}, with);
                    const auto* set = std::get_if<RootSet>(&r.payload);
                    const bool refused = !set || set->kind == SolutionSetKind::Unsupported;
                    const bool answered = set && set->kind == SolutionSetKind::Solutions && set->groups.size() == 2;
                    check(answered || (!alike && refused), text + ": " + shown(r));
                });
            }
}

// A stored value of the unknown is not put into the coefficients that are compared.
void storedValueOfTheUnknown() {
    for (const char* right : {"2*x*ln(2)+1", "x*ln(4)+1"})
        inCopy(right, [right] {
            auto& giac = GiacEngine::instance();
            giac.assign("x", "5", Angle::RAD);
            const auto r = giac.solveStructured(SolveEquation{"x*ln(4)+1", right}, "x",
                                                SolveDomainPolicy::RealOnly, Angle::RAD);
            const bool complete = r.coverage == SolveCoverage::Finite &&
                                  (r.setKind == SolutionSetKind::Solutions || r.setKind == SolutionSetKind::NoSolution);
            check(!complete, std::string("x*ln(4)+1 = ") + right + " with a stored x: " + r.rawExactText);
        });
}

// The claims taken back are taken back with complex values too.
void claimsWithComplexValues() {
    for (const auto& [left, right] : std::vector<std::pair<const char*, const char*>>{
             {"x+ln(6)", "x+ln(2)+ln(3)"}, {"x^0", "1"}, {"frac(x,frac(1,x))", "0"}, {"x^5+x", "10^309"},
             {"(0-1)^x", "1"}, {"x^3+x^2", "10^(0-26)"}})
        inCopy(left, [left = left, right = right] {
            auto with = context();
            with.domain = SolveDomainPolicy::RealAndComplex;
            const auto r = run(SolveOp{{{ex(left), ex(right)}}, {"x"}}, with);
            const auto* set = std::get_if<RootSet>(&r.payload);
            const std::string got = std::string(left) + " = " + right + " with complex values: " + shown(r);
            if (!set || set->kind == SolutionSetKind::Unsupported) return check(true, got);
            const bool complete = r.completeness == Completeness::Complete;
            const bool none = std::string(left) == "frac(x,frac(1,x))";
            check(none ? set->groups.empty() : set->kind == SolutionSetKind::Solutions && !complete, got);
        });
}
// The factorization over these two roots ran out of memory, and the formula was not tried.
void quadraticOverTwoRoots() {
    for (const auto& [left, one, other] : std::vector<std::tuple<const char*, Real, Real>>{
             {"x^2+sqrt(101)*x+sqrt(3)", (-std::sqrt(101.0L) - std::sqrt(101.0L - 4 * std::sqrt(3.0L))) / 2,
              (-std::sqrt(101.0L) + std::sqrt(101.0L - 4 * std::sqrt(3.0L))) / 2}})
        inCopy(left, [left = left, one = one, other = other] {
            auto with = context();
            with.domain = SolveDomainPolicy::RealAndComplex;
            const auto r = run(SolveOp{{{ex(left), ex("0")}}, {"x"}}, with);
            const auto* set = std::get_if<RootSet>(&r.payload);
            const std::string got = std::string(left) + ": " + shown(r);
            std::vector<Real> found;
            if (set)
                for (const auto& group : set->groups) found.push_back(number(group.values[0]));
            std::sort(found.begin(), found.end());
            check(found.size() == 2 && same(found[0], one) && same(found[1], other), got);
        });
}
// Three real roots far from 0: the shifted polynomial must not end as a complete answer
// that lacks them.
void rootsOfAShiftedPolynomial() {
    for (const char* text : {"(x-10000000000)*(x-10000000002)*(x-10000000100)+pi/100",
                             "(x-10000000007)*(x-10000000008)*(x-10000000107)+pi",
                             "(x-1000000000007)*(x-1000000000009)*(x-1000000000012)+pi/7"})
        inCopy(text, [text] {
            const auto r = GiacEngine::instance().solveStructured(SolveEquation{text, "0"}, "x",
                                                                  SolveDomainPolicy::RealOnly, Angle::RAD);
            check(r.coverage != SolveCoverage::Finite || r.groups.size() == 3,
                  std::string(text) + ": complete with " + std::to_string(r.groups.size()) + " of 3 roots");
        });
}
// The same class without a shift: two roots, or a small one beside a huge one, were lost.
void rootsLostBesideHugeRoots() {
    for (const char* text : {"x^2-(sqrt(10^20+1)-10^10)", "x^2+sqrt(10^30+3)*x+pi"})
        inCopy(text, [text] {
            const auto r = GiacEngine::instance().solveStructured(SolveEquation{text, "0"}, "x",
                                                                  SolveDomainPolicy::RealOnly, Angle::RAD);
            const bool claimsAll = r.setKind == SolutionSetKind::NoSolution ||
                                   (r.setKind == SolutionSetKind::Solutions && r.coverage == SolveCoverage::Finite);
            check(!claimsAll || r.groups.size() == 2, std::string(text) + ": " + r.rawExactText);
        });
}
}  // namespace

int main(int argc, char** argv) {
    g_verbose = argc > 1 && !std::strcmp(argv[1], "-v");
    const auto start = std::chrono::steady_clock::now();
    // Giac is made once, here, and every copy has it. Without the service: no thread.
    setAngleMode(Angle::DEG);   // the other one: an engine that reads it is found out
    check(static_cast<IMathEngine&>(g_giac).evaluate(EvaluateOp{ex("1+1")}, context()).status == MathStatus::Success,
          "Giac starts");

    group("a root far from 0, the unknown in one place", farRoots);
    group("large numbers in polynomials and roots", largeAlgebraic);
    group("a root lost beside another one", lostBesideAnother);
    group("f^g = 1 with f = -1", powersOfOne);
    group("a constant that is 0 and does not look so", hiddenZeros);
    group("a factor of the unknown that is 0 and does not look so", hiddenZeroFactors);
    group("a discriminant that is 0 and does not look so", hiddenDoubleRoots);
    group("a small number in a polynomial taken for 0", nearlyDouble);
    group("roots shown with wrong digits", wrongDigits);
    group("a denominator inside another part", innerDenominators);
    group("numbers that only look like roots", onlyLikeRoots);
    group("an equation that is true only where it is defined", trueOnlyInPart);
    group("steep tangents in degrees", steepTangents);
    group("values that are never reached", neverReached);
    group("families of roots", families);
    group("other equations and systems", moreEquations);
    group("principal values of complex numbers", principalValues);
    group("roots far from 0, and numbers there that are none", farAndNone);
    group("rounding of an inner part taken for a root", innerRounding);
    group("two real roots of a polynomial that has none, far from 0", nearlyDoubleFar);
    group("complex roots lost beside pi, sqrt(2) or ln(2)", complexBesideConstants);
    group("complex roots of an equation with two terms", complexTwoTerms);
    group("two roots joined because they are near", rootsJoined);
    group("a root beside the end of a domain", besideDomainEnd);
    group("a root dropped because it is taken for more exact than it is", sharpenedTooFar);
    group("a root dropped because an odd root of a part near 0 is unknown", oddRootOfNearZero);
    group("a root with pi and large numbers inside, checked without an end", checkWithoutEnd);
    group("fixed limits that are left", fixedLimits);
    group("a proven root dropped where its power is over the largest double", droppedByOverflow);
    group("equal parts that simplify() leaves apart", partsLeftApart);
    group("simplify() without an end beside sines of parts of pi", simplifyWithoutEnd);
    group("sqrt(1+sin(t)) in degrees", halfAngleInDegrees);
    group("real roots proven in whole numbers", provenRoots);
    group("a square root of a part of both signs taken as real", rootOfBothSigns);
    group("a root with pi inside taken or dropped without a test", untestedRoots);
    group("roots whose radicand is on the cut of the root", rootsOnTheCut);
    group("solve ends the program", solveStillCrashes);
    group("\"no roots\" beside parameters", noRootsBesideParameters);
    group("a factorization that is not the input", factorsBesideParameters);
    group("transforms beside parameters", transformsBesideParameters);
    group("im(ln(x)) in degrees", argumentOfLogInDegrees);
    group("simplify() has no undef for a defined input", simplifyKeepsDefinedInput);
    group("a logarithm of a series that cancels to nothing", logOfEmptySeries);
    group("a failed expansion taken for a value", failedExpansion);
    group("conjugates near each other in factor() and normal()", nearConjugates);
    group("a root beside the real axis", rootsBesideTheRealAxis);
    group("pi and e that cancel in a radicand", constantsThatCancel);
    group("a true root dropped for a huge residual", rootsOfHugeResiduals);
    group("roots lost in rounding of an exact equation", roundedRoots);
    group("equations with the same coefficient on both sides", sameCoefficientOnBothSides);
    group("an identity solved while the unknown has a value", storedValueOfTheUnknown);
    group("claims taken back with complex values", claimsWithComplexValues);
    group("a quadratic over two roots in complex mode", quadraticOverTwoRoots);
    group("a complete answer without the roots of a shifted polynomial", rootsOfAShiftedPolynomial);
    group("roots lost beside huge roots", rootsLostBesideHugeRoots);
    group("controls", controls);
    group("S3-T09 classes of completeness", classes);
    group("odd roots of negative numbers", oddRoots);
    group("S3-T10 roots beside a break", besideBreaks);
    group("S3-T14 an integral after a refused one", integralAfterRefusal);
    group("S3-T15 damaged output of Giac", damagedOutput);
    group("S3-T16 the same answers after an error", afterErrors);
    group("S3-T18 unsupported operations", unsupported);
    group("sign of an infinite limit beside a zero of a radicand", limitSignBesideAPole);
    group("wrong sign of an infinite limit, far out or very near", limitSignFarOut);
    group("zeros of a denominator listed as roots", rootsOfTheDenominator);
    group("limits in degrees over an odd root", degreeLimitsOverAnOddRoot);
    group("a wrong area under a high power of abs()", areaOfHighPowerOfAbs);
    group("a limit over nested odd roots without an end", limitOfNestedRootsEnds);

    std::printf("%d checks, %d failed, %.1f s\n", g_counts->checks, g_counts->failed,
                std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
    std::fflush(stdout);
    std::_Exit(g_counts->failed ? 1 : 0);
}
