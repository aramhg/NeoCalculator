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

// The context of Giac for this request. What Giac says about a value that it does not
// take is no part of the answer: the name is undefined then.
void prepare(const EvaluationContext& context, const std::vector<std::string>& names = {}) {
    std::string ignored;
    CalculationEngine::assignVariables(context.variables, context.angle, ignored);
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
            refuse(diagnostic == kNumberTooLarge ? MathErrorCode::ResultTooLarge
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
        if (!exactOnly && adds && !value.approximateText.empty())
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

Found evaluated(const std::string& text, vpam::AngleMode angle) {
    return found(GiacEngine::instance().evaluateStructured(text.c_str(), true, angle));
}

Found withUnit(const vpam::MathNode* root, const EvaluationContext& context) {
    using E = quantity::Error;
    auto analysis = quantity::evaluate(root, &context.variables, CalculationEngine::quantityOf, context.angle);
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
    auto out = evaluated(value.coefficient, vpam::AngleMode::RAD);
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

class Curve {
public:
    Curve(const SampleOp& op, const EvaluationContext& context)
        : _op(op), _context(context),
          _handle(GiacEngine::instance().compileNumeric(
              withValues(plain(op.expression, context, false), context).c_str(), op.variable.c_str(), true,
              context.angle)) {
        if (!_handle.valid()) refuse(MathErrorCode::UnsupportedOperation, _handle.diagnostic());
    }

    MathResult samples() {
        for (uint32_t i = 0; i < _op.range.points; ++i) {
            const double x = sampleAt(_op.range, uint16_t(i));
            _points.push_back({x, value(x), false});
        }
        if (_op.findBreaks)
            for (size_t i = 1; i < _points.size(); ++i) _points[i].broken = breakBetween(_points[i - 1], _points[i]);
        const bool reached = _op.tolerance == 0.0 || refine();
        Samples out;
        for (const auto& point : _points) {
            if (point.broken) out.breaks.push_back(uint32_t(out.x.size()));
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
        bool broken;   // no line from the point before it
    };

    double value(double x) {
        if (std::chrono::steady_clock::now() - _start > std::chrono::milliseconds(_context.limits.timeMs))
            refuse(MathErrorCode::Timeout);
        double y = NAN;
        // An infinity is a pole: the function has no value there.
        return GiacEngine::instance().evaluateNumeric(_handle, x, y, _context.angle) && std::isfinite(y) ? y : NAN;
    }

    // Does the curve jump between two neighbours? A jump does not get smaller when the
    // interval does, and the difference over a continuous piece does.
    bool breakBetween(const Point& left, const Point& right) {
        double a = left.x, b = right.x, fa = left.y, fb = right.y;
        if (std::isnan(fa) || std::isnan(fb)) return false;   // interrupted already
        double jump = 0.0;
        for (int step = 0; step < 48; ++step) {
            const double middle = a + (b - a) / 2;
            if (!(middle > a && middle < b)) break;
            const double fm = value(middle);
            if (std::isnan(fm)) return true;
            const double size = std::fabs(fb - fa), bend = std::fabs(fm - (fa / 2 + fb / 2));
            const double noise = 1e-9 * (std::fabs(fa) + std::fabs(fb) + std::fabs(fm));
            if (step == 0) {
                // Near a straight line: nothing to look for.
                if (bend <= 0.25 * size || bend <= noise) return false;
                jump = std::max(size, bend);
            }
            if (std::fabs(fm - fa) >= std::fabs(fb - fm)) {
                b = middle;
                fb = fm;
            } else {
                a = middle;
                fa = fm;
            }
            if (std::fabs(fb - fa) <= noise) return false;
        }
        return std::fabs(fb - fa) > 0.05 * jump;
    }

    // Adds points until the line between two neighbours is within the tolerance at three
    // places. All the lines get the same number of halvings, so a pole cannot take the
    // whole room. False: the room ended first.
    bool refine() {
        std::vector<char> open(_points.size(), 1);   // the line that ends at this point
        for (bool more = true; more;) {
            more = false;
            std::vector<Point> next;
            std::vector<char> nextOpen;
            size_t room = _context.limits.samplePoints - _points.size();
            for (size_t i = 0; i < _points.size(); ++i) {
                const Point right = _points[i];
                if (i && open[i] && !right.broken) {
                    const Point& left = _points[i - 1];
                    const double middle = left.x + (right.x - left.x) / 2;
                    if (middle > left.x && middle < right.x && !(std::isnan(left.y) && std::isnan(right.y))) {
                        const double y = value(middle);
                        if (!close(left, right, middle, y)) {
                            if (!room) return false;
                            --room;
                            next.push_back({middle, y, false});
                            nextOpen.push_back(1);
                            more = true;
                        } else {
                            open[i] = 0;
                        }
                    } else {
                        open[i] = 0;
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
        // One end without a value: nothing is drawn, but where the curve ends is looked
        // for until the gap is a thousandth of the distance between two points.
        if (std::isnan(left.y) || std::isnan(right.y))
            return right.x - left.x <= (_op.range.to - _op.range.from) / (_op.range.points - 1) / 1000;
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
    std::vector<Point> _points;
};

MathResult grid(const SampleOp& op, const EvaluationContext& context) {
    const auto start = std::chrono::steady_clock::now();
    auto& engine = GiacEngine::instance();
    const auto handle = engine.compileNumeric2D(withValues(plain(op.expression, context, false), context).c_str(),
                                                op.variable.c_str(), op.secondVariable.c_str(), context.angle);
    if (!handle.valid()) refuse(MathErrorCode::UnsupportedOperation, handle.diagnostic());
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
                    const CalculusDetails& details, const EvaluationContext& context) {
    CalculusRequest request;
    request.operation = operation;
    request.expression = plain(expression, context);
    request.variable = variable;
    prepare(context, {variable});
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
    std::vector<Found> items;
    items.push_back(std::move(value));
    return values(std::move(items), context);
}

}  // namespace

MathResult GiacMathEngine::evaluate(const EvaluateOp& op, const EvaluationContext& context) {
    return guarded(context, [&] {
        const auto pair = CalculationEngine::coordinates(op.expression.get());
        std::vector<Found> items;
        prepare(context);
        if (hasUnit(op.expression, context)) {
            items.push_back(withUnit(op.expression.get(), context));
            return values(std::move(items), context);
        }
        if (!pair) {
            items.push_back(evaluated(written(op.expression.get(), context), context.angle));
            return values(std::move(items), context);
        }
        // The plane has real coordinates.
        auto& engine = GiacEngine::instance();
        const auto real = [&](const std::string& text) {
            if (!engine.realNumber(text, context.angle)) refuse(MathErrorCode::InvalidDomain, "not a real number");
        };
        for (const auto& given : pair.given) real(evaluated(written(given.get(), context), context.angle).exactText);
        for (const auto& value : pair.values) {
            items.push_back(evaluated(written(value.get(), context), context.angle));
            real(items.back().exactText);
        }
        if (pair.polar && context.angle == vpam::AngleMode::DEG) {
            const auto whole = CalculationEngine::wholeAngle(items[1].exactText);
            if (!whole.empty()) items[1] = evaluated(whole, context.angle);
        }
        return values(std::move(items), context);
    });
}

MathResult GiacMathEngine::transform(const TransformOp& op, const EvaluationContext& context) {
    return guarded(context, [&] {
        const auto text = plain(op.expression, context);
        prepare(context);
        std::vector<Found> items;
        items.push_back(found(GiacEngine::instance().transformStructured(op.transform, text.c_str(), context.angle)));
        return values(std::move(items), context);
    });
}

MathResult GiacMathEngine::solve(const SolveOp& op, const EvaluationContext& context) {
    return guarded(context, [&] {
        auto& engine = GiacEngine::instance();
        std::vector<SolveEquation> equations;
        size_t bytes = 0;
        bool polynomials = true;
        for (const auto& [left, right] : op.equations) {
            equations.push_back({plain(left, context), plain(right, context)});
            bytes += equations.back().lhs.size() + equations.back().rhs.size();
            polynomials = polynomials && polynomial(equations.back().lhs, op.unknowns) &&
                          polynomial(equations.back().rhs, op.unknowns);
        }
        if (bytes > context.limits.inputBytes) refuse(MathErrorCode::InputTooLarge);
        prepare(context, op.unknowns);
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
        details.realOnly = context.domain == SolveDomainPolicy::RealOnly;
        return calculus(CalculusOperation::Differentiate, op.expression, op.variable, details, context);
    });
}

MathResult GiacMathEngine::integrate(const IntegralOp& op, const EvaluationContext& context) {
    return guarded(context, [&] {
        CalculusDetails details;
        if (op.lower) {
            details.lower = plain(op.lower, context);
            details.upper = plain(op.upper, context);
        }
        return calculus(CalculusOperation::IntegrateIndefinite, op.expression, op.variable, details, context);
    });
}

MathResult GiacMathEngine::sample(const SampleOp& op, const EvaluationContext& context) {
    return guarded(context, [&] { return op.secondVariable.empty() ? Curve(op, context).samples() : grid(op, context); });
}

}  // namespace numos::api
