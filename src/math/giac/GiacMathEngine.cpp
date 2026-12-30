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
 * GiacMathEngine.cpp: requests of the math API to GiacEngine and its answers back.
 * What a result may say is in MathApi.h; this file must not claim more than Giac knows.
 */

#include "GiacMathEngine.h"

#include "../CalculationEngine.h"
#include "../Quantity.h"
#include "../tutor/Derivation.h"
#include "GiacEngine.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <new>

namespace numos::api {
namespace {

using K = EngineNodeKind;
constexpr size_t kMaxDiagnostic = 512;   // Giac can print a page

struct Refusal {
    MathErrorCode code;
    std::string text;
    quantity::Error quantity = quantity::Error::None;
};
[[noreturn]] void refuse(MathErrorCode code, std::string text = {}) { throw Refusal{code, std::move(text)}; }

MathResult result(MathErrorCode code, std::string text) {
    MathResult out;
    out.status = statusOf(code);
    out.diagnostics.code = code;
    if (text.size() > kMaxDiagnostic) text.resize(kMaxDiagnostic);
    out.diagnostics.text = std::move(text);
    return out;
}

// Every operation: the context of Giac is taken, and nothing but a result gets out.
template <class Work>
MathResult guarded(const EvaluationContext& context, Work work) noexcept {
    MathErrorCode code = MathErrorCode::InternalFailure;
    try {
        const GiacEngine::Session session(context.digits);
        return work();
    } catch (Refusal& reason) {
        auto out = result(reason.code, std::move(reason.text));
        out.diagnostics.quantity = reason.quantity;
        return out;
    } catch (const std::bad_alloc&) {
        code = MathErrorCode::OutOfMemory;
    } catch (...) {
    }
    return result(code, {});
}

// ── The request ─────────────────────────────────────────────────────────

bool hasUnit(const MathExpression& expression, const EvaluationContext& context) {
    return expression && quantity::contains(expression.get(), &context.variables, CalculationEngine::quantityOf);
}

std::string written(const vpam::MathNode* expression, const EvaluationContext& context, bool exactDecimals = true) {
    std::string text, error;
    if (!CalculationEngine::serializeForGiac(expression, text, error, exactDecimals)) {
        if (error == "expression nesting too deep" || error == "expression too complex")
            refuse(MathErrorCode::InputTooLarge, error);
        refuse(error.rfind("unsupported", 0) == 0 ? MathErrorCode::UnsupportedOperation
                                                  : MathErrorCode::ParseError, error);
    }
    if (text.size() > context.limits.inputBytes) refuse(MathErrorCode::InputTooLarge);
    return text;
}
// Only EvaluateOp knows units.
std::string plain(const MathExpression& expression, const EvaluationContext& context, bool exactDecimals = true) {
    if (hasUnit(expression, context))
        refuse(MathErrorCode::UnsupportedOperation, "units are supported in a plain calculation only");
    return written(expression.get(), context, exactDecimals);
}

bool mentions(const vpam::MathNode* node, char name) {
    if (!node) return false;
    if (node->type() == vpam::NodeType::Variable && static_cast<const vpam::NodeVariable*>(node)->name() == name)
        return true;
    for (int i = 0; i < node->childCount(); ++i)
        if (mentions(node->child(i), name)) return true;
    return false;
}

// The context of Giac for this request. A value that Giac does not take ends the requests
// that name it. Others go on: a bad Ans must not stop 2+2. The name has no value for them.
void prepare(const EvaluationContext& context, const std::vector<const MathExpression*>& used,
             const std::vector<std::string>& names = {}) {
    std::string ignored;
    for (const char name : CalculationEngine::assignVariables(context.variables, context.angle, ignored, context.domain))
        for (const auto* expression : used)
            if (mentions(expression->get(), name))
                refuse(MathErrorCode::EngineFailure,
                       std::string("the engine did not take the value of ") + vpam::VariableManager::variableLabel(name));
    for (const char* name : {"x", "y", "z"}) GiacEngine::instance().release(name);
    for (const auto& name : names) GiacEngine::instance().release(name.c_str());
}

[[noreturn]] void refuse(MathEngineStatus status, const std::string& diagnostic) {
    switch (status) {
        case MathEngineStatus::Undefined: refuse(MathErrorCode::InvalidDomain, diagnostic);
        case MathEngineStatus::ParseError: refuse(MathErrorCode::ParseError, diagnostic);
        case MathEngineStatus::EvaluationError: refuse(MathErrorCode::EngineFailure, diagnostic);
        case MathEngineStatus::OutOfMemory: refuse(MathErrorCode::OutOfMemory, diagnostic);
        case MathEngineStatus::UnitsUnavailable: refuse(MathErrorCode::UnsupportedOperation, diagnostic);
        case MathEngineStatus::QuantityError: refuse(MathErrorCode::QuantityMismatch, diagnostic);
        case MathEngineStatus::Unsupported:
            // Giac was asked and gave nothing that can be used.
            refuse(diagnostic == kNumberTooLarge    ? MathErrorCode::ResultTooLarge
                   : diagnostic == kInputTooComplex ? MathErrorCode::InputTooLarge
                   : diagnostic == kRealNotProven || diagnostic == kNoRealForm ? MathErrorCode::UnsupportedOperation
                                                    : MathErrorCode::EngineFailure, diagnostic);
        case MathEngineStatus::Ok: break;
    }
    refuse(MathErrorCode::InternalFailure, diagnostic);
}

// ── Values ──────────────────────────────────────────────────────────────

const EngineResultNode* find(const EngineResultNode& tree, K kind) {
    if (tree.kind == kind) return &tree;
    for (const auto& child : tree.children)
        if (const auto* found = find(child, kind)) return found;
    return nullptr;
}
bool mentions(const EngineResultNode& tree, const std::string& name) {
    return (tree.kind == K::Symbol && tree.text == name) ||
           std::any_of(tree.children.begin(), tree.children.end(),
                       [&](const EngineResultNode& child) { return mentions(child, name); });
}
bool within(const EngineResultNode& tree, const EvaluationLimits& limits, uint32_t& nodes, unsigned depth,
            EngineFallbackReason& reason) {
    if (depth > limits.resultDepth) reason = EngineFallbackReason::DepthLimit;
    else if (++nodes > limits.resultNodes) reason = EngineFallbackReason::NodeLimit;
    else
        return std::all_of(tree.children.begin(), tree.children.end(), [&](const EngineResultNode& child) {
            return within(child, limits, nodes, depth + 1, reason);
        });
    return false;
}
// The contract has no tree with a hole in it: the tree, or one node with the reason.
void makeWhole(EngineResultNode& tree, const EvaluationLimits& limits) {
    auto reason = EngineFallbackReason::None;
    uint32_t nodes = 0;
    if (const auto* hole = find(tree, K::Unsupported)) {
        reason = hole->fallbackReason;
        if (reason == EngineFallbackReason::None) reason = EngineFallbackReason::UnsupportedType;
    } else if (within(tree, limits, nodes, 0, reason)) {
        return;
    }
    tree = {};
    tree.fallbackReason = reason;
}

// What Giac found, from any of its calls.
struct Found {
    std::string exactText, approximateText, diagnostic;
    bool hasDouble = false, unevaluated = false;
    EngineResultNode tree, approximateTree;   // Unsupported: there is none
    quantity::Owned quantity;
};
Found found(StructuredEngineResult r) {
    Found out;
    // undef is a value; a logarithm to the base 1 has none.
    if (!r.base.ok() && !(r.base.status == MathEngineStatus::Undefined && r.hasTree))
        refuse(r.base.status, r.base.diagnostic);
    out.exactText = std::move(r.base.exactText);
    out.approximateText = std::move(r.base.approximateText);
    out.diagnostic = std::move(r.base.diagnostic);
    out.hasDouble = r.base.hasDouble;
    if (r.hasTree) out.tree = std::move(r.tree);
    else out.tree.fallbackReason = r.fallbackReason;
    if (r.hasApproximateTree) out.approximateTree = std::move(r.approximateTree);
    out.unevaluated = find(out.tree, K::Unevaluated);
    return out;
}

Answer answer(Found value, const EvaluationContext& context, MathDiagnostics& diagnostics) {
    Answer out;
    const auto put = [&](EngineResultNode& tree, std::string& text, std::optional<MathValue>& form,
                         std::string& formText) {
        makeWhole(tree, context.limits);
        if (tree.kind != K::Unsupported) form = MathValue{std::move(tree), value.quantity};
        else if (diagnostics.treeFallback == EngineFallbackReason::None)
            diagnostics.treeFallback = tree.fallbackReason;
        formText = std::move(text);
    };
    const bool exactOnly = context.mode == AnswerMode::Exact;
    if (value.hasDouble) {
        // Giac calculated with rounded numbers, so there is no exact form.
        if (exactOnly) refuse(MathErrorCode::EngineFailure, "only an approximate value was found");
        put(value.tree, value.exactText, out.approximate, out.approximateText);
    } else {
        // 5.0 says nothing beside 5.
        const bool adds = context.mode == AnswerMode::Approximate || value.tree.kind != K::Integer ||
                          value.exactText.size() > context.digits;
        put(value.tree, value.exactText, out.exact, out.exactText);
        // erfi(27) is too large for a double, not infinite.
        if (!exactOnly && adds && !value.approximateText.empty() &&
            value.approximateText.find("infinity") == std::string::npos)
            put(value.approximateTree, value.approximateText, out.approximate, out.approximateText);
    }
    const auto& stored = out.exactText.empty() ? out.approximate : out.exact;
    if (stored) out.reuse = CalculationEngine::reusePolicyForResult(stored->tree);
    return out;
}
MathResult values(std::vector<Found> items, const EvaluationContext& context) {
    std::string warning;
    bool unevaluated = false;
    Values payload;
    MathResult out = result(MathErrorCode::None, {});
    for (auto& item : items) {
        if (warning.empty()) warning = std::move(item.diagnostic);
        unevaluated = unevaluated || item.unevaluated;
        payload.items.push_back(answer(std::move(item), context, out.diagnostics));
    }
    if (warning.size() > kMaxDiagnostic) warning.resize(kMaxDiagnostic);
    out.diagnostics.text = std::move(warning);
    out.completeness = out.diagnostics.treeFallback != EngineFallbackReason::None ? Completeness::TextOnly
                       : unevaluated                                             ? Completeness::Unevaluated
                                                                                 : Completeness::Complete;
    out.payload = std::move(payload);
    return out;
}

Found evaluated(const std::string& text, vpam::AngleMode angle, SolveDomainPolicy domain) {
    return found(GiacEngine::instance().evaluateStructured(text.c_str(), true, angle, domain));
}

// Does i stand in a text of Giac, not as a letter of a name?
bool writtenWithI(const std::string& text) {
    const auto part = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; };
    for (size_t at = text.find('i'); at != std::string::npos; at = text.find('i', at + 1))
        if ((at == 0 || !part(text[at - 1])) && (at + 1 == text.size() || !part(text[at + 1]))) return true;
    return false;
}
// The domain decides about the answer, not about the steps: with RealOnly im(2+3*i) is 3,
// but sqrt(-1) has no value.
Found allowed(Found value, const EvaluationContext& context) {
    if (context.domain != SolveDomainPolicy::RealOnly) return value;
    if (writtenWithI(value.approximateText)) refuse(MathErrorCode::InvalidDomain, "the value is not real");
    if (writtenWithI(value.exactText)) {
        // The third roots of 1+i and 1-i together are real, but Giac cannot write them so.
        const bool real = !value.approximateText.empty() || GiacEngine::instance().realNumber(value.exactText, context.angle);
        refuse(real ? MathErrorCode::UnsupportedOperation : MathErrorCode::InvalidDomain,
               real ? "the value is real, but has no form without i" : "the value is not real");
    }
    return value;
}

Found withUnit(const vpam::MathNode* root, const EvaluationContext& context) {
    using E = quantity::Error;
    auto analysis = quantity::evaluate(root, &context.variables, CalculationEngine::quantityOf, context.angle,
                                       context.domain);
    if (analysis.error != E::None) {
        auto code = MathErrorCode::QuantityMismatch;
        switch (analysis.error) {
            case E::Incomplete: code = MathErrorCode::ParseError; break;
            case E::Allocation: code = MathErrorCode::OutOfMemory; break;
            case E::AffinePending: case E::ContextPending: case E::UncertaintyPending:
            case E::ApproximatePending: case E::SymbolicPending: case E::ComplexPending:
            case E::FunctionUnsupported: case E::ReferencePending:
                code = MathErrorCode::UnsupportedOperation;
                break;
            default: break;
        }
        throw Refusal{code, quantity::errorName(analysis.error), analysis.error};
    }
    auto& value = analysis.value;
    // The coefficient is written in radians, whatever the mode of the request.
    auto out = evaluated(value.coefficient, vpam::AngleMode::RAD, context.domain);
    if (!value.dimension.scalar() || value.provenance != quantity::Value::Provenance::Exact || value.radianFunctions)
        out.quantity = std::make_shared<const quantity::Value>(std::move(value));
    return out;
}

// ── Sets of roots ───────────────────────────────────────────────────────

// Of a text for Giac: does a function or a power stand there that is not a polynomial
// in the unknowns? Then a system of Giac may miss roots.
bool polynomial(const std::string& text, const std::vector<std::string>& unknowns) {
    const auto letter = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; };
    for (size_t i = 0; i < text.size();) {
        if (text[i] == '/' || text[i] == '^') {
            // The divisor or the exponent: a number, perhaps in parentheses.
            size_t end = ++i;
            while (end < text.size() && (text[end] == '(' || std::isdigit(static_cast<unsigned char>(text[end])))) ++end;
            const bool digits = end > i && std::isdigit(static_cast<unsigned char>(text[end - 1]));
            const bool whole = digits && (end == text.size() || (text[end] != '.' && text[end] != '/' && text[end] != '^' &&
                                                                 text[end] != '*' && text[end] != '+' && text[end] != '-'));
            if (!whole) return false;
            i = end;
        } else if (letter(text[i]) && !std::isdigit(static_cast<unsigned char>(text[i]))) {
            size_t end = i;
            while (end < text.size() && letter(text[end])) ++end;
            const std::string name = text.substr(i, end - i);
            if (end < text.size() && text[end] == '(' &&
                std::find(unknowns.begin(), unknowns.end(), name) == unknowns.end())
                return false;
            i = end;
        } else {
            ++i;
        }
    }
    return true;
}

