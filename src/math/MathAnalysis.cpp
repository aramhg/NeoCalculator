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
 * MathAnalysis.cpp — Numerical Analysis Engine
 *
 * Lightweight implementations of root-finding, extremum detection,
 * intersection search, and numerical integration.
 *
 * All algorithms enforce strict iteration limits (MAX_ITER = 100)
 * to guarantee bounded execution time on ESP32-S3, preventing
 * watchdog timer resets.
 */

#include "MathAnalysis.h"
#include <algorithm>
#include <numeric>

namespace math {

// ════════════════════════════════════════════════════════════════════════════
// findRoot — the leftmost root in [xMin, xMax]
//
// A scan looks for the three shapes a root can have: a sign change, a point
// where the curve touches the axis ((x-1)^2) and the end of the domain
// (sqrt(x)). A sign change at a pole (1/x) is not a root.
// ════════════════════════════════════════════════════════════════════════════

namespace {

double bisectRoot(const EvalFunc& f, double a, double b, double fa) {
    for (int i = 0; i < MAX_ITER && b - a > 1e-12 * (1.0 + std::fabs(a)); ++i) {
        const double mid = a + (b - a) * 0.5, value = f(mid);
        if (value == 0.0 || !std::isfinite(value)) return mid;
        if ((value < 0.0) == (fa < 0.0)) a = mid;
        else b = mid;
    }
    return a + (b - a) * 0.5;
}

// f changes between "no value" at a and a value at b (either order on the axis).
double domainEdge(const EvalFunc& f, double outside, double inside) {
    for (int i = 0; i < 40; ++i) {
        const double mid = outside + (inside - outside) * 0.5;
        (std::isfinite(f(mid)) ? inside : outside) = mid;
    }
    return inside;
}

double lowestPoint(const EvalFunc& f, double a, double b) {
    for (int i = 0; i < 60; ++i) {
        const double third = (b - a) / 3.0;
        if (std::fabs(f(a + third)) <= std::fabs(f(b - third))) b -= third;
        else a += third;
    }
    return a + (b - a) * 0.5;
}

} // namespace

AnalysisResult findRoot(const EvalFunc& f, double xMin, double xMax,
                        double tol) {
    AnalysisResult res = { false, 0.0, 0.0 };
    if (!f || !(xMax > xMin)) return res;

    static constexpr int SCAN_PTS = 400;
    const double step = (xMax - xMin) / SCAN_PTS;
    const auto accept = [&](double x) {
        const double y = f(x);
        res = { true, x, std::isfinite(y) ? y : 0.0 };
        return res;
    };

    double x0 = xMin, y0 = f(x0), xBefore = x0, yBefore = std::nan("");
    if (y0 == 0.0) return accept(x0);
    for (int i = 1; i <= SCAN_PTS; ++i) {
        const double x1 = xMin + i * step, y1 = f(x1);
        const bool ok0 = std::isfinite(y0), ok1 = std::isfinite(y1);

        if (ok0 && ok1 && y0 * y1 < 0.0) {
            const double x = bisectRoot(f, x0, x1, y0);
            // Near a root the value goes to 0, near a pole or a jump it does not.
            if (std::fabs(f(x)) <= tol + 1e-3 * std::min(std::fabs(y0), std::fabs(y1))) return accept(x);
        } else if (ok0 != ok1) {
            const double edge = ok1 ? domainEdge(f, x0, x1) : domainEdge(f, x1, x0);
            if (std::fabs(f(edge)) <= 1e-3 * std::fabs(ok1 ? y1 : y0)) return accept(edge);
            // The sign may change between the edge and the next sample.
            const double inner = ok1 ? x1 : x0, innerY = ok1 ? y1 : y0, edgeY = f(edge);
            if (std::isfinite(edgeY) && edgeY * innerY < 0.0) {
                const double x = ok1 ? bisectRoot(f, edge, inner, edgeY) : bisectRoot(f, inner, edge, innerY);
                if (std::fabs(f(x)) <= tol + 1e-3 * std::fabs(innerY)) return accept(x);
            }
        } else if (ok1 && std::isfinite(yBefore) &&
                   std::fabs(y0) <= std::fabs(yBefore) && std::fabs(y0) <= std::fabs(y1) &&
                   std::fabs(y0) <= 0.4 * std::max(std::fabs(yBefore), std::fabs(y1))) {
            const double x = lowestPoint(f, xBefore, x1);
            if (std::fabs(f(x)) <= 1e-5 * std::max(std::fabs(yBefore), std::fabs(y1))) return accept(x);
        }
        if (y1 == 0.0) return accept(x1);
        xBefore = x0;
        yBefore = y0;
        x0 = x1;
        y0 = y1;
    }
    return res;
}

// ════════════════════════════════════════════════════════════════════════════
// findExtremum — Coarse scan + Golden-section refinement
//
// Phase 1: Evaluate ~200 points to find the candidate
// Phase 2: Golden-section search to refine
// ════════════════════════════════════════════════════════════════════════════

AnalysisResult findExtremum(const EvalFunc& f, double xMin, double xMax,
                            bool isMax) {
    AnalysisResult res = { false, 0.0, 0.0 };
    if (!f) return res;

    // Phase 1: Coarse scan
    static constexpr int SCAN_PTS = 200;
    double step = (xMax - xMin) / SCAN_PTS;
    double bestX = xMin;
    double bestY = f(xMin);

    if (std::isnan(bestY) || std::isinf(bestY)) {
        bestY = isMax ? -1e30 : 1e30;
    }

    for (int i = 1; i <= SCAN_PTS; ++i) {
        double cx = xMin + i * step;
        double cy = f(cx);
        if (std::isnan(cy) || std::isinf(cy)) continue;

        if ((isMax && cy > bestY) || (!isMax && cy < bestY)) {
            bestX = cx;
            bestY = cy;
            res.found = true;
        }
    }

    if (!res.found) return res;

    // Phase 2: Golden-section refinement around bestX
    static constexpr double PHI = 0.6180339887;  // 1/φ = 2/(1+√5), reciprocal of golden ratio
    double a = std::max(xMin, bestX - step * 5);
    double b = std::min(xMax, bestX + step * 5);

    for (int iter = 0; iter < MAX_ITER; ++iter) {
        if ((b - a) < DEFAULT_TOL) break;

        double x1 = b - PHI * (b - a);
        double x2 = a + PHI * (b - a);
        double f1 = f(x1);
        double f2 = f(x2);

        if (std::isnan(f1) || std::isinf(f1)) { a = x1; continue; }
        if (std::isnan(f2) || std::isinf(f2)) { b = x2; continue; }

        if (isMax) {
            if (f1 > f2) b = x2; else a = x1;
        } else {
            if (f1 < f2) b = x2; else a = x1;
        }
    }

    res.x = (a + b) * 0.5;
    res.y = f(res.x);
    if (std::isnan(res.y) || std::isinf(res.y)) {
        res.found = false;
    }
    return res;
}

// ════════════════════════════════════════════════════════════════════════════
// findIntersection — Find where f1(x) = f2(x)
//
// Reduces to root-finding on g(x) = f1(x) - f2(x).
// ════════════════════════════════════════════════════════════════════════════

AnalysisResult findIntersection(const EvalFunc& f1, const EvalFunc& f2,
                                double xMin, double xMax) {
    if (!f1 || !f2) return { false, 0.0, 0.0 };

    auto diff = [&](double x) -> double {
        double y1 = f1(x);
        double y2 = f2(x);
        if (std::isnan(y1) || std::isinf(y1) ||
            std::isnan(y2) || std::isinf(y2)) {
            return NAN;
        }
        return y1 - y2;
    };

    AnalysisResult res = findRoot(diff, xMin, xMax);
    if (res.found) {
        // Store actual y-value from f1 (not the difference)
        res.y = f1(res.x);
    }
    return res;
}

// ════════════════════════════════════════════════════════════════════════════
// numericalIntegral — Adaptive Simpson's rule
//
// The range is cut into panels; a panel is halved until the two estimates
// agree. Where the function has no value (ln x for x < 0) it counts as 0: the
// result is the area of the visible part. found == false: the integral
// diverges (1/x or 1/x^2 across x = 0).
// ════════════════════════════════════════════════════════════════════════════

namespace {

struct Integrator {
    static constexpr int MAX_DEPTH = 18;

