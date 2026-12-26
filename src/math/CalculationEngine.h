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
 * CalculationEngine.h — GIAC-B01: CalculationApp's Giac evaluation adapter.
 *
 * The ONE boundary between the Calculation UI and numos::GiacEngine:
 *   VPAM MathAST  --serialize-->  Giac text  --GiacEngine-->  structured
 *   result tree   --bridge-->     NumOS MathAST (Natural Display) and/or an
 *                                 exact ExactVal mirror.
 *
 * Contract:
 *  - Giac is the mathematical authority. There is NO fallback re-evaluation
 *    with MathEvaluator/OmniSolver/custom CAS on any path in this adapter.
 *  - Calculation ENTER evaluates exact decimal literals and applies Giac's
 *    simplification when it does not expand the answer. Symbolic denominators
 *    keep their domain restrictions; other apps retain their own policies.
 *  - Serialization walks the authored VPAM tree (never display text) with
 *    explicit parentheses; unsupported node shapes are rejected with a typed
 *    error (ParseError + diagnostic), never emitted ambiguously.
 *  - Presentation tiers:
 *      1. exactValValid — a lossless ExactVal mirror supports legacy storage,
 *         rational presentation and numeric probes alongside the typed AST.
 *      2. exactAST       — structured MathAST built from the engine result
 *         tree (big integers, exact complex values, collections, matrices,
 *         intervals, piecewise, infinities, undefined and unevaluated calls).
 *         Exact structure is never rebuilt from doubles or printed output.
 *      3. TextFallback   — Giac's own printed exactText shown as plain text
 *         only for bounded or genuinely unsupported typed shapes, carrying a
 *         stable fallback reason.
 *  - Variables: NumOS VariableManager stays the persistent source of truth.
 *    A-F, Ans and PreAns are mirrored into the Giac context (exactly) before
 *    every evaluation; x, y, z deliberately remain FREE symbols so symbolic
 *    results and future solve/diff/factor keep their Giac meaning. Ans/PreAns
 *    map to the reserved identifiers numos_Ans / numos_PreAns to avoid Giac
 *    built-in collisions. VariableStore keeps the exact texts. A calculation
 *    reads the variables only from the snapshot it is given.
 *
 * No LVGL, no Arduino: host-harness testable (tests/host).
 */

#pragma once

#include <string>

#include "MathAST.h"
#include "api/MathTypes.h"
#include "GeneratedMathNotation.h"
#include "ExactVal.h"
#include "giac/GiacEngine.h"
#include "Quantity.h"
#include "VariableStore.h"

namespace numos {

enum class CalcResultKind : uint8_t {
    None,          // no successful result (error status)
    Structured,    // ExactVal tier or structured MathAST tier
    TextFallback   // presentation falls back to Giac's printed text
};

enum class ResultSToDPolicy : uint8_t {
    Scalar,
    ElementWise,
    Unavailable
};

struct CalculationEvaluation {
    MathEngineStatus status = MathEngineStatus::Unsupported;
    CalcResultKind kind = CalcResultKind::None;

    bool exactValValid = false;      // lossless legacy scalar mirror usable
    vpam::ExactVal exactVal;         // valid only when exactValValid

    vpam::NodePtr exactAST;          // canonical typed display, also for scalars
                                     // (null on TextFallback)
    vpam::NodePtr approximateAST;    // typed evalf tree; never parsed text

    std::string serialized;          // what was sent to Giac (diagnostics)
    std::string exactText;           // Giac exact print (always set when Ok)
    vpam::AngleMode angle = vpam::AngleMode::RAD;   // the mode exactText is written for
    std::string approximateText;     // numeric companion ("" when none)
    std::string diagnostic;          // engine/serializer messages
    EngineFallbackReason fallbackReason = EngineFallbackReason::None;
    ResultReusePolicy reusePolicy = ResultReusePolicy::NonReusable;
    ResultSToDPolicy sToDPolicy = ResultSToDPolicy::Unavailable;
    ResultPresentation presentation = ResultPresentation::Canonical;
    quantity::Owned quantity;
    quantity::Error quantityError = quantity::Error::None;

    // Pol(x, y) and Rec(r, theta) give two values. This evaluation is the
    // first one, its display shows both, and this is the second one.
    std::unique_ptr<CalculationEvaluation> second;

    bool ok() const { return status == MathEngineStatus::Ok; }
    bool displayable() const {
        return ok() || (status == MathEngineStatus::Undefined && exactAST);
    }
};

class CalculationEngine {
public:
    static CalculationEngine& instance();

