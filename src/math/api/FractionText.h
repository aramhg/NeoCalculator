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
 * FractionText.h: a fraction of whole numbers written out, as a double. One calculation
 * for VariableStore, which makes the scalar of a request, and for validate(), which compares
 * it with the text. With two of them a stored value could be refused.
 */

#pragma once

#include <cmath>
#include <cstdlib>
#include <string>

namespace numos::api {

/// up / down, both decimal digits and not empty, up with an optional minus in front, down
/// not 0. Right to a few units in the last place, or to a few steps of a denormal number;
/// 0 when it is too small for a double. Not finite only when it is too large for one.
inline double fractionNumber(const std::string& up, const std::string& down) {
    const double top = std::strtod(up.c_str(), nullptr), bottom = std::strtod(down.c_str(), nullptr);
    if (std::isfinite(top) && std::isfinite(bottom)) return top / bottom;
    // Either part may be too long for a double when the fraction is not, so both are
    // divided by the same power of ten first. Their sizes are then opposite: where one is
    // still out of range, so is the fraction. The minus is not a digit:
    // with and without it the size has to be the same.
    const size_t digits = up.size() - (up[0] == '-') + down.size();
    const std::string scale = "e-" + std::to_string(digits / 2);
    return std::strtod((up + scale).c_str(), nullptr) / std::strtod((down + scale).c_str(), nullptr);
}

}  // namespace numos::api