bool numberText(const std::string& text) {
    return std::none_of(text.begin(), text.end(), [](char c) {
        return std::isalpha(static_cast<unsigned char>(c)) && c != 'e' && c != 'i';
    });
}

// False: the root is known only as something that the contract has no place for.
bool convert(StructuredSolution& root, const EvaluationContext& context) {
    const bool exactOnly = context.mode == AnswerMode::Exact;
    if (find(root.exactValue, K::Decimal)) {
        if (exactOnly) refuse(MathErrorCode::EngineFailure, "a root was found only as a number");
        root.exactValue = {};
        if (root.approximateText.empty()) root.approximateText = std::move(root.exactText);
        root.exactText.clear();
        return root.hasApproximateReal || (context.domain == SolveDomainPolicy::RealAndComplex &&
                                           numberText(root.approximateText));
    }
    makeWhole(root.exactValue, context.limits);
    if (exactOnly || !(root.hasApproximateReal || numberText(root.approximateText))) {
        root.approximateText.clear();
        root.hasApproximateReal = false;
        root.approximateReal = 0.0;
    }
    return !root.exactText.empty();
}

MathResult rootSet(StructuredSolveResult raw, const EvaluationContext& context, bool whole) {
    if (!raw.ok()) {
        // A set that Giac could not describe is its failure, not a property of the equation.
        if (raw.status == MathEngineStatus::Undefined) raw.status = MathEngineStatus::EvaluationError;
        refuse(raw.status, raw.diagnostic);
    }
    MathResult out = result(MathErrorCode::None, std::move(raw.diagnostic));
    auto& completeness = out.completeness;
    RootSet set;
    set.kind = raw.setKind;
    set.exactText = std::move(raw.rawExactText);
    set.bindings = std::move(raw.bindings);
    bool described = set.kind != SolutionSetKind::Unsupported && raw.coverage != SolveCoverage::Unconverted;
    for (auto& group : raw.groups)
        for (auto& root : group.values) described = described && convert(root, context);
    if (!described || (set.kind == SolutionSetKind::AllValues && !whole)) {
        if (set.exactText.empty()) refuse(MathErrorCode::EngineFailure, out.diagnostics.text);
        set.kind = SolutionSetKind::Unsupported;
        completeness = Completeness::TextOnly;
        out.diagnostics.treeFallback = EngineFallbackReason::UnsupportedType;
        out.payload = std::move(set);
        return out;
    }
    set.groups = std::move(raw.groups);
    set.families = std::move(raw.families);
    set.restrictions = std::move(raw.restrictions);
    const auto member = [&](EngineResultNode& tree) {
        makeWhole(tree, context.limits);
        if (tree.kind == K::Unsupported && out.diagnostics.treeFallback == EngineFallbackReason::None)
            out.diagnostics.treeFallback = tree.fallbackReason;
    };
    for (auto& group : set.groups)
        for (auto& root : group.values)
            if (!root.exactText.empty()) member(root.exactValue);
    for (auto& family : set.families) {
        member(family.offsetValue);
        member(family.periodValue);
    }
    for (auto& condition : set.restrictions) member(condition.expression);

    const bool all = whole && (raw.coverage == SolveCoverage::Finite || raw.coverage == SolveCoverage::PeriodicComplete);
    completeness = !all                       ? Completeness::Partial
                   : set.restrictions.empty() ? Completeness::Complete
                                              : Completeness::Conditional;
    // "No solutions" is a claim, and a search that found none cannot make it.
    if (!all && set.kind == SolutionSetKind::NoSolution) set.kind = SolutionSetKind::Solutions;
    out.payload = std::move(set);
    return out;
}