    /// Full ENTER pipeline: serialize -> mirror variables -> Giac evaluate
    /// -> presentation tiers. Never re-evaluates through the legacy engine.
    /// With the variables as they are now.
    CalculationEvaluation evaluate(const vpam::MathNode* root,
                                   vpam::AngleMode angle = vpam::g_angleMode);
    /// The same from a snapshot made for this angle mode, and from nothing else: a
    /// stored variable that is not in it has no value.
    CalculationEvaluation evaluate(const vpam::MathNode* root, vpam::AngleMode angle,
                                   const api::VariableSnapshot& variables,
                                   ResultPresentation presentation = ResultPresentation::Canonical);

    /// The stored variables for a request in this angle mode.
    api::VariableSnapshot snapshot(vpam::AngleMode angle);

    /// The entry is one Pol(x, y) or Rec(r, theta) and nothing else.
    static bool isCoordinateConversion(const vpam::MathNode* root);

    /// Call AFTER VariableManager::updateAns(): rotates the session-exact
    /// Ans text (Ans -> PreAns) so exact chains (sqrt(2), 2^100) survive
    /// the int64 ExactVal store.
    void noteAnsRotated(const std::string& exactGiacText, bool mirrorRotated = true,
                       ResultPresentation presentation = ResultPresentation::Canonical,
                       quantity::Owned quantity = {},
                       vpam::AngleMode angle = vpam::g_angleMode) {
        _variables.noteAnsRotated({exactGiacText, angle, presentation, std::move(quantity)}, mirrorRotated);
    }

    // See VariableStore.
    void noteVariableStored(char varName) { _variables.noteStored(varName); }
    bool storeAns(char varName) { return _variables.storeAns(varName); }
    bool storeResult(char varName, const CalculationEvaluation&, const vpam::ExactVal* mirror);
    bool commitResultAns(const CalculationEvaluation&, const vpam::ExactVal* mirror);
    bool ansIsQuantity() const { return _variables.ansIsQuantity(); }
    bool saveExactValues() const { return _variables.save(); }
    bool loadExactValues(vpam::AngleMode angle = vpam::g_angleMode) { return _variables.load(angle); }

    /// The numbers of evaluate(). With RealOnly, (-8)^(1/3) is -2.
    void setDomain(SolveDomainPolicy domain) { _domain = domain; }

    /// Gives Giac the current values of A-F, M, Ans and PreAns. Call before an
    /// app evaluates or solves text that may name them.
    void syncVariables(vpam::AngleMode angle = vpam::g_angleMode);

    // ── Pure helpers, exposed for the host harness ───────────────────────
    /// VPAM tree -> Giac input text. False + error on unsupported shapes.
    static bool serializeForGiac(const vpam::MathNode* root, std::string& out,
                                 std::string& error,
                                 bool exactDecimals = false);
    /// Gives Giac exactly these values and takes away every other one. Diagnostics of
    /// values that Giac did not take are added. Call inside a GiacEngine::Session.
    /// Returns the names of the values that could not be given although they are in
    /// the snapshot and are not undefined. Such a name has no value, never an old one.
    static std::string assignVariables(const api::VariableSnapshot& variables, vpam::AngleMode angle,
                                std::string& diagnostic,
                                SolveDomainPolicy domain = SolveDomainPolicy::RealOnly);
    /// The variable with a unit, for quantity::evaluate(); snapshot is a VariableSnapshot.
    static bool quantityOf(const void* snapshot, char name, quantity::Value& out);
    /// r and theta of Pol(x, y), x and y of Rec(r, theta), as ordinary expressions.
    /// Empty when the entry is anything else.
    struct Coordinates {
        vpam::NodePtr values[2];
        vpam::NodePtr given[2];   // the arguments
        bool polar = false;       // Pol
        explicit operator bool() const { return bool(values[0]); }
    };
    static Coordinates coordinates(const vpam::MathNode* root);
    /// Giac rounds arg() in degrees to a double. "45" for 45.0, empty when the angle is
    /// not a multiple of 15 degrees.
    static std::string wholeAngle(const std::string& degrees);
    /// Exact Giac text for an ExactVal ((num/den)*outer*sqrt(inner)*pi^k*e^m).
    static std::string exactValToGiacText(const vpam::ExactVal& v) { return VariableStore::textOf(v); }
    /// Engine result tree -> exact ExactVal mirror (strict: false unless the
    /// conversion is lossless).
    static bool resultTreeToExactVal(const EngineResultNode& tree,
                                     vpam::ExactVal& out);
    /// Engine result tree -> MathAST row for Natural Display (strict).
    static vpam::NodePtr resultTreeToAST(const EngineResultNode& tree,
                                       ProductNotation notation = ProductNotation::Explicit);
    static ResultReusePolicy reusePolicyForResult(
        const EngineResultNode& tree);
    static ResultSToDPolicy sToDPolicyForResult(
        const EngineResultNode& tree, bool hasApproximateTree);

private:
    CalculationEngine() = default;

    VariableStore _variables{vpam::VariableManager::instance()};
    SolveDomainPolicy _domain = SolveDomainPolicy::RealOnly;
};

} // namespace numos
