// SPDX-License-Identifier: GPL-3.0-or-later
// Graph analysis, statistics, sequences and number cells. Host only.

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "apps/NumberCell.h"
#include "apps/SequenceFormula.h"
#include "apps/StatsEngine.h"
#include "math/MathAnalysis.h"

static int checks = 0, failed = 0;

static void check(bool ok, const char* what) {
    ++checks;
    if (ok) return;
    ++failed;
    std::printf("FAIL %s\n", what);
}

static bool near(double a, double b, double tolerance = 1e-4) { return std::fabs(a - b) <= tolerance; }

// The grapher evaluates in single precision
template <class F>
static math::EvalFunc single(F f) {
    return [f](double x) -> double { return static_cast<float>(f(static_cast<float>(x))); };
}

template <class F>
static void root(const char* what, F f, double expected) {
    const auto result = math::findRoot(single(f), -10, 10);
    check(std::isnan(expected) ? !result.found : result.found && near(result.x, expected), what);
}

template <class F>
static void area(const char* what, F f, double expected) {
    const auto result = math::numericalIntegral(single(f), -10, 10);
    check(std::isnan(expected) ? !result.found
                               : result.found && near(result.y, expected, 1e-3 * (1 + std::fabs(expected))), what);
}

static void cell(const char* what, std::initializer_list<KeyCode> keys, const char* expected) {
    NumberCell number;
    for (const auto key : keys) number.type(key);
    check(!std::strcmp(number.text(), expected), what);
}

int main() {
    const double none = std::nan("");
    root("1/(x-1) has no root", [](double x) { return 1 / (x - 1); }, none);
    root("ln x", [](double x) { return std::log(x); }, 1);
    root("sqrt(x)-1", [](double x) { return std::sqrt(x) - 1; }, 1);
    root("(x-0.33)^2", [](double x) { return (x - 0.33) * (x - 0.33); }, 0.33);
    root("sqrt(x)", [](double x) { return std::sqrt(x); }, 0);
    root("x^2-2", [](double x) { return x * x - 2; }, -std::sqrt(2.0));
    root("x^2+1", [](double x) { return x * x + 1; }, none);
    root("a jump", [](double x) { return std::floor(x) - 0.5; }, none);

    area("x^2", [](double x) { return x * x; }, 2000.0 / 3);
    area("ln x", [](double x) { return std::log(x); }, 10 * std::log(10.0) - 10);
    area("1/sqrt|x|", [](double x) { return 1 / std::sqrt(std::fabs(x)); }, 4 * std::sqrt(10.0));
    area("1/x", [](double x) { return 1 / x; }, none);
    area("1/x^2", [](double x) { return 1 / (x * x); }, none);
    std::srand(1);
    for (int i = 0; i < 500; ++i) {
        const double c = -9 + 18.0 * std::rand() / RAND_MAX, k = std::pow(10, -2 + 4.0 * std::rand() / RAND_MAX);
        area("k/(x-c)", [=](double x) { return k / (x - c); }, none);
        area("k/(x-c)^2", [=](double x) { return k / ((x - c) * (x - c)); }, none);
        root("k/(x-c)", [=](double x) { return k / (x - c); }, none);
    }

    StatsEngine stats;
    stats.setData({{10, 1}, {20, 1}, {0, 1}});
    check(near(stats.getMean(), 10) && near(stats.getMedian(), 10), "10, 20, 0");
    stats.setData({{1, 1}, {2, 1}});
    check(near(stats.getMedian(), 1.5), "even count");
    stats.setData({{1, 1.5}, {2, 1.5}});
    check(near(stats.getMean(), 1.5) && near(stats.getMedian(), 1.5) && near(stats.count(), 3), "fractional frequency");
    stats.setData({{7, 1}, {5, 9999999999.0}});
    check(near(stats.getMedian(), 5), "huge frequency");

    const auto term = [](const char* text, double n) { return SequenceFormula::evaluate(text, n); };
    check(near(term("2*n-1", 3), 5), "2*n-1");
    check(near(term("-n^2+1/2", 3), -8.5), "-n^2+1/2");
    check(near(term("6/(n+1)", 2), 2), "6/(n+1)");
    check(near(term("2^-n", 1), 0.5), "2^-n");
    check(near(term("3n(n+1)", 2), 18), "3n(n+1)");
    check(std::isnan(term("1/n", 0)) && std::isnan(term("2*", 1)) && std::isnan(term("", 1)), "no value");

    cell("sign and point", {KeyCode::NUM_1, KeyCode::DOT, KeyCode::DOT, KeyCode::NUM_5, KeyCode::NEGATE}, "-1.5");
    cell("sign twice", {KeyCode::NEG, KeyCode::NUM_3, KeyCode::NEG}, "3");
    NumberCell number;
    for (const double value : {12345.678, 0.1, -1e-300, 1.0 / 3.0}) {
        number.set(value);
        check(number.value() == value, "the text keeps every digit");
    }

    std::printf("%d checks, %d failed\n", checks, failed);
    return failed != 0;
}
