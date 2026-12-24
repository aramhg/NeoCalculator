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
 * NumberBounds.h: two doubles with an exact number proved to be between them.
 * The sign of a period rests on it, so nothing here trusts the C library: how
 * exact its log or sin is depends on the library, and no standard says it.
 */

#pragma once

#include "MathTypes.h"

#include <optional>

namespace numos::api {

struct NumberBounds {
    double low, high;   ///< finite, low <= number <= high
};

/// Of a number without a variable; its functions are in radians. nullopt: not
/// proved to be a real number, or too large, or not known here. The tree has passed
/// the structural checks of consistent(); one that has not, with a missing child, a
/// wrong text or too many levels, is nullopt too.
std::optional<NumberBounds> realBounds(const EngineResultNode& node);

}  // namespace numos::api
