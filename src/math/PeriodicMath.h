// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <string>

namespace numos {
/// One family of roots of an equation with one unknown:
///     variable = offset + k * period,   k is any integer
/// lhs is the left side of this line; today it is always the variable itself. offset
/// and period are exact closed expressions: no variable and no k. period is greater
/// than zero, and offset is any one of the roots, not the smallest positive one.
///
/// degrees is the unit of the variable and so of offset and period: true for 30 and
/// 360, false for pi/6 and 2*pi. Inside offset inverse functions still give radians,
/// as in 180*atan(2)/pi. It repeats the angle mode of the request.
///
/// k is not a name that a user can write: the view chooses a letter, and another
/// letter is the same family. binderScope and binderId say which k is meant: the
/// same pair is the same k. All families of one answer have one binderScope, which
/// the engine derives from the equation; it is not a number to show or to store.
///
/// StructuredPeriodicFamily adds the trees of offset and period.
enum class IntegerDomain : uint8_t { AllIntegers };
struct AffinePeriodicFamily {
    std::string variable, lhs, offset, period;
    uint64_t binderScope = 0;
    uint16_t binderId = 1;
    IntegerDomain domain = IntegerDomain::AllIntegers;
    bool degrees = false;
};
enum class SetComparison : uint8_t { Unknown, Equivalent, Different };
struct PeriodicLimits {
    static constexpr unsigned families = 4;     // more: the engine declines, see SolveCoverage
    static constexpr unsigned residues = 64;
    static constexpr unsigned nodes = 512;
    static constexpr unsigned depth = 32;
    static constexpr unsigned payload = 16384;
};
}
