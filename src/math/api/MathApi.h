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
    EvaluationFailed,   // an engine tried and gave no answer
    ResourceLimit,      // a limit of the request, or no memory
    Cancelled,
    InternalError
};

/// Why, for a program: an application never reads MathDiagnostics::text to
/// decide something. New codes go to the end. The only pairs that exist:
///   Success            None
///   Unsupported        UnsupportedOperation
///   InvalidInput       ParseError, InvalidRequest
///   DomainError        DivisionByZero, InvalidDomain, QuantityMismatch
///   EvaluationFailed   ConvergenceFailure, EngineFailure
///   ResourceLimit      InputTooLarge, ResultTooLarge, OutOfMemory, Timeout
///   Cancelled          None
///   InternalError      InternalFailure
enum class MathErrorCode : uint8_t {
    None,
    ParseError,             // the expression is not complete
    InvalidRequest,         // the request breaks a rule of this header
    UnsupportedOperation,
    DivisionByZero,
    InvalidDomain,
    QuantityMismatch,       // see MathDiagnostics::quantity
    ConvergenceFailure,
    EngineFailure,          // the engine could not produce the answer; an
                            // answer that is only a text is a Success, TextOnly
    InputTooLarge,          // an expression over inputBytes, inputNodes, inputDepth
    ResultTooLarge,         // over samplePoints or resultBytes, asked for or found
    OutOfMemory,            // also over EvaluationLimits::engineBytes
    Timeout,
    InternalFailure
};
/// The status of a code by the table; None gives Success, so the one who
/// cancels sets Cancelled itself.
MathStatus statusOf(MathErrorCode code) noexcept;

// ── Limits ──────────────────────────────────────────────────────────────

/// Every limit is finite and zero is invalid: a test that needs more room
/// passes a large number. Time and memory are first values, to be measured on
/// the board. Going over a limit gives ResourceLimit, with two exceptions: a
/// result tree that is too large leaves its text (TextOnly), and points that a
/// tolerance adds stop at samplePoints (Partial).
///
/// inputNodes and inputDepth count what stands in the expression. A sign such as +
/// or = is not counted as a node, and a row, which only holds others, adds no depth.
/// So that neither is without a limit, an expression has at most 2 * inputNodes
/// signs, and at most 2 * inputDepth + 2 nodes one inside another with the rows.
struct EvaluationLimits {
    uint32_t inputBytes = limits::kMaxSourceBytes;   // serialized for an engine
    uint16_t inputNodes = limits::kMaxTreeNodes;     // see below
    uint16_t inputDepth = limits::kMaxTreeDepth;     // see below
    uint16_t resultNodes = limits::kMaxResultNodes;  // of one result tree
    uint16_t resultDepth = limits::kMaxResultDepth;
    uint32_t samplePoints = 320 * 240;   // size of a curve or a grid, not a budget

    // A budget, not a guarantee: looked at between the steps of a calculation, such as
    // the points of a curve. An engine may have no such steps, and then the calculation
    // goes on to its end and its answer is Success, not Timeout. The header of each
    // engine says what it does.
    uint32_t timeMs = 10000;

    // Guaranteed for every engine: no larger result is ever published. This is
    // the size of the content by withinResultBudget(), the same on every device,
    // not the heap it takes: spare capacity and the allocator come on top.
    uint32_t resultBytes = 2u << 20;

    // A budget, not a guarantee. An engine that counts its own allocations stops
    // over it with OutOfMemory; another engine ignores it, and then only the free
    // memory of the board is a limit. See IMathEngine::keepsMemoryBudget().
    uint32_t engineBytes = 8u << 20;
};

// ── Expression and value ────────────────────────────────────────────────

struct Frozen;

/// A deep copy that nobody may change: only freeze() makes one, so no other
/// pointer to its nodes exists. Copies of a MathExpression share the nodes.
/// The compiler protects only the root, because MathNode::child() and parent()
/// give nodes that are not const. Whoever reads the tree must not write into it.
/// Never draw it: MathCanvas writes into the nodes it draws, even through a
/// const pointer. A view draws a cloneNode() of it.
///
/// A default one is empty. * and -> need a filled one, so test it with bool
/// first; get() of an empty one is null. validate() refuses an empty expression
/// wherever an operation does not give it a meaning.
class MathExpression {
public:
    MathExpression() = default;
    explicit operator bool() const noexcept { return bool(node_); }
    const vpam::MathNode* get() const noexcept { return node_.get(); }
    const vpam::MathNode& operator*() const noexcept { return *node_; }
    const vpam::MathNode* operator->() const noexcept { return node_.get(); }

private:
    friend Frozen freeze(const vpam::MathNode&, const EvaluationLimits&) noexcept;
    std::shared_ptr<const vpam::MathNode> node_;
};

