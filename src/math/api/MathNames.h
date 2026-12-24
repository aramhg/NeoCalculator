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
 * MathNames.h: which names an expression and a request can use. One list for the
 * API and for the engine, so that neither accepts what the other refuses.
 */

#pragma once

#include <string_view>

#include "MathLimits.h"

namespace numos {

/// A name in a result: letters, digits and _, not a digit first. Letters of other
/// alphabets, in UTF-8, are letters.
inline bool nameText(std::string_view text) {
    const auto letter = [](unsigned char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c >= 0x80;
    };
    if (text.empty() || !letter(static_cast<unsigned char>(text[0]))) return false;
    for (const unsigned char c : text)
        if (!letter(c) && !(c >= '0' && c <= '9')) return false;
    return true;
}

/// A name that an engine can use for an unknown: ASCII, at most kMaxNameLength, and
/// not a constant or a command, which engines read as such.
inline bool unknownName(std::string_view name) {
    if (!nameText(name) || name.size() > limits::kMaxNameLength) return false;
    for (const unsigned char c : name)
        if (c >= 0x80) return false;
    for (const std::string_view reserved :
         {"pi", "e", "i", "oo", "undef", "solve", "csolve", "fsolve", "sin", "cos", "tan",
          "asin", "acos", "atan", "ln", "log", "log10", "sqrt", "surd", "exp", "abs", "diff",
          "integrate"})
        if (name == reserved) return false;
    return true;
}

} // namespace numos
