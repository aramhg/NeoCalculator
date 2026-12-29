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
 * GiacEngine.h — GIAC-A01 production seam over the in-process Giac engine.
 *
 * This is the ONE owner of the giac::context. Future Calculation and Grapher
 * migrations call this API; nothing outside src/math/giac/ may touch Giac
 * types directly (this header exposes none). The legacy GiacBridge UART path
 * borrows the same context through GiacEngineInternal.h during the
 * transition, so there is exactly one symbolic state in the system.
 *
 * Contract:
 *  - One task at a time: every call holds one lock for as long as it runs, and a call
 *    of another task waits for it. Several calls that belong together need a Session.
 *  - NON-reentrant. Calls made while another engine call is on the stack of the same
 *    task are rejected with Status::Unsupported (never queued).
 *  - begin() is idempotent; every public entry point self-initializes.
 *  - reset() destroys and rebuilds the context: all Giac-side variable
 *    assignments (a:=5) are forgotten, and every CompiledExpression from
 *    before the reset becomes invalid (evaluateNumeric returns false — no
 *    silent stale-context evaluation).
 *  - Angle mode: an argument of each call, set in the context at
 *    every evaluate/simplify/compileNumeric/evaluateNumeric entry. The legacy
 *    UART path pins radians instead (its historical behavior).
 *  - Semantics are Giac's, reported honestly: 1/0 -> "infinity"/oo is Ok
 *    (not an error); plain evaluate() does NOT collect like terms
 *    (x-2*x stays x-2*x — use simplify() for -x); undef and parser
 *    diagnostics come back as non-Ok statuses, never as ordinary values.
 *  - Variable policy: Giac-side assignments persist in the context until
 *    reset(). CalculationEngine mirrors supported VariableManager slots;
 *    typed Calculus requests use free x/y variables and do not mutate Ans.
 */

#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <vector>
#include "../AngleMode.h"
#include "../api/MathTypes.h"
#include "../tutor/Derivation.h"

namespace numos {

enum class MathEngineStatus : uint8_t {
    Ok,
    Undefined,        // evaluation produced Giac undef without a diagnosis
    ParseError,       // input never became a valid expression
    EvaluationError,  // Giac raised/diagnosed an error during eval
    Unsupported,      // rejected by the engine contract (e.g. reentrancy)
    OutOfMemory,
    UnitsUnavailable, // A catalogued capability remains explicitly deferred.
    QuantityError    // Dimensional/domain failure, never a syntax error.
};

/// The diagnostic, beside Unsupported, of a number that is too large to write out and
/// that no double holds.
inline constexpr char kNumberTooLarge[] = "number too large for an exact result";

/// The diagnostic, beside Unsupported, of an input nested too deeply or too long for
/// the engine, although nothing is wrong with it.
inline constexpr char kInputTooComplex[] = "expression too complex";

/// Diagnostics of a definite integral with CalculusDetails::realOnly. The first is beside
/// Undefined, for an integrand with complex values. The second is beside Unsupported: it
/// could not be shown that every value is real or that the integral converges.
inline constexpr char kIntegrandComplex[] = "the integrand is not real over the whole interval";
/// Of an antiderivative: Giac has one, but with i in it, and no real way to write it.
inline constexpr char kNoRealForm[] = "no real form of the antiderivative was found";
inline constexpr char kRealNotProven[] = "unable to prove real-valued integrand over interval";

struct MathEngineResult {
    MathEngineStatus status = MathEngineStatus::Unsupported;
    std::string exactText;        // printed result (engine print settings)
    std::string approximateText;  // evalf of the result when it adds info
    std::string diagnostic;       // parser/engine messages, never in exactText
    bool hasDouble = false;       // exactText has a rounded number, so it is not exact.
                                  // Known also when the result is too large for a tree
    bool ok() const { return status == MathEngineStatus::Ok; }
};

struct StructuredResultDiagnostics {
    uint32_t convertedByKind[static_cast<unsigned>(EngineNodeKind::Unsupported) + 1]{};
    uint32_t fallbackByReason[static_cast<unsigned>(EngineFallbackReason::RenderedSizeLimit) + 1]{};
    uint32_t fallbackCount = 0;
    uint32_t rejectedOversized = 0;
    uint16_t maximumDepth = 0;
    uint16_t maximumNodeCount = 0;
    uint16_t maximumRenderedWidth = 0;
    uint16_t maximumRenderedHeight = 0;
};

struct StructuredEngineResult {
    MathEngineResult base;
    bool hasTree = false;      // also meaningful for an explicit Undefined result
    EngineResultNode tree;
    bool hasApproximateTree = false;
    EngineResultNode approximateTree;
    EngineFallbackReason fallbackReason = EngineFallbackReason::None;
};

struct TaylorRequest {
    std::string expression;
    std::string variable = "x";
    std::string center = "0";
    int order = 0;
};

/**
 * GIAC-E01 calculus boundary.
 *
 * CalculusApp currently exposes exactly these two operations. The authored
 * expression is serialized by CalculationEngine's controlled MathAST
 * serializer; Giac syntax is never assembled in the app and no Giac type
 * crosses this header.
 */
enum class CalculusOperation : uint8_t {
    Differentiate,
    IntegrateIndefinite
};

/// What the math API asks for beyond CalculusApp. An empty text means "not given".
struct CalculusDetails {
    std::string at;             // the derivative at this point
    std::string lower, upper;   // the bounds of an integral, both or none
    // Only where the function is real: no derivative at a point with complex values at
    // it or right beside it, such as x^(3/2) at 0, and no integral over such values.
    bool realOnly = true;
    // CalculusApp's notation: in degrees the result keeps the pi/180 it was computed with.
    bool explicitAngles = false;
};

struct CalculusRequest {
    CalculusOperation operation = CalculusOperation::Differentiate;
    std::string expression;
    std::string variable = "x";
};

struct StructuredCalculusResult {
    MathEngineStatus status = MathEngineStatus::Unsupported;
    bool hasTree = false;
    EngineResultNode tree;
    std::string exactText;
    std::string approximateText;
    std::string diagnostic;
    bool unevaluated = false;  // valid Giac diff/integrate form, not a failure
    EngineFallbackReason fallbackReason = EngineFallbackReason::None;
    bool hasDouble = false;    // as in MathEngineResult; only from calculus()
    bool hasApproximateTree = false;
    EngineResultNode approximateTree;

