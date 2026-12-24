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
 * VariableStore.h: the values of A-F, M, Ans and PreAns, and their snapshot for a request.
 *
 * VariableManager keeps a scalar for each name (/vars.dat). A result that a scalar
 * cannot hold, sqrt(2)+1, 2^100, a complex number, keeps its exact text here
 * (/exact.dat), and a physical quantity is kept for the session. A text counts only
 * while the scalar beside it is the one it was stored with, so the two cannot drift.
 *
 * No engine is included. What only an engine can say about a text comes from an
 * ExactTextReader and is kept, so the next snapshot asks nothing. For one thread.
 */

#pragma once

#include "Quantity.h"
#include "VariableManager.h"
#include "api/MathApi.h"

#include <optional>
#include <string>

namespace numos {

// A display intent with provenance, never a replacement for the canonical value.
enum class ResultPresentation : uint8_t { Canonical, BothInfinities };

struct StoredValue {
    std::string text;           // exact; of a quantity: its coefficient
    vpam::AngleMode angle = vpam::AngleMode::RAD;   // the mode text is written for
    ResultPresentation presentation = ResultPresentation::Canonical;
    quantity::Owned quantity;   // immutable, session only
};

/// Asked only while the engine is idle: the answers are kept.
class ExactTextReader {
public:
    virtual ~ExactTextReader() = default;
    /// The same value written for another mode, "undef" when it cannot be done.
    virtual std::string inAngleMode(const std::string& text, vpam::AngleMode from,
                                    vpam::AngleMode to) = 0;
    /// nullopt: not a real number that a double can hold.
    virtual std::optional<double> realNumber(const std::string& text, vpam::AngleMode angle) = 0;
};

class VariableStore {
public:
    explicit VariableStore(vpam::VariableManager& scalars);

    /// All nine values, as validate() wants them. Copies only: a later change of a
    /// variable does not reach the snapshot.
    api::VariableSnapshot snapshot(vpam::AngleMode angle, ExactTextReader& reader);

    bool ansIsQuantity() const;
    ResultPresentation presentation(char name) const;

    /// Ans moves to PreAns and value becomes Ans. mirror: the scalar for
    /// VariableManager, null when there is none. False: no memory, nothing changed.
    bool rotateAns(StoredValue value, const vpam::ExactVal* mirror);
    /// Copies Ans. Of a value without a scalar the older scalar stays in the file.
    bool storeAns(char name);
    /// Stores a value without making it Ans. Not for physical quantities.
    bool store(char name, StoredValue value, const vpam::ExactVal* mirror);

    /// For a caller that has changed VariableManager itself: after updateAns(), and
    /// after setVariable(name, getAns()).
    void noteAnsRotated(StoredValue value, bool mirrorRotated);
    void noteStored(char name);

    /// /exact.dat. Load it after VariableManager::loadFromFlash(). A file from before
    /// the angle mode was stored is read in the given one.
    bool save() const;
    bool load(vpam::AngleMode angle);

    /// ((num)/(den))*(outer)*sqrt(inner)*pi^(k)*exp(1)^(m)
    static std::string textOf(const vpam::ExactVal& v);

private:
    struct Slot : StoredValue {
        bool valid = false;
        bool sessionOnly = false;   // the scalar beside it is not this value
        uint32_t revision = 0;
        vpam::ExactVal scalar;      // of VariableManager when the text was stored
        // Answers of the reader. text and angle never change after them.
        std::optional<vpam::ExactVal> number;
        std::string otherText;      // text for the other mode
    };
    static constexpr int kCount = 9;

    const Slot* current(int index) const;   // null: only the scalar counts
    static Slot made(StoredValue&& value, bool sessionOnly);
    void bind(Slot& slot, char name) const;

    vpam::VariableManager& _scalars;
    Slot _slots[kCount];
};

}  // namespace numos
