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
 * MathService.h: the one IMathService. Applications see only math/api/MathApi.h; the
 * code that starts the calculator makes this object and gives it the engines.
 *
 * The UI task calls the five functions of IMathService. One other task, the worker,
 * calls work(), or runOne() when it has its own loop. Only the worker calls engines,
 * so an engine needs no lock.
 *
 * The end belongs to the code that made the service and its worker: call stop(), wait
 * until the worker task has ended, and only then destroy the service, after it the
 * engines. stop() is not a join. A worker with its own loop needs its own sign to leave
 * it: runOne() says only that nothing waits.
 */

#pragma once

#include "../engines/MathEngines.h"

#include <array>
#include <condition_variable>
#include <mutex>
#include <vector>

namespace numos::api {

class MathService final : public IMathService {
public:
    /// Requests that wait, run, or have a result that nobody has read, of all clients.
    static constexpr size_t kMaxRequests = 8;
    static constexpr size_t kMaxClients = 8;

    /// The engines in the order of preference; a null one is left out. They must outlive
    /// the service. The numbers given out go on after lastRequest and lastClient: only a
    /// test of their end sets these.
    explicit MathService(std::vector<IMathEngine*> engines, RequestId lastRequest = 0,
                         ClientId lastClient = 0);

    ClientId open() override;
    void close(ClientId client) override;
    RequestId submit(EvaluationRequest request) override;
    void cancel(RequestId id) override;
    bool poll(ClientId client, MathResult& out) override;

    /// From any task. A request waits or runs, also one that was cancelled and has not
    /// stopped yet: the calculator must not go to sleep. A result that nobody has read
    /// is no work: with nothing else it is false.
    bool busy();

    /// Worker only. Calculates the oldest waiting request; false when there is none.
    bool runOne();
    /// Worker only. Calculates requests as they come, until stop().
    void work();
    /// From any task, for good. At one point in time every waiting request becomes
    /// Cancelled, and submit() gives 0 from then on. A calculation that runs ends as
    /// usual, its result too, and then work() returns; from runOne() the worker comes
    /// back in the same way. poll(), cancel() and close() go on, so every accepted
    /// request still has its one result. A second call changes nothing.
    ///
    /// Does not wait for the calculation: when stop() returns, the worker may still be
    /// inside work() or runOne() and use this object. The service may be destroyed only
    /// when the worker task has ended, or will never call it again, and no other task is
    /// inside one of its functions, stop() included.
    void stop();

private:
    enum class State : uint8_t { Free, Waiting, Running, Ready };
    // Everything a request needs later has its place from the start: after submit()
    // nothing here allocates memory, so a result cannot be lost for want of it.
    struct Slot {
        State state = State::Free;
        RequestId id = 0;
        ClientId client = 0;
        EvaluationRequest request;   // Waiting
        MathResult result;           // Ready
    };

    Slot* oldest(State state, ClientId client = 0);   // under the lock; 0: any client
    bool opened(ClientId client) const;               // under the lock
    MathResult calculate(const EvaluationRequest& request) noexcept;

    std::vector<IMathEngine*> engines_;   // never changed after the constructor
    std::mutex mutex_;   // over everything below, never held during a calculation
    std::condition_variable changed_;
    std::array<Slot, kMaxRequests> slots_;
    std::array<ClientId, kMaxClients> clients_{};     // 0: a free place
    ClientId lastClient_;
    RequestId lastRequest_;
    bool calculating_ = false, stop_ = false;
};

}  // namespace numos::api
