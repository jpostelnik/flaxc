// sema.h -- semantic analysis (spec 4.3-4.9)
//
// Responsibilities:
//   * name resolution and namespaces (E003, E004, E024)
//   * constant declarations (E006) and variable initializers (E022)
//   * width inference and the top-down sizing step (4.5.1; E007-E010)
//   * statement rules: E011-E016, E023, condition widths (E009)
//   * top-level binding (E019), top selection (E020)
//   * warnings W001-W006
// It annotates the AST in place (Expr::width/isConst/constVal/hi/lo/
// shiftAmt/ref, VarDecl::resetValue/isWritten/isRead, ConstDecl::value,
// ProcessDecl::instantiated, File::selectedTop).
//
// E018 is NOT checked here: it is checked on Core IR by lowering.
#pragma once
#include <string>

#include "ast.h"
#include "diag.h"

namespace flax {

struct SemaOptions {
    std::string topName;  // from --top; empty = the only top
};

// Returns true when no errors were reported. All errors in the file are
// reported (no early stop), except that analysis of a statement stops at
// its first error.
bool analyze(File& file, const SemaOptions& opts, DiagSink& diag);

}  // namespace flax
