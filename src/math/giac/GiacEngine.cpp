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

// GiacEngine.cpp — GIAC-A01 production seam implementation.
// Owns THE giac::context (see GiacEngine.h contract). Compiled for firmware,
// emulator_pc and the host harness; everything Giac-typed stays in this TU.

#include <algorithm>
#include <cctype>
#include <cmath>
#include <complex>
#include <cstring>
#include <deque>
#include <exception>
#include <new>
#include <stdexcept>
#include <sstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <chrono>
#include <array>
#if defined(ARDUINO) && !defined(NATIVE_SIM)
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#endif

#include "config.h"
#include "gen.h"
#include "global.h"
#include "identificateur.h"
#include "prog.h"    // cas_setup
#include "subst.h"   // subst, _simplify
#include "derive.h"  // derive
#include "intg.h"    // _integrate: registered command semantics
#include "unary.h"   // unary_function_ptr/_eval full types (result tree walk)
#include "solve.h"   // has_num_coeff
#include "numos_periodic.h"
#include "sym2poly.h"
#include "usual.h"
#include "lin.h"
#include "series.h"
#include "rpn.h"


#include "math/giac/GiacEngine.h"
#include "math/giac/GiacEngineInternal.h"
#include "math/api/MathNames.h"
#include "math/giac/EngineContracts.h"
#include "math/tutor/RetainedBytes.h"
#include "Config.h"

#if NUMOS_PRODUCTION_DEMO_PROFILE
#include "demo/DemoLiveness.h"
#endif

namespace giac {
extern const unary_function_ptr * const at_logb;
// Not exposed by this snapshot's headers; defined in the lexer TU (same
// forward declarations GiacBridge.cpp has always used).
void check_browser_functions();
void lexer_localization(int lang, const context* contextptr);
}

namespace numos {

const char* engineFallbackReasonName(EngineFallbackReason reason) {
    switch (reason) {
        case EngineFallbackReason::None: return "none";
        case EngineFallbackReason::DepthLimit: return "depth_limit";
        case EngineFallbackReason::NodeLimit: return "node_limit";
        case EngineFallbackReason::ListLimit: return "list_limit";
        case EngineFallbackReason::SetLimit: return "set_limit";
        case EngineFallbackReason::MatrixDimensions: return "matrix_dimensions";
        case EngineFallbackReason::MatrixNotRectangular: return "matrix_not_rectangular";
        case EngineFallbackReason::PiecewiseBranchLimit: return "piecewise_branch_limit";
        case EngineFallbackReason::CyclicStructure: return "cyclic_structure";
        case EngineFallbackReason::UnsupportedType: return "unsupported_type";
        case EngineFallbackReason::UnsupportedSubtype: return "unsupported_subtype";
        case EngineFallbackReason::UnsupportedFunction: return "unsupported_function";
        case EngineFallbackReason::MalformedTypedStructure: return "malformed_typed_structure";
        case EngineFallbackReason::AstConversionFailed: return "ast_conversion_failed";
        case EngineFallbackReason::RenderedSizeLimit: return "rendered_size_limit";
    }
    return "unknown";
}

// ---------------------------------------------------------------------------
// Engine state
// ---------------------------------------------------------------------------

struct GiacEngine::State {
    giac::context* ctx = nullptr;
    std::string lastInitError;
};

namespace {

StructuredResultDiagnostics g_structuredDiagnostics;

#ifdef NATIVE_SIM
GiacRuntimeDiagnostics g_runtimeDiagnostics;
#endif

const void* g_conversionPath[enginecontract::kMaxResultDepth + 1]{};
int g_conversionPathCount = 0;

struct ConversionPathGuard {
    bool pushed = false;
    explicit ConversionPathGuard(const void* identity) {
        if (identity && g_conversionPathCount <= enginecontract::kMaxResultDepth) {
            g_conversionPath[g_conversionPathCount++] = identity;
            pushed = true;
        }
    }
    ~ConversionPathGuard() {
        if (pushed) --g_conversionPathCount;
    }
};

// Mirrors the historical GiacBridge initGiac() configuration so the shared
// context behaves identically for the UART path during the transition.
void configureContext(giac::context* ctx) {
    giac::xcas_mode(0, ctx);
    giac::approx_mode(false, ctx);
    giac::complex_mode(false, ctx);
    giac::complex_variables(false, ctx);
    giac::i_sqrt_minus1(1, ctx);
    giac::withsqrt(true, ctx);
    giac::eval_level(ctx) = 1;
    giac::step_infolevel(ctx) = 0;
    giac::language(0, ctx);
    giac::check_browser_functions();
    giac::lexer_localization(0, ctx);
    giac::cas_setup(giac::makevecteur(0, 0, 0, 1, 0), ctx);
}

// The one lock over the context, the values of Giac that a CompiledExpression keeps
// (they count their owners without a lock) and everything in this file. It is never
// destroyed, because a handle in a static object may be destroyed after it.
std::recursive_mutex& contextMutex() {
    static auto* mutex = new std::recursive_mutex;
    return *mutex;
}
using ContextLock = std::lock_guard<std::recursive_mutex>;

int g_printDigits = 12;   // see GiacEngine::Session

// Around printing only: with more than 14 digits evalf() would leave the doubles.
struct PrintDigits {
    giac::context* ctx;
    int before;
    explicit PrintDigits(giac::context* c) : ctx(c), before(giac::decimal_digits(c)) {
        giac::decimal_digits(g_printDigits, ctx);
    }
    ~PrintDigits() { giac::decimal_digits(before, ctx); }
    PrintDigits(const PrintDigits&) = delete;
    PrintDigits& operator=(const PrintDigits&) = delete;
};

// Takes the lock, then the RAII reentrancy gate: engine calls made while another call
// of this task is on the stack observe entered()==false and are rejected.
struct CallGuard {
    ContextLock lock;
    bool& flag;
    bool ok;
    explicit CallGuard(bool& f) : lock(contextMutex()), flag(f), ok(!f) {
        if (ok) {
            flag = true;
#if NUMOS_PRODUCTION_DEMO_PROFILE
            numos::demo::suspendUiLoopWatchdogForGiac();
#endif
        }
    }
    ~CallGuard() {
        if (ok) {
#if NUMOS_PRODUCTION_DEMO_PROFILE
            numos::demo::resumeUiLoopWatchdogAfterGiac();
#endif
            flag = false;
        }
    }
    bool entered() const { return ok; }
};

// An exception leaves Giac in the middle of its work: with complex_mode() on, or with a value
// for a name of its own whose text is already freed. Both would spoil the next request.
class ContextKeeper {
public:
    explicit ContextKeeper(giac::context* ctx)
        : _ctx(ctx), _exceptions(std::uncaught_exceptions()) {
        for (size_t i = 0; i < std::size(kSwitches); ++i) _switches[i] = ctx->globalptr->*kSwitches[i];
        for (size_t i = 0; i < std::size(kNumbers); ++i) _numbers[i] = ctx->globalptr->*kNumbers[i];
        if (!ctx->tabptr) return;
        for (const auto& entry : *ctx->tabptr) _names.push_back(entry.first);
    }
    ~ContextKeeper() {
        if (std::uncaught_exceptions() <= _exceptions) return;
        for (size_t i = 0; i < std::size(kSwitches); ++i) _ctx->globalptr->*kSwitches[i] = _switches[i];
        for (size_t i = 0; i < std::size(kNumbers); ++i) _ctx->globalptr->*kNumbers[i] = _numbers[i];
        if (!_ctx->tabptr) return;
        // By the address: a name can be freed, so it is not compared with others.
        for (auto it = _ctx->tabptr->begin(); it != _ctx->tabptr->end();)
            it = std::find(_names.begin(), _names.end(), it->first) == _names.end() ? _ctx->tabptr->erase(it)
                                                                                     : std::next(it);
    }
    ContextKeeper(const ContextKeeper&) = delete;
    ContextKeeper& operator=(const ContextKeeper&) = delete;

private:
    using G = giac::global;
    // What the algorithms of Giac change for a while and set back at their end.
    static constexpr bool G::*kSwitches[] = {
        &G::_expand_re_im_, &G::_do_lnabs_, &G::_eval_abs_, &G::_eval_equaltosto_, &G::_integer_mode_,
        &G::_complex_mode_, &G::_escape_real_, &G::_complex_variables_, &G::_increasing_power_, &G::_approx_mode_,
        &G::_local_eval_, &G::_withsqrt_, &G::_all_trig_sol_, &G::_atan_tan_no_floor_, &G::_keep_acosh_asinh_,
        &G::_keep_algext_};
    static constexpr int G::*kNumbers[] = {
        &G::_xcas_mode_, &G::_calc_mode_, &G::_decimal_digits_, &G::_scientific_format_, &G::_angle_mode_,
        &G::_series_flags_, &G::_step_infolevel_, &G::_prog_eval_level_val, &G::_eval_level, &G::_max_sum_sqrt_,
        &G::_max_sum_add_};

