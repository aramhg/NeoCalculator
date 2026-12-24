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
 * MathApi.cpp: compile-time checks of the contract, for the board and the host.
 * Every build compiles them; they add no code.
 */

#include "MathEngines.h"

#include <type_traits>

namespace numos::api {
namespace {

// A request and its result travel through the queues by move, and a request
// can be repeated, so both are plain owning values.
static_assert(std::is_nothrow_move_constructible_v<EvaluationRequest>);
static_assert(std::is_copy_constructible_v<EvaluationRequest>);
static_assert(std::is_nothrow_move_constructible_v<MathResult>);
static_assert(std::is_nothrow_move_assignable_v<MathResult>);
static_assert(std::is_copy_constructible_v<MathResult>);

// The worker can neither edit the expression nor the variables.
static_assert(std::is_const_v<MathExpression::element_type>);
static_assert(std::is_const_v<
    decltype(EvaluationContext::variables)::element_type>);

// Applications see only the service; engines stay behind the worker.
static_assert(std::is_abstract_v<IMathService> && std::is_abstract_v<IMathEngine>);

// The tree keeps Unsupported last: diagnostics are sized by it.
static_assert(static_cast<unsigned>(EngineNodeKind::Unsupported) == 28);

} // namespace
} // namespace numos::api