    bool ok() const { return status == MathEngineStatus::Ok; }
};

struct CalculusTutorVerification {
    bool agreed = false;
    std::string diagnostic;
};

/**
 * GIAC-D01 equation-solving boundary.
 *
 * Equation sides are already-authored, controlled Giac expressions. Keeping
 * lhs/rhs separate prevents an app from manufacturing solve syntax or parsing
 * rendered pixels. All Giac-owned types remain private to GiacEngine.cpp.
 */
enum class SolveOrigin : uint8_t { GiacSolve, GiacAllTrig };
struct SolveEquation {
    std::string lhs;
    std::string rhs;
};

/// Only inside the engine and in the applications that are not moved to the math
/// API yet. There api::Completeness and SolutionSetKind take its place:
/// PeriodicComplete is Periodic and Complete, Representatives is Partial,
/// Searched is Partial too: the roots were found by a numerical search, and nothing
/// proves that there are no others. With NoSolution it means that none was found.
/// Unconverted is TextOnly.
enum class SolveCoverage : uint8_t {
    Finite, PeriodicComplete, Representatives, Conditional, Unconverted, Searched
};

/// Do two lists of families describe the same roots? The tutor compares its own
/// answer with the one of Giac.
enum class SetComparison : uint8_t { Unknown, Equivalent, Different };

/// When the periodic solver gives up; the equation then goes to the ordinary solver
/// and its answer has SolveCoverage::Representatives. nodes and depth are about the
/// equation and the expressions of Giac. The trees of a family keep to the limits of
/// every other result, MathLimits.h.
struct PeriodicLimits {
    static constexpr unsigned families = 4;     // of one answer
    static constexpr unsigned residues = 64;    // roots in one common period, when two
                                                // lists of families are compared
    static constexpr unsigned nodes = 512;
    static constexpr unsigned depth = 32;
    static constexpr unsigned payload = 16384;  // bytes of the whole answer
};

struct StructuredSolveResult {
    MathEngineStatus status = MathEngineStatus::Unsupported;
    SolutionSetKind setKind = SolutionSetKind::Unsupported;
    std::vector<StructuredSolutionGroup> groups;
    std::string diagnostic;
    std::string rawExactText;
    SolveCoverage coverage = SolveCoverage::Finite;
    SolveOrigin origin = SolveOrigin::GiacSolve;
    std::vector<StructuredPeriodicFamily> families;
    std::vector<PeriodicRestriction> restrictions;
    std::vector<SolveBinding> bindings;
    uint32_t engineGeneration = 0;
    uint64_t binderScope = 0;
    bool degrees = false;
    unsigned periodicCalls = 0, periodicPayload = 0;