// ── Curves ──────────────────────────────────────────────────────────────

// Stored names are written out, because the engine keeps the text and evaluates
// nothing in it before the first point: x/x has to stay undefined at 0.
std::string withValues(const std::string& text, const EvaluationContext& context) {
    std::string out;
    const auto letter = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; };
    for (size_t i = 0; i < text.size();) {
        if (!letter(text[i])) {
            out += text[i++];
            continue;
        }
        size_t end = i;
        while (end < text.size() && letter(text[end])) ++end;
        const std::string word = text.substr(i, end - i);
        i = end;
        const char name = word == "numos_Ans"                                     ? vpam::VAR_ANS
                          : word == "numos_PreAns"                                ? vpam::VAR_PREANS
                          : word == "numos_M"                                     ? 'M'
                          : word.size() == 1 && word[0] >= 'A' && word[0] <= 'F' ? word[0]
                                                                                  : 0;
        if (!name) {
            out += word;
            continue;
        }
        const auto& values = context.variables.values;
        const auto stored = std::find_if(values.begin(), values.end(),
                                         [&](const VariableValue& value) { return value.name == name; });
        if (stored == values.end()) refuse(MathErrorCode::InvalidDomain, "a variable has no value");
        out += '(' + stored->exactText + ')';
    }
    if (out.size() > context.limits.inputBytes) refuse(MathErrorCode::InputTooLarge);
    return out;
}

