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
 * MathApi.cpp: copying an expression into a request, and the rules of the
 * contract as code. No engine is called here.
 */

#include "MathApi.h"
#include "MathNames.h"
#include "../VariableManager.h"
#include "../tutor/RetainedBytes.h"

#include <algorithm>
#include <cerrno>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <new>
#include <numeric>
#include <optional>
#include <type_traits>
#include <utility>

namespace numos::api {
namespace {

// A request and its result travel through the queues by move, and a request
// can be repeated, so both are plain owning values.
static_assert(std::is_nothrow_move_constructible_v<EvaluationRequest>);
static_assert(std::is_copy_constructible_v<EvaluationRequest>);
static_assert(std::is_nothrow_move_constructible_v<MathResult>);
static_assert(std::is_nothrow_move_assignable_v<MathResult>);
static_assert(std::is_copy_constructible_v<MathResult>);

// Nobody can edit the expression or the variables of a request.
static_assert(std::is_same_v<decltype(*std::declval<MathExpression&>()), const vpam::MathNode&>);
static_assert(!std::is_constructible_v<MathExpression, std::shared_ptr<const vpam::MathNode>>);
static_assert(std::is_same_v<decltype(EvaluationContext::variables), VariableSnapshot>);
static_assert(std::is_const_v<quantity::Owned::element_type>);

// A tree of results owns its children by value: a move is cheap, a copy is deep.
static_assert(std::is_nothrow_move_constructible_v<EngineResultNode>);
static_assert(std::is_nothrow_move_constructible_v<StructuredSolutionGroup>);
static_assert(std::is_nothrow_move_constructible_v<StructuredPeriodicFamily>);

// Applications see only the service.
static_assert(std::is_abstract_v<IMathService>);

// The tree keeps Unsupported last: diagnostics are sized by it.
static_assert(static_cast<unsigned>(EngineNodeKind::Unsupported) == 31);

// An enum can hold a number that has no name, by a cast or from damaged memory. Each
// value is listed: the compiler warns here when a new one is added.
bool known(vpam::AngleMode v) {
    switch (v) { case vpam::AngleMode::DEG: case vpam::AngleMode::RAD: return true; }
    return false;
}
bool known(SolveDomainPolicy v) {
    switch (v) { case SolveDomainPolicy::RealOnly: case SolveDomainPolicy::RealAndComplex: return true; }
    return false;
}
bool known(AnswerMode v) {
    switch (v) { case AnswerMode::Auto: case AnswerMode::Exact: case AnswerMode::Approximate: return true; }
    return false;
}
bool known(AlgebraTransform v) {
    using T = AlgebraTransform;
    switch (v) { case T::Simplify: case T::Expand: case T::Factor: return true; }
    return false;
}
bool known(EquationSide v) {
    switch (v) { case EquationSide::Left: case EquationSide::Right: return true; }
    return false;
}
bool known(Completeness v) {
    using C = Completeness;
    switch (v) {
        case C::Complete: case C::Unevaluated: case C::Conditional: case C::Partial: case C::TextOnly:
            return true;
    }
    return false;
}
bool known(quantity::Value::Role v) {
    using R = quantity::Value::Role;
    switch (v) { case R::Linear: case R::TemperaturePoint: case R::TemperatureDifference: return true; }
    return false;
}
bool known(quantity::Value::Provenance v) {
    using P = quantity::Value::Provenance;
    switch (v) { case P::Exact: case P::Measured: case P::DerivedUncertain: return true; }
    return false;
}
// The long ones only have a last value.
bool known(MathErrorCode v) { return v <= MathErrorCode::InternalFailure; }
bool known(EngineFallbackReason v) { return v <= EngineFallbackReason::RenderedSizeLimit; }
bool known(quantity::Error v) { return v <= quantity::Error::SourceExhausted; }

// Counts as the engine serializer does: operators are free, and rows add
// frames but no nesting. Stops at the first limit, so its own stack is bounded.
struct TreeSize {
    const EvaluationLimits& limits;
    uint32_t nodes = 0;      // counted against the limit
    uint32_t operators = 0;