    bool ok() const { return status == MathEngineStatus::Ok; }
};

#ifdef NATIVE_SIM
// Read-only production-path evidence for emulator/browser acceptance tests.
// This is compiled out of every firmware target and exposes no Giac type.
struct GiacRuntimeDiagnostics {
    uint32_t contextsCreated = 0;
    uint32_t contextsDestroyed = 0;
    uint32_t activeContexts = 0;
    uint32_t structuredEvaluations = 0;
    uint32_t structuredSolves = 0;
    uint32_t retainedCompiles = 0;
    uint32_t numericSamples = 0;
    uint32_t liveRetainedHandles = 0;
    uint32_t generation = 0;
};
#endif

/**
 * Opaque handle to a parse-once/evaluate-many numeric expression
 * (Grapher-shaped). Movable, non-copyable; owns its Giac-side state
 * privately. Invalidated by GiacEngine::reset() (generation check).
 */
class CompiledExpression {
public:
    CompiledExpression();                    // empty/invalid handle
    ~CompiledExpression();
    CompiledExpression(CompiledExpression&& other) noexcept;
    CompiledExpression& operator=(CompiledExpression&& other) noexcept;
    CompiledExpression(const CompiledExpression&) = delete;
    CompiledExpression& operator=(const CompiledExpression&) = delete;

    /// Parsed successfully AND not orphaned by an engine reset.
    bool valid() const;
    /// Parse/compile diagnostic when !valid() at compile time.
    const std::string& diagnostic() const;

private:
    friend class GiacEngine;
    struct Impl;
    Impl* _impl;  // null for the empty handle
};

///
/// Every call that depends on degrees or radians takes the angle mode as its last
/// argument. The engine never reads the global setting: without the argument the
/// caller reads it, here in the default value. That is for the old apps only; code
/// behind MathApi.h gives RequestContext::angle.
class GiacEngine {
public:
    /// The single engine (and single giac::context) in the system.
    static GiacEngine& instance();

    /// Holds the context for several calls that belong together, such as assign() and
    /// then evaluate(): no other task comes between them. The task that has it may open
    /// another one inside.
    class Session {
    public:
        /// digits: how many digits a rounded number of a result is printed with, 1-15,
        /// until the session ends. Nothing is calculated less exactly.
        explicit Session(uint8_t digits = 12);
        ~Session();
        Session(const Session&) = delete;
        Session& operator=(const Session&) = delete;

    private:
        std::unique_lock<std::recursive_mutex> _lock;
        int _digitsBefore;
    };

    // TUTOR-ENGINE-01: bounded, deterministic plans; ordinary solving remains
    // independent. The replay checker ignores all caller-supplied verdicts.
    tutor::Derivation explainEquations(const tutor::Snapshot& input,
                                      const StructuredSolveResult& answer);
    tutor::Verdict verifyDerivation(const tutor::Derivation& trace,
                                   const tutor::Snapshot& expectedInput);
    bool tutorSnapshotCurrent(const tutor::Snapshot& input, uint32_t epoch,
                              bool complexDomain, vpam::AngleMode angle = vpam::g_angleMode);
    StructuredEngineResult tutorFormula(const tutor::Equation& equation, bool scopedAuxiliary = false);

    /// Idempotent. Returns false only if the context could not be created.
    bool begin();

    /// Destroy + rebuild the context. See header contract.
    void reset();

#ifdef NATIVE_SIM
    /**
     * Destroy the owned context without rebuilding it.
     *
     * Browser and native-emulator shutdown call this only after every
     * CompiledExpression owner has been destroyed. A later public operation
     * remains valid because begin() lazily creates a fresh context. This seam
     * is native-only so firmware retains its existing code path and image.
     */
    void shutdown();
#endif

    /// Plain Giac eval of one expression. No implicit simplification.
    /// domain: with RealOnly, b^(p/q) with an exact fraction and q odd is the real root
    /// also of a negative b; with RealAndComplex it is the principal value.
    MathEngineResult evaluate(const char* expression, vpam::AngleMode angle = vpam::g_angleMode,
                              SolveDomainPolicy domain = SolveDomainPolicy::RealOnly);

    /// Explicit simplify mode (giac _simplify on the parsed input).
    MathEngineResult simplify(const char* expression, vpam::AngleMode angle = vpam::g_angleMode,
                              SolveDomainPolicy domain = SolveDomainPolicy::RealOnly);

