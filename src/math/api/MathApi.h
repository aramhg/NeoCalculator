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
 * MathApi.h: the only math header an application needs.
 *
 * The UI task submits a request that owns everything it refers to and later
 * polls for its result. No engine, no LVGL object and no global setting is
 * reachable from here. engines/MathEngines.h holds the side the worker calls.
 */

#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "../AngleMode.h"
#include "../ExactVal.h"
#include "../MathAST.h"
#include "../Quantity.h"
#include "MathLimits.h"
#include "MathTypes.h"

namespace numos::tutor { struct Derivation; }

namespace numos::api {

// ── Status ──────────────────────────────────────────────────────────────

/// Did the calculation run? Undefined and infinity are values, not errors.
enum class MathStatus : uint8_t {
    Success,
    Unsupported,
    InvalidInput,
    DomainError,
    EvaluationFailed,   // the engine refused; its reason is only a text
    ResourceLimit,      // a limit of the request, or no memory
    Cancelled,
    InternalError
};

// ── Limits ──────────────────────────────────────────────────────────────

/// Every limit is finite and zero is invalid: a test that needs more room
/// passes a large number. Time and memory are first values, to be measured on
/// the board. Reaching any limit gives ResourceLimit.
struct EvaluationLimits {
    uint32_t inputBytes = limits::kMaxSourceBytes;   // serialized for an engine
    uint16_t inputNodes = limits::kMaxTreeNodes;     // operators do not count
    uint16_t inputDepth = limits::kMaxTreeDepth;     // rows do not count
    uint16_t resultNodes = limits::kMaxResultNodes;  // of one result tree
    uint16_t resultDepth = limits::kMaxResultDepth;
    uint32_t timeMs = 10000;
    uint32_t memoryBytes = 8u << 20;
};

// ── Expression and value ────────────────────────────────────────────────

/// A deep copy that nobody changes. Never draw it: MathCanvas writes into the
/// nodes it draws, even through a const pointer.
using MathExpression = std::shared_ptr<const vpam::MathNode>;

/// The expression is set only when the status is Success.
struct Frozen {
    MathExpression expression;
    MathStatus status = MathStatus::InternalError;
};
/// ResourceLimit: too deep, too large or no memory. Never a partial copy.
Frozen freeze(const vpam::MathNode& authored, const EvaluationLimits& limits = {}) noexcept;

struct MathValue {
    EngineResultNode tree;
    quantity::Owned quantity;   // unit and uncertainty, null for a plain value
};

// ── Context ─────────────────────────────────────────────────────────────

enum class AnswerMode : uint8_t {
    Auto,          // exact, with an approximation when it adds something
    Exact,         // no approximation is made
    Approximate    // an approximation too, made from the exact answer
};

struct VariableValue {
    char name = 0;              // A-F, M, vpam::VAR_ANS, vpam::VAR_PREANS
    std::string exactText;      // the value; the scalar only repeats it
    vpam::ExactVal scalar;      // for numeric engines, often rounded
    bool scalarIsExact = false; // false: exact work reads exactText
    quantity::Owned quantity;   // exact coefficient text, unit, uncertainty
};
/// Each name at most once. x, y and z stay free symbols.
struct VariableSnapshot {
    std::vector<VariableValue> values;
};

/// The settings at the moment of the request. The service moves the request in,
/// so a later change of a setting or a variable cannot reach it.
struct EvaluationContext {
    vpam::AngleMode angle = vpam::AngleMode::DEG;
    SolveDomainPolicy domain = SolveDomainPolicy::RealOnly;
    AnswerMode mode = AnswerMode::Auto;
    uint8_t digits = 12;        // 1-15, of an approximate answer, not of its display
    std::shared_ptr<const VariableSnapshot> variables;   // null: none is set
    EvaluationLimits limits;
};

// ── Operations ──────────────────────────────────────────────────────────
// Expressions and names are required unless a comment says otherwise.

struct EvaluateOp {
    MathExpression expression;
};
struct TransformOp {
    AlgebraTransform transform = AlgebraTransform::Simplify;
    MathExpression expression;
};
struct SolveOp {
    std::vector<std::pair<MathExpression, MathExpression>> equations;   // left, right
    std::vector<std::string> unknowns;                                  // all different
    bool withSteps = false;
};
struct DerivativeOp {
    MathExpression expression;
    std::string variable = "x";
    MathExpression at;             // null: the derivative as a function
};
struct IntegralOp {
    MathExpression expression;
    std::string variable = "x";
    MathExpression lower, upper;   // both null: an antiderivative; one: invalid
};
/// Finite, from < to. Both ends are points.
struct SampleRange {
    double from = 0.0, to = 0.0;
    uint16_t points = 0;           // at least 2
};
struct SampleOp {
    MathExpression expression;
    std::string variable = "x";
    SampleRange range;
    std::string secondVariable;    // empty: a curve, and secondRange is unused
    SampleRange secondRange;
    double tolerance = 0.0;        // 0: evenly spaced points only; curves only
    bool findBreaks = true;        // curves only
};
using Operation = std::variant<EvaluateOp, TransformOp, SolveOp,
                               DerivativeOp, IntegralOp, SampleOp>;

using RequestId = uint64_t;        // 0: the service did not accept the request
using ClientId = uint32_t;         // one per opening of an application, never 0

struct EvaluationRequest {
    ClientId client = 0;
    EvaluationContext context;
    Operation operation;
};

/// Success, or InvalidInput for a request that breaks a rule above. The worker
/// asks before it calls an engine.
MathStatus validate(const EvaluationRequest& request) noexcept;

// ── Result ──────────────────────────────────────────────────────────────

/// How much of the answer is here? Meaningful after Success.
enum class Completeness : uint8_t {
    Complete,           // everything, without conditions
    Unevaluated,        // a valid expression the engine left as it was
    Conditional,        // everything, but under RootSet::restrictions
    Partial,            // some roots or points are missing
    TextOnly            // some answer has no tree; show its exact text
};

struct MathDiagnostics {
    std::string text;            // after Success a warning, otherwise the reason
    EngineFallbackReason treeFallback = EngineFallbackReason::None;   // of TextOnly
    quantity::Error quantity = quantity::Error::None;
    bool alternativeMethod = false;   // the usual method failed, another answered
    uint32_t elapsedMs = 0;
};

/// exact is set whenever the engine found it, in every AnswerMode.
/// approximate may be absent. It is the same value rounded to the digits of the
/// request, and it never takes the place of a missing exact value.
/// The texts are printed from the values. Only TextOnly has a text alone.
struct Answer {
    std::optional<MathValue> exact, approximate;
    std::string exactText, approximateText;
    ResultReusePolicy reuse = ResultReusePolicy::NonReusable;
};
struct Values {
    std::vector<Answer> items;     // one; two for Pol( and Rec(
};

/// Worked steps, opaque here. Only a view that draws them includes
/// tutor/Derivation.h.
using MathSteps = tutor::Derivation;

/// Each member answers one question, and Completeness says whether the set is
/// whole. After Success the kind is Unsupported only for TextOnly. A search that
/// found nothing and proved nothing is Solutions, no groups, Partial.
struct RootSet {
    SolutionSetKind kind = SolutionSetKind::Unsupported;   // what kind of set
    std::vector<StructuredSolutionGroup> groups;       // Solutions: the roots
    std::vector<StructuredPeriodicFamily> families;    // Periodic: the families
    std::vector<PeriodicRestriction> restrictions;     // where the set holds
    std::vector<SolveBinding> bindings;                // variables it was made with
    std::string exactText;
    std::shared_ptr<const MathSteps> steps;            // SolveOp::withSteps
};

/// A curve. NaN in y means one thing: the function has no value there. A point
/// that was not calculated is left out and the result is Partial.
struct Samples {
    std::vector<double> x, y;      // the same size; x grows
    std::vector<uint32_t> breaks;  // i: no line from point i - 1 to point i;
                                   // growing, from 1 to size - 1
};
/// G(x, y) row by row: values[row * columns + column] at x of the column and
/// y of the row, both evenly spaced with the ends included. NaN as in Samples.
/// Never Partial: a grid that was not finished is not a Success.
struct SampleGrid {
    uint16_t rows = 0, columns = 0;
    double xFrom = 0.0, xTo = 0.0;   // column 0 and the last column
    double yFrom = 0.0, yTo = 0.0;   // row 0 and the last row
    std::vector<double> values;      // rows * columns
};

/// After Success the payload is the one the operation asks for: RootSet for
/// SolveOp, Samples or SampleGrid for SampleOp, Values for the others.
/// Otherwise it is empty.
struct MathResult {
    RequestId id = 0;
    ClientId client = 0;
    MathStatus status = MathStatus::InternalError;
    Completeness completeness = Completeness::Complete;
    std::variant<std::monostate, Values, RootSet, Samples, SampleGrid> payload;
    MathDiagnostics diagnostics;
};

/// Do status, completeness and payload agree by the rules above? The worker
/// publishes InternalError in place of a result that fails.
bool consistent(const MathResult& result) noexcept;

// ── Service ─────────────────────────────────────────────────────────────

/// Called by the UI task only. No call waits for a calculation.
///
/// The service, not the application, guarantees:
/// - an accepted request gives exactly one result while its client is open;
/// - a ClientId or RequestId is never used again until the calculator restarts.
class IMathService {
public:
    virtual ~IMathService() = default;

    /// A new client for every opening of an application, also of the same one.
    /// 0: there is no room for another client.
    virtual ClientId open() = 0;

    /// Drops the client's requests and unread results. After it returns nothing
    /// is delivered to this client, cancelled requests included. A calculation
    /// may still stop in the background; its result is dropped.
    virtual void close(ClientId client) = 0;

    /// 0 when the client is not open or the queue is full, and then no result
    /// follows. An invalid request is accepted and answered with InvalidInput.
    virtual RequestId submit(EvaluationRequest request) = 0;

    /// The one result of the request becomes Cancelled, even if another was
    /// ready but not read. No effect after it was read, twice, or after close.
    virtual void cancel(RequestId id) = 0;

    /// The next result of this client, false when there is none.
    virtual bool poll(ClientId client, MathResult& out) = 0;
};

} // namespace numos::api
