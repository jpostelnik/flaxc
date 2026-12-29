// opt.h -- Core IR optimizations (spec 5.6)
//
// Rewrites lowered Core IR before netlist construction. Every pass keeps
// the program's observable behaviour: the value sequence on every channel
// and the relative order of channel actions. Internal variables may be
// renamed, merged or removed.
#pragma once
#include "core_ir.h"

namespace flax {

struct OptOptions {
    int level = 1;  // 0 = none; 1 = constants, copy propagation, dead code, parallelization
};

struct OptStats {
    int constantsFolded = 0;     // never-written variables, constant expressions, decided branches
    int copiesPropagated = 0;    // uses rewritten to read the copy's source
    int assignsRemoved = 0;      // dead assignments deleted
    int recvsDiscarded = 0;      // receives into dead variables made discards
    int parsCreated = 0;         // groups of independent statements put in par
    int varsRemoved = 0;         // variables no longer read or written
};

void optimizeProgram(core::Program& prog, const OptOptions& opts, OptStats& stats);

}  // namespace flax
