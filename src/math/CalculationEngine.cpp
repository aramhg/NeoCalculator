#include "MathInputCalls.h"
#include "InputSymbols.h"
#include "InputRowSyntax.h"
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

// CalculationEngine.cpp — GIAC-B01 Calculation<->Giac adapter implementation.
// See CalculationEngine.h for the contract. No LVGL, no Arduino, no giac
// types (everything Giac-shaped arrives as EngineResultNode).

#include "CalculationEngine.h"
#include "ScientificReporting.h"
#include "CalculationFormat.h"
#include "giac/EngineContracts.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cmath>
#include <cstdlib>
#include <cstring>

#include "VariableManager.h"

#ifdef ARDUINO
#include <FS.h>
#include <LittleFS.h>
#else
#include "../hal/FileSystem.h"
#endif

namespace numos {

// ════════════════════════════════════════════════════════════════════════════
// Small helpers
// ════════════════════════════════════════════════════════════════════════════

namespace {

bool exactValEquals(const vpam::ExactVal& a, const vpam::ExactVal& b) {
    return a.ok == b.ok && a.approximate == b.approximate &&
           a.num == b.num && a.den == b.den &&
           a.outer == b.outer && a.inner == b.inner &&
           a.piMul == b.piMul && a.eMul == b.eMul &&
           a.approxVal == b.approxVal;
}

bool parseInt64(const std::string& s, int64_t& out) {
    if (s.empty()) return false;
    errno = 0;
    char* end = nullptr;
    long long v = std::strtoll(s.c_str(), &end, 10);
    if (errno == ERANGE || !end || *end != '\0') return false;
    out = static_cast<int64_t>(v);
    return true;
}

bool parseDoubleFull(const std::string& s, double& out) {
    if (s.empty()) return false;
    char* end = nullptr;
    out = std::strtod(s.c_str(), &end);
    return end && *end == '\0';
}

bool mulI64(int64_t a, int64_t b, int64_t& out) {
#if defined(__GNUC__) || defined(__clang__)
    return !__builtin_mul_overflow(a, b, &out);
#else
    if (a != 0 && (std::abs(a) > INT64_MAX / std::abs(b == 0 ? 1 : b))) return false;
    out = a * b;
    return true;
#endif
}

} // namespace

// ════════════════════════════════════════════════════════════════════════════
// VPAM MathAST -> Giac input text (the controlled Calculation serializer)
// ════════════════════════════════════════════════════════════════════════════

namespace {

// Complexity guard: keeps a single synchronous Giac call bounded by input
// size (there is no safe in-process interruption mechanism — see GIAC-B01
// runtime-safety report).
constexpr int kMaxSerializedNodes = enginecontract::kMaxTreeNodes;
constexpr size_t kMaxSerializedLength = enginecontract::kMaxSourceBytes;

// ── Pol(x, y) and Rec(r, theta) ─────────────────────────────────────────────

bool isCoordinateCall(const vpam::NodeCall& call) {
    return call.childCount() == 2 && (call.name() == "Pol" || call.name() == "Rec");
}

// Value 0 is r or x, value 1 is theta or y, written with ordinary functions,
// so the angle mode, the variables and the degree sign work as everywhere.
vpam::NodePtr coordinateValue(const vpam::NodeCall& call, int index) {
    const auto argument = [&](int i) {
        return vpam::makeParen(vpam::cloneNode(call.child(i)));
    };
    auto value = vpam::makeRow();
    auto* row = static_cast<vpam::NodeRow*>(value.get());
    if (call.name() == "Rec") {
        auto angle = vpam::makeRow();
        static_cast<vpam::NodeRow*>(angle.get())->appendChild(argument(1));
        row->appendChild(argument(0));
        row->appendChild(vpam::makeOperator(vpam::OpKind::Mul));
        row->appendChild(vpam::makeFunction(
            index ? vpam::FuncKind::Sin : vpam::FuncKind::Cos, std::move(angle)));
        return value;
    }
    auto inner = vpam::makeRow();
    auto* terms = static_cast<vpam::NodeRow*>(inner.get());
    if (index == 0) {
        for (int i = 0; i < 2; ++i) {
            auto base = vpam::makeRow();
            static_cast<vpam::NodeRow*>(base.get())->appendChild(argument(i));
            auto two = vpam::makeRow();
            static_cast<vpam::NodeRow*>(two.get())->appendChild(vpam::makeNumber("2"));
            if (i) terms->appendChild(vpam::makeOperator(vpam::OpKind::Add));
            terms->appendChild(vpam::makePower(std::move(base), std::move(two)));
        }
        row->appendChild(vpam::makeRoot(std::move(inner)));
        return value;
    }
    terms->appendChild(argument(0));
    terms->appendChild(vpam::makeOperator(vpam::OpKind::Add));
    terms->appendChild(vpam::makeConstant(vpam::ConstKind::Imag));
    terms->appendChild(vpam::makeOperator(vpam::OpKind::Mul));
    terms->appendChild(argument(1));
    auto phase = vpam::makeCall("arg");
    static_cast<vpam::NodeCall*>(phase.get())->appendArgument(std::move(inner));
    row->appendChild(std::move(phase));
    return value;
}

struct Serializer {
    std::string out;
    std::string err;
    int nodes = 0;
    int depth = 0;
    int frames = 0;
    bool exactDecimals = false;

    struct DepthScope {
        int& value;
        explicit DepthScope(int& current) : value(current) { ++value; }
        ~DepthScope() { --value; }
    };

    bool fail(const char* m) {
        if (err.empty()) err = m;
        return false;
    }

    bool budget() {
        if (++nodes > kMaxSerializedNodes || out.size() > kMaxSerializedLength)
            return fail("expression too complex");
        return true;
    }

    bool emitSlot(const vpam::MathNode* n, const char* what) {
        if (!n) return fail(what);
        out += '(';
        bool ok = (n->type() == vpam::NodeType::Row)
                      ? emitRow(static_cast<const vpam::NodeRow*>(n))
                      : emitNode(n);
        out += ')';
        return ok;
    }

    bool emitRow(const vpam::NodeRow* row) {
        // Slot rows are transparent to semantic depth. Independently bound
        // C++ traversal frames, including pathological nested wrapper rows.
        DepthScope frame(frames);
        if (frames > 2 * enginecontract::kMaxTreeDepth + 2)
            return fail("expression nesting too deep");
        if (!budget()) return false;
        struct Sink {
            Serializer& s;
            bool denominator=false,grouped=false;
            bool fail(const char* text){return s.fail(text);}
            bool unary(vpam::OpKind op) {
                if(op==vpam::OpKind::Sub) {
                    if(denominator && !grouped){s.out+='(';grouped=true;}
                    s.out+="(-1)*";
                }
                return true;
            }
            bool binary(vpam::OpKind op) {
                using O=vpam::OpKind;
                s.out+=op==O::Add?'+':op==O::Sub?'-':op==O::Mul?'*':'/';
                denominator=op==O::Div;return true;
            }
            bool operand(const vpam::MathNode* node) {
                if(!s.emitNode(node))return false;
                if(grouped)s.out+=')';
                grouped=denominator=false;return true;
            }
        } sink{*this};
        return inputrow::visit(*row,sink);
    }

    bool emitNumber(const vpam::NodeNumber* n) {
        const std::string& v = n->value();
        if (v.empty()) return fail("incomplete expression");
        int dots = 0, digits = 0;
        for (char c : v) {
            if (c == '.') { ++dots; continue; }
            if (c < '0' || c > '9') return fail("invalid number literal");
            ++digits;
        }
        if (dots > 1 || digits == 0) return fail("invalid number literal");
        if (dots && exactDecimals) {
            // WHY: preserve authored decimal digits exactly, never rationalize
            // a rounded binary double. Keep the public serialization unchanged.
            std::string digitsOnly;
            for (char c : v) if (c != '.') digitsOnly += c;
            const auto first = digitsOnly.find_first_not_of('0');
            digitsOnly = first == std::string::npos ? "0" : digitsOnly.substr(first);
            const size_t scale = v.size() - v.find('.') - 1;
            out += "(" + digitsOnly + "/10^" + std::to_string(scale) + ")";
            return true;
        }
        if (v.front() == '.') out += '0';
        out += v;
        if (v.back() == '.') out += '0';
        return true;
    }