    bool fits(const vpam::MathNode& node, unsigned depth = 0, unsigned frames = 0) {
        if (node.type() == vpam::NodeType::Operator) {
            // One operand can hide any number of signs.
            return ++operators <= 2u * limits.inputNodes;
        }
        if (++nodes > limits.inputNodes) return false;
        if (node.type() != vpam::NodeType::Row && ++depth > limits.inputDepth) return false;
        if (++frames > 2u * limits.inputDepth + 2u) return false;
        for (int i = 0; i < node.childCount(); ++i) {
            const auto* child = node.child(i);
            if (child && !fits(*child, depth, frames)) return false;
        }
        return true;
    }
};

// cloneNode() can lose or replace a node only by a mistake in it. The content of
// each node type is compared in api_test.
bool sameShape(const vpam::MathNode& a, const vpam::MathNode& b) {
    if (a.type() != b.type() || a.childCount() != b.childCount()) return false;
    for (int i = 0; i < a.childCount(); ++i) {
        const auto *one = a.child(i), *other = b.child(i);
        if (!one != !other || (one && !sameShape(*one, *other))) return false;
    }
    return true;
}

bool filled(const EvaluationLimits& l) {
    return l.inputBytes && l.inputNodes && l.inputDepth && l.resultNodes &&
           l.resultDepth && l.samplePoints && l.timeMs && l.resultBytes && l.engineBytes;
}

// Calculated, not assumed: at most 65535 points, usually 320.
bool distinct(const SampleRange& range) {
    if (!std::isfinite(range.to - range.from)) return false;
    double previous = range.from;
    for (uint32_t i = 1; i < range.points; ++i) {
        const double x = sampleAt(range, uint16_t(i));
        if (!(x > previous)) return false;
        previous = x;
    }
    return true;
}

bool filled(const SampleRange& range) {
    return std::isfinite(range.from) && std::isfinite(range.to) &&
           range.from < range.to && range.points >= 2 && distinct(range);
}

// The variables that hold a value. x, y and z are free symbols.
bool storedName(char name) {
    return (name >= 'A' && name <= 'F') || name == 'M' || name == vpam::VAR_ANS ||
           name == vpam::VAR_PREANS;
}
// What an operation can solve for, differentiate by or draw along: a stored variable
// is replaced by its value.
bool freeName(const std::string& name) {
    return unknownName(name) && !(name.size() == 1 && storedName(name[0]));
}

struct Valid {
    bool operator()(const EvaluateOp& op) const { return bool(op.expression); }
    bool operator()(const TransformOp& op) const { return bool(op.expression) && known(op.transform); }
    bool operator()(const SolveOp& op) const {
        if (op.unknowns.empty()) return false;
        // Too many equations are judged by their number, in Fits.
        if (op.equations.size() < op.unknowns.size()) return false;
        for (const auto& equation : op.equations)
            if (!equation.first || !equation.second) return false;
        for (auto it = op.unknowns.begin(); it != op.unknowns.end(); ++it)
            if (!freeName(*it) || std::find(op.unknowns.begin(), it, *it) != it) return false;
        return true;
    }
    bool operator()(const DerivativeOp& op) const {
        return bool(op.expression) && freeName(op.variable);
    }
    bool operator()(const IntegralOp& op) const {
        return bool(op.expression) && freeName(op.variable) && bool(op.lower) == bool(op.upper);
    }
    bool operator()(const SampleOp& op) const {
        return bool(op.expression) && freeName(op.variable) && filled(op.range) &&
               std::isfinite(op.tolerance) && op.tolerance >= 0.0 &&
               (op.secondVariable.empty() ||
                (freeName(op.secondVariable) && op.secondVariable != op.variable &&
                 filled(op.secondRange) && op.tolerance == 0.0));
    }
};

// The rules of a value with a unit that can be seen without an engine.
bool sound(const quantity::Value& value) {
    if (value.coefficient.empty() || !known(value.role) || !known(value.provenance)) return false;
    bool kelvin = true;   // to the first power, and nothing else
    for (size_t i = 0; i < value.dimension.powers.size(); ++i) {
        const int power = value.dimension.powers[i];
        if (power < -quantity::kExponentLimit || power > quantity::kExponentLimit) return false;
        kelvin = kelvin && power == (i == 4 ? 1 : 0);
    }
    if (kelvin != (value.role != quantity::Value::Role::Linear)) return false;
    if (value.meaning != units::UnitId{} && !units::definition(value.meaning)) return false;
    if (!value.uncertainty) return true;
    const auto& uncertainty = *value.uncertainty;
    if (value.provenance == quantity::Value::Provenance::Exact || !uncertainty.count ||
        uncertainty.count > scientific::kMaximumSources)
        return false;
    scientific::SourceId previous = 0;
    for (unsigned i = 0; i < uncertainty.count; ++i) {
        const auto& part = uncertainty.contributions[i];
        if (part.source <= previous || !std::isfinite(part.coefficient) || part.coefficient == 0.0)
            return false;
        previous = part.source;
    }
    return true;
}

// Skips decimal digits from `at`; false if there is none.
bool digits(const std::string& text, size_t& at) {
    const size_t from = at;
    while (at < text.size() && text[at] >= '0' && text[at] <= '9') ++at;
    return at > from;
}
// Each integer has one spelling: no -0 and no 007, so "0" is the only zero.
bool integerText(const std::string& text) {
    if (text.empty()) return false;
    const size_t first = text[0] == '-' ? 1 : 0;
    size_t at = first;
    return digits(text, at) && at == text.size() && (text[first] != '0' || text == "0");
}
// -12 or -12/7, as the engine writes a rational number.
struct Fraction {
    std::string up, down = "1";

