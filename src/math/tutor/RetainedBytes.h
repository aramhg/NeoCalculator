// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The memory that worked steps keep, for the tutor and for the math API.
#include "Derivation.h"

namespace numos::tutor {
inline size_t treeBytes(const EngineResultNode& n,unsigned depth=0) {
    if(depth>Limits::depth)return Limits::retainedBytes;
    size_t bytes=n.text.capacity()+1+n.children.capacity()*sizeof(EngineResultNode);
    for(const auto& c:n.children)bytes+=treeBytes(c,depth+1);
    return bytes;
}
inline size_t retainedBytes(const Derivation &d) {
    size_t n = sizeof(d) + d.diagnostic.capacity() + d.states.capacity() * sizeof(State) +
               d.steps.capacity() * sizeof(Step);
    auto eqs = [&](const Vector<Equation> &e) {
        n += e.capacity() * sizeof(Equation);
        for (const auto &x : e)
            n += x.lhs.capacity() + x.rhs.capacity() + 2;
    };
    eqs(d.input.authored);
    n += d.input.variables.capacity() * sizeof(std::string) +
         (d.input.bindings.capacity() + d.input.contextValues.capacity()) * sizeof(Binding);
    for (const auto &v : d.input.variables)
        n += v.capacity() + 1;
    for (const auto &b : d.input.bindings)
        n += b.variable.capacity() + b.value.capacity() + 2;
    for (const auto &b : d.input.contextValues)
        n += b.variable.capacity() + b.value.capacity() + 2;
    for (const auto &s : d.states) {
        n += s.families.capacity()*sizeof(PeriodicFamily);
        for(const auto& f:s.families)n+=f.variable.capacity()+f.lhs.capacity()+f.offset.capacity()+f.period.capacity()+4;
        n += s.branches.capacity() * sizeof(Branch) + s.conditions.capacity() * sizeof(Condition);
        for (const auto &b : s.branches)
            eqs(b.equations);
        for (const auto &c : s.conditions) {
            n += c.nonzero.capacity() + 1 + c.source.children.capacity();
            // Conservative accounting includes shared tree payload per state.
            if(c.expression)n+=sizeof(EngineResultNode)+32+treeBytes(*c.expression);
        }
    }
    for (const auto &s : d.steps) {
        n += s.operand.capacity() + 1 + s.auxiliaries.capacity() * sizeof(std::string) +
             s.affected.capacity() * sizeof(Path) + s.parameters.capacity() * sizeof(Parameter) +
             s.prerequisites.capacity() + s.introduced.capacity() + s.discharged.capacity() +
             s.substeps.capacity() * sizeof(uint16_t);
        for (const auto &a : s.auxiliaries)
            n += a.capacity() + 1;
        for (const auto &p : s.parameters)
            n += p.value.capacity() + 1;
        for (const auto &p : s.affected)
            n += p.children.capacity();
    }
    if(d.composition){
        const auto& c=*d.composition;
        // One composition layer only. Reject cycles before recursive accounting.
        if(c.children.size()>3||c.preimages.size()>2)return Limits::retainedBytes+1;
        size_t steps=d.steps.size();
        for(const auto& child:c.children){if(child.composition)return Limits::retainedBytes+1;steps+=child.steps.size();}
        if(steps>Limits::steps)return Limits::retainedBytes+1;
        n+=sizeof(c)+32+c.definition.capacity()+1+c.children.capacity()*sizeof(Derivation)+c.preimages.capacity()*sizeof(Preimage);
        for(const auto& text:c.coefficients)n+=text.capacity()+1;
        for(const auto& p:c.preimages)n+=p.value.capacity()+1;
        for(const auto& child:c.children)n+=retainedBytes(child)-sizeof(Derivation);
        for(const auto* conditions:{&c.originalConditions,&c.auxiliaryConditions}){
            n+=conditions->capacity()*sizeof(Condition);
            for(const auto& condition:*conditions){n+=condition.nonzero.capacity()+1+condition.source.children.capacity();if(condition.expression)n+=sizeof(EngineResultNode)+32+treeBytes(*condition.expression);}
        }
    }
    return n; // Conservative retained C++ capacity accounting; allocator overhead is measured
              // separately.
}
} // namespace numos::tutor