void accept(const CompiledExpression& handle) {
    if (!handle.valid())
        refuse(handle.diagnostic() == kInputTooComplex ? MathErrorCode::InputTooLarge
                                                       : MathErrorCode::UnsupportedOperation, handle.diagnostic());
}

class Curve {
public:
    Curve(const SampleOp& op, const EvaluationContext& context)
        : _op(op), _context(context),
          _handle(GiacEngine::instance().compileNumeric(
              withValues(plain(op.expression, context, false), context).c_str(), op.variable.c_str(), true,
              context.angle)) {
        accept(_handle);
        if (op.findBreaks) _guards = GiacEngine::instance().breakGuards(_handle, context.angle);
    }

    MathResult samples() {
        for (uint32_t i = 0; i < _op.range.points; ++i) {
            const double x = sampleAt(_op.range, uint16_t(i));
            _points.push_back({x, value(x)});
        }
        if (_op.findBreaks)
            for (size_t i = 1; i < _points.size(); ++i) _points[i].cut = breakBetween(_points[i - 1], _points[i]);
        const bool reached = _op.tolerance == 0.0 || refine();
        Samples out;
        for (const auto& point : _points) {
            if (point.broken()) out.breaks.push_back(uint32_t(out.x.size()));
            out.x.push_back(point.x);
            out.y.push_back(point.y);
        }
        MathResult done = result(MathErrorCode::None, {});
        done.completeness = reached ? Completeness::Complete : Completeness::Partial;
        done.payload = std::move(out);
        return done;
    }

private:
    struct Point {
        double x, y;
        double cut = NAN;   // where the line from the point before it breaks
        bool broken() const { return !std::isnan(cut); }
    };