/// The expression is set only when there is no error.
struct Frozen {
    MathExpression expression;
    MathErrorCode error = MathErrorCode::InternalFailure;
};
/// InputTooLarge, OutOfMemory or InternalFailure. Never a partial copy.
Frozen freeze(const vpam::MathNode& authored, const EvaluationLimits& limits = {}) noexcept;

/// The quantity belongs to the whole value, never to one node of the tree. Null
/// means that no node has a unit. A matrix or a list whose elements have
/// different units cannot be written here: it is UnsupportedOperation, not a
/// value without units.
///
/// What every quantity here and in a variable keeps, and validate() and consistent()
/// check: a coefficient, role and provenance with a name, powers within
/// quantity::kExponentLimit, a meaning that is 0 or a known unit, a role of a
/// temperature exactly for a temperature, and an uncertainty with 1 to
/// scientific::kMaximumSources different sources in growing order, finite and not 0,
/// never beside Provenance::Exact. That the coefficient is a scalar, that the meaning
/// fits the dimension and that a source is a known constant is the duty of the
/// quantity code, the only one that makes these values.
struct MathValue {
    EngineResultNode tree;
    quantity::Owned quantity;   // unit and uncertainty
};

// ── Context ─────────────────────────────────────────────────────────────

/// What to do with the approximate value. The exact one is looked for and
/// returned in every mode.
enum class AnswerMode : uint8_t {
    Auto,          // made when it adds something to the exact value
    Exact,         // not made; every value and root needs an exact form
    Approximate    // always made: from the exact value when there is one,
                   // otherwise by a numeric method. Absent only when the answer
                   // is not a number, such as x + 1
};
/// When Exact finds no exact form for even one value, the whole request fails,
/// also if a number could be calculated:
///   UnsupportedOperation   no engine does this operation exactly
///   EngineFailure          an engine does, but not for this expression; a more
///                          exact code when the reason is known
///   the DomainError codes  the value does not exist in the domain
/// An exact tree has no Decimal node in any mode, because that is a double.
///
/// The modes are the same for a TransformOp, whose answer is an expression. Exact
/// gives an exact symbolic expression, no approximate form, and the codes above
/// when that is not possible. An expression that already has the form, such as a
/// polynomial without factors, is the answer: Success and Complete.

struct VariableValue {
    char name = 0;              // A-F, M, vpam::VAR_ANS, vpam::VAR_PREANS
    // The value, and the only source of it: the scalar repeats it and is made from it
    // by the one who makes the snapshot. It is written for the angle mode of the
    // request: a value stored in degrees, asin(1/3), is 180/pi*asin(1/3) in radians.
    // A rational number is written -12 or -12/7. A rounded one is written as C prints a
    // double: 0.5, 1.0, 1e+20, and -0 for the negative zero. Any other text that is
    // only a number, such as 1/0, 007, +5 or 1e5, is refused by validate(). For a text
    // that is an expression the maker of the snapshot answers. Empty only beside a
    // quantity.
    std::string exactText;
    // For numeric engines, one of three:
    //   scalarIsExact          the same value as exactText
    //   scalar.approximate     approxVal is the value, right to a few units in the last
    //                          place
    //   !scalar.ok             no real number that a double can hold: a complex one, a
    //                          matrix, 10^400; always so beside a quantity
    // validate() compares a rational text with the scalar, and refuses a rational
    // scalar beside any other text. That sqrt(2) and its scalar are the same number
    // only an engine can tell, so there the maker of the snapshot answers for it.
    // ExactVal::fromDouble() is none of them: it cuts to ten decimals, makes 0 of
    // 1e-12 and calls the result exact.
    vpam::ExactVal scalar;
    bool scalarIsExact = false;
    quantity::Owned quantity;   // exact coefficient text, unit, uncertainty
};
/// Each name at most once. x, y and z stay free symbols.
struct VariableSnapshot {
    std::vector<VariableValue> values;
};

/// The settings at the moment of the request. Everything here is a value of the
/// request, the variables too, so a change after submit() cannot reach it.
struct EvaluationContext {
    vpam::AngleMode angle = vpam::AngleMode::DEG;
    SolveDomainPolicy domain = SolveDomainPolicy::RealOnly;
    AnswerMode mode = AnswerMode::Auto;
    uint8_t digits = 12;        // 1-15, of an approximate answer, not of its display
    VariableSnapshot variables;
    EvaluationLimits limits;
};

