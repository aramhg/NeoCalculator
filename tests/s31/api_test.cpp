// SPDX-License-Identifier: GPL-3.0-or-later
// The math API contract: a request owns everything it refers to. Host only.

#include <cstdio>
#include <string>
#include <thread>

#include "math/api/MathEngines.h"

using namespace numos;
using namespace numos::api;

static int checks = 0, failed = 0;

static void check(bool ok, const char* what) {
    ++checks;
    if (ok) return;
    ++failed;
    std::printf("FAIL %s\n", what);
}

static vpam::NodePtr row(vpam::NodePtr node) {
    auto out = vpam::makeRow();
    static_cast<vpam::NodeRow*>(out.get())->appendChild(std::move(node));
    return out;
}

static vpam::NodePtr third() {
    return row(vpam::makeFraction(row(vpam::makeNumber("1")), row(vpam::makeNumber("3"))));
}

// Answers an evaluation with the exact variable A and has no other ability.
class EchoEngine : public IMathEngine {
public:
    EngineId id() const override { return EngineId::Numeric; }
    MathResult evaluate(const EvaluateOp&, const EvaluationContext& context) override {
        MathResult result;
        result.status = MathStatus::Success;
        Answer answer;
        answer.exactText = context.variables->values.at(0).exactText;
        result.payload = Values{{answer}};
        return result;
    }
    MathResult transform(const TransformOp&, const EvaluationContext&) override {
        MathResult result;
        result.status = MathStatus::Unsupported;
        return result;
    }
};

int main() {
    // The screen's tree is laid out, edited and destroyed while the copy is read.
    auto authored = third();
    const std::string before = vpam::dumpTree(authored.get());
    EvaluationRequest request;
    request.operation = EvaluateOp{freeze(*authored)};
    const EvaluationRequest copy = request;
    bool same = true;
    std::thread worker([&copy, &before, &same] {
        const auto& expression = std::get<EvaluateOp>(copy.operation).expression;
        for (int i = 0; i < 2000; ++i) same = same && vpam::dumpTree(expression.get()) == before;
    });
    for (int i = 0; i < 200; ++i) {
        vpam::calculateLayoutChecked(*authored, vpam::defaultFontMetrics());
        static_cast<vpam::NodeRow*>(authored.get())->appendChild(vpam::makeNumber("7"));
    }
    authored.reset();
    worker.join();
    check(same, "a frozen expression does not follow the screen");

    // A change of A after the snapshot does not reach the request.
    auto variables = std::make_shared<VariableSnapshot>();
    VariableValue a;
    a.name = 'A';
    a.exactText = "1/3";
    variables->values.push_back(a);
    request.context.variables = std::make_shared<const VariableSnapshot>(*variables);
    variables->values[0].exactText = "7";
    EchoEngine engine;
    const auto result = engine.evaluate(std::get<EvaluateOp>(request.operation), request.context);
    const auto* values = std::get_if<Values>(&result.payload);
    check(values && values->items.size() == 1 && values->items[0].exactText == "1/3",
          "a request keeps the exact variable it was made with");

    check(!engine.solver() && !engine.differentiator() && !engine.integrator() && !engine.sampler(),
          "an engine has only the abilities it names");

    const MathResult fresh;
    check(fresh.status == MathStatus::InternalError && fresh.payload.index() == 0,
          "an unfilled result is not a success");

    std::printf("%d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}
