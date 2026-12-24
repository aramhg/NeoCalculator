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
 * GiacMathEngine.h: Giac as an engine of the math API. Only the code that makes the
 * MathService includes this; applications see math/api/MathApi.h.
 *
 * The object holds nothing of its own. The context of Giac belongs to GiacEngine, and
 * every operation takes it for its whole length, from the variables to the last text,
 * with a GiacEngine::Session. So it does not matter that the applications that are not
 * moved yet use the same context from another task: one waits for the other.
 *
 * Stored variables come only from the snapshot of the request. x, y, z and the names of
 * the request are free, whatever was assigned to them before.
 *
 * Not here yet: a calculation cannot be interrupted. EvaluationLimits::timeMs is
 * looked at only between the points of a curve or a grid, and engineBytes not at all.
 */

#pragma once

#include "../engines/MathEngines.h"

namespace numos::api {

class GiacMathEngine final : public IMathEngine,
                             ISolver,
                             IDifferentiator,
                             IIntegrator,
                             IFunctionSampler {
public:
    const char* name() const override { return "giac"; }
    MathResult evaluate(const EvaluateOp&, const EvaluationContext&) override;
    MathResult transform(const TransformOp&, const EvaluationContext&) override;

    ISolver* solver() override { return this; }
    IDifferentiator* differentiator() override { return this; }
    IIntegrator* integrator() override { return this; }
    IFunctionSampler* sampler() override { return this; }

private:
    MathResult solve(const SolveOp&, const EvaluationContext&) override;
    MathResult differentiate(const DerivativeOp&, const EvaluationContext&) override;
    MathResult integrate(const IntegralOp&, const EvaluationContext&) override;
    MathResult sample(const SampleOp&, const EvaluationContext&) override;
};

}  // namespace numos::api