    giac::context* _ctx;
    bool _switches[std::size(kSwitches)];
    int _numbers[std::size(kNumbers)];
    std::vector<const char*> _names;
    int _exceptions;
};

// Captures cout/cerr/logptr during parse+eval so parser and engine
// messages become MathEngineResult::diagnostic instead of leaking to the
// console (the legacy bridge does the same for [STEP_OUTPUT]).
struct DiagnosticCapture {
    giac::context* ctx;
    ContextKeeper keeper;   // the last to go, so it finds everything else put back
    std::ostringstream buf;
    std::streambuf* oldCout;
    std::streambuf* oldCerr;
    std::ostream* oldLog;
    explicit DiagnosticCapture(giac::context* c)
        : ctx(c),
          keeper(c),
          oldCout(std::cout.rdbuf(buf.rdbuf())),
          oldCerr(std::cerr.rdbuf(buf.rdbuf())),
          oldLog(giac::logptr(c)) {
        giac::logptr(&buf, c);
    }
    ~DiagnosticCapture() {
        giac::logptr(oldLog, ctx);
        std::cout.rdbuf(oldCout);
        std::cerr.rdbuf(oldCerr);
    }
    std::string text() const { return buf.str(); }
};

MathEngineResult rejectedReentrant() {
    MathEngineResult r;
    r.status = MathEngineStatus::Unsupported;
    r.diagnostic = "GiacEngine is non-reentrant: nested call rejected";
    return r;
}

// ---------------------------------------------------------------------------
// GIAC-B01: gen -> EngineResultNode structural walk. Bounded (depth + node
// budget) so a pathological result degrades to Unsupported, never recurses
// away. Every giac type stays inside this TU.
// ---------------------------------------------------------------------------

constexpr int kTreeMaxDepth = enginecontract::kMaxResultDepth;
constexpr int kTreeNodeBudget = enginecontract::kMaxResultNodes;
constexpr size_t kCalculusMaxSerializedLength =
    enginecontract::kMaxSourceBytes;
constexpr int kCalculusInputNodeBudget = enginecontract::kMaxTreeNodes;
constexpr int kCalculusMaxDepth = enginecontract::kMaxTreeDepth;

void genToNode(const giac::gen& g, giac::context* ctx,
               EngineResultNode& out, int depth, int& budget);

void childrenFromFeuille(const giac::gen& f, giac::context* ctx,
                         EngineResultNode& out, int depth, int& budget) {
    if (f.type == giac::_VECT) {
        out.children.resize(f._VECTptr->size());
        for (size_t i = 0; i < f._VECTptr->size(); ++i)
            genToNode((*f._VECTptr)[i], ctx, out.children[i], depth, budget);
    } else {
        out.children.resize(1);
        genToNode(f, ctx, out.children[0], depth, budget);
    }
}

bool countStructuredTreeBounded(const EngineResultNode& node,
                                uint16_t& count) {
    if (++count > enginecontract::kMaxResultNodes) return false;
    for (const auto& child : node.children) {
        if (!countStructuredTreeBounded(child, count)) return false;
    }
    return true;
}

bool enforceStructuredTreeNodeLimit(EngineResultNode& node) {
    uint16_t boundedCount = 0;
    if (countStructuredTreeBounded(node, boundedCount)) return true;
    node = EngineResultNode{};
    node.kind = EngineNodeKind::Unsupported;
    node.fallbackReason = EngineFallbackReason::NodeLimit;
    return false;
}

void recordStructuredTreeImpl(const EngineResultNode& node, uint16_t depth,
                              uint16_t& count) {
    ++count;
    g_structuredDiagnostics.maximumDepth =
        std::max(g_structuredDiagnostics.maximumDepth, depth);
    const unsigned kind = static_cast<unsigned>(node.kind);
    if (kind <= static_cast<unsigned>(EngineNodeKind::Unsupported))
        ++g_structuredDiagnostics.convertedByKind[kind];
    if (node.kind == EngineNodeKind::Unsupported) {
        ++g_structuredDiagnostics.fallbackCount;
        const unsigned reason = static_cast<unsigned>(node.fallbackReason);
        if (reason <= static_cast<unsigned>(EngineFallbackReason::RenderedSizeLimit))
            ++g_structuredDiagnostics.fallbackByReason[reason];
    }
    for (const auto& child : node.children)
        recordStructuredTreeImpl(child, static_cast<uint16_t>(depth + 1), count);
}

void recordStructuredTree(EngineResultNode& node) {
    // WHY: parents reserve their typed arity before child conversion. If the
    // global node budget expires mid-container, collapse the partial tree so
    // even the fallback object remains inside the hard cap.
    enforceStructuredTreeNodeLimit(node);
    uint16_t count = 0;
    recordStructuredTreeImpl(node, 0, count);
    g_structuredDiagnostics.maximumNodeCount =
        std::max(g_structuredDiagnostics.maximumNodeCount, count);
}

EngineFallbackReason firstFallbackReason(const EngineResultNode& node) {
    if (node.fallbackReason != EngineFallbackReason::None)
        return node.fallbackReason;
    for (const auto& child : node.children) {
        const auto reason = firstFallbackReason(child);
        if (reason != EngineFallbackReason::None) return reason;
    }
    return EngineFallbackReason::None;
}

bool relationName(const char* name) {
    for (const char* each : {"<", "<=", ">", ">=", "!="})
        if (std::strcmp(name, each) == 0) return true;
    return false;
}
bool logicName(const char* name, size_t arity) {
    if (std::strcmp(name, "not") == 0) return arity == 1;
    return arity >= 2 && (std::strcmp(name, "and") == 0 || std::strcmp(name, "or") == 0);
}

// Giac keeps 10^400*1.0 as a double "infinity". That number is only too large.
bool finiteDoubles(const giac::gen& g, int depth = 0) {
    if (depth > kTreeMaxDepth) return true;   // too deep for a tree as well
    switch (g.type) {
        case giac::_DOUBLE_: return std::isfinite(g._DOUBLE_val);
        case giac::_CPLX:
            return finiteDoubles(*g._CPLXptr, depth + 1) &&
                   finiteDoubles(*(g._CPLXptr + 1), depth + 1);
        case giac::_VECT:
            return std::all_of(g._VECTptr->begin(), g._VECTptr->end(),
                               [&](const giac::gen& each) { return finiteDoubles(each, depth + 1); });
        case giac::_SYMB: return finiteDoubles(g._SYMBptr->feuille, depth + 1);
        default: return true;
    }
}

bool condition(const EngineResultNode& node) {
    return node.kind == EngineNodeKind::Relation || node.kind == EngineNodeKind::Logic ||
           node.kind == EngineNodeKind::Boolean || node.kind == EngineNodeKind::Equation;
}
// An infinite end is open. A range such as inf..0 is not an interval: it has no tree.
void finishInterval(EngineResultNode& interval) {
    const auto infinite = [](const EngineResultNode& end) {
        return end.kind == EngineNodeKind::PlusInfinity || end.kind == EngineNodeKind::MinusInfinity ||
               end.kind == EngineNodeKind::UnsignedInfinity;
    };
    const EngineResultNode &lower = interval.children[0], &upper = interval.children[1];
    if ((infinite(lower) && lower.kind != EngineNodeKind::MinusInfinity) ||
        (infinite(upper) && upper.kind != EngineNodeKind::PlusInfinity)) {
        interval = EngineResultNode{};
        interval.fallbackReason = EngineFallbackReason::MalformedTypedStructure;
        return;
    }
    interval.leftClosed = !infinite(interval.children[0]);
    interval.rightClosed = !infinite(interval.children[1]);
}

void genToNode(const giac::gen& g, giac::context* ctx,
               EngineResultNode& out, int depth, int& budget) {
    if (depth == 0) g_conversionPathCount = 0;
    if (depth > kTreeMaxDepth) {
        out.kind = EngineNodeKind::Unsupported;
        out.fallbackReason = EngineFallbackReason::DepthLimit;
        ++g_structuredDiagnostics.rejectedOversized;
        return;
    }
    if (budget <= 0) {
        out.kind = EngineNodeKind::Unsupported;
        out.fallbackReason = EngineFallbackReason::NodeLimit;
        if (budget == 0) ++g_structuredDiagnostics.rejectedOversized;
        budget = -1;
        return;
    }
    --budget;
    const void* identity = nullptr;
    if (g.type == giac::_VECT) identity = g._VECTptr;
    else if (g.type == giac::_SYMB) identity = g._SYMBptr;
    else if (g.type == giac::_FRAC) identity = g._FRACptr;
    else if (g.type == giac::_CPLX) identity = g._CPLXptr;
    if (identity) {
        for (int i = 0; i < g_conversionPathCount; ++i) {
            if (g_conversionPath[i] == identity) {
                out.kind = EngineNodeKind::Unsupported;
                out.fallbackReason = EngineFallbackReason::CyclicStructure;
                return;
            }
        }
    }
    ConversionPathGuard pathGuard(identity);
    if (giac::is_undef(g)) {  // shouldn't reach here (non-Ok upstream)
        out.kind = EngineNodeKind::Undefined;
        return;
    }
    if (g == giac::cst_i) {
        out.kind = EngineNodeKind::ImagUnit;
        return;
    }
    if (g == -giac::cst_i) {
        out.kind = EngineNodeKind::Neg;
        out.children.resize(1);
        out.children[0].kind = EngineNodeKind::ImagUnit;
        return;
    }
    if (g == giac::unsigned_inf) { out.kind = EngineNodeKind::UnsignedInfinity; return; }
    if (g == giac::plus_inf)     { out.kind = EngineNodeKind::PlusInfinity; return; }
    if (g == giac::minus_inf)    { out.kind = EngineNodeKind::MinusInfinity; return; }

    switch (g.type) {
        case giac::_INT_:
        case giac::_ZINT:
            out.kind = g.type == giac::_INT_ && g.subtype == giac::_INT_BOOLEAN
                           ? EngineNodeKind::Boolean : EngineNodeKind::Integer;
            out.text = g.print(ctx);
            return;
        case giac::_DOUBLE_:
            if (!std::isfinite(g._DOUBLE_val)) {
                out.kind = EngineNodeKind::Unsupported;
                out.fallbackReason = EngineFallbackReason::UnsupportedType;
                return;
            }
            out.kind = EngineNodeKind::Decimal;
            out.text = g.print(ctx);
            return;
        case giac::_FRAC:
            out.kind = EngineNodeKind::Rational;
            out.children.resize(2);
            genToNode(g._FRACptr->num, ctx, out.children[0], depth + 1, budget);
            genToNode(g._FRACptr->den, ctx, out.children[1], depth + 1, budget);
            return;
        case giac::_CPLX:
            out.kind = EngineNodeKind::Complex;
            out.children.resize(2);
            genToNode(*g._CPLXptr, ctx, out.children[0], depth + 1, budget);
            genToNode(*(g._CPLXptr + 1), ctx, out.children[1], depth + 1, budget);
            return;
        case giac::_IDNT: {
            if (g == giac::cst_pi) { out.kind = EngineNodeKind::Pi; return; }
            if (g == giac::cst_i)  { out.kind = EngineNodeKind::ImagUnit; return; }
            out.kind = EngineNodeKind::Symbol;
            out.text = g.print(ctx);
            return;
        }
        case giac::_VECT: {
            const size_t count = g._VECTptr->size();
            if (g.subtype == giac::_MATRIX__VECT) {
                const size_t rows = count;
                size_t columns = 0;
                if (rows == 0 || rows > enginecontract::kMaxMatrixRows) {
                    out.kind = EngineNodeKind::Unsupported;
                    out.fallbackReason = EngineFallbackReason::MatrixDimensions;
                    ++g_structuredDiagnostics.rejectedOversized;
                    return;
                }
                for (const auto& row : *g._VECTptr) {
                    if (row.type != giac::_VECT) {
                        out.kind = EngineNodeKind::Unsupported;
                        out.fallbackReason = EngineFallbackReason::MatrixNotRectangular;
                        return;
                    }
                    if (columns == 0) columns = row._VECTptr->size();
                    if (row._VECTptr->size() != columns || columns == 0 ||
                        columns > enginecontract::kMaxMatrixColumns ||
                        rows * columns > enginecontract::kMaxMatrixCells) {
                        out.kind = EngineNodeKind::Unsupported;
                        out.fallbackReason = row._VECTptr->size() != columns
                            ? EngineFallbackReason::MatrixNotRectangular
                            : EngineFallbackReason::MatrixDimensions;
                        ++g_structuredDiagnostics.rejectedOversized;
                        return;
                    }
                }
                out.kind = EngineNodeKind::Matrix;
                out.rows = static_cast<uint8_t>(rows);
                out.columns = static_cast<uint8_t>(columns);
                out.children.resize(rows * columns);
                size_t target = 0;
                for (const auto& row : *g._VECTptr)
                    for (const auto& value : *row._VECTptr)
                        genToNode(value, ctx, out.children[target++], depth + 1, budget);
                return;
            }
            if (g.subtype == giac::_INTERVAL__VECT) {
                if (count != 2) {
                    out.kind = EngineNodeKind::Unsupported;
                    out.fallbackReason = EngineFallbackReason::MalformedTypedStructure;
                    return;
                }
                out.kind = EngineNodeKind::Interval;
                out.leftClosed = true;
                out.rightClosed = true;
                out.children.resize(2);
                genToNode(g._VECTptr->front(), ctx, out.children[0], depth + 1, budget);
                genToNode(g._VECTptr->back(), ctx, out.children[1], depth + 1, budget);
                finishInterval(out);
                return;
            }
            const bool isSet = g.subtype == giac::_SET__VECT;
            const size_t limit = isSet ? enginecontract::kMaxSetElements
                                       : enginecontract::kMaxListElements;
            const bool supportedListSubtype =
                g.subtype == 0 || g.subtype == giac::_LIST__VECT ||
                g.subtype == giac::_SEQ__VECT ||
                g.subtype == giac::_TUPLE__VECT ||
                g.subtype == giac::_VECTOR__VECT;
            if (!isSet && !supportedListSubtype) {
                out.kind = EngineNodeKind::Unsupported;
                out.fallbackReason = EngineFallbackReason::UnsupportedSubtype;
                out.text = g.print(ctx);
                return;
            }
            if (count > limit) {
                out.kind = EngineNodeKind::Unsupported;
                out.fallbackReason = isSet ? EngineFallbackReason::SetLimit
                                           : EngineFallbackReason::ListLimit;
                ++g_structuredDiagnostics.rejectedOversized;
                return;
            }
            out.kind = isSet ? EngineNodeKind::Set : EngineNodeKind::List;
            out.children.resize(count);
            for (size_t i = 0; i < count; ++i)
                genToNode((*g._VECTptr)[i], ctx, out.children[i], depth + 1, budget);
            return;
        }
        case giac::_SYMB: {
            const giac::unary_function_ptr& s = g._SYMBptr->sommet;
            const giac::gen& f = g._SYMBptr->feuille;
            if (s == giac::at_plus) {
                out.kind = EngineNodeKind::Add;
                childrenFromFeuille(f, ctx, out, depth + 1, budget);
                return;
            }
            if (s == giac::at_neg) {
                out.kind = EngineNodeKind::Neg;
                out.children.resize(1);
                genToNode(f, ctx, out.children[0], depth + 1, budget);
                return;
            }
            if (s == giac::at_prod) {
                out.kind = EngineNodeKind::Mul;
                childrenFromFeuille(f, ctx, out, depth + 1, budget);
                return;
            }
            if (s == giac::at_inv) {
                out.kind = EngineNodeKind::Inv;
                out.children.resize(1);
                genToNode(f, ctx, out.children[0], depth + 1, budget);
                return;
            }
            if (s == giac::at_sqrt) {
                out.kind = EngineNodeKind::Sqrt;
                out.children.resize(1);
                genToNode(f, ctx, out.children[0], depth + 1, budget);
                return;
            }
            if (s == giac::at_exp && giac::is_one(f)) {
                out.kind = EngineNodeKind::EulerE;
                return;
            }
            if (s == giac::at_pow && f.type == giac::_VECT &&
                f._VECTptr->size() == 2) {
                const giac::gen& base = f._VECTptr->front();
                const giac::gen& expo = f._VECTptr->back();
                // x^(1/2) -> sqrt, x^(1/n) -> nth root (n small positive int)
                if (expo.type == giac::_FRAC &&
                    giac::is_one(expo._FRACptr->num) &&
                    expo._FRACptr->den.type == giac::_INT_ &&
                    expo._FRACptr->den.val >= 2 &&
                    expo._FRACptr->den.val <= 64) {
                    if (expo._FRACptr->den.val == 2) {
                        out.kind = EngineNodeKind::Sqrt;
                        out.children.resize(1);
                        genToNode(base, ctx, out.children[0], depth + 1, budget);
                    } else {
                        out.kind = EngineNodeKind::Root;
                        out.children.resize(2);
                        genToNode(base, ctx, out.children[0], depth + 1, budget);
                        out.children[1].kind = EngineNodeKind::Integer;
                        out.children[1].text = std::to_string(expo._FRACptr->den.val);
                    }
                    return;
                }
                out.kind = EngineNodeKind::Pow;
                out.children.resize(2);
                genToNode(base, ctx, out.children[0], depth + 1, budget);
                genToNode(expo, ctx, out.children[1], depth + 1, budget);
                return;
            }
            if (s == giac::at_equal && f.type == giac::_VECT &&
                f._VECTptr->size() == 2) {
                out.kind = EngineNodeKind::Equation;
                out.children.resize(2);
                genToNode(f._VECTptr->front(), ctx, out.children[0], depth + 1, budget);
                genToNode(f._VECTptr->back(), ctx, out.children[1], depth + 1, budget);
                return;
            }
            if (s == giac::at_sto && f.type == giac::_VECT &&
                f._VECTptr->size() == 2) {
                out.kind = EngineNodeKind::Assignment;
                out.children.resize(2);
                // Giac stores value first and destination second for sto().
                genToNode(f._VECTptr->back(), ctx, out.children[0], depth + 1, budget);
                genToNode(f._VECTptr->front(), ctx, out.children[1], depth + 1, budget);
                return;
            }
            if (s == giac::at_interval && f.type == giac::_VECT &&
                f._VECTptr->size() == 2) {
                out.kind = EngineNodeKind::Interval;
                out.leftClosed = true;
                out.rightClosed = true;
                out.children.resize(2);
                genToNode(f._VECTptr->front(), ctx, out.children[0], depth + 1, budget);
                genToNode(f._VECTptr->back(), ctx, out.children[1], depth + 1, budget);
                finishInterval(out);
                return;
            }
            if (s == giac::at_piecewise && f.type == giac::_VECT) {
                const size_t valueCount = f._VECTptr->size();
                const size_t branches = valueCount / 2 + valueCount % 2;
                if (valueCount < 2 || branches > enginecontract::kMaxPiecewiseBranches) {
                    out.kind = EngineNodeKind::Unsupported;
                    out.fallbackReason = EngineFallbackReason::PiecewiseBranchLimit;
                    ++g_structuredDiagnostics.rejectedOversized;
                    return;
                }
                out.kind = EngineNodeKind::Piecewise;
                out.children.resize(valueCount);
                for (size_t i = 0; i < valueCount; ++i)
                    genToNode((*f._VECTptr)[i], ctx, out.children[i], depth + 1, budget);
                for (size_t i = 0; i + 1 < valueCount; i += 2) {
                    const auto& test = out.children[i];
                    if (condition(test) || firstFallbackReason(test) != EngineFallbackReason::None)
                        continue;
                    out = EngineResultNode{};
                    out.kind = EngineNodeKind::Unsupported;
                    out.fallbackReason = EngineFallbackReason::MalformedTypedStructure;
                    break;
                }
                return;
            }
            // A call of an unknown function is of(f, arguments). f(1, 2) and
            // f([1, 2]) differ only in the subtype of the arguments.
            if (s == giac::at_of && f.type == giac::_VECT && f._VECTptr->size() == 2 &&
                f._VECTptr->front().type == giac::_IDNT) {
                const giac::gen& arguments = f._VECTptr->back();
                out.kind = EngineNodeKind::Function;
                out.text = f._VECTptr->front().print(ctx);
                if (arguments.type == giac::_VECT && arguments.subtype == giac::_SEQ__VECT) {
                    childrenFromFeuille(arguments, ctx, out, depth + 1, budget);
                } else {
                    out.children.resize(1);
                    genToNode(arguments, ctx, out.children[0], depth + 1, budget);
                }
                return;
            }
            // Generic named function call (sin, cos, ln, log10, abs, ...).
            const char* name = s.ptr() ? s.ptr()->s : nullptr;
            // Not an operator without a kind of its own, such as f@g.
            const size_t arity = f.type == giac::_VECT ? f._VECTptr->size() : 1;
            const bool relation = name && arity == 2 && relationName(name);
            if (relation || (name && (std::isalpha(static_cast<unsigned char>(*name)) || *name == '_'))) {
                out.kind = relation ? EngineNodeKind::Relation
                           : logicName(name, arity)         ? EngineNodeKind::Logic
                                                            : EngineNodeKind::Function;
                out.text = name;
                childrenFromFeuille(f, ctx, out, depth + 1, budget);
                // "x and y" of two names is a call: nothing says that they are conditions.
                if (out.kind == EngineNodeKind::Logic &&
                    !std::all_of(out.children.begin(), out.children.end(), condition))
                    out.kind = EngineNodeKind::Function;
                return;
            }
            out.kind = EngineNodeKind::Unsupported;
            out.text = g.print(ctx);
            out.fallbackReason = EngineFallbackReason::UnsupportedFunction;
            return;
        }
        default:
            out.kind = EngineNodeKind::Unsupported;
            out.text = g.print(ctx);
            out.fallbackReason = EngineFallbackReason::UnsupportedType;
            return;
    }
}

#include "GiacRealRoots.inc"

// Reads an input. What Giac cannot read, such as "sin(", it still gives back as a string
// or as a number, and that can be drawn: a curve without points. It also cannot read
// a right input when it is nested too deeply: its parser has a stack of 100 places, and
// that is what keeps the recursion of Giac inside the stack of the task. And from 3000
// bytes on it reads "1" in place of the input.
// real: see GiacRealRoots.inc. names: a name in an exponent can have a stored value.
MathEngineStatus parseInput(const std::string& text, giac::gen& out, const DiagnosticCapture& capture,
                            std::string& diagnostic, giac::context* ctx, bool real = true,
                            bool names = true) {
    giac::numos_input_too_large = false;   // a blank text does not get to the lexer
    out = giac::gen(text, ctx);
    if (giac::numos_input_too_large) {
        diagnostic = kInputTooComplex;
        return MathEngineStatus::Unsupported;
    }
    if (!giac::is_undef(out) && out.type != giac::_STRNG && !giac::first_error_line(ctx)) {
        if (real) out = principalEvenRoots(realRoots(out, names, ctx), ctx);
        return MathEngineStatus::Ok;
    }
    diagnostic = capture.text();
    if (diagnostic.empty()) diagnostic = "unable to parse: " + out.print(ctx);
    return MathEngineStatus::ParseError;
}

// ---------------------------------------------------------------------------
// GIAC-C01: strict free-variable validation for Grapher-shaped handles.
// Looks for the first identifier that is neither an allowed sampling variable nor a
// mathematical constant (pi and the infinity/undef sentinels are _IDNT-typed in Giac
// but are not variables). A tree too large to be seen whole is not valid: a name in
// the rest of it could take a value from the shared context.
// ---------------------------------------------------------------------------

// Levels in Giac of the deepest entry: a function of two arguments takes two, and a
// quotient or a sign can add as many.
constexpr int kWalkMaxDepth = 4 * enginecontract::kMaxTreeDepth;

enum class IdentScan { Valid, Disallowed, LimitExceeded };

IdentScan scanIdents(const giac::gen& g, std::initializer_list<const giac::gen*> allowed, int depth,
                     int& budget, std::string& name, giac::context* ctx) {
    if (depth > kWalkMaxDepth || --budget < 0) return IdentScan::LimitExceeded;
    const auto inside = [&](const giac::gen& child) {
        return scanIdents(child, allowed, depth + 1, budget, name, ctx);
    };
    switch (g.type) {
        case giac::_IDNT:
            if (g == giac::cst_pi || g == giac::cst_i || g == giac::unsigned_inf || g == giac::plus_inf ||
                g == giac::minus_inf || giac::is_undef(g))
                return IdentScan::Valid;
            for (const auto* variable : allowed)
                if (g == *variable) return IdentScan::Valid;
            name = g.print(ctx);
            return IdentScan::Disallowed;
        case giac::_SYMB:
            return inside(g._SYMBptr->feuille);
        case giac::_VECT:
            for (const giac::gen& child : *g._VECTptr)
                if (const auto found = inside(child); found != IdentScan::Valid) return found;
            return IdentScan::Valid;
        case giac::_FRAC: {
            const auto found = inside(g._FRACptr->num);
            return found == IdentScan::Valid ? inside(g._FRACptr->den) : found;
        }
        case giac::_CPLX: {
            const auto found = inside(*g._CPLXptr);
            return found == IdentScan::Valid ? inside(*(g._CPLXptr + 1)) : found;
        }
        default:
            return IdentScan::Valid;
    }
}

// Empty when every name in the expression is one of the allowed.
std::string sampledNamesError(const giac::gen& g, std::initializer_list<const giac::gen*> allowed,
                              giac::context* ctx) {
    int budget = 4096;
    std::string name;
    switch (scanIdents(g, allowed, 0, budget, name, ctx)) {
        case IdentScan::Valid: return {};
        case IdentScan::Disallowed: return "unknown variable: " + name;
        case IdentScan::LimitExceeded: break;
    }
    return kInputTooComplex;
}

// See GiacEngine::breakGuards().
void collectGuards(const giac::gen& g, const giac::gen& variable, bool degrees, giac::context* ctx,
                   int depth, int& budget, std::vector<giac::gen>& out) {
    constexpr size_t kMaxGuards = 8;
    if (depth > 64 || --budget < 0 || out.size() >= kMaxGuards) return;
    const auto inside = [&](const giac::gen& child) {
        collectGuards(child, variable, degrees, ctx, depth + 1, budget, out);
    };
    if (g.type == giac::_VECT)
        for (const auto& child : *g._VECTptr) inside(child);
    if (g.type != giac::_SYMB) return;
    const auto& function = g._SYMBptr->sommet;
    const giac::gen& argument = g._SYMBptr->feuille;
    const bool two = argument.type == giac::_VECT && argument._VECTptr->size() == 2;
    const auto is = [&](std::initializer_list<const giac::unary_function_ptr*> names) {
        return std::any_of(names.begin(), names.end(), [&](const auto* name) { return function == name; });
    };
    const auto add = [&](giac::gen guard) {
        // |u| and u^2 are 0 where u is, and u crosses 0 there: easier to find.
        while (guard.type == giac::_SYMB) {
            const giac::gen inner = guard._SYMBptr->feuille;
            const auto& outer = guard._SYMBptr->sommet;
            const bool power = outer == giac::at_pow && inner.type == giac::_VECT && inner._VECTptr->size() == 2 &&
                               inner._VECTptr->back().type == giac::_INT_ && inner._VECTptr->back().val > 0;
            if (outer == giac::at_abs && inner.type != giac::_VECT) guard = inner;
            else if (power) guard = inner._VECTptr->front();
            else break;
        }
        if (giac::is_zero(giac::derive(guard, variable, ctx), ctx)) return;   // a constant
        for (const auto& other : out)
            if (other == guard) return;
        if (out.size() < kMaxGuards) out.push_back(guard);
    };
    if (is({giac::at_inv, giac::at_ln, giac::at_log10, giac::at_sign})) add(argument);
    else if (function == giac::at_tan) add(giac::symbolic(giac::at_cos, argument));
    else if (is({giac::at_floor, giac::at_ceil, giac::at_frac, giac::at_round}) &&
             argument.type != giac::_VECT) {
        const giac::gen half = degrees ? giac::gen(180) : giac::cst_pi;
        add(giac::symbolic(function == giac::at_round ? giac::at_cos : giac::at_sin, half * argument));
    } else if (two && function == giac::at_division) {
        add(argument._VECTptr->back());
    } else if (two && function == giac::at_pow) {
        const giac::gen power = giac::evalf_double(argument._VECTptr->back(), 1, ctx);
        if (power.type != giac::_DOUBLE_ || power._DOUBLE_val < 0) add(argument._VECTptr->front());
    } else if (two && is({giac::at_superieur_strict, giac::at_superieur_egal, giac::at_inferieur_strict,
                          giac::at_inferieur_egal, giac::at_equal, giac::at_different})) {
        add(argument._VECTptr->front() - argument._VECTptr->back());
    }
    inside(argument);
}

// File-scope mirrors of the singleton's context/generation. The context
// pointer feeds the giacinternal transition accessor; the generation lets
// CompiledExpression::valid() detect handles orphaned by reset() without
// widening the class API. Both are written only by begin()/reset().
giac::context* s_sharedCtx = nullptr;
std::atomic<uint32_t> s_generationForHandles{0};

} // namespace

// ---------------------------------------------------------------------------
// CompiledExpression
// ---------------------------------------------------------------------------

struct CompiledExpression::Impl {
    giac::gen expr;
    giac::gen var;
    giac::gen var2;         // second sampling variable (2D handles only)
#ifdef NUMOS_MATH_HEADLESS_WASM
    std::string variableName;
    std::string variableName2;
#endif
    uint32_t generation = 0;
    bool parsedOk = false;
    bool twoVars = false;   // compiled via compileNumeric2D
    std::string diag;
};

CompiledExpression::CompiledExpression() : _impl(nullptr) {}
CompiledExpression::~CompiledExpression() {
    if (!_impl) return;
    const ContextLock lock(contextMutex());
#ifdef NATIVE_SIM
    if (_impl && _impl->parsedOk && g_runtimeDiagnostics.liveRetainedHandles > 0)
        --g_runtimeDiagnostics.liveRetainedHandles;
#endif
    delete _impl;
}

CompiledExpression::CompiledExpression(CompiledExpression&& other) noexcept
    : _impl(other._impl) {
    other._impl = nullptr;
}

CompiledExpression& CompiledExpression::operator=(
    CompiledExpression&& other) noexcept {
    if (this != &other) {
        const ContextLock lock(contextMutex());
#ifdef NATIVE_SIM
        if (_impl && _impl->parsedOk && g_runtimeDiagnostics.liveRetainedHandles > 0)
            --g_runtimeDiagnostics.liveRetainedHandles;
#endif
        delete _impl;
        _impl = other._impl;
        other._impl = nullptr;
    }
    return *this;
}

// Generation is checked against the engine's current one so a handle
// compiled before a reset() can never evaluate against the rebuilt context.
bool CompiledExpression::valid() const {
    return _impl && _impl->parsedOk &&
           _impl->generation == s_generationForHandles;
}

const std::string& CompiledExpression::diagnostic() const {
    static const std::string kNoImpl = "empty compiled-expression handle";
    return _impl ? _impl->diag : kNoImpl;
}

// ---------------------------------------------------------------------------
// GiacEngine
// ---------------------------------------------------------------------------

GiacEngine& GiacEngine::instance() {
    static GiacEngine engine;
    return engine;
}

GiacEngine::Session::Session(uint8_t digits) : _lock(contextMutex()), _digitsBefore(g_printDigits) {
    g_printDigits = digits;
}
GiacEngine::Session::~Session() { g_printDigits = _digitsBefore; }

bool GiacEngine::begin() {
    const ContextLock lock(contextMutex());
    if (_state && _state->ctx) return true;
    try {
        if (!_state) _state = new State();
        _state->ctx = new giac::context;
#ifdef NATIVE_SIM
        ++g_runtimeDiagnostics.contextsCreated;
        ++g_runtimeDiagnostics.activeContexts;
        g_runtimeDiagnostics.generation = _generation;
#endif
        configureContext(_state->ctx);
        s_sharedCtx = _state->ctx;
        s_generationForHandles = _generation.load();
        return true;
    } catch (const std::exception& e) {
        if (_state) _state->lastInitError = e.what();
        return false;
    } catch (...) {
        return false;
    }
}

void GiacEngine::reset() {
    const ContextLock lock(contextMutex());
    if (_inCall) return;  // contract: never yank the context mid-call
    if (_state) {
#ifdef NATIVE_SIM
        if (_state->ctx) {
            ++g_runtimeDiagnostics.contextsDestroyed;
            if (g_runtimeDiagnostics.activeContexts > 0)
                --g_runtimeDiagnostics.activeContexts;
        }
#endif
        delete _state->ctx;
        _state->ctx = nullptr;
        s_sharedCtx = nullptr;
    }
    ++_generation;
#ifdef NATIVE_SIM
    g_runtimeDiagnostics.generation = _generation;
#endif
    s_generationForHandles = _generation.load();
    begin();
}

#ifdef NATIVE_SIM
void GiacEngine::shutdown() {
    const ContextLock lock(contextMutex());
    if (_inCall) return;  // never yank the context mid-call
    bool destroyedContext = false;
    if (_state) {
        if (_state->ctx) {
            ++g_runtimeDiagnostics.contextsDestroyed;
            if (g_runtimeDiagnostics.activeContexts > 0)
                --g_runtimeDiagnostics.activeContexts;
            destroyedContext = true;
        }
        delete _state->ctx;
        _state->ctx = nullptr;
        s_sharedCtx = nullptr;
    }
    if (destroyedContext) {
        ++_generation;
        g_runtimeDiagnostics.generation = _generation;
        s_generationForHandles = _generation.load();
    }
}
#endif

// Every public call sets the angle mode it was given, so nothing is left over from
// the call before it.
static void setContextAngle(giac::context* ctx, vpam::AngleMode angle) {
    giac::angle_radian(angle == vpam::AngleMode::RAD, ctx);
}

// Calculation validates log bases before evaluation rewrites logb into a
// quotient. Giac resolves base expressions and variables, not the renderer.
static bool invalidLogBase(const giac::gen& g, giac::context* ctx, int depth = 0) {
    if (depth > 2 * enginecontract::kMaxTreeDepth + 2) return true;
    if (g.type == giac::_SYMB) {
        const auto& leaf = g._SYMBptr->feuille;
        if (g._SYMBptr->sommet == giac::at_logb && leaf.type == giac::_VECT &&
            leaf._VECTptr->size() == 2) {
            const auto base = giac::eval((*leaf._VECTptr)[1], giac::eval_level(ctx), ctx);
            if (giac::is_zero(base) || giac::is_zero(base - 1)) return true;
        }
        return invalidLogBase(leaf, ctx, depth + 1);
    }
    if (g.type == giac::_VECT)
        for (const auto& c : *g._VECTptr)
            if (invalidLogBase(c, ctx, depth + 1)) return true;
    return false;
}

static bool symbolicDenominator(const giac::gen& g, giac::context* ctx, int depth = 0) {
    if (depth > 2 * enginecontract::kMaxTreeDepth + 2) return true;
    const giac::gen* denominator = nullptr;
    if (g.type == giac::_FRAC) denominator = &g._FRACptr->den;
    if (g.type == giac::_SYMB) {
        const auto& leaf = g._SYMBptr->feuille;
        if (g._SYMBptr->sommet == giac::at_inv) denominator = &leaf;
        if (g._SYMBptr->sommet == giac::at_pow && leaf.type == giac::_VECT &&
            leaf._VECTptr->size() == 2 && leaf._VECTptr->back().type == giac::_INT_ &&
            leaf._VECTptr->back().val < 0) denominator = &leaf._VECTptr->front();
    }
    if (denominator) {
        int budget = enginecontract::kMaxTreeNodes;
        std::string name;
        if (scanIdents(*denominator, {}, 0, budget, name, ctx) != IdentScan::Valid) return true;
    }
    if (g.type == giac::_SYMB) return symbolicDenominator(g._SYMBptr->feuille, ctx, depth + 1);
    if (g.type == giac::_VECT)
        for (const auto& child : *g._VECTptr)
            if (symbolicDenominator(child, ctx, depth + 1)) return true;
    if (g.type == giac::_FRAC)
        return symbolicDenominator(g._FRACptr->num, ctx, depth + 1) ||
               symbolicDenominator(g._FRACptr->den, ctx, depth + 1);
    return false;
}

struct OptionalSimplifyScan {
    bool closed;
    bool containsPi;
    bool skip;
};

static OptionalSimplifyScan inspectOptionalSimplify(const giac::gen& g,
                                                     unsigned& budget,
                                                     unsigned depth = 0) {
    // WHY: this Giac snapshot's algebraic-angle simplifier can fail before a
    // C++ exception is recoverable in WASM. Keep eval's valid exact expression
    // for closed forward trig containing pi; symbolic identities still use
    // the existing simplifier. The read-only scan itself never allocates.
    if (!budget || depth > enginecontract::kMaxTreeDepth)
        return {false, false, true};
    --budget;
    switch (g.type) {
        case giac::_INT_: case giac::_ZINT: case giac::_DOUBLE_:
        case giac::_REAL: case giac::_FLOAT_:
            return {true, false, false};
        case giac::_IDNT: {
            const bool pi = g == giac::cst_pi;
            return {pi, pi, false};
        }
        case giac::_SYMB: {
            auto result = inspectOptionalSimplify(g._SYMBptr->feuille, budget, depth + 1);
            const auto function = g._SYMBptr->sommet;
            if (result.closed && result.containsPi &&
                (function == giac::at_sin || function == giac::at_cos ||
                 function == giac::at_tan)) result.skip = true;
            return result;
        }
        case giac::_VECT: {
            OptionalSimplifyScan result{true, false, false};
            for (const auto& child : *g._VECTptr) {
                const auto part = inspectOptionalSimplify(child, budget, depth + 1);
                if (part.skip) return part;
                result.closed &= part.closed;
                result.containsPi |= part.containsPi;
            }
            return result;
        }
        case giac::_FRAC: {
            const auto numerator = inspectOptionalSimplify(g._FRACptr->num, budget, depth + 1);
            if (numerator.skip) return numerator;
            const auto denominator = inspectOptionalSimplify(g._FRACptr->den, budget, depth + 1);
            return {numerator.closed && denominator.closed,
                    numerator.containsPi || denominator.containsPi, denominator.skip};
        }
        default: return {false, false, false};
    }
}

static bool skipOptionalSimplify(const giac::gen& g) {
    unsigned budget = enginecontract::kMaxTreeNodes;
    return inspectOptionalSimplify(g, budget).skip;
}

// ── Size limit for exact numbers ────────────────────────────────────────────
// A running Giac call cannot be stopped, and 2^1000000 keeps it busy for
// minutes. Powers and factorials of numbers are therefore measured first.
// Exact results up to about 6000 digits pass: 2^10000 and 1000! still do.

constexpr double kMaxExactBits = 20000.0;
constexpr int kMaxExactFactorial = 1000;   // Giac answers infinity above it

struct ExactSizeCheck {
    giac::context* ctx;
    bool tooLarge = false;

    // log2 of the largest integer inside a number, negative when g is not an
    // exact number.
    double bits(const giac::gen& g) const {
        switch (g.type) {
            case giac::_INT_: return g.val ? std::log2(std::fabs(double(g.val))) : 0.0;
            case giac::_ZINT: return double(mpz_sizeinbase(*g._ZINTptr, 2));
            case giac::_FRAC: return std::max(bits(g._FRACptr->num), bits(g._FRACptr->den));
            case giac::_CPLX: {
                const double re = bits(*g._CPLXptr), im = bits(*(g._CPLXptr + 1));
                const bool diagonal = !giac::is_zero(*g._CPLXptr) && !giac::is_zero(*(g._CPLXptr + 1));
                return std::max(re, im) + (diagonal ? 0.5 : 0.0);   // |1+i| > 1
            }
            case giac::_SYMB: {
                // sqrt(2)^1000000 grows too
                double largest = -1.0;
                const giac::gen& inner = g._SYMBptr->feuille;
                if (inner.type == giac::_VECT)
                    for (const auto& child : *inner._VECTptr)
                        largest = std::max(largest, bits(child));
                else largest = bits(inner);
                return largest;
            }
            default: return -1.0;
        }
    }