// ── Operations ──────────────────────────────────────────────────────────
// Expressions and names are required. Only DerivativeOp::at, the bounds of
// IntegralOp and SampleOp::secondVariable may be empty, with the meaning given
// there.
//
// A name is a free name: ASCII letters, digits and _, not a digit first, at most
// limits::kMaxNameLength, not one of the constants and functions that unknownName() in
// MathNames.h lists (e, i, pi, infinity, sin) and not a stored variable, because A is
// replaced by its value. It need not stand in the expression: the derivative of 5 by x
// is 0. And other free names may stand there: they are parameters, x + a = 0 gives
// x = -a.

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
/// From 1 to limits::kMaxSolveEquations equations; more is InputTooLarge. From 1 to as
/// many unknowns as equations: with fewer equations than unknowns the roots are not a
/// list of groups, and a RootSet could not hold them. How large a system an engine
/// really solves in time is its own matter: it answers UnsupportedOperation or Timeout.
struct DerivativeOp {
    MathExpression expression;
    std::string variable = "x";
    MathExpression at;             // empty: the derivative as a function
};
struct IntegralOp {
    MathExpression expression;
    std::string variable = "x";
    MathExpression lower, upper;   // both empty: an antiderivative; one: invalid
};
/// Finite, from < to, and to - from is finite too. Both ends are points. When
/// rounding makes two neighbours equal, the request is InvalidRequest: validate()
/// calculates every coordinate and compares it with the one before.
struct SampleRange {
    double from = 0.0, to = 0.0;
    uint16_t points = 0;           // at least 2
};
/// Coordinate number index, the only formula for it, in double and never by adding
/// steps: from + index * ((to - from) / (points - 1)), and exactly to at the end.
/// Engines and applications call this one. index is less than points; the caller
/// keeps to that. Both axes of a grid use it, each with its own range.
double sampleAt(const SampleRange& range, uint16_t index) noexcept;

