// lexer.cpp -- tokenizer for Flax (spec 4.1)
//
// Identifiers are read by maximal munch and then classified (keyword, uN
// type, identifier). Punctuation uses longest match over the fixed operator
// list. The lexer stops at the first lexical error.
#include "lexer.h"

#include <cctype>
#include <set>

namespace flax {

namespace {

const std::set<std::string>& keywordSet() {
    static const std::set<std::string> k = {
        "const", "process", "top", "inst", "var", "in", "out", "chan", "bool", "loop",
        "skip", "par", "if", "elif", "else", "while", "do", "select", "case", "true", "false"};
    return k;
}

const std::set<std::string>& verilogWords() {
    static const std::set<std::string> w = {
        "rst",
        // IEEE 1800-2012 Annex B (Verilog + SystemVerilog reserved words)
        "accept_on", "alias", "always", "always_comb", "always_ff", "always_latch", "and", "assert",
        "assign", "assume", "automatic", "before", "begin", "bind", "bins", "binsof", "bit", "break",
        "buf", "bufif0", "bufif1", "byte", "case", "casex", "casez", "cell", "chandle", "checker",
        "class", "clocking", "cmos", "config", "const", "constraint", "context", "continue", "cover",
        "covergroup", "coverpoint", "cross", "deassign", "default", "defparam", "design", "disable",
        "dist", "do", "edge", "else", "end", "endcase", "endchecker", "endclass", "endclocking",
        "endconfig", "endfunction", "endgenerate", "endgroup", "endinterface", "endmodule",
        "endpackage", "endprimitive", "endprogram", "endproperty", "endspecify", "endsequence",
        "endtable", "endtask", "enum", "event", "eventually", "expect", "export", "extends", "extern",
        "final", "first_match", "for", "force", "foreach", "forever", "fork", "forkjoin", "function",
        "generate", "genvar", "global", "highz0", "highz1", "if", "iff", "ifnone", "ignore_bins",
        "illegal_bins", "implements", "implies", "import", "incdir", "include", "initial", "inout",
        "input", "inside", "instance", "int", "integer", "interconnect", "interface", "intersect",
        "join", "join_any", "join_none", "large", "let", "liblist", "library", "local", "localparam",
        "logic", "longint", "macromodule", "matches", "medium", "modport", "module", "nand",
        "negedge", "nettype", "new", "nexttime", "nmos", "nor", "noshowcancelled", "not", "notif0",
        "notif1", "null", "or", "output", "package", "packed", "parameter", "pmos", "posedge",
        "primitive", "priority", "program", "property", "protected", "pull0", "pull1", "pulldown",
        "pullup", "pulsestyle_ondetect", "pulsestyle_onevent", "pure", "rand", "randc", "randcase",
        "randsequence", "rcmos", "real", "realtime", "ref", "reg", "reject_on", "release", "repeat",
        "restrict", "return", "rnmos", "rpmos", "rtran", "rtranif0", "rtranif1", "s_always",
        "s_eventually", "s_nexttime", "s_until", "s_until_with", "scalared", "sequence", "shortint",
        "shortreal", "showcancelled", "signed", "small", "soft", "solve", "specify", "specparam",
        "static", "string", "strong", "strong0", "strong1", "struct", "super", "supply0", "supply1",
        "sync_accept_on", "sync_reject_on", "table", "tagged", "task", "this", "throughout", "time",
        "timeprecision", "timeunit", "tran", "tranif0", "tranif1", "tri", "tri0", "tri1", "triand",
        "trior", "trireg", "type", "typedef", "union", "unique", "unique0", "unsigned", "until",
        "until_with", "untyped", "use", "uwire", "var", "vectored", "virtual", "void", "wait",
        "wait_order", "wand", "weak", "weak0", "weak1", "while", "wildcard", "wire", "with", "within",
        "wor", "xnor", "xor"};
    return w;
}

// Longest first so that longest match is a linear scan.
const char* const kPuncts[] = {"<<", ">>", "==", "!=", "<=", ">=", "&&", "||", "->",
                               "{", "}", "(", ")", "[", "]", "<", ">", ";", ",", ":", "=", "!",
                               "?", "~", "&", "|", "^", "+", "-", "*", "/", "%"};

struct Lexer {
    const std::string& src;
    DiagSink& diag;
    size_t i = 0;
    int line = 1, col = 1;
    std::vector<Token> out;
    bool failed = false;

    Lexer(const std::string& s, DiagSink& d) : src(s), diag(d) {}

    char peek(size_t k = 0) const { return i + k < src.size() ? src[i + k] : '\0'; }
    void advance() {
        if (src[i] == '\n') { ++line; col = 1; } else { ++col; }
        ++i;
    }
    void fail(Loc loc, const std::string& msg) {
        diag.error(loc, "E001", msg);
        failed = true;
    }

