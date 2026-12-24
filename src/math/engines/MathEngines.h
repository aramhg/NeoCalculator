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
 * MathEngines.h: what an engine implements. Called by the math worker only,
 * never included by an application.
 *
 * An engine returns nullptr for an ability it does not have. It fills status,
 * completeness, payload and diagnostics; the worker fills id and client and
 * checks the result with consistent() before it publishes it.
 */

#pragma once

#include "../api/MathApi.h"

namespace numos::api {

class ISolver {
public:
    virtual ~ISolver() = default;
    virtual MathResult solve(const SolveOp&, const EvaluationContext&) = 0;
};
class IDifferentiator {
public:
    virtual ~IDifferentiator() = default;
    virtual MathResult differentiate(const DerivativeOp&, const EvaluationContext&) = 0;
};
class IIntegrator {
public:
    virtual ~IIntegrator() = default;
    virtual MathResult integrate(const IntegralOp&, const EvaluationContext&) = 0;
};
class IFunctionSampler {
public:
    virtual ~IFunctionSampler() = default;
    virtual MathResult sample(const SampleOp&, const EvaluationContext&) = 0;
};

class IMathEngine {
public:
    virtual ~IMathEngine() = default;
    virtual const char* name() const = 0;   // for the worker's log only
    virtual MathResult evaluate(const EvaluateOp&, const EvaluationContext&) = 0;
    virtual MathResult transform(const TransformOp&, const EvaluationContext&) = 0;
    /// True: every allocation of a calculation is counted and stops over
    /// EvaluationLimits::engineBytes. Free memory measured before and after is not
    /// that, it misses the peak.
    virtual bool keepsMemoryBudget() const { return false; }
    virtual ISolver* solver() { return nullptr; }
    virtual IDifferentiator* differentiator() { return nullptr; }
    virtual IIntegrator* integrator() { return nullptr; }
    virtual IFunctionSampler* sampler() { return nullptr; }
};

} // namespace numos::api
