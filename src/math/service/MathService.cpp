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

// See MathService.h, and IMathService in MathApi.h for the rules.

#include "MathService.h"

#include <algorithm>
#include <chrono>
#include <limits>
#include <new>
#include <optional>

namespace numos::api {
namespace {

using Lock = std::unique_lock<std::mutex>;

MathResult failure(MathErrorCode code) {
    MathResult result;
    result.status = statusOf(code);
    result.diagnostics.code = code;
    return result;
}
MathResult cancelled() {
    MathResult result;
    result.status = MathStatus::Cancelled;
    result.diagnostics.code = MathErrorCode::None;
    return result;
}

// nullopt: the engine does not have this ability.
struct Ask {
    IMathEngine& engine;
    const EvaluationContext& context;

    using Reply = std::optional<MathResult>;
    Reply operator()(const EvaluateOp& op) const { return engine.evaluate(op, context); }
    Reply operator()(const TransformOp& op) const { return engine.transform(op, context); }
    Reply operator()(const SolveOp& op) const {
        auto* solver = engine.solver();
        return solver ? Reply(solver->solve(op, context)) : std::nullopt;
    }
    Reply operator()(const DerivativeOp& op) const {
        auto* differentiator = engine.differentiator();
        return differentiator ? Reply(differentiator->differentiate(op, context)) : std::nullopt;
    }
    Reply operator()(const IntegralOp& op) const {
        auto* integrator = engine.integrator();
        return integrator ? Reply(integrator->integrate(op, context)) : std::nullopt;
    }
    Reply operator()(const SampleOp& op) const {
        auto* sampler = engine.sampler();
        return sampler ? Reply(sampler->sample(op, context)) : std::nullopt;
    }
};

// What an engine said, or why it cannot be published.
MathResult checked(const EvaluationRequest& request, MathResult result) {
    if (!withinResultBudget(result, request.context.limits.resultBytes)) {
        if (result.status == MathStatus::Success) return failure(MathErrorCode::ResultTooLarge);
        result.diagnostics.text.clear();   // the code is enough
    }
    // Only the service cancels.
    if (result.status == MathStatus::Cancelled) return failure(MathErrorCode::InternalFailure);
    const auto fault = faultOf(request, result);
    return fault == MathErrorCode::None ? std::move(result) : failure(fault);
}

// Another engine may still find an answer. After any other failure it could not: the
// value does not exist, or the time or the memory of the request is used up.
bool anotherMayAnswer(MathErrorCode code) {
    return code == MathErrorCode::UnsupportedOperation || code == MathErrorCode::EngineFailure ||
           code == MathErrorCode::ConvergenceFailure;
}

}  // namespace

// ── The UI task ─────────────────────────────────────────────────────────
// What is taken out of a slot is destroyed after the lock is released: a large result
// would make the other task wait.

MathService::Slot* MathService::oldest(State state, ClientId client) {
    Slot* out = nullptr;
    for (auto& slot : slots_)
        if (slot.state == state && (!client || slot.client == client) && (!out || slot.id < out->id))
            out = &slot;
    return out;
}

bool MathService::opened(ClientId client) const {
    return client && std::find(clients_.begin(), clients_.end(), client) != clients_.end();
}

MathService::MathService(std::vector<IMathEngine*> engines, RequestId lastRequest, ClientId lastClient)
    : engines_(std::move(engines)), lastClient_(lastClient), lastRequest_(lastRequest) {
    engines_.erase(std::remove(engines_.begin(), engines_.end(), nullptr), engines_.end());
}

ClientId MathService::open() {
    const Lock lock(mutex_);
    const auto place = std::find(clients_.begin(), clients_.end(), 0u);
    if (place == clients_.end() || lastClient_ == std::numeric_limits<ClientId>::max()) return 0;
    return *place = ++lastClient_;
}

void MathService::close(ClientId client) {
    {
        const Lock lock(mutex_);
        if (!opened(client)) return;
        // From here nothing reaches the client. The rest only gives the memory back.
        *std::find(clients_.begin(), clients_.end(), client) = 0;
    }
    for (bool found = true; found;) {
        Slot dropped;
        const Lock lock(mutex_);
        const auto slot = std::find_if(slots_.begin(), slots_.end(), [&](const Slot& one) {
            return one.state != State::Free && one.client == client;
        });
        found = slot != slots_.end();
        if (found) std::swap(*slot, dropped);
    }
}

RequestId MathService::submit(EvaluationRequest request) {
    const Lock lock(mutex_);
    Slot* slot = opened(request.client) ? oldest(State::Free) : nullptr;
    if (!slot || stop_ || lastRequest_ == std::numeric_limits<RequestId>::max()) return 0;
    slot->id = ++lastRequest_;
    slot->client = request.client;
    std::swap(slot->request, request);
    slot->state = State::Waiting;
    changed_.notify_one();
    return slot->id;
}

void MathService::cancel(RequestId id) {
    EvaluationRequest request;
    MathResult result = cancelled();
    const Lock lock(mutex_);
    for (auto& slot : slots_) {
        if (slot.state == State::Free || slot.id != id) continue;
        std::swap(slot.request, request);
        std::swap(slot.result, result);
        slot.state = State::Ready;
        return;
    }
}

bool MathService::poll(ClientId client, MathResult& out) {
    MathResult taken;
    {
        const Lock lock(mutex_);
        Slot* slot = opened(client) ? oldest(State::Ready, client) : nullptr;
        if (!slot) return false;
        std::swap(taken, slot->result);
        taken.id = slot->id;
        taken.client = client;
        slot->state = State::Free;
    }
    out = std::move(taken);
    return true;
}

bool MathService::busy() {
    const Lock lock(mutex_);
    return calculating_ || oldest(State::Waiting);
}

// ── The worker ──────────────────────────────────────────────────────────

bool MathService::runOne() {
    EvaluationRequest request;
    RequestId id = 0;
    {
        const Lock lock(mutex_);
        Slot* slot = oldest(State::Waiting);
        if (!slot) return false;
        slot->state = State::Running;
        id = slot->id;
        std::swap(request, slot->request);
        calculating_ = true;
    }
    MathResult result = calculate(request);
    const Lock lock(mutex_);
    calculating_ = false;
    for (auto& slot : slots_)
        if (slot.state == State::Running && slot.id == id) {   // not cancelled, not closed
            std::swap(slot.result, result);
            slot.state = State::Ready;
        }
    return true;
}

void MathService::work() {
    for (;;) {
        {
            Lock lock(mutex_);
            changed_.wait(lock, [this] { return stop_ || oldest(State::Waiting); });
            if (stop_) return;
        }
        runOne();
    }
}

void MathService::stop() {
    {
        const Lock lock(mutex_);
        stop_ = true;
        for (auto& slot : slots_)
            if (slot.state == State::Waiting) {
                slot.result = cancelled();
                slot.state = State::Ready;
            }
        changed_.notify_all();
    }
    // Nobody reads the requests any more: give their memory back.
    for (auto& slot : slots_) {
        EvaluationRequest request;
        const Lock lock(mutex_);
        std::swap(slot.request, request);
    }
}

MathResult MathService::calculate(const EvaluationRequest& request) noexcept {
    const auto start = std::chrono::steady_clock::now();
    MathResult result = failure(validate(request));
    if (result.diagnostics.code == MathErrorCode::None) {
        result = failure(MathErrorCode::UnsupportedOperation);
        bool tried = false;   // an engine that has the ability failed
        for (IMathEngine* engine : engines_) {
            std::optional<MathResult> reply;
            try {
                reply = std::visit(Ask{*engine, request.context}, request.operation);
                if (reply) reply = checked(request, std::move(*reply));
            } catch (const std::bad_alloc&) {
                reply = failure(MathErrorCode::OutOfMemory);
            } catch (...) {
                reply = failure(MathErrorCode::InternalFailure);
            }
            if (!reply) continue;
            const auto code = reply->diagnostics.code;
            const bool more = anotherMayAnswer(code);
            // The first engine that tried knows best why there is no answer.
            if (!more || !tried) result = std::move(*reply);
            if (!more) {
                if (tried && code == MathErrorCode::None) result.diagnostics.alternativeMethod = true;
                break;
            }
            tried = tried || code != MathErrorCode::UnsupportedOperation;
        }
    }
    result.diagnostics.elapsedMs = static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start).count());
    return result;
}

}  // namespace numos::api