    static std::optional<Fraction> read(const std::string& text) {
        const size_t bar = text.find('/');
        Fraction out;
        out.up = text.substr(0, bar);
        if (bar != std::string::npos) out.down = text.substr(bar + 1);
        if (!integerText(out.up) || !integerText(out.down) || out.down[0] == '-' || out.down == "0")
            return std::nullopt;
        return out;
    }
    // Not finite: no double can hold it, or its parts are too long to tell here.
    double number() const { return std::strtod(up.c_str(), nullptr) / std::strtod(down.c_str(), nullptr); }
};
bool whole(const std::string& text, int64_t& out) {
    errno = 0;
    out = std::strtoll(text.c_str(), nullptr, 10);
    return errno == 0;
}
// Divides both by what they have in common; the second one is positive.
void reduce(int64_t& a, int64_t& b) {
    const int64_t common = std::gcd(a % b, b);
    a /= common;
    b /= common;
}
bool equal(const vpam::ExactVal& scalar, const Fraction& text) {
    int64_t up = 0, down = 0;
    if (!whole(text.up, up) || !whole(text.down, down)) return false;
    int64_t a = scalar.num, outer = scalar.outer, b = scalar.den, product = 0;
    reduce(up, down);
    reduce(a, b);
    reduce(outer, b);
    return !__builtin_mul_overflow(a, outer, &product) && product == up && b == down;
}
// Does the scalar repeat the text? A fraction is compared here. Other texts can only
// be compared by an engine, but a rational scalar never stands beside one.
bool repeats(const VariableValue& value) {
    const auto& scalar = value.scalar;
    if (value.quantity) return !scalar.ok;
    const auto fraction = Fraction::read(value.exactText);
    if (!scalar.ok) return !fraction || !std::isfinite(fraction->number());
    if (!scalar.approximate) return fraction ? scalar.isRational() && equal(scalar, *fraction)
                                             : !scalar.isRational();
    if (!fraction) return true;
    const double number = fraction->number();   // three roundings at most
    return std::fabs(scalar.approxVal - number) <= 2 * DBL_EPSILON * std::fabs(number);
}

bool valid(const VariableSnapshot& snapshot) {
    const auto& values = snapshot.values;
    for (auto it = values.begin(); it != values.end(); ++it) {
        if (!storedName(it->name) || (it->exactText.empty() && !it->quantity)) return false;
        if (it->quantity && !sound(*it->quantity)) return false;
        const auto& scalar = it->scalar;
        if (scalar.ok ? it->scalarIsExact == scalar.approximate : it->scalarIsExact) return false;
        if (scalar.ok && !(scalar.approximate ? std::isfinite(scalar.approxVal)
                                              : scalar.den > 0 && scalar.inner > 0))
            return false;
        if (!repeats(*it)) return false;
        if (std::any_of(values.begin(), it,
                        [&](const VariableValue& other) { return other.name == it->name; }))
            return false;
    }
    return true;
}

// Every expression of the operation.
struct Fits {
    const EvaluationLimits& limits;

    bool one(const MathExpression& e) const { return !e || TreeSize{limits}.fits(*e); }
    bool operator()(const EvaluateOp& op) const { return one(op.expression); }
    bool operator()(const TransformOp& op) const { return one(op.expression); }
    bool operator()(const SolveOp& op) const {
        return op.equations.size() <= limits::kMaxSolveEquations &&
               std::all_of(op.equations.begin(), op.equations.end(), [this](const auto& e) {
            return one(e.first) && one(e.second);
        });
    }
    bool operator()(const DerivativeOp& op) const { return one(op.expression) && one(op.at); }
    bool operator()(const IntegralOp& op) const {
        return one(op.expression) && one(op.lower) && one(op.upper);
    }
    bool operator()(const SampleOp& op) const { return one(op.expression); }
};

bool pointsFit(const Operation& operation, const EvaluationLimits& limits) {
    const auto* op = std::get_if<SampleOp>(&operation);
    if (!op) return true;
    const bool curve = op->secondVariable.empty();
    const uint64_t values = uint64_t(op->range.points) * (curve ? 1 : op->secondRange.points);
    const uint64_t bytes = values * 8 * (curve ? 2 : 1);   // x and y, or G
    return values <= limits.samplePoints && bytes <= limits.resultBytes;
}

// A value or NaN; an infinity is not a point.
bool points(const std::vector<double>& values) {
    return std::none_of(values.begin(), values.end(), [](double v) { return std::isinf(v); });
}

// Takes the content of a result from what is left of the budget. Subtracting
// cannot overflow, and it stops as soon as nothing is left.
struct Budget {
    uint64_t left;

    bool take(uint64_t count, uint64_t each = 1) {
        if (count > left / each) return false;
        left -= count * each;
        return true;
    }
    template <class... Texts> bool element(const Texts&... texts) {
        return take(kElementBytes) && (take(texts.size()) && ...);
    }
    bool tree(const EngineResultNode& node, unsigned depth = 0) {
        if (depth > kDeepestTree || !element(node.text)) return false;
        return std::all_of(node.children.begin(), node.children.end(),
                           [&](const EngineResultNode& child) { return tree(child, depth + 1); });
    }
    bool value(const std::optional<MathValue>& value) {
        if (!value) return true;
        if (!tree(value->tree)) return false;
        const auto& quantity = value->quantity;
        return !quantity || (element(quantity->coefficient) &&
                             (!quantity->uncertainty ||
                              take(quantity->uncertainty->count, kElementBytes)));
    }

