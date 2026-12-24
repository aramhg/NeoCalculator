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

#include <algorithm>
#include <cmath>
#include <new>
#include <type_traits>

namespace numos::api {
namespace {

// A request and its result travel through the queues by move, and a request
// can be repeated, so both are plain owning values.
static_assert(std::is_nothrow_move_constructible_v<EvaluationRequest>);
static_assert(std::is_copy_constructible_v<EvaluationRequest>);
static_assert(std::is_nothrow_move_constructible_v<MathResult>);
static_assert(std::is_nothrow_move_assignable_v<MathResult>);
static_assert(std::is_copy_constructible_v<MathResult>);

// The worker can neither edit the expression nor the variables.
static_assert(std::is_const_v<MathExpression::element_type>);
static_assert(std::is_const_v<
    decltype(EvaluationContext::variables)::element_type>);

// Applications see only the service.
static_assert(std::is_abstract_v<IMathService>);

// The tree keeps Unsupported last: diagnostics are sized by it.
static_assert(static_cast<unsigned>(EngineNodeKind::Unsupported) == 28);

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

bool filled(const EvaluationLimits& l) {
    return l.inputBytes && l.inputNodes && l.inputDepth && l.resultNodes &&
           l.resultDepth && l.timeMs && l.memoryBytes;
}

bool filled(const SampleRange& range) {
    return std::isfinite(range.from) && std::isfinite(range.to) &&
           range.from < range.to && range.points >= 2;
}

struct Valid {
    bool operator()(const EvaluateOp& op) const { return bool(op.expression); }
    bool operator()(const TransformOp& op) const { return bool(op.expression); }
    bool operator()(const SolveOp& op) const {
        if (op.equations.empty() || op.unknowns.empty()) return false;
        for (const auto& equation : op.equations)
            if (!equation.first || !equation.second) return false;
        for (auto it = op.unknowns.begin(); it != op.unknowns.end(); ++it)
            if (it->empty() || std::find(op.unknowns.begin(), it, *it) != it) return false;
        return true;
    }
    bool operator()(const DerivativeOp& op) const {
        return op.expression && !op.variable.empty();
    }
    bool operator()(const IntegralOp& op) const {
        return op.expression && !op.variable.empty() && !op.lower == !op.upper;
    }
    bool operator()(const SampleOp& op) const {
        return op.expression && !op.variable.empty() && filled(op.range) &&
               std::isfinite(op.tolerance) && op.tolerance >= 0.0 &&
               (op.secondVariable.empty() ||
                (op.secondVariable != op.variable && filled(op.secondRange)));
    }
};

bool valid(const VariableSnapshot& snapshot) {
    const auto& values = snapshot.values;
    for (auto it = values.begin(); it != values.end(); ++it) {
        if (!it->name || (it->exactText.empty() && !it->quantity)) return false;
        if (it->scalarIsExact && (!it->scalar.ok || it->scalar.approximate)) return false;
        if (std::any_of(values.begin(), it,
                        [&](const VariableValue& other) { return other.name == it->name; }))
            return false;
    }
    return true;
}

// A value or NaN; an infinity is not a point.
bool points(const std::vector<double>& values) {
    return std::none_of(values.begin(), values.end(), [](double v) { return std::isinf(v); });
}

struct Agrees {
    Completeness completeness;

    bool operator()(std::monostate) const { return false; }
    bool operator()(const Values& values) const {
        if (values.items.empty() || completeness == Completeness::Conditional ||
            completeness == Completeness::Partial)
            return false;
        bool textOnly = false;
        for (const auto& item : values.items) {
            if (item.exact || item.approximate) continue;
            if (item.exactText.empty()) return false;
            textOnly = true;
        }
        return textOnly == (completeness == Completeness::TextOnly);
    }
    bool operator()(const RootSet& set) const {
        const bool groups = !set.groups.empty(), families = !set.families.empty();
        if (completeness == Completeness::Unevaluated) return false;
        if (completeness == Completeness::TextOnly) return !set.exactText.empty();
        if (completeness == Completeness::Complete && !set.restrictions.empty()) return false;
        if (completeness == Completeness::Conditional && set.restrictions.empty()) return false;
        switch (set.kind) {
            case SolutionSetKind::Solutions:
                return !families && (groups || completeness == Completeness::Partial);
            case SolutionSetKind::Periodic: return families && !groups;
            case SolutionSetKind::NoSolution:
            case SolutionSetKind::AllValues:
                return !groups && !families && completeness != Completeness::Partial;
            case SolutionSetKind::Unsupported: break;
        }
        return false;
    }
    bool operator()(const Samples& samples) const {
        const auto& x = samples.x;
        if (!sampled() || x.size() != samples.y.size() || !points(samples.y)) return false;
        if (x.empty() && completeness == Completeness::Complete) return false;
        for (size_t i = 0; i < x.size(); ++i)
            if (!std::isfinite(x[i]) || (i && x[i] <= x[i - 1])) return false;
        uint32_t previous = 0;
        for (const uint32_t index : samples.breaks) {
            if (index <= previous || index >= x.size()) return false;
            previous = index;
        }
        return true;
    }
    bool operator()(const SampleGrid& grid) const {
        // Every place of a grid has a meaning, so a grid is never Partial.
        return completeness == Completeness::Complete && grid.rows >= 2 && grid.columns >= 2 &&
               grid.values.size() == size_t(grid.rows) * grid.columns &&
               std::isfinite(grid.xFrom) && std::isfinite(grid.xTo) && grid.xFrom < grid.xTo &&
               std::isfinite(grid.yFrom) && std::isfinite(grid.yTo) && grid.yFrom < grid.yTo &&
               points(grid.values);
    }

private:
    bool sampled() const {
        return completeness == Completeness::Complete || completeness == Completeness::Partial;
    }
};

} // namespace

Frozen freeze(const vpam::MathNode& authored, const EvaluationLimits& limits) noexcept {
    // cloneNode() recurses without a limit and throws when memory ends. It
    // would skip a node it cannot make, so the copy is counted as well.
    TreeSize source{limits};
    if (!source.fits(authored)) return {nullptr, MathStatus::ResourceLimit};
    try {
        MathExpression copy(vpam::cloneNode(&authored));
        TreeSize copied{limits};
        if (!copy || !copied.fits(*copy) || copied.nodes != source.nodes ||
            copied.operators != source.operators)
            return {nullptr, MathStatus::InternalError};
        return {std::move(copy), MathStatus::Success};
    } catch (const std::bad_alloc&) {
        return {nullptr, MathStatus::ResourceLimit};
    } catch (...) {
        return {nullptr, MathStatus::InternalError};
    }
}

MathStatus validate(const EvaluationRequest& request) noexcept {
    const auto& context = request.context;
    const bool ok = filled(context.limits) && context.digits >= 1 && context.digits <= 15 &&
                    (!context.variables || valid(*context.variables)) &&
                    std::visit(Valid{}, request.operation);
    return ok ? MathStatus::Success : MathStatus::InvalidInput;
}

bool consistent(const MathResult& result) noexcept {
    if (result.status != MathStatus::Success)
        return std::holds_alternative<std::monostate>(result.payload);
    return std::visit(Agrees{result.completeness}, result.payload);
}

} // namespace numos::api
