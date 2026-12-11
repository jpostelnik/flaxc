// consteval.h -- evaluation of constant expressions (spec 4.4 and the
// unsized-operand rules of 4.5.1)
#pragma once
#include <cstdint>
#include <functional>
#include <string>

#include "ast.h"
#include "diag.h"

namespace flax {

// Result of a constant evaluation attempt.
struct ConstResult {
    bool ok = false;      // false => a diagnostic was emitted
    uint64_t value = 0;
};

// Evaluates `e` as an unsized constant: only literals, previously declared
// constants (looked up through `lookupConst`, which returns false if the
// name is not a constant) and the operators allowed in 4.4 / 4.5.1.
// Emits E006 (overflow, negative, div by zero, shift >= 64), E009 (logical
// operand not 0/1), E010 (operator not allowed on unsized operands) or
// E003 (unknown name).
ConstResult evalConst(const Expr& e,
                      const std::function<bool(const std::string&, uint64_t&)>& lookupConst,
                      DiagSink& diag);

// Helpers shared with the interpreter and AIG tests.
uint64_t maskToWidth(uint64_t v, int width);   // width 1..64
int minWidthFor(uint64_t v);                   // at least 1

}  // namespace flax