    const EvalFunc& f;
    double areas[MAX_DEPTH + 1] = {};   // area found at each depth

    static double known(double y) { return std::isfinite(y) ? y : 0.0; }

    // Towards a peak the halving stops deeper and deeper. Under 1/|x| every
    // depth holds the same area and the sum has no limit; under 1/sqrt(|x|)
    // the areas get smaller.
    bool endless() const {
        const auto sum = [&](int from) { return std::accumulate(areas + from, areas + from + 5, 0.0); };
        return areas[MAX_DEPTH] > 0.0 && sum(MAX_DEPTH - 5) > 0.5 * sum(MAX_DEPTH - 12);
    }

    double panel(double a, double b, double ya, double ym, double yb, double whole, int depth) {
        const double m = a + (b - a) * 0.5, h = b - a;
        const double yl = f(a + h * 0.25), yr = f(a + h * 0.75);
        const double fa = known(ya), fl = known(yl), fm = known(ym), fr = known(yr), fb = known(yb);
        const int values = std::isfinite(ya) + std::isfinite(yl) + std::isfinite(ym) +
                           std::isfinite(yr) + std::isfinite(yb);
        const double left = h / 12.0 * (fa + 4.0 * fl + fm), right = h / 12.0 * (fm + 4.0 * fr + fb);
        const double error = std::fabs(left + right - whole);
        const double size = h * std::max({std::fabs(fa), std::fabs(fl), std::fabs(fm), std::fabs(fr), std::fabs(fb)});
        // The curve is evaluated in single precision: 1e-6 is what it can give.
        // Halves of 1/x around a pole cancel: a panel with a gap is always cut.
        if (depth == MAX_DEPTH || ((values == 5 || values == 0) && error <= 1e-6 * size + 1e-9)) {
            areas[depth] += std::fabs(left + right);
            return left + right + (left + right - whole) / 15.0;
        }
        const double first = panel(a, m, ya, yl, ym, left, depth + 1);
        return first + panel(m, b, ym, yr, yb, right, depth + 1);
    }
};

} // namespace

AnalysisResult numericalIntegral(const EvalFunc& f, double xMin, double xMax) {
    AnalysisResult res = { false, 0.0, 0.0 };
    if (!f) return res;
    if (xMax <= xMin) return res;

    static constexpr int PANELS = 50;
    const double h = (xMax - xMin) / PANELS;
    bool diverges = false;
    double area = 0.0, a = xMin, ya = f(a);
    for (int i = 1; i <= PANELS + 1 && !diverges; ++i) {
        // Cuts at uneven places: a pole at a round number stays inside a panel.
        const double b = i > PANELS ? xMax : xMin + (i - 0.381966) * h;
        const double yb = f(b), ym = f(a + (b - a) * 0.5);
        const double whole = (b - a) / 6.0 *
            (Integrator::known(ya) + 4.0 * Integrator::known(ym) + Integrator::known(yb));
        Integrator integrator{f};
        area += integrator.panel(a, b, ya, ym, yb, whole, 0);
        diverges = integrator.endless();
        a = b;
        ya = yb;
    }
    if (diverges || !std::isfinite(area)) return res;

    res.found = true;
    res.x = xMax;
    res.y = area;
    return res;
}

} // namespace math
