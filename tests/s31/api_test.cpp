// SPDX-License-Identifier: GPL-3.0-or-later
// The math API contract: what a request owns, what a result may say, and what
// the service guarantees. Host only; built with NUMOS_MATH_AST_TEST_ALLOCATOR.

#include <atomic>
#include <cfloat>
#include <clocale>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <random>
#include <set>
#include <string>
#include <thread>

#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#include "math/api/NumberBounds.h"
#include "math/engines/MathEngines.h"
#include "math/service/MathService.h"
#include "math/tutor/RetainedBytes.h"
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
static thread_local bool strangeError = false;    // something else than bad_alloc
static thread_local long blocks = 0;              // allocated and not released

static void* allocate(std::size_t size) {
    if (allocationsLeft == 0) {
        if (strangeError) throw 1;
        throw std::bad_alloc();
    }
    if (allocationsLeft > 0) --allocationsLeft;
    if (void* p = std::malloc(size ? size : 1)) {
        ++blocks;
        return p;
    }
    throw std::bad_alloc();
}
static void release(void* p) noexcept {
    if (p) --blocks;
    std::free(p);
}
void* operator new(std::size_t size) { return allocate(size); }
void operator delete(void* p) noexcept { release(p); }
void operator delete(void* p, std::size_t) noexcept { release(p); }
namespace vpam {
void* testNodeAllocate(std::size_t size) { return allocate(size); }
void testNodeRelease(void* p) { release(p); }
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
    out.push_back(std::make_unique<NodeSymbol>("and", true, MathClass::REL));
    out.push_back(makeFunction(FuncKind::Ln, number("8")));
    static_cast<NodeFunction*>(out.back().get())->setGeneratedOperatorSpacing(true);
    out.push_back(makeRoot(number("5"), nullptr));
    out.push_back(makeMatrix(1, 3));
    for (uint8_t i = 0; i < 3; ++i)
        static_cast<NodeMatrix*>(out.back().get())->setCell(0, i, number(i ? "1" : "2"));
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

// Every node of a tree, and whether each child points back to its own parent.
static bool collect(const vpam::MathNode& node, std::set<const void*>& nodes) {
    bool linked = nodes.insert(&node).second;
    for (int i = 0; i < node.childCount(); ++i)
        if (const auto* child = node.child(i))
            linked = linked && child->parent() == &node && collect(*child, nodes);
    return linked;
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

// Everything a node says, except its place on the screen. No default: a new type
// of node must be added here.
static bool sameContent(const vpam::MathNode& a, const vpam::MathNode& b) {
    using namespace vpam;
    if (a.type() != b.type() || a.childCount() != b.childCount() || a.mathClass() != b.mathClass())
        return false;
    for (int i = 0; i < a.childCount(); ++i) {
        const auto *one = a.child(i), *other = b.child(i);
        if (!one != !other || (one && !sameContent(*one, *other))) return false;
    }
    const auto same = [&](auto type, auto... get) {
        using Node = std::remove_pointer_t<decltype(type)>;
        const auto &x = static_cast<const Node&>(a), &y = static_cast<const Node&>(b);
        return (((x.*get)() == (y.*get)()) && ...);
    };
    switch (a.type()) {
        case NodeType::Row:
        case NodeType::Empty:
        case NodeType::Fraction:
        case NodeType::Power:
        case NodeType::LogBase:
        case NodeType::DefIntegral:
        case NodeType::Summation:
        case NodeType::Subscript:
        case NodeType::Unevaluated: return true;
        case NodeType::Number: return same((NodeNumber*)0, &NodeNumber::value);
        case NodeType::Operator: return same((NodeOperator*)0, &NodeOperator::op);
        case NodeType::Root: return same((NodeRoot*)0, &NodeRoot::hasDegree);
        case NodeType::Paren: return same((NodeParen*)0, &NodeParen::delimKind);
        case NodeType::Function:
            return same((NodeFunction*)0, &NodeFunction::funcKind,
                        &NodeFunction::generatedOperatorSpacing);
        case NodeType::Constant: return same((NodeConstant*)0, &NodeConstant::constKind);
        case NodeType::Variable: return same((NodeVariable*)0, &NodeVariable::name);
        case NodeType::PeriodicDecimal:
            return same((NodePeriodicDecimal*)0, &NodePeriodicDecimal::intPart,
                        &NodePeriodicDecimal::nonRepeat, &NodePeriodicDecimal::repeat,
                        &NodePeriodicDecimal::isNegative);
        case NodeType::BigOp: return same((NodeBigOp*)0, &NodeBigOp::bigOpKind);
        case NodeType::Symbol: return same((NodeSymbol*)0, &NodeSymbol::name, &NodeSymbol::upright);
        case NodeType::SpecialValue:
            return same((NodeSpecialValue*)0, &NodeSpecialValue::specialKind);
        case NodeType::Collection: return same((NodeCollection*)0, &NodeCollection::collectionKind);
        case NodeType::Equation: return same((NodeEquation*)0, &NodeEquation::equationKind);
        case NodeType::Matrix: return same((NodeMatrix*)0, &NodeMatrix::rows, &NodeMatrix::columns);
        case NodeType::Interval:
            return same((NodeInterval*)0, &NodeInterval::leftClosed, &NodeInterval::rightClosed);
        case NodeType::Piecewise: {
            const auto &x = static_cast<const NodePiecewise&>(a), &y = static_cast<const NodePiecewise&>(b);
            if (x.branchCount() != y.branchCount()) return false;
            for (uint8_t i = 0; i < x.branchCount(); ++i)
                if (x.branch(i).otherwise != y.branch(i).otherwise) return false;
            return true;
        }
        case NodeType::Call: return same((NodeCall*)0, &NodeCall::name);
        case NodeType::Unit: return same((NodeUnit*)0, &NodeUnit::atom);
        case NodeType::QuantityReference:
            return same((NodeQuantityReference*)0, &NodeQuantityReference::atom);
        case NodeType::Measurement: return same((NodeMeasurement*)0, &NodeMeasurement::sourceId);
    }
    return false;
}

static void freezeTests() {
    auto types = everyType();
    unsigned seen = 0;
    bool present = true, equal = true, atomic = true, apart = true;
    for (const auto& node : types) {
        if (!node) { present = false; continue; }
        seen |= 1u << unsigned(node->type());
        vpam::calculateLayoutChecked(*node, vpam::defaultFontMetrics());
        const auto frozen = freeze(*node);
        // The dump has the size of every box, so the copy must draw the same.
        const std::string dump = vpam::dumpTree(node.get());
        auto drawn = vpam::cloneNode(frozen.expression.get());
        if (drawn) vpam::calculateLayoutChecked(*drawn, vpam::defaultFontMetrics());
        if (frozen.error != MathErrorCode::None || vpam::dumpTree(drawn.get()) != dump ||
            !sameContent(*node, *frozen.expression)) {
            equal = false;
            std::printf("  differs: %s\n", dump.c_str());
        }
        std::set<const void*> source, copy;
        apart = apart && collect(*node, source) && !frozen.expression->parent() &&
                collect(*frozen.expression, copy) && copy.size() == source.size();
        for (const void* each : copy) apart = apart && !source.count(each);
        strangeError = true;
        allocationsLeft = 0;
        const auto strange = freeze(*node);
        allocationsLeft = -1;
        strangeError = false;
        apart = apart && !strange.expression && strange.error == MathErrorCode::InternalFailure;
        // Memory may end at every single allocation of the copy.
        for (long limit = 0;; ++limit) {
            allocationsLeft = limit;
            const auto short_ = freeze(*node);
            allocationsLeft = -1;
            if (short_.error == MathErrorCode::None) break;
            atomic = atomic && limit < 1000 && !short_.expression &&
                     short_.error == MathErrorCode::OutOfMemory;
            if (!atomic) break;
        }
    }
    constexpr unsigned count = unsigned(vpam::NodeType::Measurement) + 1;
    check(present && seen == (1u << count) - 1, "the test has every node type");
    check(equal, "a frozen copy of every node type is the same and draws the same");
    check(apart, "a copy shares no node, links to its own parents, and lets no exception out");
    check(atomic, "a copy without enough memory is OutOfMemory and leaves nothing");

    const auto error = [](const vpam::NodePtr& node, EvaluationLimits limits = {}) {
        const auto frozen = freeze(*node, limits);
        return !frozen.expression == (frozen.error != MathErrorCode::None)
                   ? frozen.error : MathErrorCode::InternalFailure;
    };
    check(error(nested(limits::kMaxTreeDepth - 1)) == MathErrorCode::None &&
              error(nested(limits::kMaxTreeDepth)) == MathErrorCode::InputTooLarge,
          "nesting is limited as in the engine");
    check(error(sum(limits::kMaxTreeNodes - 1)) == MathErrorCode::None &&
              error(sum(limits::kMaxTreeNodes)) == MathErrorCode::InputTooLarge,
          "size is limited as in the engine");
    EvaluationLimits small;
    small.inputNodes = 3;
    check(error(sum(3), small) == MathErrorCode::InputTooLarge, "a request can lower a limit");
}

// ── Results ─────────────────────────────────────────────────────────────

static MathExpression frozenThird() { return freeze(*third()).expression; }

static EvaluationRequest ask(Operation operation, AnswerMode mode = AnswerMode::Auto) {
    EvaluationRequest request;
    request.operation = std::move(operation);
    request.context.mode = mode;
    return request;
}

static MathResult success(decltype(MathResult::payload) payload,
                          Completeness completeness = Completeness::Complete,
                          EngineFallbackReason fallback = EngineFallbackReason::None) {
    MathResult result;
    result.status = MathStatus::Success;
    result.completeness = completeness;
    result.payload = std::move(payload);
    result.diagnostics.code = MathErrorCode::None;
    result.diagnostics.treeFallback = fallback;
    return result;
}

static EngineResultNode node(EngineNodeKind kind, const char* text = "",
                             std::vector<EngineResultNode> children = {}) {
    EngineResultNode out;
    out.kind = kind;
    out.text = text;
    out.children = std::move(children);
    return out;
}
static EngineResultNode noTree(EngineFallbackReason reason) {
    auto out = node(EngineNodeKind::Unsupported);
    out.fallbackReason = reason;
    return out;
}
static MathValue integer(const char* text) {
    return {node(EngineNodeKind::Integer, text), nullptr};
}
static Answer exactAnswer(const char* text) {
    Answer answer;
    answer.exact = integer(text);
    if (std::string(text).find_first_not_of("0123456789") != std::string::npos)
        answer.exact->tree = node(EngineNodeKind::Symbol, "s");   // what it is does not matter here
    answer.exactText = text;
    return answer;
}
static Answer textAnswer(const char* text) {
    Answer answer;
    answer.exactText = text;
    return answer;
}

static void statusTests() {
    const auto evaluate = ask(EvaluateOp{frozenThird()});
    const MathResult fresh;
    check(fresh.status == MathStatus::InternalError && consistent(evaluate, fresh),
          "an unfilled result is not a success");
    auto result = success(Values{{exactAnswer("1")}});
    check(consistent(evaluate, result), "one exact value is a whole answer");
    result.status = MathStatus::Cancelled;
    check(!consistent(evaluate, result) && !consistent(evaluate, success({})),
          "only a success has a payload, and always");
    result.payload = {};
    check(consistent(evaluate, result), "Cancelled has no code of its own");
    result.completeness = Completeness::Partial;
    check(consistent(evaluate, result), "completeness has no meaning without Success");
    // No other status may carry anything, whatever the operation.
    bool empty = true;
    for (const auto code : {MathErrorCode::ParseError, MathErrorCode::EngineFailure,
                            MathErrorCode::Timeout, MathErrorCode::InternalFailure}) {
        auto failure = success(Values{{exactAnswer("1")}});
        failure.diagnostics.code = code;
        failure.status = statusOf(code);
        empty = empty && !consistent(evaluate, failure);
        failure.payload = {};
        empty = empty && consistent(evaluate, failure);
    }
    check(empty, "a failure has no payload");
    auto small = evaluate;
    small.context.limits.resultBytes = 1000;
    check(consistent(small, success(Values{{exactAnswer("1")}})) &&
              !consistent(small, success(Values{{exactAnswer(std::string(500, '1').c_str())}})),
          "a result over resultBytes is not published");
    result.status = MathStatus::DomainError;
    check(!consistent(evaluate, result), "a failure has a code");
    result.diagnostics.code = MathErrorCode::DivisionByZero;
    check(consistent(evaluate, result), "a failure with its code");
    result.status = MathStatus::ResourceLimit;
    check(!consistent(evaluate, result), "a code belongs to one status");
    result.diagnostics.code = MathErrorCode::Timeout;
    check(consistent(evaluate, result), "Timeout is a resource limit");
    // Every pair of a status and a code against the table of the header.
    using S = MathStatus;
    using C = MathErrorCode;
    const std::set<std::pair<S, C>> table = {
        {S::Success, C::None}, {S::Unsupported, C::UnsupportedOperation},
        {S::InvalidInput, C::ParseError}, {S::InvalidInput, C::InvalidRequest},
        {S::DomainError, C::DivisionByZero}, {S::DomainError, C::InvalidDomain},
        {S::DomainError, C::QuantityMismatch}, {S::EvaluationFailed, C::ConvergenceFailure},
        {S::EvaluationFailed, C::EngineFailure}, {S::ResourceLimit, C::InputTooLarge},
        {S::ResourceLimit, C::ResultTooLarge}, {S::ResourceLimit, C::OutOfMemory},
        {S::ResourceLimit, C::Timeout}, {S::Cancelled, C::None},
        {S::InternalError, C::InternalFailure}};
    bool same = true;
    for (int status = 0; status <= int(S::InternalError); ++status)
        for (int code = 0; code <= int(C::InternalFailure); ++code) {
            auto pair = S(status) == S::Success ? success(Values{{exactAnswer("1")}}) : MathResult{};
            pair.status = S(status);
            pair.diagnostics.code = C(code);
            same = same && consistent(evaluate, pair) == (table.count({S(status), C(code)}) == 1);
        }
    check(same, "a status goes only with its own codes");
    check(!consistent(ask(SolveOp{{{frozenThird(), frozenThird()}}, {"x"}}),
                      success(Values{{exactAnswer("1")}})),
          "the payload is the one the operation asks for");
}

static void answerTests() {
    const auto ok = [](Answer answer, AnswerMode mode = AnswerMode::Auto,
                       Completeness completeness = Completeness::Complete,
                       EngineFallbackReason fallback = EngineFallbackReason::None) {
        return consistent(ask(EvaluateOp{frozenThird()}, mode),
                          success(Values{{std::move(answer)}}, completeness, fallback));
    };
    auto both = exactAnswer("1");
    both.approximate = integer("1");
    both.approximateText = "1";
    Answer rounded;
    rounded.approximate = both.approximate;
    rounded.approximateText = "1";
    check(ok(both) && ok(both, AnswerMode::Approximate) && !ok(both, AnswerMode::Exact),
          "Exact makes no approximation");
    check(ok(rounded) && ok(rounded, AnswerMode::Approximate) && !ok(rounded, AnswerMode::Exact),
          "a number without an exact form answers Auto and Approximate, not Exact");
    auto decimal = exactAnswer("0.5");
    decimal.exact->tree = node(EngineNodeKind::Decimal, "0.5");
    auto inside = exactAnswer("-0.5");
    inside.exact->tree = node(EngineNodeKind::Neg);
    inside.exact->tree.children = {decimal.exact->tree};
    rounded.approximate = decimal.exact;
    check(!ok(decimal) && !ok(decimal, AnswerMode::Exact) && !ok(inside) && ok(rounded),
          "a double is never an exact form");
    const auto transformed = [&](Answer answer, AnswerMode mode) {
        return consistent(ask(TransformOp{AlgebraTransform::Factor, frozenThird()}, mode),
                          success(Values{{std::move(answer)}}));
    };
    MathResult impossible;
    impossible.status = MathStatus::EvaluationFailed;
    impossible.diagnostics.code = MathErrorCode::EngineFailure;
    check(transformed(exactAnswer("x+1"), AnswerMode::Exact) &&
              !transformed(both, AnswerMode::Exact) && !transformed(rounded, AnswerMode::Exact) &&
              consistent(ask(TransformOp{AlgebraTransform::Factor, frozenThird()},
                             AnswerMode::Exact), impossible),
          "an exact transform is an exact expression or an error");
    check(ok(exactAnswer("x+1"), AnswerMode::Approximate),
          "an answer that is not a number has no approximation");

    const auto reason = EngineFallbackReason::NodeLimit;
    const auto text = Completeness::TextOnly;
    check(ok(textAnswer("f(x)"), AnswerMode::Auto, text, reason), "a text can be the whole answer");
    check(!ok(textAnswer("f(x)")) && !ok(textAnswer("f(x)"), AnswerMode::Auto, text) &&
              !ok(Answer{}, AnswerMode::Auto, text, reason) &&
              !ok(exactAnswer("1"), AnswerMode::Auto, text, reason) &&
              !ok(exactAnswer("1"), AnswerMode::Auto, Completeness::Complete, reason),
          "TextOnly means a text without a tree, with the reason");
    auto mixed = both;
    mixed.exact.reset();
    check(ok(mixed, AnswerMode::Auto, text, reason) && !ok(mixed),
          "an exact text beside an approximate tree is TextOnly");
    // Pol( and Rec( give two values: each is judged, one text does not hide the other.
    const auto pair = [](Answer first, Answer second, AnswerMode mode, Completeness completeness,
                         EngineFallbackReason fallback) {
        return consistent(ask(EvaluateOp{frozenThird()}, mode),
                          success(Values{{std::move(first), std::move(second)}}, completeness, fallback));
    };
    const auto none = EngineFallbackReason::None;
    check(pair(exactAnswer("1"), exactAnswer("2"), AnswerMode::Exact, Completeness::Complete, none) &&
              !pair(exactAnswer("1"), rounded, AnswerMode::Exact, Completeness::Complete, none) &&
              pair(exactAnswer("1"), rounded, AnswerMode::Auto, Completeness::Complete, none),
          "Exact needs an exact form of every value");
    check(pair(both, textAnswer("f(x)"), AnswerMode::Auto, text, reason) &&
              !pair(both, textAnswer("f(x)"), AnswerMode::Auto, Completeness::Complete, reason),
          "one text among two values is TextOnly");
    auto silent = exactAnswer("1");
    silent.exactText.clear();
    check(!ok(silent), "a tree has its text");
    auto broken = exactAnswer("1+?");
    broken.exact->tree.children.resize(1);
    check(!ok(broken), "a tree with an Unsupported node is not given");
    auto deep = exactAnswer("1");
    for (int i = 0; i < limits::kMaxResultDepth; ++i) {
        EngineResultNode parent;
        parent.kind = EngineNodeKind::Neg;
        parent.children.push_back(std::move(deep.exact->tree));
        deep.exact->tree = std::move(parent);
    }
    const bool deepest = ok(deep);
    EngineResultNode parent;
    parent.kind = EngineNodeKind::Neg;
    parent.children.push_back(std::move(deep.exact->tree));
    deep.exact->tree = std::move(parent);
    check(deepest && !ok(deep), "a result tree keeps its depth limit");
}

// Each kind with what belongs to it, and with something wrong.
static void shapeTests() {
    using K = EngineNodeKind;
    const auto ok = [](EngineResultNode tree) {
        Answer answer;
        answer.exact = MathValue{std::move(tree), nullptr};
        answer.exactText = "?";
        return consistent(ask(EvaluateOp{frozenThird()}), success(Values{{std::move(answer)}}));
    };
    const auto one = integer("1").tree;
    const std::vector<EngineResultNode> none, single{one}, two{one, one}, three{one, one, one};
    const auto yes = node(K::Boolean, "true"), more = node(K::Relation, ">", two),
               same = node(K::Equation, "", two), zero = integer("0").tree;
    bool good = ok(one) && ok(node(K::Integer, "-12")) && ok(node(K::Symbol, "x")) &&
                ok(node(K::Function, "rand")) && ok(node(K::Function, "gcd", two)) &&
                ok(node(K::List)) && ok(node(K::Set)) && ok(node(K::Set, "", three)) &&
                ok(node(K::Logic, "not", {yes})) && ok(node(K::Logic, "and", {yes, more, same})) &&
                ok(node(K::Logic, "or", {more, node(K::Logic, "not", {yes})})) &&
                ok(node(K::Rational, "", two)) && ok(node(K::Root, "", {one, integer("12").tree})) &&
                ok(node(K::Piecewise, "", {more, one})) && ok(node(K::Piecewise, "", {same, one, yes, one})) &&
                ok(node(K::Boolean, "true")) && ok(node(K::Boolean, "false")) &&
                ok(node(K::Piecewise, "", {node(K::Relation, ">", two), one, one}));
    for (const char* sign : {"<", "<=", ">", ">=", "!="}) good = good && ok(node(K::Relation, sign, two));
    bool bad = ok(node(K::Integer)) || ok(node(K::Integer, "-")) || ok(node(K::Integer, "1.5")) ||
               ok(node(K::Integer, "true")) || ok(node(K::Integer, "1", single)) || ok(node(K::Symbol)) ||
               ok(node(K::Function, "", two)) || ok(node(K::Relation, "=", two)) ||
               ok(node(K::Relation, ">", three)) || ok(node(K::Logic, "xor", {yes, yes})) ||
               ok(node(K::Logic, "not", {yes, yes})) || ok(node(K::Logic, "and", {yes})) ||
               ok(node(K::Logic, "and", {yes, one})) || ok(node(K::Logic, "not", single)) ||
               ok(node(K::Piecewise, "", {one, one})) || ok(node(K::Piecewise, "", {yes})) ||
               ok(node(K::Piecewise, "", {yes, one, one, one})) || ok(node(K::Rational, "", {one, zero})) ||
               ok(node(K::Root, "", two)) || ok(node(K::Root, "", {one, integer("-3").tree})) ||
               ok(node(K::Root, "", {one, node(K::Symbol, "n")})) ||
               ok(node(K::Boolean, "1")) || ok(node(K::Add)) || ok(node(K::Mul)) || ok(node(K::Piecewise)) ||
               ok(noTree(EngineFallbackReason::None)) || ok(noTree(EngineFallbackReason::NodeLimit));
    for (const K kind : {K::Pi, K::EulerE, K::ImagUnit, K::PlusInfinity, K::MinusInfinity,
                         K::UnsignedInfinity, K::Undefined}) {
        good = good && ok(node(kind));
        bad = bad || ok(node(kind, "", single));
    }
    for (const K kind : {K::Neg, K::Inv, K::Sqrt, K::Unevaluated}) {
        good = good && ok(node(kind, "", single));
        bad = bad || ok(node(kind)) || ok(node(kind, "", two));
    }
    for (const K kind : {K::Pow, K::Equation, K::Assignment, K::Interval,
                         K::Complex}) {
        good = good && ok(node(kind, "", two));
        bad = bad || ok(node(kind, "", single)) || ok(node(kind, "", three));
    }
    auto ray = node(K::Interval, "", {one, node(K::PlusInfinity)});
    ray.leftClosed = true;
    good = good && ok(ray);
    ray.rightClosed = true;
    bad = bad || ok(ray);
    auto stray = one;
    stray.leftClosed = true;
    bad = bad || ok(stray);
    stray = one;
    stray.rows = 1;
    bad = bad || ok(stray);
    bad = bad || ok(node(K::Matrix));
    auto matrix = node(K::Matrix, "", two);
    bad = bad || ok(matrix);
    matrix.rows = 1;
    matrix.columns = 2;
    good = good && ok(matrix);
    const auto number = [](const char* text) {
        Answer answer;
        answer.approximate = MathValue{node(K::Decimal, text), nullptr};
        answer.approximateText = text;
        return consistent(ask(EvaluateOp{frozenThird()}), success(Values{{std::move(answer)}}));
    };
    for (const char* text : {"0", "-0.0", "12", "0.5", "-1.5e-30", "1e+20", "1.79769313486e+308"})
        good = good && number(text);
    for (const char* text : {"", "infinity", "nan", "-", ".", ".5", "1.", "+1", "--1", "1.2.3", "1e",
                             "1e+", "1xyz", "abc1", " 1", "1 ", "0x10", "1e400", "1,5"})
        bad = bad || number(text);
    for (const char* text : {"-", "", "+1", "1-", "--1", "1 ", "-0", "00", "-012", "01"}) bad = bad || ok(node(K::Integer, text));
    const auto whole = node(K::Complex, "", two), part = node(K::ImagUnit);
    good = good && ok(node(K::Rational, "", {one, whole})) && ok(node(K::Rational, "", {part, one})) &&
           ok(node(K::Rational, "", {node(K::Neg, "", {part}), one})) && ok(node(K::Function, "log10", two));
    bad = bad || ok(node(K::Rational, "", {node(K::Symbol, "x"), one})) ||
          ok(node(K::Rational, "", {one, node(K::Add, "", two)})) ||
          ok(node(K::Rational, "", {one, node(K::Neg, "", {one})})) || ok(node(K::Function, "@", two)) ||
          ok(node(K::Function, "2x", two)) || ok(node(K::Function, "a b", two));
    check(good, "every kind is accepted with its own text and children");
    check(!bad, "a kind with a wrong text or number of children is a damaged tree");
}

static void rootTests() {
    const auto e = frozenThird();
    const auto ok = [&](const RootSet& set, Completeness completeness = Completeness::Complete,
                        EngineFallbackReason fallback = EngineFallbackReason::None,
                        AnswerMode mode = AnswerMode::Auto) {
        return consistent(ask(SolveOp{{{e, e}}, {"x"}}, mode), success(set, completeness, fallback));
    };
    const auto reason = EngineFallbackReason::NodeLimit;
    RootSet roots;
    roots.kind = SolutionSetKind::Solutions;
    check(!ok(roots) && ok(roots, Completeness::Partial),
          "nothing found and nothing proved is Partial");
    StructuredSolution root;
    root.variable = "x";
    root.exactText = "2";
    root.exactValue = integer("2").tree;
    roots.groups = {{{root}}};
    check(ok(roots) && !ok(roots, Completeness::Conditional), "Conditional needs a restriction");
    auto textRoot = roots;
    textRoot.groups[0].values[0].exactValue = noTree(reason);
    check(ok(textRoot, Completeness::Partial, reason) && ok(textRoot, Completeness::Complete, reason) &&
              !ok(textRoot) && !ok(textRoot, Completeness::TextOnly, reason),
          "one root without a tree is not TextOnly and can be in a Partial set");
    check(!ok(textRoot, Completeness::Partial, EngineFallbackReason::DepthLimit),
          "treeFallback repeats the reason of the first root without a tree");
    {
        auto bad = textRoot;
        auto& value = bad.groups[0].values[0].exactValue;
        value.fallbackReason = EngineFallbackReason::None;
        const bool silent = !ok(bad, Completeness::Partial, reason) && !ok(bad, Completeness::Partial);
        value = noTree(reason);
        value.text = "2";
        const bool twice = !ok(bad, Completeness::Partial, reason);
        value = noTree(reason);
        value.children.push_back(integer("2").tree);
        check(silent && twice && !ok(bad, Completeness::Partial, reason),
              "no tree means a reason, no own text and no children");
        value = integer("2").tree;
        value.fallbackReason = reason;
        check(!ok(bad, Completeness::Partial, reason) && !ok(bad, Completeness::Partial),
              "a tree has no reason");
    }
    textRoot.groups[0].values[0].exactText.clear();
    check(!ok(textRoot, Completeness::Partial, reason), "a root without a tree has a text");
    {
        auto sized = roots;
        sized.groups[0].values[0].exactValue = noTree(reason);
        const bool clean = ok(sized, Completeness::Partial, reason);
        sized.groups[0].values[0].exactValue.rows = 1;
        check(clean && !ok(sized, Completeness::Partial, reason), "no tree has no size either");
    }
    auto unclassified = roots;
    unclassified.kind = SolutionSetKind::Unsupported;
    check(!ok(unclassified) && !ok(unclassified, Completeness::Partial) &&
              !ok(unclassified, Completeness::TextOnly, reason),
          "a set with roots has a kind");
    auto numeric = roots;
    numeric.groups[0].values[0].hasApproximateReal = true;
    numeric.groups[0].values[0].approximateReal = 2.0;
    check(!ok(numeric), "a real approximation has its text");
    numeric.groups[0].values[0].approximateText = "2.0";
    numeric.groups[0].values[0].approximateReal = std::nan("");
    check(!ok(numeric), "a real approximation is finite");
    numeric.groups[0].values[0].hasApproximateReal = false;
    check(ok(numeric), "approximateReal means nothing without hasApproximateReal");
    numeric.groups[0].values[0].hasApproximateReal = true;
    numeric.groups[0].values[0].approximateReal = 2.0;
    auto quiet = roots;
    quiet.groups[0].values[0].approximateText = "2.5";
    check(ok(numeric) && !ok(numeric, Completeness::Complete, EngineFallbackReason::None,
                             AnswerMode::Exact) &&
              !ok(quiet, Completeness::Complete, EngineFallbackReason::None, AnswerMode::Exact),
          "Exact makes no approximate roots");
    auto number = numeric;
    number.groups[0].values[0].exactText.clear();
    number.groups[0].values[0].exactValue = noTree(EngineFallbackReason::None);
    number.groups[0].values[0].approximateText = "2.5";
    check(ok(number) && !ok(number, Completeness::Complete, reason) &&
              !ok(number, Completeness::Complete, EngineFallbackReason::None, AnswerMode::Exact),
          "a root can be only a number, but not in Exact");
    {
        auto complex = number;
        complex.groups[0].values[0].hasApproximateReal = false;
        complex.groups[0].values[0].approximateText = "0.5+1.2*i";
        auto request = ask(SolveOp{{{e, e}}, {"x"}});
        const auto real = consistent(request, success(complex));
        request.context.domain = SolveDomainPolicy::RealAndComplex;
        check(!real && consistent(request, success(complex)),
              "a complex root can be only a number when complex roots were asked for");
        complex.groups[0].values[0].exactValue = noTree(reason);
        check(!consistent(request, success(complex, Completeness::Complete, reason)),
              "a root found only as a number has no fallback");
        complex.groups[0].values[0].exactValue = node(EngineNodeKind::Decimal, "2.5");
        check(!consistent(request, success(complex)), "a number is not an exact value");
    }
    number.groups[0].values[0].approximateText.clear();
    check(!ok(number), "a root that is only a number has its text");
    auto wide = roots;
    wide.groups[0].values.push_back(root);
    check(!ok(wide), "a group has one value for each unknown");
    auto other = roots;
    other.groups[0].values[0].variable = "y";
    check(!ok(other), "a group follows the order of the unknowns");
    roots.restrictions.resize(1);
    roots.restrictions[0].expression = integer("1").tree;
    roots.restrictions[0].exactText = "1";
    check(!ok(roots) && ok(roots, Completeness::Conditional) && ok(roots, Completeness::Partial),
          "a restriction is never silent");
    roots.kind = SolutionSetKind::NoSolution;
    check(!ok(roots, Completeness::Conditional), "NoSolution has no roots");
    RootSet families;
    families.kind = SolutionSetKind::Periodic;
    check(!ok(families), "Periodic needs a family");
    families.families.resize(1);
    auto& family = families.families[0];
    family.variable = family.lhs = "x";
    family.degrees = true;   // as the request
    family.binderScope = 5;
    family.offset = family.period = "2";
    family.offsetValue = family.periodValue = integer("2").tree;
    check(ok(families), "a family is a whole answer");
    {
        const auto broken = [&](auto change) {
            auto copy = families;
            change(copy.families[0]);
            return !ok(copy);
        };
        using Family = StructuredPeriodicFamily;
        check(broken([](Family& f) { f.variable = "y"; }) && broken([](Family& f) { f.lhs.clear(); }) &&
                  broken([](Family& f) { f.degrees = false; }) &&
                  broken([](Family& f) { f.domain = IntegerDomain(9); }) &&
                  broken([](Family& f) { f.period = "0"; f.periodValue = integer("0").tree; }) &&
                  broken([](Family& f) {
                      f.period = "-2";
                      f.periodValue = node(EngineNodeKind::Neg, "", {integer("2").tree});
                  }) &&
                  broken([](Family& f) {
                      f.period = "-2/3";
                      f.periodValue = node(EngineNodeKind::Rational, "",
                                           {integer("-2").tree, integer("3").tree});
                  }) &&
                  broken([](Family& f) { f.binderScope = 0; }) &&
                  broken([](Family& f) { f.offsetValue = node(EngineNodeKind::Decimal, "0.5"); }),
              "a family belongs to the unknown and the unit of the request");
        const auto offset = [&](EngineResultNode tree) {
            return !broken([&](Family& f) { f.offsetValue = std::move(tree); });
        };
        using K = EngineNodeKind;
        const auto pi = node(K::Pi), two_ = integer("2").tree;
        check(offset(node(K::Mul, "", {pi, node(K::Inv, "", {two_})})) &&
                  offset(node(K::Function, "atan", {node(K::Sqrt, "", {two_})})) &&
                  !offset(node(K::Symbol, "a")) &&
                  !offset(node(K::Add, "", {node(K::Symbol, "a"), pi})) &&
                  !offset(node(K::Function, "atan", {node(K::Symbol, "k")})) &&
                  !offset(node(K::ImagUnit)) && !offset(node(K::PlusInfinity)) &&
                  !offset(node(K::List, "", {two_})),
              "offset and period are closed real numbers");
        const auto period = [&](EngineResultNode tree) {
            return !broken([&](Family& f) { f.periodValue = std::move(tree); });
        };
        const auto whole = [](const char* text) { return integer(text).tree; };
        const auto ratio = [&](const char* up, const char* down) {
            return node(K::Rational, "", {whole(up), whole(down)});
        };
        const auto minus = [&](EngineResultNode tree) { return node(K::Neg, "", {std::move(tree)}); };
        const auto times = [&](EngineResultNode a, EngineResultNode b) {
            return node(K::Mul, "", {std::move(a), std::move(b)});
        };
        const auto inverse = [&](EngineResultNode tree) { return node(K::Inv, "", {std::move(tree)}); };
        const auto root = node(K::Sqrt, "", {two_});
        check(period(ratio("2", "3")) && period(ratio("-2", "-3")) && !period(ratio("2", "-3")) &&
                  !period(ratio("-2", "3")) && !period(ratio("0", "-3")) &&
                  !period(node(K::Rational, "", {two_, minus(two_)})),
              "the sign of a fraction is that of both its parts");
        check(period(times(two_, pi)) && !period(times(whole("-2"), pi)) && !period(times(whole("0"), pi)) &&
                  !period(minus(times(two_, pi))) && period(minus(times(whole("-2"), pi))) &&
                  !period(times(pi, inverse(whole("-2")))) && !period(minus(times(root, pi))) &&
                  period(times(ratio("2", "3"), pi)) && !period(times(ratio("2", "-3"), pi)),
              "the sign of a product");
        const auto difference = node(K::Add, "", {whole("1"), minus(pi)});
        check(period(minus(difference)) && period(times(difference, whole("-2"))),
              "a sign that is not seen at once is left to the engine");
        auto two = families;
        two.families.push_back(two.families[0]);
        const bool same = ok(two);
        two.families[1].binderScope = 7;
        check(same && !ok(two), "the families of one answer have one integer");
    }
    {
        auto shown = roots;
        shown.kind = SolutionSetKind::Solutions;
        shown.exactText = "list[2]";
        shown.bindings.push_back({"A", "1/3"});
        RootSet text;
        text.exactText = "solve(...)";
        text.bindings = shown.bindings;
        check(ok(shown, Completeness::Partial) && ok(text, Completeness::TextOnly, reason),
              "the text of the set and the variables go with every kind");
    }
    RootSet unknown;
    unknown.exactText = "solve(...)";
    // Every kind with every completeness, with and without members and conditions.
    using K = SolutionSetKind;
    using C = Completeness;
    bool table = true;
    int allowed = 0;
    for (int kind = 0; kind <= int(K::Periodic); ++kind)
        for (int whole = 0; whole <= int(C::TextOnly); ++whole)
            for (int has = 0; has < 8; ++has) {
                const bool groups = has & 1, periodic = has & 2, conditions = has & 4;
                const auto k = K(kind);
                const auto c = C(whole);
                RootSet set;
                set.kind = k;
                set.exactText = "x = 2";
                if (groups) set.groups = {{{root}}};
                if (periodic) set.families = families.families;
                if (conditions) set.restrictions = roots.restrictions;
                bool expected = false;
                if (k == K::Unsupported) expected = c == C::TextOnly && !has;
                else if (c == C::Complete || c == C::Conditional || c == C::Partial) {
                    const bool members =
                        k == K::Solutions ? !periodic && (groups || c == C::Partial)
                        : k == K::Periodic ? periodic && !groups
                                           : !groups && !periodic && c != C::Partial;
                    expected = members && (c == C::Partial || conditions == (c == C::Conditional));
                }
                allowed += expected;
                table = table && expected == ok(set, c, c == C::TextOnly ? reason
                                                                       : EngineFallbackReason::None);
            }
    check(table && allowed == 15, "a kind goes only with its own completeness and members");
    check(!ok(unknown) && ok(unknown, Completeness::TextOnly, reason) &&
              !ok(unknown, Completeness::Partial, reason),
          "a set that is only a text is TextOnly and not Partial");
}

static void sampleTests() {
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();
    SampleOp op;
    op.expression = frozenThird();
    op.range = {0, 1, 3};
    auto request = ask(op);
    const auto curve = [&](std::vector<double> x, std::vector<double> y,
                           std::vector<uint32_t> breaks = {}) {
        return consistent(request, success(Samples{std::move(x), std::move(y), std::move(breaks)}));
    };
    check(curve({0, .5, 1}, {5, nan, 7}, {1, 2}), "NaN and breaks are allowed in a curve");
    check(curve({0, .5, 1}, {5, nan, 7}), "NaN needs no break beside it");
    check(!curve({0, .5, 1}, {5, 6}) && !curve({}, {}), "x and y have the same size");
    check(!curve({0, .5, .5, 1}, {5, 6, 7, 8}) && !curve({0, nan, 1}, {5, 6, 7}) &&
              !curve({0, .5, 1}, {5, inf, 6}),
          "x grows and y is a number or NaN");
    check(!curve({0, .5, 1}, {5, 6, 7}, {0}) && !curve({0, .5, 1}, {5, 6, 7}, {3}) &&
              !curve({0, .5, 1}, {5, 6, 7}, {2, 1}) && !curve({0, .5, 1}, {5, 6, 7}, {1, 1}),
          "a break is between two points and listed once");
    const auto partial = [&](std::vector<double> x) {
        std::vector<double> y(x.size());
        return consistent(request, success(Samples{std::move(x), std::move(y), {}},
                                           Completeness::Partial));
    };
    check(!curve({0, 1}, {5, 6}) && !curve({0, .4, 1}, {5, 6, 7}) && !curve({0, .5}, {5, 6}) &&
              !curve({0, .5, 2}, {5, 6, 7}),
          "a Complete curve has exactly the points that were asked for");
    check(partial({0, 1}) && partial({.5}) && partial({}) && !partial({.4}) && !partial({1.5}),
          "a Partial curve has some of them and no others");
    std::get<SampleOp>(request.operation).tolerance = .1;
    check(curve({0, .25, .5, 1}, {5, 6, 7, 8}) && !curve({0, .25, 1}, {5, 6, 7}) &&
              !curve({0, .5, 1, 2}, {5, 6, 7, 8}) && partial({0, .25}),
          "a tolerance adds points between them");
    request.context.limits.samplePoints = 3;
    check(curve({0, .5, 1}, {5, 6, 7}) && !curve({0, .25, .5, 1}, {5, 6, 7, 8}),
          "extra points of a tolerance stay under the limit");

    // Every choice of points on a small grid with extra places between, against a
    // direct search for each wanted point.
    request.context.limits.samplePoints = 100;
    bool same = true;
    int whole = 0, some = 0;
    for (const double tolerance : {0.0, .1}) {
        std::get<SampleOp>(request.operation).tolerance = tolerance;
        for (unsigned mask = 0; mask < 512; ++mask) {   // 0, 1/8 .. 1; the grid is 0, 1/2, 1
            std::vector<double> x;
            for (int i = 0; i < 9; ++i)
                if (mask >> i & 1) x.push_back(i / 8.0);
            const auto has = [&](double value) { return std::count(x.begin(), x.end(), value) == 1; };
            const bool all = has(0) && has(.5) && has(1);
            const bool others = std::any_of(x.begin(), x.end(), [](double v) {
                return v != 0 && v != .5 && v != 1;
            });
            const bool allowed = tolerance > 0 || !others;
            same = same && partial(x) == allowed &&
                   curve(x, std::vector<double>(x.size())) == (allowed && all);
            whole += allowed && all;
            some += allowed;
        }
    }
    check(same && whole == 65 && some == 520, "Complete has every wanted point, in any selection");

    SampleGrid grid{2, 3, 0, 1, 0, 1, {1, 2, 3, 4, 5, nan}};
    check(!consistent(ask(op), success(grid)), "a grid does not answer a curve");
    op.secondVariable = "y";
    op.secondRange = {0, 1, 2};
    check(consistent(ask(op), success(grid)) &&
              !consistent(ask(op), success(grid, Completeness::Partial)),
          "a grid is whole");
    auto shorter = grid;
    shorter.values.pop_back();
    auto turned = grid;
    std::swap(turned.rows, turned.columns);
    auto thin = op;
    thin.secondRange.points = 1;
    auto line = grid;
    line.rows = 1;
    line.values.resize(3);
    check(!consistent(ask(thin), success(line)), "one row is not a grid, even if asked");
    check(!consistent(ask(op), success(shorter)) && !consistent(ask(op), success(turned)),
          "a grid has rows * columns values, as asked");
}

// ── Requests ────────────────────────────────────────────────────────────

static void requestTests() {
    const auto ok = [](Operation operation) {
        return validate(ask(std::move(operation))) == MathErrorCode::None;
    };
    const auto e = frozenThird();
    check(ok(EvaluateOp{e}) && !ok(EvaluateOp{}) && ok(TransformOp{AlgebraTransform::Factor, e}) &&
              !ok(TransformOp{}),
          "an expression is required");
    check(ok(SolveOp{{{e, e}}, {"x"}}) && !ok(SolveOp{{{e, {}}}, {"x"}}) &&
              !ok(SolveOp{{{e, e}}, {}}) && !ok(SolveOp{{}, {"x"}}) &&
              !ok(SolveOp{{{e, e}}, {"x", "x"}}),
          "a system has both sides and different unknowns");
    check(ok(DerivativeOp{e, "x", {}}) && ok(DerivativeOp{e, "x", e}),
          "a derivative is a function or a value at a point");
    check(ok(IntegralOp{e, "x", {}, {}}) && ok(IntegralOp{e, "x", e, e}) &&
              !ok(IntegralOp{e, "x", e, {}}) && !ok(IntegralOp{e, "x", {}, e}),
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
    // 65535 * 65535 does not fit 32 bits of a signed number.
    sample.range = sample.secondRange = {0, 1, 65535};
    check(validate(ask(sample)) == MathErrorCode::ResultTooLarge, "a huge grid is refused");
    sample.range = {0, 1, 320};
    sample.secondRange = {0, 1, 240};
    check(ok(sample), "a grid of the whole screen fits");
    sample.secondRange.points = 241;
    check(validate(ask(sample)) == MathErrorCode::ResultTooLarge, "one row more does not");
    sample.secondRange.points = 2;
    auto poor = ask(sample);
    poor.context.limits.resultBytes = 2 * 320 * sizeof(double);
    const bool enough = validate(poor) == MathErrorCode::None;
    --poor.context.limits.resultBytes;
    check(enough && validate(poor) == MathErrorCode::ResultTooLarge,
          "points that alone need more than the result may take are refused before");

    poor.context.limits.inputNodes = 1;
    check(validate(poor) == MathErrorCode::InputTooLarge, "the expression comes before the points");

    // Coordinates that rounding would join.
    const auto range = [&](double from, double to, uint16_t points) {
        SampleOp op;
        op.expression = e;
        op.range = {from, to, points};
        return validate(ask(op));
    };
    const double huge = std::numeric_limits<double>::max();
    check(range(1e15, 1e15 + 320, 320) == MathErrorCode::None &&
              range(1e16, 1e16 + 320, 320) == MathErrorCode::InvalidRequest &&
              range(1, std::nextafter(1, 2), 2) == MathErrorCode::None &&
              range(1, std::nextafter(1, 2), 3) == MathErrorCode::InvalidRequest &&
              range(0, 5e-324, 2) == MathErrorCode::None &&
              range(0, 1e-300, 320) == MathErrorCode::None &&
              range(-huge, huge, 320) == MathErrorCode::InvalidRequest,
          "a range has room for different points");
    sample.range = {0, 1, 3};
    sample.secondRange = {1e16, 1e16 + 4, 5};
    check(validate(ask(sample)) == MathErrorCode::InvalidRequest, "also the second range");
    // At the smallest accepted step the usual formulas give different points.
    bool growing = true;
    unsigned tried = 0, refused = 0;
    std::mt19937_64 random(1);
    for (int i = 0; i < 20000; ++i) {
        const double from = std::ldexp(double(int64_t(random())), int(random() % 80) - 70);
        const uint16_t points = uint16_t(2 + random() % 600);
        const double unit = std::nextafter(std::fabs(from), huge) - std::fabs(from);
        // From steps that rounding joins to steps that it cannot.
        const double to = from + unit * (points - 1) * (double(random() % 1000) / 250);
        if (!(from < to)) continue;
        const SampleRange asked{from, to, points};
        bool different = sampleAt(asked, 0) == from && sampleAt(asked, points - 1) == to;
        for (int k = 1; k < points; ++k)
            different = different && sampleAt(asked, uint16_t(k)) > sampleAt(asked, uint16_t(k - 1));
        growing = growing && different == (range(from, to, points) == MathErrorCode::None);
        ++(different ? tried : refused);
    }
    check(growing && tried > 1000 && refused > 1000,
          "a range is accepted exactly when all its coordinates are different");

    EvaluationRequest request;
    request.operation = EvaluateOp{e};
    for (auto field : {&EvaluationLimits::timeMs, &EvaluationLimits::resultBytes, &EvaluationLimits::engineBytes,
                       &EvaluationLimits::inputBytes, &EvaluationLimits::samplePoints}) {
        auto unlimited = request;
        unlimited.context.limits.*field = 0;
        check(validate(unlimited) == MathErrorCode::InvalidRequest, "zero is not 'no limit'");
    }
    auto tight = request;
    tight.context.limits.inputNodes = 2;
    check(validate(tight) == MathErrorCode::InputTooLarge,
          "an expression frozen with other limits is measured again");
    VariableSnapshot snapshot;
    VariableValue a;
    a.name = 'A';
    a.exactText = "sqrt(2)";
    snapshot.values = {a};
    const auto with = [&](const VariableSnapshot& values) {
        auto copy = request;
        copy.context.variables = values;
        return validate(copy) == MathErrorCode::None;
    };
    check(!with(snapshot), "a scalar that nobody filled is not a value");
    a.scalar.approximate = true;
    a.scalar.approxVal = std::sqrt(2.0);
    snapshot.values = {a};
    check(with(snapshot), "a snapshot with one variable");
    snapshot.values = {a, a};
    check(!with(snapshot), "a variable has one value");
    std::string names;
    for (int c = 0; c < 256; ++c) {
        auto named = a;
        named.name = static_cast<char>(c);
        snapshot.values = {named};
        if (with(snapshot)) names += named.name;
    }
    check(names == "#$ABCDEFM", "only A-F, M, Ans and PreAns have a value");
    a.scalarIsExact = true;
    snapshot.values = {a};
    check(!with(snapshot), "a rounded scalar is not exact");
    a.scalar = {};
    a.scalar.inner = 2;
    snapshot.values = {a};
    check(with(snapshot), "an exact scalar");
    a.scalar.den = 0;
    snapshot.values = {a};
    check(!with(snapshot), "an exact scalar has a denominator");
    a.scalar = {};
    a.scalar.ok = false;
    snapshot.values = {a};
    check(!with(snapshot), "an error is not exact");
    a.scalarIsExact = false;
    snapshot.values = {a};
    check(with(snapshot), "a value without a real number");
}

// ── The matrix of the contract audit ────────────────────────────────────
// For each rule what must pass and what must not. The names are those of the audit.

static bool requested(const VariableValue& value) {
    auto request = ask(EvaluateOp{frozenThird()});
    request.context.variables.values = {value};
    return validate(request) == MathErrorCode::None;
}
static VariableValue stored(const char* text) {
    VariableValue out;
    out.name = 'A';
    out.exactText = text;
    return out;
}
static VariableValue exactly(const char* text, int64_t num, int64_t den = 1) {
    auto out = stored(text);
    out.scalar.num = num;
    out.scalar.den = den;
    out.scalarIsExact = true;
    return out;
}
static VariableValue nearly(const char* text, double value) {
    auto out = stored(text);
    out.scalar.approximate = true;
    out.scalar.approxVal = value;
    return out;
}
static VariableValue noScalar(const char* text) {
    auto out = stored(text);
    out.scalar.ok = false;
    return out;
}

static void scalarMatrix() {
    check(requested(exactly("1/3", 1, 3)) && requested(exactly("-1/3", -1, 3)) &&
              requested(exactly("2", 4, 2)) && requested(exactly("0", 0)) &&
              requested(exactly("9223372036854775807", INT64_MAX)) &&
              requested(exactly("-9223372036854775808", INT64_MIN)),
          "API-03: an exact scalar equal to the text");
    check(!requested(exactly("1/3", 1, 2)) && !requested(exactly("1/3", -1, 3)) &&
              !requested(exactly("7", 6)) && !requested(exactly("9223372036854775808", INT64_MAX)) &&
              !requested(exactly("sqrt(2)", 5)),
          "API-03: an exact scalar that is another number");
    auto root = exactly("sqrt(2)", 1);
    root.scalar.inner = 2;
    auto pi = exactly("2*pi", 2);
    pi.scalar.piMul = 1;
    auto third = exactly("1/3", 1, 3);
    third.scalar.piMul = 1;
    auto doubled = exactly("3", 1);
    doubled.scalar.outer = 3;
    auto imaginary = root;
    imaginary.scalar.inner = -2;
    check(requested(root) && requested(pi) && requested(doubled) && !requested(third) &&
              !requested(imaginary),
          "API-03: a fraction has no root and no pi, a scalar no root of a negative number");
    const std::string huge = "1" + std::string(400, '0');
    check(requested(nearly("1/3", 1.0 / 3)) && requested(nearly("sqrt(2)", std::sqrt(2.0))) &&
              requested(nearly("100000000000000000000", 1e20)) && !requested(nearly("1/3", 0.333333)) &&
              !requested(nearly("1/3", -1.0 / 3)) && !requested(nearly("0", 1e-12)) &&
              !requested(nearly("sqrt(2)", INFINITY)) && !requested(nearly("sqrt(2)", NAN)),
          "API-03: a rounded scalar is the nearest double");
    // NB-02: parts that no double can hold
    const auto ten = [](int power) { return "1" + std::string(power, '0'); };
    const auto near = [](const std::string& text, double value) { return requested(nearly(text.c_str(), value)); };
    check(!near(huge, 42.0) && !near("-" + huge, 42.0) && !near(huge + "/3", 42.0) && !near(huge, 0.0) &&
              !near(huge, INFINITY) && !near(huge, DBL_MAX),
          "NB-02: a number too large for a double has no rounded scalar");
    check(near(ten(308) + "/" + ten(310), 0.01) && !near(ten(308) + "/" + ten(310), 0.0) &&
              near("3/" + ten(310), 3e-310) && !near("3/" + ten(310), 0.0) &&
              near("1/" + huge, 0.0) && !near("1/" + huge, 42.0),
          "NB-02: only the denominator is too large");
    check(near(huge + "/" + ten(399), 10.0) && !near(huge + "/" + ten(399), 42.0) &&
              near("-" + huge + "/3" + std::string(400, '0'), -1.0 / 3) && near(ten(1000) + "/" + ten(700), 1e300),
          "NB-02: both parts are too large, the fraction is not");
    const auto none = [](const std::string& text) { return requested(noScalar(text.c_str())); };
    check(!none("1/" + ten(309)) && !none("1/" + huge) && !none(huge + "/" + ten(399)) && none(huge + "/3") &&
              none("-" + huge + "/3") && none(ten(700) + "/" + ten(350)),
          "S1-T06: no scalar is only for a fraction that no double can hold, whatever its parts are");
    check(requested(noScalar("2+3*i")) && requested(noScalar("[1,2]")) &&
              requested(noScalar(huge.c_str())) && !requested(noScalar("1/3")) && !requested(noScalar("7")),
          "API-03: a real number that a double can hold has a scalar");
    // A text that is only a number has one spelling, or the text and the scalar are two values.
    for (const char* text : {"1/0", "-1/0", "0/0", "007", "+5", "1/-2", "1/+2", "--5", "1/02", "1e5", "1E+20",
                             "1e+5", ".5", "5.", "-.5", "00.5", "1/2/3", "1.5/2", "1//2", "1/", "/2", "1.2.3",
                             "1e+20/3", "-007", "+0.5", "1e+"})
        check(!requested(nearly(text, 0.5)) && !requested(nearly(text, 0.0)) && !requested(nearly(text, 5.0)) &&
                  !requested(noScalar(text)) && !requested(exactly(text, 0)),
              (std::string("S1-NUMBERS: not a number of the contract: ") + text).c_str());
    // What VariableStore::textOf() and an engine write for a double
    check(requested(nearly("0.5", 0.5)) && requested(nearly("-0", -0.0)) && requested(nearly("-0.0", -0.0)) &&
              requested(nearly("1.0", 1.0)) && requested(nearly("1e+20", 1e20)) &&
              requested(nearly("1.0000000000000001e-05", 1.0000000000000001e-05)) &&
              requested(nearly("-1.7976931348623157e+308", -DBL_MAX)) && requested(nearly("4.9406564584124654e-324", 5e-324)),
          "S1-NUMBERS: a rounded number is written as C prints it");
    // Expressions, for which the maker of the snapshot answers
    check(requested(nearly("1-2", -1.0)) && requested(nearly("((1)/(2))*pi^(1)", 1.5707963267948966)) &&
              requested(nearly("2*3", 6.0)) && requested(nearly("exp(1)", 2.718281828459045)) &&
              requested(noScalar("inf")) && requested(noScalar("hello(")) && requested(noScalar("5*x")),
          "S1-NUMBERS: any other text is not looked at");
    auto both = nearly("1/3", 1.0 / 3);
    both.scalarIsExact = true;
    auto neither = exactly("1/3", 1, 3);
    neither.scalarIsExact = false;
    check(!requested(both) && !requested(neither), "API-03: the flags agree");
}

static void familyMatrix() {
    using K = EngineNodeKind;
    const auto e = frozenThird();
    const auto whole = [](const char* text) { return integer(text).tree; };
    RootSet set;
    set.kind = SolutionSetKind::Periodic;
    set.families.resize(2);
    for (auto& family : set.families) {
        family.variable = family.lhs = "x";
        family.degrees = true;
        family.binderScope = 5;
        family.offset = family.period = "2";
        family.offsetValue = family.periodValue = whole("2");
    }
    const auto ok = [&](const RootSet& set) {
        return consistent(ask(SolveOp{{{e, e}}, {"x"}}), success(set));
    };
    auto other = set;
    other.families[1].binderId = 2;
    auto moved = set;
    for (auto& family : moved.families) family.binderId = 9;
    check(ok(set) && ok(moved) && !ok(other), "API-01: the families of one answer have one k");

    auto foreign = set;
    foreign.families[1].lhs = "y";
    check(!ok(foreign), "the left side of a family is its variable");

    const auto period = [&](EngineResultNode tree) {
        auto copy = set;
        copy.families[0].periodValue = std::move(tree);
        return ok(copy);
    };
    const auto minus = [&](EngineResultNode tree) { return node(K::Neg, "", {std::move(tree)}); };
    const auto pi = node(K::Pi);
    const auto sum = [&](EngineResultNode a, EngineResultNode b) {
        return node(K::Add, "", {std::move(a), std::move(b)});
    };
    const auto power = [&](EngineResultNode a, EngineResultNode b) {
        return node(K::Pow, "", {std::move(a), std::move(b)});
    };
    check(period(sum(whole("2"), pi)) && period(sum(whole("0"), pi)) &&
              !period(minus(sum(whole("2"), pi))) && !period(sum(whole("-2"), minus(pi))) &&
              !period(sum(whole("0"), whole("0"))),
          "API-04: the sign of a sum whose parts agree");
    const auto call = [&](const char* name, EngineResultNode inside) {
        return node(K::Function, name, {std::move(inside)});
    };
    const auto less = [&](EngineResultNode a, EngineResultNode b) { return sum(std::move(a), minus(std::move(b))); };
    const auto root = [&](const char* text) { return node(K::Sqrt, "", {whole(text)}); };
    check(period(less(whole("7"), pi)) && !period(less(pi, whole("7"))) &&
              period(minus(less(whole("1"), pi))) && !period(less(whole("1"), whole("2"))) &&
              period(less(whole("2"), whole("1"))) && period(less(root("3"), whole("1"))) &&
              !period(less(root("3"), whole("2"))) &&
              !period(node(K::Inv, "", {less(whole("1"), root("2"))})) &&
              period(node(K::Mul, "", {whole("2"), pi, node(K::Inv, "", {less(root("3"), root("2"))})})),
          "a sum with both signs is positive when its size shows it");
    check(!period(less(whole("1"), whole("1"))) && !period(less(root("2"), root("2"))) &&
              !period(less(whole("100000000000000000001"), whole("100000000000000000000"))) &&
              !period(less(whole(("1" + std::string(400, '0')).c_str()), whole("1"))),
          "what cannot be told from zero is not proved positive");
    check(period(call("ln", whole("2"))) && !period(call("ln", node(K::Inv, "", {whole("2")}))) &&
              !period(call("ln", whole("1"))) && !period(call("ln", whole("-2"))) &&
              period(call("sin", whole("1"))) && !period(call("sin", whole("4"))) &&
              period(call("cos", whole("1"))) && !period(call("cos", whole("2"))) &&
              period(call("atan", whole("2"))) && !period(call("atan", whole("-2"))) &&
              period(call("acos", node(K::Rational, "", {whole("1"), whole("3")}))) &&
              !period(call("asin", whole("2"))) && period(call("abs", whole("-3"))) &&
              period(call("exp", whole("-3"))) && !period(call("f", whole("3"))),
          "a function is positive when its size shows it, an unknown one never");
    auto written = set;
    written.families[0].periodValue = noTree(EngineFallbackReason::NodeLimit);
    check(!consistent(ask(SolveOp{{{e, e}}, {"x"}}),
                      success(written, Completeness::Complete, EngineFallbackReason::NodeLimit)),
          "a period without a tree is not proved positive");
    check(period(power(pi, whole("-2"))) && !period(minus(power(pi, whole("2")))) &&
              period(power(whole("-2"), whole("2"))) && !period(power(whole("-2"), whole("-3"))) &&
              period(node(K::Root, "", {whole("2"), whole("3")})) &&
              !period(minus(node(K::Root, "", {whole("2"), whole("3")}))) &&
              !period(node(K::Sqrt, "", {whole("0")})),
          "API-04: the sign of a power and of a root");
    const auto notReal = call("ln", whole("-1"));
    const auto over = [&](const char* text) { return node(K::Inv, "", {whole(text)}); };
    check(!period(power(whole("2"), notReal)) && !period(sum(whole("1"), over("0"))) &&
              !period(sum(whole("1"), node(K::Mul, "", {whole("0"), notReal}))) &&
              !period(node(K::Root, "", {whole("2"), notReal})) &&
              !period(node(K::Root, "", {whole("2"), whole("0")})) &&
              period(power(whole("2"), less(root("2"), root("2")))),
          "what is not proved to be a real number has no sign");
    // The shape is checked before the sign, at any depth.
    const auto inSum = [&](EngineResultNode bad) {
        return sum(whole("9"), node(K::Mul, "", {whole("2"), sum(whole("1"), std::move(bad))}));
    };
    check(period(inSum(pi)) && !period(inSum(node(K::Rational, "", {whole("1")}))) &&
              !period(inSum(node(K::Root, "", {whole("2")}))) &&
              !period(inSum(node(K::Pow))) && !period(inSum(node(K::Integer, "abc"))) &&
              !period(inSum(node(K::Integer))) && !period(inSum(node(K::Neg))),
          "a period with a broken node inside is refused");
}

// The bounds of NumberBounds.h against the long double functions of this computer. A
// long double of 64 bits shows an error 2000 times smaller than the bounds are wide.
static void numberBounds() {
    using numos::api::realBounds;
    using K = EngineNodeKind;
    const long double slack = 8 * LDBL_EPSILON;
    const auto fraction = [](long long a, long long b) {
        return node(K::Rational, "", {integer(std::to_string(a).c_str()).tree,
                                      integer(std::to_string(b).c_str()).tree});
    };
    struct Function {
        const char* name;
        long double (*exact)(long double);
        long double low, high;   // where it is asked
    };
    const Function functions[] = {
        {"ln", std::log, 0, 1e18L},      {"log10", std::log10, 0, 1e18L},
        {"exp", std::exp, -690, 690},    {"atan", std::atan, -1e18L, 1e18L},
        {"asin", std::asin, -1, 1},      {"acos", std::acos, -1, 1},
        {"sin", std::sin, -1e6L, 1e6L},  {"cos", std::cos, -1e6L, 1e6L}};
    std::mt19937_64 random(20261224);
    std::vector<std::pair<long long, long long>> inputs;
    // Around 0, 1, -1, the ends of the steps inside, and the zeros of sin, cos and ln.
    const long double places[] = {0, 0.36L, 0.45L, 0.7L, 1, 1.4L, 2, 10, 600,
                                  3.14159265358979323846L / 4, 3.14159265358979323846L / 2,
                                  3.14159265358979323846L, 100 * 3.14159265358979323846L};
    for (const auto place : places)
        for (const long long down : {1000LL, 1000000LL, 1000000000LL, 1000000000000LL})
            for (long long step = -3; step <= 3; ++step)
                for (const int sign : {1, -1})
                    inputs.push_back({sign * (std::llround(place * down) + step), down});
    for (int i = 0; i < 6000; ++i) {
        const long long down = 1 + static_cast<long long>(random() % 1000000);
        const long long size = i % 3 == 0 ? down : i % 3 == 1 ? 600 * down : 1000000000000LL;
        inputs.push_back({static_cast<long long>(random() % (2 * size)) - size, down});
    }
    for (const auto& f : functions) {
        size_t asked = 0, unknown = 0, wrong = 0, wide = 0, sign = 0;
        for (const auto& [top, down] : inputs) {
            const long double x = static_cast<long double>(top) / down;
            if (x <= f.low || x >= f.high) continue;
            ++asked;
            const auto got = realBounds(node(K::Function, f.name, {fraction(top, down)}));
            if (!got) {
                ++unknown;
                continue;
            }
            const long double value = f.exact(x);
            // x itself is rounded, and that moves the value too.
            const long double moved = std::fabs(f.exact(x * (1 + slack)) - f.exact(x * (1 - slack)));
            const long double error = moved + slack * std::fabs(value);
            wrong += got->low > value + error || got->high < value - error || got->low > got->high;
            wide += got->high - got->low >
                    64 * (DBL_EPSILON / LDBL_EPSILON) * error + 1e-300L;
            sign += (got->low > 0 && value < -error) || (got->high < 0 && value > error);
        }
        const std::string what = std::string("the bounds of ") + f.name + ": " +
                                 std::to_string(asked) + " asked, " + std::to_string(unknown) +
                                 " unknown, " + std::to_string(wrong) + " wrong, " +
                                 std::to_string(wide) + " wide";
        check(asked > 1000 && !wrong && !sign && !wide && unknown * 100 <= asked, what.c_str());
    }
    const auto call = [](const char* name, EngineResultNode inside) {
        return realBounds(node(K::Function, name, {std::move(inside)}));
    };
    const auto whole = [](const char* text) { return integer(text).tree; };
    check(!call("ln", whole("0")) && !call("ln", whole("-1")) && !call("asin", fraction(3, 2)) &&
              !call("acos", fraction(-3, 2)) && !call("exp", whole("701")) &&
              !call("sin", whole("10000000000")) && !call("tan", whole("1")) &&
              !realBounds(node(K::Inv, "", {whole("0")})) &&
              !realBounds(node(K::Sqrt, "", {whole("-2")})),
          "no bounds outside of the domain");
    // Trees that consistent() refuses before it asks for a sign.
    std::vector<EngineResultNode> broken;
    for (const char* text : {"", "-", "abc", "1.5", "--1", "1 ", "007", "-0", "+1"})
        broken.push_back(node(K::Integer, text, {}));
    for (const auto kind : {K::Rational, K::Pow, K::Root})
        for (const size_t count : {0, 1, 3})
            broken.push_back(node(kind, "", std::vector<EngineResultNode>(count, whole("2"))));
    for (const auto kind : {K::Neg, K::Inv, K::Sqrt, K::Function})
        for (const size_t count : {0, 2})
            broken.push_back(node(kind, kind == K::Function ? "ln" : "",
                                  std::vector<EngineResultNode>(count, whole("2"))));
    broken.push_back(node(K::Add));
    broken.push_back(node(K::Mul));
    for (const auto kind : {K::Symbol, K::List, K::Decimal, K::Unsupported, K::Complex})
        broken.push_back(node(kind, "", {whole("2")}));
    // Good nodes with something that does not belong to their kind.
    const auto spoiled = [&](EngineResultNode good) {
        check(bool(realBounds(good)), "bounds of a good node");
        const auto with = [&](auto change) {
            broken.push_back(good);
            change(broken.back());
        };
        with([](EngineResultNode& n) { n.rows = 1; });
        with([](EngineResultNode& n) { n.columns = 1; });
        with([](EngineResultNode& n) { n.leftClosed = true; });
        with([](EngineResultNode& n) { n.rightClosed = true; });
        with([](EngineResultNode& n) { n.fallbackReason = EngineFallbackReason::NodeLimit; });
        if (good.kind != K::Integer && good.kind != K::Function)
            with([](EngineResultNode& n) { n.text = "2"; });
        if (good.kind != K::Add && good.kind != K::Mul)
            with([&](EngineResultNode& n) { n.children.push_back(whole("2")); });
        // The same inside of a good sum.
        for (size_t i = broken.size(); i-- > 0 && broken[i].kind == good.kind && good.kind != K::Add;)
            broken[i] = node(K::Add, "", {whole("1"), broken[i]});
    };
    const auto two = [&](K kind, const char* text = "") { return node(kind, text, {whole("2"), whole("3")}); };
    spoiled(whole("5"));
    spoiled(node(K::Pi));
    spoiled(node(K::EulerE));
    for (const auto kind : {K::Rational, K::Pow, K::Root, K::Add, K::Mul}) spoiled(two(kind));
    for (const auto kind : {K::Neg, K::Inv, K::Sqrt}) spoiled(node(kind, "", {whole("2")}));
    spoiled(node(K::Function, "ln", {whole("2")}));
    broken.push_back(node(K::Rational, "", {node(K::Pi), whole("2")}));
    broken.push_back(node(K::Rational, "", {whole("2"), whole("0")}));
    for (const char* degree : {"1", "0", "-2"})
        broken.push_back(node(K::Root, "", {whole("2"), whole(degree)}));
    broken.push_back(node(K::Root, "", {whole("2"), node(K::Pi)}));
    auto deep = whole("2");
    for (int i = 0; i < 200; ++i) deep = node(K::Neg, "", {std::move(deep)});
    broken.push_back(std::move(deep));
    size_t bounded = 0;
    for (const auto& tree : broken) bounded += bool(realBounds(tree));
    check(!bounded, "a broken tree has no bounds");
    // sin(355) and ln(1 +- 10^-12) are close to 0 and still have a sign.
    const auto above = call("ln", fraction(1000000000001LL, 1000000000000LL));
    const auto below = call("ln", fraction(999999999999LL, 1000000000000LL));
    const auto sine = call("sin", whole("355"));
    check(above && above->low > 0 && below && below->high < 0 && sine && sine->high < 0,
          "a small value keeps its sign");
    // Every quarter of the circle, on both sides of 0, up to 10^9.
    bool tight = true;
    int met[2][4] = {};
    const auto turned = [&](long long up, long long down) {
        const double x = double(up) / double(down);
        const int quarter = int((static_cast<long long>(std::floor(x / 1.5707963267948966 + 0.5)) % 4 + 4) % 4);
        ++met[x < 0][quarter];
        for (const char* name : {"sin", "cos"}) {
            const double right = *name == 's' ? std::sin(x) : std::cos(x);
            const auto got = call(name, down == 1 ? whole(std::to_string(up).c_str()) : fraction(up, down));
            // x itself is rounded when it is a fraction.
            const double error = 1e-15 * (1 + std::fabs(x));
            tight = tight && got && got->low <= right + error && got->high >= right - error &&
                    got->high - got->low < 20 * error;
        }
    };
    for (long long n = 1; n <= 1000; ++n)
        for (const long long sign : {-1, 1}) {
            turned(sign * n, 1);
            turned(sign * n, 97);
            turned(sign * n * 999983, 1);
        }
    for (const auto& side : met)
        for (const int count : side) tight = tight && count > 100;
    check(tight, "sin and cos in every quarter, for negative and large arguments too");
    const auto big = realBounds(whole("-123456789012345678901234567890"));
    check(big && big->low < -1.2345678901234567e29 && big->high > -1.2345678901234568e29 &&
              big->high - big->low < 1e17,
          "a whole number that a double cannot hold");
}

static void nodeMatrix() {
    using K = EngineNodeKind;
    const auto ok = [](EngineResultNode tree, ResultReusePolicy reuse = ResultReusePolicy::NonReusable) {
        Answer answer;
        answer.exact = MathValue{std::move(tree), nullptr};
        answer.exactText = "?";
        answer.reuse = reuse;
        return consistent(ask(EvaluateOp{frozenThird()}), success(Values{{std::move(answer)}}));
    };
    const auto one = integer("1").tree, zero = integer("0").tree;
    const std::vector<EngineResultNode> two{one, one};
    const auto complex = [&](EngineResultNode re, EngineResultNode im) {
        return node(K::Complex, "", {std::move(re), std::move(im)});
    };
    const auto over = [&](EngineResultNode bottom) {
        return node(K::Rational, "", {one, std::move(bottom)});
    };
    check(ok(over(complex(one, zero))) && ok(over(complex(zero, one))) && !ok(over(complex(zero, zero))) &&
              !ok(over(zero)) && !ok(over(integer("-0").tree)) && !ok(over(integer("00").tree)),
          "API-05: no spelling of zero is a denominator");

    const auto many = [&](size_t count) { return std::vector<EngineResultNode>(count, one); };
    const auto matrix = [&](uint8_t rows, uint8_t columns) {
        auto out = node(K::Matrix, "", many(size_t(rows) * columns));
        out.rows = rows;
        out.columns = columns;
        return out;
    };
    check(ok(matrix(6, 6)) && ok(matrix(1, 6)) && ok(matrix(6, 1)) && !ok(matrix(7, 1)) &&
              !ok(matrix(1, 7)) && !ok(matrix(7, 7)) && !ok(matrix(1, 36)),
          "API-06: a matrix has at most 6 rows and 6 columns");
    check(ok(node(K::List, "", many(limits::kMaxListElements))) &&
              !ok(node(K::List, "", many(limits::kMaxListElements + 1))) &&
              ok(node(K::Set, "", many(limits::kMaxSetElements))) &&
              !ok(node(K::Set, "", many(limits::kMaxSetElements + 1))),
          "API-06: a list and a set have at most 32 elements");
    const auto cases = [&](int pairs, bool other) {
        auto out = node(K::Piecewise);
        for (int i = 0; i < pairs; ++i) {
            out.children.push_back(node(K::Relation, ">", two));
            out.children.push_back(one);
        }
        if (other) out.children.push_back(one);
        return out;
    };
    check(ok(cases(6, false)) && ok(cases(5, true)) && !ok(cases(6, true)) && !ok(cases(7, false)),
          "API-06: a piecewise value has at most 6 cases, the last one included");

    const auto between = [&](EngineResultNode lower, EngineResultNode upper, bool left, bool right) {
        auto out = node(K::Interval, "", {std::move(lower), std::move(upper)});
        out.leftClosed = left;
        out.rightClosed = right;
        return ok(std::move(out));
    };
    const auto plus = node(K::PlusInfinity), below = node(K::MinusInfinity),
               unsignedOne = node(K::UnsignedInfinity);
    bool finite = true;
    for (const bool left : {false, true})
        for (const bool right : {false, true}) finite = finite && between(zero, one, left, right);
    check(finite && between(below, one, false, true) && between(one, plus, true, false) &&
              between(below, plus, false, false) && !between(below, one, true, true) &&
              !between(one, plus, true, true),
          "an interval is open at an infinite end");
    check(!between(plus, one, false, true) && !between(one, below, true, false) &&
              !between(plus, below, false, false) && !between(plus, plus, false, false) &&
              !between(below, below, false, false) && !between(unsignedOne, one, false, true) &&
              !between(one, unsignedOne, true, false),
          "only -infinity is a lower end and only +infinity an upper one");

    bool plain = true, stray = false;
    const auto text = [&](EngineResultNode tree) {
        plain = plain && ok(tree);
        tree.text = "abc";
        stray = stray || ok(tree);
    };
    for (const K kind : {K::Pi, K::EulerE, K::ImagUnit, K::PlusInfinity, K::MinusInfinity,
                         K::UnsignedInfinity, K::Undefined, K::List, K::Set})
        text(node(kind));
    for (const K kind : {K::Neg, K::Inv, K::Sqrt, K::Unevaluated}) text(node(kind, "", {one}));
    for (const K kind : {K::Pow, K::Equation, K::Assignment, K::Complex, K::Interval, K::Rational,
                         K::Add, K::Mul})
        text(node(kind, "", two));
    text(node(K::Root, "", {one, integer("2").tree}));
    text(matrix(1, 1));
    text(cases(1, true));
    check(plain && !stray, "API-07: a text only where the kind has one");

    const auto symbol = [&](const char* name) { return ok(node(K::Symbol, name)); };
    check(symbol("x") && symbol("x_1") && symbol("_a") && symbol("\xce\xb1") && !symbol("") &&
              !symbol("2x") && !symbol("a b") && !symbol("x+1") && !symbol("x\n"),
          "Q03: a symbol is one name");

    using R = ResultReusePolicy;
    const auto most = [&](const EngineResultNode& tree, R limit) {
        bool right = true;
        for (const R reuse : {R::FullyRoundTrippable, R::DisplayOnly, R::NonReusable})
            right = right && ok(tree, reuse) == (reuse >= limit);
        return right && !ok(tree, R(3));
    };
    check(most(one, R::FullyRoundTrippable) && most(node(K::Symbol, "x"), R::FullyRoundTrippable) &&
              most(complex(one, one), R::FullyRoundTrippable) &&
              most(node(K::Function, "sin", {one}), R::FullyRoundTrippable) &&
              most(node(K::Equation, "", two), R::DisplayOnly) && most(node(K::List), R::DisplayOnly) &&
              most(matrix(2, 2), R::DisplayOnly) && most(node(K::PlusInfinity), R::DisplayOnly) &&
              most(node(K::Unevaluated, "", {one}), R::DisplayOnly) &&
              most(node(K::Undefined), R::NonReusable),
          "Q05: what a value can be used for follows from its kind");
    const auto stored = [&](Answer answer, R reuse, bool text) {
        answer.reuse = reuse;
        return consistent(ask(EvaluateOp{frozenThird()}),
                          text ? success(Values{{answer}}, Completeness::TextOnly,
                                         EngineFallbackReason::NodeLimit)
                               : success(Values{{answer}}));
    };
    Answer mixed = exactAnswer("1");
    mixed.exact->tree = node(K::List);
    mixed.approximate = integer("1");
    mixed.approximateText = "1";
    Answer rounded = mixed;
    rounded.exact.reset();
    rounded.exactText.clear();
    check(!stored(textAnswer("f(x)"), R::FullyRoundTrippable, true) &&
              !stored(textAnswer("f(x)"), R::DisplayOnly, true) &&
              stored(textAnswer("f(x)"), R::NonReusable, true) &&
              !stored(mixed, R::FullyRoundTrippable, false) && stored(mixed, R::DisplayOnly, false) &&
              stored(rounded, R::FullyRoundTrippable, false),
          "Q05: the stored form decides, and a text alone is not stored");
}

static void enumMatrix() {
    const auto e = frozenThird();
    const auto with = [&](auto change) {
        auto request = ask(EvaluateOp{e});
        change(request.context);
        return validate(request) == MathErrorCode::None;
    };
    using vpam::AngleMode;
    bool good = true;
    for (const auto angle : {AngleMode::DEG, AngleMode::RAD})
        good = good && with([&](EvaluationContext& c) { c.angle = angle; });
    for (const auto domain : {SolveDomainPolicy::RealOnly, SolveDomainPolicy::RealAndComplex})
        good = good && with([&](EvaluationContext& c) { c.domain = domain; });
    for (const auto mode : {AnswerMode::Auto, AnswerMode::Exact, AnswerMode::Approximate})
        good = good && with([&](EvaluationContext& c) { c.mode = mode; });
    for (const auto kind : {AlgebraTransform::Simplify, AlgebraTransform::Expand, AlgebraTransform::Factor})
        good = good && validate(ask(TransformOp{kind, e})) == MathErrorCode::None;
    check(good && !with([](EvaluationContext& c) { c.angle = AngleMode(9); }) &&
              !with([](EvaluationContext& c) { c.domain = SolveDomainPolicy(9); }) &&
              !with([](EvaluationContext& c) { c.mode = AnswerMode(9); }) &&
              validate(ask(TransformOp{AlgebraTransform(9), e})) == MathErrorCode::InvalidRequest,
          "API-08: a request has only values that exist");

    const auto answer = Values{{exactAnswer("1")}};
    const auto request = ask(EvaluateOp{e});
    auto strange = success(answer, Completeness(9));
    MathResult failure;
    failure.status = MathStatus::InternalError;
    const bool usual = consistent(request, success(answer)) && consistent(request, failure);
    failure.diagnostics.code = MathErrorCode(99);
    bool bad = consistent(request, strange) || consistent(request, failure);
    failure.diagnostics.code = MathErrorCode::InternalFailure;
    failure.diagnostics.quantity = quantity::Error(99);
    bad = bad || consistent(request, failure);
    failure.diagnostics.quantity = quantity::Error::None;
    failure.diagnostics.treeFallback = EngineFallbackReason(99);
    bad = bad || consistent(request, failure);
    bad = bad || consistent(request, success(Values{{textAnswer("f(x)")}}, Completeness::TextOnly,
                                             EngineFallbackReason(99)));
    check(usual && !bad, "API-08: a result has only values that exist");

    RootSet set;
    set.kind = SolutionSetKind::NoSolution;
    set.restrictions.resize(1);
    set.restrictions[0].expression = integer("1").tree;
    set.restrictions[0].exactText = "1";
    const auto solved = [&](Completeness completeness) {
        return consistent(ask(SolveOp{{{e, e}}, {"x"}}), success(set, completeness));
    };
    const bool sides = solved(Completeness::Conditional);
    const bool complete = solved(Completeness(9));
    set.restrictions[0].side = EquationSide(9);
    check(sides && !complete && !solved(Completeness::Conditional),
          "API-08: so has a set of roots");
}

static void requestMatrix() {
    const auto e = frozenThird();
    SampleOp grid;
    grid.expression = e;
    grid.range = grid.secondRange = {0, 1, 3};
    auto curve = grid;
    curve.tolerance = 0.01;
    grid.secondVariable = "y";
    auto fine = grid;
    fine.tolerance = 0.01;
    auto silent = grid;
    silent.findBreaks = false;
    const auto ok = [](Operation operation) {
        return validate(ask(std::move(operation))) == MathErrorCode::None;
    };
    check(ok(curve) && ok(grid) && ok(silent) && !ok(fine), "API-09: a tolerance is for curves only");

    const std::string longest(limits::kMaxNameLength, 'a');
    const auto everywhere = [&](const std::string& name) {
        SampleOp first = grid, second = grid;
        first.variable = name;
        second.variable = name == "x" ? "t" : "x";
        second.secondVariable = name;
        const bool all[] = {ok(SolveOp{{{e, e}}, {name}}), ok(DerivativeOp{e, name, {}}),
                            ok(IntegralOp{e, name, {}, {}}), ok(first), ok(second)};
        const int count = int(std::count(std::begin(all), std::end(all), true));
        check(count == 0 || count == 5, "Q03: a name is judged alike in every operation");
        return count == 5;
    };
    bool good = true, bad = false;
    for (const char* name : {"x", "t", "z", "x1", "alpha", "_n", "X", "G", "sinus"})
        good = good && everywhere(name);
    for (const char* name : {"2x", "x+1", "a b", " x", "x;", "\xce\xb1", "A", "F", "M", "#", "$", "e", "i",
                             "pi", "sin", "integrate"})
        bad = bad || everywhere(name);
    // Commands of an engine are free names, its constants are not, however they are written.
    for (const char* name : {"limit", "series", "derive", "gcd", "factor", "sum", "sign", "floor", "Infinity"})
        good = good && everywhere(name);
    for (const char* name : {"Pi", "PI", "I", "inf", "infinity", "plus_inf", "minus_inf", "unsigned_inf", "oo",
                             "undef", "euler_gamma", "true", "false", "True", "False", "numos_Ans",
                             "numos_PreAns", "numos_M"})
        bad = bad || everywhere(name);
    check(good && !bad && everywhere(longest) && !everywhere(longest + "a"),
          "Q03: a free name, not a stored variable, a constant or a function");

    const auto system = [&](size_t equations, size_t unknowns) {
        SolveOp op;
        op.equations.assign(equations, {e, e});
        for (size_t i = 0; i < unknowns; ++i) op.unknowns.push_back("x" + std::to_string(i));
        return validate(ask(std::move(op)));
    };
    const auto most = size_t(limits::kMaxSolveEquations);
    check(system(1, 1) == MathErrorCode::None && system(3, 3) == MathErrorCode::None &&
              system(3, 2) == MathErrorCode::None && system(most, most) == MathErrorCode::None &&
              system(1, 2) == MathErrorCode::InvalidRequest && system(2, 3) == MathErrorCode::InvalidRequest &&
              system(most + 1, 1) == MathErrorCode::InputTooLarge &&
              system(most + 1, most + 1) == MathErrorCode::InputTooLarge,
          "Q04: a system has a largest size and at least as many equations as unknowns");
}

static void quantityMatrix() {
    using quantity::Value;
    const auto uncertain = [](std::initializer_list<scientific::Contribution> parts) {
        auto out = std::make_shared<scientific::Uncertainty>();
        for (const auto& part : parts) out->contributions[out->count++] = part;
        return out;
    };
    Value metre;
    metre.coefficient = "5";
    metre.dimension.powers[0] = 1;
    metre.meaning = units::UnitId(1);
    // In an answer and in a stored variable alike.
    const auto ok = [](const Value& value) {
        const auto owned = std::make_shared<const Value>(value);
        auto answer = exactAnswer("5");
        answer.exact->quantity = owned;
        auto variable = noScalar("");
        variable.quantity = owned;
        const bool given = consistent(ask(EvaluateOp{frozenThird()}), success(Values{{answer}}));
        check(given == requested(variable), "Q02: a quantity is judged alike in an answer and a variable");
        return given;
    };
    const auto changed = [&](auto change) {
        auto copy = metre;
        change(copy);
        return ok(copy);
    };
    check(ok(metre) && changed([](Value& v) { v.meaning = {}; }) &&
              changed([](Value& v) { v.dimension.powers[0] = -64; }) &&
              !changed([](Value& v) { v.coefficient.clear(); }) &&
              !changed([](Value& v) { v.meaning = units::UnitId(65535); }) &&
              !changed([](Value& v) { v.dimension.powers[16] = 65; }) &&
              !changed([](Value& v) { v.dimension.powers[0] = -65; }) &&
              !changed([](Value& v) { v.role = Value::Role(3); }) &&
              !changed([](Value& v) { v.provenance = Value::Provenance(3); }),
          "Q02: a quantity has a number, a dimension and a unit that exist");
    auto warm = metre;
    warm.dimension = {};
    warm.dimension.powers[4] = 1;
    warm.meaning = units::UnitId(5);
    const bool linear = ok(warm);
    warm.role = Value::Role::TemperaturePoint;
    const bool point = ok(warm);
    warm.role = Value::Role::TemperatureDifference;
    check(!linear && point && ok(warm) &&
              !changed([](Value& v) { v.role = Value::Role::TemperaturePoint; }) &&
              !changed([](Value& v) { v.role = Value::Role::TemperatureDifference; }),
          "Q02: a temperature, and nothing else, is a point or a difference");
    const auto measured = [&](std::shared_ptr<scientific::Uncertainty> value) {
        return changed([&](Value& v) {
            v.provenance = Value::Provenance::Measured;
            v.uncertainty = value;
        });
    };
    auto full = uncertain({}), over = uncertain({});
    for (unsigned i = 0; i < scientific::kMaximumSources; ++i) full->contributions[i] = {i + 1, 0.1};
    full->count = scientific::kMaximumSources;
    *over = *full;
    ++over->count;
    check(measured(uncertain({{1, 0.1}})) && measured(uncertain({{1, 0.1}, {7, -0.2}})) && measured(full) &&
              measured(nullptr) && !measured(uncertain({})) && !measured(over) &&
              !measured(uncertain({{0, 0.1}})) && !measured(uncertain({{7, 0.1}, {1, 0.2}})) &&
              !measured(uncertain({{1, 0.1}, {1, 0.2}})) && !measured(uncertain({{1, NAN}})) &&
              !measured(uncertain({{1, INFINITY}})) && !measured(uncertain({{1, 0.0}})),
          "Q02: the sources of an uncertainty are different, in order and finite");
    check(!changed([&](Value& v) { v.uncertainty = uncertain({{1, 0.1}}); }),
          "Q02: an exact quantity has no uncertainty");
    auto number = exactly("5", 5);
    number.quantity = std::make_shared<const Value>(metre);
    check(!requested(number), "API-03: a quantity has no scalar");
}

// ── The size of a result ────────────────────────────────────────────────

// The smallest budget a result fits in.
static uint32_t sizeOf(const MathResult& result) {
    uint32_t low = 0, high = 1u << 24;
    if (!withinResultBudget(result, high)) return UINT32_MAX;
    while (low < high) {
        const uint32_t middle = low + (high - low) / 2;
        if (withinResultBudget(result, middle)) high = middle;
        else low = middle + 1;
    }
    return low;
}

static EngineResultNode wrapped(EngineResultNode inner) {
    EngineResultNode node;
    node.kind = EngineNodeKind::Neg;
    node.children.push_back(std::move(inner));
    return node;
}

// One place in a result where a text can be, added to an otherwise full result.
static void everyTextCounts() {
    const std::string text(1000, 'a');
    auto value = std::make_shared<quantity::Value>();
    const auto roots = [](auto change) {
        RootSet set;
        set.groups.push_back({{StructuredSolution{}}});
        set.families.resize(1);
        set.restrictions.resize(1);
        set.bindings.resize(1);
        set.groups[0].values[0].exactValue = wrapped(wrapped({}));
        set.families[0].offsetValue = set.families[0].periodValue = wrapped(wrapped({}));
        set.restrictions[0].expression = wrapped(wrapped({}));
        change(set);
        return sizeOf(success(set));
    };
    const auto values = [](auto change) {
        Answer answer;
        answer.exact = answer.approximate = MathValue{wrapped(wrapped({})), nullptr};
        change(answer);
        return sizeOf(success(Values{{Answer{}, answer}}));
    };
    const auto deep = [](EngineResultNode& node) -> std::string& {
        return node.children[0].children[0].text;
    };
    const uint32_t set = roots([](RootSet&) {}), answer = values([](Answer&) {});
    const uint32_t sizes[] = {
        roots([&](RootSet& s) { s.exactText = text; }),
        roots([&](RootSet& s) { s.groups[0].values[0].variable = text; }),
        roots([&](RootSet& s) { s.groups[0].values[0].exactText = text; }),
        roots([&](RootSet& s) { s.groups[0].values[0].approximateText = text; }),
        roots([&](RootSet& s) { deep(s.groups[0].values[0].exactValue) = text; }),
        roots([&](RootSet& s) { s.families[0].variable = text; }),
        roots([&](RootSet& s) { s.families[0].lhs = text; }),
        roots([&](RootSet& s) { s.families[0].offset = text; }),
        roots([&](RootSet& s) { s.families[0].period = text; }),
        roots([&](RootSet& s) { deep(s.families[0].offsetValue) = text; }),
        roots([&](RootSet& s) { deep(s.families[0].periodValue) = text; }),
        roots([&](RootSet& s) { s.restrictions[0].exactText = text; }),
        roots([&](RootSet& s) { deep(s.restrictions[0].expression) = text; }),
        roots([&](RootSet& s) { s.bindings[0].name = text; }),
        roots([&](RootSet& s) { s.bindings[0].value = text; }),
    };
    bool all = true;
    for (const uint32_t size : sizes) all = all && size == set + 1000;
    const uint32_t answers[] = {
        values([&](Answer& a) { a.exactText = text; }),
        values([&](Answer& a) { a.approximateText = text; }),
        values([&](Answer& a) { deep(a.exact->tree) = text; }),
        values([&](Answer& a) { deep(a.approximate->tree) = text; }),
    };
    for (const uint32_t size : answers) all = all && size == answer + 1000;
    value->coefficient = text;
    for (auto form : {&Answer::exact, &Answer::approximate})
        all = all && values([&](Answer& a) { (a.*form)->quantity = value; }) ==
                         answer + 1000 + kElementBytes;
    check(all, "every text in every part of a result counts");
}

static void budgetTests() {
    everyTextCounts();
    constexpr uint32_t e = kElementBytes;
    check(sizeOf(MathResult{}) == 0 && withinResultBudget(MathResult{}, 0), "nothing takes nothing");
    auto answer = exactAnswer("12345");
    check(sizeOf(success(Values{{answer}})) == 2 * e + 10, "an answer, its text and its tree");
    const auto pair = success(Values{{answer, answer}});
    check(sizeOf(pair) == 2 * (2 * e + 10) && !withinResultBudget(pair, 3 * e + 20) &&
              !withinResultBudget(success(Values{{answer}}), e + 10),
          "each answer has its own fixed weight beside its tree");
    auto reserved = success(Values{{answer}});
    std::get<Values>(reserved.payload).items[0].exactText.reserve(5000);
    check(sizeOf(reserved) == 2 * e + 10, "spare capacity does not count");
    auto warned = success(Values{{answer}});
    warned.diagnostics.text = "1234567";
    check(sizeOf(warned) == 2 * e + 17, "a warning counts");

    auto value = std::make_shared<quantity::Value>();
    value->coefficient = "981/100";
    answer.exact->quantity = value;
    check(sizeOf(success(Values{{answer}})) == 3 * e + 17, "a quantity counts");
    auto uncertainty = std::make_shared<scientific::Uncertainty>();
    uncertainty->count = 3;
    value->uncertainty = uncertainty;
    check(sizeOf(success(Values{{answer}})) == 6 * e + 17, "so do the sources of its uncertainty");

    RootSet set;
    set.exactText = "1234";
    StructuredSolution root;
    root.variable = "x";
    root.exactText = root.approximateText = "2";
    root.exactValue = integer("2").tree;
    set.groups.push_back({{root, root}});
    uint32_t expected = 4 + e + 2 * (2 * e + 4);
    check(sizeOf(success(set)) == expected, "roots");
    StructuredPeriodicFamily family;
    family.variable = family.lhs = "x";
    family.offset = "0";
    family.period = "pi";
    set.families.push_back(family);
    expected += 3 * e + 5;
    check(sizeOf(success(set)) == expected, "families");
    set.restrictions.push_back({integer("1").tree, "1", EquationSide::Left});
    set.bindings.push_back({"A", "1/3"});
    expected += 2 * e + 2 + e + 4;
    check(sizeOf(success(set)) == expected, "restrictions and variables");
    // Without a weight for each element these would be almost free.
    RootSet many;
    many.groups.assign(40000, StructuredSolutionGroup{{StructuredSolution{}}});
    check(!withinResultBudget(success(many), EvaluationLimits{}.resultBytes),
          "very many small elements are not small");

    check(sizeOf(success(Samples{{1, 2, 3}, {1, 2, 3}, {1}})) == 52, "points of a curve");
    check(sizeOf(success(SampleGrid{2, 2, 0, 1, 0, 1, {1, 2, 3, 4}})) == 32, "points of a grid");

    const auto chain = [](unsigned depth) {
        EngineResultNode node;
        for (unsigned i = 0; i < depth; ++i) {
            EngineResultNode outer;
            outer.children.push_back(std::move(node));
            node = std::move(outer);
        }
        Answer out;
        out.exact = MathValue{std::move(node), nullptr};
        return success(Values{{out}});
    };
    // Steps have their own limit, which holds whatever the budget is.
    auto steps = std::make_shared<tutor::Derivation>();
    set.steps = steps;
    check(sizeOf(success(set)) == expected, "steps are not part of the budget");
    steps->diagnostic.assign(tutor::Limits::retainedBytes, 'a');
    check(!withinResultBudget(success(set), UINT32_MAX), "steps over their own limit are refused");
    // Each tree is small enough, all of them together are not.
    RootSet forest;
    forest.kind = SolutionSetKind::Solutions;
    StructuredSolution tall;
    tall.variable = "x";
    tall.exactText = "2";
    tall.exactValue.kind = EngineNodeKind::Add;
    tall.exactValue.children.assign(limits::kMaxResultNodes - 1, integer("2").tree);
    forest.groups.assign(100, StructuredSolutionGroup{{tall}});
    const auto solve = ask(SolveOp{{{frozenThird(), frozenThird()}}, {"x"}});
    const bool few = consistent(solve, success(forest));
    forest.groups.assign(200, StructuredSolutionGroup{{tall}});
    check(few && !consistent(solve, success(forest)), "many trees share one budget");

    check(withinResultBudget(chain(kDeepestTree), UINT32_MAX) &&
              !withinResultBudget(chain(kDeepestTree + 1), UINT32_MAX),
          "a tree too deep for the stack is refused");
}

// The application frees old steps while the worker makes new ones.
static void stepsTests() {
    using Bytes = tutor::Vector<char>;
    auto old = std::make_unique<std::vector<Bytes>>();
    for (int i = 0; i < 100; ++i) old->emplace_back(1000);
    bool made = true;
    {
        tutor::ConstructionBudget budget;
        std::vector<Bytes> steps;
        const auto make = [&](int count) {
            try {
                for (int i = 0; i < count; ++i) steps.emplace_back(1000);
                return true;
            } catch (const std::bad_alloc&) {
                return false;
            }
        };
        std::thread application([&] { old.reset(); });
        made = make(60);
        application.join();
        made = made && make(60);
        check(made, "steps freed by another task do not disturb new ones");
        check(!make(20), "the limit of new steps still holds");
    }
}

// Answers an evaluation with the exact variable A and has no other ability.
class EchoEngine : public IMathEngine {
public:
    const char* name() const override { return "echo"; }
    MathResult evaluate(const EvaluateOp&, const EvaluationContext& context) override {
        auto result = success(Values{{exactAnswer(context.variables.values.at(0).exactText.c_str())}});
        result.id = 999;       // not the engine's to say: the service writes its own
        result.client = 999;
        return result;
    }
    MathResult transform(const TransformOp&, const EvaluationContext&) override {
        MathResult result;
        result.status = MathStatus::Unsupported;
        result.diagnostics.code = MathErrorCode::UnsupportedOperation;
        return result;
    }
};

static EvaluationRequest thirdRequest() {
    auto request = ask(EvaluateOp{frozenThird()});
    VariableValue a;
    a.name = 'A';
    a.exactText = "1/3";
    a.scalar.num = 1;
    a.scalar.den = 3;
    a.scalarIsExact = true;
    request.context.variables.values.push_back(a);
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
    VariableSnapshot variables;
    VariableValue a;
    a.name = 'A';
    a.exactText = "1/3";
    a.scalar.num = 1;
    a.scalar.den = 3;
    a.scalarIsExact = true;
    variables.values.push_back(a);
    request.context.variables = variables;
    variables.values[0].exactText = "7";
    EchoEngine engine;
    const auto result = engine.evaluate(std::get<EvaluateOp>(request.operation), request.context);
    const auto* values = std::get_if<Values>(&result.payload);
    check(values && values->items.size() == 1 && values->items[0].exactText == "1/3",
          "a request keeps the exact variable it was made with");
    check(!engine.solver() && !engine.differentiator() && !engine.integrator() && !engine.sampler(),
          "an engine has only the abilities it names");
}

// ── MathService ─────────────────────────────────────────────────────────

// Does what the test tells it, and counts the calls of each ability.
struct ScriptedEngine : IMathEngine, ISolver, IDifferentiator, IIntegrator, IFunctionSampler {
    std::function<MathResult()> answer = [] { return success(Values{{exactAnswer("7")}}); };
    bool abilities = false;
    int evaluated = 0, transformed = 0, solved = 0, differentiated = 0, integrated = 0, sampled = 0;

    const char* name() const override { return "scripted"; }
    MathResult count(int& calls) { ++calls; return answer(); }
    MathResult evaluate(const EvaluateOp&, const EvaluationContext&) override { return count(evaluated); }
    MathResult transform(const TransformOp&, const EvaluationContext&) override { return count(transformed); }
    MathResult solve(const SolveOp&, const EvaluationContext&) override { return count(solved); }
    MathResult differentiate(const DerivativeOp&, const EvaluationContext&) override { return count(differentiated); }
    MathResult integrate(const IntegralOp&, const EvaluationContext&) override { return count(integrated); }
    MathResult sample(const SampleOp&, const EvaluationContext&) override { return count(sampled); }
    ISolver* solver() override { return abilities ? this : nullptr; }
    IDifferentiator* differentiator() override { return abilities ? this : nullptr; }
    IIntegrator* integrator() override { return abilities ? this : nullptr; }
    IFunctionSampler* sampler() override { return abilities ? this : nullptr; }
};

static MathResult refusal(MathErrorCode code) {
    MathResult result;
    result.status = statusOf(code);
    result.diagnostics.code = code;
    return result;
}

static void serviceQueue() {
    ScriptedEngine engine;
    MathService service({&engine});
    MathResult result;
    std::vector<ClientId> clients;
    for (size_t i = 0; i < MathService::kMaxClients; ++i) clients.push_back(service.open());
    check(clients.back() && !service.open(), "no room for one more client");
    service.close(clients.back());
    const ClientId again = service.open();
    check(again && again != clients.back(), "a closed client makes room, its number does not come back");

    const auto submit = [&](ClientId client) {
        auto request = thirdRequest();
        request.client = client;
        return service.submit(std::move(request));
    };
    check(!submit(0) && !submit(clients.back()) && !submit(12345), "only an open client can ask");
    std::vector<RequestId> ids;
    for (size_t i = 0; i < MathService::kMaxRequests; ++i) ids.push_back(submit(clients[i % 2]));
    check(ids.back() && !submit(clients[0]) && service.busy(), "the queue is full");
    service.cancel(ids[2]);
    check(!submit(clients[0]), "an unread result keeps its place");
    check(service.poll(clients[0], result) && result.id == ids[2] && result.status == MathStatus::Cancelled &&
              !engine.evaluated, "a cancelled request is answered without a calculation");
    const RequestId late = submit(clients[2]);
    check(late > ids.back(), "a read result makes room");
    while (service.runOne()) {}
    check(!service.busy() && engine.evaluated == int(MathService::kMaxRequests), "every request ran once");
    std::vector<RequestId> read;
    while (service.poll(clients[0], result)) read.push_back(result.id);
    check(read == std::vector<RequestId>{ids[0], ids[4], ids[6]}, "results come in the order of the requests");
    service.close(clients[1]);
    check(!service.poll(clients[1], result) && service.poll(clients[2], result) && result.id == late,
          "close drops the results of its client only");
    for (size_t i = 0; i < MathService::kMaxRequests; ++i) check(submit(clients[0]) != 0, "every place is free again");

    // Nothing after submit() needs memory.
    auto request = thirdRequest();
    request.client = clients[0];
    service.close(clients[0]);
    request.client = clients[3];
    bool enough = true;
    allocationsLeft = 0;
    try {
        const RequestId one = service.submit(std::move(request));
        service.cancel(one);
        enough = service.poll(clients[3], result) && result.id == one && result.status == MathStatus::Cancelled;
        service.close(clients[3]);
    } catch (...) {
        enough = false;
    }
    allocationsLeft = -1;
    check(enough, "submit, cancel, poll and close need no memory");

    // The answer comes at the moment the application gives up.
    const ClientId last = clients[2];
    RequestId running = 0;
    engine.answer = [&] {
        service.cancel(running);
        return success(Values{{exactAnswer("7")}});
    };
    running = submit(last);
    service.runOne();
    check(service.poll(last, result) && result.id == running && result.status == MathStatus::Cancelled &&
              result.payload.index() == 0 && !service.poll(last, result),
          "a request cancelled while it runs gives only Cancelled");
    engine.answer = [&] {
        service.close(last);
        return success(Values{{exactAnswer("7")}});
    };
    submit(last);
    service.runOne();
    check(!service.poll(last, result) && !service.busy(), "a client closed while its request runs gets nothing");
}

static void serviceStop() {
    ScriptedEngine engine;
    MathResult result;
    const auto submit = [](MathService& service, ClientId client) {
        auto request = thirdRequest();
        request.client = client;
        return service.submit(std::move(request));
    };
    {
        // Waiting requests of two clients, one of them closed later, and one that runs.
        MathService service({&engine});
        const ClientId first = service.open(), second = service.open();
        std::vector<RequestId> ids;
        for (int i = 0; i < 6; ++i) ids.push_back(submit(service, i % 2 ? second : first));
        RequestId refused = 1;
        engine.answer = [&] {
            service.stop();
            refused = submit(service, first);
            return success(Values{{exactAnswer("7")}});
        };
        service.work();
        check(engine.evaluated == 1 && !refused && !service.busy() && !service.runOne(),
              "after stop() nothing starts and nothing is accepted");
        service.stop();
        service.cancel(ids[4]);
        service.close(second);
        std::vector<RequestId> read;
        bool right = true;
        while (service.poll(first, result)) {
            right = right && result.client == first &&
                    result.status == (read.empty() ? MathStatus::Success : MathStatus::Cancelled) &&
                    consistent(thirdRequest(), result);
            read.push_back(result.id);
        }
        check(right && read == std::vector<RequestId>{ids[0], ids[2], ids[4]} && !service.poll(second, result),
              "stop() leaves one result for every accepted request");
        engine.answer = [] { return success(Values{{exactAnswer("7")}}); };
    }
    {
        // Cancelled or closed while it runs, then stopped.
        MathService service({&engine});
        const ClientId first = service.open();
        RequestId id = submit(service, first);
        engine.answer = [&] { service.cancel(id); service.stop(); return success(Values{{exactAnswer("7")}}); };
        service.work();
        check(service.poll(first, result) && result.id == id && result.status == MathStatus::Cancelled &&
                  !service.poll(first, result), "cancel() and stop() while it runs give one Cancelled");
        MathService other({&engine});
        const ClientId closed = other.open();
        submit(other, closed);
        submit(other, closed);
        engine.answer = [&] { other.stop(); other.close(closed); return success(Values{{exactAnswer("7")}}); };
        other.work();
        check(!other.poll(closed, result) && !other.busy(), "stop() and close() while it runs give nothing");
        engine.answer = [] { return success(Values{{exactAnswer("7")}}); };
    }
    {
        bool enough = true;
        MathService service({&engine});
        const ClientId client = service.open();
        const RequestId id = submit(service, client);
        allocationsLeft = 0;
        try { service.stop(); } catch (...) { enough = false; }
        allocationsLeft = -1;
        check(enough && service.poll(client, result) && result.id == id, "stop() needs no memory");
    }
    {
        const auto lastRequest = std::numeric_limits<RequestId>::max();
        const auto lastClient = std::numeric_limits<ClientId>::max();
        MathService service({nullptr, &engine, nullptr}, lastRequest - 2, lastClient - 1);
        const ClientId client = service.open();
        service.close(client);
        check(client == lastClient && !service.open(), "the numbers of clients end and do not start again");
        MathService requests({nullptr, &engine, nullptr}, lastRequest - 2);
        const ClientId one = requests.open();
        const RequestId a = submit(requests, one), b = submit(requests, one);
        check(a == lastRequest - 1 && b == lastRequest && !submit(requests, one) && !submit(requests, one),
              "the numbers of requests end and do not start again");
        engine.evaluated = 0;
        while (requests.runOne()) {}
        int read = 0;
        while (requests.poll(one, result)) read += result.status == MathStatus::Success;
        check(read == 2 && engine.evaluated == 2 && !submit(requests, one),
              "a refused request is not in the queue, and a null engine is left out");
    }

    // stop() from a third task while the UI submits, cancels, polls and closes.
    bool once = true, silent = true, known = true, ended = true;
    int cancelled = 0, finished = 0, refused = 0;
    for (int round = 0; round < 1500; ++round) {
        EchoEngine echo;
        MathService service({&echo});
        const ClientId stays = service.open(), leaves = service.open();
        std::thread worker([&] { service.work(); });
        std::thread stopper([&] {
            const auto until = std::chrono::steady_clock::now() + std::chrono::microseconds(round % 131);
            while (std::chrono::steady_clock::now() < until) {}
            service.stop();
        });
        std::map<RequestId, int> results;
        const auto drain = [&] {
            while (service.poll(stays, result)) {
                known = known && results.count(result.id) && result.client == stays;
                ++results[result.id];
                if (result.status == MathStatus::Success) ++finished;
                else if (result.status == MathStatus::Cancelled) ++cancelled;
                else known = false;
            }
        };
        for (int i = 0; i < 12; ++i) {
            if (const RequestId id = submit(service, stays)) results[id];
            else ++refused;
            const RequestId gone = submit(service, leaves);
            if (i % 3 == 0 && !results.empty()) service.cancel(results.rbegin()->first);
            if (i % 4 == 0) service.cancel(gone);
            if (i % 2) drain();
            if (i == round % 12) {
                service.close(leaves);
                silent = silent && !service.poll(leaves, result);
            }
        }
        stopper.join();
        worker.join();
        drain();
        ended = ended && !service.busy() && !submit(service, stays);
        silent = silent && !service.poll(leaves, result);
        for (const auto& [id, count] : results) once = once && count == 1;
    }
    check(once && known, "stop() in a race: one result for every accepted request");
    check(silent && ended, "stop() in a race: nothing after close, nothing left to run");
    check(cancelled && finished && refused, "the race met stop() at different moments");
    std::printf("stop: %d cancelled, %d finished, %d refused\n", cancelled, finished, refused);
}

// The end of a service whose worker has its own loop around runOne(): stop(), join the
// worker, destroy. The address and thread sanitizers watch the objects.
static void serviceEnd() {
    std::mutex mutex;
    std::condition_variable changed;
    bool inside = false, go = false;
    ScriptedEngine engine;
    engine.answer = [&] {
        std::unique_lock<std::mutex> lock(mutex);
        inside = true;
        changed.notify_all();
        changed.wait(lock, [&] { return go; });
        return success(Values{{exactAnswer("7")}});
    };
    for (const bool read : {true, false}) {
        inside = go = false;
        engine.evaluated = 0;
        auto service = std::make_unique<MathService>(std::vector<IMathEngine*>{&engine});
        const ClientId client = service->open();
        std::vector<RequestId> ids;
        for (int i = 0; i < 3; ++i) {
            auto request = thirdRequest();
            request.client = client;
            ids.push_back(service->submit(std::move(request)));
        }
        std::atomic<bool> leave{false};
        std::thread worker([&] {
            while (!leave) if (!service->runOne()) std::this_thread::yield();
        });
        {
            std::unique_lock<std::mutex> lock(mutex);
            changed.wait(lock, [&] { return inside; });
        }
        // The engine cannot return yet, so stop() came back during runOne().
        leave = true;
        service->stop();
        const bool running = service->busy();
        MathResult result;
        bool right = service->poll(client, result) && result.id == ids[1] && result.status == MathStatus::Cancelled;
        service->stop();
        {
            const std::lock_guard<std::mutex> lock(mutex);
            go = true;
            changed.notify_all();
        }
        worker.join();
        check(running && right && !service->busy() && engine.evaluated == 1,
              "stop() does not wait for runOne(), the join of the worker does");
        // The results of the first and the third request are ready and not read.
        service->stop();
        if (read) {
            right = service->poll(client, result) && result.id == ids[0] && result.status == MathStatus::Success;
            right = right && service->poll(client, result) && result.id == ids[2] &&
                    result.status == MathStatus::Cancelled && !service->poll(client, result);
            check(right, "another stop() leaves the unread results as they are");
        }
        service.reset();
    }
}

// The acceptance of the service, with a worker that is held inside an engine.
struct Held {
    std::mutex mutex;
    std::condition_variable changed;
    static constexpr int kAll = std::numeric_limits<int>::max();
    int inside = 0, allowed = 0;
    ScriptedEngine engine;
    std::unique_ptr<MathService> service;
    std::thread worker;
    ClientId client = 0;

    Held() {
        engine.answer = [this] {
            std::unique_lock<std::mutex> lock(mutex);
            const int number = ++inside;
            changed.notify_all();
            changed.wait(lock, [&] { return allowed >= number; });
            return success(Values{{exactAnswer("7")}});
        };
        service = std::make_unique<MathService>(std::vector<IMathEngine*>{&engine});
        client = service->open();
        worker = std::thread([this] { service->work(); });
    }
    ~Held() {
        go(kAll);
        service->stop();
        if (worker.joinable()) worker.join();
    }
    RequestId submit() {
        auto request = thirdRequest();
        request.client = client;
        return service->submit(std::move(request));
    }
    void started(int number) {
        std::unique_lock<std::mutex> lock(mutex);
        changed.wait(lock, [&] { return inside >= number; });
    }
    void go(int number) {
        const std::lock_guard<std::mutex> lock(mutex);
        allowed = number;
        changed.notify_all();
    }
    void idle() { while (service->busy()) std::this_thread::yield(); }
    // The next result; the worker must have given it already.
    bool next(RequestId id, MathStatus status) {
        MathResult result;
        return service->poll(client, result) && result.id == id && result.status == status &&
               (status == MathStatus::Success) == (result.payload.index() != 0);
    }
    bool nothing() { MathResult result; return !service->poll(client, result); }
};

static void serviceAcceptance() {
    {   // S2-01: busy()
        ScriptedEngine engine;
        MathService service({&engine});
        const ClientId client = service.open();
        auto request = thirdRequest();
        request.client = client;
        bool right = !service.busy();
        service.submit(request);
        right = right && service.busy();
        service.runOne();
        right = right && !service.busy();
        MathResult result;
        right = right && service.poll(client, result) && !service.busy();
        check(right, "S2-01: busy() while a request waits, not with an unread result or without one");

        Held held;
        const RequestId a = held.submit();
        held.started(1);
        check(held.service->busy(), "S2-01: busy() while a request runs");
        held.go(1);
        held.idle();
        const RequestId b = held.submit();
        held.started(2);
        check(held.service->busy(), "S2-01: busy() with an unread result and a request that runs");
        held.go(2);
        held.idle();
        check(held.next(a, MathStatus::Success) && held.next(b, MathStatus::Success), "S2-01: both results are there");
    }
    {   // S2-02: cancelled while it waits
        Held held;
        const RequestId a = held.submit(), b = (held.started(1), held.submit());
        held.service->cancel(b);
        check(held.next(b, MathStatus::Cancelled) && held.nothing(), "S2-02: the waiting request is Cancelled at once");
        held.go(1);
        held.idle();
        check(held.next(a, MathStatus::Success) && held.nothing() && held.engine.evaluated == 1,
              "S2-02: the other one ends as usual, the engine never saw the cancelled one");
        held.go(2);
        const RequestId c = held.submit();
        held.idle();
        check(c && held.next(c, MathStatus::Success), "S2-02: the service goes on");
    }
    {   // S2-03: cancelled while it runs
        Held held;
        const RequestId a = held.submit();
        held.started(1);
        held.service->cancel(a);
        check(held.service->busy(), "S2-03: the worker is still busy with it");
        held.go(1);
        held.idle();
        check(held.next(a, MathStatus::Cancelled) && held.nothing(), "S2-03: Cancelled, not the answer that came late");
        held.go(2);
        const RequestId b = held.submit();
        held.idle();
        check(held.next(b, MathStatus::Success) && !held.service->busy(), "S2-03: the next request is calculated");
    }
    {   // S2-04: cancelled again, late, for nothing, and at the moment it ends
        Held held;
        const RequestId a = held.submit();
        held.started(1);
        held.service->cancel(a);
        held.service->cancel(a);
        held.go(Held::kAll);
        held.idle();
        check(held.next(a, MathStatus::Cancelled) && held.nothing(), "S2-04: cancelled twice, one result");
        held.service->cancel(a);
        held.service->cancel(987654321);
        held.service->cancel(0);
        check(held.nothing() && !held.service->busy(), "S2-04: nothing after it was read, nothing for an unknown number");
        int success = 0, cancelled = 0, wrong = 0;
        for (int round = 0; round < 3000; ++round) {
            const RequestId id = held.submit();
            for (int wait = 0; wait < round % 97; ++wait) std::atomic_signal_fence(std::memory_order_seq_cst);
            if (round % 3 == 0) while (held.service->busy()) {}
            held.service->cancel(id);
            held.idle();
            MathResult result;
            if (!held.service->poll(held.client, result) || result.id != id || !held.nothing()) ++wrong;
            else if (result.status == MathStatus::Success && result.payload.index() != 0) ++success;
            else if (result.status == MathStatus::Cancelled && result.payload.index() == 0) ++cancelled;
            else ++wrong;
        }
        check(!wrong && cancelled, "S2-04: cancel() at the end of a calculation: always one result");
        std::printf("cancel: %d finished, %d cancelled\n", success, cancelled);
        const RequestId last = held.submit();
        held.service->close(held.client);
        held.service->cancel(last);
        held.idle();
        check(held.nothing(), "S2-04: cancel() after close()");
    }
    {   // S2-05: the size of the queue. Waiting, running and unread requests share it.
        Held held;
        std::vector<RequestId> ids{held.submit()};
        held.started(1);
        while (ids.size() + 1 < MathService::kMaxRequests) ids.push_back(held.submit());
        check(ids.back() != 0, "S2-05: one place less than all");
        ids.push_back(held.submit());
        check(ids.back() != 0 && !held.submit() && !held.submit(), "S2-05: the last place, and none after it");
        held.go(Held::kAll);
        held.idle();
        check(!held.submit(), "S2-05: unread results keep their places");
        bool all = true;
        for (const RequestId id : ids) all = all && held.next(id, MathStatus::Success);
        check(all && held.nothing() && held.engine.evaluated == int(MathService::kMaxRequests), "S2-05: no accepted request is lost");
        bool again = true;
        for (size_t i = 0; i < MathService::kMaxRequests; ++i) again = again && held.submit();
        check(again, "S2-05: there is room again");
    }
    {   // S2-06: stopped while the worker is held
        Held held;
        const RequestId a = held.submit();
        held.started(1);
        const RequestId b = held.submit(), c = held.submit();
        held.service->stop();
        check(held.service->busy() && !held.submit(), "S2-06: stop() comes back while the worker is held, and accepts nothing");
        check(held.next(b, MathStatus::Cancelled) && held.next(c, MathStatus::Cancelled) && held.nothing(),
              "S2-06: waiting requests are Cancelled");
        std::atomic<bool> ended{false};
        std::thread end([&] { held.worker.join(); ended = true; });
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        check(!ended, "S2-06: the worker has not left the engine");
        held.go(1);
        end.join();
        check(held.next(a, MathStatus::Success) && held.nothing() && !held.service->busy() && held.engine.evaluated == 1,
              "S2-06: the running request has its result, no other one started");
        held.service.reset();
        held.service = std::make_unique<MathService>(std::vector<IMathEngine*>{&held.engine});   // for ~Held()
    }
    {   // The same with close(): the client is gone at once, the worker goes on.
        Held held;
        held.submit();
        held.started(1);
        held.submit();
        held.service->close(held.client);
        check(held.nothing(), "S2-06: nothing after close()");
        held.client = held.service->open();
        const RequestId next = held.submit();
        held.go(Held::kAll);
        held.idle();
        check(held.next(next, MathStatus::Success) && held.nothing() && held.engine.evaluated == 2,
              "S2-06: the next client is served, the closed one gets nothing");
    }
    {   // S3-05: what a limit of time means. An engine with steps stops, one without goes on.
        ScriptedEngine engine;
        MathService service({&engine});
        const ClientId client = service.open();
        auto request = thirdRequest();
        request.client = client;
        request.context.limits.timeMs = 1;
        MathResult result;
        engine.answer = [] {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            return success(Values{{exactAnswer("7")}});
        };
        service.submit(request);
        service.runOne();
        check(service.poll(client, result) && result.status == MathStatus::Success,
              "S3-05: the service makes no Timeout of an answer that came late");
        engine.answer = [] { return refusal(MathErrorCode::Timeout); };
        service.submit(request);
        service.runOne();
        check(service.poll(client, result) && result.diagnostics.code == MathErrorCode::Timeout && !service.busy(),
              "S3-05: an engine that stops itself gives Timeout, and the worker is free");
    }
}

static void serviceEngines() {
    ScriptedEngine first, second;
    MathService service({&first, &second});
    const ClientId client = service.open();
    const auto run = [&](EvaluationRequest request) {
        request.client = client;
        MathResult result;
        const RequestId id = service.submit(std::move(request));
        service.runOne();
        check(id && service.poll(client, result) && result.id == id && result.client == client,
              "one result for one request");
        return result;
    };
    const auto calls = [&](MathResult (*reply)(), bool* other = nullptr) {
        first.answer = reply;
        second.evaluated = 0;
        const auto result = run(thirdRequest());
        if (other) *other = second.evaluated > 0;
        return result;
    };
    bool other = false;
    auto result = calls([] { return success(Values{{exactAnswer("5")}}); }, &other);
    check(result.status == MathStatus::Success && !other && !result.diagnostics.alternativeMethod,
          "the first engine is enough");
    result = calls([] { return refusal(MathErrorCode::UnsupportedOperation); }, &other);
    check(result.status == MathStatus::Success && other && !result.diagnostics.alternativeMethod,
          "an engine without the operation is passed over");
    for (const auto reply : {+[] { return refusal(MathErrorCode::EngineFailure); },
                             +[] { return refusal(MathErrorCode::ConvergenceFailure); }}) {
        result = calls(reply, &other);
        check(result.status == MathStatus::Success && other && result.diagnostics.alternativeMethod,
              "another engine answers after a failure, and the result says so");
    }
    for (const auto reply : {+[] { return refusal(MathErrorCode::DivisionByZero); },
                             +[] { return refusal(MathErrorCode::Timeout); },
                             +[] { return refusal(MathErrorCode::ParseError); }}) {
        result = calls(reply, &other);
        check(result.status == statusOf(result.diagnostics.code) && result.status != MathStatus::Success && !other,
              "a failure that another engine cannot change is the answer");
    }
    result = calls([]() -> MathResult { throw std::bad_alloc(); }, &other);
    check(result.diagnostics.code == MathErrorCode::OutOfMemory && !other, "no memory in an engine");
    result = calls([]() -> MathResult { throw 1; }, &other);
    check(result.diagnostics.code == MathErrorCode::InternalFailure && !other, "an exception does not get out");
    for (const auto reply : {+[] { return MathResult{}; }, +[] { return success(Values{}); },
                             +[] { return success(RootSet{}); },
                             +[] { MathResult r; r.status = MathStatus::Cancelled;
                                   r.diagnostics.code = MathErrorCode::None; return r; }}) {
        result = calls(reply, &other);
        check(result.status == MathStatus::InternalError && result.payload.index() == 0 && !other,
              "a result that breaks a rule is not published");
    }
    result = calls([] { return success(Values{{exactAnswer(std::string(3u << 20, '7').c_str())}}); });
    check(result.diagnostics.code == MathErrorCode::ResultTooLarge, "a result over the budget is not published");
    result = calls([] { auto r = refusal(MathErrorCode::InvalidDomain);
                        r.diagnostics.text.assign(3u << 20, 'x'); return r; });
    check(result.diagnostics.code == MathErrorCode::InvalidDomain && result.diagnostics.text.empty(),
          "a reason that is too long leaves its code");

    second.answer = [] { return refusal(MathErrorCode::UnsupportedOperation); };
    result = calls([] { return refusal(MathErrorCode::EngineFailure); }, &other);
    check(result.diagnostics.code == MathErrorCode::EngineFailure && other, "the engine that tried gives the reason");
    second.answer = [] { return refusal(MathErrorCode::ConvergenceFailure); };
    result = calls([] { return refusal(MathErrorCode::UnsupportedOperation); });
    check(result.diagnostics.code == MathErrorCode::ConvergenceFailure, "also when it was not the first");
    result = calls([] { return refusal(MathErrorCode::ConvergenceFailure); }, &other);
    const bool failed = other && result.status == statusOf(MathErrorCode::ConvergenceFailure) &&
                        result.payload.index() == 0;
    second.answer = [] { return refusal(MathErrorCode::UnsupportedOperation); };
    result = calls([] { return refusal(MathErrorCode::UnsupportedOperation); }, &other);
    check(failed && other && result.diagnostics.code == MathErrorCode::UnsupportedOperation &&
              result.payload.index() == 0,
          "when every engine refuses, the one result is a refusal");

    // Every operation goes to its own ability, of the first engine that has it.
    second.abilities = true;
    first.answer = second.answer = [] { return refusal(MathErrorCode::InvalidDomain); };
    first.transformed = 0;
    const auto e = frozenThird();
    SampleOp sample;
    sample.expression = e;
    sample.range = {0, 1, 5};
    run(ask(TransformOp{AlgebraTransform::Simplify, e}));
    run(ask(SolveOp{{{e, e}}, {"x"}}));
    run(ask(DerivativeOp{e, "x", {}}));
    run(ask(IntegralOp{e, "x", {}, {}}));
    run(ask(sample));
    check(first.transformed == 1 && !second.transformed && second.solved == 1 && second.differentiated == 1 &&
              second.integrated == 1 && second.sampled == 1 && !first.solved && !first.sampled,
          "each operation reaches its ability");
    first.evaluated = 0;
    check(run(ask(EvaluateOp{})).diagnostics.code == MathErrorCode::InvalidRequest && !first.evaluated,
          "an invalid request does not reach an engine");
    MathService none({});
    auto request = thirdRequest();
    request.client = none.open();
    none.submit(std::move(request));
    none.runOne();
    check(none.poll(1, result) && result.diagnostics.code == MathErrorCode::UnsupportedOperation,
          "without an engine nothing is supported");
}

// The decimal point of the program is not the one of a number in a result.
static void localeTests() {
    const auto accepted = [] {
        const auto decimal = [](const std::string& text) {
            Answer answer = exactAnswer("7");
            answer.approximate = MathValue{node(EngineNodeKind::Decimal, text.c_str()), nullptr};
            answer.approximateText = text;
            return consistent(ask(EvaluateOp{frozenThird()}), success(Values{{answer}}));
        };
        const std::string small = "0." + std::string(400, '0') + "1", large = "1" + std::string(400, '0');
        bool ok = true;
        for (const std::string& text : {std::string("0.5"), std::string("-12.25"), std::string("1.5e-30"),
                                        std::string("1.7976931348623157e308"), std::string("0.017976931348623157E+310"),
                                        std::string("17976931348623157.0e292"), std::string("1.5e-99999999999999999999"), std::string("1.5e-999"),
                                        std::string("1.5e00000000000000000000000000308"), std::string("1.5e-0000000000000000000000002"),
                                        std::string("2.2250738585072014e-308"), std::string("4.9e-324"),
                                        small, small + "e400", large + ".5e-200", std::string("0.0e999")})
            ok = ok && decimal(text);
        for (const std::string& text : {std::string("0,5"), std::string("1.8e308"), std::string("1.7976931348623159e308"),
                                        std::string("1.5e00000000000000000000000000309"), std::string("0.18e309"),
                                        std::string("1.5e999"), std::string("1.5e99999999999999999999"),
                                        std::string(".5"), std::string("5."), std::string("1.5e"), std::string("+1.5"),
                                        std::string("1.5 "), std::string("0x1.8"), std::string("nan"), large + ".5"})
            ok = ok && !decimal(text);
        return ok;
    };
    check(accepted(), "the texts of a decimal number");
    const std::string before = std::setlocale(LC_ALL, nullptr);
    const char* found = nullptr;
    for (const char* name : {"de_DE.UTF-8", "de_DE.utf8", "de_DE", "ru_RU.UTF-8", "ru_RU.utf8", "ru_RU", "German"})
        if (!found) found = std::setlocale(LC_ALL, name);
    const bool comma = found && *std::localeconv()->decimal_point == ',';
    if (comma) check(accepted(), "the same with a decimal comma in the locale");
    std::setlocale(LC_ALL, before.c_str());
    if (!comma) std::printf("no locale with a decimal comma here: not tested\n");
}

// ── Stage 1 of the acceptance plan ──────────────────────────────────────
// S1-T01 .. S1-T12 are the "Required tests" of its section 2.

static void expressionBounds() {
    const auto e = frozenThird();
    // Frozen with the usual limits and measured again with those of the request.
    const auto judged = [](const vpam::NodePtr& tree, uint16_t nodes, uint16_t depth) {
        auto request = ask(EvaluateOp{freeze(*tree).expression});
        request.context.limits.inputNodes = nodes;
        request.context.limits.inputDepth = depth;
        const auto code = validate(request);
        const auto again = freeze(*tree, request.context.limits);
        return again.error == code && !again.expression == (code != MathErrorCode::None)
                   ? code : MathErrorCode::InternalFailure;
    };
    const auto wide = uint16_t(limits::kMaxTreeNodes), deep = uint16_t(limits::kMaxTreeDepth);
    SampleOp sample;
    sample.range = {0, 1, 3};
    check(validate(ask(DerivativeOp{})) == MathErrorCode::InvalidRequest &&
              validate(ask(IntegralOp{})) == MathErrorCode::InvalidRequest &&
              validate(ask(IntegralOp{{}, "x", e, e})) == MathErrorCode::InvalidRequest &&
              validate(ask(sample)) == MathErrorCode::InvalidRequest,
          "S1-T01: a derivative, an integral and a curve need an expression");

    const auto rows = [](int count) {
        auto out = vpam::makeRow();
        for (int i = 1; i < count; ++i) out = row(std::move(out));
        return out;
    };
    check(judged(rows(6), wide, 2) == MathErrorCode::None &&
              judged(rows(7), wide, 2) == MathErrorCode::InputTooLarge,
          "S1-T02: at most 2 * inputDepth + 2 nodes one inside another");
    check(judged(third(), wide, 2) == MathErrorCode::None &&
              judged(third(), wide, 1) == MathErrorCode::InputTooLarge,
          "S1-T02: a request has its own inputDepth");

    const auto signs = [](int count) {
        auto out = vpam::makeRow();
        for (int i = 0; i < count; ++i)
            static_cast<vpam::NodeRow*>(out.get())->appendChild(vpam::makeOperator(vpam::OpKind::Sub));
        return out;
    };
    check(judged(signs(6), 3, deep) == MathErrorCode::None &&
              judged(signs(7), 3, deep) == MathErrorCode::InputTooLarge,
          "S1-T03: at most 2 * inputNodes signs");
    // Three rows, the fraction and two numbers.
    check(judged(third(), 6, deep) == MathErrorCode::None &&
              judged(third(), 5, deep) == MathErrorCode::InputTooLarge,
          "S1-T03: a request has its own inputNodes");
}

static void numberBoundaries() {
    char largest[400];
    std::snprintf(largest, sizeof largest, "%.0f", DBL_MAX);
    const std::string negative = std::string("-") + largest;
    check(requested(nearly(largest, DBL_MAX)) && requested(nearly(negative.c_str(), -DBL_MAX)) &&
              !requested(nearly(largest, -DBL_MAX)) && !requested(nearly(largest, INFINITY)) &&
              !requested(nearly(largest, NAN)) && !requested(noScalar(largest)),
          "S1-T04: the largest double is a value, an infinity is not");

    // INT64_MAX * 2 does not fit, and wrapped it would be -2.
    auto doubled = exactly("9223372036854775807", INT64_MAX);
    doubled.scalar.outer = 2;
    auto wrapped = exactly("-2", INT64_MAX);
    wrapped.scalar.outer = 2;
    check(!requested(doubled) && !requested(wrapped),
          "S1-T05: a product over 64 bits is another number");
    check(requested(exactly("-1", -1)) && !requested(exactly("-1", 1, -1)) && !requested(exactly("1", -1, -1)) &&
              !requested(exactly("0", 0, 0)) && !requested(exactly("-1", 1, INT64_MIN)),
          "S1-T05: the denominator of an exact scalar is positive");

    const std::string tiny = "3/1" + std::string(324, '0');
    check(requested(nearly(tiny.c_str(), 5e-324)) && !requested(nearly(tiny.c_str(), 2e-323)) &&
              !requested(nearly(tiny.c_str(), -5e-324)),
          "S1-T06: a fraction near the smallest double");
    const auto moved = [](int steps) {
        double value = 1.0 / 3;
        for (int i = 0; i < std::abs(steps); ++i) value = std::nextafter(value, steps < 0 ? 0.0 : 1.0);
        return requested(nearly("1/3", value));
    };
    check(moved(0) && moved(1) && moved(-1) && !moved(8) && !moved(-8),
          "S1-T06: a rounded scalar is right to a few units in the last place");
}

static void fieldBoundaries() {
    const auto e = frozenThird();
    const auto digits = [&](uint8_t count) {
        auto request = ask(EvaluateOp{e});
        request.context.digits = count;
        return validate(request);
    };
    check(digits(1) == MathErrorCode::None && digits(15) == MathErrorCode::None &&
              digits(0) == MathErrorCode::InvalidRequest && digits(16) == MathErrorCode::InvalidRequest &&
              digits(255) == MathErrorCode::InvalidRequest,
          "S1-T07: from 1 to 15 digits");
    bool refused = true;
    for (auto field : {&EvaluationLimits::inputNodes, &EvaluationLimits::inputDepth,
                       &EvaluationLimits::resultNodes, &EvaluationLimits::resultDepth}) {
        auto request = ask(EvaluateOp{e});
        request.context.limits.*field = 0;
        refused = refused && validate(request) == MathErrorCode::InvalidRequest;
    }
    check(refused, "S1-T07: zero nodes or no depth is not 'no limit'");

    SampleOp curve;
    curve.expression = e;
    curve.range = {0, 1, 3};
    auto grid = curve;
    grid.secondVariable = "y";
    grid.secondRange = {0, 1, 3};
    auto same = grid;
    same.secondVariable = same.variable;
    check(validate(ask(grid)) == MathErrorCode::None && validate(ask(same)) == MathErrorCode::InvalidRequest,
          "S1-T07: a grid has two different variables");

    const double inf = std::numeric_limits<double>::infinity(), nan = std::nan("");
    bool finite = true;
    for (const double bad : {nan, inf, -inf})
        for (int place = 0; place < 4; ++place) {
            auto op = grid;
            auto& range = place < 2 ? op.range : op.secondRange;
            (place % 2 ? range.to : range.from) = bad;
            finite = finite && validate(ask(op)) == MathErrorCode::InvalidRequest;
        }
    check(finite, "S1-T08: both ends of a range are finite");
    const auto tolerance = [&](double value) {
        auto op = curve;
        op.tolerance = value;
        return validate(ask(op));
    };
    check(tolerance(0) == MathErrorCode::None && tolerance(0.1) == MathErrorCode::None &&
              tolerance(-0.1) == MathErrorCode::InvalidRequest && tolerance(nan) == MathErrorCode::InvalidRequest &&
              tolerance(inf) == MathErrorCode::InvalidRequest,
          "S1-T08: a tolerance is finite and not negative");
    const auto points = [&](uint16_t count) {
        auto op = curve;
        op.range.points = count;
        return validate(ask(op));
    };
    check(points(2) == MathErrorCode::None && points(0) == MathErrorCode::InvalidRequest &&
              points(1) == MathErrorCode::InvalidRequest,
          "S1-T08: a curve has at least two points");
}

static void treeBoundaries() {
    using K = EngineNodeKind;
    const auto ok = [](EngineResultNode tree) {
        Answer answer;
        answer.exact = MathValue{std::move(tree), nullptr};
        answer.exactText = "?";
        return consistent(ask(EvaluateOp{frozenThird()}), success(Values{{std::move(answer)}}));
    };
    const auto one = integer("1").tree;
    const auto terms = [&](size_t count) {
        return node(K::Add, "", std::vector<EngineResultNode>(count, one));
    };
    check(ok(terms(limits::kMaxResultNodes - 1)) && !ok(terms(limits::kMaxResultNodes)),
          "S1-T10: the sum counts as a node beside its terms");
    check(ok(node(K::Add, "", {one, one})) && !ok(node(K(99))) && !ok(node(K::Add, "", {one, node(K(99))})),
          "S1-T12: a kind without a name is not a node");
}

// Runs in a copy of the program, which may end by std::terminate(). 0: all is right.
static int inChild(const std::function<int()>& test) {
    std::fflush(nullptr);
    const pid_t child = fork();
    if (child < 0) return -1;
    if (child == 0) {
        const rlimit none{0, 0};
        setrlimit(RLIMIT_CORE, &none);   // the end is expected here, no core file
        _exit(test());
    }
    int status = 0;
    if (waitpid(child, &status, 0) != child) return -1;
    return WIFEXITED(status) ? WEXITSTATUS(status) : 1000 + WTERMSIG(status);
}
static void survives(const std::function<int()>& test, const char* what) {
    const int code = inChild(test);
    if (code > 1000) std::printf("  ended by signal %d\n", code - 1000);
    else if (code) std::printf("  ended with code %d\n", code);
    check(code == 0, what);
}

// Memory may end at every allocation of a check too. validate() and consistent() are
// noexcept, so a bad_alloc that leaves them ends the program. A check that needs no
// memory passes as well.
static void checksWithoutMemory() {
    constexpr long kMost = 1000;
    allocationsLeft = 0;
    bool caught = false;
    try {
        const std::string text(40, '1');
        caught = text.empty();
    } catch (const std::bad_alloc&) {
        caught = true;
    }
    allocationsLeft = -1;
    check(caught, "S1-T06: the memory of a std::string can end in this test");

    auto large = ask(EvaluateOp{frozenThird()});
    large.context.variables.values = {nearly("100000000000000000000", 1e20)};
    check(validate(large) == MathErrorCode::None, "S1-T06: a long number is a valid variable");
    survives([&] {
        for (long limit = 0; limit < kMost; ++limit) {
            allocationsLeft = limit;
            const auto code = validate(large);
            allocationsLeft = -1;
            if (code == MathErrorCode::None) return 0;
            if (code != MathErrorCode::OutOfMemory) return 2;   // the request is not wrong
        }
        return 3;
    }, "S1-T06: validate() without memory is OutOfMemory");

    Answer decimal = exactAnswer("7");
    decimal.approximate = MathValue{node(EngineNodeKind::Decimal, "3.14159265358979323846"), nullptr};
    decimal.approximateText = "3.14159265358979323846";
    const auto request = ask(EvaluateOp{frozenThird()});
    const auto result = success(Values{{decimal}});
    check(consistent(request, result), "S1-T09: a long decimal is a valid result");
    survives([&] {
        for (long limit = 0; limit < kMost; ++limit) {
            allocationsLeft = limit;
            const bool good = consistent(request, result);
            allocationsLeft = -1;
            if (good) return 0;
        }
        return 3;
    }, "S1-T09: consistent() without memory is false");

    // One result, whatever allocation of the worker fails.
    const auto served = [](const EvaluationRequest& asked, const Answer& answer) {
        for (long limit = 0; limit < kMost; ++limit) {
            ScriptedEngine engine;
            engine.answer = [&] { return success(Values{{answer}}); };
            MathService service({&engine});
            auto copy = asked;
            copy.client = service.open();
            const ClientId client = copy.client;
            const RequestId id = service.submit(std::move(copy));
            allocationsLeft = limit;
            const bool ran = service.runOne();
            allocationsLeft = -1;
            MathResult out, more;
            if (!ran || !service.poll(client, out) || out.id != id || service.poll(client, more)) return 4;
            if (out.status == MathStatus::Success) return 0;
            const auto code = out.diagnostics.code;
            const bool memory = out.status == MathStatus::ResourceLimit && code == MathErrorCode::OutOfMemory;
            if (!memory) return 5;
        }
        return 3;
    };
    survives([&] { return served(large, exactAnswer("7")); },
             "S1-T09: a request that cannot be checked without memory gives one OutOfMemory");
    survives([&] { return served(request, decimal); },
             "S1-T09: a result that cannot be checked without memory gives one OutOfMemory");
    survives([&] { return served(large, decimal); }, "S1-T09: so has a request where both need memory");
    survives([&] {
        for (long limit = 0; limit < kMost; ++limit) {
            allocationsLeft = limit;
            const auto fault = faultOf(request, result);
            allocationsLeft = -1;
            if (fault == MathErrorCode::None) return limit ? 0 : 6;
            if (fault != MathErrorCode::OutOfMemory) return 2;
        }
        return 3;
    }, "S1-T09: a result that could not be checked is not blamed on the engine");
    auto wrong = result;
    wrong.completeness = Completeness::Partial;
    check(faultOf(request, wrong) == MathErrorCode::InternalFailure && !consistent(request, wrong),
          "S1-T09: a wrong result is");
    // A copy that failed leaves a variant without a value, and std::visit() throws on it.
    survives([&] {
        auto broken = result;
        const Values source{{decimal}};
        allocationsLeft = 0;
        try {
            broken.payload.emplace<Values>(source);
        } catch (const std::bad_alloc&) {
        }
        allocationsLeft = -1;
        if (!broken.payload.valueless_by_exception()) return 7;
        return withinResultBudget(broken, UINT32_MAX) || consistent(request, broken) ? 8 : 0;
    }, "S1-T09: a payload without a value is not a result");
}

// Every operation, with contents that need memory to be checked. The service stays the
// same: what a failure leaves behind would be seen by the request after it.
static void operationsWithoutMemory() {
    using K = EngineNodeKind;
    const auto e = frozenThird();
    const std::string digits(120, '7');
    const auto longer = [&](EngineNodeKind kind, std::string text) { return node(kind, text.c_str()); };
    quantity::Value metre;
    metre.coefficient = digits;
    metre.dimension.powers[0] = 1;
    metre.meaning = units::UnitId(1);
    const auto owned = std::make_shared<const quantity::Value>(metre);

    Answer sum;
    sum.exact = MathValue{node(K::Add, "", {longer(K::Integer, digits), node(K::Pi)}), owned};
    sum.approximate = MathValue{longer(K::Decimal, "3." + digits), owned};
    sum.exactText = digits + "+pi";
    sum.approximateText = "3." + digits;
    const auto one = success(Values{{sum}});
    RootSet periodic;
    periodic.kind = SolutionSetKind::Periodic;
    periodic.exactText = digits;
    periodic.families.resize(2);
    for (auto& family : periodic.families) {
        family.variable = family.lhs = "x";
        family.degrees = true;
        family.binderScope = 5;
        family.offset = family.period = digits;
        family.offsetValue = longer(K::Integer, digits);
        // 7 - pi: that it is positive has to be calculated.
        family.periodValue = node(K::Add, "", {longer(K::Integer, "7"), node(K::Neg, "", {node(K::Pi)})});
    }
    RootSet pair;
    pair.kind = SolutionSetKind::Solutions;
    pair.groups.resize(3);
    for (auto& group : pair.groups)
        for (const char* name : {"x", "a_long_name_of_an_unknown"}) {
            StructuredSolution root;
            root.variable = name;
            root.exactText = digits;
            root.exactValue = longer(K::Integer, digits);
            root.approximateText = "7.7e+119";
            group.values.push_back(root);
        }
    SampleOp curve;
    curve.expression = e;
    curve.range = {0, 1, 3};
    curve.findBreaks = false;
    auto plane = curve;
    plane.secondVariable = "a_long_name_of_an_unknown";
    plane.secondRange = {0, 1, 2};
    SampleGrid grid;
    grid.rows = 2;
    grid.columns = 3;
    grid.xTo = grid.yTo = 1;
    grid.values = {1, 2, 3, 4, 5, 6};

    const struct { const char* what; Operation operation; MathResult result; } cases[] = {
        {"Evaluate", EvaluateOp{e}, one},
        {"Transform", TransformOp{AlgebraTransform::Factor, e}, one},
        {"Solve, families", SolveOp{{{e, e}}, {"x"}}, success(periodic)},
        {"Solve, a system", SolveOp{{{e, e}, {e, e}}, {"x", "a_long_name_of_an_unknown"}}, success(pair)},
        {"Derivative", DerivativeOp{e, "a_long_name_of_an_unknown", e}, one},
        {"Integral", IntegralOp{e, "a_long_name_of_an_unknown", e, e}, one},
        {"Sample", curve, success(Samples{{0, .5, 1}, {1, 2, 3}, {}})},
        {"Sample, a grid", plane, success(grid)}};
    for (const auto& c : cases) {
        auto request = ask(c.operation);
        auto rational = nearly((digits + "/" + std::string(110, '3')).c_str(), 0);
        rational.scalar.approxVal = 7.0 / 3 * 1e10;   // 0.777.. * 10^120 / (0.333.. * 10^110)
        auto length = noScalar("");
        length.name = 'B';
        length.quantity = owned;
        request.context.variables.values = {rational, length};
        check(validate(request) == MathErrorCode::None && consistent(request, c.result),
              (std::string("S1-T09: a request and its result: ") + c.what).c_str());
        survives([&] {
            ScriptedEngine engine;
            engine.abilities = true;
            engine.answer = [&] { return c.result; };
            MathService service({&engine});
            const ClientId client = service.open();
            // 0 an error of memory, 1 the result, anything else is wrong.
            const auto served = [&](long limit) {
                auto copy = request;
                copy.client = client;
                const RequestId id = service.submit(std::move(copy));
                allocationsLeft = limit;
                const bool ran = service.runOne();
                allocationsLeft = -1;
                MathResult out, more;
                if (!id || !ran || !service.poll(client, out) || out.id != id || service.poll(client, more) ||
                    service.busy())
                    return 4;
                if (out.status == MathStatus::Success)
                    return out.payload.index() == c.result.payload.index() ? 1 : 5;
                return out.diagnostics.code == MathErrorCode::OutOfMemory && out.payload.index() == 0 ? 0 : 6;
            };
            if (served(-1) != 1) return 7;
            const long before = blocks;
            for (long limit = 0; limit < 5000; ++limit) {
                const int one = served(limit);
                if (one > 1) return one;
                if (blocks != before) return 8;
                if (one == 1) return limit > 2 ? 0 : 9;   // the cases must need memory
                if (served(-1) != 1) return 10;
                if (blocks != before) return 11;
            }
            return 3;
        }, (std::string("S1-T09: one result, whatever allocation fails, and nothing is left: ") + c.what).c_str());
    }
}

// Between submit() and the calculation everything the request was made from is gone.
static void submittedSnapshot() {
    struct Reader final : IMathEngine {
        std::string tree;
        VariableSnapshot variables;
        const char* name() const override { return "reader"; }
        MathResult evaluate(const EvaluateOp& op, const EvaluationContext& context) override {
            tree = vpam::dumpTree(op.expression.get());
            variables = context.variables;
            return success(Values{{exactAnswer("7")}});
        }
        MathResult transform(const TransformOp&, const EvaluationContext&) override { return {}; }
    } engine;
    MathService service({&engine});
    auto authored = third();
    const std::string before = vpam::dumpTree(authored.get());
    auto variables = std::make_unique<VariableSnapshot>();
    variables->values = {exactly("1/3", 1, 3)};
    EvaluationRequest request;
    request.client = service.open();
    request.operation = EvaluateOp{freeze(*authored).expression};
    request.context.variables = *variables;
    const ClientId client = request.client;
    const RequestId id = service.submit(std::move(request));

    static_cast<vpam::NodeRow*>(authored.get())->appendChild(vpam::makeNumber("7"));
    const bool changed = vpam::dumpTree(authored.get()) != before;
    authored.reset();
    variables->values[0].exactText = "7";
    variables->values[0].scalar.num = 7;
    variables->values[0].scalar.den = 1;
    variables->values.clear();
    variables.reset();

    MathResult result;
    const bool ran = id && service.runOne() && service.poll(client, result) && result.id == id &&
                     result.status == MathStatus::Success;
    const auto& values = engine.variables.values;
    check(changed && ran && engine.tree == before, "S1-T11: a submitted expression stays as it was");
    check(values.size() == 1 && values[0].name == 'A' && values[0].exactText == "1/3" &&
              values[0].scalarIsExact && values[0].scalar.num == 1 && values[0].scalar.den == 3,
          "S1-T11: a submitted variable stays as it was");
}

int main() {
    freezeTests();
    ownershipTests();
    requestTests();
    statusTests();
    answerTests();
    shapeTests();
    rootTests();
    sampleTests();
    scalarMatrix();
    familyMatrix();
    nodeMatrix();
    numberBounds();
    localeTests();
    enumMatrix();
    requestMatrix();
    quantityMatrix();
    budgetTests();
    stepsTests();
    serviceQueue();
    serviceStop();
    serviceEnd();
    serviceAcceptance();
    serviceEngines();
    expressionBounds();
    numberBoundaries();
    fieldBoundaries();
    treeBoundaries();
    submittedSnapshot();
    checksWithoutMemory();
    operationsWithoutMemory();
    {
        EchoEngine engine;
        MathService service({&engine});
        std::thread worker([&] { service.work(); });
        const auto settle = [&] { while (service.busy()) std::this_thread::yield(); };
        servicecontract::run(service, settle, thirdRequest, check);
        servicecontract::race(service, settle, thirdRequest, check);
        service.stop();
        worker.join();
    }
    std::printf("%d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}
