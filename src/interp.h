// interp.h -- reference interpreter of the analyzed AST (spec 16.1)
#pragma once
#include <cstdint>
#include <string>

#include "ast.h"

namespace flax {

struct InterpOptions {
    std::string inDir = ".";
    std::string outDir = ".";
    uint64_t seed = 1;
    uint64_t maxSteps = 10000000;
};

struct InterpResult {
    bool ok = false;           // false: limit hit or I/O error (message set)
    std::string message;
    uint64_t steps = 0;
};

// Runs the selected top until quiescence. Writes <outDir>/<Y>.out per top
// output port and <outDir>/consumed.txt. Prints blocked statements to
// stderr on quiescence.
InterpResult runInterpreter(const File& file, const InterpOptions& opts);

// Expression evaluation shared with T-AIG: evaluates an analyzed AST
// expression given a variable lookup. Values are masked to widths.
// (Core IR expressions are evaluated by core::evalExpr in core_ir.h users.)

}  // namespace flax
