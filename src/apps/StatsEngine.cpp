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
 * StatsEngine.cpp — Statistical computation engine for NumOS.
 */

#include "StatsEngine.h"

void StatsEngine::clear() {
    _data.clear();
}

void StatsEngine::setData(const std::vector<DataPoint>& data) {
    _data = data;
}

double StatsEngine::count() const {
    double n = 0;
    for (auto& dp : _data) n += dp.frequency;
    return n;
}

double StatsEngine::getSum() const {
    double s = 0;
    for (auto& dp : _data) s += dp.value * dp.frequency;
    return s;
}

double StatsEngine::getMean() const {
    const double n = count();
    return n > 0 ? getSum() / n : 0.0;
}

double StatsEngine::getMedian() const {
    const double n = count();
    if (!(n > 0)) return 0.0;

    // Walk through the sorted values. No list with every repeat: a frequency
    // of 10^10 does not fit in memory.
    std::vector<DataPoint> sorted(_data);
    std::sort(sorted.begin(), sorted.end(),
              [](const DataPoint& a, const DataPoint& b) { return a.value < b.value; });
    double passed = 0;
    for (size_t i = 0; i < sorted.size(); ++i) {
        passed += sorted[i].frequency;
        if (std::fabs(passed - n / 2) <= 1e-12 * n && i + 1 < sorted.size())
            return (sorted[i].value + sorted[i + 1].value) / 2.0;
        if (passed > n / 2) return sorted[i].value;
    }
    return sorted.back().value;
}

double StatsEngine::getStandardDeviation() const {
    const double n = count();
    if (!(n > 0)) return 0.0;

    double mean = getMean();
    double sumSqDiff = 0;
    for (auto& dp : _data) {
        double diff = dp.value - mean;
        sumSqDiff += diff * diff * dp.frequency;
    }
    // Population standard deviation (σ)
    return std::sqrt(sumSqDiff / n);
}

double StatsEngine::getMin() const {
    if (_data.empty()) return 0.0;
    double m = _data[0].value;
    for (size_t i = 1; i < _data.size(); ++i) {
        if (_data[i].value < m) m = _data[i].value;
    }
    return m;
}

double StatsEngine::getMax() const {
    if (_data.empty()) return 0.0;
    double m = _data[0].value;
    for (size_t i = 1; i < _data.size(); ++i) {
        if (_data[i].value > m) m = _data[i].value;
    }
    return m;
}