    double number(const CompiledExpression& function, double x) {
        if (std::chrono::steady_clock::now() - _start > std::chrono::milliseconds(_context.limits.timeMs))
            refuse(MathErrorCode::Timeout);
        double y = NAN;
        // An infinity is a pole: the function has no value there.
        return GiacEngine::instance().evaluateNumeric(function, x, y, _context.angle) && std::isfinite(y) ? y : NAN;
    }
    double value(double x) { return number(_handle, x); }

    // How much the curve changes in the small around c, but not outside the two points:
    // floor(x) jumps in the line that ends at 1 and not in the one that begins there.
    double change(double c, double step, const Point& left, const Point& right) {
        const auto at = [&](double x) { return value(std::clamp(x, left.x, right.x)); };
        const double y[] = {at(c - 2 * step), at(c - step), at(c + step), at(c + 2 * step)};
        double most = 0;
        for (int i = 0; i < 3; ++i)
            if (const double size = std::fabs(y[i + 1] - y[i]); size > most) most = size;   // false for NaN
        return most;
    }
    // The change over a continuous piece gets smaller with the piece. At a jump it stays
    // and at a pole it grows, at that of a logarithm it stays too.
    bool breaksAt(double c, const Point& left, const Point& right) {
        const double unit = std::min(1 + std::fabs(c), right.x - left.x);
        const double wide = change(c, 1e-4 * unit, left, right), narrow = change(c, 1e-7 * unit, left, right);
        const double seen = 1e-6 * std::max({std::fabs(left.y), std::fabs(right.y), std::fabs(right.y - left.y)});
        return wide > seen && narrow > 0.5 * wide;
    }

    // Where a guard is 0 between a and b, whose values are fa and fb, or NAN.
    double zero(const CompiledExpression& guard, double a, double fa, double b, double fb) {
        if (fa == 0.0) return a;
        if (fb == 0.0) return b;
        if (!((fa < 0) != (fb < 0)) || std::isnan(fa) || std::isnan(fb)) return NAN;
        for (int step = 0; step < 60; ++step) {
            const double middle = a + (b - a) / 2;
            if (!(middle > a && middle < b)) break;
            const double fm = number(guard, middle);
            if (fm == 0.0 || std::isnan(fm)) return middle;
            ((fm < 0) == (fa < 0) ? a : b) = middle;
        }
        return a + (b - a) / 2;
    }
    // A guard such as x^2-0.6*x+0.09 touches 0 and does not cross it.
    double touch(const CompiledExpression& guard, double a, double fa, double fm, double b, double fb) {
        const double low = std::min(std::fabs(fa), std::fabs(fb));
        // The parabola through the three values, from -1 at a to 1 at b.
        const double bend = (std::fabs(fa) + std::fabs(fb)) / 2 - std::fabs(fm),
                     tilt = (std::fabs(fb) - std::fabs(fa)) / 2;
        if (!(bend > 0) || std::fabs(tilt) >= 2 * bend || std::fabs(fm) - tilt * tilt / (4 * bend) > 0.25 * low)
            return NAN;
        for (int step = 0; step < 60; ++step) {
            const double p = a + (b - a) * 0.382, q = a + (b - a) * 0.618;
            if (!(p > a && q > p && b > q)) break;
            if (std::fabs(number(guard, p)) <= std::fabs(number(guard, q))) b = q;
            else a = p;
        }
        const double at = a + (b - a) / 2;
        return std::fabs(number(guard, at)) <= 1e-12 * (std::fabs(fa) + std::fabs(fb)) ? at : NAN;
    }

