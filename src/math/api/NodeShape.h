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
 * NodeShape.h: is one node of a result tree what its kind says. The same rule for the
 * results that consistent() accepts and for every code that reads such a tree.
 */

#pragma once

#include "MathTypes.h"

#include <string>

namespace numos::api {

/// Each integer has one spelling: no -0 and no 007, so "0" is the only zero.
bool integerText(const std::string& text);

/// The text, the number of children and the other fields that go with the kind. Of the
/// children only what the kind asks of them, such as the integers of a fraction: ask it
/// for every node of a tree, the parent first.
bool wellFormed(const EngineResultNode& node);

}  // namespace numos::api
