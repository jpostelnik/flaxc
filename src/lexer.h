// lexer.h -- tokenizer for Flax (spec 4.1)
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "diag.h"

namespace flax {

struct Token {
    enum class Kind {
        Ident,     // text = identifier
        Keyword,   // text = keyword
        UType,     // u<N>: intValue = N (already checked 1..64)
        Int,       // intValue
        Punct,     // text = one of the operators / punctuation (spec 4.1)
        Eof,
    };
    Kind kind;
    std::string text;
    uint64_t intValue = 0;
    Loc loc;
};

// Tokenizes `src` completely. Reports E001 / E005 through `diag` and stops at
// the first lexical error (the returned vector then ends with Eof).
std::vector<Token> lex(const std::string& src, DiagSink& diag);

bool isKeyword(const std::string& s);
// IEEE 1800-2012 Annex B reserved words plus "rst" (spec 4.1, E024).
bool isReservedVerilogWord(const std::string& s);

}  // namespace flax