    // Where the curve breaks between two neighbours, NAN when it does not.
    double breakBetween(const Point& left, const Point& right) {
        if (std::isnan(left.y) || std::isnan(right.y)) return NAN;   // interrupted already
        const double middle = left.x + (right.x - left.x) / 2;
        for (const auto& guard : _guards) {
            const double fa = number(guard, left.x), fm = number(guard, middle), fb = number(guard, right.x);
            for (const double at : {zero(guard, left.x, fa, middle, fm), zero(guard, middle, fm, right.x, fb),
                                    touch(guard, left.x, fa, fm, right.x, fb)})
                if (!std::isnan(at) && breaksAt(at, left, right)) return at;
        }
        return search(left, right);
    }
    // For what no guard knows, by the values alone: goes to where they change the most.
    double search(const Point& left, const Point& right) {
        double x[5] = {left.x, 0, left.x + (right.x - left.x) / 2, 0, right.x};
        double y[5] = {left.y, 0, value(x[2]), 0, right.y};
        if (std::isnan(y[2])) return x[2];
        const double size = std::fabs(y[4] - y[0]), bend = std::fabs(y[2] - (y[0] / 2 + y[4] / 2));
        // Near a straight line: nothing to look for.
        if (bend <= 0.25 * size || bend <= 1e-9 * (std::fabs(y[0]) + std::fabs(y[4]))) return NAN;
        for (int step = 0; step < 40; ++step) {
            for (const int i : {1, 3}) {
                x[i] = x[i - 1] + (x[i + 1] - x[i - 1]) / 2;
                if (!(x[i] > x[i - 1] && x[i] < x[i + 1])) return NAN;
                y[i] = value(x[i]);
                if (std::isnan(y[i])) return x[i];
            }
            int at = 0;   // the two neighbours with the largest difference
            for (int i = 1; i < 4; ++i)
                if (std::fabs(y[i + 1] - y[i]) > std::fabs(y[at + 1] - y[at])) at = i;
            // A pole is beside the larger one, on either side of it.
            if (std::fabs(y[at + 1]) > std::fabs(y[at])) ++at;
            const int from = std::clamp(at - 1, 0, 2);
            const double nextX[] = {x[from], x[from + 1], x[from + 2]}, nextY[] = {y[from], y[from + 1], y[from + 2]};
            for (int i = 0; i < 3; ++i) {
                x[2 * i] = nextX[i];
                y[2 * i] = nextY[i];
            }
            if (step == 8 && std::fabs(y[4] - y[2]) + std::fabs(y[2] - y[0]) < 0.02 * (size + bend)) return NAN;
        }
        return breaksAt(x[2], left, right) ? x[2] : NAN;
    }

    // Adds points until the line between two neighbours is within the tolerance at three
    // places. All the lines get the same number of halvings, so a pole cannot take the
    // whole room. False: the room ended first.
    bool refine() {
        const double distance = (_op.range.to - _op.range.from) / (_op.range.points - 1);
        std::vector<char> open(_points.size(), 1);   // the line that ends at this point
        for (bool more = true; more;) {
            more = false;
            std::vector<Point> next;
            std::vector<char> nextOpen;
            size_t room = _context.limits.samplePoints - _points.size();
            for (size_t i = 0; i < _points.size(); ++i) {
                Point right = _points[i];
                if (i && open[i]) {
                    const Point& left = _points[i - 1];
                    double middle = left.x + (right.x - left.x) / 2;
                    if (right.broken()) {
                        // The line with a break gets its ends near the break and is then
                        // done. Not nearer: beside a pole every step needs many points.
                        const double gap = distance / 64;
                        if (right.cut - left.x > 2 * gap) middle = right.cut - gap;
                        else if (right.x - right.cut > 2 * gap) middle = right.cut + gap;
                        else open[i] = 0;
                    }
                    if (!open[i]) {
                    } else if (!(middle > left.x && middle < right.x)) {
                        // No number between them, and still a step: the curve jumps here.
                        if (_op.findBreaks && std::fabs(right.y - left.y) > _op.tolerance) right.cut = right.x;
                        open[i] = 0;
                    } else if (std::isnan(left.y) && std::isnan(right.y)) {
                        open[i] = 0;
                    } else if (const double y = value(middle); close(left, right, middle, y)) {
                        open[i] = 0;
                    } else {
                        if (!room) return false;
                        --room;
                        Point added{middle, y};
                        if (right.broken() && right.cut <= middle) std::swap(added.cut, right.cut);
                        next.push_back(added);
                        nextOpen.push_back(1);
                        more = true;
                    }
                }
                next.push_back(right);
                nextOpen.push_back(open[i]);
            }
            _points = std::move(next);
            open = std::move(nextOpen);
        }
        return true;
    }
    bool close(const Point& left, const Point& right, double x, double y) {
        const double distance = (_op.range.to - _op.range.from) / (_op.range.points - 1);
        // One end without a value: nothing is drawn, but where the curve ends is looked
        // for until the gap is a thousandth of the distance between two points.
        if (std::isnan(left.y) || std::isnan(right.y)) return right.x - left.x <= distance / 1000;
        if (right.broken()) return false;
        const auto off = [&](double at, double value) {
            const double part = (at - left.x) / (right.x - left.x);
            return !(std::fabs(value - (left.y * (1 - part) + right.y * part)) <= _op.tolerance);
        };
        if (off(x, y)) return false;
        // A wave can cross the line exactly in the middle.
        for (const double part : {0.29, 0.81}) {
            const double other = left.x + part * (right.x - left.x);
            if (off(other, value(other))) return false;
        }
        return true;
    }

