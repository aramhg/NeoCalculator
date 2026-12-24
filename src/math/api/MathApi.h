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
 * reachable from here. MathEngines.h holds the side the worker calls.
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
#include "../giac/EngineContracts.h"
#include "../tutor/Derivation.h"
#include "MathTypes.h"

namespace numos::api {

// ── Expression and value ────────────────────────────────────────────────

/// A deep copy that nobody changes. Never draw it: MathCanvas writes into the
/// nodes it draws, even through a const pointer.
using MathExpression = std::shared_ptr<const vpam::MathNode>;
inline MathExpression freeze(const vpam::MathNode& authored) {
    return MathExpression(vpam::cloneNode(&authored));
}

struct MathValue {
    EngineResultNode tree;
    quantity::Owned quantity;   // unit and uncertainty, null for a plain value
};

// ── Context ─────────────────────────────────────────────────────────────

enum class AnswerMode : uint8_t {
    Auto,          // exact, with an approximation when it adds something
    Exact,         // never replaced by a double
    Approximate    // from the exact answer when there is one
};

struct VariableValue {
    char name = 0;              // A-F, M, vpam::VAR_ANS, vpam::VAR_PREANS
    std::string exactText;      // canonical exact value
    vpam::ExactVal scalar;      // the same value for numeric engines
    bool scalarIsExact = false;
    ResultPresentation presentation = ResultPresentation::Canonical;
    quantity::Owned quantity;
};
struct VariableSnapshot {
    std::vector<VariableValue> values;   // x, y and z stay free symbols
};

struct EvaluationLimits {
    uint32_t inputBytes = enginecontract::kMaxSourceBytes;
    uint16_t inputNodes = enginecontract::kMaxTreeNodes;
    uint16_t resultNodes = enginecontract::kMaxResultNodes;
    uint32_t timeMs = 0;        // 0: no limit
    uint32_t memoryBytes = 0;   // 0: no limit
};

struct EvaluationContext {
    vpam::AngleMode angle = vpam::AngleMode::DEG;
    SolveDomainPolicy domain = SolveDomainPolicy::RealOnly;
    AnswerMode mode = AnswerMode::Auto;
    uint8_t digits = 12;        // of an approximate answer, not of its display
    std::shared_ptr<const VariableSnapshot> variables;
    EvaluationLimits limits;
};

// ── Operations ──────────────────────────────────────────────────────────

struct EvaluateOp {
    MathExpression expression;
};
struct TransformOp {
    AlgebraTransform transform = AlgebraTransform::Simplify;
    MathExpression expression;
};
struct SolveOp {
    std::vector<std::pair<MathExpression, MathExpression>> equations;
    std::vector<std::string> unknowns;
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
    MathExpression lower, upper;   // both null: an antiderivative
};
struct SampleRange {
    double from = 0.0, to = 0.0;
    uint16_t points = 0;
};
struct SampleOp {
    MathExpression expression;
    std::string variable = "x";
    SampleRange range;
    std::string secondVariable;    // empty: a curve, otherwise a grid
    SampleRange secondRange;
    double tolerance = 0.0;        // 0: evenly spaced points only
    bool findBreaks = true;
};
using Operation = std::variant<EvaluateOp, TransformOp, SolveOp,
                               DerivativeOp, IntegralOp, SampleOp>;

using RequestId = uint64_t;        // 0: the service did not accept the request
using ClientId = uint16_t;         // one per open application

struct EvaluationRequest {
    ClientId client = 0;
    EvaluationContext context;
    Operation operation;
};

// ── Result ──────────────────────────────────────────────────────────────

/// Did the calculation run? Undefined and infinity are values, not errors.
enum class MathStatus : uint8_t {
    Success,
    Unsupported,
    InvalidInput,
    DomainError,
    EvaluationFailed,   // the engine refused; its reason is only a text
    ResourceLimit,
    Cancelled,
    InternalError
};

/// Is this the whole answer? Meaningful after Success.
enum class Completeness : uint8_t {
    Complete,
    Unevaluated,        // a valid expression the engine left as it was
    Conditional,        // holds under RootSet::restrictions
    Partial,            // some roots or points are missing
    TextOnly            // no tree; show the exact text
};

enum class EngineId : uint8_t { None, Giac, Numeric, Matrix, Statistics };

struct MathDiagnostics {
    std::string text;
    EngineFallbackReason fallback = EngineFallbackReason::None;
    quantity::Error quantity = quantity::Error::None;
    EngineId engine = EngineId::None;
    uint32_t elapsedMs = 0;
};

struct Answer {
    std::optional<MathValue> exact, approximate;
    std::string exactText, approximateText;
    ResultPresentation presentation = ResultPresentation::Canonical;
    ResultReusePolicy reuse = ResultReusePolicy::NonReusable;
};
struct Values {
    std::vector<Answer> items;     // one; two for Pol( and Rec(
};
struct RootSet {
    SolutionSetKind kind = SolutionSetKind::Unsupported;
    std::vector<StructuredSolutionGroup> groups;
    std::vector<StructuredPeriodicFamily> families;
    std::vector<PeriodicRestriction> restrictions;
    std::vector<SolveBinding> bindings;   // variables the answer depends on
    std::string exactText;
    std::shared_ptr<const tutor::Derivation> steps;   // SolveOp::withSteps
};
struct Samples {
    std::vector<double> x, y;      // NaN where the function has no value
    std::vector<double> grid;      // rows of G(x, y)
    std::vector<uint32_t> breaks;  // no line between points i - 1 and i
};

struct MathResult {
    RequestId id = 0;
    ClientId client = 0;
    MathStatus status = MathStatus::InternalError;
    Completeness completeness = Completeness::Complete;
    std::variant<std::monostate, Values, RootSet, Samples> payload;
    MathDiagnostics diagnostics;
};

// ── Service ─────────────────────────────────────────────────────────────

/// Called by the UI task only.
class IMathService {
public:
    virtual ~IMathService() = default;
    virtual RequestId submit(EvaluationRequest request) = 0;
    /// A cancelled request still gets one result, with status Cancelled.
    virtual void cancel(RequestId id) = 0;
    /// The application closes: its requests and unread results are dropped.
    virtual void close(ClientId client) = 0;
    virtual bool poll(ClientId client, MathResult& out) = 0;
};

} // namespace numos::api
