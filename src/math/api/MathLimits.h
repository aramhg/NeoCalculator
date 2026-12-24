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
 * MathLimits.h: size limits every engine, the API and the display agree on.
 */

#pragma once

#include <cstddef>

namespace numos::limits {

// An expression to calculate.
inline constexpr int kMaxTreeDepth = 40;
inline constexpr int kMaxTreeNodes = 400;
inline constexpr std::size_t kMaxSourceBytes = 2000;
inline constexpr std::size_t kMaxNameLength = 31;   // of an unknown or a variable of x
inline constexpr std::size_t kMaxSolveEquations = 8;   // and so of unknowns

// MATH-RESULTS-01: presentation limits are deliberately lower than the general
// expression limits. They bound both conversion-time ownership and the
// fixed-capacity geometry used by MathAST layout on the board.
inline constexpr int kMaxResultDepth = 12;
inline constexpr int kMaxResultNodes = 256;
inline constexpr int kMaxListElements = 32;
inline constexpr int kMaxSetElements = 32;
inline constexpr int kMaxMatrixRows = 6;
inline constexpr int kMaxMatrixColumns = 6;
inline constexpr int kMaxMatrixCells = 36;
inline constexpr int kMaxPiecewiseBranches = 6;   // the value for all other cases too
inline constexpr int kMaxRenderedWidth = 4096;
inline constexpr int kMaxRenderedHeight = 1024;

} // namespace numos::limits