    const SampleOp& _op;
    const EvaluationContext& _context;
    const std::chrono::steady_clock::time_point _start = std::chrono::steady_clock::now();
    CompiledExpression _handle;
    std::vector<CompiledExpression> _guards;
    std::vector<Point> _points;
};

MathResult grid(const SampleOp& op, const EvaluationContext& context) {
    const auto start = std::chrono::steady_clock::now();
    auto& engine = GiacEngine::instance();
    const auto handle = engine.compileNumeric2D(withValues(plain(op.expression, context, false), context).c_str(),
                                                op.variable.c_str(), op.secondVariable.c_str(), context.angle);
    accept(handle);
    SampleGrid out;
    out.rows = op.secondRange.points;
    out.columns = op.range.points;
    out.xFrom = op.range.from;
    out.xTo = op.range.to;
    out.yFrom = op.secondRange.from;
    out.yTo = op.secondRange.to;
    out.values.reserve(size_t(out.rows) * out.columns);
    for (uint32_t row = 0; row < out.rows; ++row)
        for (uint32_t column = 0; column < out.columns; ++column) {
            if (std::chrono::steady_clock::now() - start > std::chrono::milliseconds(context.limits.timeMs))
                refuse(MathErrorCode::Timeout);
            double value = NAN;
            const bool real = engine.evaluateNumeric2D(handle, sampleAt(op.range, uint16_t(column)),
                                                       sampleAt(op.secondRange, uint16_t(row)), value, context.angle);
            out.values.push_back(real && std::isfinite(value) ? value : NAN);
        }
    MathResult done = result(MathErrorCode::None, {});
    done.payload = std::move(out);
    return done;
}

MathResult calculus(CalculusOperation operation, const MathExpression& expression, const std::string& variable,
                    CalculusDetails details, std::vector<const MathExpression*> bounds,
                    const EvaluationContext& context) {
    details.realOnly = context.domain == SolveDomainPolicy::RealOnly;
    CalculusRequest request;
    request.operation = operation;
    request.expression = plain(expression, context);
    request.variable = variable;
    bounds.push_back(&expression);
    prepare(context, bounds, {variable});
    auto r = GiacEngine::instance().calculus(request, details, context.angle);
    if (!r.ok()) refuse(r.status, r.diagnostic);
    Found value;
    value.exactText = std::move(r.exactText);
    value.approximateText = std::move(r.approximateText);
    value.diagnostic = std::move(r.diagnostic);
    value.hasDouble = r.hasDouble;
    value.unevaluated = r.unevaluated;
    value.tree = std::move(r.tree);
    if (r.hasApproximateTree) value.approximateTree = std::move(r.approximateTree);
    else value.approximateTree.fallbackReason = EngineFallbackReason::UnsupportedType;
    const bool named = mentions(value.tree, variable);
    std::vector<Found> items;
    items.push_back(allowed(std::move(value), context));
    auto out = values(std::move(items), context);
    // 5*red is right as a tree, but its text in a new expression would be 5*63488.
    auto& reuse = std::get<Values>(out.payload).items[0].reuse;
    if (named && reuse == ResultReusePolicy::FullyRoundTrippable && !GiacEngine::instance().readsAsName(variable))
        reuse = ResultReusePolicy::DisplayOnly;
    return out;
}

}  // namespace