    bool operator()(std::monostate) { return true; }
    bool operator()(const Values& values) {
        for (const auto& item : values.items)
            if (!element(item.exactText, item.approximateText) || !value(item.exact) ||
                !value(item.approximate))
                return false;
        return true;
    }
    bool operator()(const RootSet& set) {
        if (!take(set.exactText.size())) return false;
        for (const auto& group : set.groups) {
            if (!element()) return false;
            for (const auto& root : group.values)
                if (!element(root.variable, root.exactText, root.approximateText) ||
                    !tree(root.exactValue))
                    return false;
        }
        for (const auto& family : set.families)
            if (!element(family.variable, family.lhs, family.offset, family.period) ||
                !tree(family.offsetValue) || !tree(family.periodValue))
                return false;
        for (const auto& condition : set.restrictions)
            if (!element(condition.exactText) || !tree(condition.expression)) return false;
        for (const auto& binding : set.bindings)
            if (!element(binding.name, binding.value)) return false;
        return !set.steps || tutor::retainedBytes(*set.steps) <= tutor::Limits::retainedBytes;
    }
    bool operator()(const Samples& samples) {
        return take(samples.x.size(), 8) && take(samples.y.size(), 8) &&
               take(samples.breaks.size(), 4);
    }
    bool operator()(const SampleGrid& grid) { return take(grid.values.size(), 8); }
};

bool condition(const EngineResultNode& node) {
    return node.kind == EngineNodeKind::Relation || node.kind == EngineNodeKind::Logic ||
           node.kind == EngineNodeKind::Boolean || node.kind == EngineNodeKind::Equation;
}
bool infinite(const EngineResultNode& node) {
    return node.kind == EngineNodeKind::PlusInfinity || node.kind == EngineNodeKind::MinusInfinity ||
           node.kind == EngineNodeKind::UnsignedInfinity;
}

// -12, 0.5, 1.5e-30: no plus in front and a digit on both sides of the point.
bool decimalText(const std::string& text) {
    if (text.empty()) return false;
    size_t at = text[0] == '-' ? 1 : 0;
    if (!digits(text, at)) return false;
    if (at < text.size() && text[at] == '.' && !digits(text, ++at)) return false;
    if (at < text.size() && (text[at] == 'e' || text[at] == 'E')) {
        ++at;
        if (at < text.size() && (text[at] == '+' || text[at] == '-')) ++at;
        if (!digits(text, at)) return false;
    }
    return at == text.size() && std::isfinite(std::strtod(text.c_str(), nullptr));
}
// A part of a fraction: 3, i, -i or 2+3i. Giac writes 1/(2+i) with such a part.
bool wholeNumber(const EngineResultNode& node) {
    if (node.kind == EngineNodeKind::Integer || node.kind == EngineNodeKind::ImagUnit) return true;
    if (node.kind == EngineNodeKind::Neg)
        return node.children.size() == 1 && node.children[0].kind == EngineNodeKind::ImagUnit;
    return node.kind == EngineNodeKind::Complex &&
           std::all_of(node.children.begin(), node.children.end(), [](const EngineResultNode& part) {
               return part.kind == EngineNodeKind::Integer;
           });
}
// Of a whole number that is well formed: 0 and 0+0i.
bool zero(const EngineResultNode& node) {
    if (node.kind == EngineNodeKind::Integer) return node.text == "0";
    return node.kind == EngineNodeKind::Complex &&
           std::all_of(node.children.begin(), node.children.end(), zero);
}

// An exact real number: no variable, no i, no list or relation. The kinds are
// listed, so that a new one is not a number until somebody says so.
bool closedNumber(const EngineResultNode& node) {
    using K = EngineNodeKind;
    switch (node.kind) {
        case K::Integer: case K::Rational: case K::Pi: case K::EulerE: case K::Add: case K::Neg:
        case K::Mul: case K::Inv: case K::Pow: case K::Sqrt: case K::Root: case K::Function:
            return std::all_of(node.children.begin(), node.children.end(), closedNumber);
        default: return false;
    }
}
// Two doubles with a closed number surely between them. Every step moves both ends out
// by more than it can be wrong, so a rounding never changes a sign.
struct Bounds {
    double low, high;
};
std::optional<Bounds> widened(double low, double high) {
    // The functions of the C library are right to a few units in the last place.
    const double wide = 16 * DBL_EPSILON;
    low -= std::fabs(low) * wide + DBL_MIN;
    high += std::fabs(high) * wide + DBL_MIN;
    if (!std::isfinite(low) || !std::isfinite(high) || low > high) return std::nullopt;
    return Bounds{low, high};
}
std::optional<Bounds> product(const Bounds& a, const Bounds& b) {
    const double ends[] = {a.low * b.low, a.low * b.high, a.high * b.low, a.high * b.high};
    return widened(*std::min_element(ends, ends + 4), *std::max_element(ends, ends + 4));
}
std::optional<Bounds> inverse(const Bounds& a) {
    if (a.low <= 0 && a.high >= 0) return std::nullopt;
    return widened(1 / a.high, 1 / a.low);
}
// Of a positive number.
std::optional<Bounds> power(const Bounds& base, const Bounds& exponent) {
    if (base.low <= 0) return std::nullopt;
    const auto logarithm = widened(std::log(base.low), std::log(base.high));
    const auto both = logarithm ? product(*logarithm, exponent) : std::nullopt;
    return both ? widened(std::exp(both->low), std::exp(both->high)) : std::nullopt;
}
// Functions of a period are in radians, see PeriodicMath.h.
std::optional<Bounds> function(const std::string& name, const Bounds& a) {
    const bool unit = a.low >= -1 && a.high <= 1;
    if (name == "ln" && a.low > 0) return widened(std::log(a.low), std::log(a.high));
    if (name == "log10" && a.low > 0) return widened(std::log10(a.low), std::log10(a.high));
    if (name == "exp") return widened(std::exp(a.low), std::exp(a.high));
    if (name == "atan") return widened(std::atan(a.low), std::atan(a.high));
    if (name == "asin" && unit) return widened(std::asin(a.low), std::asin(a.high));
    if (name == "acos" && unit) return widened(std::acos(a.high), std::acos(a.low));
    if (name == "abs") {
        const double least = a.low > 0 ? a.low : a.high < 0 ? -a.high : 0;
        return widened(least, std::max(-a.low, a.high));
    }
    if (name == "sin" || name == "cos") {   // neither grows faster than its argument
        const double middle = a.low + (a.high - a.low) / 2, reach = a.high - a.low;
        const double value = name == "sin" ? std::sin(middle) : std::cos(middle);
        return widened(value - reach, value + reach);
    }
    return std::nullopt;
}
// nullopt: not known here, because of the size, of an unknown function or of a value
// that is not real.
std::optional<Bounds> boundsOf(const EngineResultNode& node) {
    using K = EngineNodeKind;
    if (node.kind == K::Integer) {
        const double value = std::strtod(node.text.c_str(), nullptr);
        return widened(value, value);
    }
    if (node.kind == K::Pi) return widened(M_PI, M_PI);
    if (node.kind == K::EulerE) return widened(M_E, M_E);
    if (node.children.empty()) return std::nullopt;
    const auto first = boundsOf(node.children[0]);
    if (!first) return std::nullopt;
    if (node.kind == K::Neg) return Bounds{-first->high, -first->low};
    if (node.kind == K::Inv) return inverse(*first);
    if (node.kind == K::Sqrt) return power(*first, {0.5, 0.5});
    if (node.kind == K::Function)
        return node.children.size() == 1 ? function(node.text, *first) : std::nullopt;
    auto out = first;
    for (size_t i = 1; out && i < node.children.size(); ++i) {
        const auto next = boundsOf(node.children[i]);
        if (!next) return std::nullopt;
        if (node.kind == K::Add) {
            out = widened(out->low + next->low, out->high + next->high);
        } else if (node.kind == K::Mul) {
            out = product(*out, *next);
        } else if (node.kind == K::Pow) {
            out = power(*out, *next);
        } else if (node.kind == K::Rational || node.kind == K::Root) {
            const auto under = inverse(*next);
            if (!under) return std::nullopt;
            out = node.kind == K::Root ? power(*out, *under) : product(*out, *under);
        } else {
            return std::nullopt;
        }
    }
    return out;
}
std::optional<int> signBySize(const EngineResultNode& node) {
    const auto bounds = boundsOf(node);
    if (bounds && bounds->low > 0) return 1;
    if (bounds && bounds->high < 0) return -1;
    return std::nullopt;
}

// -1, 0 or 1 of a closed number: by the signs of its parts, and for a sum with both
// signs or a function by its size. nullopt: not proved.
std::optional<int> signOf(const EngineResultNode& node) {
    using K = EngineNodeKind;
    switch (node.kind) {
        case K::Integer: return node.text == "0" ? 0 : node.text[0] == '-' ? -1 : 1;
        case K::Pi: case K::EulerE: return 1;
        case K::Neg: case K::Inv: case K::Rational: case K::Mul: {
            int sign = node.kind == K::Neg ? -1 : 1;
            bool known = true;
            for (const auto& child : node.children) {
                const auto part = signOf(child);
                if (part == 0) return 0;
                known = known && part;
                sign *= part.value_or(1);
            }
            return known ? std::optional<int>(sign) : std::nullopt;
        }
        case K::Add: {
            int sign = 0;
            for (const auto& child : node.children) {
                const auto part = signOf(child);
                if (!part || (sign && *part == -sign)) return signBySize(node);
                if (*part) sign = *part;
            }
            return sign;
        }
        case K::Pow: {
            const auto base = signOf(node.children[0]);
            const auto& power = node.children[1];
            if (base == 1) return 1;
            if (base != -1 || power.kind != K::Integer) return std::nullopt;
            return (power.text.back() - '0') % 2 ? -1 : 1;
        }
        // The root of a negative number is complex, or it depends on the engine.
        case K::Sqrt:
        case K::Root: {
            const auto inside = signOf(node.children[0]);
            return inside == -1 ? std::nullopt : inside;
        }
        case K::Function: return signBySize(node);
        default: return std::nullopt;
    }
}

// Of an interval: a number or an expression, or the infinity of its own side, open.
bool lowerEnd(const EngineResultNode& end, bool closed) {
    return !infinite(end) || (end.kind == EngineNodeKind::MinusInfinity && !closed);
}
bool upperEnd(const EngineResultNode& end, bool closed) {
    return !infinite(end) || (end.kind == EngineNodeKind::PlusInfinity && !closed);
}

// The kinds whose text says something. In every other kind it is empty.
bool hasText(EngineNodeKind kind) {
    using K = EngineNodeKind;
    return kind == K::Integer || kind == K::Decimal || kind == K::Symbol || kind == K::Boolean ||
           kind == K::Function || kind == K::Relation || kind == K::Logic;
}

// The text, the children and the other fields that go with the kind.
bool wellFormed(const EngineResultNode& node) {
    using K = EngineNodeKind;
    const size_t children = node.children.size();
    const std::string& text = node.text;
    if (node.fallbackReason != EngineFallbackReason::None ||
        (!text.empty() && !hasText(node.kind)) ||
        (node.kind != K::Matrix && (node.rows || node.columns)) ||
        (node.kind != K::Interval && (node.leftClosed || node.rightClosed)))
        return false;
    switch (node.kind) {
        case K::Integer: return !children && integerText(text);
        case K::Decimal: return !children && decimalText(text);
        case K::Symbol: return !children && nameText(text);
        case K::Boolean: return !children && (text == "true" || text == "false");
        case K::Pi:
        case K::EulerE:
        case K::ImagUnit:
        case K::PlusInfinity:
        case K::MinusInfinity:
        case K::UnsignedInfinity:
        case K::Undefined: return !children;
        case K::Neg:
        case K::Inv:
        case K::Sqrt:
        case K::Unevaluated: return children == 1;
        case K::Pow:
        case K::Equation:
        case K::Assignment:
        case K::Complex: return children == 2;
        case K::Rational:
            return children == 2 && wholeNumber(node.children[0]) &&
                   wholeNumber(node.children[1]) && !zero(node.children[1]);
        case K::Root: {
            if (children != 2 || node.children[1].kind != K::Integer) return false;
            const std::string& degree = node.children[1].text;
            return !degree.empty() && degree[0] != '-' && degree[0] != '0' && degree != "1";
        }
        case K::Interval:
            return children == 2 && lowerEnd(node.children[0], node.leftClosed) &&
                   upperEnd(node.children[1], node.rightClosed);
        case K::Relation:
            return children == 2 && (text == "<" || text == "<=" || text == ">" ||
                                     text == ">=" || text == "!=");
        case K::Logic:
            return (text == "not" ? children == 1
                                  : children >= 2 && (text == "and" || text == "or")) &&
                   std::all_of(node.children.begin(), node.children.end(), condition);
        case K::Piecewise:
            for (size_t i = 0; i + 1 < children; i += 2)
                if (!condition(node.children[i])) return false;
            return children >= 2 && (children + 1) / 2 <= limits::kMaxPiecewiseBranches;
        case K::Add:
        case K::Mul: return children >= 1;
        case K::Function: return nameText(text);
        case K::List: return children <= limits::kMaxListElements;
        case K::Set: return children <= limits::kMaxSetElements;
        case K::Matrix:
            return node.rows && node.rows <= limits::kMaxMatrixRows && node.columns &&
                   node.columns <= limits::kMaxMatrixColumns && children <= limits::kMaxMatrixCells &&
                   children == size_t(node.rows) * node.columns;
        case K::Unsupported: break;
    }
    return false;
}

// The most that can be done with a stored value, see ResultReusePolicy.
ResultReusePolicy mostReuse(EngineNodeKind kind) {
    using K = EngineNodeKind;
    switch (kind) {
        case K::Integer: case K::Decimal: case K::Rational: case K::Symbol: case K::Pi:
        case K::EulerE: case K::ImagUnit: case K::Add: case K::Neg: case K::Mul: case K::Inv:
        case K::Pow: case K::Sqrt: case K::Root: case K::Function: case K::Complex:
            return ResultReusePolicy::FullyRoundTrippable;
        case K::Equation: case K::Assignment: case K::List: case K::Set: case K::Matrix:
        case K::Interval: case K::Piecewise: case K::Unevaluated: case K::PlusInfinity:
        case K::MinusInfinity: case K::UnsignedInfinity: case K::Relation: case K::Logic:
        case K::Boolean:
            return ResultReusePolicy::DisplayOnly;
        case K::Undefined: case K::Unsupported: break;
    }
    return ResultReusePolicy::NonReusable;
}
bool reusable(const Answer& answer) {
    const auto& stored = answer.exactText.empty() ? answer.approximate : answer.exact;
    const auto most = stored ? mostReuse(stored->tree.kind) : ResultReusePolicy::NonReusable;
    return answer.reuse >= most && answer.reuse <= ResultReusePolicy::NonReusable;
}

// The rules of a successful payload, for the operation that was asked.
struct Agrees {
    const EvaluationRequest& request;
    const MathResult& result;
    bool textInstead = false;   // some value has a text and no tree
    EngineFallbackReason reason = EngineFallbackReason::None;   // of the first such member