    /**
     * GIAC-B01: plain evaluate() plus the structural result view. Same
     * semantics as evaluate(); additionally fills `tree` describing the
     * result shape (see EngineNodeKind). hasTree is false when the shape
     * walk hit an internal limit — the textual result still stands.
     */
    StructuredEngineResult evaluateStructured(const char* expression, bool calculationPolicy = false,
        vpam::AngleMode angle = vpam::g_angleMode, SolveDomainPolicy domain = SolveDomainPolicy::RealOnly);

    /**
     * Apply one typed algebraic transform to an already-authored expression.
     * The operation is selected by enum, never manufactured as command text.
     */
    StructuredEngineResult transformStructured(
        AlgebraTransform operation, const char* expression,
        vpam::AngleMode angle = vpam::g_angleMode, SolveDomainPolicy domain = SolveDomainPolicy::RealOnly);

    /**
     * Return exact Taylor coefficients [c0, ..., c_order] about `center`.
     * Uses Giac's series/Taylor implementation directly; the big-O marker is
     * intentionally omitted because NeoLanguage's established result is the
     * truncated coefficient list.
     */
    StructuredEngineResult taylorStructured(const TaylorRequest& request,
        vpam::AngleMode angle = vpam::g_angleMode, SolveDomainPolicy domain = SolveDomainPolicy::RealOnly);

    /**
     * GIAC-E01: execute one typed CalculusApp operation. Input length/tree and
     * result-tree walks are bounded. A valid unevaluated Giac operation keeps
     * status=Ok and sets unevaluated=true so the app can use exact text
     * fallback without invoking another answer engine.
     */
    StructuredCalculusResult evaluateCalculusStructured(
        const CalculusRequest& request,
        vpam::AngleMode angle = vpam::g_angleMode, SolveDomainPolicy domain = SolveDomainPolicy::RealOnly);

    /**
     * The same operations for the math API. The result is written for the angle mode of
     * the request: the derivative of sin(x) in degrees is pi*cos(x)/180. (The function
     * above gives cos(pi*x/180) there, which is right only in radians.)
     *
     * A derivative at a point is a number only where the derivative exists: the value
     * of the formula is compared with the limits from both sides when the formula alone
     * does not show it, as for abs(x) at 0.
     */
    StructuredCalculusResult calculus(const CalculusRequest& request,
                                      const CalculusDetails& details, vpam::AngleMode angle);

    /**
     * Independently verify a native tutor's final expression against Giac.
     * Differentiation compares normalized exact expressions. Indefinite
     * integration differentiates (native - Giac), accepting additive
     * constants without relying on formatted strings or doubles.
     */
    CalculusTutorVerification verifyCalculusTutor(
        const CalculusRequest& request,
        const std::string& nativeResultExpression,
        vpam::AngleMode angle = vpam::g_angleMode, SolveDomainPolicy domain = SolveDomainPolicy::RealOnly);

    /**
     * GIAC-D01: solve one equation in one Giac call and adapt the returned
     * list/equality shapes into an engine-owned structural solution set.
     * Duplicate roots are removed by exact Giac equality; remaining roots are
     * ordered deterministically. Unsupported value presentation retains
     * status=Ok and rawExactText so the app can show an honest text fallback.
     */
    StructuredSolveResult solveStructured(
        const SolveEquation& equation,
        const std::string& variable,
        SolveDomainPolicy policy = SolveDomainPolicy::RealOnly,
        vpam::AngleMode angle = vpam::g_angleMode);

    /**
     * GIAC-D01: solve a simultaneous system as one Giac operation. Solution
     * tuple members are reordered to solveVariables, never map order.
     */
    StructuredSolveResult solveSystemStructured(
        const std::vector<SolveEquation>& equations,
        const std::vector<std::string>& solveVariables,
        SolveDomainPolicy policy = SolveDomainPolicy::RealOnly,
        vpam::AngleMode angle = vpam::g_angleMode);

#ifdef NUMOS_GIAC_HOST_HARNESS
    // Host-only structural seam: validates Giac equality/nested-list shapes
    // without exposing giac::gen outside GiacEngine.cpp.
    bool debugStructuredSolveAdapterForms();
    StructuredResultDiagnostics debugStructuredResultDiagnostics() const;
    void debugResetStructuredResultDiagnostics();
    void debugRecordStructuredResultLayout(uint16_t width, uint16_t height);
#endif

    /**
     * GIAC-B01: assign `name := (valueExpression)` in the engine context.
     * `name` must be a plain identifier ([A-Za-z_][A-Za-z0-9_]*). Used by
     * the Calculation adapter to mirror NumOS variables (A-F, Ans, PreAns)
     * before each evaluation; assignments live until reset(). When it fails, the
     * name has no value, and never the one from before.
     */
    MathEngineResult assign(const char* name, const char* valueExpression,
                            vpam::AngleMode angle = vpam::g_angleMode,
                            SolveDomainPolicy domain = SolveDomainPolicy::RealOnly);