    bool skipSpaceAndComments() {
        for (;;) {
            char c = peek();
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') { advance(); continue; }
            if (c == '/' && peek(1) == '/') {
                while (i < src.size() && peek() != '\n') advance();
                continue;
            }
            if (c == '/' && peek(1) == '*') {
                Loc start{line, col};
                advance(); advance();
                for (;;) {
                    if (i >= src.size()) { fail(start, "unterminated block comment"); return false; }
                    if (peek() == '*' && peek(1) == '/') { advance(); advance(); break; }
                    advance();
                }
                continue;
            }
            return true;
        }
    }

    // Parses digits of `base` with `_` separators into value; false on overflow.
    bool digits(int base, uint64_t& value, Loc loc) {
        bool any = false;
        for (;;) {
            char c = peek();
            int d;
            if (c == '_') { advance(); continue; }
            if (c >= '0' && c <= '9') d = c - '0';
            else if (base == 16 && c >= 'a' && c <= 'f') d = c - 'a' + 10;
            else if (base == 16 && c >= 'A' && c <= 'F') d = c - 'A' + 10;
            else break;
            if (d >= base) { fail(Loc{line, col}, "invalid digit in integer literal"); return false; }
            uint64_t nv;
            if (__builtin_mul_overflow(value, (uint64_t)base, &nv) || __builtin_add_overflow(nv, (uint64_t)d, &nv)) {
                fail(loc, "integer literal does not fit in 64 bits");
                return false;
            }
            value = nv; any = true; advance();
        }
        if (!any) { fail(loc, "integer literal has no digits"); return false; }
        return true;
    }

    void run() {
        while (!failed) {
            if (!skipSpaceAndComments()) break;
            if (i >= src.size()) break;
            Loc loc{line, col};
            unsigned char c = (unsigned char)peek();
            if (c >= 0x80) { fail(loc, "non-ASCII byte in source"); break; }
            if (std::isalpha(c)) {
                std::string w;
                while (std::isalnum((unsigned char)peek()) || peek() == '_') { w += peek(); advance(); }
                Token t; t.loc = loc; t.text = w;
                if (keywordSet().count(w)) t.kind = Token::Kind::Keyword;
                else if (w.size() >= 2 && w[0] == 'u' && w[1] >= '1' && w[1] <= '9' &&
                         w.find_first_not_of("0123456789", 1) == std::string::npos) {
                    // u<N> type name
                    uint64_t n = 0; bool ovf = false;
                    for (size_t k = 1; k < w.size(); ++k) {
                        if (n > 1000) { ovf = true; break; }
                        n = n * 10 + (uint64_t)(w[k] - '0');
                    }
                    if (ovf || n < 1 || n > 64) { diag.error(loc, "E005", "type width must be 1..64: " + w); failed = true; break; }
                    t.kind = Token::Kind::UType; t.intValue = n;
                } else t.kind = Token::Kind::Ident;
                out.push_back(t);
                continue;
            }
            if (c == '_') { fail(loc, "identifiers starting with '_' are reserved for the compiler"); break; }
            if (std::isdigit(c)) {
                Token t; t.loc = loc; t.kind = Token::Kind::Int;
                uint64_t v = 0;
                if (c == '0' && (peek(1) == 'x' || peek(1) == 'X')) { advance(); advance(); if (!digits(16, v, loc)) break; }
                else if (c == '0' && (peek(1) == 'b' || peek(1) == 'B')) { advance(); advance(); if (!digits(2, v, loc)) break; }
                else { if (!digits(10, v, loc)) break; }
                if (std::isalpha((unsigned char)peek())) { fail(Loc{line, col}, "unexpected character after integer literal"); break; }
                t.intValue = v; t.text = src.substr(0, 0);
                out.push_back(t);
                continue;
            }
            bool matched = false;
            for (const char* p : kPuncts) {
                size_t n = std::char_traits<char>::length(p);
                if (src.compare(i, n, p) == 0) {
                    Token t; t.loc = loc; t.kind = Token::Kind::Punct; t.text = p;
                    for (size_t k = 0; k < n; ++k) advance();
                    out.push_back(t); matched = true; break;
                }
            }
            if (!matched) { fail(loc, std::string("unexpected character '") + (char)c + "'"); break; }
        }
        Token eof; eof.kind = Token::Kind::Eof; eof.loc = Loc{line, col}; eof.text = "<eof>";
        out.push_back(eof);
    }
};

}  // namespace

std::vector<Token> lex(const std::string& src, DiagSink& diag) {
    Lexer l(src, diag);
    l.run();
    return std::move(l.out);
}

bool isKeyword(const std::string& s) { return keywordSet().count(s) > 0; }
bool isReservedVerilogWord(const std::string& s) { return verilogWords().count(s) > 0; }

}  // namespace flax