    // Counts depth from 0 at the root, as the conversion from an engine does.
    bool whole(const EngineResultNode& node, bool exact, uint32_t& nodes, unsigned depth) const {
        const auto& limits = request.context.limits;
        if (!wellFormed(node) || (exact && node.kind == EngineNodeKind::Decimal) ||
            ++nodes > limits.resultNodes || depth > limits.resultDepth)
            return false;
        return std::all_of(node.children.begin(), node.children.end(),
                           [&](const EngineResultNode& child) {
                               return whole(child, exact, nodes, depth + 1);
                           });
    }
    bool whole(const EngineResultNode& node, bool exact) const {
        uint32_t nodes = 0;
        return whole(node, exact, nodes, 0);
    }
    // One form of an answer: found with a tree, found as a text, or not found.
    bool form(const std::optional<MathValue>& value, const std::string& text, bool exact) {
        if (value)
            return !text.empty() && whole(value->tree, exact) &&
                   (!value->quantity || sound(*value->quantity));
        if (!text.empty()) textInstead = true;
        return true;
    }
    static bool absent(const EngineResultNode& node) {
        return node.kind == EngineNodeKind::Unsupported && node.text.empty() &&
               node.children.empty() && !node.rows && !node.columns && !node.leftClosed &&
               !node.rightClosed;
    }
    // A member of a set: a whole tree, or no tree and the reason. Always a text.
    bool member(const EngineResultNode& tree, const std::string& text) {
        if (text.empty()) return false;
        if (tree.kind != EngineNodeKind::Unsupported) return whole(tree, true);
        if (!absent(tree) || tree.fallbackReason == EngineFallbackReason::None) return false;
        if (reason == EngineFallbackReason::None) reason = tree.fallbackReason;
        return textInstead = true;
    }
    static bool number(const EngineResultNode& tree) {
        return tree.kind == EngineNodeKind::Unsupported || closedNumber(tree);
    }
    bool root(const StructuredSolution& root) {
        const bool approximate = !root.approximateText.empty();
        if (root.hasApproximateReal && !(approximate && std::isfinite(root.approximateReal)))
            return false;
        if (approximate && exactOnly()) return false;
        if (!root.exactText.empty()) return member(root.exactValue, root.exactText);
        // Found only as a number.
        return approximate && absent(root.exactValue) &&
               root.exactValue.fallbackReason == EngineFallbackReason::None &&
               (root.hasApproximateReal ||
                request.context.domain == SolveDomainPolicy::RealAndComplex);
    }
    bool is(Completeness completeness) const { return result.completeness == completeness; }
    bool exactOnly() const { return request.context.mode == AnswerMode::Exact; }