    // Value of a purely arithmetic subexpression. False: not a number that
    // can be computed here cheaply (a function, a free letter, a matrix).
    bool number(const giac::gen& g, giac::gen& value, int depth = 0) {
        if (depth > kWalkMaxDepth) tooLarge = true;   // not seen, so not known to be small
        if (tooLarge) return false;
        switch (g.type) {
            case giac::_INT_: case giac::_ZINT: case giac::_FRAC:
            case giac::_CPLX: case giac::_DOUBLE_:
                value = g;
                return true;
            case giac::_IDNT:
                value = g.eval(1, ctx);
                return value.type == giac::_INT_ || value.type == giac::_ZINT ||
                       value.type == giac::_FRAC || value.type == giac::_CPLX ||
                       value.type == giac::_DOUBLE_ || value.type == giac::_SYMB;
            case giac::_VECT: {
                bool all = true;
                giac::gen ignored;
                for (const auto& child : *g._VECTptr)
                    all = number(child, ignored, depth + 1) && all;
                return false;
            }
            case giac::_SYMB: break;
            default: return false;
        }

        const auto function = g._SYMBptr->sommet;
        const giac::gen& inner = g._SYMBptr->feuille;
        giac::vecteur values;
        bool all = true;
        if (inner.type == giac::_VECT) {
            values.reserve(inner._VECTptr->size());
            for (const auto& child : *inner._VECTptr) {
                giac::gen one;
                if (number(child, one, depth + 1)) values.push_back(one);
                else all = false;
            }
        } else {
            giac::gen one;
            if (number(inner, one, depth + 1)) values.push_back(one);
            else all = false;
        }
        if (tooLarge || !all) {
            // (x+1)^100000 is expanded by the simplifier
            if (!tooLarge && function == giac::at_pow && inner.type == giac::_VECT &&
                inner._VECTptr->size() == 2 && values.size() == 1 &&
                inner._VECTptr->front().type == giac::_SYMB && values[0].type != giac::_DOUBLE_ &&
                std::fabs(giac::evalf_double(values[0], 1, ctx).type == giac::_DOUBLE_
                              ? giac::evalf_double(values[0], 1, ctx)._DOUBLE_val : 0.0) > 1000.0)
                tooLarge = true;
            return false;
        }

        if (function == giac::at_factorial && values.size() == 1) {
            const auto n = giac::evalf_double(values[0], 1, ctx);
            if (values[0].type == giac::_ZINT ||
                (n.type == giac::_DOUBLE_ && n._DOUBLE_val > kMaxExactFactorial)) {
                tooLarge = true;
                return false;
            }
        } else if (function == giac::at_pow && values.size() == 2) {
            const double base = bits(values[0]);
            if (base > 0.0 && values[1].type != giac::_DOUBLE_) {
                const auto exponent = giac::evalf_double(values[1], 1, ctx);
                if (values[1].type == giac::_ZINT ||
                    (exponent.type == giac::_DOUBLE_ &&
                     base * std::fabs(exponent._DOUBLE_val) > kMaxExactBits)) {
                    tooLarge = true;
                    return false;
                }
            }
        } else if (function != giac::at_plus && function != giac::at_prod &&
                   function != giac::at_neg && function != giac::at_inv &&
                   function != giac::at_division && function != giac::at_binary_minus &&
                   function != giac::at_sqrt) {
            return false;
        }
        const giac::gen argument = inner.type == giac::_VECT
            ? giac::gen(values, inner.subtype) : values[0];
        value = giac::symbolic(function, argument).eval(1, ctx);
        return !giac::is_undef(value);
    }
};

static bool exactNumberTooLarge(const giac::gen& g, giac::context* ctx) {
    ExactSizeCheck check{ctx};
    giac::gen ignored;
    check.number(g, ignored);
    return check.tooLarge;
}

// The same expression with doubles, so 1.00001^100000 still has an answer.
// Integer exponents stay integers: a negative base needs them.
static giac::gen withDoubles(const giac::gen& g, giac::context* ctx, int depth = 0) {
    if (depth > enginecontract::kMaxTreeDepth * 2) return giac::undef;
    const unsigned before = giac::numos_lost;   // as it was without the parts of g
    switch (g.type) {
        case giac::_INT_: case giac::_ZINT: case giac::_FRAC: case giac::_IDNT:
            return giac::numos_evalf(g, ctx);
        case giac::_VECT: {
            giac::vecteur values;
            values.reserve(g._VECTptr->size());
            for (const auto& child : *g._VECTptr)
                values.push_back(withDoubles(child, ctx, depth + 1));
            return giac::gen(values, g.subtype);
        }
        case giac::_SYMB: {
            const auto function = g._SYMBptr->sommet;
            giac::gen inner = withDoubles(g._SYMBptr->feuille, ctx, depth + 1);
            if (function == giac::at_pow && inner.type == giac::_VECT &&
                inner._VECTptr->size() == 2) {
                const giac::gen exponent = g._SYMBptr->feuille._VECTptr->back().eval(1, ctx);
                if (exponent.type == giac::_INT_)
                    inner = giac::makesequence(inner._VECTptr->front(), exponent);
            }
            return giac::numos_rescaled(g, giac::symbolic(function, inner).eval(1, ctx), ctx, before);
        }
        default: return g;
    }
}

// The value of a number and how far rounding can have moved it: every part is moved by
// its own error, and the value follows. So the error has the scale of the number: 1e-10
// is not 0, and sqrt(10^20+1)-10^10 is not known to be more than 0.
struct Measured {
    std::complex<double> value;
    double error = 0;
    bool number = false;
};

bool complexValue(const giac::gen& g, std::complex<double>& out, giac::context* ctx) {
    const auto real = [](const giac::gen& part, double& value) {
        if (part.type == giac::_DOUBLE_) value = part._DOUBLE_val;
        else if (part.type == giac::_INT_) value = part.val;
        else return false;
        return std::isfinite(value);
    };
    const giac::gen number = giac::evalf_double(g, 1, ctx);
    double re = 0, im = 0;
    const bool known = number.type == giac::_CPLX ? real(*number._CPLXptr, re) && real(*(number._CPLXptr + 1), im)
                                                  : real(number, re);
    out = {re, im};
    return known;
}

Measured measure(const giac::gen& g, giac::context* ctx, int& budget, int depth = 0) {
    constexpr double kRounding = 1e-15;
    Measured out;
    if (g.type == giac::_VECT) return out;
    const auto whole = [&](double precision) {
        out.number = complexValue(g, out.value, ctx);
        out.error = precision * std::abs(out.value);
        return out;
    };
    if (g.type == giac::_INT_) return whole(0);
    if (g.type != giac::_SYMB) return whole(kRounding);
    const giac::gen& inner = g._SYMBptr->feuille;
    const bool several = inner.type == giac::_VECT;
    const giac::vecteur parts = several ? *inner._VECTptr : giac::vecteur(1, inner);
    // rootof(), a sum over a range: not a function of its parts one by one.
    if (depth > kWalkMaxDepth || --budget < 0 || parts.empty() ||
        std::any_of(parts.begin(), parts.end(), [](const giac::gen& part) { return part.type == giac::_VECT; }))
        return whole(1e-10);
    giac::vecteur values;
    std::vector<double> errors;
    const auto written = [](const std::complex<double>& value) {
        return value.imag() == 0 ? giac::gen(value.real()) : giac::gen(value.real(), value.imag());
    };
    for (const auto& part : parts) {
        const Measured one = measure(part, ctx, budget, depth + 1);
        if (!one.number) return whole(1e-10);
        // A whole number stays one: an exponent of a negative base.
        values.push_back(part.type == giac::_INT_ ? part : written(one.value));
        errors.push_back(one.error);
    }
    const auto at = [&](std::complex<double>& value) {
        const giac::gen argument = several ? giac::gen(values, inner.subtype) : values.front();
        return complexValue(giac::symbolic(g._SYMBptr->sommet, argument), value, ctx);
    };
    if (!at(out.value)) return whole(1e-10);
    out.number = true;
    out.error = kRounding * std::abs(out.value);
    for (size_t i = 0; i < values.size(); ++i) {
        if (errors[i] == 0) continue;
        const giac::gen kept = values[i];
        std::complex<double> own, moved;
        complexValue(kept, own, ctx);
        values[i] = written(own + errors[i]);
        out.error += at(moved) ? std::abs(moved - out.value) : errors[i];
        values[i] = kept;
    }
    return out;
}
Measured measure(const giac::gen& g, giac::context* ctx) {
    int budget = 2000;
    return measure(g, ctx, budget);
}

// More than rounding between a complex number and the real axis.
bool offTheRealAxis(const giac::gen& g, giac::context* ctx) {
    std::complex<double> value;
    if (!complexValue(g, value, ctx) || value.imag() == 0) return false;
    const Measured number = measure(g, ctx);
    return std::fabs(value.imag()) > 8 * number.error;
}

bool isRoot(const giac::gen& g) {
    if (g.type != giac::_SYMB) return false;
    const auto& function = g._SYMBptr->sommet;
    const giac::gen& inner = g._SYMBptr->feuille;
    return function == giac::at_sqrt || function == giac::at_surd || function == giac::at_NTHROOT ||
           (function == giac::at_pow && inner.type == giac::_VECT && inner._VECTptr->size() == 2 &&
            inner._VECTptr->back().type != giac::_INT_);
}

// How many roots are inside each other: 2 for sqrt(1+sqrt(x)).
int nestedRoots(const giac::gen& g, int depth = 0) {
    if (depth > kWalkMaxDepth) return depth;
    if (g.type == giac::_FRAC)
        return std::max(nestedRoots(g._FRACptr->num, depth + 1), nestedRoots(g._FRACptr->den, depth + 1));
    if (g.type == giac::_VECT) {
        int most = 0;
        for (const auto& child : *g._VECTptr) most = std::max(most, nestedRoots(child, depth + 1));
        return most;
    }
    if (g.type != giac::_SYMB) return 0;
    return nestedRoots(g._SYMBptr->feuille, depth + 1) + isRoot(g);
}
// Giac writes nested roots as one root of a polynomial, whose degree doubles with each of
// them: 3 take it seconds and 4 hours, and nothing can stop it. Such an expression stays
// as it is.
bool rootsTooDeep(const giac::gen& g) { return nestedRoots(g) > 2; }

// The different roots of an expression, up to 8.
void collectRoots(const giac::gen& g, std::vector<giac::gen>& out, int depth = 0) {
    if (depth > kWalkMaxDepth || out.size() >= 8) return;
    if (g.type == giac::_FRAC) {
        collectRoots(g._FRACptr->num, out, depth + 1);
        collectRoots(g._FRACptr->den, out, depth + 1);
    }
    if (g.type == giac::_VECT)
        for (const auto& child : *g._VECTptr) collectRoots(child, out, depth + 1);
    if (g.type != giac::_SYMB) return;
    if (isRoot(g) && std::find(out.begin(), out.end(), g) == out.end()) out.push_back(g);
    collectRoots(g._SYMBptr->feuille, out, depth + 1);
}
// The n of an n-th root, and more than any when it is not a small whole number.
double rootOrder(const giac::gen& root) {
    if (root._SYMBptr->sommet == giac::at_sqrt) return 2;
    if (giac::gen radicand, order; isSurd(root, radicand, order))
        return order.type == giac::_INT_ && order.val != 0 ? std::abs(order.val) : 9;
    if (root._SYMBptr->sommet != giac::at_pow) return 9;
    const giac::gen& exponent = root._SYMBptr->feuille._VECTptr->back();
    return exponent.type == giac::_FRAC && exponent._FRACptr->den.type == giac::_INT_ ? exponent._FRACptr->den.val : 9;
}
bool algebraic(const giac::gen& g, int depth = 0) {
    if (depth > kWalkMaxDepth) return false;
    if (g.type == giac::_VECT)
        return std::all_of(g._VECTptr->begin(), g._VECTptr->end(),
                           [&](const giac::gen& child) { return algebraic(child, depth + 1); });
    if (g.type != giac::_SYMB) return true;
    const auto& function = g._SYMBptr->sommet;
    const bool known = isRoot(g) || function == giac::at_plus || function == giac::at_neg ||
                       function == giac::at_prod || function == giac::at_inv || function == giac::at_pow ||
                       function == giac::at_division || function == giac::at_binary_minus;
    return known && algebraic(g._SYMBptr->feuille, depth + 1);
}
// The number under a square root.
giac::gen underRoot(const giac::gen& root) {
    if (giac::gen radicand, order; isSurd(root, radicand, order)) return radicand;
    const giac::gen& inner = root._SYMBptr->feuille;
    return root._SYMBptr->sommet == giac::at_pow ? inner._VECTptr->front() : inner;
}
bool rationalSquare(const giac::gen& g) {
    const giac::gen n = g.type == giac::_FRAC ? g._FRACptr->num * g._FRACptr->den : g;
    return (n.type == giac::_INT_ || n.type == giac::_ZINT) && giac::is_perfect_square(n);
}

// Is there a simpler form of sqrt(A) with sqrt(B), or with a sqrt(s) of its own?
// With A=a+b*sqrt(r) and B=c+d*sqrt(r) only if A*B is the square of such a number, and for
// a product of the two if A*B is rational. Beside sqrt(s) only if sqrt(A) itself is
// simpler, which is so when a^2-b^2*r is a square.
bool relatedRoots(const giac::gen& g, const std::vector<giac::gen>& roots, giac::context* ctx) {
    std::vector<const giac::gen*> nested;
    for (const auto& root : roots)
        if (nestedRoots(root) > 1) nested.push_back(&root);
    std::vector<giac::gen> inside;
    collectRoots(underRoot(*nested[0]), inside);
    if (inside.size() != 1) return false;
    const giac::gen& inner = inside[0];
    const giac::gen r = underRoot(inner);
    // p+q*sqrt(r), first A and then A*B
    giac::gen p(1), q(0);
    for (const auto* root : nested) {
        giac::gen a, b;
        if (!giac::is_linear_wrt(underRoot(*root), inner, b, a, ctx)) return false;
        const giac::gen product = p * a + q * b * r;
        q = giac::ratnormal(p * b + q * a, ctx);
        p = giac::ratnormal(product, ctx);
    }
    const giac::gen norm = giac::ratnormal(p * p - q * q * r, ctx);
    if (!rationalSquare(norm)) return false;
    if (nested.size() == 1) return true;
    if (giac::is_zero(q, ctx) && !g.is_symb_of_sommet(giac::at_plus)) return true;
    // (u+v*sqrt(r))^2 has u^2=(p+n)/2 or (p-n)/2, where n^2 is the norm
    const giac::gen n = giac::sqrt(norm, ctx);
    for (const auto& twice : {p + n, p - n}) {
        const giac::gen square = giac::ratnormal(twice / giac::gen(2), ctx);
        if (giac::is_zero(square, ctx) ? rationalSquare(giac::ratnormal(p / r, ctx)) : rationalSquare(square)) return true;
    }
    return false;
}

// The degree of that polynomial grows also with every nested root beside another. With a
// free name sqrt(1+sqrt(x))+sqrt(2+sqrt(x)) never ends. Three square roots of numbers are
// quick when they are related: sqrt(2+sqrt(3))+sqrt(2-sqrt(3)) is sqrt(6). The others have
// no simpler form, and many of them do not end. Three cube roots take seconds.
bool rootsTooMany(const giac::gen& g, giac::context* ctx) {
    std::vector<giac::gen> roots;
    collectRoots(g, roots);
    const auto nested = std::count_if(roots.begin(), roots.end(), [](const giac::gen& root) { return nestedRoots(root) > 1; });
    if (nested < 1) return false;
    double degree = 1;
    for (const auto& root : roots) degree *= rootOrder(root);
    if (degree > 8) return true;
    // In a logarithm even three square roots of numbers do not end.
    if (degree == 8 && !algebraic(g)) return true;
    if (degree == 8 && nested <= 2 && !relatedRoots(g, roots, ctx)) return true;
    int budget = 4096;
    std::string name;
    // sqrt(1+x)*sqrt(1+sqrt(4+x)) has degree 8 too.
    return (nested > 1 || degree == 8) && scanIdents(g, {}, 0, budget, name, ctx) != IdentScan::Valid;
}

// The same for an integral, which Giac takes of each term of a sum: each root is brought
// into one form with the others of its term. sqrt(1+sqrt(x))+sqrt(2+sqrt(x)) is quick, the
// product of the two can take for ever.
bool integralTooHard(const giac::gen& g, giac::context* ctx) {
    if (g.is_symb_of_sommet(giac::at_plus) && g._SYMBptr->feuille.type == giac::_VECT)
        return std::any_of(g._SYMBptr->feuille._VECTptr->begin(), g._SYMBptr->feuille._VECTptr->end(),
                           [&](const giac::gen& term) { return integralTooHard(term, ctx); });
    if (g.is_symb_of_sommet(giac::at_neg)) return integralTooHard(g._SYMBptr->feuille, ctx);
    return rootsTooDeep(g) || rootsTooMany(g, ctx);
}

// Have two expressions the same value wherever both have one? Looked at in some places, so
// it finds a wrong branch of a root, and proves nothing.
bool sameInPlaces(giac::gen f, giac::gen g, giac::context* ctx) {
    std::vector<giac::gen> names;
    int budget = 4096;
    const auto collect = [&](const auto& self, const giac::gen& at, int depth) -> void {
        if (depth > kWalkMaxDepth || --budget < 0) return;
        if (at.type == giac::_VECT)
            for (const auto& child : *at._VECTptr) self(self, child, depth + 1);
        if (at.type == giac::_SYMB) self(self, at._SYMBptr->feuille, depth + 1);
        if (at.type == giac::_IDNT && at != giac::cst_pi && std::find(names.begin(), names.end(), at) == names.end())
            names.push_back(at);
    };
    collect(collect, f, 0);
    if (names.empty() || names.size() > 4 || budget < 0) return true;
    for (const double place : {-2.6, -0.61, 0.13, 0.41, 0.83, 1.7, 2.9, 7.3}) {
        giac::gen a = f, b = g;
        double x = place;
        for (const auto& name : names) {
            a = giac::subst(a, name, giac::gen(x), false, ctx);
            b = giac::subst(b, name, giac::gen(x), false, ctx);
            x = std::fabs(x) * 1.37 + 0.29;
        }
        const Measured before = measure(a, ctx), after = measure(b, ctx);
        const auto usual = [](const Measured& m) {
            return m.number && std::isfinite(std::abs(m.value)) && std::isfinite(m.error);
        };
        if (!usual(before) || !usual(after) || std::fabs(before.value.imag()) > 8 * before.error) continue;
        if (std::abs(before.value - after.value) >
            1e-9 * std::abs(before.value) + 1e-12 + 8 * (before.error + after.error))
            return false;
    }
    return true;
}

// Polynomials that Giac has not written back as an expression: nobody can read them.
bool internalForm(const giac::gen& g, int depth = 0) {
    if (g.type == giac::_POLY || g.type == giac::_EXT) return true;
    if (depth > kWalkMaxDepth) return false;
    if (g.type == giac::_FRAC) return internalForm(g._FRACptr->num, depth + 1) || internalForm(g._FRACptr->den, depth + 1);
    if (g.type == giac::_VECT)
        return std::any_of(g._VECTptr->begin(), g._VECTptr->end(),
                           [&](const giac::gen& child) { return internalForm(child, depth + 1); });
    return g.type == giac::_SYMB && internalForm(g._SYMBptr->feuille, depth + 1);
}

// measure() has no number when a part exceeds DBL_MAX, and there Giac chooses the signs of
// roots by guessing. numos_evalf() still has both values.
static bool sameRescaled(const giac::gen& g, const giac::gen& simple, giac::context* ctx) {
    if (g.type == giac::_VECT && simple.type == giac::_VECT && g._VECTptr->size() == simple._VECTptr->size()) {
        for (size_t i = 0; i < g._VECTptr->size(); ++i)
            if (!measure((*g._VECTptr)[i], ctx).number && !sameRescaled((*g._VECTptr)[i], (*simple._VECTptr)[i], ctx))
                return false;
        return true;
    }
    const giac::vecteur names = giac::lidnt(g);
    if (std::any_of(names.begin(), names.end(), [](const giac::gen& name) { return name != giac::cst_pi; })) return true;
    std::complex<double> before, after;
    return !complexValue(giac::numos_evalf(g, ctx), before, ctx) ||
           !complexValue(giac::numos_evalf(simple, ctx), after, ctx) ||
           std::abs(before - after) <= 1e-9 * std::abs(before);
}

// _simplify() can lose a part of a number: which one depends on the order of addresses in
// memory, so the same input is right in one program and wrong in another. The number is
// looked at before and after, and a simpler one with another value is not taken.
giac::gen simplifiedSafely(const giac::gen& g, giac::context* ctx) {
    if (rootsTooDeep(g) || rootsTooMany(g, ctx)) return g;
    giac::gen simple;
    try {
        simple = giac::_simplify(g, ctx);
    } catch (const std::length_error&) {   // its polynomials became too large
        return g;
    }
    if (simple == g) return simple;
    if (internalForm(simple)) return g;
    // The root of a polynomial by its number is not simpler than nested roots, and no
    // application can show it.
    if (!giac::lop(simple, giac::at_rootof).empty() && giac::lop(g, giac::at_rootof).empty()) return g;
    const Measured before = measure(g, ctx);
    if (!before.number) return sameInPlaces(g, simple, ctx) && sameRescaled(g, simple, ctx) ? simple : g;
    // sin(2*pi/5) is sqrt(10+2*sqrt(5))/4 and not a root of numbers with 85 digits.
    if (simple.print(ctx).size() > 2 * g.print(ctx).size() + 16) return g;
    const Measured after = measure(simple, ctx);
    if (!after.number) return sameRescaled(g, simple, ctx) ? simple : g;
    return std::abs(before.value - after.value) <= 8 * (before.error + after.error) ? simple : g;
}

// Giac simplifies a range as one expression and then takes -infinity at its end for an
// infinity without a sign. So the ends are simplified one by one, in a list too.
giac::gen simplifiedParts(const giac::gen& g, giac::context* ctx, int depth = 0) {
    const bool range = g.is_symb_of_sommet(giac::at_interval) &&
                       g._SYMBptr->feuille.type == giac::_VECT;
    const auto hasRange = [](const giac::gen& list) {
        for (const auto& child : *list._VECTptr)
            if (child.is_symb_of_sommet(giac::at_interval)) return true;
        return false;
    };
    if (depth > enginecontract::kMaxTreeDepth ||
        !(range || (g.type == giac::_VECT && hasRange(g))))
        return simplifiedSafely(g, ctx);
    const giac::gen& parts = range ? g._SYMBptr->feuille : g;
    giac::vecteur values;
    values.reserve(parts._VECTptr->size());
    for (const auto& child : *parts._VECTptr) values.push_back(simplifiedParts(child, ctx, depth + 1));
    const giac::gen out(values, parts.subtype);
    return range ? giac::symbolic(giac::at_interval, out) : out;
}

// Companion numeric form, only when it adds information.
namespace {
bool containsUndef(const giac::gen& g, int depth, int& budget);
}

// The number is taken of the value with surd(), and shown with powers as the value is.
static void approximateForm(const giac::gen& exact, bool real, giac::context* ctx, const std::string& exactText,
                            std::string& text, EngineResultNode* tree, bool* hasTree) {
    try {
        giac::gen approx = giac::numos_evalf(exact, ctx);
        if (giac::is_undef(approx) || !finiteDoubles(approx)) return;
        // Nor a list or a matrix in which an entry has no decimal.
        int approxBudget = kTreeNodeBudget, exactBudget = kTreeNodeBudget;
        if (containsUndef(approx, 0, approxBudget) && !containsUndef(exact, 0, exactBudget)) return;
        if (real) approx = asPowers(approx);
        const PrintDigits digits(ctx);
        std::string printed = approx.print(ctx);
        if (printed == exactText) return;
        text = std::move(printed);
        if (!tree || !hasTree) return;
        int budget = kTreeNodeBudget;
        genToNode(approx, ctx, *tree, 0, budget);
        enforceStructuredTreeNodeLimit(*tree);
        *hasTree = firstFallbackReason(*tree) == EngineFallbackReason::None;
    } catch (...) {
        // exact result stands on its own
    }
}

static bool complexAreaRepaired(const giac::gen& parsed, giac::gen& value, giac::context* ctx);

static MathEngineResult runTextual(giac::context* ctx, const char* expression,
                                   bool simplifyMode,
                                   EngineResultNode* outTree = nullptr,
                                   bool* outHasTree = nullptr,
                                   EngineResultNode* outApproximateTree = nullptr,
                                   bool* outHasApproximateTree = nullptr,
                                   bool calculationPolicy = false,
                                   bool real = true) {
    MathEngineResult r;
    if (outHasTree) *outHasTree = false;
    if (outHasApproximateTree) *outHasApproximateTree = false;
    if (!expression || !*expression) {
        r.status = MathEngineStatus::ParseError;
        r.diagnostic = "empty expression";
        return r;
    }
    try {
        DiagnosticCapture capture(ctx);

        giac::gen parsed;
        r.status = parseInput(expression, parsed, capture, r.diagnostic, ctx, real);
        if (r.status != MathEngineStatus::Ok) return r;

        if (calculationPolicy && invalidLogBase(parsed, ctx)) {
            r.status = MathEngineStatus::Undefined;
            r.diagnostic = "logarithm base must differ from zero and one";
            return r;
        }
        giac::gen out;
        if (exactNumberTooLarge(parsed, ctx)) {
            out = withDoubles(parsed, ctx);
            if (out.type != giac::_DOUBLE_ || !std::isfinite(out._DOUBLE_val) ||
                out._DOUBLE_val == 0.0) {
                r.status = MathEngineStatus::Unsupported;
                r.diagnostic = kNumberTooLarge;
                return r;
            }
        } else {
            out = giac::eval(parsed, giac::eval_level(ctx), ctx);
        }
        if (simplifyMode && !giac::is_undef(out) &&
            // No implicit cancellation of a variable denominator: Calculation
            // has no conditions surface on which to retain the removed hole.
            (!calculationPolicy || (!symbolicDenominator(out, ctx) &&
                                    !skipOptionalSimplify(out)))) {
            try {
                const auto simplified = simplifiedParts(out, ctx);
                // Calculation's default is a compact exact answer. Do not expand
                // asin(sin(x)) into a long floor/piecewise identity just to display
                // it. Explicit Simplify elsewhere keeps its existing policy.
                if (!calculationPolicy || (!giac::is_undef(simplified) &&
                    simplified.print(ctx).size() <= out.print(ctx).size()))
                    out = simplified;
            } catch (const std::length_error&) {
                // WHY: this Giac snapshot's optional simplifier throws from
                // vector::reserve for valid sin(pi/180). Keep the exact value
                // already obtained by eval. Explicit Simplify and bad_alloc
                // still fail; input/domain policy above is never bypassed.
                if (!calculationPolicy) throw;
            }
        }

        if (real && !giac::is_undef(out) && !complexAreaRepaired(parsed, out, ctx)) {
            r.status = MathEngineStatus::Unsupported;
            r.diagnostic = kRealNotProven;
            return r;
        }

        if (giac::is_undef(out)) {
            r.diagnostic = capture.text();
            std::string printed = out.print(ctx);
            if (!printed.empty() && printed != "undef") {
                if (!r.diagnostic.empty()) r.diagnostic += "\n";
                r.diagnostic += printed;
            }
            r.status = (r.diagnostic.find("rror") != std::string::npos)
                           ? MathEngineStatus::EvaluationError
                           : MathEngineStatus::Undefined;
            if (r.status == MathEngineStatus::Undefined && outTree && outHasTree) {
                *outTree = EngineResultNode{};
                outTree->kind = EngineNodeKind::Undefined;
                r.exactText = "undefined";
                recordStructuredTree(*outTree);
                *outHasTree = true;
            }
            return r;
        }

        if (!finiteDoubles(out)) {
            r.status = MathEngineStatus::Unsupported;
            r.diagnostic = kNumberTooLarge;
            return r;
        }
        r.status = MathEngineStatus::Ok;
        r.hasDouble = giac::has_num_coeff(out);
        r.diagnostic = capture.text();
        // Giac can write a power of its own.
        const giac::gen value = real ? realRoots(out, true, ctx) : out;
        if (real) out = asPowers(value);
        {
            const PrintDigits digits(ctx);
            r.exactText = out.print(ctx);
        }

        if (outTree && outHasTree) {
            const PrintDigits digits(ctx);
            int budget = kTreeNodeBudget;
            genToNode(out, ctx, *outTree, 0, budget);
            recordStructuredTree(*outTree);
            *outHasTree = true;
        }

        approximateForm(value, real, ctx, r.exactText, r.approximateText, outApproximateTree,
                        outHasApproximateTree);
        return r;
    } catch (const std::bad_alloc&) {
        r.status = MathEngineStatus::OutOfMemory;
        r.diagnostic = "allocation failure inside Giac";
        return r;
    } catch (const std::exception& e) {
        r.status = MathEngineStatus::EvaluationError;
        r.diagnostic = e.what();
        return r;
    } catch (...) {
        r.status = MathEngineStatus::EvaluationError;
        r.diagnostic = "unknown Giac exception";
        return r;
    }
}

bool calculusInputWithinBounds(const giac::gen& g, int depth, int& budget) {
    if (depth > kCalculusMaxDepth || --budget < 0) return false;
    switch (g.type) {
        case giac::_VECT:
            for (const auto& child : *g._VECTptr)
                if (!calculusInputWithinBounds(child, depth + 1, budget))
                    return false;
            return true;
        case giac::_SYMB:
            return calculusInputWithinBounds(g._SYMBptr->feuille,
                                             depth + 1, budget);
        case giac::_FRAC:
            return calculusInputWithinBounds(g._FRACptr->num,
                                             depth + 1, budget) &&
                   calculusInputWithinBounds(g._FRACptr->den,
                                             depth + 1, budget);
        case giac::_CPLX:
            return calculusInputWithinBounds(*g._CPLXptr,
                                             depth + 1, budget) &&
                   calculusInputWithinBounds(*(g._CPLXptr + 1),
                                             depth + 1, budget);
        default:
            return true;
    }
}

bool containsCalculusOperation(const giac::gen& g,
                               CalculusOperation operation,
                               int depth, int& budget) {
    if (depth > kCalculusMaxDepth || --budget < 0) return true;
    if (g.type == giac::_SYMB) {
        const auto sommet = g._SYMBptr->sommet;
        if ((operation == CalculusOperation::Differentiate &&
             sommet == giac::at_derive) ||
            (operation == CalculusOperation::IntegrateIndefinite &&
             sommet == giac::at_integrate)) {
            return true;
        }
        return containsCalculusOperation(g._SYMBptr->feuille, operation,
                                         depth + 1, budget);
    }
    if (g.type == giac::_VECT) {
        for (const auto& child : *g._VECTptr)
            if (containsCalculusOperation(child, operation,
                                          depth + 1, budget))
                return true;
    } else if (g.type == giac::_FRAC) {
        return containsCalculusOperation(g._FRACptr->num, operation,
                                         depth + 1, budget) ||
               containsCalculusOperation(g._FRACptr->den, operation,
                                         depth + 1, budget);
    }
    return false;
}

// The same value for another angle mode: sin(30) in degrees is sin(30*pi/180) in
// radians, and asin(1/3) is 180/pi*asin(1/3). With ctx an argument is tidied up too:
// sin(pi*x/180) from radians is sin(x). A negative budget at the end: not all of the
// value was seen, and what came back is no use.
giac::gen trigInOtherMode(const giac::gen& value, bool toRadians, int depth, int& budget,
                          giac::context* ctx = nullptr) {
    if (depth > kWalkMaxDepth) budget = 0;
    if (--budget < 0) return value;
    if (value.type == giac::_VECT) {
        giac::vecteur children;
        children.reserve(value._VECTptr->size());
        for (const auto& child : *value._VECTptr) {
            children.push_back(
                trigInOtherMode(child, toRadians, depth + 1, budget, ctx));
        }
        return giac::gen(children, value.subtype);
    }
    if (value.type == giac::_FRAC) {
        return trigInOtherMode(value._FRACptr->num, toRadians, depth + 1, budget, ctx) /
               trigInOtherMode(value._FRACptr->den, toRadians, depth + 1, budget, ctx);
    }
    if (value.type != giac::_SYMB) return value;

    const auto function = value._SYMBptr->sommet;
    giac::gen leaf =
        trigInOtherMode(value._SYMBptr->feuille, toRadians, depth + 1, budget, ctx);
    const giac::gen half(180);
    const giac::gen& to = toRadians ? giac::cst_pi : half;
    const giac::gen& from = toRadians ? half : giac::cst_pi;
    if (function == giac::at_sin || function == giac::at_cos ||
        function == giac::at_tan) {
        leaf = leaf * to / from;
        if (ctx) leaf = giac::ratnormal(leaf, ctx);
        return giac::symbolic(function, leaf);
    }
    if (function == giac::at_asin || function == giac::at_acos ||
        function == giac::at_atan) {
        return from / to * giac::symbolic(function, leaf);
    }
    return giac::symbolic(function, leaf);
}

// DEG symbolic trig is made explicit before invoking Giac algorithms that
// are unstable with a degree-mode context.
giac::gen explicitDegreeTrig(const giac::gen& value, int depth, int& budget) {
    return trigInOtherMode(value, true, depth, budget);
}

class ScopedRadianMode {
public:
    ScopedRadianMode(giac::context* context, bool forceRadians)
        : _context(context)
        , _restore(forceRadians)
        , _wasRadians(giac::angle_radian(context)) {
        if (_restore) giac::angle_radian(true, _context);
    }

