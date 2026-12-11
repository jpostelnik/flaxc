// build_netlist.h -- Core IR to abstract-cell netlist (spec 7-12)
//
// Implements the registers, read/write ports, expression evaluators,
// completion detection, control templates (Skip, Seq, Par, Case, WhileC,
// LOOP, START), action templates, the select arbiter tree and module
// assembly. Construction order follows spec 12.1 so that naming is
// deterministic.
#pragma once
#include <string>

#include "aig.h"
#include "core_ir.h"
#include "netlist.h"

namespace flax {

enum class EvalStyle { DR, DIMS };

struct BuildOptions {
    EvalStyle style = EvalStyle::DR;
};

struct BuildStats {
    struct PerModule {
        int registerBits = 0;
        int expressionSites = 0;
        int aigAndNodes = 0;
    };
    std::map<std::string, PerModule> modules;
};

// Builds all process modules (in Program::procs order) and the top module.
Netlist buildNetlist(const core::Program& prog, const BuildOptions& opts, BuildStats& stats);

}  // namespace flax