    /// Forgets a value that a name has in the context, so the name is free again.
    void release(const char* name);

    /// Does a name in a text of Giac come back as that name? gcd is a function there, red
    /// a number and _n a unit, though an unknown may have such a name.
    bool readsAsName(const std::string& name);

    /// The same value written for another angle mode: asin(1/3) from degrees to radians
    /// is 180/pi*asin(1/3). A text without trigonometry comes back as it is, and
    /// "undef" when it cannot be done.
    std::string inAngleMode(const std::string& exactText, vpam::AngleMode from, vpam::AngleMode to);

    /// The value of a text without free names, right to a few units in the last place.
    /// nullopt: not a real number, or too large for a double.
    std::optional<double> realNumber(const std::string& exactText, vpam::AngleMode angle);

    /**
     * Parse + evaluate once for repeated numeric sampling in `variable`
     * (default "x"). Check .valid() on the returned handle.
     *
     * GIAC-C01 `strictVariables`: when true, the handle is compiled for the
     * Grapher contract — the parsed tree is retained WITHOUT the up-front
     * context eval() (so context assignments like x:=5 or DEG-folded
     * constants can never be captured into the handle), and any free
     * identifier other than `variable` (pi is a constant, not a variable)
     * fails compilation with the offending name in diagnostic(). The
     * default (false) keeps the historical GIAC-A01 behavior: one context
     * eval() up front, unbound symbols tolerated at compile time and
     * rejected per-sample.
     */
    CompiledExpression compileNumeric(const char* expression,
                                      const char* variable = "x",
                                      bool strictVariables = false,
                                      vpam::AngleMode angle = vpam::g_angleMode);

    /**
     * GIAC-C01: parse once for repeated 2-variable sampling (implicit
     * relations / inequality residuals). Always strict: the parsed tree is
     * retained un-eval'd and only `variableA`/`variableB` may appear free.
     */
    CompiledExpression compileNumeric2D(const char* expression,
                                        const char* variableA,
                                        const char* variableB,
                                        vpam::AngleMode angle = vpam::g_angleMode);

    /**
     * Where a curve can break: functions that are 0 there. The denominator of 1/(x-1),
     * the argument of ln, sign and a condition, the cosine for tan, a sine for floor.
     * Of a handle with strictVariables; at most 8. A zero need not be a break: x/x has
     * only a hole. Breaks of other functions, such as gamma, are not in the list.
     */
    std::vector<CompiledExpression> breakGuards(const CompiledExpression& expr, vpam::AngleMode angle);

    /**
     * Numeric value at x without any string parsing. Returns true and sets
     * `out` for real samples, including signed infinities at poles
     * (discontinuities are preserved as non-finite values). Returns false
     * (out = NaN) for invalid/stale handles and non-real/symbolic residues.
     */
    bool evaluateNumeric(const CompiledExpression& expr, double x, double& out,
                         vpam::AngleMode angle = vpam::g_angleMode);

    /**
     * GIAC-C01: numeric value at (a, b) for a 2-variable handle. Both
     * variables are substituted simultaneously (never assigned into the
     * shared context). Same result contract as evaluateNumeric().
     */
    bool evaluateNumeric2D(const CompiledExpression& expr, double a, double b, double& out,
                           vpam::AngleMode angle = vpam::g_angleMode);

    /// Monotonic context generation, exposed as an engine-neutral diagnostic.
    /// It changes only when reset() invalidates every retained handle.
    uint32_t generation() const { return _generation; }
    bool periodicAnswerCurrent(const StructuredSolveResult& answer,
                               vpam::AngleMode angle = vpam::g_angleMode);
    SetComparison comparePeriodicSets(const std::vector<AffinePeriodicFamily>& left,
                                      const std::vector<AffinePeriodicFamily>& right);

#ifdef NATIVE_SIM
    GiacRuntimeDiagnostics runtimeDiagnostics() const;
    void debugPeriodicFault(unsigned fault);
    uint64_t debugPeriodicContextState() const;
#endif

    GiacEngine(const GiacEngine&) = delete;
    GiacEngine& operator=(const GiacEngine&) = delete;

private:
    GiacEngine() = default;
    struct State;
    State* _state = nullptr;   // created by begin()
    bool _inCall = false;      // reentrancy rejection
    std::atomic<uint32_t> _generation{0};  // bumped by reset(); stamps compiled handles
};

} // namespace numos
