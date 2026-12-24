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
 * The tree describes the SHAPE of the result (integer, fraction, sum,
 * power, ...) without exposing any engine type. Consumers (the Calculation result
 * bridge) turn it into MathAST for Natural Display; anything the tree cannot
 * describe is marked Unsupported so the caller falls back to the printed
 * exactText — never to a re-evaluation.
 *
 * Numeric literals carry their exact printed digits in `text` (big integers
 * included); Symbol/Function carry the identifier/function name.
 */
enum class EngineNodeKind : uint8_t {
    Integer,           // text = decimal digits, optional leading '-'
    Decimal,           // text = finite double: 0.5, -12, 1.5e-30
    Rational,          // children = { numerator, denominator }, each an Integer,
                       // i, -i or a Complex of Integers; denominator not 0
    Symbol,            // text = identifier name
    Add,               // n-ary sum, children in printed order
    Neg,               // unary minus, 1 child
    Mul,               // n-ary product
    Inv,               // reciprocal, 1 child
    Pow,               // children = { base, exponent }
    Sqrt,              // 1 child
    Root,              // children = { radicand, degree } (x^(1/n)), an Integer from 2
    Function,          // text = name: letters, digits, _; children = arguments,
                       // also none: rand()
    Pi,                // the constant pi
    EulerE,            // the constant e
    ImagUnit,          // the imaginary unit
    PlusInfinity,
    MinusInfinity,
    UnsignedInfinity,
    Equation,          // children = { lhs, rhs }
    Assignment,        // children = { variable, value }, display equality
    List,              // children = elements, can be empty
    Set,               // children = deterministic finite set elements, can be empty
    Matrix,            // rows * columns children, row by row; at least 1 by 1
    Interval,          // children = { lower, upper }; leftClosed, rightClosed: the
                       // end belongs to it, never so for an infinite end
    Piecewise,         // children = one or more pairs { condition, value }, then
                       // perhaps the value for all other cases
    Complex,           // children = { re, im }
    Unevaluated,       // 1 child: a valid call the engine left unevaluated
    Undefined,         // explicit undefined sentinel (never reusable)
    Relation,          // text = < <= > >= or !=, children = { lhs, rhs }
    Logic,             // text = and, or: 2 or more conditions; not: 1 condition
    Boolean,           // text = true or false
    Unsupported        // no tree, see below. Keep it last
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

/// A node of a result is one of two things:
///   any kind but Unsupported   text and children as listed with the kind, and
///                              fallbackReason None
///   Unsupported                "there is no tree here". It has no children and no
///                              text: the text, if there is one, stands beside the
///                              tree, in exactText. It is never inside a tree
/// The reason of an Unsupported node says why. None means that there was nothing to
/// describe: no exact value was found, and exactText is empty too.
///
/// A condition is a Relation, Logic, Boolean or Equation. rows and columns are 0 and
/// the flags of an Interval are false in every other kind.
///
/// This holds for results of the math API, and api::consistent() checks it. Inside
/// the Giac engine a part of a tree can still be Unsupported, sometimes with a
/// text; such a tree is not given out.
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

struct StructuredPeriodicFamily : AffinePeriodicFamily {
    EngineResultNode offsetValue, periodValue;
};
enum class EquationSide : uint8_t { Left, Right };
/// The set holds only where expression != 0. The expression is a value, not a
/// condition with a relation in it, and exactText is its text. The only one today is
/// the pole of a tangent in the equation: cos(argument) != 0, with the angle in the
/// unit of the request. One for each different expression; when the same tangent
/// stands on both sides, side is the one where it was found first.
struct PeriodicRestriction {
    EngineResultNode expression;
    std::string exactText;
    EquationSide side = EquationSide::Left;   // where the tangent stands
};
struct SolveBinding { std::string name, value; };

/// One root. The text belongs to the value, not to the absence of a tree:
///   exactText and a tree       the usual root: two forms of the same value
///   exactText, no tree         exactValue is Unsupported and has the reason
///   no exactText, no tree      not found exactly, only as approximateText;
///                              exactValue is Unsupported with the reason None
/// approximateText may stand beside an exact value. It can be complex.
/// approximateReal is not the real part of a complex number: it is set only when
/// the whole root is real, and then it is finite and approximateText is its text.
/// Without hasApproximateReal its value means nothing.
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

/// What Ans or a variable may do with an answer. One for the whole answer, because
/// one value is stored: the exact form, or the approximate one when no exact form
/// was found. The approximate form beside an exact one is only shown.
enum class ResultReusePolicy : uint8_t {
    FullyRoundTrippable,   // it can stand in a new expression
    DisplayOnly,           // it can be stored and shown, not put into an expression
    NonReusable            // it is not stored
};

} // namespace numos