MathResult GiacMathEngine::evaluate(const EvaluateOp& op, const EvaluationContext& context) {
    return guarded(context, [&] {
        const auto pair = CalculationEngine::coordinates(op.expression.get());
        std::vector<Found> items;
        prepare(context, {&op.expression});
        if (hasUnit(op.expression, context)) {
            items.push_back(withUnit(op.expression.get(), context));
            return values(std::move(items), context);
        }
        if (!pair) {
            items.push_back(allowed(evaluated(written(op.expression.get(), context), context.angle, context.domain),
                                    context));
            return values(std::move(items), context);
        }
        // The plane has real coordinates.
        auto& engine = GiacEngine::instance();
        const auto real = [&](const std::string& text) {
            if (!engine.realNumber(text, context.angle)) refuse(MathErrorCode::InvalidDomain, "not a real number");
        };
        for (const auto& given : pair.given) real(evaluated(written(given.get(), context), context.angle, context.domain).exactText);
        for (const auto& value : pair.values) {
            items.push_back(evaluated(written(value.get(), context), context.angle, context.domain));
            real(items.back().exactText);
        }
        if (pair.polar && context.angle == vpam::AngleMode::DEG) {
            const auto whole = CalculationEngine::wholeAngle(items[1].exactText);
            if (!whole.empty()) items[1] = evaluated(whole, context.angle, context.domain);
        }
        return values(std::move(items), context);
    });
}

MathResult GiacMathEngine::transform(const TransformOp& op, const EvaluationContext& context) {
    return guarded(context, [&] {
        const auto text = plain(op.expression, context);
        prepare(context, {&op.expression});
        std::vector<Found> items;
        items.push_back(allowed(found(GiacEngine::instance().transformStructured(op.transform, text.c_str(),
                                                                                 context.angle, context.domain)),
                                context));
        return values(std::move(items), context);
    });
}

MathResult GiacMathEngine::solve(const SolveOp& op, const EvaluationContext& context) {
    return guarded(context, [&] {
        auto& engine = GiacEngine::instance();
        std::vector<SolveEquation> equations;
        std::vector<const MathExpression*> used;
        size_t bytes = 0;
        bool polynomials = true;
        for (const auto& [left, right] : op.equations) {
            equations.push_back({plain(left, context), plain(right, context)});
            used.insert(used.end(), {&left, &right});
            bytes += equations.back().lhs.size() + equations.back().rhs.size();
            polynomials = polynomials && polynomial(equations.back().lhs, op.unknowns) &&
                          polynomial(equations.back().rhs, op.unknowns);
        }
        if (bytes > context.limits.inputBytes) refuse(MathErrorCode::InputTooLarge);
        prepare(context, used, op.unknowns);
        const bool single = equations.size() == 1;
        auto raw = single ? engine.solveStructured(equations[0], op.unknowns[0], context.domain, context.angle)
                          : engine.solveSystemStructured(equations, op.unknowns, context.domain, context.angle);
        std::shared_ptr<const MathSteps> steps;
        if (op.withSteps && raw.ok()) {
            tutor::Snapshot snapshot;
            snapshot.engineGeneration = engine.generation();
            snapshot.complex = context.domain == SolveDomainPolicy::RealAndComplex;
            snapshot.degrees = context.angle == vpam::AngleMode::DEG;
            for (const auto& equation : equations) snapshot.authored.push_back({equation.lhs, equation.rhs});
            for (const auto& name : op.unknowns) snapshot.variables.push_back(name);
            auto derivation = engine.explainEquations(snapshot, raw);
            if (derivation.status == tutor::Status::Complete)
                steps = std::make_shared<const MathSteps>(std::move(derivation));
        }
        // "Every x" of one equation, and "these are all" of a system, are sure only for
        // polynomials: x/x = 1 is not true for 0.
        const bool sure = polynomials || (single && raw.setKind != SolutionSetKind::AllValues);
        if (!single && raw.setKind == SolutionSetKind::AllValues) raw.setKind = SolutionSetKind::Unsupported;
        auto out = rootSet(std::move(raw), context, sure);
        std::get<RootSet>(out.payload).steps = std::move(steps);
        return out;
    });
}

MathResult GiacMathEngine::differentiate(const DerivativeOp& op, const EvaluationContext& context) {
    return guarded(context, [&] {
        CalculusDetails details;
        if (op.at) details.at = plain(op.at, context);
        return calculus(CalculusOperation::Differentiate, op.expression, op.variable, details, {&op.at}, context);
    });
}

MathResult GiacMathEngine::integrate(const IntegralOp& op, const EvaluationContext& context) {
    return guarded(context, [&] {
        CalculusDetails details;
        if (op.lower) {
            details.lower = plain(op.lower, context);
            details.upper = plain(op.upper, context);
        }
        return calculus(CalculusOperation::IntegrateIndefinite, op.expression, op.variable, details,
                        {&op.lower, &op.upper}, context);
    });
}

MathResult GiacMathEngine::sample(const SampleOp& op, const EvaluationContext& context) {
    return guarded(context, [&] { return op.secondVariable.empty() ? Curve(op, context).samples() : grid(op, context); });
}

}  // namespace numos::api
