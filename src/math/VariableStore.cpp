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

// See VariableStore.h.

#include "VariableStore.h"
#include "api/FractionText.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <new>

#ifdef ARDUINO
#include <FS.h>
#include <LittleFS.h>
#else
#include "../hal/FileSystem.h"
#endif

namespace numos {

using vpam::ExactVal;

namespace {

constexpr char kNames[] = {'A', 'B', 'C', 'D', 'E', 'F', vpam::VAR_ANS, vpam::VAR_PREANS, 'M'};
constexpr int kAns = 6, kPreAns = 7;

int indexOf(char name) {
    const auto* found = std::find(std::begin(kNames), std::end(kNames), name);
    return found == std::end(kNames) ? -1 : int(found - kNames);
}

bool exactValEquals(const vpam::ExactVal& a, const vpam::ExactVal& b) {
    return a.ok == b.ok && a.approximate == b.approximate &&
           a.num == b.num && a.den == b.den &&
           a.outer == b.outer && a.inner == b.inner &&
           a.piMul == b.piMul && a.eMul == b.eMul &&
           a.approxVal == b.approxVal;
}

// The scalar that goes with a rational text: exact, or the nearest double when 64 bits
// are not enough. nullopt: the text is not rational.
std::optional<ExactVal> rationalScalar(const std::string& text) {
    const size_t bar = text.find('/'), sign = text.compare(0, 1, "-") == 0;
    const std::string parts[] = {text.substr(sign, bar == std::string::npos ? bar : bar - sign),
                                 bar == std::string::npos ? "1" : text.substr(bar + 1)};
    for (const auto& part : parts)
        if (part.empty() || part.find_first_not_of("0123456789") != std::string::npos)
            return std::nullopt;
    if (parts[0].size() < 19 && parts[1].size() < 19) {
        const int64_t top = std::strtoll(parts[0].c_str(), nullptr, 10);
        const int64_t down = std::strtoll(parts[1].c_str(), nullptr, 10);
        if (!down) return std::nullopt;
        return ExactVal::fromFrac(sign ? -top : top, down);
    }
    ExactVal out;
    out.approximate = true;
    const double size = api::fractionNumber(parts[0], parts[1]);
    out.approxVal = sign ? -size : size;
    return std::isfinite(out.approxVal) ? out : ExactVal::makeError("");
}

}  // namespace

std::string VariableStore::textOf(const vpam::ExactVal& v) {
    if (!v.ok) return "0";
    if (v.approximate) {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%.17g", v.approxVal);
        return std::string(buf);
    }
    std::string s = "((" + std::to_string(static_cast<long long>(v.num)) +
                    ")/(" + std::to_string(static_cast<long long>(v.den)) + "))";
    if (v.inner > 1) {
        s += "*(" + std::to_string(static_cast<long long>(v.outer)) +
             ")*sqrt(" + std::to_string(static_cast<long long>(v.inner)) + ")";
    }
    if (v.piMul != 0)
        s += "*pi^(" + std::to_string(static_cast<int>(v.piMul)) + ")";
    if (v.eMul != 0)
        s += "*exp(1)^(" + std::to_string(static_cast<int>(v.eMul)) + ")";
    return s;
}

// ════════════════════════════════════════════════════════════════════════════
// Current values
// ════════════════════════════════════════════════════════════════════════════

VariableStore::VariableStore(vpam::VariableManager& scalars) : _scalars(scalars) {
    static_assert(std::size(kNames) == kCount);
}

const VariableStore::Slot* VariableStore::current(int index) const {
    if (index < 0) return nullptr;
    const Slot& slot = _slots[index];
    const char name = kNames[index];
    return slot.valid && slot.revision == _scalars.revision(name) &&
                   exactValEquals(slot.scalar, _scalars.getVariable(name))
               ? &slot : nullptr;
}

bool VariableStore::ansIsQuantity() const {
    const Slot* ans = current(kAns);
    return ans && ans->quantity;
}

ResultPresentation VariableStore::presentation(char name) const {
    const Slot* slot = current(indexOf(name));
    return slot ? slot->presentation : ResultPresentation::Canonical;
}

api::VariableSnapshot VariableStore::snapshot(vpam::AngleMode angle, ExactTextReader& reader) {
    api::VariableSnapshot out;
    out.values.reserve(kCount);
    for (int i = 0; i < kCount; ++i) {
        api::VariableValue value;
        value.name = kNames[i];
        if (!current(i)) {
            const ExactVal stored = _scalars.getVariable(kNames[i]);
            int64_t top = 0;
            if (stored.isRational() && !__builtin_mul_overflow(stored.num, stored.outer, &top)) {
                value.scalar = ExactVal::fromFrac(top, stored.den);
                value.exactText = std::to_string(static_cast<long long>(value.scalar.num));
                if (value.scalar.den != 1)
                    value.exactText += "/" + std::to_string(static_cast<long long>(value.scalar.den));
            } else {
                value.exactText = textOf(stored);
                value.scalar = !stored.ok ? ExactVal::fromInt(0)   // its text is 0 too
                               : stored.approximate && !std::isfinite(stored.approxVal)
                                   ? ExactVal::makeError("") : stored;
            }
        } else if (Slot& slot = _slots[i]; slot.quantity) {
            value.quantity = slot.quantity;
            value.scalar = ExactVal::makeError("");
        } else {
            const auto rational = rationalScalar(slot.text);   // the same in every mode
            if (rational) slot.number = rational;
            if (!slot.number) {
                const auto real = reader.realNumber(slot.text, slot.angle);
                slot.number = real ? ExactVal{} : ExactVal::makeError("");
                slot.number->approximate = bool(real);
                slot.number->approxVal = real.value_or(0.0);
            }
            const bool asStored = slot.angle == angle || rational;
            if (!asStored && slot.otherText.empty())
                slot.otherText = reader.inAngleMode(slot.text, slot.angle, angle);
            value.exactText = asStored ? slot.text : slot.otherText;
            value.scalar = *slot.number;
        }
        value.scalarIsExact = value.scalar.ok && !value.scalar.approximate;
        out.values.push_back(std::move(value));
    }
    return out;
}

// ════════════════════════════════════════════════════════════════════════════
// Changes
// ════════════════════════════════════════════════════════════════════════════

VariableStore::Slot VariableStore::made(StoredValue&& value, bool sessionOnly) {
    Slot out;
    static_cast<StoredValue&>(out) = std::move(value);
    out.valid = !out.text.empty();
    out.sessionOnly = sessionOnly;
    return out;
}

void VariableStore::bind(Slot& slot, char name) const {
    slot.scalar = _scalars.getVariable(name);
    slot.revision = _scalars.revision(name);
}

bool VariableStore::rotateAns(StoredValue value, const ExactVal* mirror) {
#if defined(__cpp_exceptions)
    try {
#endif
        const bool rotate = mirror || value.quantity;
        const ExactVal scalar = mirror ? *mirror
                                : value.quantity ? ExactVal::makeError("Quantity") : _scalars.getAns();
        Slot next = made(std::move(value), !mirror);
        Slot previous = _slots[kAns];
        previous.valid = current(kAns) != nullptr;
        next.scalar = scalar;
        previous.scalar = rotate ? _scalars.getAns() : _scalars.getPreAns();
        // Every copy that can run out of memory is made before the first change.
        if (rotate) _scalars.updateAns(scalar);
        previous.revision = _scalars.revision(vpam::VAR_PREANS);
        next.revision = _scalars.revision(vpam::VAR_ANS);
        _slots[kPreAns] = std::move(previous);
        _slots[kAns] = std::move(next);
        return true;
#if defined(__cpp_exceptions)
    } catch (const std::bad_alloc&) {
        return false;
    }
#endif
}

void VariableStore::noteAnsRotated(StoredValue value, bool mirrorRotated) {
    Slot& ans = _slots[kAns];
    Slot& previous = _slots[kPreAns];
    // The scalar store has rotated already; the text follows only if it still belongs
    // to the scalar that was there.
    const bool valid = ans.valid &&
        ans.revision + (mirrorRotated ? 1u : 0u) == _scalars.revision(vpam::VAR_ANS);
    previous = ans;
    previous.valid = valid;
    bind(previous, vpam::VAR_PREANS);
    ans = made(std::move(value), !mirrorRotated);
    bind(ans, vpam::VAR_ANS);
}

void VariableStore::noteStored(char name) {
    const int index = indexOf(name);
    if (index < 0) return;   // x, y, z stay free symbols
    const Slot& ans = _slots[kAns];
    Slot& slot = _slots[index];
    if (ans.valid && ans.revision == _scalars.revision(vpam::VAR_ANS) &&
        exactValEquals(ans.scalar, _scalars.getVariable(name))) {
        slot = ans;
        bind(slot, name);
    } else {
        slot.valid = false;   // the scalar speaks for itself
    }
}

bool VariableStore::storeAns(char name) {
    const int index = indexOf(name);
    if (index == kAns || index == kPreAns) return false;
    const Slot& ans = _slots[kAns];
    const bool sessionOnly = ans.valid && ans.sessionOnly &&
                             ans.revision == _scalars.revision(vpam::VAR_ANS);
    if (index < 0) {
        if (!_scalars.isValidName(name) || sessionOnly) return false;
        _scalars.setVariable(name, _scalars.getAns());
        _scalars.saveToFlash();
        return true;
    }
    if (sessionOnly) {
        Slot prepared = ans;
        if (ans.quantity && !_scalars.clearForSession(name)) return false;
        bind(prepared, name);
        _slots[index] = std::move(prepared);
    } else {
        _scalars.setVariable(name, _scalars.getAns());
        noteStored(name);
    }
    _scalars.saveToFlash();
    save();
    return true;
}

bool VariableStore::store(char name, StoredValue value, const ExactVal* mirror) {
    const int index = indexOf(name);
    if (index < 0 || index == kAns || index == kPreAns || value.quantity) return false;
    Slot next = made(std::move(value), !mirror);
    if (mirror) _scalars.setVariable(name, *mirror);
    bind(next, name);
    _slots[index] = std::move(next);
    _scalars.saveToFlash();
    save();
    return true;
}

// ── /exact.dat ──────────────────────────────────────────────────────────────
// "XV02", then one record for each of the 9 stored variables:
//   length(2) + presentation, no-scalar and degrees flags(1) + snapshot hash(4) + text, then FNV-1a(4).
// The hash ties the text to the scalar in /vars.dat: when the two files do not
// belong together (power lost between the writes), the scalar wins.
// "XV01" is the same without the degrees flag.

namespace {

constexpr char kExactPath[] = "/exact.dat";
constexpr char kExactTempPath[] = "/exact.tmp";
constexpr char kExactMagic[] = "XV02";
constexpr char kExactMagicWithoutAngle[] = "XV01";
constexpr size_t kExactTextLimit = 4096;
constexpr uint8_t kNoScalarFlag = 0x80;
constexpr uint8_t kDegreesFlag = 0x40;

uint32_t fnv1a(const std::string& data) {
    uint32_t hash = 2166136261U;
    for (const char c : data) hash = (hash ^ static_cast<uint8_t>(c)) * 16777619U;
    return hash;
}

void appendUnsigned(std::string& out, uint32_t value, int bytes) {
    for (int i = 0; i < bytes; ++i) out += static_cast<char>(value >> (8 * i));
}

uint32_t readUnsigned(const std::string& in, size_t at, int bytes) {
    uint32_t value = 0;
    for (int i = 0; i < bytes; ++i)
        value |= static_cast<uint32_t>(static_cast<uint8_t>(in[at + i])) << (8 * i);
    return value;
}

} // namespace

bool VariableStore::save() const {
    std::string data(kExactMagic, 4);
    for (int i = 0; i < kCount; ++i) {
        const char name = kNames[i];
        const auto& slot = _slots[i];
        const auto value = _scalars.getVariable(name);
        std::string text;
        // Physical quantities are session-only by design.
        if (current(i) && !slot.quantity && value.ok) {
            text = slot.text;
            // Too long to keep: undefined, not the older scalar of that slot.
            if (text.size() > kExactTextLimit) text = slot.sessionOnly ? "undef" : "";
        }
        appendUnsigned(data, static_cast<uint32_t>(text.size()), 2);
        data += static_cast<char>(static_cast<uint8_t>(slot.presentation) |
                                  (slot.sessionOnly ? kNoScalarFlag : 0) |
                                  (slot.angle == vpam::AngleMode::DEG ? kDegreesFlag : 0));
        appendUnsigned(data, fnv1a(textOf(value)), 4);
        data += text;
    }
    appendUnsigned(data, fnv1a(data), 4);

    File file = LittleFS.open(kExactTempPath, "w");
    if (!file) return false;
    const bool written = file.write(reinterpret_cast<const uint8_t*>(data.data()),
                                    data.size()) == data.size();
    file.close();
    if (!written) {
        LittleFS.remove(kExactTempPath);
        return false;
    }
    return LittleFS.rename(kExactTempPath, kExactPath);
}

bool VariableStore::load(vpam::AngleMode angle) {
    File file = LittleFS.open(kExactPath, "r");
    if (!file) return false;
    std::string data(std::min<size_t>(file.size(), kCount * (kExactTextLimit + 7) + 8), '\0');
    const bool complete = file.read(reinterpret_cast<uint8_t*>(&data[0]), data.size()) == data.size();
    file.close();
    if (!complete || data.size() < 8) return false;
    const bool withAngle = data.compare(0, 4, kExactMagic, 4) == 0;
    if (!withAngle && data.compare(0, 4, kExactMagicWithoutAngle, 4) != 0) return false;
    const size_t end = data.size() - 4;
    if (readUnsigned(data, end, 4) != fnv1a(data.substr(0, end))) return false;

    size_t at = 4;
    for (int i = 0; i < kCount; ++i) {
        if (end - at < 7) return false;
        const size_t length = readUnsigned(data, at, 2);
        const uint8_t flags = static_cast<uint8_t>(data[at + 2]);
        const uint8_t presentation = flags & ~(kNoScalarFlag | (withAngle ? kDegreesFlag : 0));
        const uint32_t hash = readUnsigned(data, at + 3, 4);
        at += 7;
        if (end - at < length) return false;
        const char name = kNames[i];
        Slot slot;
        slot.scalar = _scalars.getVariable(name);
        slot.text = data.substr(at, length);
        at += length;
        if (slot.text.empty() || hash != fnv1a(textOf(slot.scalar)) ||
            presentation > static_cast<uint8_t>(ResultPresentation::BothInfinities)) continue;
        slot.valid = true;
        slot.sessionOnly = flags & kNoScalarFlag;
        slot.presentation = static_cast<ResultPresentation>(presentation);
        slot.angle = !withAngle ? angle
                     : flags & kDegreesFlag ? vpam::AngleMode::DEG : vpam::AngleMode::RAD;
        slot.revision = _scalars.revision(name);
        _slots[i] = std::move(slot);
    }
    return true;
}

}  // namespace numos
