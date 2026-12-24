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
 * MathTypes.h: values and solution sets shared by every engine and application.
 * No engine header, no LVGL, no Arduino.
 */

#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "../PeriodicMath.h"

namespace numos {

/**
 * GIAC-B01 — engine-owned structural view of one evaluation result.
 *
 * The tree describes the SHAPE of the Giac result (integer, fraction, sum,
 * power, ...) without exposing giac::gen. Consumers (the Calculation result
 * bridge) turn it into MathAST for Natural Display; anything the tree cannot
 * describe is marked Unsupported so the caller falls back to the printed
 * exactText — never to a re-evaluation.
 *
 * Numeric literals carry their exact printed digits in `text` (big integers
 * included); Symbol/Function carry the identifier/function name.
 */
enum class EngineNodeKind : uint8_t {
    Integer,           // text = decimal digits, optional leading '-'
    Decimal,           // text = printed double literal
    Rational,          // children = { numerator, denominator }
    Symbol,            // text = identifier name
    Add,               // n-ary sum, children in printed order
    Neg,               // unary minus, 1 child
    Mul,               // n-ary product
    Inv,               // reciprocal, 1 child
    Pow,               // children = { base, exponent }
    Sqrt,              // 1 child
    Root,              // children = { radicand, integer degree } (x^(1/n))
    Function,          // text = function name, children = arguments
    Pi,                // the constant pi
    EulerE,            // the constant e (Giac exp(1))
    ImagUnit,          // the imaginary unit
    PlusInfinity,
    MinusInfinity,
    UnsignedInfinity,
    Equation,          // children = { lhs, rhs }
    Assignment,        // children = { variable, value }, display equality
    List,              // children = elements
    Set,               // children = deterministic finite set elements
    Matrix,            // rectangular row-major children; rows/columns metadata
    Interval,          // children = { lower, upper }; endpoint flags
    Piecewise,         // children = cond,expr pairs, optional final otherwise expr
    Complex,           // children = { re, im }
    Unevaluated,       // 1 child: a valid call that Giac left unevaluated
    Undefined,         // explicit undefined sentinel (never reusable)
    Unsupported        // shape outside this contract (text = printed form)
};

enum class EngineFallbackReason : uint8_t {
    None,
    DepthLimit,
    NodeLimit,
    ListLimit,
    SetLimit,
    MatrixDimensions,
    MatrixNotRectangular,
    PiecewiseBranchLimit,
    CyclicStructure,
    UnsupportedType,
    UnsupportedSubtype,
    UnsupportedFunction,
    MalformedTypedStructure,
    AstConversionFailed,
    RenderedSizeLimit
};

const char* engineFallbackReasonName(EngineFallbackReason reason);

struct EngineResultNode {
    EngineNodeKind kind = EngineNodeKind::Unsupported;
    std::string text;
    std::vector<EngineResultNode> children;
    EngineFallbackReason fallbackReason = EngineFallbackReason::None;
    uint8_t rows = 0;
    uint8_t columns = 0;
    bool leftClosed = false;
    bool rightClosed = false;
};

enum class AlgebraTransform : uint8_t {
    Simplify,
    Expand,
    Factor
};

enum class SolveDomainPolicy : uint8_t {
    RealOnly,
    RealAndComplex
};

enum class SolutionSetKind : uint8_t {
    Solutions,
    NoSolution,
    AllValues,
    Unsupported,
    Periodic
};

enum class SolveCoverage : uint8_t { Finite, PeriodicComplete, Representatives, Conditional, Unconverted };
struct StructuredPeriodicFamily : AffinePeriodicFamily {
    EngineResultNode offsetValue, periodValue;
};
struct PeriodicRestriction {
    // Presently only the authored tangent pole exclusion, expression != 0.
    EngineResultNode expression;
    std::string exactText;
    uint8_t side = 0;
};
struct SolveBinding { std::string name, value; };

struct StructuredSolution {
    std::string variable;
    EngineResultNode exactValue;
    std::string exactText;
    std::string approximateText;
    bool hasApproximateReal = false;
    double approximateReal = 0.0;
};

struct StructuredSolutionGroup {
    // Ordered exactly as the request's solveVariables.
    std::vector<StructuredSolution> values;
};

enum class ResultReusePolicy : uint8_t {
    FullyRoundTrippable,
    DisplayOnly,
    NonReusable
};

// A display intent with provenance, never a replacement for the canonical value.
enum class ResultPresentation : uint8_t { Canonical, BothInfinities };

} // namespace numos
