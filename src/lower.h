// lower.h -- lowering from the analyzed AST to Core IR (spec 5.2-5.4)
//
// Implements rules L1-L9, temp allocation (5.2), constant folding of guards,
// the select rewrite (L8 / spec 11) and the E018 check. Also emits W003/W004.
#pragma once
#include "ast.h"
#include "core_ir.h"
#include "diag.h"

namespace flax {

// Requires a File that passed analyze(). Returns false if E018 was reported.
bool lowerProgram(const File& file, core::Program& out, DiagSink& diag);

}  // namespace flax