    bool emitNode(const vpam::MathNode* n) {
        if (n->type() == vpam::NodeType::Row)
            return emitRow(static_cast<const vpam::NodeRow*>(n));
        DepthScope frame(frames);
        if (frames > 2 * enginecontract::kMaxTreeDepth + 2)
            return fail("expression nesting too deep");
        DepthScope scope(depth);
        if (depth > enginecontract::kMaxTreeDepth)
            return fail("expression nesting too deep");
        if (!budget()) return false;
        using vpam::NodeType;
        switch (n->type()) {
            case NodeType::Row:
                return emitRow(static_cast<const vpam::NodeRow*>(n));
            case NodeType::Number:
                return emitNumber(static_cast<const vpam::NodeNumber*>(n));
            case NodeType::Fraction: {
                auto* f = static_cast<const vpam::NodeFraction*>(n);
                out += '(';
                if (!emitSlot(f->numerator(), "incomplete fraction")) return false;
                out += '/';
                if (!emitSlot(f->denominator(), "incomplete fraction")) return false;
                out += ')';
                return true;
            }
            case NodeType::Power: {
                auto* p = static_cast<const vpam::NodePower*>(n);
                out += '(';
                if (!emitSlot(p->base(), "incomplete power")) return false;
                out += '^';
                if (!emitSlot(p->exponent(), "incomplete power")) return false;
                out += ')';
                return true;
            }
            case NodeType::Root: {
                auto* r = static_cast<const vpam::NodeRoot*>(n);
                if (r->hasDegree()) {
                    // surd(x, n): principal real nth root, matches the VPAM
                    // radical's meaning (verified in the host harness).
                    out += "surd(";
                    if (!emitSlot(r->radicand(), "incomplete root")) return false;
                    out += ',';
                    if (!emitSlot(r->degree(), "incomplete root")) return false;
                    out += ')';
                } else {
                    // One pair already belongs to the function call. Extra
                    // wrapper parentheses waste the host parser's depth budget.
                    out += exactDecimals ? "sqrt" : "sqrt(";
                    if (!emitSlot(r->radicand(), "incomplete root")) return false;
                    if (!exactDecimals) out += ')';
                }
                return true;
            }
            case NodeType::Paren: {
                auto* p = static_cast<const vpam::NodeParen*>(n);
                if (p->delimKind() == vpam::DelimKind::Bar) {
                    out += "abs(";
                    if (!emitSlot(p->content(), "incomplete group")) return false;
                    out += ')';
                    return true;
                }
                return emitSlot(p->content(), "incomplete group");
            }
            case NodeType::Function: {
                auto* f = static_cast<const vpam::NodeFunction*>(n);
                const char* name = nullptr;
                switch (f->funcKind()) {
                    case vpam::FuncKind::Factorial: name = "factorial"; break;
                    case vpam::FuncKind::Sin:    name = "sin";   break;
                    case vpam::FuncKind::Cos:    name = "cos";   break;
                    case vpam::FuncKind::Tan:    name = "tan";   break;
                    case vpam::FuncKind::ArcSin: name = "asin";  break;
                    case vpam::FuncKind::ArcCos: name = "acos";  break;
                    case vpam::FuncKind::ArcTan: name = "atan";  break;
                    case vpam::FuncKind::Ln:     name = "ln";    break;
                    // Giac's log() is the NATURAL log — NumOS log is base 10.
                    case vpam::FuncKind::Log:    name = "log10"; break;
                }
                if (!name) return fail("unsupported function");
                out += name;
                out += '(';
                if (!emitSlot(f->argument(), "incomplete function argument"))
                    return false;
                out += ')';
                return true;
            }
            case NodeType::LogBase: {
                auto* l = static_cast<const vpam::NodeLogBase*>(n);
                // logb(x, b) = log base b of x (verified in the host harness).
                out += "logb(";
                if (!emitSlot(l->argument(), "incomplete logarithm")) return false;
                out += ',';
                if (!emitSlot(l->base(), "incomplete logarithm")) return false;
                out += ')';
                return true;
            }
            case NodeType::Constant: {
                switch (static_cast<const vpam::NodeConstant*>(n)->constKind()) {
                    case vpam::ConstKind::Pi:   out += "pi";     return true;
                    case vpam::ConstKind::E:    out += "exp(1)"; return true;
                    case vpam::ConstKind::Imag: out += "i";      return true;
                }
                return fail("unsupported constant");
            }
            case NodeType::Variable: {
                const char v = static_cast<const vpam::NodeVariable*>(n)->name();
                if (v == vpam::VAR_ANS)    { out += "numos_Ans";    return true; }
                if (v == vpam::VAR_PREANS) { out += "numos_PreAns"; return true; }
                if (v == 'M')              { out += "numos_M";      return true; }
                if (inputsymbol::latin(v)) {
                    const char text[]={v,0};out += inputsymbol::toCas(text);
                    return true;
                }
                return fail("unsupported variable");
            }
            case NodeType::Unit: return fail("typed units require the quantity engine");
            case NodeType::Measurement: return fail("typed measurements require the quantity engine");
            case NodeType::QuantityReference: return fail("typed quantity references require the quantity engine");
            case NodeType::Symbol: {
                const auto& text=static_cast<const vpam::NodeSymbol*>(n)->name();
                if(!inputsymbol::greek(text))return fail("unsupported input symbol");
                out += inputsymbol::toCas(text);return true;
            }
            case NodeType::SpecialValue:
                switch(static_cast<const vpam::NodeSpecialValue*>(n)->specialKind()) {
                    case vpam::SpecialValueKind::PositiveInfinity:
                    case vpam::SpecialValueKind::BarePositiveInfinity:
                        out += "infinity";return true;
                    case vpam::SpecialValueKind::NegativeInfinity:
                        // WHY: Preserve this signed atom under powers and
                        // implicit multiplication, rather than emitting a subtraction.
                        out += "(-infinity)";return true;
                    case vpam::SpecialValueKind::BothInfinities:
                        // WHY: Plus/minus denotes two values, not Giac's
                        // unsigned complex infinity. Keep both signs explicit.
                        out += "[-infinity,infinity]";return true;
                    default: break;
                }
                return fail("unsupported input special value");
            case NodeType::Call: {
                const auto* call=static_cast<const vpam::NodeCall*>(n);
                if(!inputCall(call->name().c_str(),call->childCount())) return fail("unsupported input function");
                if(isCoordinateCall(*call)) {
                    // Inside a larger expression the first value counts.
                    const auto value=coordinateValue(*call,0);
                    return emitSlot(value.get(),"incomplete function argument");
                }
                if(call->name()=="perm") {
                    // This Giac build leaves perm(n,k) unevaluated.
                    out+="(factorial(";
                    if(!emitSlot(call->child(0),"incomplete function argument")) return false;
                    out+=")/factorial(";
                    if(!emitSlot(call->child(0),"incomplete function argument")) return false;
                    out+='-';
                    if(!emitSlot(call->child(1),"incomplete function argument")) return false;
                    out+="))"; return true;
                }
                out+=call->name(); out+='(';
                for(int i=0;i<call->childCount();++i) {
                    if(i) out+=',';
                    if(!emitSlot(call->child(i),"incomplete function argument")) return false;
                }
                out+=')'; return true;
            }
            case NodeType::DefIntegral: {
                auto* d = static_cast<const vpam::NodeDefIntegral*>(n);
                out += "integrate(";
                if (!emitSlot(d->body(), "incomplete integral")) return false;
                out += ',';
                if (!emitSlot(d->variable(), "incomplete integral")) return false;
                out += ',';
                if (!emitSlot(d->lower(), "incomplete integral")) return false;
                out += ',';
                if (!emitSlot(d->upper(), "incomplete integral")) return false;
                out += ')';
                return true;
            }
            case NodeType::Empty:
                return fail("incomplete expression");
            default:
                // PeriodicDecimal / Summation / Subscript / BigOp / relations:
                // result-only or not-yet-mapped input shapes — typed reject,
                // never ambiguous text.
                return fail("unsupported input element");
        }
    }
};

bool rowIsEffectivelyEmpty(const vpam::MathNode* root) {
    if (!root) return true;
    if (root->type() != vpam::NodeType::Row) return false;
    const auto* row = static_cast<const vpam::NodeRow*>(root);
    for (const auto& kid : row->children())
        if (kid && kid->type() != vpam::NodeType::Empty) return false;
    return true;
}

} // namespace

bool CalculationEngine::serializeForGiac(const vpam::MathNode* root,
                                         std::string& out, std::string& error, bool exactDecimals) {
    out.clear();
    error.clear();
    if (rowIsEffectivelyEmpty(root)) {
        error = "empty expression";
        return false;
    }
    Serializer s;
    s.exactDecimals = exactDecimals;
    const bool ok = (root->type() == vpam::NodeType::Row)
                        ? s.emitRow(static_cast<const vpam::NodeRow*>(root))
                        : s.emitNode(root);
    if (!ok || s.out.size() > kMaxSerializedLength) {
        if (s.out.size() > kMaxSerializedLength) s.err = "expression too complex";
        error = s.err.empty() ? "unsupported expression" : s.err;
        return false;
    }
    out = std::move(s.out);
    return true;
}

// ════════════════════════════════════════════════════════════════════════════
// ExactVal -> exact Giac text (variable mirroring)
// ════════════════════════════════════════════════════════════════════════════

std::string CalculationEngine::exactValToGiacText(const vpam::ExactVal& v) {
    if (!v.ok) return "0";
    if (v.approximate) {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%.17g", v.approxVal);
        return std::string(buf);
    }
    std::string s = "((" + std::to_string(static_cast<long long>(v.num)) +
                    ")/(" + std::to_string(static_cast<long long>(v.den)) + "))";
    if (v.inner > 1) {
        s += "*(" + std::to_string(static_cast<long long>(v.outer)) +
             ")*sqrt(" + std::to_string(static_cast<long long>(v.inner)) + ")";
    }
    if (v.piMul != 0)
        s += "*pi^(" + std::to_string(static_cast<int>(v.piMul)) + ")";
    if (v.eMul != 0)
        s += "*exp(1)^(" + std::to_string(static_cast<int>(v.eMul)) + ")";
    return s;
}

// ════════════════════════════════════════════════════════════════════════════
// Engine result tree -> strict ExactVal mirror (tier 1)
//
// Lossless only: int64 integers, rationals, k*sqrt(n), pi/e powers and their
// rational products. A plain Decimal result maps through ExactVal::fromDouble
// (the value IS the decimal — nothing symbolic is reconstructed from it).
// Anything else returns false so the structured/text tiers take over.
// ════════════════════════════════════════════════════════════════════════════

namespace {

struct ExactAccum {
    int64_t num = 1, den = 1, inner = 1;
    int pi = 0, e = 0;
    bool neg = false;
};

bool accumRationalChild(const EngineResultNode& n, int64_t& num, int64_t& den) {
    if (n.kind == EngineNodeKind::Integer) {
        den = 1;
        return parseInt64(n.text, num);
    }
    if (n.kind == EngineNodeKind::Rational && n.children.size() == 2 &&
        n.children[0].kind == EngineNodeKind::Integer &&
        n.children[1].kind == EngineNodeKind::Integer) {
        return parseInt64(n.children[0].text, num) &&
               parseInt64(n.children[1].text, den) && den != 0;
    }
    return false;
}

bool accumulateFactor(const EngineResultNode& n, ExactAccum& a, int depth) {
    if (depth > 8) return false;
    switch (n.kind) {
        case EngineNodeKind::Integer: {
            int64_t v;
            if (!parseInt64(n.text, v)) return false;
            return mulI64(a.num, v, a.num);
        }
        case EngineNodeKind::Rational: {
            // Numerator may itself be a radical/pi product (giac prints
            // sqrt(2)/2 as a fraction); denominator must be purely rational.
            int64_t dn, dd;
            if (!accumRationalChild(n.children.size() == 2 ? n.children[1]
                                                           : n, dn, dd))
                return false;
            if (n.children.size() != 2 || dn == 0) return false;
            if (!accumulateFactor(n.children[0], a, depth + 1)) return false;
            return mulI64(a.den, dn, a.den) && mulI64(a.num, dd, a.num);
        }
        case EngineNodeKind::Neg:
            if (n.children.size() != 1) return false;
            a.neg = !a.neg;
            return accumulateFactor(n.children[0], a, depth + 1);
        case EngineNodeKind::Mul:
            for (const auto& c : n.children)
                if (!accumulateFactor(c, a, depth + 1)) return false;
            return true;
        case EngineNodeKind::Inv: {
            if (n.children.size() != 1) return false;
            int64_t dn, dd;
            if (!accumRationalChild(n.children[0], dn, dd) || dn == 0)
                return false;
            return mulI64(a.den, dn, a.den) && mulI64(a.num, dd, a.num);
        }
        case EngineNodeKind::Sqrt: {
            if (n.children.size() != 1 ||
                n.children[0].kind != EngineNodeKind::Integer)
                return false;
            int64_t v;
            if (!parseInt64(n.children[0].text, v) || v < 0) return false;
            return mulI64(a.inner, v, a.inner);
        }
        case EngineNodeKind::Pi:
            a.pi += 1;
            return true;
        case EngineNodeKind::EulerE:
            a.e += 1;
            return true;
        case EngineNodeKind::Pow: {
            if (n.children.size() != 2 ||
                n.children[1].kind != EngineNodeKind::Integer)
                return false;
            int64_t k;
            if (!parseInt64(n.children[1].text, k) || k < -127 || k > 127)
                return false;
            if (n.children[0].kind == EngineNodeKind::Pi) {
                a.pi += static_cast<int>(k);
                return true;
            }
            if (n.children[0].kind == EngineNodeKind::EulerE) {
                a.e += static_cast<int>(k);
                return true;
            }
            return false;
        }
        default:
            return false;
    }
}

} // namespace

bool CalculationEngine::resultTreeToExactVal(const EngineResultNode& tree,
                                             vpam::ExactVal& out) {
    if (tree.kind == EngineNodeKind::Decimal) {
        double d;
        if (!parseDoubleFull(tree.text, d)) return false;
        out = vpam::ExactVal::fromDouble(d);
        return out.ok;
    }
    ExactAccum a;
    if (!accumulateFactor(tree, a, 0)) return false;
    if (a.den == 0) return false;
    if (a.pi < -128 || a.pi > 127 || a.e < -128 || a.e > 127) return false;
    vpam::ExactVal v;
    v.num = a.neg ? -a.num : a.num;
    v.den = a.den;
    v.outer = 1;
    v.inner = a.inner;
    v.piMul = static_cast<int8_t>(a.pi);
    v.eMul = static_cast<int8_t>(a.e);
    v.ok = true;
    v.simplify();
    v.simplifyRadical();
    out = v;
    return true;
}

// ════════════════════════════════════════════════════════════════════════════
// Engine result tree -> MathAST (tier 2, Natural Display)
// ════════════════════════════════════════════════════════════════════════════

namespace {

// Precedence contexts for parenthesization decisions.
constexpr int PREC_NONE = 0;   // top level / inside a slot row
constexpr int PREC_ADD = 1;    // term of a sum
constexpr int PREC_MUL = 2;    // factor of a product
constexpr int PREC_POW = 3;    // base of a power

constexpr int kAstMaxDepth = 32;

bool appendConverted(const EngineResultNode& n, vpam::NodeRow* row,
                     int ctxPrec, int depth);

vpam::NodePtr convertToRow(const EngineResultNode& n, int depth, bool& ok) {
    auto rowPtr = vpam::makeRow();
    auto* r = static_cast<vpam::NodeRow*>(rowPtr.get());
    ok = appendConverted(n, r, PREC_NONE, depth);
    return rowPtr;
}

bool appendParenthesized(const EngineResultNode& n, vpam::NodeRow* row,
                         int depth) {
    bool ok = false;
    auto inner = convertToRow(n, depth + 1, ok);
    if (!ok) return false;
    row->appendChild(vpam::makeParen(std::move(inner)));
    return true;
}

bool mapSymbolChar(std::string_view name, char& out) {
    if (name == "numos_Ans")    { out = vpam::VAR_ANS;    return true; }
    if (name == "numos_M")      { out = 'M';              return true; }
    if (name == "numos_PreAns") { out = vpam::VAR_PREANS; return true; }
    if (name.size() == 1) {
        const char c = name[0];
        if (inputsymbol::latin(c)) {
            out = c;
            return true;
        }
    }
    return false;
}

bool numberIsNegative(const EngineResultNode& n) {
    return (n.kind == EngineNodeKind::Integer ||
            n.kind == EngineNodeKind::Decimal) &&
           !n.text.empty() && n.text[0] == '-';
}

bool appendNumberText(const std::string& text, vpam::NodeRow* row,
                      int ctxPrec) {
    if (text.empty()) return false;
    const bool negative = text[0] == '-';
    if (text.find_first_of("eE") != std::string::npos) {
        auto scientific = powerOfTenFormat(text, false);
        if (!scientific) return false;
        if (negative && ctxPrec >= PREC_MUL) row->appendChild(vpam::makeParen(std::move(scientific)));
        else {
            auto* source = static_cast<vpam::NodeRow*>(scientific.get());
            while (source->childCount()) row->appendChild(source->removeChild(0));
        }
        return true;
    }
    const std::string digits = negative ? text.substr(1) : text;
    if (digits.empty()) return false;
    if (negative && ctxPrec >= PREC_MUL) {
        auto inner = vpam::makeRow();
        auto* r = static_cast<vpam::NodeRow*>(inner.get());
        r->appendChild(vpam::makeOperator(vpam::OpKind::Sub));
        r->appendChild(vpam::makeNumber(digits));
        row->appendChild(vpam::makeParen(std::move(inner)));
        return true;
    }
    if (negative) row->appendChild(vpam::makeOperator(vpam::OpKind::Sub));
    row->appendChild(vpam::makeNumber(digits));
    return true;
}

bool appendConverted(const EngineResultNode& n, vpam::NodeRow* row,
                     int ctxPrec, int depth) {
    if (depth > kAstMaxDepth) return false;
    switch (n.kind) {
        case EngineNodeKind::Integer:
        case EngineNodeKind::Decimal:
            return appendNumberText(n.text, row, ctxPrec);

        case EngineNodeKind::Rational: {
            if (n.children.size() != 2) return false;
            bool okN = false, okD = false;
            auto num = convertToRow(n.children[0], depth + 1, okN);
            auto den = convertToRow(n.children[1], depth + 1, okD);
            if (!okN || !okD) return false;
            row->appendChild(vpam::makeFraction(std::move(num), std::move(den)));
            return true;
        }

        case EngineNodeKind::Symbol: {
            const auto name=inputsymbol::fromCas(n.text);
            char c;
            if (mapSymbolChar(name, c))
                row->appendChild(vpam::makeVariable(c));
            else if (!name.empty())
                row->appendChild(vpam::makeSymbol(std::string(name)));
            else
                return false;
            return true;
        }
        case EngineNodeKind::Pi:
            row->appendChild(vpam::makeConstant(vpam::ConstKind::Pi));
            return true;
        case EngineNodeKind::EulerE:
            row->appendChild(vpam::makeConstant(vpam::ConstKind::E));
            return true;
        case EngineNodeKind::ImagUnit:
            row->appendChild(vpam::makeConstant(vpam::ConstKind::Imag));
            return true;

        case EngineNodeKind::Add: {
            if (n.children.empty()) return false;
            if (ctxPrec >= PREC_MUL) return appendParenthesized(n, row, depth);
            bool first = true;
            for (const auto& term : n.children) {
                const EngineResultNode* t = &term;
                bool subtract = false;
                if (t->kind == EngineNodeKind::Neg && t->children.size() == 1) {
                    subtract = true;
                    t = &t->children[0];
                }
                EngineResultNode stripped;   // negative literal: hoist sign
                if (numberIsNegative(*t)) {
                    subtract = !subtract;
                    stripped = *t;
                    stripped.text.erase(0, 1);
                    t = &stripped;
                }
                if (!first)
                    row->appendChild(vpam::makeOperator(
                        subtract ? vpam::OpKind::Sub : vpam::OpKind::Add));
                else if (subtract)
                    row->appendChild(vpam::makeOperator(vpam::OpKind::Sub));
                if (!appendConverted(*t, row, PREC_ADD, depth + 1))
                    return false;
                first = false;
            }
            return true;
        }

        case EngineNodeKind::Neg: {
            if (n.children.size() != 1) return false;
            if (ctxPrec >= PREC_MUL) return appendParenthesized(n, row, depth);
            row->appendChild(vpam::makeOperator(vpam::OpKind::Sub));
            return appendConverted(n.children[0], row, PREC_MUL, depth + 1);
        }

        case EngineNodeKind::Mul: {
            if (n.children.empty()) return false;
            // Split reciprocal factors into a display fraction.
            std::vector<const EngineResultNode*> numF, denF;
            for (const auto& f : n.children) {
                if (f.kind == EngineNodeKind::Inv && f.children.size() == 1)
                    denF.push_back(&f.children[0]);
                else
                    numF.push_back(&f);
            }
            if (!denF.empty()) {
                auto buildProductRow = [&](const std::vector<const EngineResultNode*>& fs,
                                           bool& ok) -> vpam::NodePtr {
                    auto rp = vpam::makeRow();
                    auto* r = static_cast<vpam::NodeRow*>(rp.get());
                    ok = true;
                    if (fs.empty()) {
                        r->appendChild(vpam::makeNumber("1"));
                        return rp;
                    }
                    bool first = true;
                    for (const auto* f : fs) {
                        if (!first)
                            r->appendChild(vpam::makeOperator(vpam::OpKind::Mul));
                        if (!appendConverted(*f, r, PREC_MUL, depth + 1)) {
                            ok = false;
                            return rp;
                        }
                        first = false;
                    }
                    return rp;
                };
                bool okN = false, okD = false;
                auto num = buildProductRow(numF, okN);
                auto den = buildProductRow(denF, okD);
                if (!okN || !okD) return false;
                row->appendChild(
                    vpam::makeFraction(std::move(num), std::move(den)));
                return true;
            }
            bool first = true;
            for (const auto* f : numF) {
                if (!first) row->appendChild(vpam::makeOperator(vpam::OpKind::Mul));
                if (!appendConverted(*f, row, PREC_MUL, depth + 1)) return false;
                first = false;
            }
            return true;
        }

        case EngineNodeKind::Inv: {
            if (n.children.size() != 1) return false;
            auto one = vpam::makeRow();
            static_cast<vpam::NodeRow*>(one.get())->appendChild(
                vpam::makeNumber("1"));
            bool ok = false;
            auto den = convertToRow(n.children[0], depth + 1, ok);
            if (!ok) return false;
            row->appendChild(vpam::makeFraction(std::move(one), std::move(den)));
            return true;
        }

        case EngineNodeKind::Pow: {
            if (n.children.size() != 2) return false;
            const auto& base = n.children[0];
            const auto& exponent = n.children[1];
            // A positive scalar's reciprocal-integer power has an unambiguous
            // real radical form. Avoid a tiny stacked fraction in a script;
            // the old engine bridge stopped choosing a radical at degree 64.
            const bool positive = base.kind == EngineNodeKind::Pi ||
                base.kind == EngineNodeKind::EulerE ||
                (base.kind == EngineNodeKind::Integer && !base.text.empty() &&
                 base.text[0] != '-' && base.text != "0");
            if (positive && exponent.kind == EngineNodeKind::Rational &&
                exponent.children.size() == 2 &&
                exponent.children[0].kind == EngineNodeKind::Integer &&
                exponent.children[0].text == "1" &&
                exponent.children[1].kind == EngineNodeKind::Integer &&
                !exponent.children[1].text.empty() &&
                exponent.children[1].text[0] != '-') {
                bool ok = false;
                auto radicand = convertToRow(base, depth + 1, ok);
                if (!ok) return false;
                row->appendChild(vpam::makeRoot(std::move(radicand),
                    vpam::makeNumber(exponent.children[1].text)));
                return true;
            }
            bool okB = false, okE = false;
            auto basePtr = vpam::makeRow();
            auto* baseRow = static_cast<vpam::NodeRow*>(basePtr.get());
            okB = appendConverted(n.children[0], baseRow, PREC_POW, depth + 1);
            auto expo = convertToRow(n.children[1], depth + 1, okE);
            if (!okB || !okE) return false;
            row->appendChild(vpam::makePower(std::move(basePtr), std::move(expo)));
            return true;
        }

        case EngineNodeKind::Sqrt: {
            if (n.children.size() != 1) return false;
            bool ok = false;
            auto rad = convertToRow(n.children[0], depth + 1, ok);
            if (!ok) return false;
            row->appendChild(vpam::makeRoot(std::move(rad)));
            return true;
        }

        case EngineNodeKind::Root: {
            if (n.children.size() != 2 ||
                n.children[1].kind != EngineNodeKind::Integer)
                return false;
            bool ok = false;
            auto rad = convertToRow(n.children[0], depth + 1, ok);
            if (!ok) return false;
            auto deg = vpam::makeRow();
            static_cast<vpam::NodeRow*>(deg.get())->appendChild(
                vpam::makeNumber(n.children[1].text));
            row->appendChild(vpam::makeRoot(std::move(rad), std::move(deg)));
            return true;
        }

        case EngineNodeKind::Function: {
            if (n.children.empty()) return false;
            const std::string& f = n.text;
            if (f == "logb" && n.children.size() == 2) {
                bool argumentOk = false, baseOk = false;
                auto argument = convertToRow(n.children[0], depth + 1, argumentOk);
                auto base = convertToRow(n.children[1], depth + 1, baseOk);
                if (!argumentOk || !baseOk) return false;
                // Giac logb is argument-first; VPAM owns separate base/argument.
                row->appendChild(vpam::makeLogBase(std::move(base), std::move(argument)));
                return true;
            }
            if (n.children.size() != 1) {
                auto call = vpam::makeCall(f);
                auto* callNode = static_cast<vpam::NodeCall*>(call.get());
                for (const auto& child : n.children) {
                    bool childOk = false;
                    auto arg = convertToRow(child, depth + 1, childOk);
                    if (!childOk) return false;
                    callNode->appendArgument(std::move(arg));
                }
                row->appendChild(std::move(call));
                return true;
            }
            bool ok = false;
            auto arg = convertToRow(n.children[0], depth + 1, ok);
            if (!ok) return false;
            vpam::FuncKind kind;
            if      (f == "sin")   kind = vpam::FuncKind::Sin;
            else if (f == "cos")   kind = vpam::FuncKind::Cos;
            else if (f == "tan")   kind = vpam::FuncKind::Tan;
            else if (f == "asin")  kind = vpam::FuncKind::ArcSin;
            else if (f == "acos")  kind = vpam::FuncKind::ArcCos;
            else if (f == "atan")  kind = vpam::FuncKind::ArcTan;
            else if (f == "ln" || f == "log") kind = vpam::FuncKind::Ln;
            else if (f == "log10") kind = vpam::FuncKind::Log;
            else if (f == "exp") {
                auto e = vpam::makeRow();
                static_cast<vpam::NodeRow*>(e.get())->appendChild(
                    vpam::makeConstant(vpam::ConstKind::E));
                row->appendChild(vpam::makePower(std::move(e), std::move(arg)));
                return true;
            } else if (f == "abs") {
                row->appendChild(
                    vpam::makeParen(std::move(arg), vpam::DelimKind::Bar));
                return true;
            } else {
                auto call = vpam::makeCall(f);
                static_cast<vpam::NodeCall*>(call.get())->appendArgument(
                    std::move(arg));
                row->appendChild(std::move(call));
                return true;
            }
            row->appendChild(vpam::makeFunction(kind, std::move(arg)));
            return true;
        }

        case EngineNodeKind::Equation:
        case EngineNodeKind::Assignment: {
            if (n.children.size() != 2) return false;
            bool lhsOk = false, rhsOk = false;
            auto lhs = convertToRow(n.children[0], depth + 1, lhsOk);
            auto rhs = convertToRow(n.children[1], depth + 1, rhsOk);
            if (!lhsOk || !rhsOk) return false;
            row->appendChild(vpam::makeEquation(
                std::move(lhs), std::move(rhs),
                n.kind == EngineNodeKind::Assignment
                    ? vpam::EquationKind::Assignment
                    : vpam::EquationKind::Equation));
            return true;
        }

        case EngineNodeKind::Relation: {
            if (ctxPrec != PREC_NONE) return appendParenthesized(n, row, depth);
            if (n.children.size() != 2) return false;
            const vpam::OpKind op = n.text == "<" ? vpam::OpKind::Lt
                                    : n.text == "<=" ? vpam::OpKind::Le
                                    : n.text == ">" ? vpam::OpKind::Gt
                                    : n.text == ">=" ? vpam::OpKind::Ge
                                                     : vpam::OpKind::Ne;
            if (!appendConverted(n.children[0], row, PREC_ADD, depth + 1)) return false;
            row->appendChild(vpam::makeRelation(op));
            return appendConverted(n.children[1], row, PREC_ADD, depth + 1);
        }
        case EngineNodeKind::Logic: {
            if (ctxPrec != PREC_NONE) return appendParenthesized(n, row, depth);
            const auto connective = [&] {
                row->appendChild(std::make_unique<vpam::NodeSymbol>(
                    n.text, true, vpam::MathClass::REL));
            };
            if (n.children.empty()) return false;
            if (n.text == "not") connective();
            for (size_t i = 0; i < n.children.size(); ++i) {
                if (i) connective();
                const auto& part = n.children[i];
                bool ok = false;
                auto inner = convertToRow(part, depth + 1, ok);
                if (!ok) return false;
                if (part.kind == EngineNodeKind::Logic || n.text == "not") {
                    row->appendChild(vpam::makeParen(std::move(inner)));
                } else {
                    auto* parts = static_cast<vpam::NodeRow*>(inner.get());
                    while (parts->childCount()) row->appendChild(parts->removeChild(0));
                }
            }
            return true;
        }
        case EngineNodeKind::Boolean:
            row->appendChild(std::make_unique<vpam::NodeSymbol>(n.text, true));
            return true;

        case EngineNodeKind::Complex: {
            if (n.children.size() != 2) return false;
            const EngineResultNode& re = n.children[0];
            const EngineResultNode* im = &n.children[1];
            bool imNeg = false;
            if (im->kind == EngineNodeKind::Neg && im->children.size() == 1) {
                imNeg = true;
                im = &im->children[0];
            }
            EngineResultNode strippedIm;
            if (numberIsNegative(*im)) {
                imNeg = !imNeg;
                strippedIm = *im;
                strippedIm.text.erase(0, 1);
                im = &strippedIm;
            }
            const bool reIsZero =
                re.kind == EngineNodeKind::Integer && re.text == "0";
            const bool imIsOne =
                im->kind == EngineNodeKind::Integer && im->text == "1";
            // Rendered "re ± im·i" is a sum: group it wherever a sum would be
            // grouped (product/fraction factor, negation operand, power
            // base). As a power base anything but a plain i is grouped too,
            // so (2i)^x does not read as 2·i^x.
            if ((!reIsZero && ctxPrec >= PREC_MUL) ||
                (ctxPrec >= PREC_POW && (imNeg || !imIsOne)))
                return appendParenthesized(n, row, depth);
            if (!reIsZero) {
                if (!appendConverted(re, row, PREC_ADD, depth + 1)) return false;
                row->appendChild(vpam::makeOperator(
                    imNeg ? vpam::OpKind::Sub : vpam::OpKind::Add));
            } else if (imNeg) {
                row->appendChild(vpam::makeOperator(vpam::OpKind::Sub));
            }
            if (!imIsOne) {
                if (!appendConverted(*im, row, PREC_MUL, depth + 1)) return false;
                row->appendChild(vpam::makeOperator(vpam::OpKind::Mul));
            }
            row->appendChild(vpam::makeConstant(vpam::ConstKind::Imag));
            return true;
        }

        case EngineNodeKind::PlusInfinity:
            row->appendChild(vpam::makeSpecialValue(
                vpam::SpecialValueKind::PositiveInfinity));
            return true;
        case EngineNodeKind::MinusInfinity:
            row->appendChild(vpam::makeSpecialValue(
                vpam::SpecialValueKind::NegativeInfinity));
            return true;
        case EngineNodeKind::UnsignedInfinity:
            row->appendChild(vpam::makeSpecialValue(
                vpam::SpecialValueKind::UnsignedInfinity));
            return true;
        case EngineNodeKind::Undefined:
            row->appendChild(vpam::makeSpecialValue(
                vpam::SpecialValueKind::Undefined));
            return true;

        case EngineNodeKind::List:
        case EngineNodeKind::Set: {
            auto collection = vpam::makeCollection(
                n.kind == EngineNodeKind::Set ? vpam::CollectionKind::Set
                                              : vpam::CollectionKind::List);
            auto* target = static_cast<vpam::NodeCollection*>(collection.get());
            for (const auto& child : n.children) {
                bool childOk = false;
                auto element = convertToRow(child, depth + 1, childOk);
                if (!childOk) return false;
                target->appendElement(std::move(element));
            }
            row->appendChild(std::move(collection));
            return true;
        }

        case EngineNodeKind::Matrix: {
            if (n.rows == 0 || n.columns == 0 ||
                n.children.size() != static_cast<size_t>(n.rows) * n.columns)
                return false;
            auto matrix = vpam::makeMatrix(n.rows, n.columns);
            auto* target = static_cast<vpam::NodeMatrix*>(matrix.get());
            for (uint8_t r = 0; r < n.rows; ++r) {
                for (uint8_t c = 0; c < n.columns; ++c) {
                    const size_t index = static_cast<size_t>(r) * n.columns + c;
                    bool childOk = false;
                    auto cell = convertToRow(n.children[index], depth + 1, childOk);
                    if (!childOk || !target->setCell(r, c, std::move(cell)))
                        return false;
                }
            }
            row->appendChild(std::move(matrix));
            return true;
        }

        case EngineNodeKind::Interval: {
            if (n.children.size() != 2) return false;
            bool lowerOk = false, upperOk = false;
            auto lower = convertToRow(n.children[0], depth + 1, lowerOk);
            auto upper = convertToRow(n.children[1], depth + 1, upperOk);
            if (!lowerOk || !upperOk) return false;
            const bool leftClosed = n.leftClosed &&
                n.children[0].kind != EngineNodeKind::MinusInfinity &&
                n.children[0].kind != EngineNodeKind::PlusInfinity &&
                n.children[0].kind != EngineNodeKind::UnsignedInfinity;
            const bool rightClosed = n.rightClosed &&
                n.children[1].kind != EngineNodeKind::MinusInfinity &&
                n.children[1].kind != EngineNodeKind::PlusInfinity &&
                n.children[1].kind != EngineNodeKind::UnsignedInfinity;
            row->appendChild(vpam::makeInterval(
                std::move(lower), std::move(upper), leftClosed, rightClosed));
            return true;
        }

        case EngineNodeKind::Piecewise: {
            if (n.children.empty()) return false;
            auto piecewise = vpam::makePiecewise();
            auto* target = static_cast<vpam::NodePiecewise*>(piecewise.get());
            const size_t paired = n.children.size() / 2;
            for (size_t i = 0; i < paired; ++i) {
                bool condOk = false, exprOk = false;
                auto condition = convertToRow(n.children[i * 2], depth + 1, condOk);
                auto expression = convertToRow(n.children[i * 2 + 1], depth + 1,
                                               exprOk);
                if (!condOk || !exprOk ||
                    !target->appendBranch(std::move(expression),
                                          std::move(condition), false))
                    return false;
            }
            if ((n.children.size() & 1U) != 0U) {
                bool exprOk = false;
                auto expression = convertToRow(n.children.back(), depth + 1,
                                               exprOk);
                if (!exprOk || !target->appendBranch(
                        std::move(expression), nullptr, true))
                    return false;
            }
            row->appendChild(std::move(piecewise));
            return true;
        }

        case EngineNodeKind::Unevaluated: {
            if (n.children.size() != 1) return false;
            bool childOk = false;
            auto expression = convertToRow(n.children[0], depth + 1, childOk);
            if (!childOk) return false;
            row->appendChild(vpam::makeUnevaluated(std::move(expression)));
            return true;
        }

        case EngineNodeKind::Unsupported:
        default:
            return false;   // -> text fallback tier
    }
}

} // namespace

vpam::NodePtr CalculationEngine::resultTreeToAST(const EngineResultNode& tree, ProductNotation notation) {
    bool ok = false;
    auto row = convertToRow(tree, 0, ok);
    if (!ok) return nullptr;
    applyGeneratedProductNotation(row.get(), notation);
    return row;
}

namespace {

bool isElementWiseResult(EngineNodeKind kind) {
    return kind == EngineNodeKind::List || kind == EngineNodeKind::Set ||
           kind == EngineNodeKind::Matrix;
}

ResultReusePolicy reusePolicyFor(const EngineResultNode& tree) {
    switch (tree.kind) {
        case EngineNodeKind::Integer:
        case EngineNodeKind::Decimal:
        case EngineNodeKind::Rational:
        case EngineNodeKind::Symbol:
        case EngineNodeKind::Pi:
        case EngineNodeKind::EulerE:
        case EngineNodeKind::ImagUnit:
        case EngineNodeKind::Add:
        case EngineNodeKind::Neg:
        case EngineNodeKind::Mul:
        case EngineNodeKind::Inv:
        case EngineNodeKind::Pow:
        case EngineNodeKind::Sqrt:
        case EngineNodeKind::Root:
        case EngineNodeKind::Function:
        case EngineNodeKind::Complex:
            return ResultReusePolicy::FullyRoundTrippable;
        case EngineNodeKind::Equation:
        case EngineNodeKind::Assignment:
        case EngineNodeKind::List:
        case EngineNodeKind::Set:
        case EngineNodeKind::Matrix:
        case EngineNodeKind::Interval:
        case EngineNodeKind::Piecewise:
        case EngineNodeKind::Unevaluated:
        case EngineNodeKind::PlusInfinity:
        case EngineNodeKind::MinusInfinity:
        case EngineNodeKind::UnsignedInfinity:
        case EngineNodeKind::Relation:
        case EngineNodeKind::Logic:
        case EngineNodeKind::Boolean:
            return ResultReusePolicy::DisplayOnly;
        case EngineNodeKind::Undefined:
        case EngineNodeKind::Unsupported:
            return ResultReusePolicy::NonReusable;
    }
    return ResultReusePolicy::NonReusable;
}

ResultSToDPolicy sToDPolicyFor(const EngineResultNode& tree,
                               bool hasApproximateTree) {
    if (!hasApproximateTree) return ResultSToDPolicy::Unavailable;
    if (isElementWiseResult(tree.kind)) return ResultSToDPolicy::ElementWise;
    switch (tree.kind) {
        case EngineNodeKind::Integer:
        case EngineNodeKind::Decimal:
        case EngineNodeKind::Rational:
        case EngineNodeKind::Symbol:
        case EngineNodeKind::Pi:
        case EngineNodeKind::EulerE:
        case EngineNodeKind::ImagUnit:
        case EngineNodeKind::Add:
        case EngineNodeKind::Neg:
        case EngineNodeKind::Mul:
        case EngineNodeKind::Inv:
        case EngineNodeKind::Pow:
        case EngineNodeKind::Sqrt:
        case EngineNodeKind::Root:
        case EngineNodeKind::Function:
        case EngineNodeKind::Complex:
            return ResultSToDPolicy::Scalar;
        default:
            return ResultSToDPolicy::Unavailable;
    }
}

} // namespace

// ════════════════════════════════════════════════════════════════════════════
// Variable mirroring (NumOS VariableManager -> Giac context)
// ════════════════════════════════════════════════════════════════════════════

ResultReusePolicy CalculationEngine::reusePolicyForResult(
    const EngineResultNode& tree) {
    return reusePolicyFor(tree);
}

ResultSToDPolicy CalculationEngine::sToDPolicyForResult(
    const EngineResultNode& tree, bool hasApproximateTree) {
    return sToDPolicyFor(tree, hasApproximateTree);
}

int CalculationEngine::sessionIndex(char varName) {
    if (varName >= 'A' && varName <= 'F') return varName - 'A';
    if (varName == vpam::VAR_ANS) return 6;
    if (varName == vpam::VAR_PREANS) return 7;
    if (varName == 'M') return 8;
    return -1;
}

const char* CalculationEngine::giacNameFor(char varName) {
    static const char* names[] = {"A", "B", "C", "D", "E", "F",
                                  "numos_Ans", "numos_PreAns", "numos_M"};
    const int idx = sessionIndex(varName);
    return idx >= 0 ? names[idx] : nullptr;
}

void CalculationEngine::syncVariablesToGiac(std::string& diagnostic, vpam::AngleMode angle) {
    static const char kMirrored[] = {'A', 'B', 'C', 'D', 'E', 'F',
                                     vpam::VAR_ANS, vpam::VAR_PREANS, 'M'};
    auto& vm = vpam::VariableManager::instance();
    auto& eng = GiacEngine::instance();
    for (char c : kMirrored) {
        const vpam::ExactVal val = vm.getVariable(c);
        const int idx = sessionIndex(c);
        const SessionExact& se = _session[idx];
        const std::string text =
            (se.valid && se.revision == vm.revision(c) && exactValEquals(se.snapshot, val))
                ? (se.quantity ? "undef" : eng.inAngleMode(se.text, se.angle, angle))
                : exactValToGiacText(val);
        const MathEngineResult r = eng.assign(giacNameFor(c), text.c_str(), angle);
        if (!r.ok()) {
            if (!diagnostic.empty()) diagnostic += "\n";
            diagnostic += "variable mirror failed for ";
            diagnostic += vpam::VariableManager::variableLabel(c);
        }
    }
}

void CalculationEngine::noteAnsRotated(const std::string& exactGiacText, bool mirrorRotated,
                                     ResultPresentation presentation, quantity::Owned quantity,
                                     vpam::AngleMode angle) {
    auto& vm = vpam::VariableManager::instance();
    SessionExact& ans = _session[sessionIndex(vpam::VAR_ANS)];
    SessionExact& pre = _session[sessionIndex(vpam::VAR_PREANS)];
    // The store rotated old-Ans into PreAns; the session text follows only if
    // it still matches what the store now holds (no silent drift).
    pre.valid = ans.valid && ans.revision + (mirrorRotated ? 1u : 0u) == vm.revision(vpam::VAR_ANS);
    pre.text = ans.text;
    pre.angle = ans.angle;
    pre.sessionOnly = ans.sessionOnly;
    pre.presentation = ans.presentation;
    pre.quantity = ans.quantity;
    pre.snapshot = vm.getPreAns();
    pre.revision = vm.revision(vpam::VAR_PREANS);
    ans.valid = !exactGiacText.empty();
    ans.sessionOnly = !mirrorRotated;
    ans.snapshot = vm.getAns();
    ans.revision = vm.revision(vpam::VAR_ANS);
    ans.text = exactGiacText;
    ans.angle = angle;
    ans.presentation = presentation;
    ans.quantity = std::move(quantity);
}

void CalculationEngine::noteVariableStored(char varName) {
    const int idx = sessionIndex(varName);
    if (idx < 0) return;   // x/y/z are not mirrored (free symbols)
    auto& vm = vpam::VariableManager::instance();
    const vpam::ExactVal val = vm.getVariable(varName);
    const SessionExact& ans = _session[sessionIndex(vpam::VAR_ANS)];
    SessionExact& slot = _session[idx];
    if (ans.valid && ans.revision == vm.revision(vpam::VAR_ANS) && exactValEquals(ans.snapshot, val)) {
        slot.valid = true;
        slot.snapshot = val;
        slot.revision = vm.revision(varName);
        slot.text = ans.text;
        slot.angle = ans.angle;
        slot.sessionOnly = ans.sessionOnly;
        slot.presentation = ans.presentation;
        slot.quantity = ans.quantity;
    } else {
        slot.valid = false;   // sync falls back to exactValToGiacText
    }
}

bool CalculationEngine::ansIsQuantity() const {
    const auto& ans=_session[6];const auto& vm=vpam::VariableManager::instance();
    return ans.valid && ans.quantity && ans.revision==vm.revision(vpam::VAR_ANS) && exactValEquals(ans.snapshot,vm.getAns());
}

bool CalculationEngine::commitResultAns(const CalculationEvaluation& result,const vpam::ExactVal* mirror) {
    if(!result.ok() || result.reusePolicy==ResultReusePolicy::NonReusable)return false;
#if defined(__cpp_exceptions)
    try {
#endif
        auto& vm=vpam::VariableManager::instance();
        const bool rotate=mirror || result.quantity;
        SessionExact next;next.valid=true;next.sessionOnly=!mirror;next.presentation=result.presentation;
        next.quantity=result.quantity;next.text=result.quantity?result.quantity->coefficient:result.exactText;next.angle=result.angle;
        next.snapshot=mirror?*mirror:result.quantity?vpam::ExactVal::makeError("Quantity"):vm.getAns();
        SessionExact previous=_session[6];
        previous.valid=previous.valid && previous.revision==vm.revision(vpam::VAR_ANS) && exactValEquals(previous.snapshot,vm.getAns());
        previous.snapshot=rotate?vm.getAns():vm.getPreAns();
        // All owning copies precede publication, including previous session data.
        if(rotate)vm.updateAns(next.snapshot);
        previous.revision=vm.revision(vpam::VAR_PREANS);next.revision=vm.revision(vpam::VAR_ANS);
        _session[7]=std::move(previous);_session[6]=std::move(next);return true;
#if defined(__cpp_exceptions)
    }catch(const std::bad_alloc&){return false;}
#endif
}

bool CalculationEngine::commitQuantityAns(quantity::Owned value) {
    if(!value)return false;
#if defined(__cpp_exceptions)
    try {
#endif
        auto& vm=vpam::VariableManager::instance();
        SessionExact next;next.valid=true;next.sessionOnly=true;next.quantity=std::move(value);
        next.text=next.quantity->coefficient;next.snapshot=vpam::ExactVal::makeError("Quantity");
        SessionExact previous=_session[6];
        previous.valid=previous.valid && previous.revision==vm.revision(vpam::VAR_ANS) && exactValEquals(previous.snapshot,vm.getAns());
        vm.updateAns(next.snapshot);
        next.revision=vm.revision(vpam::VAR_ANS);previous.revision=vm.revision(vpam::VAR_PREANS);previous.snapshot=vm.getPreAns();
        _session[7]=std::move(previous);_session[6]=std::move(next);return true;
#if defined(__cpp_exceptions)
    } catch(const std::bad_alloc&) {return false;}
#endif
}

bool CalculationEngine::storeAns(char varName) {
    const int idx = sessionIndex(varName);
    auto& vm = vpam::VariableManager::instance();
    const auto& ans = _session[sessionIndex(vpam::VAR_ANS)];
    if (idx < 0) {
        if (!vm.isValidName(varName) || (ans.valid && ans.sessionOnly &&
            ans.revision == vm.revision(vpam::VAR_ANS))) return false;
        vm.setVariable(varName, vm.getAns());
        vm.saveToFlash();
        return true;
    }
    if (idx == 6 || idx == 7) return false;
    if (ans.valid && ans.sessionOnly && ans.revision == vm.revision(vpam::VAR_ANS)) {
        SessionExact prepared=ans;
        if(ans.quantity && !vm.clearForSession(varName))return false;
        prepared.snapshot=vm.getVariable(varName);prepared.revision=vm.revision(varName);
        auto& target = _session[idx];
        target = std::move(prepared);
        target.snapshot = vm.getVariable(varName);
        target.revision = vm.revision(varName);
        vm.saveToFlash();
        saveExactValues();
        return true;
    }
    vm.setVariable(varName, vm.getAns());
    noteVariableStored(varName);
    vm.saveToFlash();
    saveExactValues();
    return true;
}

bool CalculationEngine::storeResult(char varName, const CalculationEvaluation& result,
                                    const vpam::ExactVal* mirror) {
    const int idx = sessionIndex(varName);
    if (idx < 0 || idx == 6 || idx == 7 || !result.ok() || result.quantity ||
        result.reusePolicy == ResultReusePolicy::NonReusable) return false;
    auto& vm = vpam::VariableManager::instance();
    SessionExact next;
    next.valid = true;
    next.sessionOnly = !mirror;
    next.presentation = result.presentation;
    next.text = result.exactText;
    next.angle = result.angle;
    if (mirror) vm.setVariable(varName, *mirror);
    next.snapshot = vm.getVariable(varName);
    next.revision = vm.revision(varName);
    _session[idx] = std::move(next);
    vm.saveToFlash();
    saveExactValues();
    return true;
}

// ── /exact.dat ──────────────────────────────────────────────────────────────
// "XV02", then one record for each of the 9 mirrored variables:
//   length(2) + presentation, no-scalar and degrees flags(1) + snapshot hash(4) + text, then FNV-1a(4).
// The hash ties the text to the scalar in /vars.dat: when the two files do not
// belong together (power lost between the writes), the scalar wins.
// "XV01" is the same without the degrees flag.

namespace {

constexpr char kExactPath[] = "/exact.dat";
constexpr char kExactTempPath[] = "/exact.tmp";
constexpr char kExactMagic[] = "XV02";
constexpr char kExactMagicWithoutAngle[] = "XV01";
constexpr size_t kExactTextLimit = 4096;
constexpr uint8_t kNoScalarFlag = 0x80;
constexpr uint8_t kDegreesFlag = 0x40;
constexpr char kMirroredNames[9] = {'A', 'B', 'C', 'D', 'E', 'F',
                                    vpam::VAR_ANS, vpam::VAR_PREANS, 'M'};

uint32_t fnv1a(const std::string& data) {
    uint32_t hash = 2166136261U;
    for (const char c : data) hash = (hash ^ static_cast<uint8_t>(c)) * 16777619U;
    return hash;
}

void appendUnsigned(std::string& out, uint32_t value, int bytes) {
    for (int i = 0; i < bytes; ++i) out += static_cast<char>(value >> (8 * i));
}

uint32_t readUnsigned(const std::string& in, size_t at, int bytes) {
    uint32_t value = 0;
    for (int i = 0; i < bytes; ++i)
        value |= static_cast<uint32_t>(static_cast<uint8_t>(in[at + i])) << (8 * i);
    return value;
}

} // namespace

bool CalculationEngine::saveExactValues() const {
    const auto& vm = vpam::VariableManager::instance();
    std::string data(kExactMagic, 4);
    for (int i = 0; i < 9; ++i) {
        const char name = kMirroredNames[i];
        const auto& slot = _session[i];
        const auto value = vm.getVariable(name);
        std::string text;
        // Physical quantities are session-only by design.
        if (slot.valid && !slot.quantity && value.ok && slot.revision == vm.revision(name) &&
            exactValEquals(slot.snapshot, value)) {
            text = slot.text;
            // Too long to keep: undefined, not the older scalar of that slot.
            if (text.size() > kExactTextLimit) text = slot.sessionOnly ? "undef" : "";
        }
        appendUnsigned(data, static_cast<uint32_t>(text.size()), 2);
        data += static_cast<char>(static_cast<uint8_t>(slot.presentation) |
                                  (slot.sessionOnly ? kNoScalarFlag : 0) |
                                  (slot.angle == vpam::AngleMode::DEG ? kDegreesFlag : 0));
        appendUnsigned(data, fnv1a(exactValToGiacText(value)), 4);
        data += text;
    }
    appendUnsigned(data, fnv1a(data), 4);

    File file = LittleFS.open(kExactTempPath, "w");
    if (!file) return false;
    const bool written = file.write(reinterpret_cast<const uint8_t*>(data.data()),
                                    data.size()) == data.size();
    file.close();
    if (!written) {
        LittleFS.remove(kExactTempPath);
        return false;
    }
    return LittleFS.rename(kExactTempPath, kExactPath);
}

bool CalculationEngine::loadExactValues(vpam::AngleMode angle) {
    File file = LittleFS.open(kExactPath, "r");
    if (!file) return false;
    std::string data(std::min<size_t>(file.size(), 9 * (kExactTextLimit + 7) + 8), '\0');
    const bool complete = file.read(reinterpret_cast<uint8_t*>(&data[0]), data.size()) == data.size();
    file.close();
    if (!complete || data.size() < 8) return false;
    const bool withAngle = data.compare(0, 4, kExactMagic, 4) == 0;
    if (!withAngle && data.compare(0, 4, kExactMagicWithoutAngle, 4) != 0) return false;
    const size_t end = data.size() - 4;
    if (readUnsigned(data, end, 4) != fnv1a(data.substr(0, end))) return false;

    const auto& vm = vpam::VariableManager::instance();
    size_t at = 4;
    for (int i = 0; i < 9; ++i) {
        if (end - at < 7) return false;
        const size_t length = readUnsigned(data, at, 2);
        const uint8_t flags = static_cast<uint8_t>(data[at + 2]);
        const uint8_t presentation = flags & ~(kNoScalarFlag | (withAngle ? kDegreesFlag : 0));
        const uint32_t hash = readUnsigned(data, at + 3, 4);
        at += 7;
        if (end - at < length) return false;
        const char name = kMirroredNames[i];
        SessionExact slot;
        slot.snapshot = vm.getVariable(name);
        slot.text = data.substr(at, length);
        at += length;
        if (slot.text.empty() || hash != fnv1a(exactValToGiacText(slot.snapshot)) ||
            presentation > static_cast<uint8_t>(ResultPresentation::BothInfinities)) continue;
        slot.valid = true;
        slot.sessionOnly = flags & kNoScalarFlag;
        slot.presentation = static_cast<ResultPresentation>(presentation);
        slot.angle = !withAngle ? angle
                     : flags & kDegreesFlag ? vpam::AngleMode::DEG : vpam::AngleMode::RAD;
        slot.revision = vm.revision(name);
        _session[i] = std::move(slot);
    }
    return true;
}

// ════════════════════════════════════════════════════════════════════════════
// The ENTER pipeline
// ════════════════════════════════════════════════════════════════════════════

CalculationEngine& CalculationEngine::instance() {
    static CalculationEngine engine;
    return engine;
}

ResultPresentation CalculationEngine::inputPresentation(const vpam::MathNode* root) const {
    // WHY: only a direct object or an unchanged reference carries this intent.
    // Arithmetic (even one that happens to return the same pair) drops it.
    for (unsigned depth=0;root && depth<82;++depth) {
        if ((root->type()==vpam::NodeType::Row || root->type()==vpam::NodeType::Paren) && root->childCount()==1) {
            root=root->child(0);continue;
        }
        if (root->type()==vpam::NodeType::SpecialValue &&
            static_cast<const vpam::NodeSpecialValue*>(root)->specialKind()==vpam::SpecialValueKind::BothInfinities)
            return ResultPresentation::BothInfinities;
        if (root->type()==vpam::NodeType::Variable) {
            const char name=static_cast<const vpam::NodeVariable*>(root)->name();
            const int index=sessionIndex(name);
            if (index>=0) {
                const auto& slot=_session[index];const auto& vm=vpam::VariableManager::instance();
                if (slot.valid && slot.revision==vm.revision(name) && exactValEquals(slot.snapshot,vm.getVariable(name)))
                    return slot.presentation;
            }
        }
        break;
    }
    return ResultPresentation::Canonical;
}

bool CalculationEngine::resolveQuantity(const void* owner,char name,quantity::Value& out) {
    const auto& self=*static_cast<const CalculationEngine*>(owner);
    const int index=sessionIndex(name);if(index<0)return false;
    const auto& slot=self._session[index];const auto& vm=vpam::VariableManager::instance();
    if(!slot.valid || !slot.quantity || slot.revision!=vm.revision(name) ||
       !exactValEquals(slot.snapshot,vm.getVariable(name)))return false;
    out=*slot.quantity;return true;
}

namespace {

const vpam::NodeCall* coordinateConversion(const vpam::MathNode* root) {
    if (!root || root->type() != vpam::NodeType::Row || root->childCount() != 1) return nullptr;
    const auto* only = root->child(0);
    if (!only || only->type() != vpam::NodeType::Call) return nullptr;
    const auto* call = static_cast<const vpam::NodeCall*>(only);
    return isCoordinateCall(*call) ? call : nullptr;
}

bool isRealNumber(const CalculationEvaluation& value) {
    if (!value.ok() || value.quantity) return false;
    if (value.exactValValid) return true;
    char* end = nullptr;
    const double number = std::strtod(value.approximateText.c_str(), &end);
    return !value.approximateText.empty() && end && !*end && std::isfinite(number);
}

// Both values, one above the other: "r = 5" and "theta = 53.13010235".
vpam::NodePtr coordinateDisplay(const CalculationEvaluation* const (&values)[2],
                                bool polar, bool decimal) {
    static constexpr const char* kNames[2][2] = {{"x", "y"}, {"r", "\xCE\xB8"}};
    auto lines = vpam::makeMatrix(2, 1);
    for (uint8_t i = 0; i < 2; ++i) {
        const auto& value = *values[i];
        // A long symbolic angle such as 180*atan(4/3)/pi is shown as a number.
        const auto& shown = (decimal || !value.exactValValid) && value.approximateAST
            ? value.approximateAST : value.exactAST;
        if (!shown) return nullptr;
        auto name = vpam::makeRow();
        static_cast<vpam::NodeRow*>(name.get())->appendChild(vpam::makeSymbol(kNames[polar][i]));
        auto line = vpam::makeRow();
        static_cast<vpam::NodeRow*>(line.get())->appendChild(
            vpam::makeEquation(std::move(name), vpam::cloneNode(shown.get())));
        static_cast<vpam::NodeMatrix*>(lines.get())->setCell(i, 0, std::move(line));
    }
    auto display = vpam::makeRow();
    static_cast<vpam::NodeRow*>(display.get())->appendChild(std::move(lines));
    return display;
}

CalculationEvaluation evaluateCoordinates(CalculationEngine& engine, const vpam::NodeCall& call,
                                          vpam::AngleMode angle) {
    const bool polar = call.name() == "Pol";
    CalculationEvaluation failed;
    failed.status = MathEngineStatus::Undefined;
    for (int i = 0; polar && i < 2; ++i) {
        // Pol(i, 1) would find a radius, but the plane has real coordinates.
        const auto coordinate = engine.evaluate(call.child(i), angle);
        if (coordinate.ok() && !isRealNumber(coordinate)) return failed;
    }
    const auto firstValue = coordinateValue(call, 0);
    auto first = engine.evaluate(firstValue.get(), angle);
    if (!first.ok()) return first;
    const auto secondValue = coordinateValue(call, 1);
    auto second = std::make_unique<CalculationEvaluation>(engine.evaluate(secondValue.get(), angle));
    if (!second->ok()) return std::move(*second);
    if (polar && angle == vpam::AngleMode::DEG && second->exactText.find('.') != std::string::npos) {
        // Giac rounds arg() in degrees to a double: give 45 back for 45.0.
        const double degrees = std::strtod(second->exactText.c_str(), nullptr);
        const long steps = std::lround(degrees / 15.0);
        if (steps ? std::fabs(degrees - 15.0 * steps) < 1e-11 : degrees == 0.0) {
            auto whole = vpam::makeRow();
            auto* row = static_cast<vpam::NodeRow*>(whole.get());
            if (steps < 0) row->appendChild(vpam::makeOperator(vpam::OpKind::Sub));
            row->appendChild(vpam::makeNumber(std::to_string(std::labs(steps) * 15)));
            *second = engine.evaluate(whole.get(), angle);
        }
    }
    if (!isRealNumber(first) || !isRealNumber(*second)) return failed;

    const CalculationEvaluation* const values[2] = {&first, second.get()};
    auto exact = coordinateDisplay(values, polar, false);
    auto decimal = coordinateDisplay(values, polar, true);
    if (!exact || !decimal) return failed;
    first.exactAST = std::move(exact);
    first.approximateAST = std::move(decimal);
    first.kind = CalcResultKind::Structured;
    first.sToDPolicy = ResultSToDPolicy::Scalar;
    first.second = std::move(second);
    return first;
}

} // namespace

bool CalculationEngine::isCoordinateConversion(const vpam::MathNode* root) {
    return coordinateConversion(root) != nullptr;
}

CalculationEvaluation CalculationEngine::evaluate(const vpam::MathNode* root, vpam::AngleMode angle) {
    if (const auto* call = coordinateConversion(root)) {
#if defined(__cpp_exceptions)
        try {
#endif
            return evaluateCoordinates(*this, *call, angle);
#if defined(__cpp_exceptions)
        } catch (const std::bad_alloc&) {
            CalculationEvaluation failed;
            failed.status = MathEngineStatus::OutOfMemory;
            return failed;
        }
#endif
    }
    CalculationEvaluation ev;
    ev.angle = angle;
    bool hasQuantity=false;
#if defined(__cpp_exceptions)
    try {
#endif
        hasQuantity=quantity::contains(root,this,resolveQuantity);
#if defined(__cpp_exceptions)
    }catch(const std::bad_alloc&){ev.status=MathEngineStatus::OutOfMemory;ev.quantityError=quantity::Error::Allocation;return ev;}
#endif
    if(hasQuantity) {
#if defined(__cpp_exceptions)
        try {
#endif
            syncVariablesToGiac(ev.diagnostic, angle);
            auto analyzed=quantity::evaluate(root,this,resolveQuantity,angle);
            auto error=analyzed.error;
            if(error==quantity::Error::None) {
                const auto descriptor=quantity::coherent(analyzed.value);
                quantity::Display display;
                error=quantity::convert(analyzed.value,descriptor,display);
                if(error==quantity::Error::None) {
                    ev.serialized=analyzed.value.coefficient;
                    ev.exactText=display.exact;ev.approximateText=display.approximate;
                    if(display.hasUncertainty) {
                        ev.exactAST=scientific::uncertaintyReport(display,descriptor,CalculationFormat::Standard);
                        ev.approximateAST=scientific::uncertaintyReport(display,descriptor,CalculationFormat::Decimal);
                    } else {
                        ev.exactAST=quantity::compose(std::move(display.exactCoefficient),descriptor);
                        ev.approximateAST=quantity::compose(std::move(display.approximateCoefficient),descriptor);
                    }
                    if(!ev.exactAST)error=quantity::Error::Allocation;
                    else {
                        const auto layoutStatus = vpam::calculateLayoutChecked(*ev.exactAST, vpam::defaultFontMetrics());
                        const auto box=ev.exactAST->layout();
                        if(layoutStatus != vpam::LayoutStatus::Ok || box.width>enginecontract::kMaxRenderedWidth || box.ascent+box.descent>enginecontract::kMaxRenderedHeight)
                            error=quantity::Error::ExpressionLimit;
                        else {
                            // WHY: an exact dimensionless sin(1 rad) must keep
                            // canonical radian semantics when reused in DEG.
                            if(!analyzed.value.dimension.scalar() || analyzed.value.provenance!=quantity::Value::Provenance::Exact || analyzed.value.radianFunctions)ev.quantity=std::make_shared<const quantity::Value>(std::move(analyzed.value));
                            else {
                                auto scalar=GiacEngine::instance().evaluateStructured(ev.exactText.c_str(),true,angle);
                                if(scalar.hasTree)ev.exactValValid=resultTreeToExactVal(scalar.tree,ev.exactVal);
                            }
                            ev.status=MathEngineStatus::Ok;ev.kind=CalcResultKind::Structured;
                            ev.reusePolicy=ResultReusePolicy::FullyRoundTrippable;
                            ev.sToDPolicy=ev.approximateAST?ResultSToDPolicy::Scalar:ResultSToDPolicy::Unavailable;
                            return ev;
                        }
                    }
                }
            }
            ev.quantityError=error;ev.diagnostic=quantity::errorName(error);
            using E=quantity::Error;
            ev.status=error==E::Incomplete?MathEngineStatus::ParseError:error==E::Allocation?MathEngineStatus::OutOfMemory:
                error==E::AffinePending || error==E::ContextPending || error==E::UncertaintyPending || error==E::ApproximatePending ||
                error==E::SymbolicPending || error==E::ComplexPending || error==E::FunctionUnsupported || error==E::ReferencePending?MathEngineStatus::UnitsUnavailable:MathEngineStatus::QuantityError;
            ev.exactAST.reset();ev.approximateAST.reset();return ev;
#if defined(__cpp_exceptions)
        } catch(const std::bad_alloc&) {
            ev=CalculationEvaluation{};ev.status=MathEngineStatus::OutOfMemory;ev.quantityError=quantity::Error::Allocation;return ev;
        }
#endif
    }

    std::string serErr;
    if (!serializeForGiac(root, ev.serialized, serErr, true)) {
        ev.status = serErr == "expression nesting too deep" || serErr == "expression too complex"
            ? MathEngineStatus::Unsupported : MathEngineStatus::ParseError;
        ev.diagnostic = serErr;
        return ev;
    }

    syncVariablesToGiac(ev.diagnostic, angle);

    StructuredEngineResult sr =
        GiacEngine::instance().evaluateStructured(ev.serialized.c_str(), true, angle);
    ev.status = sr.base.status;
    ev.exactText = sr.base.exactText;
    ev.approximateText = sr.base.approximateText;
    ev.fallbackReason = sr.fallbackReason;
    if (!sr.base.diagnostic.empty()) {
        if (!ev.diagnostic.empty()) ev.diagnostic += "\n";
        ev.diagnostic += sr.base.diagnostic;
    }
    if (!ev.ok() && !(ev.status == MathEngineStatus::Undefined && sr.hasTree)) {
        ev.kind = CalcResultKind::None;
        return ev;
    }

    if (sr.hasTree) {
        ev.reusePolicy = reusePolicyForResult(sr.tree);
        ev.sToDPolicy = sToDPolicyForResult(sr.tree, sr.hasApproximateTree);
        if (resultTreeToExactVal(sr.tree, ev.exactVal)) {
            ev.exactValValid = true;
        }
        // WHY: a generic list, interval or unsigned infinity never acquires
        // this display. Verify both the authored provenance AND the result tree.
        const bool compactBoth=ev.ok() && inputPresentation(root)==ResultPresentation::BothInfinities &&
            sr.tree.kind==EngineNodeKind::List && sr.tree.children.size()==2 &&
            sr.tree.children[0].kind==EngineNodeKind::MinusInfinity &&
            sr.tree.children[1].kind==EngineNodeKind::PlusInfinity;
        if (compactBoth) {
            ev.presentation=ResultPresentation::BothInfinities;
            ev.sToDPolicy=ResultSToDPolicy::Unavailable;
            ev.exactAST=vpam::makeRow();
            static_cast<vpam::NodeRow*>(ev.exactAST.get())->appendChild(vpam::makeSpecialValue(vpam::SpecialValueKind::BothInfinities));
        } else ev.exactAST = resultTreeToAST(sr.tree, ProductNotation::ScalarNatural);
        if (ev.exactAST) {
            const auto layoutStatus = vpam::calculateLayoutChecked(*ev.exactAST, vpam::defaultFontMetrics());
            const auto& layout = ev.exactAST->layout();
            const int32_t height = static_cast<int32_t>(layout.ascent) +
                                   layout.descent;
#ifdef NUMOS_GIAC_HOST_HARNESS
            GiacEngine::instance().debugRecordStructuredResultLayout(
                static_cast<uint16_t>(std::max<int32_t>(0, layout.width)),
                static_cast<uint16_t>(std::max<int32_t>(0, height)));
#endif
            if (layoutStatus != vpam::LayoutStatus::Ok || layout.width > enginecontract::kMaxRenderedWidth ||
                height > enginecontract::kMaxRenderedHeight) {
                ev.exactAST.reset();
                ev.fallbackReason = EngineFallbackReason::RenderedSizeLimit;
                ev.sToDPolicy = ResultSToDPolicy::Unavailable;
                if (!ev.diagnostic.empty()) ev.diagnostic += "\n";
                ev.diagnostic += "structured fallback: rendered_size_limit";
                ev.kind = CalcResultKind::TextFallback;
                return ev;
            }
            if (sr.hasApproximateTree &&
                ev.sToDPolicy != ResultSToDPolicy::Unavailable) {
                ev.approximateAST = resultTreeToAST(sr.approximateTree);
                if (!ev.approximateAST)
                    ev.sToDPolicy = ResultSToDPolicy::Unavailable;
            }
            ev.kind = CalcResultKind::Structured;
            return ev;
        }
    }
    if (ev.fallbackReason == EngineFallbackReason::None)
        ev.fallbackReason = EngineFallbackReason::AstConversionFailed;
    if (!ev.diagnostic.empty()) ev.diagnostic += "\n";
    ev.diagnostic += "structured fallback: ";
    ev.diagnostic += engineFallbackReasonName(ev.fallbackReason);
    ev.kind = CalcResultKind::TextFallback;
    return ev;
}

} // namespace numos
