// SPDX-License-Identifier: GPL-3.0-or-later
// The rules of IMathService as checks. Every implementation runs them: the small
// one in api_test.cpp now, the math worker when it exists.
#pragma once

#include <functional>
#include <set>
#include <vector>

#include "math/api/MathApi.h"

namespace servicecontract {

using namespace numos::api;

/// `settle` returns when every accepted request has been calculated or dropped.
/// `request` makes a valid request without its client.
inline void run(IMathService& service, const std::function<void()>& settle,
                const std::function<EvaluationRequest()>& request,
                const std::function<void(bool, const char*)>& check) {
    const auto submit = [&](ClientId client) {
        auto made = request();
        made.client = client;
        return service.submit(std::move(made));
    };
    const auto drain = [&](ClientId client) {
        std::vector<MathResult> out;
        MathResult next;
        while (service.poll(client, next)) out.push_back(std::move(next));
        return out;
    };

    const ClientId first = service.open(), second = service.open();
    check(first && second && first != second, "every opening is another client");

    const RequestId a = submit(first), b = submit(second), c = submit(first);
    check(a && b && c && std::set<RequestId>{a, b, c}.size() == 3, "request ids differ");
    settle();
    auto mine = drain(first), other = drain(second);
    check(mine.size() == 2 && mine[0].id == a && mine[1].id == c && other.size() == 1 &&
              other[0].id == b && other[0].client == second &&
              mine[0].status == MathStatus::Success,
          "each client reads one result for each of its requests");
    service.cancel(a);
    settle();
    check(drain(first).empty(), "a cancel after the result was read does nothing");

    const RequestId waiting = submit(first);
    service.cancel(waiting);
    service.cancel(waiting);
    settle();
    mine = drain(first);
    check(mine.size() == 1 && mine[0].id == waiting && mine[0].status == MathStatus::Cancelled &&
              consistent(mine[0]),
          "a request cancelled twice gives one Cancelled");

    const RequestId ready = submit(first);
    settle();
    service.cancel(ready);
    settle();
    mine = drain(first);
    check(mine.size() == 1 && mine[0].id == ready && mine[0].status == MathStatus::Cancelled,
          "a ready but unread result becomes Cancelled");

    auto broken = request();
    broken.client = first;
    broken.context.limits.timeMs = 0;
    const RequestId invalid = service.submit(std::move(broken));
    settle();
    mine = drain(first);
    check(invalid && mine.size() == 1 && mine[0].id == invalid &&
              mine[0].status == MathStatus::InvalidInput,
          "an invalid request is answered with InvalidInput");

    submit(first);                       // ready and unread
    settle();
    const RequestId dropped = submit(first);   // not started
    service.cancel(submit(first));       // cancelled
    const RequestId kept = submit(second);
    service.close(first);
    service.cancel(dropped);
    check(drain(first).empty(), "nothing is delivered after close");
    settle();
    check(drain(first).empty(), "a late result or cancel is not delivered after close");
    other = drain(second);
    check(other.size() == 1 && other[0].id == kept, "close does not touch another client");
    check(submit(first) == 0, "a closed client cannot submit");

    const ClientId again = service.open();
    check(again && again != first && again != second && drain(again).empty(),
          "the next opening is a new client without old results");
    const RequestId later = submit(again);
    check(later && !std::set<RequestId>{a, b, c, waiting, ready, invalid, dropped, kept}.count(later),
          "a request id is not used again");
    settle();
    check(drain(again).size() == 1, "the new client works");
    service.close(again);
    service.close(second);
}

} // namespace servicecontract