    ~ScopedRadianMode() {
        if (_restore) giac::angle_radian(_wasRadians, _context);
    }

    ScopedRadianMode(const ScopedRadianMode&) = delete;
    ScopedRadianMode& operator=(const ScopedRadianMode&) = delete;

private:
    giac::context* _context;
    bool _restore;
    bool _wasRadians;
};

// Has the function a derivative wherever its value and the formula for it are finite?
// Not so for abs, floor or piecewise: the formula sign(x) gives 0 for abs(x) at 0.
bool smooth(const giac::gen& g, int depth, int& budget) {
    if (depth > kCalculusMaxDepth * 2 || --budget < 0) return false;
    if (g.type == giac::_VECT)
        return std::all_of(g._VECTptr->begin(), g._VECTptr->end(),
                           [&](const giac::gen& child) { return smooth(child, depth + 1, budget); });
    if (g.type != giac::_SYMB) return true;
    const auto& function = g._SYMBptr->sommet;
    for (const auto& known : {giac::at_plus, giac::at_neg, giac::at_prod, giac::at_inv, giac::at_pow,
                              giac::at_division, giac::at_binary_minus, giac::at_exp, giac::at_ln,
                              giac::at_sqrt, giac::at_sin, giac::at_cos, giac::at_tan, giac::at_atan,
                              giac::at_asin, giac::at_acos, giac::at_sinh, giac::at_cosh, giac::at_tanh,
                              giac::at_surd, giac::at_NTHROOT})
        if (function == known) return smooth(g._SYMBptr->feuille, depth + 1, budget);
    return false;
}

bool isNumber(const giac::gen& g, giac::context* ctx) {
    const giac::gen value = giac::evalf_double(g, 1, ctx);
    return value.type == giac::_DOUBLE_ || value.type == giac::_CPLX;
}

// Has the function complex values at x?
bool complexAt(const giac::gen& function, const giac::gen& variable, double x, giac::context* ctx) {
    return offTheRealAxis(giac::subst(function, variable, giac::gen(x), false, ctx), ctx);
}

#include "GiacRealDomain.inc"

// In real mode the area of a function that is real on the whole range is a real number. Giac
// can sum principal roots to a complex one, as for x/x^(1/3) from -8 to 8: then the value is
// taken numerically. false: there is no such number. Every other value is left alone.
static bool complexAreaRepaired(const giac::gen& parsed, giac::gen& value, giac::context* ctx) {
    if (parsed.type != giac::_SYMB ||
        (parsed._SYMBptr->sommet != giac::at_int && parsed._SYMBptr->sommet != giac::at_integrate))
        return true;
    const giac::gen& arguments = parsed._SYMBptr->feuille;
    if (arguments.type != giac::_VECT || arguments._VECTptr->size() != 4) return true;
    // As it is shown: an integral Giac left unevaluated has its number from evalf().
    const giac::gen shown = giac::evalf_double(giac::evalf(realRoots(value, true, ctx), 1, ctx), 1, ctx);
    if (shown.type != giac::_CPLX) return true;
    const double real = giac::re(shown, ctx)._DOUBLE_val, imaginary = giac::im(shown, ctx)._DOUBLE_val;
    if (!(std::fabs(imaginary) > 1e-8 * (1 + std::fabs(real)))) return true;
    const giac::vecteur& v = *arguments._VECTptr;
    // checkRealDomain() reads angles as radians.
    if (!giac::angle_radian(ctx) && (!giac::lop(v[0], giac::at_sin).empty() ||
                                     !giac::lop(v[0], giac::at_cos).empty() ||
                                     !giac::lop(v[0], giac::at_tan).empty()))
        return true;
    const giac::gen from = giac::eval(v[2], giac::eval_level(ctx), ctx);
    const giac::gen to = giac::eval(v[3], giac::eval_level(ctx), ctx);
    bool poles = false;
    if (checkRealDomain(v[0], v[1], from, to, poles, ctx) != RealDomainCheck::Real) return true;
    double number;
    // Nothing shows that a finite area over a pole is one that converges.
    if (poles || !surdQuadrature(v[0], v[1], from, to, number, ctx)) return false;
    value = giac::gen(number);
    return true;
}

// The shorter of the value and its simplified form. For a number only: with a free name
// a simplification could cancel a denominator that is 0 somewhere.
giac::gen compactNumber(const giac::gen& value, giac::context* ctx) {
    try {
        if (giac::is_undef(value) || !isNumber(value, ctx)) return value;
        const giac::gen simplified = simplifiedSafely(value, ctx);
        if (!giac::is_undef(simplified) && simplified.print(ctx).size() <= value.print(ctx).size())
            return simplified;
    } catch (const std::bad_alloc&) {
        throw;
    } catch (...) {
    }
    return value;
}

// Beside the point |u| is u or -u, unless u is 0 there.
giac::gen withoutAbs(giac::gen g, const giac::gen& variable, const giac::gen& point, giac::context* ctx) {
    for (int i = 0; i < 8; ++i) {   // the inner ones may come first
        const giac::vecteur found = mergevecteur(giac::lop(g, giac::at_abs), giac::lop(g, giac::at_sign));
        bool changed = false;
        for (const auto& item : found) {
            const giac::gen& inner = item._SYMBptr->feuille;
            const Measured there = measure(giac::subst(inner, variable, point, false, ctx), ctx);
            if (!there.number || there.value.imag() != 0 || std::fabs(there.value.real()) <= 1e-9 + 8 * there.error) continue;
            int budget = kCalculusInputNodeBudget;
            if (!smooth(inner, 0, budget)) continue;   // sqrt(x) can end there, abs() too
            const giac::gen side(there.value.real() > 0 ? 1 : -1);
            g = giac::subst(g, item, item._SYMBptr->sommet == giac::at_sign ? side : side * inner, false, ctx);
            changed = true;
            break;
        }
        if (!changed) break;
    }
    return g;
}

// w = i*u: gives u, without i in it. Only by algebra; false if that doesn't show it.
bool dividedByI(const giac::gen& w, giac::gen& u, bool& negative, giac::context* ctx) {
    if (w.is_symb_of_sommet(giac::at_neg)) {
        negative = !negative;
        return dividedByI(w._SYMBptr->feuille, u, negative, ctx);
    }
    giac::gen imaginary = w, rest = 1;
    if (w.is_symb_of_sommet(giac::at_prod) && w._SYMBptr->feuille.type == giac::_VECT) {
        imaginary = 1;
        for (const auto& factor : *w._SYMBptr->feuille._VECTptr)
            (giac::has_i(factor) ? imaginary : rest) = (giac::has_i(factor) ? imaginary : rest) * factor;
    }
    imaginary = giac::ratnormal(-giac::cst_i * imaginary, ctx);
    if (giac::has_i(imaginary) || giac::has_i(rest)) return false;
    if (isNumber(imaginary, ctx) && giac::is_strictly_positive(-imaginary, ctx)) {
        negative = !negative;
        imaginary = giac::ratnormal(-imaginary, ctx);
    }
    u = imaginary * rest;
    return true;
}

// The same expression written without i, or false. An identity, not a guess, and nothing is
// left out: erf(i*u) is i*erfi(u), then every i has to go by algebra alone.
bool withoutI(const giac::gen& g, giac::gen& real, giac::context* ctx) {
    if (!giac::has_i(g)) {
        real = g;
        return true;
    }
    giac::gen rest = g;
    giac::vecteur names, values;
    for (const auto& erf : giac::lop(g, giac::at_erf)) {
        if (!giac::has_i(erf)) continue;
        giac::gen u;
        bool negative = false;
        if (!dividedByI(erf._SYMBptr->feuille, u, negative, ctx)) return false;
        const giac::gen name(giac::identificateur(" numos_erfi" + std::to_string(names.size())));
        rest = giac::subst(rest, erf, negative ? -giac::cst_i * name : giac::cst_i * name, false, ctx);
        names.push_back(name);
        values.push_back(giac::erfi(u, ctx));
    }
    const auto normal = [&](giac::gen& part) {
        if (giac::has_i(part)) part = giac::normal(part, ctx);
        return !giac::is_undef(part) && !giac::has_i(part);
    };
    // rest = r + c1*erfi(u1) + c2*erfi(u2) + ...
    real = giac::eval(giac::subst(rest, names, giac::vecteur(names.size(), 0), false, ctx), giac::eval_level(ctx), ctx);
    if (!normal(real)) return false;
    for (size_t i = 0; i < names.size(); ++i) {
        giac::gen factor = giac::eval(giac::derive(rest, names[i], ctx), giac::eval_level(ctx), ctx);
        if (!normal(factor)) return false;
        const giac::vecteur left = giac::lidnt(factor);
        for (const auto& name : names)
            if (std::find(left.begin(), left.end(), name) != left.end()) return false;
        real = real + factor * values[i];
    }
    return true;
}

// Is a part of the function complex for every real number, and so is the function where it
// is looked at? sqrt(-1-x^2), but not sqrt(x).
bool neverReal(const giac::gen& function, const giac::gen& variable, giac::context* ctx) {
    const giac::gen part(giac::identificateur(" numos_part")), beyond = part / (giac::gen(1) - part);
    for (const auto& place : {beyond, -beyond})
        if (realdomain::Function(function, variable, place, part, ctx).over(0, 1).state != RealDomainCheck::Complex)
            return false;
    for (const double x : {-11.9, -2.6, -0.61, 0.17, 0.77, 5.3})
        if (!complexAt(function, variable, x, ctx)) return false;
    return true;
}

// A guard, not a proof: is the slope of the antiderivative the function, wherever both have a
// value at some places? Giac can take the wrong branch of a root and says nothing.
bool looksLikeAntiderivative(const giac::gen& formula, const giac::gen& function, const giac::gen& variable,
                             bool realOnly, giac::context* ctx) {
    int budget = 4096;
    std::string other;
    // With a parameter there is no number to compare. A sum of an unknown integral neither.
    if (scanIdents(function, {&variable}, 0, budget, other, ctx) != IdentScan::Valid ||
        !giac::lop(formula, giac::at_integrate).empty() || !giac::lop(formula, giac::at_rootof).empty())
        return true;
    const giac::gen slope = giac::eval(giac::derive(formula, variable, ctx), giac::eval_level(ctx), ctx);
    if (giac::is_undef(slope)) return true;
    int real = 0, usable = 0;
    for (const double x : {-7.3, -2.6, -1.3, -0.61, -0.23, 0.17, 0.41, 0.77, 1.43, 2.7, 5.3, 11.9}) {
        const auto at = [&](const giac::gen& g) { return measure(giac::subst(g, variable, giac::gen(x), false, ctx), ctx); };
        const auto usual = [](const Measured& m) {
            return m.number && std::isfinite(std::abs(m.value)) && std::isfinite(m.error) &&
                   m.error < 1e-4 * std::abs(m.value);
        };
        const auto onAxis = [](const Measured& m) { return std::fabs(m.value.imag()) <= 8 * m.error + 1e-9 * std::abs(m.value); };
        const Measured wanted = at(function);
        if (!usual(wanted) || !onAxis(wanted)) continue;
        ++real;
        const Measured got = at(slope), value = at(formula);
        // erf() of a complex number has no value here, and no use for one who asked for reals.
        if (realOnly && (value.number ? !onAxis(value) : giac::has_i(formula))) continue;
        ++usable;
        if (usual(got) && std::abs(got.value - wanted.value) >
                              1e-6 * std::abs(wanted.value) + 8 * (got.error + wanted.error))
            return false;
    }
    return real == 0 || usable > 0;
}

// undef where the function has no derivative.
giac::gen derivativeAt(const giac::gen& function, const giac::gen& variable, const giac::gen& derivative,
                       const giac::gen& point, bool realOnly, giac::context* ctx) {
    const auto at = [&](const giac::gen& g, const giac::gen& x) {
        return giac::eval(giac::subst(g, variable, x, false, ctx), giac::eval_level(ctx), ctx);
    };
    const auto finite = [&](const giac::gen& g) { return !giac::is_undef(g) && !giac::is_inf(g); };
    const auto complexNumber = [&](const giac::gen& g) {
        return isNumber(g, ctx) && giac::evalf_double(g, 1, ctx).type == giac::_CPLX;
    };
    const giac::gen here = at(function, point);
    if (!finite(here) || (realOnly && (complexNumber(point) || complexNumber(here)))) return giac::undef;
    const giac::gen place = giac::evalf_double(point, 1, ctx);
    if (realOnly && place.type == giac::_DOUBLE_) {
        const double step = 1e-6 * (1 + std::fabs(place._DOUBLE_val));
        if (complexAt(function, variable, place._DOUBLE_val - step, ctx) ||
            complexAt(function, variable, place._DOUBLE_val + step, ctx))
            return giac::undef;
    }
    const giac::gen value = at(derivative, point);
    int budget = kCalculusInputNodeBudget * 4;
    const bool sure = smooth(withoutAbs(function, variable, point, ctx), 0, budget) &&
                      smooth(withoutAbs(derivative, variable, point, ctx), 0, budget);
    if ((sure && finite(value)) || !isNumber(point, ctx)) return compactNumber(value, ctx);

    const giac::gen step(giac::identificateur(" numos_step"));
    const giac::gen slope = (giac::subst(function, variable, point + step, false, ctx) - here) / step;
    giac::gen sides[2];
    for (int side = 0; side < 2; ++side) {
        sides[side] = giac::_limit(giac::makesequence(slope, step, 0, side ? 1 : -1), ctx);
        if (!finite(sides[side]) || sides[side].is_symb_of_sommet(giac::at_limit) ||
            (realOnly && complexNumber(sides[side])))
            return giac::undef;
    }
    if (sides[0] != sides[1] && !giac::is_zero(giac::ratnormal(sides[0] - sides[1], ctx), ctx))
        return giac::undef;
    return compactNumber(sides[1], ctx);
}

MathEngineStatus computeCalculusGen(giac::context* ctx,
                                    const CalculusRequest& request,
                                    giac::gen& out,
                                    bool& unevaluated,
                                    std::string& diagnostic,
                                    const CalculusDetails* details = nullptr) {
    unevaluated = false;
    diagnostic.clear();
    if (request.expression.empty()) {
        diagnostic = "empty calculus expression";
        return MathEngineStatus::ParseError;
    }
    if (request.expression.size() > kCalculusMaxSerializedLength) {
        diagnostic = "calculus expression too long";
        return MathEngineStatus::Unsupported;
    }
    if (!unknownName(request.variable)) {
        diagnostic = "invalid or reserved calculus variable";
        return MathEngineStatus::ParseError;
    }

    const bool real = !details || details->realOnly;
    try {
        DiagnosticCapture capture(ctx);
        giac::gen authored;
        if (const auto read = parseInput(request.expression, authored, capture, diagnostic, ctx, real);
            read != MathEngineStatus::Ok)
            return read;
        int inputBudget = kCalculusInputNodeBudget;
        if (!calculusInputWithinBounds(authored, 0, inputBudget)) {
            diagnostic = kInputTooComplex;
            return MathEngineStatus::Unsupported;
        }
        if (exactNumberTooLarge(authored, ctx)) {
            diagnostic = kNumberTooLarge;
            return MathEngineStatus::Unsupported;
        }

        const bool authoredInDegrees = !giac::angle_radian(ctx);
        giac::gen places[3];   // at, lower, upper
        if (details) {
            const std::string* const texts[] = {&details->at, &details->lower, &details->upper};
            for (int i = 0; i < 3; ++i) {
                if (texts[i]->empty()) continue;
                if (const auto read = parseInput(*texts[i], places[i], capture, diagnostic, ctx, real);
                    read != MathEngineStatus::Ok)
                    return read;
                if (exactNumberTooLarge(places[i], ctx)) {
                    diagnostic = kNumberTooLarge;
                    return MathEngineStatus::Unsupported;
                }
                int angleBudget = kCalculusInputNodeBudget;
                if (authoredInDegrees) places[i] = explicitDegreeTrig(places[i], 0, angleBudget);
                if (angleBudget < 0) {
                    diagnostic = kInputTooComplex;
                    return MathEngineStatus::Unsupported;
                }
            }
        }
        if (authoredInDegrees) {
            int angleBudget = kCalculusInputNodeBudget;
            authored = explicitDegreeTrig(authored, 0, angleBudget);
            if (angleBudget < 0) {
                diagnostic = kInputTooComplex;
                return MathEngineStatus::Unsupported;
            }
        }
        // WHY: embedded Giac's symbolic derivative/integral paths are not
        // stable with a DEG context. Explicit pi/180 conversion preserves
        // authored semantics exactly while this scoped guard ensures every
        // exit restores AngleModeRuntime's synchronized mode.
        ScopedRadianMode radianMode(ctx, authoredInDegrees);
        const giac::gen variable(giac::identificateur(request.variable));
        if (request.operation == CalculusOperation::Differentiate) {
            // The registered first-derivative command evaluates authored
            // quotient/function syntax before calling the derivative kernel.
            // Like integration, parsed ASTs must enter at command level.
            out = giac::_derive(giac::makesequence(authored, variable), ctx);
            if (details && !details->at.empty())
                out = derivativeAt(authored, variable, out,
                                   giac::eval(places[0], giac::eval_level(ctx), ctx),
                                   details->realOnly, ctx);
        } else {
            // F7: integrate_gen expects an already evaluated integrand and
            // bypasses the registered command's quoted-variable evaluation,
            // exactness and integration pipeline. Invoke the real command
            // handler with typed arguments inside this same guarded context.
            // No NumOS rewrites or native fallback participate here.
            // The pinned handler ignores an undef returned while evaluating
            // its integrand (e.g. 0/0), then enters primitive integration with
            // the malformed domain value. Fail closed on Giac's own eval.
            // Match the command's quoted variable and restore it on exceptions.
            struct QuotedVariable {
                giac::vecteur* vars;
                size_t size;
                QuotedVariable(giac::context* c, const giac::gen& v)
                    : vars(c->quoted_global_vars), size(vars ? vars->size() : 0) {
                    if (vars) vars->push_back(v);
                }
                ~QuotedVariable() { if (vars) vars->resize(size); }
            };
            {
                QuotedVariable quoted(ctx, variable);
                if (giac::is_undef(giac::eval(authored, giac::eval_level(ctx), ctx))) {
                    diagnostic = "undefined calculus input";
                    return MathEngineStatus::Undefined;
                }
            } // Restore before the command applies its own binding semantics.
            // Before the integral: Giac can take very long for one that is refused anyway.
            const bool realArea = details && details->realOnly && !details->lower.empty();
            bool poles = false;
            if (realArea) {
                switch (checkRealDomain(authored, variable, giac::eval(places[1], giac::eval_level(ctx), ctx),
                                        giac::eval(places[2], giac::eval_level(ctx), ctx), poles, ctx)) {
                    case RealDomainCheck::Real: break;
                    case RealDomainCheck::Complex:
                        diagnostic = kIntegrandComplex;
                        return MathEngineStatus::Undefined;
                    case RealDomainCheck::Unknown:
                        diagnostic = kRealNotProven;
                        return MathEngineStatus::Unsupported;
                }
            }
            const bool surds = realArea && hasSurd(authored);
            const auto numericArea = [&](giac::gen& area) {
                if (surds) {
                    double number;
                    if (!surdQuadrature(giac::eval(authored, giac::eval_level(ctx), ctx), variable, places[1],
                                        places[2], number, ctx))
                        return false;
                    area = number;
                    return true;
                }
                if (!details || details->lower.empty() || !isNumber(places[1], ctx) || !isNumber(places[2], ctx) ||
                    !giac::tegral(giac::eval(authored, giac::eval_level(ctx), ctx), variable, places[1], places[2],
                                  giac::gen(1e-12), 1 << 10, area, false, ctx))
                    return false;
                area = giac::evalf_double(area, 1, ctx);
                return true;
            };
            // Between bounds Giac also looks for the places where the antiderivative has no value.
            // With abs() beside nested roots, sqrt(abs(2*x+1)+sqrt(2*x+1)), that ends or not
            // by what was calculated before.
            const giac::gen integrand = giac::eval(authored, giac::eval_level(ctx), ctx);
            const bool bounded = details && !details->lower.empty();
            // Odd roots of negative numbers: Giac integrates them as principal powers.
            const auto negative = [&](const giac::gen& bound) {
                const giac::gen value = giac::evalf_double(bound, 1, ctx);
                return bound == giac::minus_inf || (value.type == giac::_DOUBLE_ && value._DOUBLE_val < 0);
            };
            // With a root around such a root Giac can go on without end at a negative bound.
            if (integralTooHard(integrand, ctx) || (surds && slowRootDenominator(integrand)) ||
                (surds && nestedRoots(integrand) > 1 && (negative(places[1]) || negative(places[2]))) ||
                (bounded && nestedRoots(integrand) > 1 &&
                 (!giac::lop(integrand, giac::at_abs).empty() || !giac::lop(integrand, giac::at_sign).empty()))) {
                // No antiderivative in a reasonable time. An area is still a number.
                if (!numericArea(out)) {
                    diagnostic = kInputTooComplex;
                    return MathEngineStatus::Unsupported;
                }
            } else {
                try {
                    const ContextKeeper keeper(ctx);
                    out = details && !details->lower.empty()
                              ? compactNumber(giac::_integrate(giac::makesequence(authored, variable, places[1],
                                                                                  places[2]), ctx), ctx)
                              : giac::_integrate(giac::makesequence(authored, variable), ctx);
                } catch (const std::runtime_error&) {
                    // An algorithm of Giac gave up. That says nothing about the area.
                    if (!numericArea(out)) throw;
                }
            }
            // For reals i may be a step on the way, but not in the answer.
            if (details && details->realOnly && !giac::is_undef(out) && giac::lop(out, giac::at_integrate).empty() &&
                (giac::has_i(out) || !giac::lop(out, giac::at_rootof).empty())) {
                giac::gen real;
                const bool found = giac::lop(out, giac::at_rootof).empty() && withoutI(out, real, ctx);
                if (found) {
                    out = real;
                } else if (details->lower.empty()) {
                    const bool never = neverReal(authored, variable, ctx);
                    diagnostic = never ? kIntegrandComplex : kNoRealForm;
                    return never ? MathEngineStatus::Undefined : MathEngineStatus::Unsupported;
                } else if (giac::gen number; giac::has_i(out) && numericArea(number) && isNumber(number, ctx)) {
                    out = number;
                }
            }
            if ((!details || details->lower.empty()) && !giac::is_undef(out) &&
                !looksLikeAntiderivative(real ? realRoots(out, true, ctx) : out,
                                         giac::eval(authored, giac::eval_level(ctx), ctx), variable,
                                         !details || details->realOnly, ctx))
                out = giac::symbolic(giac::at_integrate, giac::makesequence(authored, variable));
            // So an exact area is kept only if the number agrees.
            if (giac::gen number; surds && !giac::is_undef(out) && !giac::is_inf(out) && numericArea(number) &&
                                  number.type == giac::_DOUBLE_) {
                const giac::gen value = giac::evalf_double(realRoots(out, true, ctx), 1, ctx);
                if (value.type != giac::_DOUBLE_ ||
                    std::fabs(value._DOUBLE_val - number._DOUBLE_val) > 1e-6 * (1 + std::fabs(number._DOUBLE_val)))
                    out = number;
            }
            // With rootof() in it, the area has neither a tree nor a number.
            if (giac::gen number; !giac::lop(out, giac::at_rootof).empty() && numericArea(number) &&
                                  isNumber(number, ctx))
                out = number;
            if (realArea && !giac::is_undef(out)) {
                if (offTheRealAxis(out, ctx)) {
                    diagnostic = kIntegrandComplex;
                    return MathEngineStatus::Undefined;
                }
                // Nothing shows that a finite area over a pole is one that converges.
                if (poles && !giac::is_inf(out)) {
                    diagnostic = kRealNotProven;
                    return MathEngineStatus::Unsupported;
                }
            }
        }
        if (details && !details->explicitAngles && authoredInDegrees && !giac::is_undef(out)) {
            int angleBudget = kTreeNodeBudget * 4;
            out = trigInOtherMode(out, false, 0, angleBudget, ctx);
            if (angleBudget < 0) return MathEngineStatus::Unsupported;
        }

        diagnostic = capture.text();
        if (giac::is_undef(out)) {
            const std::string printed = out.print(ctx);
            if (!printed.empty() && printed != "undef") {
                if (!diagnostic.empty()) diagnostic += "\n";
                diagnostic += printed;
            }
            return diagnostic.find("rror") != std::string::npos
                       ? MathEngineStatus::EvaluationError
                       : MathEngineStatus::Undefined;
        }
        int operationBudget = kTreeNodeBudget;
        unevaluated = containsCalculusOperation(
            out, request.operation, 0, operationBudget);
        return MathEngineStatus::Ok;
    } catch (const std::bad_alloc&) {
        diagnostic = "allocation failure inside Giac calculus";
        return MathEngineStatus::OutOfMemory;
    } catch (const std::exception& e) {
        diagnostic = e.what();
        return MathEngineStatus::EvaluationError;
    } catch (...) {
        diagnostic = "unknown Giac calculus exception";
        return MathEngineStatus::EvaluationError;
    }
}

MathEngineResult GiacEngine::evaluate(const char* expression, vpam::AngleMode angle, SolveDomainPolicy domain) {
    CallGuard guard(_inCall);
    if (!guard.entered()) return rejectedReentrant();
    if (!begin()) {
        MathEngineResult r;
        r.status = MathEngineStatus::OutOfMemory;
        r.diagnostic = "Giac context initialization failed";
        return r;
    }
    setContextAngle(_state->ctx, angle);
    return runTextual(_state->ctx, expression, /*simplifyMode=*/false, nullptr, nullptr, nullptr, nullptr, false,
                      domain == SolveDomainPolicy::RealOnly);
}

MathEngineResult GiacEngine::simplify(const char* expression, vpam::AngleMode angle, SolveDomainPolicy domain) {
    CallGuard guard(_inCall);
    if (!guard.entered()) return rejectedReentrant();
    if (!begin()) {
        MathEngineResult r;
        r.status = MathEngineStatus::OutOfMemory;
        r.diagnostic = "Giac context initialization failed";
        return r;
    }
    setContextAngle(_state->ctx, angle);
    return runTextual(_state->ctx, expression, /*simplifyMode=*/true, nullptr, nullptr, nullptr, nullptr, false,
                      domain == SolveDomainPolicy::RealOnly);
}

StructuredEngineResult GiacEngine::evaluateStructured(const char* expression, bool calculationPolicy,
                                                       vpam::AngleMode angle, SolveDomainPolicy domain) {
    StructuredEngineResult sr;
    CallGuard guard(_inCall);
#ifdef NATIVE_SIM
    ++g_runtimeDiagnostics.structuredEvaluations;
#endif
    if (!guard.entered()) {
        sr.base = rejectedReentrant();
        return sr;
    }
    if (!begin()) {
        sr.base.status = MathEngineStatus::OutOfMemory;
        sr.base.diagnostic = "Giac context initialization failed";
        return sr;
    }
    setContextAngle(_state->ctx, angle);
    sr.base = runTextual(_state->ctx, expression, calculationPolicy,
                         &sr.tree, &sr.hasTree,
                         &sr.approximateTree, &sr.hasApproximateTree, calculationPolicy,
                         domain == SolveDomainPolicy::RealOnly);
    if (sr.hasTree) sr.fallbackReason = firstFallbackReason(sr.tree);
    return sr;
}

StructuredEngineResult GiacEngine::transformStructured(
    AlgebraTransform operation, const char* expression, vpam::AngleMode angle, SolveDomainPolicy domain) {
    const bool real = domain == SolveDomainPolicy::RealOnly;
    StructuredEngineResult sr;
    CallGuard guard(_inCall);
    if (!guard.entered()) {
        sr.base = rejectedReentrant();
        return sr;
    }
    if (!begin()) {
        sr.base.status = MathEngineStatus::OutOfMemory;
        sr.base.diagnostic = "Giac context initialization failed";
        return sr;
    }
    if (!expression || !*expression) {
        sr.base.status = MathEngineStatus::ParseError;
        sr.base.diagnostic = "empty expression";
        return sr;
    }
    setContextAngle(_state->ctx, angle);
    try {
        DiagnosticCapture capture(_state->ctx);
        giac::gen authored;
        sr.base.status = parseInput(expression, authored, capture, sr.base.diagnostic, _state->ctx, real);
        if (!sr.base.ok()) return sr;
        // The stored variables get their values, and _factor() needs it: it leaves the
        // (x)^2-1 of the parser as it is.
        authored = giac::eval(authored, giac::eval_level(_state->ctx), _state->ctx);
        giac::gen exact;
        switch (operation) {
            case AlgebraTransform::Simplify:
                exact = simplifiedParts(authored, _state->ctx);
                break;
            case AlgebraTransform::Expand:
                exact = giac::expand(authored, _state->ctx);
                break;
            case AlgebraTransform::Factor:
                if (rootsTooDeep(authored)) {
                    sr.base.status = MathEngineStatus::Unsupported;
                    sr.base.diagnostic = kInputTooComplex;
                    return sr;
                }
                exact = giac::_factor(authored, _state->ctx);
                break;
        }
        // Simplify looks at each of its parts itself.
        if (operation != AlgebraTransform::Simplify && !giac::is_undef(exact) &&
            !sameInPlaces(authored, exact, _state->ctx))
            exact = authored;
        if (giac::is_undef(exact)) {
            sr.base.status = MathEngineStatus::Undefined;
            sr.base.diagnostic = capture.text();
            return sr;
        }
        if (!finiteDoubles(exact)) {
            sr.base.status = MathEngineStatus::Unsupported;
            sr.base.diagnostic = kNumberTooLarge;
            return sr;
        }
        sr.base.status = MathEngineStatus::Ok;
        sr.base.hasDouble = giac::has_num_coeff(exact);
        sr.base.diagnostic = capture.text();
        const giac::gen value = real ? realRoots(exact, true, _state->ctx) : exact;
        if (real) exact = asPowers(value);
        {
            const PrintDigits digits(_state->ctx);
            sr.base.exactText = exact.print(_state->ctx);
            int budget = kTreeNodeBudget;
            genToNode(exact, _state->ctx, sr.tree, 0, budget);
        }
        recordStructuredTree(sr.tree);
        sr.hasTree = true;
        sr.fallbackReason = firstFallbackReason(sr.tree);
        approximateForm(value, real, _state->ctx, sr.base.exactText, sr.base.approximateText,
                        &sr.approximateTree, &sr.hasApproximateTree);
    } catch (const std::bad_alloc&) {
        sr.base.status = MathEngineStatus::OutOfMemory;
        sr.base.diagnostic = "allocation failure inside Giac transform";
    } catch (const std::exception& e) {
        sr.base.status = MathEngineStatus::EvaluationError;
        sr.base.diagnostic = e.what();
    } catch (...) {
        sr.base.status = MathEngineStatus::EvaluationError;
        sr.base.diagnostic = "unknown Giac transform exception";
    }
    return sr;
}

StructuredEngineResult GiacEngine::taylorStructured(
    const TaylorRequest& request, vpam::AngleMode angle, SolveDomainPolicy domain) {
    const bool real = domain == SolveDomainPolicy::RealOnly;
    StructuredEngineResult sr;
    CallGuard guard(_inCall);
    if (!guard.entered()) {
        sr.base = rejectedReentrant();
        return sr;
    }
    if (!begin()) {
        sr.base.status = MathEngineStatus::OutOfMemory;
        sr.base.diagnostic = "Giac context initialization failed";
        return sr;
    }
    if (request.expression.empty() || request.center.empty() ||
        !unknownName(request.variable)) {
        sr.base.status = MathEngineStatus::ParseError;
        sr.base.diagnostic = "invalid Taylor request";
        return sr;
    }
    if (request.expression.size() > kCalculusMaxSerializedLength ||
        request.center.size() > 256 || request.order < 0 ||
        request.order > 32) {
        sr.base.status = MathEngineStatus::Unsupported;
        sr.base.diagnostic = "Taylor request exceeds limits";
        return sr;
    }
    setContextAngle(_state->ctx, angle);
    try {
        DiagnosticCapture capture(_state->ctx);
        giac::gen authored(request.expression, _state->ctx);
        giac::gen center(request.center, _state->ctx);
        if (giac::is_undef(authored) || giac::is_undef(center)) {
            sr.base.status = MathEngineStatus::ParseError;
            sr.base.diagnostic = capture.text();
            return sr;
        }
        if (real) {
            authored = realRoots(authored, true, _state->ctx);
            center = realRoots(center, true, _state->ctx);
        }
        // surd() has a derivative only as the NTHROOT that eval() makes of it.
        if (hasSurd(authored)) authored = giac::eval(authored, giac::eval_level(_state->ctx), _state->ctx);
        int inputBudget = kCalculusInputNodeBudget;
        if (!calculusInputWithinBounds(authored, 0, inputBudget)) {
            sr.base.status = MathEngineStatus::Unsupported;
            sr.base.diagnostic = "Taylor expression exceeds structural limits";
            return sr;
        }
        const giac::gen variable(giac::identificateur(request.variable));
        giac::vecteur coefficients;
        if (!giac::taylor(authored, variable, center, request.order,
                          coefficients, _state->ctx) ||
            coefficients.size() < static_cast<size_t>(request.order + 1)) {
            sr.base.status = MathEngineStatus::EvaluationError;
            sr.base.diagnostic = capture.text();
            if (sr.base.diagnostic.empty())
                sr.base.diagnostic = "Giac Taylor expansion failed";
            return sr;
        }
        coefficients.resize(static_cast<size_t>(request.order + 1));
        giac::gen exact(coefficients, giac::_LIST__VECT);
        if (real) exact = asPowers(realRoots(exact, true, _state->ctx));
        sr.base.status = MathEngineStatus::Ok;
        sr.base.exactText = exact.print(_state->ctx);
        sr.base.hasDouble = giac::has_num_coeff(exact);
        sr.base.diagnostic = capture.text();
        int budget = kTreeNodeBudget;
        genToNode(exact, _state->ctx, sr.tree, 0, budget);
        recordStructuredTree(sr.tree);
        sr.hasTree = true;
        sr.fallbackReason = firstFallbackReason(sr.tree);
    } catch (const std::bad_alloc&) {
        sr.base.status = MathEngineStatus::OutOfMemory;
        sr.base.diagnostic = "allocation failure inside Giac Taylor expansion";
    } catch (const std::exception& e) {
        sr.base.status = MathEngineStatus::EvaluationError;
        sr.base.diagnostic = e.what();
    } catch (...) {
        sr.base.status = MathEngineStatus::EvaluationError;
        sr.base.diagnostic = "unknown Giac Taylor exception";
    }
    return sr;
}

StructuredCalculusResult GiacEngine::evaluateCalculusStructured(
    const CalculusRequest& request, vpam::AngleMode angle, SolveDomainPolicy domain) {
    StructuredCalculusResult result;
    CallGuard guard(_inCall);
    if (!guard.entered()) {
        result.status = MathEngineStatus::Unsupported;
        result.diagnostic = "GiacEngine is non-reentrant: nested call rejected";
        return result;
    }
    if (!begin()) {
        result.status = MathEngineStatus::OutOfMemory;
        result.diagnostic = "Giac context initialization failed";
        return result;
    }
    setContextAngle(_state->ctx, angle);

    const bool real = domain == SolveDomainPolicy::RealOnly;
    CalculusDetails details;
    details.realOnly = real;
    details.explicitAngles = true;
    giac::gen exact;
    result.status = computeCalculusGen(
        _state->ctx, request, exact, result.unevaluated, result.diagnostic, real ? nullptr : &details);
    if (!result.ok()) return result;
    const giac::gen value = real ? realRoots(exact, true, _state->ctx) : exact;
    if (real) exact = asPowers(value);

    result.exactText = exact.print(_state->ctx);
    int treeBudget = kTreeNodeBudget;
    genToNode(exact, _state->ctx, result.tree, 0, treeBudget);
    if (result.unevaluated) {
        EngineResultNode expression = std::move(result.tree);
        result.tree = EngineResultNode{};
        result.tree.kind = EngineNodeKind::Unevaluated;
        result.tree.children.push_back(std::move(expression));
    }
    recordStructuredTree(result.tree);
    result.hasTree = true;
    result.fallbackReason = firstFallbackReason(result.tree);

    try {
        giac::gen approximate = giac::evalf(value, 1, _state->ctx);
        if (!giac::is_undef(approximate)) {
            if (real) approximate = asPowers(approximate);
            const std::string printed = approximate.print(_state->ctx);
            if (printed != result.exactText)
                result.approximateText = printed;
        }
    } catch (...) {
        // Exact Giac output remains authoritative.
    }
    return result;
}

StructuredCalculusResult GiacEngine::calculus(const CalculusRequest& request,
                                              const CalculusDetails& details, vpam::AngleMode angle) {
    StructuredCalculusResult result;
    CallGuard guard(_inCall);
    if (!guard.entered()) {
        result.diagnostic = rejectedReentrant().diagnostic;
        return result;
    }
    if (!begin()) {
        result.status = MathEngineStatus::OutOfMemory;
        return result;
    }
    giac::context* ctx = _state->ctx;
    setContextAngle(ctx, angle);
    giac::gen exact;
    result.status = computeCalculusGen(ctx, request, exact, result.unevaluated, result.diagnostic, &details);
    if (!result.ok()) return result;
    try {
        if (!finiteDoubles(exact)) {
            result.status = MathEngineStatus::Unsupported;
            result.diagnostic = kNumberTooLarge;
            return result;
        }
        result.hasDouble = giac::has_num_coeff(exact);
        const giac::gen value = details.realOnly ? realRoots(exact, true, ctx) : exact;
        if (details.realOnly) exact = asPowers(value);
        {
            const PrintDigits digits(ctx);
            result.exactText = exact.print(ctx);
            int budget = kTreeNodeBudget;
            genToNode(exact, ctx, result.tree, 0, budget);
        }
        recordStructuredTree(result.tree);
        result.hasTree = true;
        result.fallbackReason = firstFallbackReason(result.tree);
        approximateForm(value, details.realOnly, ctx, result.exactText, result.approximateText, &result.approximateTree,
                        &result.hasApproximateTree);
    } catch (const std::bad_alloc&) {
        result = {};
        result.status = MathEngineStatus::OutOfMemory;
    } catch (...) {
        result = {};
        result.status = MathEngineStatus::EvaluationError;
    }
    return result;
}

CalculusTutorVerification GiacEngine::verifyCalculusTutor(
    const CalculusRequest& request,
    const std::string& nativeResultExpression, vpam::AngleMode angle, SolveDomainPolicy domain) {
    CalculusTutorVerification verification;
    CallGuard guard(_inCall);
    if (!guard.entered()) {
        verification.diagnostic =
            "GiacEngine is non-reentrant: tutor verification rejected";
        return verification;
    }
    if (!begin()) {
        verification.diagnostic = "Giac context initialization failed";
        return verification;
    }
    setContextAngle(_state->ctx, angle);
    if (nativeResultExpression.empty() ||
        nativeResultExpression.size() > kCalculusMaxSerializedLength) {
        verification.diagnostic = "native tutor result exceeds verification limits";
        return verification;
    }

    giac::gen authoritative;
    bool unevaluated = false;
    CalculusDetails details;
    details.realOnly = domain == SolveDomainPolicy::RealOnly;
    details.explicitAngles = true;
    MathEngineStatus status = computeCalculusGen(
        _state->ctx, request, authoritative, unevaluated,
        verification.diagnostic, details.realOnly ? nullptr : &details);
    if (status != MathEngineStatus::Ok || unevaluated) {
        if (verification.diagnostic.empty())
            verification.diagnostic =
                "authoritative result is not verifiable in closed form";
        return verification;
    }

    try {
        DiagnosticCapture capture(_state->ctx);
        giac::gen native(nativeResultExpression, _state->ctx);
        if (!giac::is_undef(native) && details.realOnly) native = realRoots(native, true, _state->ctx);
        if (giac::is_undef(native)) {
            verification.diagnostic = capture.text();
            if (verification.diagnostic.empty())
                verification.diagnostic = "unable to parse native tutor result";
            return verification;
        }
        int nativeBudget = kCalculusInputNodeBudget;
        if (!calculusInputWithinBounds(native, 0, nativeBudget)) {
            verification.diagnostic =
                "native tutor result exceeds structural limits";
            return verification;
        }

        giac::gen delta = native - authoritative;
        giac::gen normalized;
        if (request.operation == CalculusOperation::IntegrateIndefinite) {
            // WHY: antiderivatives are equivalent iff their difference has
            // zero derivative. This accepts harmless additive constants while
            // remaining exact and bounded to one verification derivative.
            const giac::gen variable(giac::identificateur(request.variable));
            normalized = giac::derive(delta, variable, _state->ctx);
        } else {
            normalized = delta;
        }
        normalized = giac::_simplify(normalized, _state->ctx);
        normalized = giac::ratnormal(normalized, _state->ctx);
        verification.agreed = giac::is_zero(normalized, _state->ctx);
        verification.diagnostic = verification.agreed
            ? (request.operation == CalculusOperation::IntegrateIndefinite
                   ? "native antiderivative agrees with Giac modulo a constant"
                   : "normalized native derivative agrees with Giac")
            : "native tutor result disagrees with Giac";
        return verification;
    } catch (const std::bad_alloc&) {
        verification.diagnostic =
            "allocation failure during tutor verification";
    } catch (const std::exception& e) {
        verification.diagnostic = e.what();
    } catch (...) {
        verification.diagnostic =
            "unknown exception during tutor verification";
    }
    return verification;
}

namespace {

constexpr int kSolveWalkBudget = 800;

bool containsUndef(const giac::gen& g, int depth, int& budget) {
    if (depth > 64 || --budget < 0) return true;
    if (giac::is_undef(g)) return true;
    switch (g.type) {
        case giac::_VECT:
            for (const auto& child : *g._VECTptr)
                if (containsUndef(child, depth + 1, budget)) return true;
            return false;
        case giac::_SYMB:
            return containsUndef(g._SYMBptr->feuille, depth + 1, budget);
        case giac::_FRAC:
            return containsUndef(g._FRACptr->num, depth + 1, budget) ||
                   containsUndef(g._FRACptr->den, depth + 1, budget);
        default:
            return false;
    }
}

// A number of about 10^150 or more. ksolve.cc drops a root without a word when the square
// of one overflows a double, from 10^155: sqrt(x^2+10^200) = x+1 has one. The limit is a
// margin below that.
bool containsUnsquarable(const giac::gen& g, int depth, int& budget) {
    if (depth > 64 || --budget < 0) return true;
    switch (g.type) {
        case giac::_ZINT:
            return mpz_sizeinbase(*g._ZINTptr, 2) > 500;
        case giac::_FRAC:
            return containsUnsquarable(g._FRACptr->num, depth + 1, budget) ||
                   containsUnsquarable(g._FRACptr->den, depth + 1, budget);
        case giac::_VECT:
            for (const auto& child : *g._VECTptr)
                if (containsUnsquarable(child, depth + 1, budget)) return true;
            return false;
        case giac::_SYMB:
            return containsUnsquarable(g._SYMBptr->feuille, depth + 1, budget);
        default:
            return false;
    }
}

bool containsSolveCall(const giac::gen& g, int depth, int& budget) {
    if (depth > 64 || --budget < 0) return true;
    if (g.type == giac::_SYMB) {
        if (g._SYMBptr->sommet == giac::at_solve) return true;
        return containsSolveCall(g._SYMBptr->feuille, depth + 1, budget);
    }
    if (g.type == giac::_VECT) {
        for (const auto& child : *g._VECTptr)
            if (containsSolveCall(child, depth + 1, budget)) return true;
    } else if (g.type == giac::_FRAC) {
        return containsSolveCall(g._FRACptr->num, depth + 1, budget) ||
               containsSolveCall(g._FRACptr->den, depth + 1, budget);
    }
    return false;
}

// True as well when the walk ends early: then the budget is negative.
bool containsAnyVariable(const giac::gen& g,
                         const std::vector<giac::gen>& variables,
                         int depth, int& budget) {
    if (depth > kWalkMaxDepth) budget = 0;
    if (--budget < 0) return true;
    if (g.type == giac::_IDNT) {
        for (const auto& variable : variables)
            if (g == variable) return true;
        return false;
    }
    if (g.type == giac::_VECT) {
        for (const auto& child : *g._VECTptr)
            if (containsAnyVariable(child, variables, depth + 1, budget))
                return true;
    } else if (g.type == giac::_SYMB) {
        return containsAnyVariable(g._SYMBptr->feuille, variables,
                                   depth + 1, budget);
    } else if (g.type == giac::_FRAC) {
        return containsAnyVariable(g._FRACptr->num, variables,
                                   depth + 1, budget) ||
               containsAnyVariable(g._FRACptr->den, variables,
                                   depth + 1, budget);
    }
    return false;
}

bool splitEquality(const giac::gen& g, giac::gen& lhs, giac::gen& rhs) {
    if (g.type != giac::_SYMB || g._SYMBptr->sommet != giac::at_equal)
        return false;
    const giac::gen& leaf = g._SYMBptr->feuille;
    if (leaf.type != giac::_VECT || leaf._VECTptr->size() != 2) return false;
    lhs = leaf._VECTptr->front();
    rhs = leaf._VECTptr->back();
    return true;
}

bool exactEquivalent(const giac::gen& a, const giac::gen& b,
                     giac::context* ctx) {
    if (a == b) return true;
    try {
        return giac::is_zero(giac::ratnormal(a - b, ctx), ctx);
    } catch (...) {
        return false;
    }
}

bool realApproximation(const giac::gen& exact, giac::context* ctx,
                       double& value, std::string& printed) {
    try {
        giac::gen approx = giac::evalf_double(exact, 1, ctx);
        {
            const PrintDigits digits(ctx);
            printed = approx.print(ctx);
        }
        if (approx.type == giac::_DOUBLE_) {
            value = approx._DOUBLE_val;
            return std::isfinite(value);
        }
        if (approx.type == giac::_INT_) {
            value = static_cast<double>(approx.val);
            return true;
        }
        if (approx.type == giac::_CPLX) {
            const giac::gen& re = *approx._CPLXptr;
            const giac::gen& im = *(approx._CPLXptr + 1);
            if (im.type == giac::_DOUBLE_ && re.type == giac::_DOUBLE_ && !offTheRealAxis(exact, ctx)) {
                value = re._DOUBLE_val;
                return std::isfinite(value);
            }
        }
    } catch (...) {
        // The exact solution remains valid without a numeric companion.
    }
    return false;
}

// Not by rounding: a real root written with complex cube roots has an imaginary
// part of about 1e-16.
bool clearlyComplex(const giac::gen& exact, giac::context* ctx) {
    try {
        return offTheRealAxis(exact, ctx);
    } catch (...) {
        return false;
    }
}

// Whether a function of the equation is not real where it is put: ln(x) = ln(2*x+1) gives -1,
// where both sides are the same complex number. A constant such as ln(-2) is not looked at,
// it makes a side complex or is part of im(ln(-2)).
bool leavesTheReals(const giac::gen& g, const giac::vecteur& variables, const giac::vecteur& values,
                    int depth, int& budget, giac::context* ctx) {
    if (depth > kWalkMaxDepth || --budget < 0) return false;
    if (g.type == giac::_VECT)
        return std::any_of(g._VECTptr->begin(), g._VECTptr->end(), [&](const giac::gen& child) {
            return leavesTheReals(child, variables, values, depth + 1, budget, ctx);
        });
    if (g.type != giac::_SYMB) return false;
    if (leavesTheReals(g._SYMBptr->feuille, variables, values, depth + 1, budget, ctx)) return true;
    const auto& function = g._SYMBptr->sommet;
    const auto is = [&](std::initializer_list<const giac::unary_function_ptr*> all) {
        return std::any_of(all.begin(), all.end(), [&](const auto* one) { return function == one; });
    };
    if (!isRoot(g) && !is({giac::at_ln, giac::at_log10, giac::at_logb, giac::at_asin, giac::at_acos,
                           giac::at_acosh, giac::at_atanh}))
        return false;
    int own = kSolveWalkBudget;
    if (!containsAnyVariable(g, std::vector<giac::gen>(variables.begin(), variables.end()), 0, own)) return false;
    // A root found with numbers can be beside the end of the domain, where the function is real.
    const bool exact = std::none_of(values.begin(), values.end(), [](const giac::gen& value) { return giac::has_num_coeff(value); });
    for (const double moved : {0.0, 1e-7, -1e-7}) {
        giac::vecteur at = values;
        if (moved != 0)
            for (auto& value : at) value = giac::evalf(value, 1, ctx) * giac::gen(1 + moved) + giac::gen(moved * 1e-2);
        if (!clearlyComplex(giac::eval(giac::subst(g, variables, at, false, ctx), 1, ctx), ctx)) return false;
        if (exact) return true;
    }
    return true;
}

// Names without a value: x and a in x+a*pi.
bool hasNames(const giac::gen& g) {
    const giac::vecteur names = giac::lidnt(g);
    return std::any_of(names.begin(), names.end(), [](const giac::gen& name) { return !(name == giac::cst_pi); });
}
bool isPolynomial(const giac::gen& g, int depth = 0) {
    if (depth > kWalkMaxDepth) return false;
    if (g.type == giac::_IDNT || !hasNames(g)) return true;
    if (g.type != giac::_SYMB) return false;
    const auto& function = g._SYMBptr->sommet;
    const giac::gen& inner = g._SYMBptr->feuille;
    const auto all = [&](size_t count) {
        return inner.type == giac::_VECT
                   ? std::all_of(inner._VECTptr->begin(), inner._VECTptr->begin() + std::min(count, inner._VECTptr->size()),
                                 [&](const giac::gen& child) { return isPolynomial(child, depth + 1); })
                   : isPolynomial(inner, depth + 1);
    };
    if (function == giac::at_plus || function == giac::at_neg || function == giac::at_prod || function == giac::at_binary_minus)
        return all(SIZE_MAX);
    const bool two = inner.type == giac::_VECT && inner._VECTptr->size() == 2;
    if (two && function == giac::at_division) return !hasNames(inner._VECTptr->back()) && all(1);
    return two && function == giac::at_pow && inner._VECTptr->back().type == giac::_INT_ && inner._VECTptr->back().val >= 0 && all(1);
}

// A principal root of more than a line, or a power p/q of it, loses roots on the way:
// x^(3/2) = -1 has two beside the positive axis, and Giac gives none.
bool branchedRoot(const giac::gen& g, const std::vector<giac::gen>& variables, giac::context* ctx) {
    if (g.type != giac::_SYMB || !isRoot(g) && !g.is_symb_of_sommet(giac::at_pow)) return false;
    const giac::gen& inner = g._SYMBptr->feuille;
    const bool two = inner.type == giac::_VECT && inner._VECTptr->size() == 2;
    const giac::gen base = two ? inner._VECTptr->front() : inner;
    int budget = kSolveWalkBudget;
    if (!containsAnyVariable(base, variables, 0, budget)) return false;
    if (g.is_symb_of_sommet(giac::at_pow) && two) {
        const giac::gen power = giac::eval(inner._VECTptr->back(), 1, ctx);
        if (power.type == giac::_INT_) return false;
        if (power.type != giac::_FRAC || !giac::is_one(power._FRACptr->num)) return true;
    }
    if (!isPolynomial(base)) return true;
    for (const auto& variable : variables) {
        budget = kSolveWalkBudget;
        if (containsAnyVariable(giac::ratnormal(giac::eval(giac::derive(base, variable, ctx), 1, ctx), ctx), variables, 0, budget))
            return true;
    }
    return false;
}

// Among complex numbers e^x = 1 has the roots 2*k*pi*i, and Giac gives 0. So do the other
// functions that are made of e^x: cosh(x) = 2, 2^x = 8, x^x = 2. re(x) = 2 is true on a
// whole line, and x*conj(x) = 1 on a circle.
bool repeatsInComplex(const giac::gen& g, const std::vector<giac::gen>& variables, giac::context* ctx, int depth = 0) {
    if (depth > kWalkMaxDepth) return true;
    if (g.type == giac::_VECT)
        return std::any_of(g._VECTptr->begin(), g._VECTptr->end(), [&](const giac::gen& child) {
            return repeatsInComplex(child, variables, ctx, depth + 1);
        });
    if (g.type != giac::_SYMB) return false;
    const auto& function = g._SYMBptr->sommet;
    const giac::gen& inner = g._SYMBptr->feuille;
    int budget = kSolveWalkBudget;
    if ((function == giac::at_exp || function == giac::at_sinh || function == giac::at_cosh || function == giac::at_tanh ||
         function == giac::at_re || function == giac::at_im || function == giac::at_conj || function == giac::at_arg ||
         function == giac::at_abs || function == giac::at_sign) &&
        containsAnyVariable(inner, variables, 0, budget))
        return true;
    if (function == giac::at_pow && inner.type == giac::_VECT && inner._VECTptr->size() == 2 &&
        containsAnyVariable(inner._VECTptr->back(), variables, 0, budget))
        return true;
    // x^i = 2 as well.
    if (function == giac::at_pow && inner.type == giac::_VECT && inner._VECTptr->size() == 2 &&
        giac::has_i(inner._VECTptr->back()) && containsAnyVariable(inner._VECTptr->front(), variables, 0, budget))
        return true;
    return branchedRoot(g, variables, ctx) || repeatsInComplex(inner, variables, ctx, depth + 1);
}


// Giac solves for a general value of the other names: 1/a for a*x = 1, sqrt(a) for x^2 = a,
// and no root for |x| = a. One answer is true for every value of them only if they are
// nowhere but in the constant part of linear equations: x+a = 3.
bool dependsOnNames(const giac::vecteur& equations, const std::vector<giac::gen>& variables, giac::context* ctx) {
    for (const auto& equation : equations) {
        giac::gen left, right;
        splitEquality(equation, left, right);
        const giac::gen difference = left.eval(1, ctx) - right.eval(1, ctx);
        const giac::vecteur names = giac::lidnt(difference);
        if (std::none_of(names.begin(), names.end(), [&](const giac::gen& name) {
                return !(name == giac::cst_pi) && std::find(variables.begin(), variables.end(), name) == variables.end();
            }))
            continue;
        if (!isPolynomial(left) || !isPolynomial(right)) return true;
        for (const auto& variable : variables)
            if (hasNames(giac::ratnormal(giac::eval(giac::derive(difference, variable, ctx), 1, ctx), ctx))) return true;
    }
    return false;
}

// Whether the two sides are two different numbers there: sqrt(ln(x)) = -1 gives e, where the
// left side is 1. unsure: they differ, but not clearly more than the rounding.
bool differ(const giac::gen& lhs, const giac::gen& rhs, bool& unsure, giac::context* ctx) {
    std::complex<double> left, right;
    if (!complexValue(lhs, left, ctx) || !complexValue(rhs, right, ctx)) {
        unsure = true;
        return false;
    }
    const double apart = std::abs(left - right), size = 1 + std::abs(left) + std::abs(right);
    if (apart <= 1e-9 * size) return false;
    const Measured l = measure(lhs, ctx), r = measure(rhs, ctx);
    if (l.number && r.number && apart > 8 * (l.error + r.error)) return true;
    unsure = true;
    return false;
}

// A name that the equation does not have: c__4 in sin(x) = sqrt(1-cos(x)^2).
bool hasOtherNames(const giac::gen& value, const giac::vecteur& known) {
    const giac::vecteur names = giac::lidnt(value);
    return std::any_of(names.begin(), names.end(), [&](const giac::gen& name) {
        return !(name == giac::cst_pi) && std::find(known.begin(), known.end(), name) == known.end();
    });
}

// Whether a number found by a search is no root: on both sides of it the two sides are far
// apart, and do not come together on the way to it. ln(4-x)/(x-3) = 5 gives 3, where 0/0 is
// written with rounded numbers and the sides differ by 6 however near one comes. Beside a
// steep root, x*e^x = 20*e^x+1, they differ as much but a tenth as much ten times nearer.
bool farBeside(const giac::gen& lhs, const giac::gen& rhs, const giac::vecteur& variables,
               const giac::vecteur& values, giac::context* ctx) {
    bool far = true, together = true;
    for (const double side : {-1.0, 1.0}) {
        double apart[2], size = 1;
        for (const int near : {0, 1}) {
            giac::vecteur at;
            for (const auto& value : values) {
                const giac::gen number = giac::evalf_double(value, 1, ctx);
                if (number.type != giac::_DOUBLE_) return false;
                const double step = (near ? 1e-8 : 1e-7) * (1 + std::fabs(number._DOUBLE_val));
                at.push_back(giac::gen(number._DOUBLE_val + side * step));
            }
            std::complex<double> left, right;
            if (!complexValue(giac::eval(giac::subst(lhs, variables, at, false, ctx), 1, ctx), left, ctx) ||
                !complexValue(giac::eval(giac::subst(rhs, variables, at, false, ctx), 1, ctx), right, ctx))
                return false;
            apart[near] = std::abs(left - right);
            if (!near) size += std::abs(left) + std::abs(right);
        }
        far = far && apart[0] > 0.01 * size;
        together = together && apart[1] < 0.5 * apart[0];
    }
    return far && !together;
}

struct RawSolutionGroup {
    std::vector<giac::gen> values;
    std::vector<double> realOrder;
    std::string exactOrder;
    bool allReal = true;
};

bool unwrapSingleValue(const giac::gen& raw, const giac::gen& variable,
                       giac::gen& value) {
    value = raw;
    for (int depth = 0;
         depth < 8 && value.type == giac::_VECT &&
         value._VECTptr->size() == 1;
         ++depth) {
        value = value._VECTptr->front();
    }
    giac::gen lhs, rhs;
    if (!splitEquality(value, lhs, rhs)) return true;
    if (lhs == variable) { value = rhs; return true; }
    if (rhs == variable) { value = lhs; return true; }
    return false;
}

// ratnormal() leaves (x-y)-1 as it is until it is evaluated.
giac::gen reduced(const giac::gen& g, giac::context* ctx) {
    return giac::ratnormal(giac::eval(g, 1, ctx), ctx);
}

bool isLinearSystem(const giac::vecteur& equations, const std::vector<giac::gen>& variables, giac::context* ctx) {
    for (const auto& equation : equations) {
        giac::gen left, right;
        splitEquality(equation, left, right);
        if (!isPolynomial(left) || !isPolynomial(right)) return false;
        for (const auto& variable : variables) {
            const giac::gen factor = reduced(giac::derive(left - right, variable, ctx), ctx);
            int budget = kSolveWalkBudget;
            if (containsAnyVariable(factor, variables, 0, budget)) return false;
        }
    }
    return true;
}

StructuredSolveResult runStructuredSolve(giac::context* ctx, const std::vector<SolveEquation>& equations,
                                         const std::vector<std::string>& variableNames, SolveDomainPolicy policy,
                                         uint32_t generation);

// Two polynomial equations of which one gives an unknown outright: y in y+3*x^2+x+3 = 0.
// Put into the other, it leaves one polynomial in one unknown, whose roots are all there
// are. added: the pairs. False: the system has no such shape.
bool solveByElimination(const giac::vecteur& equations, const std::vector<giac::gen>& variables, bool complex,
                        giac::vecteur& added, uint32_t generation, giac::context* ctx) {
    if (equations.size() != 2 || variables.size() != 2) return false;
    giac::vecteur differences;
    for (const auto& equation : equations) {
        giac::gen left, right;
        splitEquality(equation, left, right);
        if (!isPolynomial(left) || !isPolynomial(right)) return false;
        differences.push_back(reduced(left - right, ctx));
    }
    for (int i = 0; i < 2; ++i)
        for (int v = 0; v < 2; ++v) {
            const giac::gen factor = reduced(giac::derive(differences[i], variables[v], ctx), ctx);
            if (hasNames(factor) || giac::is_zero(factor)) continue;
            const giac::gen &out = variables[v], &kept = variables[1 - v];
            const giac::gen value = reduced(out - differences[i] / factor, ctx);
            const giac::gen one = reduced(giac::subst(differences[1 - i], out, value, false, ctx), ctx);
            int budget = kSolveWalkBudget;
            if (!containsAnyVariable(one, {kept}, 0, budget)) return !giac::is_zero(one);   // no roots, or a line of them
            // Solved as an equation of its own, with all that is checked there.
            const StructuredSolveResult alone = runStructuredSolve(
                ctx, {{one.print(ctx), "0"}}, {kept.print(ctx)},
                complex ? SolveDomainPolicy::RealAndComplex : SolveDomainPolicy::RealOnly, generation);
            if (!alone.ok() || alone.coverage != SolveCoverage::Finite ||
                (alone.setKind != SolutionSetKind::Solutions && alone.setKind != SolutionSetKind::NoSolution))
                return false;
            for (const auto& group : alone.groups) {
                giac::gen read(group.values.front().exactText, ctx);
                if (!complex) read = realRoots(read, true, ctx);
                const giac::gen root = read.eval(1, ctx);
                giac::vecteur pair(2);
                pair[1 - v] = root;
                pair[v] = reduced(giac::subst(value, kept, root, false, ctx), ctx);
                added.push_back(giac::gen(pair, giac::_LIST__VECT));
            }
            return true;
        }
    return false;
}

bool adaptSystemGroup(const giac::gen& raw,
                      const std::vector<giac::gen>& variables,
                      RawSolutionGroup& group) {
    giac::gen branch = raw;
    for (int depth = 0;
         depth < 8 && branch.type == giac::_VECT &&
         branch._VECTptr->size() == 1 &&
         branch._VECTptr->front().type == giac::_VECT;
         ++depth) {
        branch = branch._VECTptr->front();
    }
    if (branch.type != giac::_VECT) return false;
    const giac::vecteur& elems = *branch._VECTptr;
    if (elems.size() != variables.size()) return false;

    bool anyEquality = false;
    bool allEquality = true;
    for (const auto& elem : elems) {
        giac::gen lhs, rhs;
        const bool equality = splitEquality(elem, lhs, rhs);
        anyEquality = anyEquality || equality;
        allEquality = allEquality && equality;
    }
    if (anyEquality && !allEquality) return false;

    group.values.resize(variables.size());
    if (!allEquality) {
        for (size_t i = 0; i < elems.size(); ++i) group.values[i] = elems[i];
        return true;
    }

    std::vector<bool> assigned(variables.size(), false);
    for (const auto& elem : elems) {
        giac::gen lhs, rhs;
        splitEquality(elem, lhs, rhs);
        bool matched = false;
        for (size_t i = 0; i < variables.size(); ++i) {
            if (lhs == variables[i] || rhs == variables[i]) {
                if (assigned[i]) return false;
                group.values[i] = (lhs == variables[i]) ? rhs : lhs;
                assigned[i] = true;
                matched = true;
                break;
            }
        }
        if (!matched) return false;
    }
    for (bool present : assigned)
        if (!present) return false;
    return true;
}

std::string rawGroupKey(const RawSolutionGroup& group, giac::context* ctx) {
    std::string key;
    for (const auto& value : group.values) {
        key += value.print(ctx);
        key.push_back('\x1f');
    }
    return key;
}

bool sameRawGroup(const RawSolutionGroup& a, const RawSolutionGroup& b,
                  giac::context* ctx) {
    if (a.values.size() != b.values.size()) return false;
    for (size_t i = 0; i < a.values.size(); ++i)
        if (!exactEquivalent(a.values[i], b.values[i], ctx)) return false;
    return true;
}

StructuredSolveResult rejectedSolveReentrant() {
    StructuredSolveResult result;
    result.status = MathEngineStatus::Unsupported;
    result.setKind = SolutionSetKind::Unsupported;
    result.diagnostic = "GiacEngine is non-reentrant: nested call rejected";
    return result;
}

#include "GiacComposition.inc"
#include "GiacPeriodic.inc"

StructuredSolveResult solveFailure(MathEngineStatus status,const char* diagnostic=nullptr) {
    StructuredSolveResult failure;
    failure.status=status;
    failure.coverage=SolveCoverage::Unconverted;
    // WHY: recovery must work while allocation failure remains armed. The
    // status is sufficient for the existing UI if diagnostic storage fails.
    if(diagnostic)try{failure.diagnostic=diagnostic;}
    catch(const std::bad_alloc&){failure.status=MathEngineStatus::OutOfMemory;}
    return failure;
}

// ── More roots of a transcendental equation ─────────────────────────────────
// Giac follows a few starting points and stops: 10*cos(x) = x gave 5 of its 7
// roots. Sign changes on a grid find the others. Both checks say yes when the walk ends
// early: a search too many only takes time, and without it roots could be missing.

bool transcendentalIn(const giac::gen& g, const giac::gen& variable, int depth, int& budget) {
    if (depth > kWalkMaxDepth || --budget < 0) return true;
    if (g.type == giac::_VECT) {
        for (const auto& child : *g._VECTptr)
            if (transcendentalIn(child, variable, depth + 1, budget)) return true;
        return false;
    }
    if (g.type != giac::_SYMB) return false;
    const auto function = g._SYMBptr->sommet;
    const giac::gen& inner = g._SYMBptr->feuille;
    int variableBudget = kSolveWalkBudget;
    if (function == giac::at_sin || function == giac::at_cos || function == giac::at_tan ||
        function == giac::at_asin || function == giac::at_acos || function == giac::at_atan ||
        function == giac::at_sinh || function == giac::at_cosh || function == giac::at_tanh ||
        function == giac::at_exp || function == giac::at_ln || function == giac::at_log10) {
        return containsAnyVariable(inner, {variable}, 0, variableBudget);
    }
    if (function == giac::at_pow && inner.type == giac::_VECT && inner._VECTptr->size() == 2 &&
        containsAnyVariable(inner._VECTptr->back(), {variable}, 0, variableBudget)) return true;
    return transcendentalIn(inner, variable, depth + 1, budget);
}

// False for sin(x) = 0.5: its roots repeat, a list of them never ends.
bool variableOutsideTrig(const giac::gen& g, const giac::gen& variable, int depth, int& budget) {
    if (depth > kWalkMaxDepth || --budget < 0) return true;
    if (g == variable) return true;
    if (g.type == giac::_VECT) {
        for (const auto& child : *g._VECTptr)
            if (variableOutsideTrig(child, variable, depth + 1, budget)) return true;
        return false;
    }
    if (g.type != giac::_SYMB) return false;
    const auto function = g._SYMBptr->sommet;
    if (function == giac::at_sin || function == giac::at_cos || function == giac::at_tan) return false;
    return variableOutsideTrig(g._SYMBptr->feuille, variable, depth + 1, budget);
}

// How often the unknown is written, counted up to 2.
int written(const giac::gen& g, const giac::gen& variable, int depth = 0) {
    if (depth > kWalkMaxDepth) return 2;
    if (g == variable) return 1;
    if (g.type == giac::_SYMB) return written(g._SYMBptr->feuille, variable, depth + 1);
    if (g.type != giac::_VECT) return 0;
    int out = 0;
    for (const auto& child : *g._VECTptr) out = std::min(2, out + written(child, variable, depth + 1));
    return out;
}

#include "math/giac/GiacSolveDoubts.inc"

// True when the roots were searched for numerically, so others can be missing:
// x^2*exp(-x) = 10^-6 has three, and two of them are closer than a step.
bool addScannedRoots(const giac::gen& expression, const giac::gen& variable, bool degrees,
                     giac::vecteur& raw, giac::context* ctx) {
    constexpr int kSamples = 800;
    constexpr size_t kMaxRoots = 40;
    int budget = kSolveWalkBudget;
    if (!transcendentalIn(expression, variable, 0, budget)) return false;
    budget = kSolveWalkBudget;
    if (!variableOutsideTrig(expression, variable, 0, budget)) return false;

    const auto valueAt = [&](double x) {
        const auto y = giac::evalf_double(giac::subst(expression, variable, giac::gen(x), false, ctx), 1, ctx);
        return y.type == giac::_DOUBLE_ ? y._DOUBLE_val : std::nan("");
    };
    // A number found beside 0 stands for the root 0 only if no other root is there.
    const auto isZero = [&](double root) {
        return std::fabs(root) < 1e-6 && onlyRootIsZero(expression, variable, 2 * std::fabs(root) + 1e-300, ctx);
    };
    std::vector<double> known;
    bool approximate = raw.empty();
    const size_t found = raw.size();
    double limit = degrees ? 1080.0 : 20.0;
    for (auto& item : raw) {
        giac::gen value;
        if (!unwrapSingleValue(item, variable, value)) return false;
        const auto number = giac::evalf_double(value, 1, ctx);
        if (number.type != giac::_DOUBLE_) continue;   // a complex root
        if (value.type == giac::_DOUBLE_ || value.type == giac::_REAL) {
            approximate = true;
            // 5.6e-16 found for sin(x) = x. But 1e-10 can be a root of its own beside 0.
            if (isZero(number._DOUBLE_val)) {
                item = giac::gen(0);
                known.push_back(0.0);
                continue;
            }
        }
        known.push_back(number._DOUBLE_val);
        limit = std::max(limit, std::min(1.05 * std::fabs(number._DOUBLE_val), 1e4));
    }
    if (!approximate) return false;   // exact roots are the whole answer

    // What is found beside 0 is only noise when the numbers in the equation are small.
    constexpr double kBesideZero = 1e-6;
    std::vector<double> small;
    const bool proven = rootsBesideZero(expression, variable, kBesideZero, small, ctx);
    if (proven) {
        const auto beside = [&](const giac::gen& item) {
            giac::gen value;
            if (!unwrapSingleValue(item, variable, value)) return false;
            const auto number = giac::evalf_double(value, 1, ctx);
            return number.type == giac::_DOUBLE_ && std::fabs(number._DOUBLE_val) <= kBesideZero;
        };
        raw.erase(std::remove_if(raw.begin(), raw.end(), beside), raw.end());
        for (const double root : small) raw.push_back(root == 0 ? giac::gen(0) : giac::gen(root));
    }
    const auto add = [&](double root) {
        if (proven && std::fabs(root) <= kBesideZero) return;
        const bool zero = isZero(root);
        if (zero) root = 0.0;
        for (const double other : known)
            if (std::fabs(other - root) <= 1e-6 * (1.0 + std::fabs(root))) return;
        known.push_back(root);
        raw.push_back(zero ? giac::gen(0) : giac::gen(root));
    };
    // The step is not a round number: the grid does not hit poles or zeros.
    const double step = 2.0 * limit / (kSamples - 0.37);
    double left = -limit, leftValue = valueAt(left);
    for (int i = 1; i <= kSamples && raw.size() < kMaxRoots; ++i) {
        const double right = -limit + i * step, rightValue = valueAt(right);
        // 2^x is 0 as a double from x = -1075 down, and that is not a root.
        if (rightValue == 0.0 && valueAt(right - step / 2) != 0.0 && valueAt(right + step / 2) != 0.0)
            add(right);
        if (std::isfinite(leftValue) && std::isfinite(rightValue) && leftValue * rightValue < 0.0) {
            double a = left, b = right, fa = leftValue;
            for (int k = 0; k < 200 && b - a > 1e-15 * (std::fabs(a) + std::fabs(b)); ++k) {
                const double middle = a + (b - a) / 2.0, fm = valueAt(middle);
                if (!std::isfinite(fm)) break;
                if (fm == 0.0) { a = b = middle; break; }
                if ((fm < 0.0) == (fa < 0.0)) { a = middle; fa = fm; } else b = middle;
            }
            const double root = a + (b - a) / 2.0;
            // At a pole the sign changes too, but the value grows.
            if (std::fabs(valueAt(root)) <= 1e-6 * (std::fabs(leftValue) + std::fabs(rightValue))) add(root);
        }
        left = right;
        leftValue = rightValue;
    }
    // e^x = 0.5 is solved exactly for x, only its number is a decimal.
    // e^x = -1 is solved by undoing e^x. With the unknown in two places it is a search, and
    // one that finds nothing is no proof: ln(abs(x-50)) = -sqrt(x) has two roots beside 50.
    return proven || raw.size() > found || (raw.empty() ? written(expression, variable) > 1 : !giac::has_num_coeff(expression));
}

StructuredSolveResult runStructuredSolve(
    giac::context* ctx,
    const std::vector<SolveEquation>& equations,
    const std::vector<std::string>& variableNames,
    SolveDomainPolicy policy, uint32_t generation) {
    StructuredSolveResult result;
    const auto tooComplex = [] { return solveFailure(MathEngineStatus::Unsupported, kInputTooComplex); };
    if (equations.empty() || variableNames.empty() ||
        (equations.size() == 1 && variableNames.size() != 1)) {
        result.status = MathEngineStatus::ParseError;
        result.diagnostic = "invalid equation/variable arity";
        return result;
    }
    for (const auto& name : variableNames) {
        if (!unknownName(name)) {
            result.status = MathEngineStatus::ParseError;
            result.diagnostic = "invalid or reserved solve variable: " + name;
            return result;
        }
    }

    try {
        DiagnosticCapture capture(ctx);
        const bool authoredInDegrees = !giac::angle_radian(ctx);
        std::vector<giac::gen> variables;
        variables.reserve(variableNames.size());
        // Made, not read: Giac reads gcd as a function and _n as a unit.
        for (const auto& name : variableNames) variables.push_back(giac::identificateur(name));

        giac::vecteur equationGens;
        giac::gen authoredLeft,authoredRight;
        bool containsTrig=false;
        equationGens.reserve(equations.size());
        for (const auto& equation : equations) {
            if (equation.lhs.empty() || equation.rhs.empty()) {
                result.status = MathEngineStatus::ParseError;
                result.diagnostic = "empty equation side";
                return result;
            }
            giac::gen lhs, rhs;
            for (const auto& [text, side] : {std::pair(&equation.lhs, &lhs), std::pair(&equation.rhs, &rhs)}) {
                result.status = parseInput(*text, *side, capture, result.diagnostic, ctx,
                                           policy == SolveDomainPolicy::RealOnly);
                if (!result.ok()) return result;
            }
            if(equations.size()==1){authoredLeft=lhs;authoredRight=rhs;}
            containsTrig=containsTrig||periodicSyntax(lhs)||periodicSyntax(rhs);
            if (exactNumberTooLarge(lhs, ctx) || exactNumberTooLarge(rhs, ctx)) {
                result.status = MathEngineStatus::Unsupported;
                result.setKind = SolutionSetKind::Unsupported;
                result.diagnostic = kNumberTooLarge;
                return result;
            }
            if (authoredInDegrees) {
                int leftBudget = kSolveWalkBudget, rightBudget = kSolveWalkBudget;
                lhs = explicitDegreeTrig(lhs, 0, leftBudget);
                rhs = explicitDegreeTrig(rhs, 0, rightBudget);
                if (leftBudget < 0 || rightBudget < 0) return tooComplex();
            }
            equationGens.push_back(giac::symb_equal(lhs, rhs));
        }

        if(containsTrig || (policy==SolveDomainPolicy::RealAndComplex &&
                            std::any_of(equationGens.begin(),equationGens.end(),
                                        [&](const giac::gen& e){return repeatsInComplex(e,variables,ctx);})))
            result.coverage=SolveCoverage::Representatives;
        if(containsTrig && equations.size()==1 && variables.size()==1 && policy==SolveDomainPolicy::RealOnly &&
           tryPeriodicSolve(ctx,authoredLeft,authoredRight,variables.front(),authoredInDegrees,generation,result))return result;

        const bool oldComplex = giac::complex_mode(ctx);
        const bool oldAngleRadians = giac::angle_radian(ctx);
        giac::complex_mode(policy == SolveDomainPolicy::RealAndComplex, ctx);
        giac::angle_radian(true, ctx);
        giac::vecteur raw;
        bool searched = false, unsquarable = false;
        try {
            if (equationGens.size() == 1 && variables.size() == 1) {
                // TUTOR-ENGINE-01 probe: this vendored direct solve entry can
                // loop on unevaluated parser division nodes. Match the public
                // command's side evaluation while retaining authored syntax
                // separately for domain checks (whole equality eval loses it).
                struct QuotedSolveVariable {
                    giac::context* ctx;
                    size_t size;
                    QuotedSolveVariable(giac::context* c, const giac::gen& v)
                        : ctx(c), size(c->quoted_global_vars ? c->quoted_global_vars->size() : 0) {
                        if(c->quoted_global_vars)c->quoted_global_vars->push_back(v);
                    }
                    ~QuotedSolveVariable(){if(ctx->quoted_global_vars)ctx->quoted_global_vars->resize(size);}
                } quoted(ctx,variables.front());
                giac::gen left,right;
                splitEquality(equationGens.front(),left,right);
                const giac::gen canonical=giac::symb_equal(left.eval(1,ctx),right.eval(1,ctx));
                // WHY: pinned ksolve.cc first applies exp2pow(), then overwrites
                // that result when its input is an equality. For radical nodes
                // (sqrt, surd, x^(1/n)) this loses the normalization and returns
                // [] (sqrt(x)=3, surd(x,3)=-2). The public _solve path always
                // calls equal2diff BEFORE solve; match it for every equation.
                // Keep authored equations above for domain/candidate validation
                // and never use tutor answers here.
                const giac::gen solveInput=giac::equal2diff(canonical);
                int sizeBudget = kSolveWalkBudget;
                unsquarable = !(isPolynomial(left) && isPolynomial(right)) &&
                              containsUnsquarable(solveInput, 0, sizeBudget);
                raw = giac::solve(solveInput, variables.front(),
                                  policy == SolveDomainPolicy::RealAndComplex ? 1 : 0,
                                  ctx);
                searched = addScannedRoots(solveInput, variables.front(), authoredInDegrees, raw, ctx);
            } else {
                // WHY: the public _solve applies equal2diff to every equation
                // before gsolve; its linearity test and elimination expect
                // expressions. Fed raw equalities, nonlinear systems lost roots
                // (y=x^2,y=3x -> only (0,0)) or produced relations. Authored
                // equalities in equationGens stay untouched for verification.
                // gsolve() loses roots: of a product in one order of the equations, and of
                // written out ones where a root is only a number. So it is asked both ways,
                // and the roots of both are checked in the equations as they were written.
                giac::vecteur differences, expanded;
                for (const auto& equation : equationGens) {
                    differences.push_back(giac::equal2diff(equation));
                    expanded.push_back(giac::expand(differences.back(), ctx));
                }
                const giac::vecteur names(variables.begin(), variables.end());
                const bool complex = policy == SolveDomainPolicy::RealAndComplex;
                raw = giac::gsolve(differences, names, complex, /*evalf_after=*/0, ctx);
                if (!isLinearSystem(equationGens, variables, ctx)) {
                    const giac::vecteur other = giac::gsolve(expanded, names, complex, /*evalf_after=*/0, ctx);
                    raw.insert(raw.end(), other.begin(), other.end());
                    giac::vecteur outright;
                    // Nothing else says that no root of a system was lost.
                    if (solveByElimination(equationGens, variables, complex, outright, generation, ctx)) raw = outright;
                    else searched = true;
                }
            }
        } catch (...) {
            giac::complex_mode(oldComplex, ctx);
            giac::angle_radian(oldAngleRadians, ctx);
            throw;
        }
        giac::complex_mode(oldComplex, ctx);
        giac::angle_radian(oldAngleRadians, ctx);

        // Solved in radians: sin(pi/180) for asin(x) = 1 is sin(1) in degrees.
        const auto inOwnMode = [&](giac::gen& value) {   // false: too complex
            if (!authoredInDegrees) return true;
            int budget = kSolveWalkBudget;
            value = trigInOtherMode(value, false, 0, budget, ctx);
            return budget >= 0;
        };
        const bool real = policy == SolveDomainPolicy::RealOnly;
        // Giac can write a power of its own, whose principal value the checks would take.
        if (real)
            for (auto& item : raw) item = realRoots(item, true, ctx);
        giac::gen all(raw, giac::_LIST__VECT);
        if (inOwnMode(all)) result.rawExactText = (real ? asPowers(all) : all).print(ctx);
        result.diagnostic = capture.text();
        // ksolve.cc prints this when it could not isolate the variable.
        searched = searched || result.diagnostic.find("switching to approx") != std::string::npos;
        const bool conditional = dependsOnNames(equationGens, variables, ctx);
        searched = searched || conditional || unsquarable;
        if (searched && result.coverage == SolveCoverage::Finite)
            result.coverage = SolveCoverage::Searched;

        int undefBudget = kSolveWalkBudget;
        if (containsUndef(giac::gen(raw, giac::_LIST__VECT), 0, undefBudget)) {
            result.status = MathEngineStatus::Undefined;
            result.setKind = SolutionSetKind::Unsupported;
            if (result.diagnostic.empty())
                result.diagnostic = "Giac returned an undefined solution";
            return result;
        }
        const auto unproven = [&] {
            result.status = MathEngineStatus::Unsupported;
            result.setKind = SolutionSetKind::Unsupported;
            result.diagnostic = "no root was found, but there can be one for some values of the other names";
            return result;
        };
        // NumOS: claims that the checks below find unproven are taken back.
        const bool single = equationGens.size() == 1 && variables.size() == 1;
        giac::gen left, right;
        if (single) splitEquality(equationGens.front(), left, right);
        const auto withdrawn = [&](const char* why) {
            result.status = MathEngineStatus::Unsupported;
            result.setKind = SolutionSetKind::Unsupported;
            result.groups.clear();
            result.rawExactText.clear();
            result.diagnostic = why;
            return result;
        };
        const auto undefinedAt = [&](long double x) {
            long double a = 0, b = 0;
            return (solve_doubts::value(left, variables.front(), x, authoredInDegrees, a) && !std::isfinite(a)) ||
                   (solve_doubts::value(right, variables.front(), x, authoredInDegrees, b) && !std::isfinite(b));
        };
        // With complex numbers ln() and sqrt() of a negative number have values.
        const auto plain = [&](const giac::gen& side) {
            return giac::lop(side, giac::at_ln).empty() && giac::lop(side, giac::at_log10).empty() &&
                   giac::lop(side, giac::at_sqrt).empty();
        };
        const bool domainKnown = real || (single && plain(left) && plain(right));
        // ksolve.cc prints this where it shifted a polynomial: roots can be lost there.
        bool unsure = false, noNone = result.diagnostic.find("shifted polynomial") != std::string::npos;
        const char* why = "the roots of this equation cannot be proven";
        size_t proven = 0;   // real roots of a polynomial, counted by the signs
        bool cancelled = false;   // a coefficient that only Giac shows to be 0
        std::vector<std::pair<giac::gen, bool>> difference;
        if (single) {
            solve_doubts::terms(left, false, difference);
            solve_doubts::terms(right, true, difference);
            const giac::gen& name = variables.front();
            if (solve_doubts::hiddenZero(difference, name, authoredInDegrees, ctx) ||
                solve_doubts::anyHiddenZero(left, name, authoredInDegrees, ctx) ||
                solve_doubts::anyHiddenZero(right, name, authoredInDegrees, ctx))
                return withdrawn("a constant of the equation can be 0");
            {
                const auto free = [&](bool constant) {
                    return solve_doubts::freeBase(left, name, authoredInDegrees, constant) ||
                           solve_doubts::freeBase(right, name, authoredInDegrees, constant);
                };
                unsure = free(false);
                noNone = noNone || free(true);
            }
            solve_doubts::Poly p, q;
            if (solve_doubts::polynomial(left, name, authoredInDegrees, p) &&
                solve_doubts::polynomial(right, name, authoredInDegrees, q)) {
                // x*ln(4) = 2*x*ln(2): two irrational coefficients that cancel in numbers only.
                // The same coefficient on both sides, as in x^2+pi = 3*x+pi, is 0 exactly.
                for (size_t i = 0; i < std::min(p.size(), q.size()); ++i)
                    if (p[i] != 0 && std::fabs(p[i] * 1000 - std::round(p[i] * 1000)) > 1e-9L &&
                        std::fabs(p[i] - q[i]) <= 1e-15L * std::fabs(p[i])) {
                        if (!solve_doubts::coefficientVanishes(left - right, name, i, ctx))
                            return withdrawn("a coefficient of the equation can be 0");
                        q[i] = p[i];
                        cancelled = true;
                    }
                p.resize(std::max(p.size(), q.size()), 0);
                for (size_t i = 0; i < q.size(); ++i) p[i] -= q[i];
                while (p.size() > 1 && p.back() == 0) p.pop_back();
                long double bound = 1;   // Fujiwara: no root is farther from 0
                for (size_t i = 0; i + 1 < p.size(); ++i)
                    bound = std::max(bound, 2 * std::pow(std::fabs(p[i] / p.back()), 1.0L / (p.size() - 1 - i)));
                // A root put back in doubles overflows, and was dropped as none.
                if ((p.size() - 1) * std::log10(bound) > 308) unsure = noNone = true;
                else if (p.size() > 2) {
                    solve_doubts::Poly slope;
                    for (size_t i = 1; i < p.size(); ++i) slope.push_back(p[i] * i);
                    // It only touches 0, or misses it by rounding.
                    for (const long double x : solve_doubts::realRootsOf(slope, bound)) {
                        long double size = 0;
                        const long double v = solve_doubts::at(p, x, &size);
                        if (raw.empty() && std::fabs(v) <= 1e-15L * size) noNone = true;
                    }
                    proven = solve_doubts::realRootsOf(p, bound).size();
                    if (proven && raw.empty()) noNone = true;
                }
            }
        }
        if (unsure && result.coverage == SolveCoverage::Finite) result.coverage = SolveCoverage::Searched;
        if (raw.empty() && noNone) return withdrawn(why);
        if (raw.empty() && conditional) return unproven();
        if (raw.empty()) {
            result.status = MathEngineStatus::Ok;
            result.setKind = SolutionSetKind::NoSolution;
            return result;
        }

        std::vector<RawSolutionGroup> normalized;
        normalized.reserve(raw.size());
        giac::vecteur known;
        for (const auto& equation : equationGens)
            for (const auto& name : giac::lidnt(equation)) known.push_back(name);
        bool dropped = false;
        for (const auto& rawItem : raw) {
            RawSolutionGroup group;
            bool excludedCandidate=false;
            if (variables.size() == 1) {
                giac::gen value;
                if (!unwrapSingleValue(rawItem, variables.front(), value)) {
                    result.status = MathEngineStatus::Unsupported;
                    result.setKind = SolutionSetKind::Unsupported;
                    result.diagnostic = "unsupported Giac equality solution shape";
                    return result;
                }
                group.values.push_back(value);
            } else if (!adaptSystemGroup(rawItem, variables, group)) {
                result.status = MathEngineStatus::Unsupported;
                result.setKind = SolutionSetKind::Unsupported;
                result.diagnostic = "unsupported Giac system solution shape";
                return result;
            }

            if (std::any_of(group.values.begin(), group.values.end(),
                            [&](const giac::gen& value) { return hasOtherNames(value, known); })) {
                result.status = MathEngineStatus::Unsupported;
                result.setKind = SolutionSetKind::Unsupported;
                result.groups.clear();
                result.rawExactText.clear();
                result.diagnostic = "Giac described the roots with a parameter of its own";
                return result;
            }

            // EQUATIONS-APP-REBUILD-01: the pinned gsolve may return relations
            // even for a nonlinear system (x^2=1,y=x -> 1/(2*x),1/(2*x)).
            // A free identifier alone is not evidence of a solution family.
            // Validate a proposed family against the original, unsimplified
            // authored equations before allowing the AllValues classification.
            // All substitution/evaluation remains in Giac; no user bindings.
            struct VerificationScope {
                giac::context* ctx;
                bool angleWasRadians;
                size_t quotedSize;
                VerificationScope(giac::context* c, const std::vector<giac::gen>& vars)
                    : ctx(c), angleWasRadians(giac::angle_radian(c)),
                      quotedSize(c->quoted_global_vars ? c->quoted_global_vars->size() : 0) {
                    if(ctx->quoted_global_vars)
                        ctx->quoted_global_vars->insert(ctx->quoted_global_vars->end(),vars.begin(),vars.end());
                    // WHY: vector growth may throw; do it before changing angle
                    // state, since a failed constructor has no destructor.
                    giac::angle_radian(true,ctx);
                }
                ~VerificationScope() {
                    giac::angle_radian(angleWasRadians,ctx);
                    if(ctx->quoted_global_vars) ctx->quoted_global_vars->resize(quotedSize);
                }
            };
            {
                VerificationScope scope(ctx,variables);
                bool familyCandidate=false;
                for(const auto& value:group.values) {
                    int budget=kSolveWalkBudget;
                    familyCandidate=familyCandidate || containsAnyVariable(value,variables,0,budget);
                }
                for(const auto& original:equationGens) {
                    giac::gen lhs,rhs; splitEquality(original,lhs,rhs);
                    const giac::vecteur vars(variables.begin(),variables.end());
                    const giac::vecteur vals(group.values.begin(),group.values.end());
                    int domainBudget=kSolveWalkBudget;
                    if(!familyCandidate && policy==SolveDomainPolicy::RealOnly &&
                       (leavesTheReals(lhs,vars,vals,0,domainBudget,ctx)||leavesTheReals(rhs,vars,vals,0,domainBudget,ctx))) {
                        excludedCandidate=true;
                        break;
                    }
                    if(!familyCandidate &&
                       std::any_of(vals.begin(),vals.end(),[](const giac::gen& v){return giac::has_num_coeff(v);}) &&
                       farBeside(lhs,rhs,vars,vals,ctx)) {
                        if(result.coverage==SolveCoverage::Finite) result.coverage=SolveCoverage::Searched;
                        excludedCandidate=true;
                        break;
                    }
                    lhs=giac::eval(giac::subst(lhs,vars,vals,false,ctx),1,ctx);
                    rhs=giac::eval(giac::subst(rhs,vars,vals,false,ctx),1,ctx);
                    if(!familyCandidate && (giac::is_undef(lhs)||giac::is_undef(rhs)||giac::is_inf(lhs)||giac::is_inf(rhs))) {
                        excludedCandidate=true;
                        break;
                    }
                    // Not for numbers found by a search: they are near a root, not on it.
                    if(!familyCandidate && std::none_of(vals.begin(),vals.end(),[](const giac::gen& v){return giac::has_num_coeff(v)||hasNames(v);}) &&
                       !hasNames(lhs) && !hasNames(rhs)) {
                        bool unsure=false;
                        if(differ(lhs,rhs,unsure,ctx)) excludedCandidate=true;
                        // Giac gave a number that is no root, so it may not have them all.
                        if((excludedCandidate||unsure) && result.coverage==SolveCoverage::Finite)
                            result.coverage=SolveCoverage::Searched;
                        if(excludedCandidate)break;
                    }
                    if(familyCandidate && (giac::is_undef(lhs) || giac::is_undef(rhs) || !exactEquivalent(lhs,rhs,ctx))) {
                        result.status=MathEngineStatus::Unsupported;
                        result.setKind=SolutionSetKind::Unsupported;
                        result.groups.clear();
                        result.diagnostic="Giac output could not be verified against the original equations; no solution set is asserted";
                        return result;
                    }
                }
            }
            if(excludedCandidate){dropped=true;continue;}
            // NumOS: at an integer or a fraction a divisor that is 0 shows without rounding.
            if (domainKnown && single && group.values.size() == 1 &&
                (group.values[0].type == giac::_INT_ || group.values[0].type == giac::_FRAC)) {
                long double x = 0;
                if (solve_doubts::value(group.values[0], variables.front(), 0, false, x) && undefinedAt(x)) {
                    dropped = true;
                    continue;
                }
            }
            // NumOS: a root must fit the equation far better than to a fixed residual, and a
            // divisor there must be more than rounding.
            if (single && group.values.size() == 1) {
                const giac::gen& root = group.values[0];
                const bool rational = root.type == giac::_INT_ || root.type == giac::_ZINT || root.type == giac::_FRAC;
                long double x = 0;
                const auto approx = giac::evalf_double(root, 1, ctx);
                if (rational ? solve_doubts::value(root, variables.front(), 0, false, x) : approx.type == giac::_DOUBLE_) {
                    if (!rational) x = approx._DOUBLE_val;
                    // One term, as (x^2-7)*(x+sqrt(3)^2)/(x^2-7), has no size but its own rounding.
                    if (rational && solve_doubts::farFromZero(difference, variables.front(), x, authoredInDegrees) &&
                        !solve_doubts::vanishes(giac::subst(left - right, variables.front(), root, false, ctx),
                                                variables.front(), ctx))
                        return withdrawn("a root does not fit the equation");
                    if (solve_doubts::divisorCancels(left, variables.front(), x, authoredInDegrees) ||
                        solve_doubts::divisorCancels(right, variables.front(), x, authoredInDegrees))
                        return withdrawn("a divisor can be 0 at a root");
                }
            }
            // Giac can still divide by the coefficient that is 0: x*4*atan(1) = pi*x+1.
            if (cancelled && !solve_doubts::finiteRoot(group.values[0], variables.front(), ctx))
                return withdrawn("a divisor can be 0 at a root");
            for (auto& value : group.values)
                if (!inOwnMode(value)) return tooComplex();
            // The search can also find a complex root: x^x = 0.1.
            if (policy == SolveDomainPolicy::RealOnly &&
                std::any_of(group.values.begin(), group.values.end(),
                            [&](const giac::gen& value) { return clearlyComplex(value, ctx); })) {
                dropped = true;
                continue;
            }

            for (auto& value : group.values) {
                try {
                    value = giac::ratnormal(value, ctx);
                    if (real) value = realRoots(value, true, ctx);
                } catch (...) {
                    // Keep Giac's exact solve value if normalization declines.
                }
                int solveBudget = kSolveWalkBudget;
                if (containsSolveCall(value, 0, solveBudget)) {
                    result.status = MathEngineStatus::Unsupported;
                    result.setKind = SolutionSetKind::Unsupported;
                    result.diagnostic = "Giac left the solve operation unevaluated";
                    return result;
                }
                int variableBudget = kSolveWalkBudget;
                const bool open = containsAnyVariable(value, variables, 0, variableBudget);
                if (variableBudget < 0) return tooComplex();
                if (open) {
                    if (domainKnown && single && (undefinedAt(0) || undefinedAt(1) || undefinedAt(-1)))
                        return withdrawn("the equation is not defined for every value");
                    result.status = MathEngineStatus::Ok;
                    result.setKind = SolutionSetKind::AllValues;
                    result.groups.clear();
                    return result;
                }
                double realValue = 0.0;
                std::string approximateText;
                if (realApproximation(value, ctx, realValue,
                                      approximateText)) {
                    group.realOrder.push_back(realValue);
                } else {
                    group.allReal = false;
                }
            }
            group.exactOrder = rawGroupKey(group, ctx);
            normalized.push_back(std::move(group));
        }

        if (normalized.empty() && noNone) return withdrawn(why);
        if (normalized.empty() && conditional) return unproven();
        std::stable_sort(normalized.begin(), normalized.end(),
                         [](const RawSolutionGroup& a,
                            const RawSolutionGroup& b) {
                             // WHY: numeric approximations are used only as
                             // ordering keys; the retained/displayed values
                             // remain Giac's exact gens. This gives natural,
                             // stable order for real roots such as 30,150
                             // without reconstructing exact data from doubles.
                             if (a.allReal != b.allReal)
                                 return a.allReal;  // real groups first
                             if (a.allReal) {
                                 return std::lexicographical_compare(
                                     a.realOrder.begin(), a.realOrder.end(),
                                     b.realOrder.begin(), b.realOrder.end());
                             }
                             return a.exactOrder < b.exactOrder;
                         });
        std::vector<RawSolutionGroup> unique;
        unique.reserve(normalized.size());
        for (auto& group : normalized) {
            bool duplicate = false;
            for (const auto& accepted : unique) {
                if (sameRawGroup(group, accepted, ctx)) {
                    duplicate = true;
                    break;
                }
            }
            if (!duplicate) unique.push_back(std::move(group));
        }

        result.groups.reserve(unique.size());
        for (const auto& rawGroup : unique) {
            StructuredSolutionGroup group;
            group.values.reserve(rawGroup.values.size());
            for (size_t i = 0; i < rawGroup.values.size(); ++i) {
                StructuredSolution solution;
                solution.variable = variableNames[i];
                const giac::gen shown = real ? asPowers(rawGroup.values[i]) : rawGroup.values[i];
                {
                    const PrintDigits digits(ctx);
                    solution.exactText = shown.print(ctx);
                    int treeBudget = kTreeNodeBudget;
                    genToNode(shown, ctx, solution.exactValue, 0, treeBudget);
                }
                recordStructuredTree(solution.exactValue);
                solution.hasApproximateReal = realApproximation(
                    rawGroup.values[i], ctx, solution.approximateReal,
                    solution.approximateText);
                group.values.push_back(std::move(solution));
            }
            result.groups.push_back(std::move(group));
        }
        if (proven > result.groups.size() && result.coverage == SolveCoverage::Finite)
            result.coverage = SolveCoverage::Searched;
        // rootof() can stand for a number that is not the root: 1/sqrt(x-10^6*sqrt(3)) =
        // 1/sqrt(c) gave one near 10^47, not real, and "no solution" was called complete.
        if (dropped && result.groups.empty() && result.coverage == SolveCoverage::Finite &&
            !giac::lop(giac::gen(raw, giac::_LIST__VECT), giac::at_rootof).empty())
            result.coverage = SolveCoverage::Searched;
        // The text of the answer does not name what was dropped from it.
        if (dropped) {
            result.rawExactText = "list[";
            for (const auto& group : result.groups) {
                std::string one;
                for (const auto& value : group.values) one += (one.empty() ? "" : ",") + value.exactText;
                if (result.rawExactText.back() != '[') result.rawExactText += ',';
                result.rawExactText += variables.size() == 1 ? one : "[" + one + "]";
            }
            result.rawExactText += ']';
        }
        // A root that is only a number was found by a search, so there can be others. Not
        // for a polynomial: its roots are isolated one by one, all of them. Nor with the unknown
        // in one place: e^x = 0.5 is undone, only the number for x is a decimal.
        const bool polynomial = std::all_of(equationGens.begin(), equationGens.end(), [](const giac::gen& equation) {
            giac::gen left, right;
            splitEquality(equation, left, right);
            return isPolynomial(left) && isPolynomial(right);
        });
        if (!polynomial && result.coverage == SolveCoverage::Finite && variables.size() == 1 &&
            written(equationGens.front(), variables.front()) > 1 &&
            std::any_of(unique.begin(), unique.end(), [](const RawSolutionGroup& group) {
                return std::any_of(group.values.begin(), group.values.end(),
                                   [](const giac::gen& value) { return giac::has_num_coeff(value); });
            }))
            result.coverage = SolveCoverage::Searched;
        result.status = MathEngineStatus::Ok;
        result.setKind = result.groups.empty()?SolutionSetKind::NoSolution:SolutionSetKind::Solutions;
        return result;
    } catch (const std::bad_alloc&) {
        return solveFailure(MathEngineStatus::OutOfMemory);
    } catch (const std::exception& e) {
        return solveFailure(MathEngineStatus::EvaluationError,e.what());
    } catch (...) {
        return solveFailure(MathEngineStatus::EvaluationError,"unknown Giac solve exception");
    }
    return result;
}

} // namespace

StructuredSolveResult GiacEngine::solveStructured(
    const SolveEquation& equation, const std::string& variable,
    SolveDomainPolicy policy, vpam::AngleMode angle) {
    CallGuard guard(_inCall);
#ifdef NATIVE_SIM
    ++g_runtimeDiagnostics.structuredSolves;
#endif
    if (!guard.entered()) return rejectedSolveReentrant();
    if (!begin()) {
        StructuredSolveResult result;
        result.status = MathEngineStatus::OutOfMemory;
        result.diagnostic = "Giac context initialization failed";
        return result;
    }
    try {
        setContextAngle(_state->ctx, angle);
        return runStructuredSolve(_state->ctx, {equation}, {variable}, policy,_generation);
    } catch(const std::bad_alloc&) {return solveFailure(MathEngineStatus::OutOfMemory);}
}

bool GiacEngine::periodicAnswerCurrent(const StructuredSolveResult& answer, vpam::AngleMode angle) {
    if(answer.origin!=SolveOrigin::GiacAllTrig)return true;
    if(answer.engineGeneration!=_generation||answer.degrees!=(angle==vpam::AngleMode::DEG))return false;
    CallGuard guard(_inCall);if(!guard.entered()||!begin())return false;
    try {
        for(const auto& f:answer.families)if(_state->ctx->tabptr&&_state->ctx->tabptr->find(f.variable.c_str())!=_state->ctx->tabptr->end())return false;
        for(const auto& b:answer.bindings)if(giac::gen(b.name,_state->ctx).eval(1,_state->ctx).print(_state->ctx)!=b.value)return false;}
    catch(...){return false;}return true;
}
SetComparison GiacEngine::comparePeriodicSets(const std::vector<AffinePeriodicFamily>& left,
                                             const std::vector<AffinePeriodicFamily>& right) {
    CallGuard guard(_inCall);if(!guard.entered()||!begin())return SetComparison::Unknown;
    try {DiagnosticCapture capture(_state->ctx);return comparePeriodic(_state->ctx,left,right);}
    catch(...){return SetComparison::Unknown;}
}
#ifdef NATIVE_SIM
void GiacEngine::debugPeriodicFault(unsigned fault){g_periodicFault=fault;}
uint64_t GiacEngine::debugPeriodicContextState() const {
    if(!_state||!_state->ctx)return 0;
    auto* c=_state->ctx;
    return uint64_t(giac::all_trig_sol(c))|uint64_t(giac::angle_radian(c))<<1|
        uint64_t(giac::complex_mode(c))<<2|
        uint64_t(c->quoted_global_vars?c->quoted_global_vars->size():0)<<8;
}
#endif

StructuredSolveResult GiacEngine::solveSystemStructured(
    const std::vector<SolveEquation>& equations,
    const std::vector<std::string>& solveVariables,
    SolveDomainPolicy policy, vpam::AngleMode angle) {
    CallGuard guard(_inCall);
#ifdef NATIVE_SIM
    ++g_runtimeDiagnostics.structuredSolves;
#endif
    if (!guard.entered()) return rejectedSolveReentrant();
    if (!begin()) {
        StructuredSolveResult result;
        result.status = MathEngineStatus::OutOfMemory;
        result.diagnostic = "Giac context initialization failed";
        return result;
    }
    setContextAngle(_state->ctx, angle);
    return runStructuredSolve(_state->ctx, equations, solveVariables, policy,_generation);
}

#ifdef NUMOS_GIAC_HOST_HARNESS
bool GiacEngine::debugStructuredSolveAdapterForms() {
    CallGuard guard(_inCall);
    if (!guard.entered() || !begin()) return false;

    giac::context* ctx = _state->ctx;
    const giac::gen x(giac::identificateur("x"));
    const giac::gen y(giac::identificateur("y"));

    // Single-value adapter: [[x=2]] -> 2.
    const giac::gen xEquality = giac::symb_equal(x, giac::gen(2));
    giac::vecteur nestedOnceItems;
    nestedOnceItems.push_back(xEquality);
    const giac::gen nestedOnce(nestedOnceItems, giac::_LIST__VECT);
    giac::vecteur nestedTwiceItems;
    nestedTwiceItems.push_back(nestedOnce);
    const giac::gen nestedTwice(nestedTwiceItems, giac::_LIST__VECT);
    giac::gen singleValue;
    if (!unwrapSingleValue(nestedTwice, x, singleValue) ||
        !exactEquivalent(singleValue, giac::gen(2), ctx)) {
        return false;
    }

    // System adapter: equality order is deliberately y,x; output must follow
    // the requested UI order x,y.
    giac::vecteur equalitySystemItems;
    equalitySystemItems.push_back(giac::symb_equal(y, giac::gen(1)));
    equalitySystemItems.push_back(giac::symb_equal(x, giac::gen(2)));
    const giac::gen equalitySystem(equalitySystemItems, giac::_LIST__VECT);
    RawSolutionGroup group;
    const std::vector<giac::gen> variables{x, y};
    return adaptSystemGroup(equalitySystem, variables, group) &&
           group.values.size() == 2 &&
           exactEquivalent(group.values[0], giac::gen(2), ctx) &&
           exactEquivalent(group.values[1], giac::gen(1), ctx);
}

StructuredResultDiagnostics
GiacEngine::debugStructuredResultDiagnostics() const {
    return g_structuredDiagnostics;
}

void GiacEngine::debugResetStructuredResultDiagnostics() {
    g_structuredDiagnostics = StructuredResultDiagnostics{};
}

void GiacEngine::debugRecordStructuredResultLayout(uint16_t width,
                                                   uint16_t height) {
    g_structuredDiagnostics.maximumRenderedWidth = std::max(
        g_structuredDiagnostics.maximumRenderedWidth, width);
    g_structuredDiagnostics.maximumRenderedHeight = std::max(
        g_structuredDiagnostics.maximumRenderedHeight, height);
}
#endif

void GiacEngine::release(const char* name) {
    CallGuard guard(_inCall);
    if (guard.entered() && begin() && _state->ctx->tabptr) _state->ctx->tabptr->erase(name);
}

bool GiacEngine::readsAsName(const std::string& name) {
    CallGuard guard(_inCall);
    if (!guard.entered() || !begin()) return false;
    try {
        DiagnosticCapture capture(_state->ctx);
        const giac::gen read(name, _state->ctx);
        return read.type == giac::_IDNT && read == giac::gen(giac::identificateur(name));
    } catch (const std::bad_alloc&) {
        throw;
    } catch (...) {
        return false;
    }
}

std::string GiacEngine::inAngleMode(const std::string& exactText, vpam::AngleMode from,
                                    vpam::AngleMode to) {
    // asin, acos and atan contain these names too.
    const auto has = [&](const char* name) { return exactText.find(name) != std::string::npos; };
    if (from == to || !(has("sin") || has("cos") || has("tan"))) return exactText;
    CallGuard guard(_inCall);
    if (!guard.entered() || !begin()) return "undef";
    setContextAngle(_state->ctx, from);
    try {
        DiagnosticCapture capture(_state->ctx);
        int budget = kCalculusInputNodeBudget;
        giac::gen given;
        std::string ignored;
        if (parseInput(exactText, given, capture, ignored, _state->ctx, false) != MathEngineStatus::Ok) return "undef";
        const giac::gen value = trigInOtherMode(given, to == vpam::AngleMode::RAD, 0, budget);
        // No value is better than one that is right for the other mode only.
        return budget < 0 ? "undef" : value.print(_state->ctx);
    } catch (...) {
        return "undef";
    }
}

std::optional<double> GiacEngine::realNumber(const std::string& exactText, vpam::AngleMode angle) {
    CallGuard guard(_inCall);
    if (!guard.entered() || !begin()) return std::nullopt;
    setContextAngle(_state->ctx, angle);
    try {
        DiagnosticCapture capture(_state->ctx);
        // In doubles from the start: 2^(10^9) is not written out.
        const giac::gen parsed(exactText, _state->ctx);
        giac::gen value = withDoubles(parsed, _state->ctx);
        if (value.type != giac::_DOUBLE_ && !exactNumberTooLarge(parsed, _state->ctx))
        {
            const giac::gen exact = parsed.eval(giac::eval_level(_state->ctx), _state->ctx);
            value = giac::numos_evalf(exact, _state->ctx);
            // 0 is the double nearest to e^-1000; a stored value or a point needs one.
            if (value.type != giac::_DOUBLE_ && giac::numos_vanishes(exact, _state->ctx)) return 0.0;
        }
        if (value.type == giac::_DOUBLE_ && std::isfinite(value._DOUBLE_val)) return value._DOUBLE_val;
    } catch (...) {
    }
    return std::nullopt;
}

MathEngineResult GiacEngine::assign(const char* name,
                                    const char* valueExpression, vpam::AngleMode angle, SolveDomainPolicy domain) {
    MathEngineResult bad;
    bad.status = MathEngineStatus::ParseError;
    if (!name || !*name || !valueExpression || !*valueExpression) {
        bad.diagnostic = "assign: empty name or value";
        return bad;
    }
    if (!enginecontract::isPlainIdentifier(name)) {
        bad.diagnostic = "assign: name is not a plain identifier";
        return bad;
    }
    std::string stmt;
    stmt.reserve(std::strlen(name) + std::strlen(valueExpression) + 8);
    stmt += name;
    stmt += ":=(";
    stmt += valueExpression;
    stmt += ")";

    CallGuard guard(_inCall);
    if (!guard.entered()) return rejectedReentrant();
    if (!begin()) {
        MathEngineResult r;
        r.status = MathEngineStatus::OutOfMemory;
        r.diagnostic = "Giac context initialization failed";
        return r;
    }
    setContextAngle(_state->ctx, angle);
    auto r = runTextual(_state->ctx, stmt.c_str(), /*simplifyMode=*/false, nullptr, nullptr, nullptr, nullptr, false,
                        domain == SolveDomainPolicy::RealOnly);
    if (r.ok()) return r;
    // Giac refuses to store undef, and the name would keep its older value: 2*A would
    // be a number of a value that is gone. So undef is put there directly. The older
    // value goes first: should the rest fail, the name has none.
    if (_state->ctx->tabptr) _state->ctx->tabptr->erase(name);
    try {
        runTextual(_state->ctx, (std::string(name) + ":=0").c_str(), false);
        auto* values = _state->ctx->tabptr;
        if (!values) return r;
        const auto at = values->find(name);
        if (at != values->end()) at->second = giac::undef;
    } catch (...) {
    }
    return r;
}

// x^(4/2) with the exponent written as 2. A curve keeps its text as it was written, and
// 2.0 from a quotient of doubles is no whole number for Giac: left of 0 there would be
// no value. Only for a tree that scanIdents() has seen whole.
static giac::gen wholeExponents(const giac::gen& g, giac::context* ctx) {
    if (g.type == giac::_VECT) {
        giac::vecteur children;
        children.reserve(g._VECTptr->size());
        for (const auto& child : *g._VECTptr) children.push_back(wholeExponents(child, ctx));
        return giac::gen(children, g.subtype);
    }
    if (g.type != giac::_SYMB) return g;
    giac::gen inner = wholeExponents(g._SYMBptr->feuille, ctx);
    if (g._SYMBptr->sommet == giac::at_pow && inner.type == giac::_VECT && inner._VECTptr->size() == 2 &&
        inner._VECTptr->back().type == giac::_SYMB) {
        const giac::gen& exponent = inner._VECTptr->back();
        int budget = 256;
        std::string name;
        if (scanIdents(exponent, {}, 0, budget, name, ctx) == IdentScan::Valid && !exactNumberTooLarge(exponent, ctx)) {
            const giac::gen value = giac::eval(exponent, 1, ctx);
            if (value.type == giac::_INT_) inner = giac::gen(giac::makevecteur(inner._VECTptr->front(), value), inner.subtype);
        }
    }
    giac::gen out = giac::symbolic(g._SYMBptr->sommet, inner);
    out.subtype = g.subtype;
    return out;
}

CompiledExpression GiacEngine::compileNumeric(const char* expression,
                                              const char* variable,
                                              bool strictVariables, vpam::AngleMode angle) {
    CompiledExpression handle;
    handle._impl = new CompiledExpression::Impl();
    handle._impl->generation = _generation;

    CallGuard guard(_inCall);
    if (!guard.entered()) {
        handle._impl->diag = "GiacEngine is non-reentrant: nested call rejected";
        return handle;
    }
    if (!begin() || !expression || !*expression || !variable || !*variable) {
        handle._impl->diag = "invalid input or Giac context unavailable";
        return handle;
    }
    setContextAngle(_state->ctx, angle);
    try {
        DiagnosticCapture capture(_state->ctx);
        handle._impl->var = giac::gen(giac::identificateur(variable));
#ifdef NUMOS_MATH_HEADLESS_WASM
        handle._impl->variableName = variable;
#endif
        giac::gen parsed;
        if (parseInput(expression, parsed, capture, handle._impl->diag, _state->ctx, true, !strictVariables) !=
            MathEngineStatus::Ok)
            return handle;
        if (strictVariables) {
            // Grapher contract: no free identifier beyond the sampling
            // variable, and NO context eval() — retaining the raw parse means
            // a context assignment (x:=5) or a DEG-folded constant can never
            // be baked into the handle. Angle mode therefore only matters at
            // evaluateNumeric() time.
            handle._impl->diag = sampledNamesError(parsed, {&handle._impl->var}, _state->ctx);
            if (!handle._impl->diag.empty()) return handle;
            handle._impl->expr = wholeExponents(parsed, _state->ctx);
        } else {
            // One symbolic normalization up front; samples reuse the DAG.
            handle._impl->expr =
                giac::eval(parsed, giac::eval_level(_state->ctx), _state->ctx);
            if (giac::is_undef(handle._impl->expr)) {
                handle._impl->diag = capture.text();
                return handle;
            }
        }
        handle._impl->parsedOk = true;
#ifdef NATIVE_SIM
        ++g_runtimeDiagnostics.retainedCompiles;
        ++g_runtimeDiagnostics.liveRetainedHandles;
#endif
    } catch (const std::exception& e) {
        handle._impl->diag = e.what();
    } catch (...) {
        handle._impl->diag = "unknown Giac exception";
    }
    return handle;
}

CompiledExpression GiacEngine::compileNumeric2D(const char* expression,
                                                const char* variableA,
                                                const char* variableB, vpam::AngleMode angle) {
    CompiledExpression handle;
    handle._impl = new CompiledExpression::Impl();
    handle._impl->generation = _generation;

    CallGuard guard(_inCall);
    if (!guard.entered()) {
        handle._impl->diag = "GiacEngine is non-reentrant: nested call rejected";
        return handle;
    }
    if (!begin() || !expression || !*expression ||
        !variableA || !*variableA || !variableB || !*variableB ||
        std::strcmp(variableA, variableB) == 0) {
        handle._impl->diag = "invalid input or Giac context unavailable";
        return handle;
    }
    setContextAngle(_state->ctx, angle);
    try {
        DiagnosticCapture capture(_state->ctx);
        handle._impl->var  = giac::gen(giac::identificateur(variableA));
        handle._impl->var2 = giac::gen(giac::identificateur(variableB));
#ifdef NUMOS_MATH_HEADLESS_WASM
        handle._impl->variableName = variableA;
        handle._impl->variableName2 = variableB;
#endif
        handle._impl->twoVars = true;
        giac::gen parsed;
        if (parseInput(expression, parsed, capture, handle._impl->diag, _state->ctx, true, false) !=
            MathEngineStatus::Ok)
            return handle;
        // Always strict (see compileNumeric strictVariables): raw parse
        // retained, only the two sampling variables may appear free.
        handle._impl->diag =
            sampledNamesError(parsed, {&handle._impl->var, &handle._impl->var2}, _state->ctx);
        if (!handle._impl->diag.empty()) return handle;
        handle._impl->expr = wholeExponents(parsed, _state->ctx);
        handle._impl->parsedOk = true;
#ifdef NATIVE_SIM
        ++g_runtimeDiagnostics.retainedCompiles;
        ++g_runtimeDiagnostics.liveRetainedHandles;
#endif
    } catch (const std::exception& e) {
        handle._impl->diag = e.what();
    } catch (...) {
        handle._impl->diag = "unknown Giac exception";
    }
    return handle;
}

std::vector<CompiledExpression> GiacEngine::breakGuards(const CompiledExpression& expr,
                                                        vpam::AngleMode angle) {
    std::vector<CompiledExpression> out;
    if (!expr.valid() || expr._impl->twoVars) return out;
    CallGuard guard(_inCall);
    if (!guard.entered() || !begin()) return out;
    setContextAngle(_state->ctx, angle);
    std::vector<giac::gen> found;
    try {
        DiagnosticCapture capture(_state->ctx);
        int budget = 4096;
        collectGuards(expr._impl->expr, expr._impl->var, angle == vpam::AngleMode::DEG, _state->ctx, 0,
                      budget, found);
    } catch (const std::bad_alloc&) {
        throw;
    } catch (...) {
        // Those that were found are still right.
    }
    for (const auto& zero : found) {
        CompiledExpression handle;
        handle._impl = new CompiledExpression::Impl();
        handle._impl->generation = _generation;
        handle._impl->var = expr._impl->var;
#ifdef NUMOS_MATH_HEADLESS_WASM
        handle._impl->variableName = expr._impl->variableName;
#endif
        handle._impl->expr = zero;
        handle._impl->parsedOk = true;
#ifdef NATIVE_SIM
        ++g_runtimeDiagnostics.retainedCompiles;
        ++g_runtimeDiagnostics.liveRetainedHandles;
#endif
        out.push_back(std::move(handle));
    }
    return out;
}

// Shared result classification for the retained-sample evaluators: real
// doubles and signed infinities are samples; anything else (undef, unsigned
// infinity, complex, symbolic residue) is an honest rejection.
static bool classifyNumericResult(const giac::gen& num, double& out) {
    if (num.type == giac::_DOUBLE_) {
        out = num._DOUBLE_val;
        return true;
    }
    // Preserve pole behavior: signed infinities are legitimate samples.
    if (num == giac::plus_inf) {
        out = INFINITY;
        return true;
    }
    if (num == giac::minus_inf) {
        out = -INFINITY;
        return true;
    }
    return false;  // symbolic residue / undef / unsigned infinity
}

bool GiacEngine::evaluateNumeric(const CompiledExpression& expr, double x,
                                 double& out, vpam::AngleMode angle) {
    out = NAN;
    if (!expr.valid() || expr._impl->twoVars) return false;

    CallGuard guard(_inCall);
#ifdef NATIVE_SIM
    ++g_runtimeDiagnostics.numericSamples;
#endif
    if (!guard.entered()) return false;
    if (!begin()) return false;
    setContextAngle(_state->ctx, angle);
    try {
#ifdef NUMOS_MATH_HEADLESS_WASM
        // Recreate the identifier at sample time. The isolated khicas Wasm
        // link can otherwise retain a parser-owned identifier instance whose
        // address does not alias the separately constructed compile-time key.
        const giac::gen variable(
            giac::identificateur(expr._impl->variableName));
        giac::gen sub = giac::subst(expr._impl->expr, variable,
                                    giac::gen(x), false, _state->ctx);
#else
        giac::gen sub = giac::subst(expr._impl->expr, expr._impl->var,
                                    giac::gen(x), false, _state->ctx);
#endif
        giac::gen num = giac::evalf_double(sub, 1, _state->ctx);
        return classifyNumericResult(num, out);
    } catch (...) {
        return false;
    }
}

bool GiacEngine::evaluateNumeric2D(const CompiledExpression& expr, double a,
                                   double b, double& out, vpam::AngleMode angle) {
    out = NAN;
    if (!expr.valid() || !expr._impl->twoVars) return false;

    CallGuard guard(_inCall);
#ifdef NATIVE_SIM
    ++g_runtimeDiagnostics.numericSamples;
#endif
    if (!guard.entered()) return false;
    if (!begin()) return false;
    setContextAngle(_state->ctx, angle);
    try {
        // Both replacements are numbers and the variables are distinct, so one after the
        // other is the same as both at once. The shared context is never written, so a
        // stored x or y cannot get in. The overload for vectors takes seconds for eight
        // nested powers, and in the headless WASM link it does nothing.
#ifdef NUMOS_MATH_HEADLESS_WASM
        const giac::gen variableA(giac::identificateur(expr._impl->variableName));
        const giac::gen variableB(giac::identificateur(expr._impl->variableName2));
#else
        const giac::gen& variableA = expr._impl->var;
        const giac::gen& variableB = expr._impl->var2;
#endif
        giac::gen sub = giac::subst(expr._impl->expr, variableA, giac::gen(a), false, _state->ctx);
        sub = giac::subst(sub, variableB, giac::gen(b), false, _state->ctx);
        giac::gen num = giac::evalf_double(sub, 1, _state->ctx);
        return classifyNumericResult(num, out);
    } catch (...) {
        return false;
    }
}

#ifdef NATIVE_SIM
GiacRuntimeDiagnostics GiacEngine::runtimeDiagnostics() const {
    const ContextLock lock(contextMutex());
    GiacRuntimeDiagnostics diagnostics = g_runtimeDiagnostics;
    diagnostics.generation = _generation;
    return diagnostics;
}
#endif

// ---------------------------------------------------------------------------
// Transition access for the legacy GiacBridge UART path
// ---------------------------------------------------------------------------

namespace giacinternal {

giac::context* sharedContext() {
    if (!GiacEngine::instance().begin()) return nullptr;
    return s_sharedCtx;
}

} // namespace giacinternal

#include "../tutor/Messages.inc"
#include "GiacTutor.inc"

} // namespace numos
