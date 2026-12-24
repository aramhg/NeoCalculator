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

/// Of this node only: the text, the number of children and the other fields that go with
/// the kind. Of a child only the kind that is needed here: the parts of a fraction are
/// integers, but whether their texts are digits is not asked. So it says nothing about a
/// tree until it has been asked for every node, the parent first.
bool wellFormedNode(const EngineResultNode& node);

}  // namespace numos::api