    bool operator()(std::monostate) { return false; }
    bool operator()(const Values& values) {
        if (std::holds_alternative<SolveOp>(request.operation) ||
            std::holds_alternative<SampleOp>(request.operation))
            return false;
        const size_t most = std::holds_alternative<EvaluateOp>(request.operation) ? 2 : 1;
        if (values.items.empty() || values.items.size() > most ||
            is(Completeness::Conditional) || is(Completeness::Partial))
            return false;
        for (const auto& item : values.items) {
            if (!form(item.exact, item.exactText, true) ||
                !form(item.approximate, item.approximateText, false))
                return false;
            if (item.exactText.empty() && (exactOnly() || item.approximateText.empty()))
                return false;
            if (exactOnly() && !item.approximateText.empty()) return false;
            if (!reusable(item)) return false;
        }
        return textInstead == is(Completeness::TextOnly);
    }
    bool operator()(const RootSet& set) {
        const auto* op = std::get_if<SolveOp>(&request.operation);
        if (!op || (set.steps && !op->withSteps) || is(Completeness::Unevaluated)) return false;
        const bool groups = !set.groups.empty(), families = !set.families.empty();
        if (is(Completeness::TextOnly))
            return textInstead = set.kind == SolutionSetKind::Unsupported && !groups &&
                                 !families && set.restrictions.empty() && !set.exactText.empty();
        if (is(Completeness::Complete) && !set.restrictions.empty()) return false;
        if (is(Completeness::Conditional) && set.restrictions.empty()) return false;
        for (const auto& group : set.groups) {
            if (group.values.size() != op->unknowns.size()) return false;
            for (size_t i = 0; i < group.values.size(); ++i)
                if (group.values[i].variable != op->unknowns[i] || !root(group.values[i]))
                    return false;
        }
        for (const auto& family : set.families)
            if (op->unknowns.size() != 1 || family.variable != op->unknowns[0] ||
                family.lhs != family.variable || family.domain != IntegerDomain::AllIntegers ||
                !family.binderScope || family.binderScope != set.families[0].binderScope ||
                family.binderId != set.families[0].binderId ||
                family.degrees != (request.context.angle == vpam::AngleMode::DEG) ||
                !member(family.offsetValue, family.offset) || !number(family.offsetValue) ||
                !member(family.periodValue, family.period) || !number(family.periodValue) ||
                signOf(family.periodValue) != 1)
                return false;
        for (const auto& condition : set.restrictions)
            if (!known(condition.side) || !member(condition.expression, condition.exactText)) return false;
        switch (set.kind) {
            case SolutionSetKind::Solutions:
                return !families && (groups || is(Completeness::Partial));
            case SolutionSetKind::Periodic: return families && !groups;
            case SolutionSetKind::NoSolution:
            case SolutionSetKind::AllValues:
                return !groups && !families && !is(Completeness::Partial);
            case SolutionSetKind::Unsupported: break;
        }
        return false;
    }
    bool operator()(const Samples& samples) {
        const auto* op = std::get_if<SampleOp>(&request.operation);
        const auto& x = samples.x;
        if (!op || !op->secondVariable.empty() ||
            !(is(Completeness::Complete) || is(Completeness::Partial)) ||
            x.size() != samples.y.size() || x.size() > request.context.limits.samplePoints ||
            !points(samples.y) || (x.empty() && is(Completeness::Complete)))
            return false;
        const auto& range = op->range;
        for (size_t i = 0; i < x.size(); ++i)
            if (!(x[i] >= range.from && x[i] <= range.to) || (i && x[i] <= x[i - 1])) return false;
        // How many of the evenly spaced points are there. Both lists grow.
        size_t found = 0;
        for (uint32_t next = 0, i = 0; next < range.points && i < x.size(); ++next) {
            const double wanted = sampleAt(range, uint16_t(next));
            while (i < x.size() && x[i] < wanted) ++i;
            if (i < x.size() && x[i] == wanted) ++found;
        }
        if (is(Completeness::Complete) && found != range.points) return false;
        if (op->tolerance == 0.0 && found != x.size()) return false;
        uint32_t previous = 0;
        for (const uint32_t index : samples.breaks) {
            if (index <= previous || index >= x.size()) return false;
            previous = index;
        }
        return true;
    }
    bool operator()(const SampleGrid& grid) {
        // Every place of a grid has a meaning, so a grid is never Partial.
        const auto* op = std::get_if<SampleOp>(&request.operation);
        return op && !op->secondVariable.empty() && is(Completeness::Complete) &&
               grid.columns == op->range.points && grid.rows == op->secondRange.points &&
               grid.xFrom == op->range.from && grid.xTo == op->range.to &&
               grid.yFrom == op->secondRange.from && grid.yTo == op->secondRange.to &&
               grid.values.size() == uint64_t(grid.rows) * grid.columns && points(grid.values);
    }
};

} // namespace

MathStatus statusOf(MathErrorCode code) noexcept {
    switch (code) {
        case MathErrorCode::None: return MathStatus::Success;
        case MathErrorCode::ParseError:
        case MathErrorCode::InvalidRequest: return MathStatus::InvalidInput;
        case MathErrorCode::UnsupportedOperation: return MathStatus::Unsupported;
        case MathErrorCode::DivisionByZero:
        case MathErrorCode::InvalidDomain:
        case MathErrorCode::QuantityMismatch: return MathStatus::DomainError;
        case MathErrorCode::ConvergenceFailure:
        case MathErrorCode::EngineFailure: return MathStatus::EvaluationFailed;
        case MathErrorCode::InputTooLarge:
        case MathErrorCode::ResultTooLarge:
        case MathErrorCode::OutOfMemory:
        case MathErrorCode::Timeout: return MathStatus::ResourceLimit;
        case MathErrorCode::InternalFailure: break;
    }
    return MathStatus::InternalError;
}

double sampleAt(const SampleRange& range, uint16_t index) noexcept {
    if (index == 0) return range.from;
    if (index + 1 >= range.points) return range.to;
    return range.from + index * ((range.to - range.from) / (range.points - 1));
}

Frozen freeze(const vpam::MathNode& authored, const EvaluationLimits& limits) noexcept {
    // cloneNode() recurses without a limit and throws when memory ends.
    Frozen out;
    TreeSize source{limits};
    if (!source.fits(authored)) {
        out.error = MathErrorCode::InputTooLarge;
        return out;
    }
    try {
        MathExpression copy;
        copy.node_ = vpam::cloneNode(&authored);
        if (copy && sameShape(authored, *copy)) {
            out.expression = std::move(copy);
            out.error = MathErrorCode::None;
        }
    } catch (const std::bad_alloc&) {
        out.error = MathErrorCode::OutOfMemory;
    } catch (...) {
        out.error = MathErrorCode::InternalFailure;
    }
    return out;
}

MathErrorCode validate(const EvaluationRequest& request) noexcept {
    const auto& context = request.context;
    if (!filled(context.limits) || context.digits < 1 || context.digits > 15 ||
        !known(context.angle) || !known(context.domain) || !known(context.mode) ||
        !valid(context.variables) || !std::visit(Valid{}, request.operation))
        return MathErrorCode::InvalidRequest;
    if (!std::visit(Fits{context.limits}, request.operation)) return MathErrorCode::InputTooLarge;
    return pointsFit(request.operation, context.limits) ? MathErrorCode::None
                                                        : MathErrorCode::ResultTooLarge;
}

bool withinResultBudget(const MathResult& result, uint32_t resultBytes) noexcept {
    Budget budget{resultBytes};
    return budget.take(result.diagnostics.text.size()) &&
           std::visit([&](const auto& payload) { return budget(payload); }, result.payload);
}

bool consistent(const EvaluationRequest& request, const MathResult& result) noexcept {
    const auto& diagnostics = result.diagnostics;
    if (!known(diagnostics.code) || !known(diagnostics.treeFallback) || !known(diagnostics.quantity))
        return false;
    if (result.status == MathStatus::Cancelled ? diagnostics.code != MathErrorCode::None
                                               : result.status != statusOf(diagnostics.code))
        return false;
    if (result.status != MathStatus::Success)
        return std::holds_alternative<std::monostate>(result.payload);
    if (!known(result.completeness) || validate(request) != MathErrorCode::None) return false;
    Agrees agrees{request, result};
    return std::visit([&](const auto& payload) { return agrees(payload); }, result.payload) &&
           withinResultBudget(result, request.context.limits.resultBytes) &&
           agrees.textInstead == (diagnostics.treeFallback != EngineFallbackReason::None) &&
           (agrees.reason == EngineFallbackReason::None ||
            agrees.reason == diagnostics.treeFallback);
}

} // namespace numos::api