struct SampleOp {
    MathExpression expression;
    std::string variable = "x";
    SampleRange range;
    std::string secondVariable;    // empty: a curve, and secondRange is unused
    SampleRange secondRange;
    // How far, in units of y, the drawn line may be from the curve. The engine adds
    // points between the evenly spaced ones to reach it; 0 adds none. Curves only: a
    // grid has no line, and a tolerance beside secondVariable is InvalidRequest.
    double tolerance = 0.0;
    // Curves only. A grid ignores it, whatever it says, because true is the default.
    bool findBreaks = true;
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

/// None, or the first of these. The worker asks before it calls an engine or
/// makes room for the result.
///   InvalidRequest   a rule above is broken, or an enum has a value without a name
///   InputTooLarge    an expression is over inputNodes or inputDepth, or there are too
///                    many equations. inputBytes is known only when an engine writes
///                    the expression out
///   ResultTooLarge   more points than samplePoints, or points that alone need
///                    more than resultBytes. The products are 64-bit
///   OutOfMemory      at any place of this list: there was no memory to ask. It says
///                    nothing about the request, which may be asked again
/// Not checked: client. The service knows which clients are open.
MathErrorCode validate(const EvaluationRequest& request) noexcept;

// ── Result ──────────────────────────────────────────────────────────────

/// How much of the answer is here? After any status but Success it has no
/// meaning and must not be read: there is no partial result of a failure.
///
/// TextOnly is about the form of the answer, not about its mathematics: a part
/// that has to be a tree is only a text. It has priority over Unevaluated.
///   Values    at least one form of one value is only a text. Nothing is missing:
///             the other values and forms keep their trees
///   RootSet   the whole set is only RootSet::exactText. Whether that text has
///             every root is not known, so an application says neither
enum class Completeness : uint8_t {
    Complete,           // everything, without conditions
    Unevaluated,        // a valid expression the engine left as it was
    Conditional,        // everything, but under RootSet::restrictions
    Partial,            // some roots or points are missing
    TextOnly
};

struct MathDiagnostics {
    std::string text;            // after Success a warning, otherwise the reason
    MathErrorCode code = MathErrorCode::InternalFailure;   // None after Success
    // Only the first reason why a tree is absent, in the order of the payload and
    // exact before approximate; others are not reported. None when every tree is
    // there. Which part has no tree is seen in the part itself, never here.
    // Roots, families and restrictions have their own reason, and this one must be
    // the same. An Answer or a whole set that is only a text has no node to hold a
    // reason, so it stands only here.
    EngineFallbackReason treeFallback = EngineFallbackReason::None;
    quantity::Error quantity = quantity::Error::None;
    bool alternativeMethod = false;   // the usual method failed, another answered
    uint32_t elapsedMs = 0;
};

/// Two forms of one value. exact is there whenever the engine found it, in every
/// AnswerMode. approximate may be absent. It is the same value rounded to the
/// digits of the request and never takes the place of a missing exact one.
///
/// A form that was found has a text, always. Its tree is absent when
/// EngineResultNode cannot describe it, and then the application shows the text:
///   text and tree   the usual value
///   text, no tree   Completeness::TextOnly and MathDiagnostics::treeFallback
///   neither         this form was not found or not asked for
/// A tree that is present is whole, without an Unsupported node.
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
/// whole. A search that found nothing and proved nothing is Solutions, no
/// groups, Partial.
///
/// Two types have a value named Unsupported, on two levels:
///   SolutionSetKind::Unsupported   the whole set has no structure, only
///                                  exactText. It goes with TextOnly and empty
///                                  lists, and with nothing else
///   EngineNodeKind::Unsupported    one root, family or condition has no tree
/// The second never changes RootSet::kind or Completeness, so such a member can be
/// in a Partial set. Whether a member has a tree is seen in its node, never in its
/// text: exactText stands beside the tree too. The reason of each member is in
/// EngineResultNode::fallbackReason, and MathDiagnostics::treeFallback repeats the
/// first one. MathTypes.h has the rules of a node and of a StructuredSolution.
///
/// A root found only as a number is a usual root without a fallback. With
/// SolveDomainPolicy::RealOnly it has approximateReal, otherwise it can be complex.
/// AnswerMode::Exact has neither such roots nor approximate forms.
///
/// The pairs that exist; "conditions" is a filled list of restrictions:
///   Solutions     Complete, Conditional: groups. Partial: groups or none
///   Periodic      Complete, Conditional, Partial: families
///   NoSolution    Complete, Conditional: no groups, no families
///   AllValues     Complete, Conditional: no groups, no families
///   Unsupported   TextOnly: exactText, no groups, families or conditions
/// Conditional needs conditions, Complete has none, Partial may have them.
/// Unevaluated is never a set. NoSolution and AllValues with conditions speak only of
/// the values where every restriction holds: 0/x = 0 is true for all x but 0. Outside
/// of them the equation has no meaning, and so no root.
///
/// steps go with every kind too, but only when they were asked for.
///
/// exactText and bindings go with every kind. exactText is the set as the engine
/// printed it, to be shown or logged. Beside groups or families it is optional, and
/// what the set is stands in the members. bindings are the stored variables that the
/// equations used; they say what was solved, not what was found.
///
/// Roots that were found by a numerical search are Partial: nothing proves that there
/// are no others. NoSolution and Complete are claims, "nothing was found" is neither.
/// Periodic is for one unknown, see PeriodicMath.h for a family.
struct RootSet {
    SolutionSetKind kind = SolutionSetKind::Unsupported;   // what kind of set
    std::vector<StructuredSolutionGroup> groups;       // Solutions: the roots
    std::vector<StructuredPeriodicFamily> families;    // Periodic: the families
    std::vector<PeriodicRestriction> restrictions;     // where the set holds
    std::vector<SolveBinding> bindings;                // variables it was made with
    std::string exactText;                             // the whole set as printed
    std::shared_ptr<const MathSteps> steps;            // SolveOp::withSteps
};

/// A curve. NaN in y means one thing: the function has no value there. A point
/// that was not calculated is left out and the result is Partial. With a
/// tolerance the engine adds points, but never goes over samplePoints: it stops
/// there even if the tolerance is not reached, and the result is Partial. A new
/// point that rounds to the x of its neighbour is not added.
/// Every x is in the range. Without a tolerance each is one of sampleAt(), and with
/// one there may be others between them. Complete has all of sampleAt().
/// NaN and breaks are independent: a NaN already interrupts the line, so it needs
/// no break beside it.
struct Samples {
    std::vector<double> x, y;      // the same size; x is strictly increasing
    std::vector<uint32_t> breaks;  // i: no line from point i - 1 to point i;
                                   // growing, from 1 to size - 1
};
/// G(x, y) row by row: values[row * columns + column] at x of the column and
/// y of the row, both evenly spaced with the ends included. NaN as in Samples.
/// Never Partial: a grid that was not finished is not a Success, and an engine
/// must not fill the rest with NaN. At least 2 rows and 2 columns, from < to.
struct SampleGrid {
    uint16_t rows = 0, columns = 0;
    double xFrom = 0.0, xTo = 0.0;   // column 0 and the last column
    double yFrom = 0.0, yTo = 0.0;   // row 0 and the last row
    std::vector<double> values;      // rows * columns
};

/// After Success the payload is the one the operation asks for: RootSet for
/// SolveOp, Samples or SampleGrid for SampleOp, Values for the others.
/// Otherwise it is empty.
///
/// The service writes id and client when it publishes the result, over anything an
/// engine left there. consistent() is asked before that, so it does not look at them.
struct MathResult {
    RequestId id = 0;
    ClientId client = 0;
    MathStatus status = MathStatus::InternalError;
    Completeness completeness = Completeness::Complete;
    std::variant<std::monostate, Values, RootSet, Samples, SampleGrid> payload;
    MathDiagnostics diagnostics;
};

/// Is the content of the result at most resultBytes? Counted, with sums that
/// cannot overflow:
///   every text                         its bytes, MathDiagnostics::text too
///   x, y and values of a grid          8 for each number
///   breaks                             4 for each
///   every answer, node, root, family,  kElementBytes for each: they hold numbers
///   restriction, binding, quantity     and flags, and their count has no other limit
///   and source of an uncertainty
/// So every node of every tree counts, and many small trees cannot pass together.
/// Not counted: the fixed fields of MathResult and of the payload, and MathSteps.
/// Those have a limit of their own, tutor::Limits::retainedBytes, and steps over
/// it are not within any budget, nor is a tree deeper than kDeepestTree.
/// This is about bytes only: resultNodes and resultDepth are for consistent().
///
/// The worker asks this first and answers ResultTooLarge when it is false.
inline constexpr uint32_t kElementBytes = 64;
inline constexpr uint32_t kDeepestTree = 256;
bool withinResultBudget(const MathResult& result, uint32_t resultBytes) noexcept;

/// Does the result follow the rules above and answer this request?
/// Every enum has a value with a name, and then:
///   Success      code None, a valid request, the payload it asks for, and
///                withinResultBudget()
///   Cancelled    code None, no payload
///   any other    a code of that status, no payload
/// The worker publishes an error in place of a result that fails, see faultOf(). Not
/// checked, because the result alone does not show it: that exact and
/// approximate are the same value, that a missing exact value was really not
/// found, that a NaN is really a place without a value, that a break is where the
/// curve really breaks, and that a line stays within the tolerance. That needs the
/// function itself. Those are the engine's duty. The sign of a period is
/// checked, see PeriodicMath.h: 7 - pi is accepted, 1 - 2 is not.
///
/// False too when there was no memory to ask. The worker needs to know which it was, so
/// it asks faultOf().
bool consistent(const EvaluationRequest& request, const MathResult& result) noexcept;

/// The code of the result that the worker publishes in place of this one: None when it
/// is consistent(), OutOfMemory when there was no memory to ask, so that the engine is
/// not blamed for it, otherwise InternalFailure.
MathErrorCode faultOf(const EvaluationRequest& request, const MathResult& result) noexcept;

// ── Service ─────────────────────────────────────────────────────────────

/// Called by the UI task only. No call waits for a calculation.
///
/// The service, not the application, guarantees:
/// - an accepted request gives exactly one result while its client is open;
/// - a ClientId or RequestId is never used again until the calculator restarts;
/// - every call, and the moment the worker publishes a result, happens at one
///   point in time, in one order for all of them. Either poll() takes the result
///   and a later cancel() does nothing, or cancel() comes first and poll() gives
///   Cancelled. The same holds for a result that is published during cancel() or
///   close(). One lock over requests, clients and results is enough; it is never
///   held during a calculation.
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

    /// 0 when the client is not open, the queue is full or the service has stopped for
    /// good, and then no result follows. An invalid request is accepted and answered
    /// with InvalidInput.
    virtual RequestId submit(EvaluationRequest request) = 0;

    /// The one result of the request becomes Cancelled, even if another was
    /// ready but not read. No effect after it was read, twice, or after close.
    virtual void cancel(RequestId id) = 0;

    /// The next result of this client, false when there is none.
    virtual bool poll(ClientId client, MathResult& out) = 0;
};

} // namespace numos::api
