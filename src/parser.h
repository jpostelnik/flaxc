// parser.h -- recursive-descent parser for the grammar in spec 4.2
#pragma once
#include <string>
#include <vector>

#include "ast.h"
#include "diag.h"
#include "lexer.h"

namespace flax {

// Parses a whole file. On a syntax error, reports E002 (or E017 for a
// misplaced `loop`) and stops; the returned File is then incomplete and
// diag.hasErrors() is true.
File parseFile(const std::vector<Token>& tokens, const std::string& filename,
               DiagSink& diag);

}  // namespace flax
