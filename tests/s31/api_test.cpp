// SPDX-License-Identifier: GPL-3.0-or-later
// The math API contract: what a request owns, what a result may say, and what
// the service guarantees. Host only; built with NUMOS_MATH_AST_TEST_ALLOCATOR.

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <limits>
#include <map>
#include <new>
#include <string>
#include <thread>

#include "math/engines/MathEngines.h"
#include "service_contract.h"

using namespace numos;
using namespace numos::api;

static int checks = 0, failed = 0;

static void check(bool ok, const char* what) {
    ++checks;
    if (ok) return;
    ++failed;
    std::printf("FAIL %s\n", what);
}

// ── Memory that ends after a chosen number of allocations ───────────────

static thread_local long allocationsLeft = -1;   // -1: no end

static void* allocate(std::size_t size) {
    if (allocationsLeft == 0) throw std::bad_alloc();
    if (allocationsLeft > 0) --allocationsLeft;
    if (void* p = std::malloc(size ? size : 1)) return p;
    throw std::bad_alloc();
}
void* operator new(std::size_t size) { return allocate(size); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
namespace vpam {
void* testNodeAllocate(std::size_t size) { return allocate(size); }
void testNodeRelease(void* p) { std::free(p); }
}

// ── Expressions ─────────────────────────────────────────────────────────

static vpam::NodePtr row(vpam::NodePtr node) {
    auto out = vpam::makeRow();
    static_cast<vpam::NodeRow*>(out.get())->appendChild(std::move(node));
    return out;
}
static vpam::NodePtr number(const char* digits) { return row(vpam::makeNumber(digits)); }
static vpam::NodePtr third() { return row(vpam::makeFraction(number("1"), number("3"))); }

// One node of every type, each with different children.
static std::vector<vpam::NodePtr> everyType() {
    using namespace vpam;
    std::vector<NodePtr> out;
    out.push_back(third());
    out.push_back(makeNumber("12.5"));
    out.push_back(makeOperator(OpKind::Sub));
    out.push_back(makeEmpty());
    out.push_back(makeFraction(number("1"), number("2")));
    out.push_back(makePower(number("3"), number("4")));
    out.push_back(makeRoot(number("5"), number("6")));
    out.push_back(makeParen(number("7"), DelimKind::Bar));
    out.push_back(makeFunction(FuncKind::Cos, number("8")));
    out.push_back(makeLogBase(number("9"), number("10")));
    out.push_back(makeConstant(ConstKind::Imag));
    out.push_back(makeVariable('B'));
    out.push_back(makePeriodicDecimal("1", "2", "34", true));
    out.push_back(makeDefIntegral(number("1"), number("2"), number("3"), row(makeVariable('y'))));
    out.push_back(makeSummation(number("1"), number("2"), number("3")));
    out.push_back(makeSubscript(row(makeVariable('x')), number("1")));
    out.push_back(makeBigOp(BigOpKind::Union, number("1"), number("2"), number("3")));
    out.push_back(makeSymbol("alpha"));
    out.push_back(makeSpecialValue(SpecialValueKind::Undefined));
    out.push_back(makeCollection(CollectionKind::Set));
    static_cast<NodeCollection*>(out.back().get())->appendElement(number("1"));
    static_cast<NodeCollection*>(out.back().get())->appendElement(number("2"));
    out.push_back(makeEquation(number("1"), number("2"), EquationKind::Assignment));
    out.push_back(makeMatrix(2, 2));
    for (uint8_t i = 0; i < 4; ++i)
        static_cast<NodeMatrix*>(out.back().get())->setCell(i / 2, i % 2, number(i % 2 ? "1" : "2"));
    out.push_back(makeInterval(number("1"), number("2"), true, false));
    out.push_back(makePiecewise());
    static_cast<NodePiecewise*>(out.back().get())->appendBranch(number("1"), number("2"), false);
    static_cast<NodePiecewise*>(out.back().get())->appendBranch(number("3"), nullptr, true);
    out.push_back(makeCall("gcd"));
    static_cast<NodeCall*>(out.back().get())->appendArgument(number("12"));
    static_cast<NodeCall*>(out.back().get())->appendArgument(number("18"));
    out.push_back(makeUnevaluated(number("1")));
    units::Atom unit;
    for (unsigned id = 1; id < 400 && !units::valid(unit); ++id) unit.unit = units::UnitId(id);
    out.push_back(makeUnit(unit));
    units::ReferenceAtom reference;
    for (unsigned id = 1; id < 400 && !units::valid(reference); ++id)
        reference.reference = units::ReferenceId(id);
    out.push_back(makeQuantityReference(reference));
    out.push_back(makeMeasurement(number("9.81"), number("0.02"), 77));
    return out;
}

static vpam::NodePtr nested(int depth) {
    auto out = number("1");
    for (int i = 0; i < depth; ++i) out = row(vpam::makeParen(std::move(out)));
    return out;
}

static vpam::NodePtr sum(int terms) {
    auto out = vpam::makeRow();
    auto* items = static_cast<vpam::NodeRow*>(out.get());
    for (int i = 0; i < terms; ++i) {
        if (i) items->appendChild(vpam::makeOperator(vpam::OpKind::Add));
        items->appendChild(vpam::makeNumber("1"));
    }
    return out;
}

static void freezeTests() {
    auto types = everyType();
    unsigned seen = 0;
    bool present = true, equal = true, atomic = true;
    for (const auto& node : types) {
        if (!node) { present = false; continue; }
        seen |= 1u << unsigned(node->type());
        vpam::calculateLayoutChecked(*node, vpam::defaultFontMetrics());
        const auto frozen = freeze(*node);
        // The dump has the size of every box, so the copy must draw the same.
        const std::string dump = vpam::dumpTree(node.get());
        auto drawn = vpam::cloneNode(frozen.expression.get());
        if (drawn) vpam::calculateLayoutChecked(*drawn, vpam::defaultFontMetrics());
        if (frozen.status != MathStatus::Success || vpam::dumpTree(drawn.get()) != dump) {
            equal = false;
            std::printf("  differs: %s\n", dump.c_str());
        }
        // Memory may end at every single allocation of the copy.
        for (long limit = 0;; ++limit) {
            allocationsLeft = limit;
            const auto short_ = freeze(*node);
            allocationsLeft = -1;
            if (short_.status == MathStatus::Success) break;
            atomic = atomic && limit < 1000 && !short_.expression &&
                     short_.status == MathStatus::ResourceLimit;
            if (!atomic) break;
        }
    }
    constexpr unsigned count = unsigned(vpam::NodeType::Measurement) + 1;
    check(present && seen == (1u << count) - 1, "the test has every node type");
    check(equal, "a frozen copy of every node type is the same and draws the same");
    check(atomic, "a copy without enough memory is ResourceLimit and leaves nothing");

    const auto status = [](const vpam::NodePtr& node, EvaluationLimits limits = {}) {
        const auto frozen = freeze(*node, limits);
        return !frozen.expression == (frozen.status != MathStatus::Success)
                   ? frozen.status : MathStatus::InternalError;
    };
    check(status(nested(limits::kMaxTreeDepth - 1)) == MathStatus::Success &&
              status(nested(limits::kMaxTreeDepth)) == MathStatus::ResourceLimit,
          "nesting is limited as in the engine");
    check(status(sum(limits::kMaxTreeNodes - 1)) == MathStatus::Success &&
              status(sum(limits::kMaxTreeNodes)) == MathStatus::ResourceLimit,
          "size is limited as in the engine");
    EvaluationLimits small;
    small.inputNodes = 3;
    check(status(sum(3), small) == MathStatus::ResourceLimit, "a request can lower a limit");
}

// ── Results ─────────────────────────────────────────────────────────────

static MathResult success(decltype(MathResult::payload) payload,
                          Completeness completeness = Completeness::Complete) {
    MathResult result;
    result.status = MathStatus::Success;
    result.completeness = completeness;
    result.payload = std::move(payload);
    return result;
}

static Answer exactAnswer(const char* text) {
    Answer answer;
    answer.exact.emplace();
    answer.exact->tree.kind = EngineNodeKind::Integer;
    answer.exact->tree.text = answer.exactText = text;
    return answer;
}

static void resultTests() {
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();
    const MathResult fresh;
    check(fresh.status == MathStatus::InternalError && consistent(fresh),
          "an unfilled result is not a success");
    auto failure = success(Values{{exactAnswer("1")}});
    check(consistent(failure), "one exact value is a whole answer");
    failure.status = MathStatus::Cancelled;
    check(!consistent(failure) && !consistent(success({})),
          "only a success has a payload, and always");

    Answer text;
    text.exactText = "f(x)";
    check(!consistent(success(Values{})) && !consistent(success(Values{{text}})) &&
              consistent(success(Values{{text}}, Completeness::TextOnly)) &&
              !consistent(success(Values{{Answer{}}}, Completeness::TextOnly)) &&
              !consistent(success(Values{{exactAnswer("1")}}, Completeness::TextOnly)),
          "an answer without a tree is TextOnly and has a text");
    Answer rounded;
    rounded.approximate = exactAnswer("2").exact;
    check(consistent(success(Values{{rounded}})), "an approximation can stand alone");

    RootSet roots;
    roots.kind = SolutionSetKind::Solutions;
    check(!consistent(success(roots)) && consistent(success(roots, Completeness::Partial)),
          "nothing found and nothing proved is Partial");
    roots.groups.resize(1);
    check(consistent(success(roots)) && !consistent(success(roots, Completeness::Conditional)),
          "Conditional needs a restriction");
    roots.restrictions.resize(1);
    check(!consistent(success(roots)) && consistent(success(roots, Completeness::Conditional)) &&
              consistent(success(roots, Completeness::Partial)),
          "a restriction is never silent");
    roots.kind = SolutionSetKind::NoSolution;
    check(!consistent(success(roots, Completeness::Conditional)), "NoSolution has no roots");
    RootSet families;
    families.kind = SolutionSetKind::Periodic;
    check(!consistent(success(families)), "Periodic needs a family");
    families.families.resize(1);
    check(consistent(success(families)), "a family is a whole answer");
    RootSet unknown;
    unknown.exactText = "solve(...)";
    check(!consistent(success(unknown)) && consistent(success(unknown, Completeness::TextOnly)),
          "an unknown set is TextOnly");

    const auto curve = [](std::vector<double> x, std::vector<double> y,
                          std::vector<uint32_t> breaks = {}) {
        return consistent(success(Samples{std::move(x), std::move(y), std::move(breaks)}));
    };
    check(curve({0, 1, 2}, {5, nan, 7}, {1, 2}), "NaN and breaks are allowed in a curve");
    check(!curve({0, 1, 2}, {5, 6}) && !curve({}, {}), "x and y have the same size");
    check(!curve({0, 1, 1}, {5, 6, 7}) && !curve({0, nan, 1}, {5, 6, 7}) &&
              !curve({0, 1}, {5, inf}),
          "x grows and y is a number or NaN");
    check(!curve({0, 1, 2}, {5, 6, 7}, {0}) && !curve({0, 1, 2}, {5, 6, 7}, {3}) &&
              !curve({0, 1, 2}, {5, 6, 7}, {2, 1}) && !curve({0, 1, 2}, {5, 6, 7}, {1, 1}),
          "a break is between two points and listed once");

    SampleGrid grid{2, 3, 0, 1, 0, 1, {1, 2, 3, 4, 5, nan}};
    check(consistent(success(grid)) && !consistent(success(grid, Completeness::Partial)),
          "a grid is whole");
    grid.rows = 3;
    check(!consistent(success(grid)), "a grid has rows * columns values");
}

// ── Requests ────────────────────────────────────────────────────────────

static MathExpression frozenThird() { return freeze(*third()).expression; }

static void requestTests() {
    const auto ok = [](Operation operation) {
        EvaluationRequest request;
        request.operation = std::move(operation);
        return validate(request) == MathStatus::Success;
    };
    const auto e = frozenThird();
    check(ok(EvaluateOp{e}) && !ok(EvaluateOp{}) && ok(TransformOp{AlgebraTransform::Factor, e}) &&
              !ok(TransformOp{}),
          "an expression is required");
    check(ok(SolveOp{{{e, e}}, {"x"}}) && !ok(SolveOp{{{e, nullptr}}, {"x"}}) &&
              !ok(SolveOp{{{e, e}}, {}}) && !ok(SolveOp{{}, {"x"}}) &&
              !ok(SolveOp{{{e, e}}, {"x", "x"}}),
          "a system has both sides and different unknowns");
    check(ok(DerivativeOp{e, "x", nullptr}) && ok(DerivativeOp{e, "x", e}),
          "a derivative is a function or a value at a point");
    check(ok(IntegralOp{e, "x", nullptr, nullptr}) && ok(IntegralOp{e, "x", e, e}) &&
              !ok(IntegralOp{e, "x", e, nullptr}) && !ok(IntegralOp{e, "x", nullptr, e}),
          "an integral has both bounds or none");
    SampleOp sample;
    sample.expression = e;
    sample.range = {0, 1, 10};
    check(ok(sample), "a curve needs one range");
    sample.secondVariable = "y";
    check(!ok(sample), "a grid needs two ranges");
    sample.secondRange = {0, 1, 2};
    check(ok(sample), "a grid has two ranges");
    sample.range = {1, 0, 10};
    check(!ok(sample), "a range grows");

    EvaluationRequest request;
    request.operation = EvaluateOp{e};
    for (auto field : {&EvaluationLimits::timeMs, &EvaluationLimits::memoryBytes,
                       &EvaluationLimits::inputBytes}) {
        auto unlimited = request;
        unlimited.context.limits.*field = 0;
        check(validate(unlimited) == MathStatus::InvalidInput, "zero is not 'no limit'");
    }
    VariableSnapshot snapshot;
    VariableValue a;
    a.name = 'A';
    a.exactText = "sqrt(2)";
    snapshot.values = {a};
    const auto with = [&](const VariableSnapshot& values) {
        auto copy = request;
        copy.context.variables = std::make_shared<const VariableSnapshot>(values);
        return validate(copy) == MathStatus::Success;
    };
    check(with(snapshot), "a snapshot with one variable");
    snapshot.values = {a, a};
    check(!with(snapshot), "a variable has one value");
    a.scalarIsExact = a.scalar.approximate = true;
    snapshot.values = {a};
    check(!with(snapshot), "a rounded scalar is not exact");
}

// Answers an evaluation with the exact variable A and has no other ability.
class EchoEngine : public IMathEngine {
public:
    const char* name() const override { return "echo"; }
    MathResult evaluate(const EvaluateOp&, const EvaluationContext& context) override {
        return success(Values{{exactAnswer(context.variables->values.at(0).exactText.c_str())}});
    }
    MathResult transform(const TransformOp&, const EvaluationContext&) override {
        MathResult result;
        result.status = MathStatus::Unsupported;
        return result;
    }
};

static EvaluationRequest thirdRequest() {
    auto variables = std::make_shared<VariableSnapshot>();
    VariableValue a;
    a.name = 'A';
    a.exactText = "1/3";
    variables->values.push_back(a);
    EvaluationRequest request;
    request.context.variables = variables;
    request.operation = EvaluateOp{frozenThird()};
    return request;
}

static void ownershipTests() {
    // The screen's tree is laid out, edited and destroyed while the copy is read.
    auto authored = third();
    const std::string before = vpam::dumpTree(authored.get());
    EvaluationRequest request;
    request.operation = EvaluateOp{freeze(*authored).expression};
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
}

// The smallest service that keeps the contract, on one thread.
class QueueService : public IMathService {
public:
    ClientId open() override { return clients_[++lastClient_], lastClient_; }
    void close(ClientId client) override {
        clients_.erase(client);
        for (auto it = queue_.begin(); it != queue_.end();)
            it = it->second.client == client ? queue_.erase(it) : it + 1;
    }
    RequestId submit(EvaluationRequest request) override {
        if (!clients_.count(request.client)) return 0;
        queue_.emplace_back(++lastRequest_, std::move(request));
        return lastRequest_;
    }
    void cancel(RequestId id) override {
        for (auto it = queue_.begin(); it != queue_.end(); ++it) {
            if (it->first != id) continue;
            publish(id, it->second.client, cancelled());
            queue_.erase(it);
            return;
        }
        for (auto& client : clients_)
            for (auto& result : client.second)
                if (result.id == id) {
                    result = cancelled();
                    result.id = id;
                    result.client = client.first;
                }
    }
    bool poll(ClientId client, MathResult& out) override {
        const auto found = clients_.find(client);
        if (found == clients_.end() || found->second.empty()) return false;
        out = std::move(found->second.front());
        found->second.pop_front();
        return true;
    }
    void settle() {
        while (!queue_.empty()) {
            const auto [id, request] = std::move(queue_.front());
            queue_.pop_front();
            MathResult result;
            result.status = validate(request);
            if (result.status == MathStatus::Success)
                result = engine_.evaluate(std::get<EvaluateOp>(request.operation), request.context);
            publish(id, request.client, std::move(result));
        }
    }

private:
    static MathResult cancelled() {
        MathResult result;
        result.status = MathStatus::Cancelled;
        return result;
    }
    void publish(RequestId id, ClientId client, MathResult result) {
        result.id = id;
        result.client = client;
        clients_[client].push_back(std::move(result));
    }
    EchoEngine engine_;
    std::deque<std::pair<RequestId, EvaluationRequest>> queue_;
    std::map<ClientId, std::deque<MathResult>> clients_;
    ClientId lastClient_ = 0;
    RequestId lastRequest_ = 0;
};

int main() {
    freezeTests();
    ownershipTests();
    requestTests();
    resultTests();
    QueueService service;
    servicecontract::run(service, [&] { service.settle(); }, thirdRequest, check);
    std::printf("%d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}
