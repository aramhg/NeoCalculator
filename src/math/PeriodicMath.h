// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <string>

namespace numos {
/// One family of roots of an equation with one unknown:
///     variable = offset + k * period,   k is any integer
/// lhs is the left side of this line: the variable itself, the same text. An answer with
/// another lhs is refused.
///
/// offset and period are exact closed real expressions: numbers, pi, e and functions
/// of them, without any variable and without k. A stored variable of the equation is
/// already replaced by its value. period is greater than zero. The engine proves
/// that before it gives a family, and api::consistent() proves it again from the tree:
/// by the signs of the parts, or by bounds in double for a sum such as 7 - pi and for
/// ln, log10, exp, abs, sin, cos, asin, acos and atan, all in radians. A sign that is
/// not proved is refused like a negative one, so a period always has a tree, and a
/// family whose period is something else is not given. offset is any one of the roots,
/// not the smallest positive one.
///
/// degrees is the unit of the variable, and so of offset and period: true for
/// 30 + 360k, false for pi/6 + 2*pi*k. It is not about display. The variable has the
/// unit in which the equation was read, so degrees is always the angle mode of the
/// request. Inverse functions inside offset give radians in both cases, and the
/// factor stands beside them: 180*atan(2)/pi.
///
/// k is not a name that a user can write: the view chooses a letter, and another
/// letter is the same family. binderScope and binderId say which k is meant: the
/// same pair is the same k. All families of one answer have one binderScope. The
/// engine derives it from the equation; 0 means that it was not set and is not valid
/// in an answer. Families are alternatives, a root is in one or in another, so all
/// families of one answer use one k: they have the same binderId too. It is not a
/// number to show or store.
///
/// StructuredPeriodicFamily adds the trees of offset and period. The engine makes the
/// tree and the text of each from one expression, never one from the other.
enum class IntegerDomain : uint8_t { AllIntegers };
struct AffinePeriodicFamily {
    std::string variable, lhs, offset, period;
    uint64_t binderScope = 0;
    uint16_t binderId = 1;
    IntegerDomain domain = IntegerDomain::AllIntegers;
    bool degrees = false;
};
}
